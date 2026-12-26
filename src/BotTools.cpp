/*
 * mod-tofubots-adjustments (Tofu Worldview): the shared part of the profession jobs of a player's own bots (altbots, class bots, autonomous alts while grouped with him), and "buy tools", "stop profession", "stop training", and "stop action". Interface: BotTools.h.
 *
 * Profession jobs as overrides (Chris, 2026-12-22): train <profession> (BotProfessions.cpp), fish (BotFishing.cpp), harvest (BotHarvest.cpp), train riding and buy mount (BotRideShop.cpp), and the tool trip below register here. While one runs, the multiplier "tofu profession work" keeps the bot from following, staying, or going back to its spot, and, out of combat, from starting or joining fights, casting, eating, or looting on its own; its strategies are not touched, so when the job ends its own stance and movement mode go on by themselves. A bot attacked itself defends as usual, and the master's attack commands run. A Stay or Guard bot walks back to where it stood when the job began ("tofu work return"); that spot is in memory, so after a relog it is where the bot logged in. One job runs at a time: a new one ends the others.
 * Ending one: "stop profession" (every job), "stop training" (train <profession>, fish train, train riding; TofuBot's Stop Training), "stop action" (the rest: fish, harvest, buy tools, and out of combat a cast in progress such as a craft; TofuBot's Stop Action), or any movement command of the master (follow, stay, hold ground: TofuBots::Orders::IsMoveCommand; not summon, after which the job goes on), noted in the chat hooks and acted on by the bot's own update, also in combat. After a movement command it does not walk back.
 *
 * Tools: for one skill, or for "buy tools" the gathering tools (skinning knife, mining pick, fishing pole, each for a skill it has). Order: bags and equipped (the core's totem category test where the tool has one, so a Gnomish Army Knife counts); its own bank, taken directly, no banker needed; the guild bank, every tab its rank may take from, at the nearest guild vault; then vendors: the nearest on its map that sells one for gold with unlimited stock and is not hostile, and on to the next for the rest. Gold it lacks for the vendor comes from the guild bank when it may take it. Enchanting and Engineering also take a rod or an engineer's tool from the banks when there is one; the training plan makes them otherwise.
 *
 * Vendor and guild vault spawns are read once from the loaded spawn data (non-instanced maps only). Guild bank reads and moves run on the world thread. No playerbots file is edited: the strategy "tofu tools" is registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick; TofuBotsAdjustments.Tools.Enable turns only "buy tools" on or off.
 */

#include "BotTools.h"

#include "Config.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Group.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "Log.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Timer.h"
#include "WorldSession.h"

