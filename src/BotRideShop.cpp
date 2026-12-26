/*
 * mod-tofubots-adjustments (Tofu Worldview): "train riding" and "buy mount" for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * "train riding": the bot learns every riding rank up to its master's riding skill, and Cold Weather Flying when he knows it, at the nearest riding trainers on its map, then does what "buy mount" does (also with nothing left to train). "buy mount": the bot checks that it knows a mount fast enough for its riding skill (75: ground 60%; 150: ground 100%; 225: ground 100% and flying 150%; 300: ground 100% and flying 280%; a druid's flight form counts as its flyer) and, for each kind it lacks, buys and learns the cheapest one a vendor on its map sells for gold (the nearest vendor on a tie).
 *
 * Both run once per command and pay with the bot's own gold: the bot does what its gold covers, cheapest first, and says at once what is left out and why (gold, level, or no trainer or vendor in range). It walks to each stop, on foot, as an override of its stance and movement mode (BotTools.h): "stop profession", any movement command of the master, or another profession job ends it.
 *
 * By itself (Chris, 2026-12-24; the automatic behavior "riding", off until turned on): when the master opens a riding trainer, or learns a rank there, his bots learn what that trainer teaches up to his skill, without walking there and without buying a mount.
 *
 * Trainer and vendor spawns are read once from the loaded creature data (non-instanced maps only). No playerbots file is edited: the strategy "tofu ride shop" is registered into the ten class registries on the first world tick (only when TofuBotsAdjustments.RideShop.Enable is 1 at startup) and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "ConditionMgr.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Trainer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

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

#include "BotAutoBehaviors.h"
#include "BotMountPick.h"
#include "BotRiding.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu ride shop";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;

    std::string const CMD_TRAIN = "train riding";
    std::string const ACT_TRAIN = "tofu train riding";
    std::string const CMD_BUY = "buy mount";
    std::string const ACT_BUY = "tofu buy mount";
    std::string const JOB = "tofu ride shop job";

    constexpr float ARRIVE_DISTANCE = 30.0f; // from the NPC's spawn point: look for the NPC itself
    constexpr float NPC_FIND_RANGE = 60.0f;  // around the spawn point (NPCs may wander)
    constexpr uint32 JOB_BASE_MS = 60 * IN_MILLISECONDS;
    constexpr uint32 JOB_MAX_MS = 10 * MINUTE * IN_MILLISECONDS;
    constexpr float WALK_SPEED = 7.0f; // yards per second, run speed on foot

    constexpr uint32 RIDING_APPRENTICE = 75;
    constexpr uint32 RIDING_JOURNEYMAN = 150;
    constexpr uint32 RIDING_EXPERT = 225;
    constexpr uint32 RIDING_ARTISAN = 300;

    struct RidingSpell
    {
        uint32 spell;
        uint32 skill; // the riding skill it gives; 0 for Cold Weather Flying
        char const* name;
    };

    // In the order they are bought: Cold Weather Flying (1000g) before Artisan (5000g).
    constexpr RidingSpell RIDING_SPELLS[] = {
        { 33388, RIDING_APPRENTICE, "Apprentice Riding" },
        { 33391, RIDING_JOURNEYMAN, "Journeyman Riding" },
        { 34090, RIDING_EXPERT, "Expert Riding" },
        { 54197, 0, "Cold Weather Flying" },
        { 34091, RIDING_ARTISAN, "Artisan Riding" },
    };

    struct Settings
    {
        bool enable = false;
        float searchRange = 1500.0f;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.RideShop.Enable", false);
        s.searchRange = std::max(50.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.RideShop.SearchRange", 1500.0f));
        settings = s;
    }

    std::string RangeText()
    {
        return std::to_string(static_cast<uint32>(settings.searchRange)) + " yards";
    }

    RidingSpell const* FindRidingSpell(uint32 spell)
    {
        for (RidingSpell const& entry : RIDING_SPELLS)
            if (entry.spell == spell)
                return &entry;
        return nullptr;
    }

    // Learning a rank replaces the one before it, so ranks are read from the skill.
    bool KnowsRiding(Player* player, RidingSpell const& entry)
    {
        return entry.skill ? player->GetPureSkillValue(SKILL_RIDING) >= entry.skill : player->HasSpell(entry.spell);
    }

    // The mount spell an item teaches, 0 when it teaches none.
    uint32 TaughtMount(ItemTemplate const* proto)
    {
        if (!proto)
            return 0;
        for (auto const& itemSpell : proto->Spells)
        {
            if (itemSpell.SpellTrigger != ITEM_SPELLTRIGGER_LEARN_SPELL_ID || itemSpell.SpellId <= 0)
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(static_cast<uint32>(itemSpell.SpellId));
            if (info && info->HasAura(SPELL_AURA_MOUNTED))
                return info->Id;
        }
        return 0;
    }

    // ---------------------------------------------------------------- spawns

    struct NpcSpawn
    {
        uint32 entry = 0;
        uint32 faction = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        std::vector<uint32> offers; // riding spells it teaches, or mount items it sells for gold with unlimited stock
    };

    using SpawnMap = std::unordered_map<uint32, std::vector<NpcSpawn>>;

    std::once_flag spawnCacheOnce;
    SpawnMap trainersByMap;
    SpawnMap vendorsByMap;

    std::vector<uint32> RidingTaughtBy(uint32 entry)
    {
        std::vector<uint32> taught;
        Trainer::Trainer const* trainer = sObjectMgr->GetTrainer(entry);
        if (!trainer || trainer->GetTrainerType() != Trainer::Type::Mount)
            return taught;
        for (Trainer::Spell const& spell : trainer->GetSpells())
            if (FindRidingSpell(spell.SpellId))
                taught.push_back(spell.SpellId);
        return taught;
    }

    std::vector<uint32> MountsSoldBy(uint32 entry)
    {
        std::vector<uint32> sold;
        if (VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(entry))
            for (VendorItem const* vendorItem : items->m_items)
                if (vendorItem && !vendorItem->maxcount && !vendorItem->ExtendedCost)
                    if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(vendorItem->item); proto && proto->BuyPrice > 0 && TaughtMount(proto))
                        sold.push_back(vendorItem->item);
        return sold;
    }

    void BuildSpawnCache()
    {
        std::unordered_map<uint32, std::pair<std::vector<uint32>, std::vector<uint32>>> byEntry; // riding taught, mounts sold
        uint32 trainers = 0;
        uint32 vendors = 0;
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            MapEntry const* mapEntry = sMapStore.LookupEntry(data.mapid);
            if (!mapEntry || mapEntry->Instanceable())
                continue;
            CreatureTemplate const* creatureTemplate = sObjectMgr->GetCreatureTemplate(data.id);
            if (!creatureTemplate)
                continue;
            auto known = byEntry.find(data.id);
            if (known == byEntry.end())
            {
                std::vector<uint32> taught;
                std::vector<uint32> sold;
                if (creatureTemplate->npcflag & UNIT_NPC_FLAG_TRAINER)
                    taught = RidingTaughtBy(data.id);
                if (creatureTemplate->npcflag & UNIT_NPC_FLAG_VENDOR)
                    sold = MountsSoldBy(data.id);
                known = byEntry.emplace(data.id, std::make_pair(std::move(taught), std::move(sold))).first;
            }
            auto const& [taught, sold] = known->second;
            if (!taught.empty())
            {
                trainersByMap[data.mapid].push_back({ data.id, creatureTemplate->faction, data.posX, data.posY, data.posZ, taught });
                ++trainers;
            }
            if (!sold.empty())
            {
                vendorsByMap[data.mapid].push_back({ data.id, creatureTemplate->faction, data.posX, data.posY, data.posZ, sold });
                ++vendors;
            }
        }
        LOG_INFO("module", "TofuBotsAdjustments: ride shop found {} riding trainer spawn(s) and {} mount vendor spawn(s).", trainers, vendors);
    }

    // The spawns on the bot's map within range that are not hostile to it.
    std::vector<NpcSpawn const*> InRange(Player* bot, SpawnMap const& spawns)
    {
        std::vector<NpcSpawn const*> found;
        std::call_once(spawnCacheOnce, BuildSpawnCache);
        auto itr = spawns.find(bot->GetMapId());
        if (itr == spawns.end())
            return found;
        FactionTemplateEntry const* botFaction = bot->GetFactionTemplateEntry();
        for (NpcSpawn const& spawn : itr->second)
        {
            if (bot->GetExactDist(spawn.x, spawn.y, spawn.z) > settings.searchRange)
                continue;
            FactionTemplateEntry const* npcFaction = sFactionTemplateStore.LookupEntry(spawn.faction);
            if (npcFaction && botFaction && !npcFaction->IsHostileTo(*botFaction))
                found.push_back(&spawn);
        }
        return found;
    }

    // A list price with the bot's reputation discount, as the core charges it.
    uint32 PriceAt(Player* bot, uint32 faction, uint32 price)
    {
        FactionTemplateEntry const* npcFaction = sFactionTemplateStore.LookupEntry(faction);
        return static_cast<uint32>(std::floor(price * (npcFaction ? bot->GetReputationPriceDiscount(npcFaction) : 1.0f)));
    }

    float Distance(float x, float y, float z, NpcSpawn const& spawn)
    {
        float const dx = spawn.x - x, dy = spawn.y - y, dz = spawn.z - z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    std::string Join(std::vector<std::string> const& names)
    {
        std::string text;
        for (size_t i = 0; i < names.size(); ++i)
        {
            if (i)
                text += (i + 1 == names.size()) ? (names.size() > 2 ? ", and " : " and ") : ", ";
            text += names[i];
        }
        return text;
    }

    std::string ItemText(uint32 item)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        return proto ? ChatHelper::FormatItem(proto) : std::to_string(item);
    }

    // ---------------------------------------------------------------- jobs

    struct Stop
    {
        NpcSpawn npc;
        std::vector<uint32> wares; // riding spells or mount items, in order
    };

    struct ShopJob
    {
        bool training = false; // train riding, else buy mount
        uint32 mapId = 0;
        uint32 startMs = 0;
        uint32 timeoutMs = 0;
        std::vector<Stop> stops;
        std::vector<std::string> done;
    };

    std::mutex jobLock;
    std::unordered_map<ObjectGuid, ShopJob> jobs;

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        return jobs.count(guid) != 0;
    }

    std::optional<ShopJob> GetJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto itr = jobs.find(guid);
        if (itr == jobs.end())
            return std::nullopt;
        return itr->second;
    }

    void SetJob(ObjectGuid guid, ShopJob const& job)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs[guid] = job;
    }

    void DropJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs.erase(guid);
    }

    void AddWare(std::vector<Stop>& stops, NpcSpawn const& npc, uint32 ware)
    {
        if (!stops.empty() && stops.back().npc.entry == npc.entry && stops.back().npc.x == npc.x && stops.back().npc.y == npc.y && stops.back().npc.z == npc.z)
        {
            stops.back().wares.push_back(ware);
            return;
        }
        stops.push_back({ npc, { ware } });
    }

    void StartJob(Player* bot, bool training, std::vector<Stop> stops)
    {
        if (stops.empty())
            return;
        float route = 0.0f;
        float x = bot->GetPositionX(), y = bot->GetPositionY(), z = bot->GetPositionZ();
        for (Stop const& stop : stops)
        {
            route += Distance(x, y, z, stop.npc);
            x = stop.npc.x;
            y = stop.npc.y;
            z = stop.npc.z;
        }
        ShopJob job;
        job.training = training;
        job.mapId = bot->GetMapId();
        job.startMs = getMSTime();
        job.timeoutMs = std::min(JOB_MAX_MS, JOB_BASE_MS + static_cast<uint32>(2.0f * route / WALK_SPEED * IN_MILLISECONDS));
        job.stops = std::move(stops);
        SetJob(bot->GetGUID(), job);
    }

    bool IsShopBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!settings.enable || !bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    // The checks both commands share; false when the bot does not take the command now.
    bool MayStart(Player* bot, PlayerbotAI* botAI, Event& event)
    {
        if (!IsShopBot(bot, botAI) || event.getOwner() != botAI->GetMaster() || !bot->IsAlive())
            return false;
        if (!HasJob(bot->GetGUID()))
        {
            if (!bot->IsInCombat())
                return true;
            TofuBotReport::Say(bot, "Cannot go shopping, in combat");
            return false;
        }
        botAI->TellMaster("Already on the way to a riding trainer or mount vendor.");
        return false;
    }

    // ---------------------------------------------------------------- trigger and actions

    class TofuRideShopJobTrigger : public Trigger
    {
    public:
        TofuRideShopJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override
        {
            return bot && !TofuBots::Tools::Fighting(bot) && HasJob(bot->GetGUID());
        }
    };

    struct Offer
    {
        NpcSpawn const* vendor = nullptr;
        uint32 item = 0;
        uint32 price = 0;
    };

    // The cheapest mount of this kind, at least this fast, that the bot can use and does not know; the nearest vendor on a tie.
    Offer Cheapest(Player* bot, bool flying, int32 need, uint32 skill)
    {
        Offer best;
        for (NpcSpawn const* vendor : InRange(bot, vendorsByMap))
        {
            for (uint32 item : vendor->offers)
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
                uint32 const mount = TaughtMount(proto);
                if (!mount || bot->HasSpell(mount) || bot->CanUseItem(proto) != EQUIP_ERR_OK)
                    continue;
                if (proto->RequiredReputationFaction && static_cast<uint32>(bot->GetReputationRank(proto->RequiredReputationFaction)) < proto->RequiredReputationRank)
                    continue;
                TofuBots::MountPick::Speeds const speeds = TofuBots::MountPick::SpeedsOf(mount, skill);
                if ((flying ? speeds.flight : speeds.ground) < need)
                    continue;
                if (!sConditionMgr->IsObjectMeetToConditions(bot, sConditionMgr->GetConditionsForNpcVendorEvent(vendor->entry, item)))
                    continue;
                uint32 const price = PriceAt(bot, vendor->faction, static_cast<uint32>(proto->BuyPrice));
                if (best.vendor && (price > best.price || (price == best.price && bot->GetExactDist(vendor->x, vendor->y, vendor->z) >= bot->GetExactDist(best.vendor->x, best.vendor->y, best.vendor->z))))
                    continue;
                best = { vendor, item, price };
            }
        }
        return best;
    }

    // "buy mount", also after riding training. tell: say so when there is nothing to buy.
    void BuyMounts(Player* bot, PlayerbotAI* botAI, bool tell)
    {
        uint32 const skill = bot->GetPureSkillValue(SKILL_RIDING);
        if (skill < RIDING_APPRENTICE)
        {
            if (tell)
                botAI->TellMaster("No riding skill, so no mount to buy. Use train riding first.");
            return;
        }
        int32 const groundNeed = skill >= RIDING_JOURNEYMAN ? 100 : 60;
        int32 const flightNeed = skill >= RIDING_ARTISAN ? 280 : (skill >= RIDING_EXPERT ? 150 : 0);
        TofuBots::MountPick::Speeds const owned = TofuBots::MountPick::OwnedSpeeds(bot);
        bool const wantGround = owned.ground < groundNeed;
        bool const wantFlight = owned.flight < flightNeed;
        if (!wantGround && !wantFlight)
        {
            if (tell)
                botAI->TellMaster("Already has the mounts for its riding skill.");
            return;
        }

        std::vector<Stop> stops;
        std::vector<std::string> unsold;
        std::vector<std::string> unpaid;
        uint64 spent = 0;
        uint64 unpaidCost = 0;
        auto plan = [&](bool flying, int32 need)
        {
            Offer const offer = Cheapest(bot, flying, need, skill);
            if (!offer.vendor)
            {
                unsold.push_back(std::string(flying ? "flying" : "ground") + " mount of " + std::to_string(need) + "% speed it can use");
                return;
            }
            if (spent + offer.price > bot->GetMoney())
            {
                unpaid.push_back(ItemText(offer.item));
                unpaidCost += offer.price;
                return;
            }
            spent += offer.price;
            AddWare(stops, *offer.vendor, offer.item);
        };
        if (wantGround)
            plan(false, groundNeed);
        if (wantFlight)
            plan(true, flightNeed);

        if (!unpaid.empty())
            TofuBotReport::Say(bot, "Need more gold to buy a mount", ChatHelper::formatMoney(static_cast<uint32>(spent + unpaidCost - bot->GetMoney())) + " for " + Join(unpaid));
        if (!unsold.empty())
            TofuBotReport::Say(bot, "No vendor within " + RangeText() + " sells", Join(unsold));
        StartJob(bot, false, std::move(stops));
    }

    class TofuTrainRidingAction : public Action
    {
    public:
        TofuTrainRidingAction(PlayerbotAI* botAI) : Action(botAI, ACT_TRAIN) {}

        bool Execute(Event event) override
        {
            if (!MayStart(bot, botAI, event))
                return false;

            Player* master = botAI->GetMaster();
            if (!master->GetPureSkillValue(SKILL_RIDING))
            {
                botAI->TellMaster("You have no riding skill to match.");
                return true;
            }

            std::vector<RidingSpell const*> wanted;
            for (RidingSpell const& entry : RIDING_SPELLS)
                if (KnowsRiding(master, entry) && !KnowsRiding(bot, entry))
                    wanted.push_back(&entry);
            if (wanted.empty())
            {
                botAI->TellMaster("Riding already matches yours.");
                TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::RideShop);
                BuyMounts(bot, botAI, false);
                return true;
            }

            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::RideShop);
            std::vector<NpcSpawn const*> const trainers = InRange(bot, trainersByMap);
            std::vector<Stop> stops;
            std::vector<std::string> tooLow;
            std::vector<std::string> noTrainer;
            std::vector<std::string> unpaid;
            std::vector<std::string>* blocked = nullptr; // where the first rank left out went: the ranks after it cannot be learned either
            uint32 skill = bot->GetPureSkillValue(SKILL_RIDING);
            uint64 spent = 0;
            uint64 unpaidCost = 0;
            float x = bot->GetPositionX(), y = bot->GetPositionY(), z = bot->GetPositionZ();
            for (RidingSpell const* entry : wanted)
            {
                // The nearest trainer from the last stop that teaches it.
                NpcSpawn const* best = nullptr;
                Trainer::Spell const* offer = nullptr;
                for (NpcSpawn const* spawn : trainers)
                {
                    if (std::find(spawn->offers.begin(), spawn->offers.end(), entry->spell) == spawn->offers.end())
                        continue;
                    if (best && Distance(x, y, z, *spawn) >= Distance(x, y, z, *best))
                        continue;
                    Trainer::Trainer const* trainer = sObjectMgr->GetTrainer(spawn->entry);
                    Trainer::Spell const* spell = trainer && trainer->IsTrainerValidForPlayer(bot) ? trainer->GetSpell(entry->spell) : nullptr;
                    if (!spell)
                        continue;
                    best = spawn;
                    offer = spell;
                }

                std::vector<std::string>* left = nullptr;
                std::string name = entry->name;
                uint32 const price = best ? PriceAt(bot, best->faction, offer->MoneyCost) : 0;
                if (!best)
                    left = &noTrainer;
                else if (bot->GetLevel() < offer->ReqLevel)
                {
                    left = &tooLow;
                    name += " at level " + std::to_string(offer->ReqLevel);
                }
                else if (blocked && (entry->skill || skill < RIDING_EXPERT))
                    left = blocked;
                else if (spent + price > bot->GetMoney())
                    left = &unpaid;

                if (left)
                {
                    left->push_back(name);
                    if (left == &unpaid)
                        unpaidCost += price;
                    if (entry->skill && !blocked)
                        blocked = left;
                    continue;
                }

                AddWare(stops, *best, entry->spell);
                spent += price;
                if (entry->skill)
                    skill = entry->skill;
                x = best->x;
                y = best->y;
                z = best->z;
            }

            if (!unpaid.empty())
                TofuBotReport::Say(bot, "Need more gold to train riding", ChatHelper::formatMoney(static_cast<uint32>(spent + unpaidCost - bot->GetMoney())) + ", " + std::to_string(unpaid.size()) + (unpaid.size() == 1 ? " skill" : " skills") + " not trained: " + Join(unpaid));
            if (!tooLow.empty())
                TofuBotReport::Say(bot, "Level too low to train riding", Join(tooLow));
            if (!noTrainer.empty())
                TofuBotReport::Say(bot, "No riding trainer within " + RangeText() + " teaches", Join(noTrainer));
            if (stops.empty())
                BuyMounts(bot, botAI, false);
            else
                StartJob(bot, true, std::move(stops)); // the mounts come after it (Finish)
            return true;
        }
    };

    class TofuBuyMountAction : public Action
    {
    public:
        TofuBuyMountAction(PlayerbotAI* botAI) : Action(botAI, ACT_BUY) {}

        bool Execute(Event event) override
        {
            if (!MayStart(bot, botAI, event))
                return false;
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::RideShop);
            BuyMounts(bot, botAI, true);
            return true;
        }
    };

    // ---------------------------------------------------------------- by itself, at the master's riding trainer

    struct TrainerVisit
    {
        ObjectGuid master;
        ObjectGuid npc;
    };

    std::mutex visitLock;
    std::vector<TrainerVisit> visits;                      // to do on the world thread
    std::unordered_map<ObjectGuid, ObjectGuid> lastTrainer; // by master: the riding trainer he opened last, for the rank he buys there

    void QueueVisit(ObjectGuid master, ObjectGuid npc)
    {
        std::lock_guard<std::mutex> guard(visitLock);
        if (std::none_of(visits.begin(), visits.end(), [&](TrainerVisit const& visit) { return visit.master == master && visit.npc == npc; }))
            visits.push_back({ master, npc });
    }

    // His bots whose automatic behavior "riding" is on learn what this trainer teaches, up to his own skill, where they stand and with their own gold, as they learn class spells at his class trainer. World thread, between the map updates.
    void TrainAt(Player* master, Creature* npc)
    {
        std::vector<uint32> const taught = RidingTaughtBy(npc->GetEntry());
        Trainer::Trainer* trainer = sObjectMgr->GetTrainer(npc->GetEntry());
        if (taught.empty() || !trainer)
            return;
        for (Player* bot : TofuBots::AutoBehaviors::OwnBots(master))
        {
            if (!bot->IsAlive() || TofuReception::Ignoring(bot) || !TofuBots::AutoBehaviors::TrainsRidingByItself(bot) || !trainer->IsTrainerValidForPlayer(bot))
                continue;
            std::vector<std::string> learned;
            for (RidingSpell const& entry : RIDING_SPELLS)
            {
                Trainer::Spell const* offer = trainer->GetSpell(entry.spell);
                if (!offer || !KnowsRiding(master, entry) || KnowsRiding(bot, entry) || bot->GetLevel() < offer->ReqLevel)
                    continue;
                uint32 const price = static_cast<uint32>(offer->MoneyCost * bot->GetReputationPriceDiscount(npc));
                if (bot->GetMoney() < price)
                {
                    TofuBotReport::Say(bot, "Need more gold to train riding", ChatHelper::formatMoney(price - bot->GetMoney()) + " for " + entry.name);
                    break;
                }
                trainer->TeachSpell(npc, bot, entry.spell);
                if (KnowsRiding(bot, entry))
                    learned.push_back(entry.name);
            }
            if (!learned.empty())
                TofuBotReport::Say(bot, "Trained riding", Join(learned));
        }
    }

    void DoVisits()
    {
        std::vector<TrainerVisit> todo;
        {
            std::lock_guard<std::mutex> guard(visitLock);
            todo.swap(visits);
        }
        for (TrainerVisit const& visit : todo)
            if (Player* master = ObjectAccessor::FindPlayer(visit.master))
                if (Creature* npc = ObjectAccessor::GetCreature(*master, visit.npc); npc && npc->IsAlive() && master->IsWithinDistInMap(npc, NPC_FIND_RANGE))
                    TrainAt(master, npc);
    }

    // Walks to each stop's trainer or vendor and trains or buys there; when the route is done, says what it got.
    class TofuRideShopJobAction : public MovementAction
    {
    public:
        TofuRideShopJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<ShopJob> job = GetJob(bot->GetGUID());
            if (!job)
                return false;
            if (!IsShopBot(bot, botAI) || !bot->IsAlive())
            {
                DropJob(bot->GetGUID());
                return false;
            }
            if (job->stops.empty())
                return Finish(*job);
            Stop& stop = job->stops.front();
            if (bot->GetMapId() != job->mapId)
                return FailAll(*job, "left the map");
            if (getMSTimeDiff(job->startMs, getMSTime()) > job->timeoutMs)
                return FailAll(*job, job->training ? "could not reach the trainer in time" : "could not reach the vendor in time");
            if (bot->IsNonMeleeSpellCast(false))
                return true;
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);

            if (bot->GetExactDist(stop.npc.x, stop.npc.y, stop.npc.z) > ARRIVE_DISTANCE)
            {
                if (!MoveTo(job->mapId, stop.npc.x, stop.npc.y, stop.npc.z) && !IsMovingAllowed())
                    return FailAll(*job, "cannot move right now");
                return true;
            }

            Creature* npc = FindNpc(stop.npc, job->training ? UNIT_NPC_FLAG_TRAINER : UNIT_NPC_FLAG_VENDOR);
            if (!npc)
            {
                FailStop(*job, stop, job->training ? "the trainer is not there" : "the vendor is not there");
                return NextStop(*job);
            }
            if (!bot->IsWithinDistInMap(npc, INTERACTION_DISTANCE))
            {
                if (!MoveTo(npc, INTERACTION_DISTANCE - 1.0f) && !IsMovingAllowed())
                    return FailAll(*job, "cannot move right now");
                return true;
            }

            bot->StopMoving();
            for (uint32 ware : stop.wares)
            {
                std::string const problem = job->training ? Train(npc, ware) : Buy(npc, ware);
                if (problem.empty())
                    job->done.push_back(WareText(*job, ware));
                else
                    Fail(*job, ware, problem);
            }
            return NextStop(*job);
        }

    private:
        static std::string WareText(ShopJob const& job, uint32 ware)
        {
            if (!job.training)
                return ItemText(ware);
            RidingSpell const* entry = FindRidingSpell(ware);
            return entry ? entry->name : std::to_string(ware);
        }

        Creature* FindNpc(NpcSpawn const& spawn, NPCFlags flag)
        {
            Creature* best = nullptr;
            float bestDist = NPC_FIND_RANGE;
            std::list<Creature*> found;
            bot->GetCreatureListWithEntryInGrid(found, spawn.entry, NPC_FIND_RANGE + ARRIVE_DISTANCE);
            for (Creature* creature : found)
            {
                if (!creature->IsAlive() || !creature->HasNpcFlag(flag))
                    continue;
                float const dist = creature->GetExactDist(spawn.x, spawn.y, spawn.z);
                if (dist <= bestDist)
                {
                    best = creature;
                    bestDist = dist;
                }
            }
            return best;
        }

        // Empty when it worked, else why not.
        std::string Train(Creature* npc, uint32 spell)
        {
            RidingSpell const* entry = FindRidingSpell(spell);
            Trainer::Trainer* trainer = sObjectMgr->GetTrainer(npc->GetEntry());
            Trainer::Spell const* offer = trainer ? trainer->GetSpell(spell) : nullptr;
            if (!entry || !offer)
                return npc->GetName() + " does not teach it";
            if (KnowsRiding(bot, *entry))
                return "";
            uint32 const price = static_cast<uint32>(offer->MoneyCost * bot->GetReputationPriceDiscount(npc));
            if (bot->GetMoney() < price)
                return ChatHelper::formatMoney(price - bot->GetMoney()) + " short";
            trainer->TeachSpell(npc, bot, spell);
            return KnowsRiding(bot, *entry) ? "" : npc->GetName() + " would not teach it";
        }

        // Buys the item from the vendor, then learns the mount and uses the item up (its own cast would take 3 seconds and break when the bot moves).
        std::string Buy(Creature* vendor, uint32 item)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
            uint32 const mount = TaughtMount(proto);
            if (!mount)
                return "it teaches no mount";
            if (bot->HasSpell(mount))
                return "";
            if (!bot->HasItemCount(item, 1, false))
            {
                VendorItemData const* items = vendor->GetVendorItems();
                std::optional<uint32> slot;
                if (items)
                    for (uint32 i = 0; i < items->GetItemCount() && !slot; ++i)
                        if (VendorItem const* vendorItem = items->GetItem(i); vendorItem && vendorItem->item == item)
                            slot = i;
                if (!slot)
                    return vendor->GetName() + " does not sell it";
                uint32 const price = static_cast<uint32>(std::floor(proto->BuyPrice * bot->GetReputationPriceDiscount(vendor)));
                if (bot->GetMoney() < price)
                    return ChatHelper::formatMoney(price - bot->GetMoney()) + " short";
                ItemPosCountVec room;
                if (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, room, item, 1) != EQUIP_ERR_OK)
                    return "bags full";
                bot->GetSession()->SetCurrentVendor(0);
                bot->BuyItemFromVendorSlot(vendor->GetGUID(), *slot, item, 1, NULL_BAG, NULL_SLOT);
                if (!bot->HasItemCount(item, 1, false))
                    return vendor->GetName() + " would not sell it";
            }
            bot->learnSpell(mount);
            if (!bot->HasSpell(mount))
                return "bought, but could not learn it";
            bot->DestroyItemCount(item, 1, true);
            return "";
        }

        void Fail(ShopJob const& job, uint32 ware, std::string const& reason)
        {
            TofuBotReport::Say(bot, job.training ? "Could not train riding" : "Could not buy a mount", WareText(job, ware) + ", " + reason);
        }

        void FailStop(ShopJob const& job, Stop const& stop, std::string const& reason)
        {
            std::vector<std::string> names;
            for (uint32 ware : stop.wares)
                names.push_back(WareText(job, ware));
            TofuBotReport::Say(bot, std::string(job.training ? "Could not train riding, " : "Could not buy a mount, ") + reason, Join(names));
        }

        bool FailAll(ShopJob& job, std::string const& reason)
        {
            for (Stop const& stop : job.stops)
                FailStop(job, stop, reason);
            job.stops.clear();
            return Finish(job);
        }

        bool NextStop(ShopJob& job)
        {
            job.stops.erase(job.stops.begin());
            if (job.stops.empty())
                return Finish(job);
            SetJob(bot->GetGUID(), job);
            return true;
        }

        bool Finish(ShopJob const& job)
        {
            DropJob(bot->GetGUID());
            if (!job.done.empty())
                TofuBotReport::Say(bot, job.training ? "Trained riding" : "Bought and learned a mount", Join(job.done));
            if (job.training)
                BuyMounts(bot, botAI, false);
            return true;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuRideShopStrategy : public Strategy
    {
    public:
        TofuRideShopStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_TRAIN, { NextAction(ACT_TRAIN, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_BUY, { NextAction(ACT_BUY, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuRideShopStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuRideShopStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuRideShopStrategy(botAI); };
        }
    };

    class TofuRideShopTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuRideShopTriggerContext()
        {
            creators[CMD_TRAIN] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_TRAIN); };
            creators[CMD_BUY] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_BUY); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuRideShopJobTrigger(botAI); };
        }
    };

    class TofuRideShopActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuRideShopActionContext()
        {
            creators[ACT_TRAIN] = [](PlayerbotAI* botAI) -> Action* { return new TofuTrainRidingAction(botAI); };
            creators[ACT_BUY] = [](PlayerbotAI* botAI) -> Action* { return new TofuBuyMountAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuRideShopJobAction(botAI); };
        }
    };

    void AppendStrategy(std::string& list)
    {
        if (list.find(STRATEGY_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += STRATEGY_ENTRY;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuRideShopStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuRideShopTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuRideShopActionContext());
    }
}

class TofuBotRideShop_WorldScript : public WorldScript
{
public:
    TofuBotRideShop_WorldScript() : WorldScript("TofuBotRideShop_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (registered)
        {
            if (appended)
            {
                AppendAll();
                DoVisits();
            }
            return;
        }
        registered = true;
        if (!settings.enable)
            return;

        TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::RideShop, { [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/) -> std::optional<TofuBots::Tools::Stopped>
        {
            std::optional<ShopJob> const job = GetJob(bot->GetGUID());
            if (!job)
                return std::nullopt;
            DropJob(bot->GetGUID());
            return TofuBots::Tools::Stopped{ job->training ? "training riding" : "buying a mount", "" };
        }, [](Player* /*bot*/) { return true; } });

        RegisterIn<WarriorAiObjectContext>();
        RegisterIn<PaladinAiObjectContext>();
        RegisterIn<DruidAiObjectContext>();
        RegisterIn<DKAiObjectContext>();
        RegisterIn<HunterAiObjectContext>();
        RegisterIn<MageAiObjectContext>();
        RegisterIn<PriestAiObjectContext>();
        RegisterIn<RogueAiObjectContext>();
        RegisterIn<ShamanAiObjectContext>();
        RegisterIn<WarlockAiObjectContext>();
        AppendAll();
        appended = true;
        std::call_once(spawnCacheOnce, BuildSpawnCache);
        LOG_INFO("module", "TofuBotsAdjustments: ride shop enabled (train riding, which also buys mounts, and buy mount; trainers and vendors within {} yards on the bot's map).", static_cast<uint32>(settings.searchRange));
    }

