/*
 * mod-tofubots-adjustments (Tofu Worldview): "buy tools" for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * The bot looks at its professions, finds the tools it lacks (bags or equipped, by the core's totem category test where the tool has one, so a Gnomish Army Knife counts), checks it has the gold for all of them, then walks to the nearest vendor on its map that sells one of them for gold with unlimited stock and is not hostile to its faction, buys every missing tool that vendor sells, and goes on to the next vendor for the rest. It says what it bought, "I need <gold> more to buy <tools>." when short (the shape of the training shortfall line), and "I could not buy <tool>: <reason>." for each failure.
 *
 * Vendor spawns are read once from the loaded creature data (non-instanced maps only). No playerbots file is edited: the strategy "tofu tools" is registered into the ten class registries on the first world tick (only when TofuBotsAdjustments.Tools.Enable is 1 at startup) and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "Item.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Timer.h"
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
    std::string const STRATEGY_NAME = "tofu tools";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;

    std::string const CMD_BUY = "buy tools";
    std::string const ACT_BUY = "tofu buy tools";
    std::string const JOB = "tofu tools job";

    constexpr float ARRIVE_DISTANCE = 30.0f;   // from the vendor's spawn point: look for the vendor itself
    constexpr float VENDOR_FIND_RANGE = 60.0f; // around the spawn point (vendors may wander)
    constexpr uint32 JOB_BASE_MS = 60 * IN_MILLISECONDS;
    constexpr uint32 JOB_MAX_MS = 10 * MINUTE * IN_MILLISECONDS;
    constexpr float WALK_SPEED = 7.0f; // yards per second, run speed on foot

    // A profession's tool: what the core tests (a totem category when the tool has one, else the item itself) and the stock item vendors sell (item_template at core 020e207). The Arclight Spanner is not in the list: no vendor sells it.
    struct Tool
    {
        uint32 skill;
        uint32 item;
        uint32 totemCategory; // 0: test the item itself
        bool fishingPole;     // any fishing pole counts
    };

    std::vector<Tool> const TOOLS = {
        { SKILL_BLACKSMITHING, 5956, 162, false },  // Blacksmith Hammer
        { SKILL_MINING, 2901, 165, false },         // Mining Pick
        { SKILL_SKINNING, 7005, 166, false },       // Skinning Knife
        { SKILL_JEWELCRAFTING, 20815, 0, false },   // Jeweler's Kit
        { SKILL_JEWELCRAFTING, 20824, 0, false },   // Simple Grinder
        { SKILL_INSCRIPTION, 39505, 121, false },   // Virtuoso Inking Set
        { SKILL_FISHING, 6256, 0, true },           // Fishing Pole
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
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Tools.Enable", false);
        s.searchRange = std::max(50.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Tools.SearchRange", 1500.0f));
        settings = s;
    }

    // ---------------------------------------------------------------- vendor spawns

    struct VendorSpawn
    {
        uint32 entry;
        uint32 faction;
        float x;
        float y;
        float z;
        std::vector<uint32> tools; // TOOLS items it sells for gold with unlimited stock
    };

    std::once_flag vendorCacheOnce;
    std::unordered_map<uint32, std::vector<VendorSpawn>> vendorsByMap;

    void BuildVendorCache()
    {
        std::unordered_set<uint32> toolItems;
        for (Tool const& tool : TOOLS)
            toolItems.insert(tool.item);

        std::unordered_map<uint32, std::vector<uint32>> toolsByEntry; // creature entry -> tools it sells (empty = none)
        uint32 count = 0;
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            MapEntry const* mapEntry = sMapStore.LookupEntry(data.mapid);
            if (!mapEntry || mapEntry->Instanceable())
                continue;
            CreatureTemplate const* creatureTemplate = sObjectMgr->GetCreatureTemplate(data.id);
            if (!creatureTemplate)
                continue;

            auto known = toolsByEntry.find(data.id);
            if (known == toolsByEntry.end())
            {
                std::vector<uint32> sold;
                if (creatureTemplate->npcflag & UNIT_NPC_FLAG_VENDOR)
                    if (VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(data.id))
                        for (VendorItem const* vendorItem : items->m_items)
                            if (vendorItem && !vendorItem->maxcount && !vendorItem->ExtendedCost && toolItems.count(vendorItem->item))
                                sold.push_back(vendorItem->item);
                known = toolsByEntry.emplace(data.id, std::move(sold)).first;
            }
            if (known->second.empty())
                continue;
            vendorsByMap[data.mapid].push_back({ data.id, creatureTemplate->faction, data.posX, data.posY, data.posZ, known->second });
            ++count;
        }
        LOG_INFO("module", "TofuBotsAdjustments: buy tools found {} tool vendor spawn(s) on {} map(s).", count, vendorsByMap.size());
    }

    std::vector<VendorSpawn> const* VendorsOn(uint32 mapId)
    {
        std::call_once(vendorCacheOnce, BuildVendorCache);
        auto itr = vendorsByMap.find(mapId);
        return itr == vendorsByMap.end() ? nullptr : &itr->second;
    }

    bool HostileTo(Player* bot, uint32 faction)
    {
        FactionTemplateEntry const* vendorFaction = sFactionTemplateStore.LookupEntry(faction);
        FactionTemplateEntry const* botFaction = bot->GetFactionTemplateEntry();
        return !vendorFaction || !botFaction || vendorFaction->IsHostileTo(*botFaction);
    }

    // ---------------------------------------------------------------- what the bot lacks

    bool HasFishingPole(Player* bot)
    {
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                if (item->GetTemplate()->Class == ITEM_CLASS_WEAPON && item->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE)
                    return true;
        for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            if (Bag* container = bot->GetBagByPos(bag))
                for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                    if (Item* item = container->GetItemByPos(static_cast<uint8>(slot)))
                        if (item->GetTemplate()->Class == ITEM_CLASS_WEAPON && item->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE)
                            return true;
        return false;
    }

    bool HasTool(Player* bot, Tool const& tool)
    {
        if (tool.fishingPole)
            return HasFishingPole(bot);
        if (tool.totemCategory)
            return bot->HasItemTotemCategory(tool.totemCategory);
        return bot->HasItemCount(tool.item, 1, false);
    }

    std::vector<uint32> MissingTools(Player* bot)
    {
        std::vector<uint32> missing;
        for (Tool const& tool : TOOLS)
            if (bot->HasSkill(tool.skill) && !HasTool(bot, tool))
                missing.push_back(tool.item);
        return missing;
    }

    std::string ItemText(uint32 item)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        return proto ? ChatHelper::FormatItem(proto) : std::to_string(item);
    }

    std::string JoinItems(std::vector<uint32> const& items)
    {
        std::string text;
        for (size_t i = 0; i < items.size(); ++i)
        {
            if (i)
                text += (i + 1 == items.size()) ? (items.size() > 2 ? ", and " : " and ") : ", ";
            text += ItemText(items[i]);
        }
        return text;
    }

    // ---------------------------------------------------------------- jobs

    struct Stop
    {
        VendorSpawn vendor;
        std::vector<uint32> items; // what to buy there
    };

    struct ToolJob
    {
        uint32 mapId = 0;
        uint32 startMs = 0;
        uint32 timeoutMs = 0;
        std::vector<Stop> stops;
        std::vector<uint32> bought;
    };

    std::mutex jobLock;
    std::unordered_map<ObjectGuid, ToolJob> jobs;

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        return jobs.count(guid) != 0;
    }

    std::optional<ToolJob> GetJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto itr = jobs.find(guid);
        if (itr == jobs.end())
            return std::nullopt;
        return itr->second;
    }

    void SetJob(ObjectGuid guid, ToolJob const& job)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs[guid] = job;
    }

    void DropJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs.erase(guid);
    }

    // Nearest-first route from the bot's position: each stop is the nearest vendor that sells any tool still left, buying every left tool it sells. Tools no vendor in range sells end up in unreachable.
    std::vector<Stop> PlanStops(Player* bot, std::vector<uint32> left, std::vector<uint32>& unreachable)
    {
        std::vector<Stop> stops;
        std::vector<VendorSpawn> const* vendors = VendorsOn(bot->GetMapId());
        float x = bot->GetPositionX();
        float y = bot->GetPositionY();
        float z = bot->GetPositionZ();
        float const maxDistSq = settings.searchRange * settings.searchRange;
        while (!left.empty())
        {
            VendorSpawn const* best = nullptr;
            float bestDistSq = 0.0f;
            if (vendors)
            {
                for (VendorSpawn const& vendor : *vendors)
                {
                    float const fromBotSq = bot->GetExactDistSq(vendor.x, vendor.y, vendor.z);
                    if (fromBotSq > maxDistSq || HostileTo(bot, vendor.faction))
                        continue;
                    bool sellsAny = std::any_of(vendor.tools.begin(), vendor.tools.end(), [&](uint32 item) { return std::find(left.begin(), left.end(), item) != left.end(); });
                    if (!sellsAny)
                        continue;
                    float const dx = vendor.x - x, dy = vendor.y - y, dz = vendor.z - z;
                    float const distSq = dx * dx + dy * dy + dz * dz;
                    if (!best || distSq < bestDistSq)
                    {
                        best = &vendor;
                        bestDistSq = distSq;
                    }
                }
            }
            if (!best)
                break;
            Stop stop;
            stop.vendor = *best;
            for (uint32 item : best->tools)
            {
                auto itr = std::find(left.begin(), left.end(), item);
                if (itr == left.end())
                    continue;
                stop.items.push_back(item);
                left.erase(itr);
            }
            stops.push_back(stop);
            x = best->x;
            y = best->y;
            z = best->z;
        }
        unreachable = left;
        return stops;
    }

    bool IsToolsBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!settings.enable || !bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    // ---------------------------------------------------------------- trigger and actions

    class TofuToolsJobTrigger : public Trigger
    {
    public:
        TofuToolsJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override
        {
            return bot && !bot->IsInCombat() && HasJob(bot->GetGUID());
        }
    };

    class TofuBuyToolsAction : public Action
    {
    public:
        TofuBuyToolsAction(PlayerbotAI* botAI) : Action(botAI, ACT_BUY) {}

        bool Execute(Event event) override
        {
            if (!IsToolsBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            if (!bot->IsAlive())
                return false;
            if (HasJob(bot->GetGUID()))
            {
                botAI->TellMaster("I am already on my way to buy tools.");
                return true;
            }

            std::vector<uint32> const missing = MissingTools(bot);
            if (missing.empty())
            {
                botAI->TellMaster("I have every tool my professions need.");
                return true;
            }

            uint64 cost = 0;
            for (uint32 item : missing)
                if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item))
                    cost += static_cast<uint64>(proto->BuyPrice);
            if (cost > bot->GetMoney())
            {
                botAI->TellMaster("I need " + ChatHelper::formatMoney(static_cast<uint32>(cost - bot->GetMoney())) + " more to buy " + JoinItems(missing) + ".");
                return true;
            }

            std::vector<uint32> unreachable;
            std::vector<Stop> stops = PlanStops(bot, missing, unreachable);
            for (uint32 item : unreachable)
                botAI->TellMaster("I could not buy " + ItemText(item) + ": no vendor within " + std::to_string(static_cast<uint32>(settings.searchRange)) + " yards sells it.");
            if (stops.empty())
                return true;

            float route = 0.0f;
            float x = bot->GetPositionX(), y = bot->GetPositionY(), z = bot->GetPositionZ();
            for (Stop const& stop : stops)
            {
                float const dx = stop.vendor.x - x, dy = stop.vendor.y - y, dz = stop.vendor.z - z;
                route += std::sqrt(dx * dx + dy * dy + dz * dz);
                x = stop.vendor.x;
                y = stop.vendor.y;
                z = stop.vendor.z;
            }
            ToolJob job;
            job.mapId = bot->GetMapId();
            job.startMs = getMSTime();
            job.timeoutMs = std::min(JOB_MAX_MS, JOB_BASE_MS + static_cast<uint32>(2.0f * route / WALK_SPEED * IN_MILLISECONDS));
            job.stops = std::move(stops);
            SetJob(bot->GetGUID(), job);
            return true;
        }
    };

    // Walks to each stop's vendor and buys there; when the route is done, says what it bought.
    class TofuToolsJobAction : public MovementAction
    {
    public:
        TofuToolsJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<ToolJob> job = GetJob(bot->GetGUID());
            if (!job)
                return false;
            if (!IsToolsBot(bot, botAI) || !bot->IsAlive())
            {
                DropJob(bot->GetGUID());
                return false;
            }
            if (job->stops.empty())
                return Finish(*job);
            Stop& stop = job->stops.front();
            if (bot->GetMapId() != job->mapId)
                return FailAll(*job, "I left the map I was buying on");
            if (getMSTimeDiff(job->startMs, getMSTime()) > job->timeoutMs)
                return FailAll(*job, "I could not reach the vendor in time");
            if (bot->IsNonMeleeSpellCast(false))
                return true;

            if (bot->GetExactDist(stop.vendor.x, stop.vendor.y, stop.vendor.z) > ARRIVE_DISTANCE)
            {
                if (!MoveTo(job->mapId, stop.vendor.x, stop.vendor.y, stop.vendor.z) && !IsMovingAllowed())
                    return FailAll(*job, "I cannot move right now");
                return true;
            }

            Creature* vendor = FindVendor(stop.vendor);
            if (!vendor)
            {
                FailStop(stop, "the vendor is not there");
                return NextStop(*job);
            }
            if (!bot->IsWithinDistInMap(vendor, INTERACTION_DISTANCE))
            {
                if (!MoveTo(vendor, INTERACTION_DISTANCE - 1.0f) && !IsMovingAllowed())
                    return FailAll(*job, "I cannot move right now");
                return true;
            }

            bot->StopMoving();
            Buy(vendor, stop, *job);
            return NextStop(*job);
        }

    private:
        Creature* FindVendor(VendorSpawn const& spawn)
        {
            Creature* best = nullptr;
            float bestDist = VENDOR_FIND_RANGE;
            std::list<Creature*> found;
            bot->GetCreatureListWithEntryInGrid(found, spawn.entry, VENDOR_FIND_RANGE + ARRIVE_DISTANCE);
            for (Creature* creature : found)
            {
                if (!creature->IsAlive() || !creature->IsVendor())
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

        void Buy(Creature* vendor, Stop const& stop, ToolJob& job)
        {
            VendorItemData const* items = vendor->GetVendorItems();
            bot->GetSession()->SetCurrentVendor(0);
            for (uint32 item : stop.items)
            {
                if (bot->HasItemCount(item, 1, false))
                    continue;
                std::optional<uint32> slot;
                if (items)
                    for (uint32 i = 0; i < items->GetItemCount(); ++i)
                        if (VendorItem const* vendorItem = items->GetItem(i); vendorItem && vendorItem->item == item)
                        {
                            slot = i;
                            break;
                        }
                if (!slot)
                {
                    botAI->TellMaster("I could not buy " + ItemText(item) + ": " + vendor->GetName() + " does not sell it.");
                    continue;
                }
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
                if (proto && proto->BuyPrice > 0 && bot->GetMoney() < static_cast<uint32>(proto->BuyPrice))
                {
                    botAI->TellMaster("I could not buy " + ItemText(item) + ": I need " + ChatHelper::formatMoney(static_cast<uint32>(proto->BuyPrice - bot->GetMoney())) + " more.");
                    continue;
                }
                ItemPosCountVec room;
                if (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, room, item, 1) != EQUIP_ERR_OK)
                {
                    botAI->TellMaster("I could not buy " + ItemText(item) + ": my bags are full.");
                    continue;
                }
                bot->BuyItemFromVendorSlot(vendor->GetGUID(), *slot, item, 1, NULL_BAG, NULL_SLOT);
                if (bot->HasItemCount(item, 1, false))
                    job.bought.push_back(item);
                else
                    botAI->TellMaster("I could not buy " + ItemText(item) + " from " + vendor->GetName() + ".");
            }
        }

        void FailStop(Stop const& stop, std::string const& reason)
        {
            for (uint32 item : stop.items)
                botAI->TellMaster("I could not buy " + ItemText(item) + ": " + reason + ".");
        }

        bool FailAll(ToolJob& job, std::string const& reason)
        {
            for (Stop const& stop : job.stops)
                FailStop(stop, reason);
            job.stops.clear();
            return Finish(job);
        }

        bool NextStop(ToolJob& job)
        {
            job.stops.erase(job.stops.begin());
            if (job.stops.empty())
                return Finish(job);
            SetJob(bot->GetGUID(), job);
            return true;
        }

        bool Finish(ToolJob const& job)
        {
            DropJob(bot->GetGUID());
            if (!job.bought.empty())
                botAI->TellMaster("Bought " + JoinItems(job.bought) + ".");
            return true;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuToolsStrategy : public Strategy
    {
    public:
        TofuToolsStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_BUY, { NextAction(ACT_BUY, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuToolsStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuToolsStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuToolsStrategy(botAI); };
        }
    };

    class TofuToolsTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuToolsTriggerContext()
        {
            creators[CMD_BUY] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_BUY); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuToolsJobTrigger(botAI); };
        }
    };

    class TofuToolsActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuToolsActionContext()
        {
            creators[ACT_BUY] = [](PlayerbotAI* botAI) -> Action* { return new TofuBuyToolsAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuToolsJobAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuToolsStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuToolsTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuToolsActionContext());
    }
}

class TofuBotTools_WorldScript : public WorldScript
{
public:
    TofuBotTools_WorldScript() : WorldScript("TofuBotTools_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (registered)
        {
            if (appended)
                AppendAll();
            return;
        }
        registered = true;
        if (!settings.enable)
            return;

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
        std::call_once(vendorCacheOnce, BuildVendorCache);
        LOG_INFO("module", "TofuBotsAdjustments: buy tools enabled (vendors within {} yards on the bot's map).", static_cast<uint32>(settings.searchRange));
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

class TofuBotTools_PlayerScript : public PlayerScript
{
public:
    TofuBotTools_PlayerScript() : PlayerScript("TofuBotTools_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            DropJob(player->GetGUID());
    }
};

void AddSC_tofubots_tools()
{
    new TofuBotTools_WorldScript();
    new TofuBotTools_PlayerScript();
}