#include "Action.h"
#include "AttackAction.h"
#include "ChatCommandTrigger.h"
#include "ChatHelper.h"
#include "Event.h"
#include "GenericSpellActions.h"
#include "LastMovementValue.h"
#include "MovementActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PositionAction.h"
#include "PositionValue.h"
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
#include "BotFight.h"
#include "BotOrderedCast.h"
#include "BotOrders.h"
#include "BotRiding.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <mutex>
#include <optional>
#include <set>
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
    std::string const CMD_STOP_ALL = "stop"; // any task, jobs or not, and what "reset" clears
    std::string const ACT_STOP_ALL = "tofu stop";
    std::string const CMD_STOP = "stop profession";
    std::string const ACT_STOP = "tofu stop profession";
    std::string const CMD_STOP_TRAINING = "stop training";
    std::string const ACT_STOP_TRAINING = "tofu stop training";
    std::string const CMD_STOP_ACTION = "stop action";
    std::string const ACT_STOP_ACTION = "tofu stop action";
    std::string const RETURN = "tofu work return"; // back to its Stay or Guard spot after a job
    std::string const MULTIPLIER_NAME = "tofu profession work";

    // The master's attack commands: they run while a job is on.
    std::set<std::string> const ATTACK_COMMANDS = { "attack my target", "pull my target", "attack rti target", "pull rti target" };
    // The bot's own movement mode and riding, off while a job holds it.
    std::set<std::string> const OWN_MOVES = { "follow", "stay", "tofu hold ground return", "tofu follow reach stop", "tofu follow fly", "tofu follow glide", "tofu gathering mount", "check mount state" };
    // Actions that start or join a fight, walk the bot off, or sit it down, none of them a chat command: off while a job holds it out of combat.
    std::set<std::string> const OWN_ERRANDS = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "attack least hp target", "pet attack", "tofu dailies opener", "tofu death grip", "tofu dark command", "tofu gathering pull", "tofu gathering engage", "tofu gathering help", "tofu gathering taunt", "reach melee", "reach spell", "reach pull", "reach party member to heal", "reach party member to resurrect", "loot", "move to loot", "open loot", "eat", "drink" };

    constexpr uint32 WORK_CHECK_MS = 200;
    constexpr uint32 FOOT_CHECK_MS = 1000;                          // while a job runs: off its mount, and none put on it
    constexpr float HOME_MARGIN = 2.0f;                             // this close to its spot is back
    constexpr uint32 RETURN_MAX_MS = 10 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 BANK_WAIT_MS = 10 * IN_MILLISECONDS;

    constexpr float ARRIVE_DISTANCE = 30.0f;   // from the vendor's spawn point: look for the vendor itself
    constexpr float VENDOR_FIND_RANGE = 60.0f; // around the spawn point (vendors may wander)
    constexpr uint32 JOB_BASE_MS = 60 * IN_MILLISECONDS;
    constexpr uint32 JOB_MAX_MS = 10 * MINUTE * IN_MILLISECONDS;
    constexpr float WALK_SPEED = 7.0f; // yards per second, run speed on foot

    // A profession's tool: what the core tests (the item's totem category when it has one, else the item itself) and the stock item vendors sell (item_template at core 020e207). bankOnly: taken from the banks when there is one, never missed (no vendor sells it; the training plan makes it).
    struct Tool
    {
        uint32 skill;
        uint32 item;
        bool fishingPole = false; // any fishing pole counts
        bool gathering = false;   // "buy tools" gets it
        bool bankOnly = false;
    };

    std::vector<Tool> const TOOLS = {
        { SKILL_BLACKSMITHING, 5956 },                          // Blacksmith Hammer
        { SKILL_ENGINEERING, 5956 },
        { SKILL_ENGINEERING, 6219, false, false, true },        // Arclight Spanner
        { SKILL_ENGINEERING, 10498, false, false, true },       // Gyromatic Micro-Adjustor
        { SKILL_ENCHANTING, 6218, false, false, true },         // Runed Copper Rod
        { SKILL_JEWELCRAFTING, 20815 },                         // Jeweler's Kit
        { SKILL_JEWELCRAFTING, 20824 },                         // Simple Grinder
        { SKILL_INSCRIPTION, 39505 },                           // Virtuoso Inking Set
        { SKILL_MINING, 2901, false, true },                    // Mining Pick
        { SKILL_SKINNING, 7005, false, true },                  // Skinning Knife
        { SKILL_FISHING, 6256, true, true },                    // Fishing Pole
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

    struct VaultSpawn
    {
        uint32 entry;
        float x;
        float y;
        float z;
    };

    std::once_flag vendorCacheOnce;
    std::unordered_map<uint32, std::vector<VendorSpawn>> vendorsByMap;
    std::unordered_map<uint32, std::vector<VaultSpawn>> vaultsByMap;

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
        uint32 vaults = 0;
        for (auto const& [spawnId, data] : sObjectMgr->GetAllGOData())
        {
            MapEntry const* mapEntry = sMapStore.LookupEntry(data.mapid);
            GameObjectTemplate const* goTemplate = sObjectMgr->GetGameObjectTemplate(data.id);
            if (!mapEntry || mapEntry->Instanceable() || !goTemplate || goTemplate->type != GAMEOBJECT_TYPE_GUILD_BANK)
                continue;
            vaultsByMap[data.mapid].push_back({ data.id, data.posX, data.posY, data.posZ });
            ++vaults;
        }
        LOG_INFO("module", "TofuBotsAdjustments: tools found {} tool vendor spawn(s) on {} map(s) and {} guild vault spawn(s).", count, vendorsByMap.size(), vaults);
    }

    std::vector<VendorSpawn> const* VendorsOn(uint32 mapId)
    {
        std::call_once(vendorCacheOnce, BuildVendorCache);
        auto itr = vendorsByMap.find(mapId);
        return itr == vendorsByMap.end() ? nullptr : &itr->second;
    }

    std::optional<VaultSpawn> NearestVault(Player* bot)
    {
        std::call_once(vendorCacheOnce, BuildVendorCache);
        std::optional<VaultSpawn> best;
        auto itr = vaultsByMap.find(bot->GetMapId());
        if (itr == vaultsByMap.end())
            return best;
        float bestDist = settings.searchRange;
        for (VaultSpawn const& vault : itr->second)
        {
            float const dist = bot->GetExactDist(vault.x, vault.y, vault.z);
            if (dist <= bestDist)
            {
                best = vault;
                bestDist = dist;
            }
        }
        return best;
    }

    bool HostileTo(Player* bot, uint32 faction)
    {
        FactionTemplateEntry const* vendorFaction = sFactionTemplateStore.LookupEntry(faction);
        FactionTemplateEntry const* botFaction = bot->GetFactionTemplateEntry();
        return !vendorFaction || !botFaction || vendorFaction->IsHostileTo(*botFaction);
    }

    // ---------------------------------------------------------------- what the bot lacks

    // Whether this item serves as the tool.
    bool Serves(Player* bot, Tool const& tool, ItemTemplate const* proto)
    {
        if (!proto)
            return false;
        if (tool.fishingPole)
            return proto->Class == ITEM_CLASS_WEAPON && proto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE && bot->CanUseItem(proto) == EQUIP_ERR_OK;
        if (proto->ItemId == tool.item)
            return true;
        ItemTemplate const* own = sObjectMgr->GetItemTemplate(tool.item);
        return own && own->TotemCategory && bot->IsTotemCategoryCompatiableWith(proto, own->TotemCategory);
    }

    // Equipped or in the bags.
    bool HasTool(Player* bot, Tool const& tool)
    {
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                if (Serves(bot, tool, item->GetTemplate()))
                    return true;
        for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            if (Bag* container = bot->GetBagByPos(bag))
                for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                    if (Item* item = container->GetItemByPos(static_cast<uint8>(slot)))
                        if (Serves(bot, tool, item->GetTemplate()))
                            return true;
        return false;
    }

    std::vector<Tool> Without(Player* bot, std::vector<Tool> tools)
    {
        std::erase_if(tools, [bot](Tool const& tool) { return HasTool(bot, tool); });
        return tools;
    }

    // Lacking tools of one skill, or with skill 0 the gathering tools for the skills it has.
    std::vector<Tool> MissingTools(Player* bot, uint32 skill)
    {
        std::vector<Tool> tools;
        for (Tool const& tool : TOOLS)
            if (skill ? tool.skill == skill : (tool.gathering && bot->HasSkill(tool.skill)))
                tools.push_back(tool);
        return Without(bot, tools);
    }

    bool OnlyBankOnly(std::vector<Tool> const& tools)
    {
        return std::all_of(tools.begin(), tools.end(), [](Tool const& tool) { return tool.bankOnly; });
    }

    // The bot's own bank, slots and bank bags, moved into its bags the way the bank window does it (WorldSession::HandleAutoStoreBankItemOpcode, without the banker). Returns the items taken.
    std::vector<uint32> TakeFromOwnBank(Player* bot, std::vector<Tool> const& tools)
    {
        std::vector<uint32> taken;
        for (Tool const& tool : tools)
        {
            Item* found = nullptr;
            auto consider = [&](Item* item)
            {
                if (item && !found && Serves(bot, tool, item->GetTemplate()))
                    found = item;
            };
            for (uint8 slot = BANK_SLOT_ITEM_START; slot < BANK_SLOT_ITEM_END; ++slot)
                consider(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
            for (uint8 bag = BANK_SLOT_BAG_START; bag < BANK_SLOT_BAG_END; ++bag)
                if (Bag* container = bot->GetBagByPos(bag))
                    for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                        consider(container->GetItemByPos(static_cast<uint8>(slot)));
            if (!found || HasTool(bot, tool))
                continue;
            uint32 const entry = found->GetEntry();
            ItemPosCountVec dest;
            if (bot->CanStoreItem(NULL_BAG, NULL_SLOT, dest, found, false) != EQUIP_ERR_OK)
                continue;
            bot->RemoveItem(found->GetBagSlot(), found->GetSlot(), true);
            bot->StoreItem(dest, found, true);
            taken.push_back(entry);
        }
        return taken;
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

    enum class Phase : uint8
    {
        LookWait, // the world thread reads the guild bank
        ToVault,
        TakeWait, // the world thread takes the tools and gold
        Vendors
    };

    struct ToolJob
    {
        Phase phase = Phase::Vendors;
        uint32 skill = 0; // for a job of this skill; 0: "buy tools"
        uint32 mapId = 0;
        uint32 startMs = 0;
        uint32 timeoutMs = 0;
        uint32 askedMs = 0;
        VaultSpawn vault{};
        uint32 gold = 0; // to take from the guild bank for the vendors
        std::vector<Tool> tools;
        std::vector<Stop> stops;
        std::vector<uint32> got;
        std::vector<std::pair<uint32, std::string>> failed; // item, why
    };

    // ---------------------------------------------------------------- guild bank (world thread)

    struct BankAsk
    {
        std::vector<Tool> tools;
        bool take = false; // false: only look
        uint32 gold = 0;
    };

    struct BankAnswer
    {
        std::vector<uint32> items; // looked: an item there for each tool found; took: what it got
        uint64 gold = 0;           // looked: the guild's gold; took: copper taken
    };

    std::mutex bankLock;
    std::unordered_map<ObjectGuid, BankAsk> bankAsks;
    std::unordered_map<ObjectGuid, BankAnswer> bankAnswers;

    void AskBank(ObjectGuid guid, BankAsk const& ask)
    {
        std::lock_guard<std::mutex> guard(bankLock);
        bankAnswers.erase(guid);
        bankAsks[guid] = ask;
    }

    std::optional<BankAnswer> TakeAnswer(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(bankLock);
        auto itr = bankAnswers.find(guid);
        if (itr == bankAnswers.end())
            return std::nullopt;
        BankAnswer const answer = itr->second;
        bankAnswers.erase(itr);
        return answer;
    }

    // Every tab. The core refuses a tab, an item, or gold the bot's rank may not take, then the next slot is tried.
    BankAnswer RunAsk(Player* bot, BankAsk const& ask)
    {
        BankAnswer answer;
        Guild* guild = bot->GetGuildId() ? sGuildMgr->GetGuildById(bot->GetGuildId()) : nullptr;
        if (!guild)
            return answer;
        struct Slot
        {
            uint8 tab;
            uint8 slot;
            uint32 item;
            uint32 count;
        };
        std::vector<Slot> slots;
        if (QueryResult result = CharacterDatabase.Query("SELECT gbi.TabId, gbi.SlotId, ii.itemEntry, ii.count FROM guild_bank_item gbi JOIN item_instance ii ON ii.guid = gbi.item_guid WHERE gbi.guildid = {} ORDER BY gbi.TabId, gbi.SlotId", guild->GetId()))
        {
            do
            {
                Field* f = result->Fetch();
                slots.push_back({ f[0].Get<uint8>(), f[1].Get<uint8>(), f[2].Get<uint32>(), f[3].Get<uint32>() });
            } while (result->NextRow());
        }
        for (Tool const& tool : ask.tools)
        {
            if (HasTool(bot, tool))
                continue;
            for (Slot const& slot : slots)
            {
                if (!Serves(bot, tool, sObjectMgr->GetItemTemplate(slot.item)))
                    continue;
                if (ask.take)
                {
                    guild->SwapItemsWithInventory(bot, true, slot.tab, slot.slot, NULL_BAG, NULL_SLOT, slot.count > 1 ? 1 : 0);
                    if (!HasTool(bot, tool))
                        continue;
                }
                answer.items.push_back(slot.item);
                break;
            }
        }
        if (!ask.take)
            answer.gold = guild->GetTotalBankMoney();
        else if (ask.gold && guild->HandleMemberWithdrawMoney(bot->GetSession(), ask.gold))
            answer.gold = ask.gold;
        return answer;
    }

    void ProcessAsks()
    {
        std::unordered_map<ObjectGuid, BankAsk> work;
        {
            std::lock_guard<std::mutex> guard(bankLock);
            work.swap(bankAsks);
        }
        for (auto const& [guid, ask] : work)
        {
            BankAnswer answer;
            if (Player* bot = ObjectAccessor::FindPlayer(guid); bot && bot->IsInWorld())
                answer = RunAsk(bot, ask);
            std::lock_guard<std::mutex> guard(bankLock);
            bankAnswers[guid] = answer;
        }
    }

    // ---------------------------------------------------------------- the jobs in memory

    struct Outcome
    {
        uint32 skill = 0;
        std::string why; // empty: it has them
    };

    std::unordered_map<ObjectGuid, Outcome> outcomes; // of a trip for another job, until that job reads it (under jobLock)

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
        {
            std::lock_guard<std::mutex> guard(jobLock);
            jobs.erase(guid);
            outcomes.erase(guid);
        }
        std::lock_guard<std::mutex> guard(bankLock);
        bankAsks.erase(guid);
        bankAnswers.erase(guid);
    }

    // Says it for "buy tools"; for a job of a skill, that job reads why.
    void EndJob(Player* bot, ToolJob const& job)
    {
        DropJob(bot->GetGUID());
        if (!job.got.empty())
            TofuBotReport::Say(bot, "Got tools", JoinItems(job.got));
        std::string why;
        for (auto const& [item, reason] : job.failed)
        {
            if (!job.skill)
                TofuBotReport::Say(bot, "Could not get a tool, " + reason, ItemText(item));
            why += (why.empty() ? "" : "; ") + ItemText(item) + ": " + reason;
        }
        if (!job.skill)
            return;
        std::vector<Tool> const missing = MissingTools(bot, job.skill);
        if (why.empty() && !OnlyBankOnly(missing))
            why = "tools";
        if (OnlyBankOnly(missing))
            why.clear();
        std::lock_guard<std::mutex> guard(jobLock);
        outcomes[bot->GetGUID()] = { job.skill, why };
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
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    // ---------------------------------------------------------------- the tool trip

    uint32 PriceOf(uint32 item)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        return proto ? static_cast<uint32>(std::max(0, proto->BuyPrice)) : 0;
    }

    // The stock item of each tool still missing that a vendor could sell.
    std::vector<uint32> ToBuy(Player* bot, ToolJob const& job)
    {
        std::vector<uint32> items;
        for (Tool const& tool : Without(bot, job.tools))
            if (!tool.bankOnly)
                items.push_back(tool.item);
        return items;
    }

    uint32 TripTimeout(float yards) { return std::min(JOB_MAX_MS, JOB_BASE_MS + static_cast<uint32>(2.0f * yards / WALK_SPEED * IN_MILLISECONDS)); }

    // On to the vendors for what the banks did not have; ends the job when nothing can be bought.
    void GoToVendors(Player* bot, ToolJob& job)
    {
        std::vector<uint32> unreachable;
        std::vector<Stop> planned = PlanStops(bot, ToBuy(bot, job), unreachable);
        for (uint32 item : unreachable)
            job.failed.emplace_back(item, "no vendor within " + std::to_string(static_cast<uint32>(settings.searchRange)) + " yards sells it");
        uint32 money = bot->GetMoney();
        job.stops.clear();
        for (Stop& stop : planned)
        {
            std::erase_if(stop.items, [&](uint32 item)
            {
                uint32 const price = PriceOf(item);
                if (price <= money)
                {
                    money -= price;
                    return false;
                }
                job.failed.emplace_back(item, "needs " + ChatHelper::formatMoney(price - money) + " more");
                return true;
            });
            if (!stop.items.empty())
                job.stops.push_back(stop);
        }
        if (job.stops.empty())
        {
            EndJob(bot, job);
            return;
        }
        float route = 0.0f;
        float x = bot->GetPositionX(), y = bot->GetPositionY(), z = bot->GetPositionZ();
        for (Stop const& stop : job.stops)
        {
            float const dx = stop.vendor.x - x, dy = stop.vendor.y - y, dz = stop.vendor.z - z;
            route += std::sqrt(dx * dx + dy * dy + dz * dz);
            x = stop.vendor.x;
            y = stop.vendor.y;
            z = stop.vendor.z;
        }
        job.phase = Phase::Vendors;
        job.startMs = getMSTime();
        job.timeoutMs = TripTimeout(route);
        SetJob(bot->GetGUID(), job);
    }

    // Starts a trip for these tools; it may end at once (own bank, or nothing to be had).
    void StartJob(Player* bot, uint32 skill, std::vector<Tool> const& tools)
    {
        ToolJob job;
        job.skill = skill;
        job.mapId = bot->GetMapId();
        job.startMs = getMSTime();
        job.got = TakeFromOwnBank(bot, tools);
        job.tools = Without(bot, tools);
        if (job.tools.empty())
        {
            EndJob(bot, job);
            return;
        }
        std::optional<VaultSpawn> const vault = bot->GetGuildId() ? NearestVault(bot) : std::nullopt;
        if (vault)
        {
            job.vault = *vault;
            job.phase = Phase::LookWait;
            job.askedMs = job.startMs;
            AskBank(bot->GetGUID(), { job.tools, false, 0 });
            SetJob(bot->GetGUID(), job);
            return;
        }
        if (OnlyBankOnly(job.tools))
            EndJob(bot, job);
        else
            GoToVendors(bot, job);
    }

    // ---------------------------------------------------------------- one job at a time, and stopping it

    std::array<TofuBots::Tools::JobHooks, static_cast<size_t>(TofuBots::Tools::Job::Count)> hooks; // set on the first world tick, before any bot is in the world

    struct Work
    {
        bool running = false;
        bool returning = false; // walking back to home
        bool hasHome = false;   // it held a spot (Stay or Guard) when the job began
        uint32 mapId = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        uint32 checkMs = 0;
        uint32 footMs = 0;
        uint32 returnMs = 0;
    };

    std::mutex workLock;
    std::unordered_map<ObjectGuid, Work> works;   // own bots with a job or on the way back
    std::unordered_set<ObjectGuid> calledAway;    // the master gave a movement command
    std::unordered_set<ObjectGuid> unstuck;       // "stop" took a target or a cast from it

    std::optional<Work> GetWork(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(workLock);
        auto itr = works.find(guid);
        if (itr == works.end())
            return std::nullopt;
        return itr->second;
    }

    void SetWork(ObjectGuid guid, Work const& work)
    {
        std::lock_guard<std::mutex> guard(workLock);
        if (work.running || work.returning)
            works[guid] = work;
        else
            works.erase(guid);
    }

    void DropWork(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(workLock);
        works.erase(guid);
        calledAway.erase(guid);
        unstuck.erase(guid);
    }

    void CallAway(Player* master, Player* bot)
    {
        if (!bot || bot == master)
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI || botAI->GetMaster() != master || TofuReception::Ignoring(bot))
            return;
        std::lock_guard<std::mutex> guard(workLock);
        calledAway.insert(bot->GetGUID());
    }

    // "stop" also does what the stock "reset" does: no target, cast, movement, or wait is left, and the bot decides anew at once. On the world thread as the line is heard, like the stock command, so a bot that waits out a long delay hears the rest of "stop" right away.
    void Unstick(Player* master, Player* bot)
    {
        if (!bot || bot == master || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInFlight() || bot->IsBeingTeleported())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!IsToolsBot(bot, botAI) || botAI->GetMaster() != master || TofuReception::Ignoring(bot))
            return;
        bool const cast = TofuBots::OrderedCast::CallOff(bot, getMSTime());
        if (cast || bot->GetVictim() || bot->IsNonMeleeSpellCast(false) || botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get())
        {
            std::lock_guard<std::mutex> guard(workLock);
            unstuck.insert(bot->GetGUID());
        }
        TofuBots::Fight::StopFighting(bot, botAI);
        botAI->Reset(true);
    }

    // "stop action" ends a quest item or spell on order, on the world thread as the line is heard: the bot reads the line only after its cast.
    void StopOrderedCast(Player* master, Player* bot)
    {
        PlayerbotAI* botAI = bot && bot != master && bot->IsInWorld() ? GET_PLAYERBOT_AI(bot) : nullptr;
        if (!botAI || !IsToolsBot(bot, botAI) || botAI->GetMaster() != master || TofuReception::Ignoring(bot) || !TofuBots::OrderedCast::CallOff(bot, getMSTime()))
            return;
        std::lock_guard<std::mutex> guard(workLock);
        unstuck.insert(bot->GetGUID());
    }

    bool TakeUnstuck(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(workLock);
        return unstuck.erase(guid) != 0;
    }

    bool TakeCalledAway(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(workLock);
        return calledAway.erase(guid) != 0;
    }

    // The tool trip that runs belongs to another job.
    bool TripForJob(Player* bot)
    {
        std::optional<ToolJob> const job = GetJob(bot->GetGUID());
        return job && job->skill;
    }

    bool AnyRunning(Player* bot)
    {
        return std::any_of(hooks.begin(), hooks.end(), [bot](TofuBots::Tools::JobHooks const& hook) { return hook.running && hook.running(bot); });
    }

    enum class StopKind
    {
        Every,
        Training, // jobs that train (JobHooks::training)
        Action    // the others
    };

    // Ends the jobs of the bot of this kind but this one, one line each. False when there was none.
    bool StopJobs(Player* bot, PlayerbotAI* botAI, bool byCommand, TofuBots::Tools::Job except = TofuBots::Tools::Job::Count, StopKind kind = StopKind::Every)
    {
        bool any = false;
        for (size_t i = 0; i < hooks.size(); ++i)
        {
            if (!hooks[i].stop || i == static_cast<size_t>(except))
                continue;
            if (kind != StopKind::Every)
            {
                // A tool trip for another job goes with that job.
                if (i == static_cast<size_t>(TofuBots::Tools::Job::ToolTrip) && TripForJob(bot))
                    continue;
                bool const trains = hooks[i].training && hooks[i].training(bot);
                if (trains != (kind == StopKind::Training))
                    continue;
            }
            std::optional<TofuBots::Tools::Stopped> const stopped = hooks[i].stop(bot, botAI, byCommand);
            if (!stopped)
                continue;
            any = true;
            TofuBotReport::Say(bot, "Stopped " + stopped->what, stopped->detail);
        }
        // The tool trip of the job that ended.
        if (any && kind != StopKind::Every && TripForJob(bot))
            TofuBots::Tools::DropTrip(bot);
        return any;
    }

    // Stay or Guard, read from the non-combat engine as BotStances.cpp does.
    bool HoldsSpot(PlayerbotAI* botAI)
    {
        if (botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return true;
        return botAI->HasStrategy("hold ground", BOT_STATE_NON_COMBAT) && !botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT);
    }

    void NoteHome(Player* bot, PlayerbotAI* botAI, Work& work)
    {
        work.hasHome = HoldsSpot(botAI);
        work.mapId = bot->GetMapId();
        bot->GetPosition(work.x, work.y, work.z);
        if (!botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return;
        PositionInfo stay = botAI->GetAiObjectContext()->GetValue<PositionMap&>("position")->Get()["stay"];
        if (stay.isSet() && stay.mapId == work.mapId)
        {
            work.x = stay.x;
            work.y = stay.y;
            work.z = stay.z;
        }
    }

    // Every WORK_CHECK_MS on the bot's own update: acts on a movement command, sees jobs begin and end, and keeps a working bot on foot and off the core's follow.
    void CheckWork(Player* bot, PlayerbotAI* botAI)
    {
        ObjectGuid const guid = bot->GetGUID();
        bool const called = TakeCalledAway(guid);
        uint32 const now = getMSTime();
        Work work = GetWork(guid).value_or(Work());
        if (!called && work.checkMs && getMSTimeDiff(work.checkMs, now) < WORK_CHECK_MS)
            return;
        work.checkMs = now;
        if (called)
        {
            StopJobs(bot, botAI, false);
            work.returning = false;
        }
        bool const running = AnyRunning(bot);
        if (running)
        {
            if (!work.running && !work.returning)
                NoteHome(bot, botAI, work);
            work.running = true;
            work.returning = false;
            bool const free = bot->IsAlive() && !bot->IsInFlight() && !bot->GetVehicle() && !bot->IsBeingTeleported() && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL);
            if (free && bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
            {
                bot->GetMotionMaster()->Clear();
                bot->GetMotionMaster()->MoveIdle();
                bot->StopMoving();
                botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().Set(nullptr);
            }
            if (free && !TofuBots::Tools::Fighting(bot) && (!work.footMs || getMSTimeDiff(work.footMs, now) >= FOOT_CHECK_MS))
            {
                work.footMs = now;
                TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            }
        }
        else if (work.running)
        {
            work.running = false;
            work.returning = !called && work.hasHome && HoldsSpot(botAI) && bot->GetMapId() == work.mapId && bot->GetExactDist(work.x, work.y, work.z) > HOME_MARGIN;
            work.returnMs = now;
        }
        else if (work.returning && (bot->GetMapId() != work.mapId || !HoldsSpot(botAI) || getMSTimeDiff(work.returnMs, now) > RETURN_MAX_MS))
            work.returning = false;
        SetWork(guid, work);
    }

    // ---------------------------------------------------------------- triggers and actions

    class TofuToolsJobTrigger : public Trigger
    {
    public:
        TofuToolsJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override
        {
            return bot && !TofuBots::Tools::Fighting(bot) && HasJob(bot->GetGUID());
        }
    };

    class TofuBuyToolsAction : public Action
    {
    public:
        TofuBuyToolsAction(PlayerbotAI* botAI) : Action(botAI, ACT_BUY) {}

        bool Execute(Event event) override
        {
            if (!settings.enable || !IsToolsBot(bot, botAI) || event.getOwner() != botAI->GetMaster() || !bot->IsAlive())
                return false;
            if (HasJob(bot->GetGUID()))
            {
                botAI->TellMaster("Already getting tools.");
                return true;
            }
            bool const gathers = std::any_of(TOOLS.begin(), TOOLS.end(), [this](Tool const& tool) { return tool.gathering && bot->HasSkill(tool.skill); });
            if (!gathers)
            {
                botAI->TellMaster("No gathering skill, so no tool to get.");
                return true;
            }
            std::vector<Tool> const missing = MissingTools(bot, 0);
            if (missing.empty())
            {
                botAI->TellMaster("Has every gathering tool it needs.");
                return true;
            }
            if (bot->IsInCombat())
            {
                TofuBotReport::Say(bot, "Cannot buy tools, in combat");
                return true;
            }
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::ToolTrip);
            StartJob(bot, 0, missing);
            return true;
        }
    };

    // Re-Buff is no job and no task the controller watches.
    bool EndRebuff(Player* bot, PlayerbotAI* botAI)
    {
        if (!botAI->forceRebuff.IsPending())
            return false;
        botAI->forceRebuff.End();
        TofuBotReport::Say(bot, "Stopped re-buffing");
        return true;
    }

    class TofuStopProfessionAction : public Action
    {
    public:
        TofuStopProfessionAction(PlayerbotAI* botAI) : Action(botAI, ACT_STOP) {}

        bool Execute(Event event) override
        {
            if (!IsToolsBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            if (!StopJobs(bot, botAI, true))
                botAI->TellMaster("Not busy with a profession.");
            return true;
        }
    };

    // "stop": every job, and every other task the controller knows (BotController.h).
    class TofuStopAction : public Action
    {
    public:
        TofuStopAction(PlayerbotAI* botAI) : Action(botAI, ACT_STOP_ALL) {}

        bool Execute(Event event) override
        {
            if (!IsToolsBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            bool const rested = TofuBots::Tools::JobRuns(bot, TofuBots::Tools::Job::Rest); // a silent one says nothing
            bool const jobs = StopJobs(bot, botAI, false); // not even the sell trip that "stop fishing" ends with
            bool const others = TofuBots::Controller::StopOtherTasks(bot, botAI);
            bool const buffs = EndRebuff(bot, botAI);
            bool const unstuck = TakeUnstuck(bot->GetGUID());
            if (!jobs && !others && !buffs)
                TofuBotReport::Say(bot, rested ? "Stopped resting" : unstuck ? "Stopped" : "Nothing to stop");
            return true;
        }
    };

    // "stop training" and "stop action".
    class TofuStopKindAction : public Action
    {
    public:
        TofuStopKindAction(PlayerbotAI* botAI, std::string const& name, StopKind kind) : Action(botAI, name), kind(kind) {}

        bool Execute(Event event) override
        {
            if (!IsToolsBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            bool stopped = StopJobs(bot, botAI, true, TofuBots::Tools::Job::Count, kind);
            if (kind == StopKind::Action)
            {
                if (TakeUnstuck(bot->GetGUID()))
                {
                    if (!stopped)
                        TofuBotReport::Say(bot, "Stopped casting");
                    stopped = true;
                }
                if (EndRebuff(bot, botAI))
                    stopped = true;
            }
            // A craft, enchant, or gathering cast of its own; training's casts are left alone.
            if (kind == StopKind::Action && !stopped && !bot->IsInCombat() && !AnyRunning(bot) && bot->IsNonMeleeSpellCast(false))
            {
                bot->InterruptNonMeleeSpells(false);
                TofuBotReport::Say(bot, "Stopped casting");
                stopped = true;
            }
            if (!stopped)
                botAI->TellMaster(kind == StopKind::Training ? "Not training." : "Nothing to stop.");
            return true;
        }

    private:
        StopKind kind;
    };

    class TofuWorkReturnTrigger : public Trigger
    {
    public:
        TofuWorkReturnTrigger(PlayerbotAI* botAI) : Trigger(botAI, RETURN) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || TofuBots::Tools::Fighting(bot))
                return false;
            std::optional<Work> const work = GetWork(bot->GetGUID());
            return work && work->returning;
        }
    };

    class TofuWorkReturnAction : public MovementAction
    {
    public:
        TofuWorkReturnAction(PlayerbotAI* botAI) : MovementAction(botAI, RETURN) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<Work> work = GetWork(bot->GetGUID());
            if (!work || !work->returning || bot->GetMapId() != work->mapId)
                return false;
            if (bot->GetExactDist(work->x, work->y, work->z) > HOME_MARGIN)
            {
                MoveTo(work->mapId, work->x, work->y, work->z);
                return true;
            }
            work->returning = false;
            SetWork(bot->GetGUID(), *work);
            return true;
        }
    };

    // Looks in the guild bank, goes to the vault when it has something for it, then walks to each stop's vendor and buys there.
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
            if (bot->GetMapId() != job->mapId)
                return FailAll(*job, "left the map");
            if (bot->IsNonMeleeSpellCast(false))
                return true;
            switch (job->phase)
            {
                case Phase::LookWait:
                    return Look(*job);
                case Phase::ToVault:
                    return ToVault(*job);
                case Phase::TakeWait:
                    return Take(*job);
                case Phase::Vendors:
                    break;
            }
            return Shop(*job);
        }

    private:
        bool Waited(ToolJob const& job) const { return getMSTimeDiff(job.askedMs, getMSTime()) > BANK_WAIT_MS; }

        bool Vendors(ToolJob& job)
        {
            if (OnlyBankOnly(Without(bot, job.tools)))
                EndJob(bot, job);
            else
                GoToVendors(bot, job);
            return true;
        }

        bool Look(ToolJob& job)
        {
            std::optional<BankAnswer> const answer = TakeAnswer(bot->GetGUID());
            if (!answer)
                return Waited(job) ? Vendors(job) : true;
            // Gold for what the bank does not have, from the bank too when the bot has too little.
            std::vector<uint32> unreachable;
            uint64 cost = 0;
            for (Stop const& stop : PlanStops(bot, ToBuy(bot, job), unreachable))
                for (uint32 item : stop.items)
                    if (std::find(answer->items.begin(), answer->items.end(), item) == answer->items.end())
                        cost += PriceOf(item);
            job.gold = cost > bot->GetMoney() && cost - bot->GetMoney() <= answer->gold ? static_cast<uint32>(cost - bot->GetMoney()) : 0;
            if (answer->items.empty() && !job.gold)
                return Vendors(job);
            job.phase = Phase::ToVault;
            job.startMs = getMSTime();
            job.timeoutMs = TripTimeout(bot->GetExactDist(job.vault.x, job.vault.y, job.vault.z));
            SetJob(bot->GetGUID(), job);
            return true;
        }

        bool ToVault(ToolJob& job)
        {
            if (bot->GetExactDist(job.vault.x, job.vault.y, job.vault.z) > INTERACTION_DISTANCE - 1.0f)
            {
                if (getMSTimeDiff(job.startMs, getMSTime()) > job.timeoutMs)
                    return Vendors(job);
                MoveTo(job.mapId, job.vault.x, job.vault.y, job.vault.z);
                return true;
            }
            bot->StopMoving();
            AskBank(bot->GetGUID(), { job.tools, true, job.gold });
            job.phase = Phase::TakeWait;
            job.askedMs = getMSTime();
            SetJob(bot->GetGUID(), job);
            return true;
        }

        bool Take(ToolJob& job)
        {
            std::optional<BankAnswer> const answer = TakeAnswer(bot->GetGUID());
            if (!answer && !Waited(job))
                return true;
            if (answer)
                job.got.insert(job.got.end(), answer->items.begin(), answer->items.end());
            return Vendors(job);
        }

        bool Shop(ToolJob& job)
        {
            if (job.stops.empty())
                return Finish(job);
            Stop& stop = job.stops.front();
            if (getMSTimeDiff(job.startMs, getMSTime()) > job.timeoutMs)
                return FailAll(job, "could not reach the vendor in time");

            if (bot->GetExactDist(stop.vendor.x, stop.vendor.y, stop.vendor.z) > ARRIVE_DISTANCE)
            {
                if (!MoveTo(job.mapId, stop.vendor.x, stop.vendor.y, stop.vendor.z) && !IsMovingAllowed())
                    return FailAll(job, "cannot move right now");
                return true;
            }

            Creature* vendor = FindVendor(stop.vendor);
            if (!vendor)
            {
                FailStop(job, stop, "the vendor is not there");
                return NextStop(job);
            }
            if (!bot->IsWithinDistInMap(vendor, INTERACTION_DISTANCE))
            {
                if (!MoveTo(vendor, INTERACTION_DISTANCE - 1.0f) && !IsMovingAllowed())
                    return FailAll(job, "cannot move right now");
                return true;
            }

            bot->StopMoving();
            Buy(vendor, stop, job);
            return NextStop(job);
        }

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
                    job.failed.emplace_back(item, vendor->GetName() + " does not sell it");
                    continue;
                }
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
                if (proto && proto->BuyPrice > 0 && bot->GetMoney() < static_cast<uint32>(proto->BuyPrice))
                {
                    job.failed.emplace_back(item, "needs " + ChatHelper::formatMoney(static_cast<uint32>(proto->BuyPrice - bot->GetMoney())) + " more");
                    continue;
                }
                ItemPosCountVec room;
                if (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, room, item, 1) != EQUIP_ERR_OK)
                {
                    job.failed.emplace_back(item, "bags full");
                    continue;
                }
                bot->BuyItemFromVendorSlot(vendor->GetGUID(), *slot, item, 1, NULL_BAG, NULL_SLOT);
                if (bot->HasItemCount(item, 1, false))
                    job.got.push_back(item);
                else
                    job.failed.emplace_back(item, vendor->GetName() + " would not sell it");
            }
        }

        void FailStop(ToolJob& job, Stop const& stop, std::string const& reason)
        {
            for (uint32 item : stop.items)
                job.failed.emplace_back(item, reason);
        }

        bool FailAll(ToolJob& job, std::string const& reason)
        {
            if (job.stops.empty())
                for (uint32 item : ToBuy(bot, job))
                    job.failed.emplace_back(item, reason);
            for (Stop const& stop : job.stops)
                FailStop(job, stop, reason);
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
            EndJob(bot, job);
            return true;
        }
    };

    // While a job holds the bot: no movement mode, no riding along, and, out of combat, no fights, spells, meals, or loot of its own. Commands run.
    class TofuWorkMultiplier : public Multiplier
    {
    public:
        TofuWorkMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, MULTIPLIER_NAME) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;
            std::optional<Work> const work = GetWork(bot->GetGUID());
            if (!work || (!work->running && bot->IsInCombat()))
                return 1.0f;
            std::string const name = action->getName();
            if (OWN_MOVES.count(name) || dynamic_cast<ReturnToStayPositionAction*>(action))
                return 0.0f;
            if (!work->running || TofuBots::Tools::Fighting(bot))
                return 1.0f;
            if (ATTACK_COMMANDS.count(name) || name.compare(0, 9, "tofu mark") == 0 || name.compare(0, 8, "tofu tag") == 0)
                return 1.0f;
            if (OWN_ERRANDS.count(name) || dynamic_cast<AttackAction*>(action) || dynamic_cast<CastSpellAction*>(action))
                return 0.0f;
            return 1.0f;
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
            triggers.push_back(new TriggerNode(CMD_STOP_ALL, { NextAction(ACT_STOP_ALL, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_STOP, { NextAction(ACT_STOP, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_STOP_TRAINING, { NextAction(ACT_STOP_TRAINING, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_STOP_ACTION, { NextAction(ACT_STOP_ACTION, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
            triggers.push_back(new TriggerNode(RETURN, { NextAction(RETURN, ACTION_MOVE + 9.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuWorkMultiplier(botAI)); }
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
            creators[CMD_STOP_ALL] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_STOP_ALL); };
            creators[CMD_STOP] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_STOP); };
            creators[CMD_STOP_TRAINING] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_STOP_TRAINING); };
            creators[CMD_STOP_ACTION] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_STOP_ACTION); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuToolsJobTrigger(botAI); };
            creators[RETURN] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuWorkReturnTrigger(botAI); };
        }
    };

    class TofuToolsActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuToolsActionContext()
        {
            creators[ACT_BUY] = [](PlayerbotAI* botAI) -> Action* { return new TofuBuyToolsAction(botAI); };
            creators[ACT_STOP_ALL] = [](PlayerbotAI* botAI) -> Action* { return new TofuStopAction(botAI); };
            creators[ACT_STOP] = [](PlayerbotAI* botAI) -> Action* { return new TofuStopProfessionAction(botAI); };
            creators[ACT_STOP_TRAINING] = [](PlayerbotAI* botAI) -> Action* { return new TofuStopKindAction(botAI, ACT_STOP_TRAINING, StopKind::Training); };
            creators[ACT_STOP_ACTION] = [](PlayerbotAI* botAI) -> Action* { return new TofuStopKindAction(botAI, ACT_STOP_ACTION, StopKind::Action); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuToolsJobAction(botAI); };
            creators[RETURN] = [](PlayerbotAI* botAI) -> Action* { return new TofuWorkReturnAction(botAI); };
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

void TofuBots::Tools::RegisterJob(Job job, JobHooks const& jobHooks)
{
    hooks[static_cast<size_t>(job)] = jobHooks;
}

bool TofuBots::Tools::Working(Player* bot)
{
    return bot && GetWork(bot->GetGUID()).has_value();
}

void TofuBots::Tools::StopOthers(Player* bot, PlayerbotAI* botAI, Job except)
{
    StopJobs(bot, botAI, false, except);
}

TofuBots::Tools::ToolState TofuBots::Tools::Need(Player* bot, uint32 skill, std::string& why)
{
    auto takeOutcome = [&]() -> std::optional<ToolState>
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto itr = outcomes.find(bot->GetGUID());
        if (itr == outcomes.end())
            return std::nullopt;
        Outcome const outcome = itr->second;
        outcomes.erase(itr);
        if (outcome.skill != skill)
            return std::nullopt;
        // An old success says nothing about a tool lost since.
        if (outcome.why.empty() && !OnlyBankOnly(MissingTools(bot, skill)))
            return std::nullopt;
        why = outcome.why;
        return why.empty() ? ToolState::Ready : ToolState::Missing;
    };
    if (HasJob(bot->GetGUID()))
        return ToolState::Fetching;
    if (std::optional<ToolState> const state = takeOutcome())
        return *state;
    std::vector<Tool> const missing = MissingTools(bot, skill);
    if (missing.empty())
        return ToolState::Ready;
    StartJob(bot, skill, missing);
    if (HasJob(bot->GetGUID()))
        return ToolState::Fetching;
    return takeOutcome().value_or(ToolState::Missing);
}

bool TofuBots::Tools::Fighting(Player* bot)
{
    return bot->IsInCombat() || TofuBots::Orders::Attacking(bot);
}

void TofuBots::Tools::DropTrip(Player* bot)
{
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto itr = jobs.find(bot->GetGUID());
        if (itr != jobs.end() && !itr->second.skill)
            return; // "buy tools" is a job of its own
    }
    DropJob(bot->GetGUID());
}