private:
    static void AppendAll()
    {
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

    bool registered = false;
    bool appended = false;
};

class TofuBotRideShop_ServerScript : public ServerScript
{
public:
    TofuBotRideShop_ServerScript() : ServerScript("TofuBotRideShop_ServerScript", { SERVERHOOK_CAN_PACKET_SEND }) {}

    // Any thread: only notes that a player's riding trainer opened.
    bool CanPacketSend(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != SMSG_TRAINER_LIST || packet.size() < sizeof(uint64) || !settings.enable)
            return true;
        Player* player = session ? session->GetPlayer() : nullptr;
        if (!player || !player->GetGroup() || !TofuBots::IsClientPlayer(player))
            return true;
        ObjectGuid const npc(packet.read<uint64>(0));
        if (RidingTaughtBy(npc.GetEntry()).empty())
            return true;
        {
            std::lock_guard<std::mutex> guard(visitLock);
            lastTrainer[player->GetGUID()] = npc;
        }
        QueueVisit(player->GetGUID(), npc);
        return true;
    }
};

class TofuBotRideShop_LearnScript : public PlayerScript
{
public:
    TofuBotRideShop_LearnScript() : PlayerScript("TofuBotRideShop_LearnScript", { PLAYERHOOK_ON_LEARN_SPELL, PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLearnSpell(Player* player, uint32 spell) override
    {
        if (!settings.enable || !player || !FindRidingSpell(spell) || !player->GetGroup() || !TofuBots::IsClientPlayer(player))
            return;
        ObjectGuid npc;
        {
            std::lock_guard<std::mutex> guard(visitLock);
            auto it = lastTrainer.find(player->GetGUID());
            if (it == lastTrainer.end())
                return;
            npc = it->second;
        }
        QueueVisit(player->GetGUID(), npc); // DoVisits checks that he still stands there
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(visitLock);
        lastTrainer.erase(player->GetGUID());
    }
};

class TofuBotRideShop_PlayerScript : public PlayerScript
{
public:
    TofuBotRideShop_PlayerScript() : PlayerScript("TofuBotRideShop_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            DropJob(player->GetGUID());
    }
};

void AddSC_tofubots_ride_shop()
{
    new TofuBotRideShop_WorldScript();
    new TofuBotRideShop_ServerScript();
    new TofuBotRideShop_LearnScript();
    new TofuBotRideShop_PlayerScript();
}
