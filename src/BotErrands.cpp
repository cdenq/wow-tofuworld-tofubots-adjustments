/*
 * mod-tofubots-adjustments (Tofu Worldview): the errands a player sends his own bots on by hand (Chris, 2026-12-23), each the manual form of something that also happens by itself (BotAutoBehaviors.cpp). No conf keys of its own; the search range is TofuBotsAdjustments.Tools.SearchRange.
 *
 *  - "sell and restock": the bot walks to the nearest vendor that repairs (the nearest of any kind when nothing it wears is damaged), sells its junk, repairs, and buys ammo and class reagents there. While it is still short of some, it goes on to the nearest vendor that sells them. The rules for what is sold and bought are those of mod-autonomous-altbots' vendor step (TofuAutonomousAlt::SellJunk, RepairAndRestock, NeedsRestock).
 *  - "deposit guild bank": the bot walks to the nearest guild vault and deposits its items, then its gold (TofuAutonomousAlt::DepositToGuildBank, on the world thread).
 * Both are profession-style jobs (BotTools.h): over the stance and movement mode, on foot, waiting while the bot fights, ended by any movement command, "stop profession", or another job. Vendor and vault spawns are read once from the loaded spawn data, non-instanced maps only.
 *
 * The strategy "tofu errands" is registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Timer.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "ChatHelper.h"
#include "Event.h"
#include "MovementActions.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Strategy.h"
#include "Trigger.h"

#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotController.h"
#include "BotRiding.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu errands";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;

    std::string const CMD_SELL = "sell and restock";
    std::string const ACT_SELL = "tofu sell and restock";
    std::string const CMD_DEPOSIT = "deposit guild bank";
    std::string const ACT_DEPOSIT = "tofu deposit guild bank";
    std::string const JOB = "tofu errand job";

    constexpr float ARRIVE_DISTANCE = 30.0f; // from the NPC's spawn point: look for the NPC itself
    constexpr float NPC_FIND_RANGE = 60.0f;  // around the spawn point (NPCs may wander)
    constexpr uint32 STOP_BASE_MS = 60 * IN_MILLISECONDS;
    constexpr uint32 STOP_MAX_MS = 10 * MINUTE * IN_MILLISECONDS;
    constexpr float WALK_SPEED = 7.0f;       // yards per second, run speed on foot
    constexpr uint32 BANK_WAIT_MS = 10 * IN_MILLISECONDS;
    constexpr std::size_t MAX_STOPS = 4;     // vendors tried in one errand

    float searchRange = 1500.0f;

    std::string RangeText() { return std::to_string(static_cast<uint32>(searchRange)) + " yards"; }

    // ---------------------------------------------------------------- spawns

    struct Spawn
    {
        uint32 id = 0; // spawn id
        uint32 entry = 0;
        uint32 faction = 0;
        bool repairs = false;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    using SpawnMap = std::unordered_map<uint32, std::vector<Spawn>>;

    std::once_flag spawnCacheOnce;
    SpawnMap vendorsByMap;
    SpawnMap vaultsByMap;

    bool OutsideInstances(uint32 mapId)
    {
        MapEntry const* mapEntry = sMapStore.LookupEntry(mapId);
        return mapEntry && !mapEntry->Instanceable();
    }

    void BuildSpawnCache()
    {
        uint32 vendors = 0;
        uint32 vaults = 0;
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            CreatureTemplate const* creature = OutsideInstances(data.mapid) ? sObjectMgr->GetCreatureTemplate(data.id) : nullptr;
            if (!creature || !(creature->npcflag & UNIT_NPC_FLAG_VENDOR))
                continue;
            vendorsByMap[data.mapid].push_back({ static_cast<uint32>(spawnId), data.id, creature->faction, (creature->npcflag & UNIT_NPC_FLAG_REPAIR) != 0, data.posX, data.posY, data.posZ });
            ++vendors;
        }
        for (auto const& [spawnId, data] : sObjectMgr->GetAllGOData())
        {
            GameObjectTemplate const* object = OutsideInstances(data.mapid) ? sObjectMgr->GetGameObjectTemplate(data.id) : nullptr;
            if (!object || object->type != GAMEOBJECT_TYPE_GUILD_BANK)
                continue;
            vaultsByMap[data.mapid].push_back({ static_cast<uint32>(spawnId), data.id, 0, false, data.posX, data.posY, data.posZ });
            ++vaults;
        }
        LOG_INFO("module", "TofuBotsAdjustments: errands found {} vendor spawn(s) and {} guild vault spawn(s).", vendors, vaults);
    }

    // In range, nearest first; vendors hostile to the bot left out.
    std::vector<Spawn const*> InRange(Player* bot, SpawnMap const& spawns)
    {
        std::call_once(spawnCacheOnce, BuildSpawnCache);
        std::vector<Spawn const*> found;
        auto const itr = spawns.find(bot->GetMapId());
        if (itr == spawns.end())
            return found;
        FactionTemplateEntry const* own = bot->GetFactionTemplateEntry();
        for (Spawn const& spawn : itr->second)
        {
            if (bot->GetExactDist(spawn.x, spawn.y, spawn.z) > searchRange)
                continue;
            if (spawn.faction)
                if (FactionTemplateEntry const* faction = sFactionTemplateStore.LookupEntry(spawn.faction); !faction || !own || faction->IsHostileTo(*own))
                    continue;
            found.push_back(&spawn);
        }
        std::sort(found.begin(), found.end(), [bot](Spawn const* a, Spawn const* b) { return bot->GetExactDistSq(a->x, a->y, a->z) < bot->GetExactDistSq(b->x, b->y, b->z); });
        return found;
    }

    // ---------------------------------------------------------------- jobs

    struct Errand
    {
        bool bank = false; // deposit guild bank, else sell and restock
        uint32 mapId = 0;
        Spawn stop;
        uint32 startMs = 0;
        uint32 timeoutMs = 0;
        uint32 askedMs = 0; // the deposit waits for the world thread since then, 0 not
        std::unordered_set<uint32> visited;
        bool reached = false; // it stood at a vendor
        uint32 sold = 0;
        uint32 earned = 0;
        TofuAutonomousAlt::RestockResult restock;
    };

    struct BankResult
    {
        bool ran = false;
        uint32 deposited = 0;
        uint32 failed = 0;
        int64 gold = 0; // copper that left the bot's purse
    };

    std::mutex jobLock;
    std::unordered_map<ObjectGuid, Errand> jobs;
    std::unordered_map<ObjectGuid, ObjectGuid> bankRequests; // bot -> vault
    std::unordered_map<ObjectGuid, BankResult> bankResults;

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        return jobs.count(guid) != 0;
    }

    std::optional<Errand> GetJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto const itr = jobs.find(guid);
        return itr == jobs.end() ? std::nullopt : std::optional<Errand>(itr->second);
    }

    void SetJob(ObjectGuid guid, Errand const& job)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs[guid] = job;
    }

    void DropJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs.erase(guid);
        bankRequests.erase(guid);
        bankResults.erase(guid);
    }

    // World thread: the queued deposits.
    void ProcessBankRequests()
    {
        std::unordered_map<ObjectGuid, ObjectGuid> requests;
        {
            std::lock_guard<std::mutex> guard(jobLock);
            requests.swap(bankRequests);
        }
        for (auto const& [botGuid, vaultGuid] : requests)
        {
            BankResult result;
            Player* bot = ObjectAccessor::FindPlayer(botGuid);
            if (GameObject* vault = bot && bot->IsInWorld() ? ObjectAccessor::GetGameObject(*bot, vaultGuid) : nullptr)
            {
                int64 const before = bot->GetMoney();
                result.ran = TofuAutonomousAlt::DepositToGuildBank(bot, vault, result.deposited, result.failed);
                result.gold = before - static_cast<int64>(bot->GetMoney());
            }
            std::lock_guard<std::mutex> guard(jobLock);
            if (jobs.count(botGuid))
                bankResults[botGuid] = result;
        }
    }

    void GoTo(Player* bot, Errand& job, Spawn const& stop)
    {
        job.stop = stop;
        job.visited.insert(stop.id);
        job.startMs = getMSTime();
        job.timeoutMs = std::min(STOP_MAX_MS, STOP_BASE_MS + static_cast<uint32>(2.0f * bot->GetExactDist(stop.x, stop.y, stop.z) / WALK_SPEED * IN_MILLISECONDS));
        SetJob(bot->GetGUID(), job);
    }

    bool Damaged(Player* bot)
    {
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                if (item->GetUInt32Value(ITEM_FIELD_DURABILITY) < item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY))
                    return true;
        return false;
    }

    // The next vendor worth the walk: one that repairs while the gear is damaged, then one that sells what it is short of, and at first, with neither, the nearest for the junk.
    Spawn const* NextVendor(Player* bot, Errand const& job)
    {
        if (job.visited.size() >= MAX_STOPS)
            return nullptr;
        std::vector<Spawn const*> vendors = InRange(bot, vendorsByMap);
        std::erase_if(vendors, [&job](Spawn const* spawn) { return job.visited.count(spawn->id) != 0; });
        if (Damaged(bot) && !job.restock.stillBroken)
            for (Spawn const* spawn : vendors)
                if (spawn->repairs)
                    return spawn;
        if (!job.restock.shortOfGold && TofuAutonomousAlt::NeedsRestock(bot, nullptr))
        {
            std::unordered_set<uint32> asked; // one answer per vendor list
            for (Spawn const* spawn : vendors)
                if (asked.insert(spawn->entry).second)
                    if (VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(spawn->entry); items && TofuAutonomousAlt::NeedsRestock(bot, items))
                        return spawn;
        }
        return job.reached || vendors.empty() ? nullptr : vendors.front();
    }

    bool IsErrandBot(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = bot && botAI ? botAI->GetMaster() : nullptr;
        return master && master != bot && TofuBots::IsClientPlayer(master) && TofuBots::IsOwnBot(bot);
    }

    bool MayStart(Player* bot, PlayerbotAI* botAI, Event& event)
    {
        if (!IsErrandBot(bot, botAI) || event.getOwner() != botAI->GetMaster() || !bot->IsAlive())
            return false;
        if (bot->IsInCombat())
        {
            TofuBotReport::Say(bot, "Cannot run errands, in combat");
            return false;
        }
        TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Errand);
        DropJob(bot->GetGUID());
        return true;
    }

    // ---------------------------------------------------------------- commands

    class TofuSellAndRestockAction : public Action
    {
    public:
        TofuSellAndRestockAction(PlayerbotAI* botAI) : Action(botAI, ACT_SELL) {}

        bool Execute(Event event) override
        {
            if (!MayStart(bot, botAI, event))
                return false;
            Errand job;
            job.mapId = bot->GetMapId();
            Spawn const* stop = NextVendor(bot, job);
            if (!stop)
            {
                TofuBotReport::Say(bot, "No vendor within " + RangeText());
                return false;
            }
            GoTo(bot, job, *stop);
            return true;
        }
    };

    class TofuDepositAction : public Action
    {
    public:
        TofuDepositAction(PlayerbotAI* botAI) : Action(botAI, ACT_DEPOSIT) {}

        bool Execute(Event event) override
        {
            if (!MayStart(bot, botAI, event))
                return false;
            if (!bot->GetGuildId())
            {
                TofuBotReport::Say(bot, "Not in a guild, so it has no guild bank");
                return false;
            }
            std::vector<Spawn const*> const vaults = InRange(bot, vaultsByMap);
            if (vaults.empty())
            {
                TofuBotReport::Say(bot, "No guild vault within " + RangeText());
                return false;
            }
            Errand job;
            job.bank = true;
            job.mapId = bot->GetMapId();
            GoTo(bot, job, *vaults.front());
            return true;
        }
    };

    // ---------------------------------------------------------------- the job

    class TofuErrandTrigger : public Trigger
    {
    public:
        TofuErrandTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override { return bot && !TofuBots::Tools::Fighting(bot) && HasJob(bot->GetGUID()); }
    };

    class TofuErrandAction : public MovementAction
    {
    public:
        TofuErrandAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<Errand> job = GetJob(bot->GetGUID());
            if (!job)
                return false;
            if (!IsErrandBot(bot, botAI) || !bot->IsAlive())
            {
                DropJob(bot->GetGUID());
                return false;
            }
            if (job->askedMs)
                return AwaitBank(*job);
            if (bot->GetMapId() != job->mapId)
                return Fail(*job, "left the map");
            if (getMSTimeDiff(job->startMs, getMSTime()) > job->timeoutMs)
                return Missed(*job, job->bank ? "could not reach the guild vault in time" : "could not reach the vendor in time");
            if (bot->IsNonMeleeSpellCast(false))
                return true;
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);

            if (bot->GetExactDist(job->stop.x, job->stop.y, job->stop.z) > ARRIVE_DISTANCE)
            {
                if (!MoveTo(job->mapId, job->stop.x, job->stop.y, job->stop.z) && !IsMovingAllowed())
                    return Fail(*job, "cannot move right now");
                return true;
            }
            return job->bank ? AtVault(*job) : AtVendor(*job);
        }

    private:
        // True while it still walks the last yards.
        bool Closer(WorldObject* target)
        {
            if (bot->IsWithinDistInMap(target, INTERACTION_DISTANCE - 1.0f))
            {
                bot->StopMoving();
                return false;
            }
            MoveTo(target, 2.0f);
            return true;
        }

        bool AtVendor(Errand& job)
        {
            Creature* vendor = nullptr;
            float nearest = NPC_FIND_RANGE;
            std::list<Creature*> found;
            bot->GetCreatureListWithEntryInGrid(found, job.stop.entry, NPC_FIND_RANGE + ARRIVE_DISTANCE);
            for (Creature* creature : found)
                if (float const distance = creature->GetExactDist(job.stop.x, job.stop.y, job.stop.z); creature->IsAlive() && creature->HasNpcFlag(UNIT_NPC_FLAG_VENDOR) && distance <= nearest)
                {
                    vendor = creature;
                    nearest = distance;
                }
            if (!vendor)
                return Missed(job, "the vendor is not there");
            if (Closer(vendor))
                return true;

            uint32 sold = 0;
            uint32 earned = 0;
            if (TofuAutonomousAlt::SellJunk(bot, vendor, sold, earned))
                job.reached = true;
            job.sold += sold;
            job.earned += earned;
            TofuAutonomousAlt::RestockResult result;
            if (TofuAutonomousAlt::RepairAndRestock(bot, vendor, result))
            {
                job.restock.repairCost += result.repairCost;
                job.restock.restockCost += result.restockCost;
                job.restock.bought.insert(job.restock.bought.end(), result.bought.begin(), result.bought.end());
                job.restock.stillBroken = job.restock.stillBroken || result.stillBroken;
                job.restock.shortOfGold = job.restock.shortOfGold || result.shortOfGold;
            }
            if (Spawn const* next = NextVendor(bot, job))
            {
                GoTo(bot, job, *next);
                return true;
            }
            return Finish(job);
        }

        bool AtVault(Errand& job)
        {
            GameObject* vault = bot->FindNearestGameObject(job.stop.entry, NPC_FIND_RANGE);
            if (!vault)
                return Fail(job, "the guild vault is not there");
            if (Closer(vault))
                return true;
            job.askedMs = std::max<uint32>(getMSTime(), 1);
            SetJob(bot->GetGUID(), job);
            std::lock_guard<std::mutex> guard(jobLock);
            bankRequests[bot->GetGUID()] = vault->GetGUID();
            return true;
        }

        bool AwaitBank(Errand const& job)
        {
            std::optional<BankResult> result;
            {
                std::lock_guard<std::mutex> guard(jobLock);
                if (auto const itr = bankResults.find(bot->GetGUID()); itr != bankResults.end())
                    result = itr->second;
            }
            if (!result)
            {
                if (getMSTimeDiff(job.askedMs, getMSTime()) <= BANK_WAIT_MS)
                    return true;
                return Fail(job, "the guild bank did not answer");
            }
            if (!result->ran)
                return Fail(job, "it cannot use the guild bank there");
            DropJob(bot->GetGUID());
            // Items that did not fit are reported by the deposit itself.
            std::vector<std::string> parts;
            if (result->deposited)
                parts.push_back(std::to_string(result->deposited) + (result->deposited == 1 ? " item" : " items"));
            if (result->gold > 0)
                parts.push_back(ChatHelper::formatMoney(static_cast<uint32>(result->gold)));
            if (!parts.empty())
                TofuBotReport::Say(bot, "Deposited in the guild bank", Join(parts));
            else if (!result->failed)
                TofuBotReport::Say(bot, "Nothing to deposit");
            return true;
        }

        // This stop did not work out: another vendor, if there is one.
        bool Missed(Errand& job, std::string const& reason)
        {
            if (!job.bank)
                if (Spawn const* next = NextVendor(bot, job))
                {
                    GoTo(bot, job, *next);
                    return true;
                }
            return job.reached ? Finish(job) : Fail(job, reason);
        }

        bool Fail(Errand const& job, std::string const& reason)
        {
            DropJob(bot->GetGUID());
            TofuBotReport::Say(bot, job.bank ? "Could not deposit in the guild bank" : "Could not sell and restock", reason);
            return false;
        }

        bool Finish(Errand const& job)
        {
            DropJob(bot->GetGUID());
            std::vector<std::string> parts;
            if (job.sold)
                parts.push_back("sold " + std::to_string(job.sold) + (job.sold == 1 ? " item for " : " items for ") + ChatHelper::formatMoney(job.earned));
            if (job.restock.repairCost)
                parts.push_back("repaired for " + ChatHelper::formatMoney(job.restock.repairCost));
            if (!job.restock.bought.empty())
            {
                std::vector<std::string> items;
                for (uint32 item : job.restock.bought)
                    if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item))
                        items.push_back(ChatHelper::FormatItem(proto));
                parts.push_back("bought " + Join(items) + " for " + ChatHelper::formatMoney(job.restock.restockCost));
            }
            if (!parts.empty())
                TofuBotReport::Say(bot, "Sold and restocked", Join(parts));
            if (job.restock.stillBroken)
                TofuBotReport::Say(bot, "Need more gold to repair everything");
            else if (Damaged(bot))
                TofuBotReport::Say(bot, "Still damaged, no vendor that repairs within " + RangeText());
            if (job.restock.shortOfGold)
                TofuBotReport::Say(bot, "Need more gold to restock");
            else if (TofuAutonomousAlt::NeedsRestock(bot, nullptr))
                TofuBotReport::Say(bot, "Still short of ammo or reagents, no vendor for them within " + RangeText());
            else if (parts.empty() && !Damaged(bot))
                TofuBotReport::Say(bot, "Nothing to sell, repair, or restock");
            return true;
        }

        static std::string Join(std::vector<std::string> const& parts)
        {
            std::string text;
            for (std::size_t i = 0; i < parts.size(); ++i)
                text += (i ? (i + 1 == parts.size() ? (parts.size() > 2 ? ", and " : " and ") : ", ") : "") + parts[i];
            return text;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuErrandStrategy : public Strategy
    {
    public:
        TofuErrandStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_SELL, { NextAction(ACT_SELL, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_DEPOSIT, { NextAction(ACT_DEPOSIT, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuErrandStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuErrandStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuErrandStrategy(botAI); };
        }
    };

    class TofuErrandTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuErrandTriggerContext()
        {
            creators[CMD_SELL] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_SELL); };
            creators[CMD_DEPOSIT] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_DEPOSIT); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuErrandTrigger(botAI); };
        }
    };

    class TofuErrandActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuErrandActionContext()
        {
            creators[ACT_SELL] = [](PlayerbotAI* botAI) -> Action* { return new TofuSellAndRestockAction(botAI); };
            creators[ACT_DEPOSIT] = [](PlayerbotAI* botAI) -> Action* { return new TofuDepositAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuErrandAction(botAI); };
        }
    };

    template <class... Ctx>
    void RegisterIn()
    {
        (Ctx::sharedStrategyContexts.Add(new TofuErrandStrategyContext()), ...);
        (Ctx::sharedTriggerContexts.Add(new TofuErrandTriggerContext()), ...);
        (Ctx::sharedActionContexts.Add(new TofuErrandActionContext()), ...);
    }

    void AppendStrategy(std::string& list)
    {
        if (list.find(STRATEGY_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += STRATEGY_ENTRY;
    }
}

class TofuBotErrands_WorldScript : public WorldScript
{
public:
    TofuBotErrands_WorldScript() : WorldScript("TofuBotErrands_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        searchRange = std::max(50.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Tools.SearchRange", 1500.0f));
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        ProcessBankRequests();
        if (!registered)
        {
            registered = true;
            TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::Errand, { [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/) -> std::optional<TofuBots::Tools::Stopped>
            {
                std::optional<Errand> const job = GetJob(bot->GetGUID());
                if (!job)
                    return std::nullopt;
                DropJob(bot->GetGUID());
                return TofuBots::Tools::Stopped{ job->bank ? "depositing at the guild bank" : "selling and restocking", "" };
            } });
            TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Errand, [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Errand); }, true);
            RegisterIn<WarriorAiObjectContext, PaladinAiObjectContext, DruidAiObjectContext, DKAiObjectContext, HunterAiObjectContext, MageAiObjectContext, PriestAiObjectContext, RogueAiObjectContext, ShamanAiObjectContext, WarlockAiObjectContext>();
            std::call_once(spawnCacheOnce, BuildSpawnCache);
            LOG_INFO("module", "TofuBotsAdjustments: errands enabled (sell and restock, deposit guild bank; within {} yards on the bot's map).", static_cast<uint32>(searchRange));
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotErrands_PlayerScript : public PlayerScript
{
public:
    TofuBotErrands_PlayerScript() : PlayerScript("TofuBotErrands_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            DropJob(player->GetGUID());
    }
};

void AddSC_tofubots_errands()
{
    new TofuBotErrands_WorldScript();
    new TofuBotErrands_PlayerScript();
}