bool TofuBots::Tools::JobRuns(Player* bot, Job job)
{
    JobHooks const& hook = hooks[static_cast<size_t>(job)];
    return hook.running && hook.running(bot);
}

void TofuBots::Tools::EndQuietly(Player* bot, PlayerbotAI* botAI, Job job)
{
    JobHooks const& hook = hooks[static_cast<size_t>(job)];
    if (hook.stop)
        hook.stop(bot, botAI, false);
    if (TripForJob(bot))
        DropTrip(bot);
}

void TofuBots::Tools::HomeMoved(Player* bot, uint32 mapId, float x, float y, float z)
{
    for (JobHooks const& hook : hooks)
        if (hook.moved)
            hook.moved(bot);
    std::lock_guard<std::mutex> guard(workLock);
    auto itr = works.find(bot->GetGUID());
    if (itr == works.end())
        return;
    itr->second.mapId = mapId;
    itr->second.x = x;
    itr->second.y = y;
    itr->second.z = z;
}

bool TofuBots::Tools::Fetching(Player* bot)
{
    return bot && HasJob(bot->GetGUID());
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
        ProcessAsks();
        if (registered)
        {
            AppendAll();
            return;
        }
        registered = true;
        TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::ToolTrip, { [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/) -> std::optional<TofuBots::Tools::Stopped>
        {
            std::optional<ToolJob> const job = GetJob(bot->GetGUID());
            DropJob(bot->GetGUID());
            // A trip for another job: that job says it stopped.
            if (!job || job->skill)
                return std::nullopt;
            return TofuBots::Tools::Stopped{ "getting tools", "" };
        } });
        TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Training, [](Player* bot) { return TofuBots::Tools::JobRuns(bot, TofuBots::Tools::Job::Training); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Training); }, true);
        TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Fishing, [](Player* bot) { return TofuBots::Tools::JobRuns(bot, TofuBots::Tools::Job::Fishing); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Fishing); }, true);
        TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Gathering, [](Player* bot) { return TofuBots::Tools::JobRuns(bot, TofuBots::Tools::Job::Harvest); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Harvest); }, true);
        TofuBots::Controller::RegisterTask(TofuBots::Model::Task::RideShop, [](Player* bot) { return TofuBots::Tools::JobRuns(bot, TofuBots::Tools::Job::RideShop); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::RideShop); }, true);
        TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Tools, [](Player* bot) { return TofuBots::Tools::JobRuns(bot, TofuBots::Tools::Job::ToolTrip) && !TripForJob(bot); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::ToolTrip); }, true);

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
        std::call_once(vendorCacheOnce, BuildVendorCache);
        LOG_INFO("module", "TofuBotsAdjustments: profession jobs as overrides enabled (stop profession, or any movement command, ends them; tools from the bags, the own bank, the guild bank, then vendors within {} yards on the bot's map; buy tools {}).", static_cast<uint32>(settings.searchRange), settings.enable ? "on" : "off");
    }

private:
    static void AppendAll()
    {
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

    bool registered = false;
};

class TofuBotTools_PlayerScript : public PlayerScript
{
public:
    TofuBotTools_PlayerScript() : PlayerScript("TofuBotTools_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) {}

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!player || !player->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI)
            return;
        Player* master = botAI->GetMaster();
        if (!master || master == player || !TofuBots::IsClientPlayer(master))
        {
            DropWork(player->GetGUID()); // its player is gone (an autonomous alt on its own again): nothing holds it any more
            return;
        }
        if (IsToolsBot(player, botAI))
            CheckWork(player, botAI);
        else
            DropWork(player->GetGUID());
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        DropJob(player->GetGUID());
        DropWork(player->GetGUID());
    }

    using PlayerScript::OnPlayerCanUseChat; // keep the base overloads visible

    // The master's movement commands are only noted, never blocked.
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Player* receiver) override
    {
        if (player && receiver && TofuBots::Orders::IsMoveCommand(msg))
            CallAway(player, receiver);
        if (player && receiver && msg == CMD_STOP_ALL)
            Unstick(player, receiver);
        if (player && receiver && msg == CMD_STOP_ACTION)
            StopOrderedCast(player, receiver);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Group* group) override
    {
        if (player && group && TofuBots::Orders::IsMoveCommand(msg))
            for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
                CallAway(player, itr->GetSource());
        if (player && group && msg == CMD_STOP_ALL)
            for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
                Unstick(player, itr->GetSource());
        if (player && group && msg == CMD_STOP_ACTION)
            for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
                StopOrderedCast(player, itr->GetSource());
        return true;
    }
};

void AddSC_tofubots_tools()
{
    new TofuBotTools_WorldScript();
    new TofuBotTools_PlayerScript();
}
