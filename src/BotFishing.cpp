/*
 * mod-tofubots-adjustments (Tofu Worldview): fishing for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * Whisper or party chat commands from the bot's master:
 * - "fish train" (TofuBot's Fish; playerbots splits the whisper at its last space, so this is "fish" with the parameter "train"): fishes and trains Fishing, hands off (toggle "fishing training", value "1"). One loop per bot checks, in order: Fishing and Auto-Fishing known; a pole (TofuBots::Tools: bags, own bank, guild bank, then a vendor); below 450 the next rank (to the nearest fishing trainer within Fishing.TrainRange; short of gold, to the nearest guild vault, else it asks its master); the bags (opens unlocked loot items such as junk boxes, then sells junk and deposits when fewer than 2 slots are free); and water (where it stands, its last spot, or the nearest shore within Fishing.WaterRange). At 450 it goes on as plain fish. Anything it cannot do ends it with the reason. Skill-ups and loot wake the loop at once.
 * - "fish": the same loop without the rank steps (value "fish"). Repeating it while the loop runs changes nothing.
 * - "stop fishing" (and "stop profession"): ends the loop and puts the stored weapons back; a bot still holding a pole afterwards (no record, weapons gone, or the pole was on before) puts on its best weapons from its bags with the stock gear pick (EquipUpgradeAction). Then, with a friendly vendor or a guild bank within Fishing.ServiceRange, it walks there, sells its junk and deposits its items by mod-autonomous-altbots' multibox rules (TofuAutonomousAlt::SellJunk and DepositToGuildBank).
 * The loop is an override of the bot's stance and movement mode (Chris, 2026-12-22; BotTools.h): it changes no strategy, a movement command of the master (Follow included, also with the buff on) ends it without the sell trip, and afterwards the bot follows, or walks back to its Stay or Guard spot.
 * While it fishes it holds a fishing pole (the weapons it took off are stored in tofubots_bot_toggles, toggle "fishing gear"; a bot already holding a pole stores "0:0", put its best weapons back) and casts mod-autofish's Auto-Fishing (900020) again whenever the buff Fishing the Day Away... (900021) ends. While that record exists, the sale and deposit (the loop's bag trips, the trip after stop fishing, and mod-autonomous-altbots' own when the player opens a vendor or guild bank) skip the put-away weapons and every other weapon, shield, or off-hand item of common quality or better (TofuAutonomousAlt::SetHeldItemCheck), and multiplier "tofu fishing" keeps stock "equip upgrades packet action" from swapping the pole for a weapon.
 * Trigger "tofu fishing restore" puts the stored weapons back when the bot is in combat (the loop goes on after the fight), or when no loop runs.
 *
 * No playerbots file is edited: the strategy "tofu fishing", its triggers, and its actions are registered into the ten class registries on the first world tick (only when TofuBotsAdjustments.Fishing.Enable is 1 at startup), and "+tofu fishing" is appended to playerbots' CombatStrategies and NonCombatStrategies every tick so it survives strategy resets. Random bots are built from the RandomBot lists and never get it.
 */

#include "CellImpl.h"
#include "DBCStores.h"
#include "Config.h"
#include "Creature.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "ItemPackets.h"
#include "LootMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Trainer.h"
#include "Spell.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "ChatHelper.h"
#include "EquipAction.h"
#include "Event.h"
#include "FishingAction.h"
#include "MovementActions.h"
#include "Multiplier.h"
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

#include "BotContainers.h"
#include "BotToggles.h"
#include "BotTools.h"
#include "TofuAutonomousAlt.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <list>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// The playerbots fork's water and land test (FishingAction.cpp; FindWaterRadial uses it). Not in its header; same signature, linked from the playerbots library.
float HasFishableWaterOrLand(float x, float y, float z, Map* map, uint32 phaseMask, bool checkForLand);

namespace
{
    std::string const STRATEGY_NAME = "tofu fishing";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;

    std::string const CMD_FISH = "fish";
    std::string const CMD_STOP = "stop fishing";
    std::string const ACT_FISH = "tofu fish";
    std::string const ACT_STOP = "tofu stop fishing";
    std::string const RESTORE = "tofu fishing restore";
    std::string const SERVICE = "tofu fishing service";                       // walk to a vendor and a guild bank after fishing
    std::string const TRAIN = "tofu fishing train";                           // fish train: the loop (checks, trips, fishing)
    std::string const PARAM_TRAIN = "train";
    std::string const TRAIN_TOGGLE = "fishing training";                      // the fishing loop is on: value "1" for fish train, PLAIN_LOOP for plain fish and at 450
    std::string const PLAIN_LOOP = "fish";                                     // TRAIN_TOGGLE value of plain fish (no rank steps)
    std::string const MULTIPLIER_NAME = "tofu fishing";
    std::string const EQUIP_UPGRADES_ACTION = "equip upgrades packet action"; // stock: swaps in "better" gear now and then, which would take the pole off
    std::string const GEAR_TOGGLE = "fishing gear";                           // value "<main hand item GUID low>:<off hand item GUID low>", 0 for an empty slot

    // Owned by mod-autofish (registry 900020 to 900029).
    constexpr uint32 SPELL_AUTO_FISHING = 900020;
    constexpr uint32 SPELL_FISHING_BUFF = 900021;

    // Where the cast can land: stock FishingAction's MIN_DISTANCE_TO_WATER and MAX_DISTANCE_TO_WATER (playerbots fork c84a3f3).
    constexpr float WATER_MIN_DISTANCE = 10.0f;
    constexpr float WATER_MAX_DISTANCE = 20.0f;
    constexpr float WATER_SEARCH_STEP = 2.5f;
    constexpr int WATER_DIRECTIONS = 32;
    constexpr int32 RESTORE_INTERVAL_MS = 1000;
    constexpr uint32 SERVICE_BASE_MS = 30 * IN_MILLISECONDS;
    constexpr float SERVICE_WALK_SPEED = 7.0f;         // yards per second on foot, for the trip timeout
    constexpr uint32 BANK_RESULT_WAIT_MS = 5 * IN_MILLISECONDS;
    constexpr float RESUME_DISTANCE = 2.0f;            // the fishing loop: within this of a spot counts as there
    constexpr uint32 LOOP_CHECK_MS = 5000;             // fish train: the loop checks this often without a skill-up or loot
    constexpr uint32 BAG_MARGIN = 2;                   // the fishing loop: fewer free bag slots than this starts the bag trip (a catch can be 2 items)
    constexpr int SHORE_DIRECTIONS = 32;
    constexpr uint32 SHORE_MAX_WATER_POINTS = 64;      // water points tried per shore search
    constexpr uint32 MAX_CAST_FAILS = 3;               // fish train: spots in a row where Auto-Fishing would not start
    constexpr uint32 FISHING_MAX_SKILL = 450;          // Grand Master: nothing left to learn
    constexpr uint32 RANK_LEARN_MARGIN = 25;           // a rank can be learned 25 points below the current rank's cap (trainer list 97: 50, 125, 200, 275, 350)
    constexpr uint32 TRAIN_RETRY_MS = 5 * MINUTE * IN_MILLISECONDS; // fish train: try a failed step again after this
    constexpr uint32 MAX_RANK_TRIP_FAILS = 2;                        // fish train: failed rank trips before it stops with the reason
    constexpr float TRAIN_ARRIVE_DISTANCE = 30.0f;     // from a trainer's or vault's spawn point: look for it
    constexpr float TRAIN_FIND_RANGE = 60.0f;          // around that point
    constexpr uint32 TRIP_BASE_MS = 60 * IN_MILLISECONDS;

    struct Settings
    {
        bool enable = false;
        float serviceRange = 50.0f; // vendor and guild bank within this many yards of the bot when fishing stops (0 = off)
        float trainRange = 1500.0f; // fish train: fishing trainer, guild vault, and vendor within this many yards of the bot, on its map
        float waterRange = 100.0f;  // fish train: water within this many yards of the bot
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Fishing.Enable", false);
        s.serviceRange = std::max(0.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Fishing.ServiceRange", 50.0f));
        s.trainRange = std::max(10.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Fishing.TrainRange", 1500.0f));
        s.waterRange = std::clamp(sConfigMgr->GetOption<float>("TofuBotsAdjustments.Fishing.WaterRange", 100.0f), 20.0f, 300.0f);
        settings = s;
    }

    bool IsFishingBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!settings.enable || !bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    // The master, when the command came from him and this bot obeys fishing commands; nullptr otherwise.
    Player* CommandingMaster(Player* bot, PlayerbotAI* botAI, Event& event)
    {
        if (!IsFishingBot(bot, botAI))
            return nullptr;
        Player* master = botAI->GetMaster();
        return event.getOwner() == master ? master : nullptr;
    }

    bool IsFishingPole(Item* item)
    {
        ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
        return proto && proto->Class == ITEM_CLASS_WEAPON && proto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE;
    }

    std::vector<Item*> BagItems(Player* bot)
    {
        std::vector<Item*> items;
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                items.push_back(item);
        for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            if (Bag* container = bot->GetBagByPos(bag))
                for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                    if (Item* item = container->GetItemByPos(static_cast<uint8>(slot)))
                        items.push_back(item);
        return items;
    }

    std::string EquipErrorText(InventoryResult result)
    {
        switch (result)
        {
            case EQUIP_ERR_CANT_EQUIP_LEVEL_I:
                return "my level is too low";
            case EQUIP_ERR_CANT_EQUIP_SKILL:
            case EQUIP_ERR_NO_REQUIRED_PROFICIENCY:
            case EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM:
            case EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM2:
                return "I cannot use it";
            case EQUIP_ERR_YOU_ARE_DEAD:
                return "I am dead";
            case EQUIP_ERR_NOT_IN_COMBAT:
            case EQUIP_ERR_NOT_DURING_ARENA_MATCH:
                return "not right now";
            default:
                return "equip error " + std::to_string(static_cast<uint32>(result));
        }
    }

    // Equips an item from the bags through the client's auto-equip handler, so the core's checks and the OnPlayerCanEquipItem hooks run as for a player.
    void AutoEquip(Player* bot, Item* item)
    {
        WorldPacket packet(CMSG_AUTOEQUIP_ITEM, 2);
        packet << item->GetBagSlot() << item->GetSlot();
        WorldPackets::Item::AutoEquipItem autoEquip(std::move(packet));
        autoEquip.Read();
        bot->GetSession()->HandleAutoEquipItemOpcode(autoEquip);
    }

    // Puts an item into one equipment slot through the client's handler (Player::SwapItem); what was there goes to the item's old place.
    void EquipToSlot(Player* bot, Item* item, uint8 slot)
    {
        WorldPacket packet(CMSG_AUTOEQUIP_ITEM_SLOT, 9);
        packet << item->GetGUID() << slot;
        WorldPackets::Item::AutoEquipItemSlot autoEquip(std::move(packet));
        autoEquip.Read();
        bot->GetSession()->HandleAutoEquipItemSlotOpcode(autoEquip);
    }

    struct StoredGear
    {
        bool stored = false;
        ObjectGuid::LowType mainHand = 0;
        ObjectGuid::LowType offHand = 0;
    };

    StoredGear GetStoredGear(Player* bot)
    {
        StoredGear gear;
        std::string const value = TofuBots::Toggles::GetValue(bot->GetGUID().GetCounter(), GEAR_TOGGLE);
        size_t const colon = value.find(':');
        if (colon == std::string::npos)
            return gear;
        gear.stored = true;
        gear.mainHand = static_cast<ObjectGuid::LowType>(std::strtoul(value.substr(0, colon).c_str(), nullptr, 10));
        gear.offHand = static_cast<ObjectGuid::LowType>(std::strtoul(value.substr(colon + 1).c_str(), nullptr, 10));
        return gear;
    }

    void StoreGear(Player* bot, Item* mainHand, Item* offHand)
    {
        std::string const value = std::to_string(mainHand ? mainHand->GetGUID().GetCounter() : 0) + ":" + std::to_string(offHand ? offHand->GetGUID().GetCounter() : 0);
        TofuBots::Toggles::SetValue(bot->GetGUID().GetCounter(), GEAR_TOGGLE, value);
    }

    bool HasStoredGear(Player* bot)
    {
        return bot && TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), GEAR_TOGGLE);
    }

    // TofuAutonomousAlt held-item test (registered on the first world tick): while a bot has a fishing gear record, mod-autonomous-altbots' multibox sale and guild bank deposit leave alone the weapons it recorded, and every other weapon, shield, or off-hand item of common quality or better in its bags, since with a "0:0" record (or a recorded weapon gone) the stock gear pick puts the best of those on when fishing ends. Any thread (the toggles take their own lock).
    bool IsHeldForFishing(Player* bot, Item* item)
    {
        StoredGear const gear = GetStoredGear(bot);
        if (!gear.stored)
            return false;
        ObjectGuid::LowType const low = item->GetGUID().GetCounter();
        if ((gear.mainHand && low == gear.mainHand) || (gear.offHand && low == gear.offHand))
            return true;
        ItemTemplate const* proto = item->GetTemplate();
        if (!proto || proto->Quality == ITEM_QUALITY_POOR)
            return false;
        return proto->Class == ITEM_CLASS_WEAPON || proto->InventoryType == INVTYPE_SHIELD || proto->InventoryType == INVTYPE_HOLDABLE;
    }

    Item* FindOwnItem(Player* bot, ObjectGuid::LowType low)
    {
        return low ? bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(low)) : nullptr;
    }

    std::string ItemNames(std::vector<std::string> const& names)
    {
        if (names.empty())
            return "";
        if (names.size() == 1)
            return names[0];
        return names[0] + " and " + names[1];
    }

    // Puts the stored weapons back (the main hand into its slot, the pole goes to the main hand's place in the bags; then the off hand) and forgets them. When a fishing pole is still in the main hand afterwards (nothing was stored for it, a stored weapon is gone, or the pole was on before "fish"), the stock gear pick puts the best weapons from the bags on. With force, this also runs with nothing stored. Returns the text to say, or "" when nothing was stored and force is false.
    std::string RestoreGear(Player* bot, PlayerbotAI* botAI, bool force)
    {
        StoredGear const gear = GetStoredGear(bot);
        if (!gear.stored && !force)
            return "";
        TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), GEAR_TOGGLE, false);

        Item* mainHand = FindOwnItem(bot, gear.mainHand);
        Item* offHand = FindOwnItem(bot, gear.offHand);
        std::vector<std::string> back;
        if (mainHand && !mainHand->IsEquipped())
        {
            EquipToSlot(bot, mainHand, EQUIPMENT_SLOT_MAINHAND);
            if (mainHand->IsEquipped())
                back.push_back(ChatHelper::FormatItem(mainHand->GetTemplate()));
        }
        if (offHand && !offHand->IsEquipped())
        {
            EquipToSlot(bot, offHand, EQUIPMENT_SLOT_OFFHAND);
            if (offHand->IsEquipped())
                back.push_back(ChatHelper::FormatItem(offHand->GetTemplate()));
        }

        if (botAI && IsFishingPole(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND)))
        {
            Item* beforeMain = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
            Item* beforeOff = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
            // Twice: an off hand only fits once the two-handed pole is out of the main hand.
            EquipUpgradeAction(botAI).Execute(Event());
            EquipUpgradeAction(botAI).Execute(Event());
            Item* afterMain = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
            Item* afterOff = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
            if (afterMain && afterMain != beforeMain && back.size() < 2)
                back.push_back(ChatHelper::FormatItem(afterMain->GetTemplate()));
            if (afterOff && afterOff != beforeOff && back.size() < 2)
                back.push_back(ChatHelper::FormatItem(afterOff->GetTemplate()));
        }

        if (!back.empty())
            return "Put my " + ItemNames(back) + " back on.";
        if (IsFishingPole(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND)))
            return "I have no weapon in my bags to put on.";
        if ((gear.mainHand && !mainHand) || (gear.offHand && !offHand))
            return "I could not find my weapons to put back on.";
        return "My weapons are already on.";
    }

    // Equips a fishing pole when none is in the main hand, storing the weapons it replaced. Returns false with the text to say.
    bool EquipPole(Player* bot, std::string& text)
    {
        Item* mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (IsFishingPole(mainHand))
        {
            // Already holding a pole: nothing to take off, but its best weapons go back on when it stops.
            if (!HasStoredGear(bot))
                StoreGear(bot, nullptr, nullptr);
            return true;
        }

        Item* pole = nullptr;
        InventoryResult result = EQUIP_ERR_ITEM_NOT_FOUND;
        for (Item* item : BagItems(bot))
        {
            if (!IsFishingPole(item))
                continue;
            uint16 dest = 0;
            InventoryResult const check = bot->CanEquipItem(NULL_SLOT, dest, item, true);
            if (check == EQUIP_ERR_OK)
            {
                pole = item;
                result = check;
                break;
            }
            if (!pole)
            {
                pole = item;
                result = check;
            }
        }
        if (!pole)
        {
            text = "I don't have a fishing pole in my bags.";
            return false;
        }
        std::string const poleText = ChatHelper::FormatItem(pole->GetTemplate());
        if (result != EQUIP_ERR_OK)
        {
            text = "I could not equip " + poleText + ": " + EquipErrorText(result) + ".";
            return false;
        }

        // A pole is two-handed, so the off hand goes into the bags; with no room the core mails it away (Player::AutoUnequipOffhandIfNeed).
        Item* offHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
        if (offHand)
        {
            ItemPosCountVec room;
            if (bot->CanStoreItem(NULL_BAG, NULL_SLOT, room, offHand, false) != EQUIP_ERR_OK)
            {
                text = "I could not equip " + poleText + ": my bags have no room for my off hand.";
                return false;
            }
        }

        // Weapons stored by an earlier "fish" that were never put back stay the ones to restore.
        bool const keepEarlier = HasStoredGear(bot);
        AutoEquip(bot, pole);
        if (!pole->IsEquipped())
        {
            text = "I could not equip " + poleText + ".";
            return false;
        }
        if (!keepEarlier)
            StoreGear(bot, mainHand, offHand);
        return true;
    }

    // Turns the bot toward the nearest water its cast can reach. False when it sees none.
    bool FaceWater(Player* bot)
    {
        WorldPosition water = FindWaterRadial(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetMap(), bot->GetPhaseMask(), WATER_MIN_DISTANCE, WATER_MAX_DISTANCE, WATER_SEARCH_STEP, true, WATER_DIRECTIONS);
        if (!water.IsValid())
            return false;
        bot->SetFacingTo(bot->GetAngle(water.GetPositionX(), water.GetPositionY()));
        return true;
    }

    // ---------------------------------------------------------------- after fishing: vendor and guild bank

    // A trip after fishing (Chris, 2026-12-17): sell junk at the nearest friendly vendor, then deposit at the nearest
    // guild bank, each only when one is within Fishing.ServiceRange of where the bot stood (after stop fishing).
    enum class ServicePhase
    {
        Vendor,
        Bank,
        BankWait
    };

    struct ServiceJob
    {
        ServicePhase phase = ServicePhase::Vendor;
        ObjectGuid vendor;
        ObjectGuid bank;
        uint32 startMs = 0;
        uint32 timeoutMs = 0;
        uint32 bankAskedMs = 0;
    };

    struct BankResult
    {
        bool ran = false;
        uint32 deposited = 0;
        uint32 failed = 0;
    };

    // Bots update on their maps' threads, the deposit runs on the world thread: every access takes the lock.
    std::mutex serviceLock;
    std::unordered_map<ObjectGuid, ServiceJob> serviceJobs;
    std::unordered_map<ObjectGuid, ObjectGuid> bankRequests;      // bot -> guild bank object, for the world thread
    std::unordered_map<ObjectGuid, BankResult> bankResults;       // bot -> what the deposit did

    std::optional<ServiceJob> GetServiceJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = serviceJobs.find(guid);
        if (itr == serviceJobs.end())
            return std::nullopt;
        return itr->second;
    }

    bool HasServiceJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        return serviceJobs.count(guid) != 0;
    }

    void SetServiceJob(ObjectGuid guid, ServiceJob const& job)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        serviceJobs[guid] = job;
    }

    void DropServiceJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        serviceJobs.erase(guid);
        bankRequests.erase(guid);
        bankResults.erase(guid);
    }

    void ForgetTraining(ObjectGuid guid);
    bool LoopExists(ObjectGuid guid);

    void ForgetService(ObjectGuid guid)
    {
        ForgetTraining(guid);
        std::lock_guard<std::mutex> guard(serviceLock);
        serviceJobs.erase(guid);
        bankRequests.erase(guid);
        bankResults.erase(guid);
    }

    void QueueBankRequest(ObjectGuid bot, ObjectGuid bank)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        bankRequests[bot] = bank;
        bankResults.erase(bot);
    }

    std::optional<BankResult> TakeBankResult(ObjectGuid bot)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = bankResults.find(bot);
        if (itr == bankResults.end())
            return std::nullopt;
        BankResult const result = itr->second;
        bankResults.erase(itr);
        return result;
    }

    struct FriendlyVendorCheck
    {
        Player* bot;
        float range;
        bool operator()(Creature* creature) const
        {
            return creature->IsAlive() && creature->IsVendor() && !creature->IsHostileTo(bot) && bot->IsWithinDistInMap(creature, range);
        }
    };

    struct GuildBankCheck
    {
        Player* bot;
        float range;
        bool operator()(GameObject* go) const
        {
            return go->GetGoType() == GAMEOBJECT_TYPE_GUILD_BANK && go->isSpawned() && bot->IsWithinDistInMap(go, range);
        }
    };

    Creature* NearestVendor(Player* bot, float range)
    {
        std::list<Creature*> found;
        FriendlyVendorCheck check{ bot, range };
        Acore::CreatureListSearcher<FriendlyVendorCheck> searcher(bot, found, check);
        Cell::VisitObjects(bot, searcher, range);
        Creature* best = nullptr;
        for (Creature* creature : found)
            if (!best || bot->GetExactDistSq(creature) < bot->GetExactDistSq(best))
                best = creature;
        return best;
    }

    GameObject* NearestGuildBank(Player* bot, float range)
    {
        std::list<GameObject*> found;
        GuildBankCheck check{ bot, range };
        Acore::GameObjectListSearcher<GuildBankCheck> searcher(bot, found, check);
        Cell::VisitObjects(bot, searcher, range);
        GameObject* best = nullptr;
        for (GameObject* go : found)
            if (!best || bot->GetExactDistSq(go) < bot->GetExactDistSq(best))
                best = go;
        return best;
    }

    // The trip after "stop fishing": fishing is over, so it follows the automatic behavior switches. Returns false with nothing near to do.
    bool StartService(Player* bot)
    {
        if (settings.serviceRange <= 0.0f || HasServiceJob(bot->GetGUID()))
            return false;
        Creature* vendor = TofuAutonomousAlt::IsAutoBehaviorOn(bot, TofuAutonomousAlt::AutoBehavior::Vendor) ? NearestVendor(bot, settings.serviceRange) : nullptr;
        GameObject* bank = bot->GetGuildId() && TofuAutonomousAlt::IsAutoBehaviorOn(bot, TofuAutonomousAlt::AutoBehavior::GuildBank) ? NearestGuildBank(bot, settings.serviceRange) : nullptr;
        if (!vendor && !bank)
            return false;
        ServiceJob job;
        job.phase = vendor ? ServicePhase::Vendor : ServicePhase::Bank;
        job.vendor = vendor ? vendor->GetGUID() : ObjectGuid::Empty;
        job.bank = bank ? bank->GetGUID() : ObjectGuid::Empty;
        job.startMs = getMSTime();
        // There and back, twice the range on foot, plus slack.
        job.timeoutMs = SERVICE_BASE_MS + static_cast<uint32>(4.0f * settings.serviceRange / SERVICE_WALK_SPEED * IN_MILLISECONDS);
        SetServiceJob(bot->GetGUID(), job);
        return true;
    }

    // World thread: runs the queued guild bank deposits (TofuAutonomousAlt::DepositToGuildBank, mod-autonomous-altbots' rules).
    void ProcessBankRequests()
    {
        std::unordered_map<ObjectGuid, ObjectGuid> requests;
        {
            std::lock_guard<std::mutex> guard(serviceLock);
            requests.swap(bankRequests);
        }
        for (auto const& [botGuid, bankGuid] : requests)
        {
            BankResult result;
            Player* bot = ObjectAccessor::FindPlayer(botGuid);
            GameObject* bank = bot && bot->IsInWorld() ? ObjectAccessor::GetGameObject(*bot, bankGuid) : nullptr;
            if (bank)
                result.ran = TofuAutonomousAlt::DepositToGuildBank(bot, bank, result.deposited, result.failed);
            bool const training = LoopExists(botGuid); // takes serviceLock itself: read before the lock below (a second lock on the same std::mutex deadlocks or throws)
            std::lock_guard<std::mutex> guard(serviceLock);
            if (serviceJobs.count(botGuid) || training)
                bankResults[botGuid] = result;
        }
    }

    // Faces the water and casts Auto-Fishing. False when it cannot (no water in reach, no Auto-Fishing).
    bool CastAutoFishing(Player* bot)
    {
        if (!bot->HasSpell(SPELL_AUTO_FISHING) || !FaceWater(bot))
            return false;
        bot->StopMoving();
        return bot->CastSpell(bot, SPELL_AUTO_FISHING, false) == SPELL_CAST_OK;
    }


    // ---------------------------------------------------------------- fish train: fish and learn each rank to 450

    // The fishing loop runs for fish train and, since plain fish uses it too (Chris, 2026-12-18), for plain fish; TRAIN_TOGGLE says which. It ends at logout (OnPlayerLogout below) and at server start (TofuBots::Toggles::Load).
    bool LoopOn(Player* bot)
    {
        return bot && TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), TRAIN_TOGGLE);
    }

    // fish train (not plain fish): the loop learns each rank; at 450 it becomes plain fish.
    bool LoopTrains(Player* bot)
    {
        return LoopOn(bot) && TofuBots::Toggles::GetValue(bot->GetGUID().GetCounter(), TRAIN_TOGGLE) != PLAIN_LOOP;
    }

    void SetLoopOn(Player* bot, bool train)
    {
        TofuBots::Toggles::SetValue(bot->GetGUID().GetCounter(), TRAIN_TOGGLE, train ? "1" : PLAIN_LOOP);
    }

    void SetLoopOff(Player* bot)
    {
        TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), TRAIN_TOGGLE, false);
    }

    uint32 FishingSkill(Player* bot)
    {
        return bot->HasSkill(SKILL_FISHING) ? bot->GetPureSkillValue(SKILL_FISHING) : 0;
    }

    // Cheap test before any search: no Fishing yet, or the skill within RANK_LEARN_MARGIN of its cap below Grand Master.
    bool RankMayBeReady(Player* bot)
    {
        if (!bot->HasSkill(SKILL_FISHING))
            return true;
        uint32 const cap = bot->GetPureMaxSkillValue(SKILL_FISHING);
        return cap < FISHING_MAX_SKILL && bot->GetPureSkillValue(SKILL_FISHING) + RANK_LEARN_MARGIN >= cap;
    }

    // The spell a trainer spell teaches: the target of its learn effect, else the spell itself.
    uint32 LearnedSpell(uint32 trainerSpellId)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(trainerSpellId);
        if (!info)
            return 0;
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.IsEffect(SPELL_EFFECT_LEARN_SPELL) && effect.TriggerSpell)
                return effect.TriggerSpell;
        return trainerSpellId;
    }

    bool IsFishingRank(uint32 spellId)
    {
        SkillLineAbilityMapBounds const bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        for (auto itr = bounds.first; itr != bounds.second; ++itr)
            if (itr->second->SkillLine == SKILL_FISHING)
                return true;
        return false;
    }

    std::string RankText(uint32 learnedSpell)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(learnedSpell);
        std::string const rank = info && info->Rank[0] ? info->Rank[0] : "";
        return rank.empty() ? "the next Fishing rank" : rank + " Fishing";
    }

    // Spawn lists, built once: fishing trainers (a creature whose trainer list teaches a Fishing rank) and guild vaults, by map, outside instances.
    struct TrainerSpawn
    {
        uint32 entry = 0;
        uint32 faction = 0;
        float x = 0.0f, y = 0.0f, z = 0.0f;
    };

    struct VaultSpawn
    {
        uint32 entry = 0;
        float x = 0.0f, y = 0.0f, z = 0.0f;
    };

    struct VendorSpawn
    {
        uint32 entry = 0;
        uint32 faction = 0;
        float x = 0.0f, y = 0.0f, z = 0.0f;
    };

    std::unordered_map<uint32, std::vector<TrainerSpawn>> trainersByMap;
    std::unordered_map<uint32, std::vector<VendorSpawn>> vendorsByMap;
    std::unordered_map<uint32, std::vector<VaultSpawn>> vaultsByMap;
    std::once_flag spawnCacheOnce;

    bool TeachesFishing(uint32 entry)
    {
        Trainer::Trainer* trainer = sObjectMgr->GetTrainer(entry);
        if (!trainer)
            return false;
        for (Trainer::Spell const& spell : trainer->GetSpells())
            if (uint32 const learned = LearnedSpell(spell.SpellId))
                if (IsFishingRank(learned))
                    return true;
        return false;
    }

    void BuildSpawnCache()
    {
        std::unordered_map<uint32, bool> fishingEntry;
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
            if (creatureTemplate->npcflag & UNIT_NPC_FLAG_VENDOR)
            {
                vendorsByMap[data.mapid].push_back({ data.id, creatureTemplate->faction, data.posX, data.posY, data.posZ });
                ++vendors;
            }
            if (!(creatureTemplate->npcflag & UNIT_NPC_FLAG_TRAINER))
                continue;
            auto known = fishingEntry.find(data.id);
            if (known == fishingEntry.end())
                known = fishingEntry.emplace(data.id, TeachesFishing(data.id)).first;
            if (!known->second)
                continue;
            trainersByMap[data.mapid].push_back({ data.id, creatureTemplate->faction, data.posX, data.posY, data.posZ });
            ++trainers;
        }
        uint32 vaults = 0;
        for (auto const& [spawnId, data] : sObjectMgr->GetAllGOData())
        {
            MapEntry const* mapEntry = sMapStore.LookupEntry(data.mapid);
            if (!mapEntry || mapEntry->Instanceable())
                continue;
            GameObjectTemplate const* goTemplate = sObjectMgr->GetGameObjectTemplate(data.id);
            if (!goTemplate || goTemplate->type != GAMEOBJECT_TYPE_GUILD_BANK)
                continue;
            vaultsByMap[data.mapid].push_back({ data.id, data.posX, data.posY, data.posZ });
            ++vaults;
        }
        LOG_INFO("module", "TofuBotsAdjustments: fish train found {} fishing trainer spawn(s), {} guild vault spawn(s), and {} vendor spawn(s).", trainers, vaults, vendors);
    }

    bool HostileFaction(Player* bot, uint32 faction)
    {
        FactionTemplateEntry const* npcFaction = sFactionTemplateStore.LookupEntry(faction);
        FactionTemplateEntry const* botFaction = bot->GetFactionTemplateEntry();
        return !npcFaction || !botFaction || npcFaction->IsHostileTo(*botFaction);
    }

    struct RankPlan
    {
        TrainerSpawn trainer;
        uint32 spellId = 0;   // trainer spell
        uint32 learned = 0;   // the rank spell it teaches
        uint32 cost = 0;      // copper, list price (the reputation discount is applied at the trainer)
    };

    // The nearest fishing trainer spawn on the bot's map within range, not hostile, whose list can teach the bot a Fishing rank now (Trainer::CanTeachSpell: skill, level, earlier rank).
    std::optional<RankPlan> PlanRank(Player* bot, float range)
    {
        std::call_once(spawnCacheOnce, BuildSpawnCache);
        auto itr = trainersByMap.find(bot->GetMapId());
        if (itr == trainersByMap.end())
            return std::nullopt;
        std::vector<std::pair<float, TrainerSpawn const*>> byDistance;
        for (TrainerSpawn const& spawn : itr->second)
        {
            float const dist = bot->GetExactDist(spawn.x, spawn.y, spawn.z);
            if (dist <= range && !HostileFaction(bot, spawn.faction))
                byDistance.emplace_back(dist, &spawn);
        }
        std::sort(byDistance.begin(), byDistance.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        for (auto const& [dist, spawn] : byDistance)
        {
            Trainer::Trainer* trainer = sObjectMgr->GetTrainer(spawn->entry);
            if (!trainer || !trainer->IsTrainerValidForPlayer(bot))
                continue;
            for (Trainer::Spell const& spell : trainer->GetSpells())
            {
                uint32 const learned = LearnedSpell(spell.SpellId);
                if (!learned || !IsFishingRank(learned) || !trainer->CanTeachSpell(bot, &spell))
                    continue;
                RankPlan plan;
                plan.trainer = *spawn;
                plan.spellId = spell.SpellId;
                plan.learned = learned;
                plan.cost = spell.MoneyCost;
                return plan;
            }
        }
        return std::nullopt;
    }

    std::optional<VaultSpawn> NearestVault(Player* bot, float range)
    {
        std::call_once(spawnCacheOnce, BuildSpawnCache);
        auto itr = vaultsByMap.find(bot->GetMapId());
        if (itr == vaultsByMap.end())
            return std::nullopt;
        std::optional<VaultSpawn> best;
        float bestDist = range;
        for (VaultSpawn const& spawn : itr->second)
        {
            float const dist = bot->GetExactDist(spawn.x, spawn.y, spawn.z);
            if (dist <= bestDist)
            {
                bestDist = dist;
                best = spawn;
            }
        }
        return best;
    }


    // Nearest vendor spawn on the bot's map within range whose faction is not hostile to it (any vendor: the bag trip only sells junk).
    std::optional<VendorSpawn> NearestVendorSpawn(Player* bot, float range)
    {
        std::call_once(spawnCacheOnce, BuildSpawnCache);
        auto itr = vendorsByMap.find(bot->GetMapId());
        if (itr == vendorsByMap.end())
            return std::nullopt;
        std::optional<VendorSpawn> best;
        float bestDist = range;
        for (VendorSpawn const& spawn : itr->second)
        {
            float const dist = bot->GetExactDist(spawn.x, spawn.y, spawn.z);
            if (dist <= bestDist && !HostileFaction(bot, spawn.faction))
            {
                bestDist = dist;
                best = spawn;
            }
        }
        return best;
    }

    // The cap a Fishing rank spell gives (SPELL_EFFECT_SKILL on Fishing: step x 75), 0 for another spell.
    uint32 RankCap(uint32 learnedSpell)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(learnedSpell);
        if (!info)
            return 0;
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.IsEffect(SPELL_EFFECT_SKILL) && static_cast<uint32>(effect.MiscValue) == SKILL_FISHING)
                return static_cast<uint32>(std::max(1, effect.CalcValue())) * 75;
        return 0;
    }

    // Whether a fishing trainer spawn within range (not hostile) lists the bot's next Fishing rank at all; levelNeeded gets the lowest level it asks for. The stock lists differ: Eastern Kingdoms and Kalimdor (98) stop at Artisan, Outland (99) at Master, Northrend (97) and the GM Island hub's Marlin Brackwater teach all six (core 020e207, read 2026-12-18).
    bool NextRankTaughtInRange(Player* bot, float range, uint32& levelNeeded)
    {
        std::call_once(spawnCacheOnce, BuildSpawnCache);
        levelNeeded = 0;
        uint32 const nextCap = (bot->HasSkill(SKILL_FISHING) ? bot->GetPureMaxSkillValue(SKILL_FISHING) : 0) + 75;
        auto itr = trainersByMap.find(bot->GetMapId());
        if (itr == trainersByMap.end())
            return false;
        bool found = false;
        for (TrainerSpawn const& spawn : itr->second)
        {
            if (bot->GetExactDist(spawn.x, spawn.y, spawn.z) > range || HostileFaction(bot, spawn.faction))
                continue;
            Trainer::Trainer* trainer = sObjectMgr->GetTrainer(spawn.entry);
            if (!trainer)
                continue;
            for (Trainer::Spell const& spell : trainer->GetSpells())
                if (RankCap(LearnedSpell(spell.SpellId)) == nextCap)
                {
                    if (!found || spell.ReqLevel < levelNeeded)
                        levelNeeded = spell.ReqLevel;
                    found = true;
                }
        }
        return found;
    }

    // Any fishing trainer spawn on the bot's map within range that is not hostile to it, whether or not it can teach the bot a rank now.
    bool AnyTrainerInRange(Player* bot, float range)
    {
        std::call_once(spawnCacheOnce, BuildSpawnCache);
        auto itr = trainersByMap.find(bot->GetMapId());
        if (itr == trainersByMap.end())
            return false;
        for (TrainerSpawn const& spawn : itr->second)
            if (bot->GetExactDist(spawn.x, spawn.y, spawn.z) <= range && !HostileFaction(bot, spawn.faction))
                return true;
        return false;
    }

    // ---------------------------------------------------------------- the fish train loop (Chris, 2026-12-18)
    //
    // One loop per bot while toggle "fishing training" is on, run by the bot's own AI every tick out of combat:
    //   1. Fishing skill and Auto-Fishing known, else stop and report.
    //   2. A fishing pole equipped or in the bags, else a tool trip (TofuBots::Tools), else stop and report.
    //   3. At 450: on as plain fish. When the next rank can be learned: no fishing trainer within TrainRange -> stop and report; enough gold -> to the trainer;
    //      short -> to the nearest guild vault for the rest; no guild, no vault, or the bank refused -> ask the master for the gold (said once) and keep fishing,
    //      going as soon as its money covers it. A rank the trainer will not teach yet (level) is skipped.
    //   4. Open every lootable, unlocked item in the bags (junk boxes, clams); locked lockboxes stay shut. Fewer than BAG_MARGIN free slots -> sell junk at the
    //      nearest vendor, deposit at the nearest guild vault within TrainRange, and fish on. Part of fishing (Chris, 2026-12-24), so the automatic behavior switches do not stop it.
    //      Short afterwards, or neither in range -> it fishes on until its bags are completely full, tries once more, and only then stops and reports.
    //   5. Fishing: cast from where it stands when water is in reach, else walk to its last spot, else to the nearest shore with water within WaterRange; none -> stop and report.
    // A skill-up of Fishing and every looted item wake the loop at once; otherwise it checks every LOOP_CHECK_MS. A fight puts the weapons back on and the loop goes on after it.
    // A movement command of the master ends it (BotTools.cpp); so does its logout; a strategy reset does not.

    enum class LoopPhase
    {
        Decide,
        Vault,      // walking to the guild vault for gold
        VaultWait,  // the withdrawal runs on the world thread
        Trainer,
        Vendor,     // bag trip: sell junk
        Bank,       // bag trip: deposit
        BankWait,
        Water       // walking to a fishing spot
    };

    struct TrainLoop
    {
        LoopPhase phase = LoopPhase::Decide;
        RankPlan plan;
        VaultSpawn vault;
        VendorSpawn vendor;
        bool hasVendor = false;
        bool hasBank = false;
        ObjectGuid bankGuid;
        uint32 need = 0;            // copper to take from the guild bank
        uint32 mapId = 0;
        float goX = 0.0f, goY = 0.0f, goZ = 0.0f;           // where a Water walk ends
        bool haveSpot = false;                               // its last fishing spot
        uint32 spotMap = 0;
        float spotX = 0.0f, spotY = 0.0f, spotZ = 0.0f;
        uint32 startMs = 0;
        uint32 timeoutMs = 0;
        uint32 askedMs = 0;
        uint32 lastCheckMs = 0;
        bool wake = true;
        bool afterBagTrip = false;  // the last bag trip just ended
        bool tight = false;         // a bag trip could not free BAG_MARGIN slots, or there is nowhere to go: it fishes on until no slot is free
        bool bankFull = false;      // the last deposit left items in the bags (tabs full, or the rank cannot deposit)
        uint32 vaultRefusedMs = 0;  // the guild bank refused gold: ask the master instead for TRAIN_RETRY_MS
        uint32 trainFailedMs = 0;   // a trip to the trainer failed: no new one for TRAIN_RETRY_MS
        uint32 castFails = 0;       // Auto-Fishing would not start at a spot it walked to
        uint32 rankTripFails = 0;   // rank trips that failed (MAX_RANK_TRIP_FAILS of them stop training)
        bool vaultRefused = false;  // the guild bank refused gold once: no more vault walks this loop, it asks the master
        std::set<ObjectGuid::LowType> keepShut; // items it opened that kept loot it could not take: not opened again this session
    };

    std::unordered_map<ObjectGuid, TrainLoop> loops;               // under serviceLock
    std::unordered_map<ObjectGuid, uint32> withdrawRequests;      // bot -> copper, for the world thread
    std::unordered_map<ObjectGuid, bool> withdrawResults;         // bot -> the guild gave it
    std::unordered_map<ObjectGuid, std::string> trainLastSaid;    // bot -> the last repeated line, said once until it changes

    std::optional<TrainLoop> GetLoop(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = loops.find(guid);
        if (itr == loops.end())
            return std::nullopt;
        return itr->second;
    }

    void SetLoop(ObjectGuid guid, TrainLoop const& loop)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        loops[guid] = loop;
    }

    bool LoopExists(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        return loops.count(guid) != 0;
    }

    void WakeLoop(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = loops.find(guid);
        if (itr != loops.end())
            itr->second.wake = true;
    }

    bool Elapsed(uint32 since, uint32 ms)
    {
        return since && getMSTimeDiff(since, getMSTime()) < ms;
    }

    // Every fish train line goes to Server.log; repeated lines reach the master once until a different one comes.
    void TrainLog(Player* bot, std::string const& text)
    {
        LOG_INFO("module", "TofuBotsAdjustments: fish train {}: {}", bot->GetName(), text);
    }

    void TrainSay(Player* bot, PlayerbotAI* botAI, std::string const& text)
    {
        TrainLog(bot, text);
        botAI->TellMaster(text);
        std::lock_guard<std::mutex> guard(serviceLock);
        trainLastSaid.erase(bot->GetGUID());
    }

    // Report standard (TofuBotReport::Say): bots with the same result share a line, the per-bot part in parentheses.
    void TrainSay(Player* bot, PlayerbotAI* /*botAI*/, std::string const& result, std::string const& detail)
    {
        TrainLog(bot, TofuBotReport::Text(result, detail));
        TofuBotReport::Say(bot, result, detail);
        std::lock_guard<std::mutex> guard(serviceLock);
        trainLastSaid.erase(bot->GetGUID());
    }

    // RestoreGear's "Put my <weapons> back on." as "Put weapons back on (<weapons>)."; any other text as said.
    void SayGear(Player* bot, PlayerbotAI* botAI, std::string const& text)
    {
        std::string const head = "Put my ", tail = " back on.";
        if (text.size() > head.size() + tail.size() && text.compare(0, head.size(), head) == 0 && text.compare(text.size() - tail.size(), tail.size(), tail) == 0)
            TofuBotReport::Say(bot, "Put weapons back on", text.substr(head.size(), text.size() - head.size() - tail.size()));
        else
            botAI->TellMaster(text);
    }

    void TrainSayOnce(Player* bot, PlayerbotAI* botAI, std::string const& text)
    {
        {
            std::lock_guard<std::mutex> guard(serviceLock);
            std::string& last = trainLastSaid[bot->GetGUID()];
            if (last == text)
                return;
            last = text;
        }
        TrainLog(bot, text);
        botAI->TellMaster(text);
    }

    void ForgetTraining(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        loops.erase(guid);
        withdrawRequests.erase(guid);
        withdrawResults.erase(guid);
        trainLastSaid.erase(guid);
    }

    void QueueWithdraw(ObjectGuid bot, uint32 copper)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        withdrawRequests[bot] = copper;
        withdrawResults.erase(bot);
    }

    std::optional<bool> TakeWithdrawResult(ObjectGuid bot)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = withdrawResults.find(bot);
        if (itr == withdrawResults.end())
            return std::nullopt;
        bool const ok = itr->second;
        withdrawResults.erase(itr);
        return ok;
    }

    // World thread: guild bank gold for fish train (Guild::HandleMemberWithdrawMoney refuses past the bank's gold, the rank's rights, or its daily limit).
    void ProcessWithdrawRequests()
    {
        std::unordered_map<ObjectGuid, uint32> requests;
        {
            std::lock_guard<std::mutex> guard(serviceLock);
            requests.swap(withdrawRequests);
        }
        for (auto const& [botGuid, copper] : requests)
        {
            bool ok = false;
            Player* bot = ObjectAccessor::FindPlayer(botGuid);
            if (bot && bot->IsInWorld() && bot->GetSession())
                if (Guild* guild = sGuildMgr->GetGuildById(bot->GetGuildId()))
                    ok = guild->HandleMemberWithdrawMoney(bot->GetSession(), copper);
            std::lock_guard<std::mutex> guard(serviceLock);
            if (loops.count(botGuid))
                withdrawResults[botGuid] = ok;
        }
    }

    std::string YardsText(float yards)
    {
        return std::to_string(static_cast<uint32>(yards)) + " yards";
    }

    bool HasPoleAnywhere(Player* bot)
    {
        if (IsFishingPole(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND)))
            return true;
        for (Item* item : BagItems(bot))
            if (IsFishingPole(item))
                return true;
        return false;
    }

    // Opens one container in the bags (BotContainers.h) that is not in keepShut. Returns true when it opened one.
    bool OpenOneItem(Player* bot, std::string& opened, std::set<ObjectGuid::LowType>& keepShut)
    {
        if (!bot->GetLootGUID().IsEmpty())
            return false;
        for (Item* item : BagItems(bot))
        {
            bool const byUse = TofuBots::Containers::OpensByUse(item);
            if ((!byUse && !TofuBots::Containers::CanOpen(item)) || keepShut.count(item->GetGUID().GetCounter()))
                continue;
            ObjectGuid const itemGuid = item->GetGUID();
            uint32 const count = item->GetCount();
            opened = item->GetTemplate()->Name1;
            if (byUse)
            {
                // A spell, so the line comes in first; the loop casts it again at once.
                bot->RemoveAurasDueToSpell(SPELL_FISHING_BUFF);
                bot->InterruptNonMeleeSpells(false);
                TofuBots::Containers::Use(bot, item);
                Item* left = bot->GetItemByGuid(itemGuid);
                if (!left || left->GetCount() < count)
                    return true;
                keepShut.insert(itemGuid.GetCounter());
                return false;
            }
            bool const open = TofuBots::Containers::Open(bot, item);
            // The core refused it, or it still holds loot that did not fit: left shut until the next bag trip.
            if (bot->GetItemByGuid(itemGuid))
                keepShut.insert(itemGuid.GetCounter());
            return open;
        }
        return false;
    }

    // Land 10 to 20 yards from water the cast can reach, nearest to the bot within range: water points ring by ring around the bot (the playerbots fork's
    // HasFishableWaterOrLand, the test FindWaterRadial uses), and for each the first dry ground on the line back toward the bot with sight of that water.
    std::optional<Position> FindShore(Player* bot, float range)
    {
        Map* map = bot->GetMap();
        uint32 const phase = bot->GetPhaseMask();
        float const bx = bot->GetPositionX();
        float const by = bot->GetPositionY();
        float const bz = bot->GetPositionZ();
        uint32 tried = 0;
        for (float dist = WATER_MIN_DISTANCE; dist <= range; dist += WATER_SEARCH_STEP)
        {
            std::optional<Position> best;
            float bestDist = 0.0f;
            for (int i = 0; i < SHORE_DIRECTIONS; ++i)
            {
                float const angle = (2.0f * float(M_PI) * i) / SHORE_DIRECTIONS;
                float const wx = bx + std::cos(angle) * dist;
                float const wy = by + std::sin(angle) * dist;
                float const waterZ = HasFishableWaterOrLand(wx, wy, bz, map, phase, false);
                if (waterZ == INVALID_HEIGHT)
                    continue;
                if (++tried > SHORE_MAX_WATER_POINTS)
                    return best;
                // Step from the water back toward the bot: the first dry point 10 to 20 yards from the water that sees it.
                float const back = std::atan2(by - wy, bx - wx);
                for (float d = WATER_MIN_DISTANCE; d <= WATER_MAX_DISTANCE; d += 1.0f)
                {
                    float const lx = wx + std::cos(back) * d;
                    float const ly = wy + std::sin(back) * d;
                    float const groundZ = HasFishableWaterOrLand(lx, ly, waterZ, map, phase, true);
                    if (groundZ == INVALID_HEIGHT)
                        continue;
                    if (!map->isInLineOfSight(lx, ly, groundZ + bot->GetCollisionHeight(), wx, wy, waterZ, phase, LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                        continue;
                    float const fromBot = bot->GetExactDist(lx, ly, groundZ);
                    if (fromBot > range)
                        break;
                    if (!best || fromBot < bestDist)
                    {
                        best = Position(lx, ly, groundZ);
                        bestDist = fromBot;
                    }
                    break;
                }
            }
            if (best)
                return best;
        }
        return std::nullopt;
    }

    // Water a cast can reach from a point (no sight check: the bot is not there yet).
    bool WaterNear(Player* bot, float x, float y, float z)
    {
        for (float dist = WATER_MIN_DISTANCE; dist <= WATER_MAX_DISTANCE; dist += WATER_SEARCH_STEP)
            for (int i = 0; i < WATER_DIRECTIONS; ++i)
            {
                float const angle = (2.0f * float(M_PI) * i) / WATER_DIRECTIONS;
                if (HasFishableWaterOrLand(x + std::cos(angle) * dist, y + std::sin(angle) * dist, z, bot->GetMap(), bot->GetPhaseMask(), false) != INVALID_HEIGHT)
                    return true;
            }
        return false;
    }


    // ---------------------------------------------------------------- triggers and actions

    // Active when stored weapons should go back on: in combat, or no loop runs.
    class TofuFishingRestoreTrigger : public Trigger
    {
    public:
        TofuFishingRestoreTrigger(PlayerbotAI* botAI) : Trigger(botAI, RESTORE, RESTORE_INTERVAL_MS) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || !HasStoredGear(bot))
                return false;
            if (TofuBots::Tools::Fighting(bot))
                return true;
            return !LoopOn(bot) || !IsFishingBot(bot, botAI);
        }
    };

    // Ends the loop and the sell trip and puts the weapons back on. False when neither ran. text: what the gear restore said.
    bool EndFishing(Player* bot, PlayerbotAI* botAI, std::string& text)
    {
        bool const ran = LoopOn(bot) || HasServiceJob(bot->GetGUID());
        if (bot->HasAura(SPELL_FISHING_BUFF))
            bot->RemoveAurasDueToSpell(SPELL_FISHING_BUFF);
        if (LoopOn(bot))
            bot->InterruptNonMeleeSpells(false);
        DropServiceJob(bot->GetGUID());
        ForgetTraining(bot->GetGUID());
        SetLoopOff(bot);
        // With nothing stored, a bot still holding a pole puts on its best weapons all the same.
        text = RestoreGear(bot, botAI, IsFishingPole(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND)));
        return ran;
    }

    // TofuBots::Tools: "stop profession", a movement command, or another profession job.
    std::optional<TofuBots::Tools::Stopped> StopFishing(Player* bot, PlayerbotAI* botAI, bool byCommand)
    {
        if (!LoopOn(bot) && !HasServiceJob(bot->GetGUID()))
            return std::nullopt;
        std::string const what = !LoopOn(bot) ? "selling and banking" : (LoopTrains(bot) ? "training Fishing" : "fishing");
        bool const fished = LoopOn(bot);
        std::string text;
        EndFishing(bot, botAI, text);
        // Then sell and deposit when a vendor or guild bank is near.
        if (byCommand && fished && bot->IsAlive() && !bot->IsInCombat())
            StartService(bot);
        return TofuBots::Tools::Stopped{ what, "" };
    }

    class TofuFishAction : public Action
    {
    public:
        TofuFishAction(PlayerbotAI* botAI) : Action(botAI, ACT_FISH) {}

        bool Execute(Event event) override
        {
            if (!CommandingMaster(bot, botAI, event) || !bot->IsAlive())
                return false;
            std::string const param = event.getParam();
            if (!param.empty() && param != PARAM_TRAIN)
            {
                botAI->TellMaster("Use: fish, or fish train.");
                return false;
            }

            // At 450 there is nothing left to train: the same loop as plain fish.
            bool const train = param == PARAM_TRAIN && FishingSkill(bot) < FISHING_MAX_SKILL;
            // Already on: clicking again changes nothing, so it never takes the pole off; it only checks again at once.
            if (LoopOn(bot) && (LoopTrains(bot) || !train))
            {
                WakeLoop(bot->GetGUID());
                return true;
            }
            if (bot->IsInCombat())
            {
                TofuBotReport::Say(bot, "Cannot fish, in combat");
                return true;
            }
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Fishing);
            StartLoop(train);
            TrainSay(bot, botAI, train ? "Fishing and training Fishing to 450." : "Fishing.");
            return true;
        }

    private:
        void StartLoop(bool train)
        {
            ForgetTraining(bot->GetGUID());
            DropServiceJob(bot->GetGUID());
            SetLoopOn(bot, train);
            TrainLoop loop;
            SetLoop(bot->GetGUID(), loop);
        }
    };

    class TofuStopFishingAction : public Action
    {
    public:
        TofuStopFishingAction(PlayerbotAI* botAI) : Action(botAI, ACT_STOP) {}

        bool Execute(Event event) override
        {
            if (!CommandingMaster(bot, botAI, event))
                return false;
            if (std::optional<TofuBots::Tools::Stopped> const stopped = StopFishing(bot, botAI, true))
            {
                TofuBots::Tools::DropTrip(bot);
                TofuBotReport::Say(bot, "Stopped " + stopped->what);
                return true;
            }
            std::string text;
            EndFishing(bot, botAI, text);
            SayGear(bot, botAI, text.empty() ? "Not fishing." : text);
            return true;
        }
    };

    class TofuFishingRestoreAction : public Action
    {
    public:
        TofuFishingRestoreAction(PlayerbotAI* botAI) : Action(botAI, RESTORE) {}

        bool Execute(Event /*event*/) override
        {
            if (bot->HasAura(SPELL_FISHING_BUFF))
                bot->RemoveAurasDueToSpell(SPELL_FISHING_BUFF);
            // A fight keeps the fishing loop on: it goes on after it (the trigger leaves loop bots out of combat to the loop).
            std::string const text = RestoreGear(bot, botAI, false);
            if (!text.empty())
                SayGear(bot, botAI, text);
            return !text.empty();
        }
    };

    class TofuFishingServiceTrigger : public Trigger
    {
    public:
        TofuFishingServiceTrigger(PlayerbotAI* botAI) : Trigger(botAI, SERVICE) {}

        bool IsActive() override
        {
            return bot && !TofuBots::Tools::Fighting(bot) && HasServiceJob(bot->GetGUID());
        }
    };

    // Walks to the vendor and sells, then to the guild bank and deposits (on the world thread), then ends.
    class TofuFishingServiceAction : public MovementAction
    {
    public:
        TofuFishingServiceAction(PlayerbotAI* botAI) : MovementAction(botAI, SERVICE) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<ServiceJob> job = GetServiceJob(bot->GetGUID());
            if (!job)
                return false;
            // Dead, or no longer an own bot: the trip ends without a word.
            if (!IsFishingBot(bot, botAI) || !bot->IsAlive())
            {
                DropServiceJob(bot->GetGUID());
                return false;
            }
            if (getMSTimeDiff(job->startMs, getMSTime()) > job->timeoutMs)
            {
                botAI->TellMaster("Could not finish selling and banking in time.");
                return Finish(*job);
            }
            if (bot->IsNonMeleeSpellCast(false))
                return true;

            switch (job->phase)
            {
                case ServicePhase::Vendor:
                {
                    Creature* vendor = botAI->GetCreature(job->vendor);
                    if (vendor && vendor->IsAlive())
                    {
                        if (!bot->IsWithinDistInMap(vendor, INTERACTION_DISTANCE - 1.0f))
                            return Walk(vendor);
                        bot->StopMoving();
                        uint32 sold = 0;
                        uint32 money = 0;
                        if (TofuAutonomousAlt::SellJunk(bot, vendor, sold, money) && sold)
                            TofuBotReport::Say(bot, "Sold junk", std::to_string(sold) + " items for " + ChatHelper::formatMoney(money));
                    }
                    if (job->bank.IsEmpty())
                        return Finish(*job);
                    job->phase = ServicePhase::Bank;
                    SetServiceJob(bot->GetGUID(), *job);
                    return true;
                }
                case ServicePhase::Bank:
                {
                    GameObject* bank = botAI->GetGameObject(job->bank);
                    if (!bank)
                        return Finish(*job);
                    if (!bot->IsWithinDistInMap(bank, INTERACTION_DISTANCE - 1.0f))
                        return Walk(bank);
                    bot->StopMoving();
                    QueueBankRequest(bot->GetGUID(), job->bank);
                    job->phase = ServicePhase::BankWait;
                    job->bankAskedMs = getMSTime();
                    SetServiceJob(bot->GetGUID(), *job);
                    return true;
                }
                case ServicePhase::BankWait:
                {
                    if (std::optional<BankResult> result = TakeBankResult(bot->GetGUID()))
                    {
                        if (result->ran && result->deposited)
                            TofuBotReport::Say(bot, "Deposited in the guild bank", std::to_string(result->deposited) + " items");
                        return Finish(*job);
                    }
                    if (getMSTimeDiff(job->bankAskedMs, getMSTime()) > BANK_RESULT_WAIT_MS)
                        return Finish(*job);
                    return true;
                }
            }
            return false;
        }

    private:
        bool Walk(WorldObject* target)
        {
            // MoveTo also returns false while an earlier move is still running, so only a bot that cannot move at all gives up.
            if (!MoveTo(target, 2.0f) && !IsMovingAllowed())
            {
                botAI->TellMaster("Cannot move right now.");
                std::optional<ServiceJob> job = GetServiceJob(bot->GetGUID());
                return job ? Finish(*job) : false;
            }
            return true;
        }

        bool Finish(ServiceJob const& /*job*/)
        {
            DropServiceJob(bot->GetGUID());
            return true;
        }
    };


    // The fishing loop (fish and fish train): every tick while it is on, out of combat (a fight pauses the loop; the restore trigger puts the weapons on for it).
    class TofuFishingTrainTrigger : public Trigger
    {
    public:
        TofuFishingTrainTrigger(PlayerbotAI* botAI) : Trigger(botAI, TRAIN) {}

        bool IsActive() override
        {
            return bot && bot->IsAlive() && !TofuBots::Tools::Fighting(bot) && LoopOn(bot) && IsFishingBot(bot, botAI);
        }
    };

    class TofuFishingTrainAction : public MovementAction
    {
    public:
        TofuFishingTrainAction(PlayerbotAI* botAI) : MovementAction(botAI, TRAIN) {}

        bool Execute(Event /*event*/) override
        {
            ObjectGuid const guid = bot->GetGUID();
            std::optional<TrainLoop> current = GetLoop(guid);
            TrainLoop loop = current ? *current : TrainLoop();

            // A trip for a pole runs (BotTools.cpp).
            if (TofuBots::Tools::Fetching(bot))
                return false;

            if (loop.phase != LoopPhase::Decide)
            {
                if (bot->GetMapId() != loop.mapId)
                {
                    loop.phase = LoopPhase::Decide;
                    loop.wake = true;
                    SetLoop(guid, loop);
                    return false;
                }
                if (bot->IsNonMeleeSpellCast(false) && !bot->HasAura(SPELL_FISHING_BUFF))
                    return true;
                return Travel(loop);
            }

            bool const due = loop.wake || !Elapsed(loop.lastCheckMs, LOOP_CHECK_MS);
            if (!due)
                return false;
            return Decide(loop);
        }

    private:
        bool Decide(TrainLoop& loop)
        {
            ObjectGuid const guid = bot->GetGUID();
            loop.wake = false;
            loop.lastCheckMs = getMSTime();
            loop.mapId = bot->GetMapId();
            if (!bot->GetLootGUID().IsEmpty())
            {
                // A catch that did not fit leaves the bobber's loot open after mod-autofish ends the buff: close it, the bag check below makes room.
                if (!bot->HasAura(SPELL_FISHING_BUFF) && bot->GetLootGUID().IsGameObject())
                {
                    TrainLog(bot, "closed a catch that did not fit");
                    bot->GetSession()->DoLootRelease(bot->GetLootGUID());
                }
                loop.wake = true;
                SetLoop(guid, loop); // a catch being looted: next tick
                return false;
            }

            // 1. Fishing and Auto-Fishing.
            if (!bot->HasSkill(SKILL_FISHING))
                return Stop(loop, "I don't know Fishing.");
            if (!bot->HasSpell(SPELL_AUTO_FISHING))
                return Stop(loop, "I can't use Auto-Fishing.");

            // 2. A pole.
            if (!HasPoleAnywhere(bot))
            {
                std::string why;
                switch (TofuBots::Tools::Need(bot, SKILL_FISHING, why))
                {
                    case TofuBots::Tools::ToolState::Fetching:
                        loop.wake = true;
                        SetLoop(guid, loop);
                        return true;
                    case TofuBots::Tools::ToolState::Missing:
                        return Stop(loop, "no fishing pole (" + why + ")");
                    case TofuBots::Tools::ToolState::Ready:
                        break;
                }
            }

            // 3. The next rank (fish train only).
            if (LoopTrains(bot) && FishingSkill(bot) >= FISHING_MAX_SKILL)
            {
                SetLoopOn(bot, false);
                TrainSay(bot, botAI, "Fishing is at 450, fishing on.");
            }
            bool const trains = LoopTrains(bot);
            if (trains && RankMayBeReady(bot) && !Elapsed(loop.trainFailedMs, TRAIN_RETRY_MS))
            {
                std::optional<RankPlan> plan = PlanRank(bot, settings.trainRange);
                if (!plan)
                {
                    if (!AnyTrainerInRange(bot, settings.trainRange))
                        return Stop(loop, "I am ready for the next Fishing rank, but no fishing trainer is within " + YardsText(settings.trainRange) + ".");
                    uint32 levelNeeded = 0;
                    if (!NextRankTaughtInRange(bot, settings.trainRange, levelNeeded))
                        return Stop(loop, "I am ready for the next Fishing rank, but no fishing trainer within " + YardsText(settings.trainRange) + " teaches it (trainers in Eastern Kingdoms and Kalimdor stop at Artisan, Outland at Master; Marlin Brackwater at the GM Island hub and the Northrend trainers teach every rank).");
                    if (levelNeeded > bot->GetLevel())
                        TrainSayOnce(bot, botAI, "I am ready for the next Fishing rank, but I need level " + std::to_string(levelNeeded) + " to learn it. I will keep fishing.");
                    else
                        TrainSayOnce(bot, botAI, "I am ready for the next Fishing rank, but the fishing trainers near me will not teach it to me yet. I will keep fishing.");
                }
                else if (StartRankTrip(loop, *plan))
                    return true;
            }

            // 4. Bags: open what can be opened, then keep BAG_MARGIN slots free as long as a vendor or the guild bank can make room.
            std::string opened;
            uint32 const free = bot->GetFreeInventorySpace();
            if ((free >= BAG_MARGIN || (loop.tight && free)) && OpenOneItem(bot, opened, loop.keepShut))
            {
                TrainLog(bot, "opened " + opened);
                loop.wake = true;
                SetLoop(guid, loop);
                return true;
            }
            if (free >= BAG_MARGIN)
                loop.tight = false;
            else if (loop.afterBagTrip)
            {
                if (!free)
                    return Stop(loop, !loop.hasBank ? "My bags are full, and I cannot reach a guild bank." : loop.bankFull ? "My bags are full, and so are the guild bank tabs I may use." : "My bags are still full after selling and banking.");
                loop.tight = true;
            }
            else if (!loop.tight || !free)
            {
                if (StartBagTrip(loop))
                    return true;
                if (!free)
                    return Stop(loop, "My bags are full, and no vendor or guild bank is within " + YardsText(settings.trainRange) + ".");
                loop.tight = true;
            }
            loop.afterBagTrip = false;

            // 5. Fish.
            if (bot->HasAura(SPELL_FISHING_BUFF))
            {
                SetLoop(guid, loop);
                return false;
            }
            return GoFish(loop);
        }

        // Enough gold: to the trainer. Short: to the guild vault for the rest, unless the bank refused lately; else ask the master and keep fishing.
        bool StartRankTrip(TrainLoop& loop, RankPlan const& plan)
        {
            std::string const rank = RankText(plan.learned);
            uint32 const money = bot->GetMoney();
            loop.plan = plan;
            loop.need = money >= plan.cost ? 0 : plan.cost - money;
            float legs = 2.0f * bot->GetExactDist(plan.trainer.x, plan.trainer.y, plan.trainer.z);
            if (loop.need)
            {
                std::optional<VaultSpawn> vault = bot->GetGuildId() && !loop.vaultRefused ? NearestVault(bot, settings.trainRange) : std::nullopt;
                if (!vault)
                {
                    TrainSayOnce(bot, botAI, "I need " + ChatHelper::formatMoney(loop.need) + " more to train " + rank + ".");
                    return false;
                }
                loop.vault = *vault;
                loop.phase = LoopPhase::Vault;
                legs = bot->GetExactDist(vault->x, vault->y, vault->z) + Position(vault->x, vault->y, vault->z).GetExactDist(plan.trainer.x, plan.trainer.y, plan.trainer.z) + bot->GetExactDist(plan.trainer.x, plan.trainer.y, plan.trainer.z);
            }
            else
                loop.phase = LoopPhase::Trainer;
            BeginTrip(loop, legs);
            TrainSay(bot, botAI, "Off to learn " + rank, ChatHelper::formatMoney(plan.cost) + (loop.need ? ", " + ChatHelper::formatMoney(loop.need) + " from the guild bank first" : std::string()));
            return true;
        }

        // False when neither a vendor nor a guild vault is in range.
        bool StartBagTrip(TrainLoop& loop)
        {
            std::optional<VendorSpawn> vendor = NearestVendorSpawn(bot, settings.trainRange);
            std::optional<VaultSpawn> bank = bot->GetGuildId() ? NearestVault(bot, settings.trainRange) : std::nullopt;
            if (!vendor && !bank)
                return false;
            loop.bankFull = false;
            loop.hasVendor = vendor.has_value();
            loop.hasBank = bank.has_value();
            float legs = 0.0f;
            if (vendor)
            {
                loop.vendor = *vendor;
                legs += 2.0f * bot->GetExactDist(vendor->x, vendor->y, vendor->z);
            }
            if (bank)
            {
                loop.vault = *bank;
                legs += 2.0f * bot->GetExactDist(bank->x, bank->y, bank->z);
            }
            loop.phase = vendor ? LoopPhase::Vendor : LoopPhase::Bank;
            BeginTrip(loop, legs);
            TrainSay(bot, botAI, std::string("My bags are nearly full. Off to ") + (vendor && bank ? "sell my junk and bank the rest." : vendor ? "sell my junk." : "the guild bank."));
            return true;
        }

        void BeginTrip(TrainLoop& loop, float legs)
        {
            loop.mapId = bot->GetMapId();
            loop.startMs = getMSTime();
            loop.timeoutMs = TRIP_BASE_MS + static_cast<uint32>(legs / SERVICE_WALK_SPEED * IN_MILLISECONDS * 2.0f);
            if (bot->HasAura(SPELL_FISHING_BUFF))
                bot->RemoveAurasDueToSpell(SPELL_FISHING_BUFF);
            bot->InterruptNonMeleeSpells(false);
            SetLoop(bot->GetGUID(), loop);
        }

        // Cast where it stands when water is in reach; else walk to its last spot (water still near it), else to the nearest shore within WaterRange.
        bool GoFish(TrainLoop& loop)
        {
            ObjectGuid const guid = bot->GetGUID();
            std::string text;
            if (!EquipPole(bot, text))
                return Stop(loop, text);
            if (FaceWater(bot))
            {
                if (bot->isMoving())
                    bot->StopMoving();
                if (CastAutoFishing(bot))
                {
                    loop.haveSpot = true;
                    loop.spotMap = bot->GetMapId();
                    loop.spotX = bot->GetPositionX();
                    loop.spotY = bot->GetPositionY();
                    loop.spotZ = bot->GetPositionZ();
                    loop.castFails = 0;
                    SetLoop(guid, loop);
                    return true;
                }
                if (++loop.castFails >= MAX_CAST_FAILS)
                    return Stop(loop, "Auto-Fishing will not start here.");
                SetLoop(guid, loop);
                return false;
            }
            if (loop.haveSpot && loop.spotMap == bot->GetMapId() && bot->GetExactDist(loop.spotX, loop.spotY, loop.spotZ) > RESUME_DISTANCE && WaterNear(bot, loop.spotX, loop.spotY, loop.spotZ))
                return StartWaterWalk(loop, Position(loop.spotX, loop.spotY, loop.spotZ));
            std::optional<Position> shore = FindShore(bot, settings.waterRange);
            if (!shore)
                return Stop(loop, "There is no water I can fish from within " + YardsText(settings.waterRange) + ".");
            return StartWaterWalk(loop, *shore);
        }

        bool StartWaterWalk(TrainLoop& loop, Position const& to)
        {
            loop.goX = to.GetPositionX();
            loop.goY = to.GetPositionY();
            loop.goZ = to.GetPositionZ();
            loop.phase = LoopPhase::Water;
            BeginTrip(loop, bot->GetExactDist(loop.goX, loop.goY, loop.goZ));
            TrainLog(bot, "walking to water at " + std::to_string(int32(loop.goX)) + " " + std::to_string(int32(loop.goY)));
            return true;
        }

        bool Travel(TrainLoop& loop)
        {
            ObjectGuid const guid = bot->GetGUID();
            if (getMSTimeDiff(loop.startMs, getMSTime()) > loop.timeoutMs && loop.phase != LoopPhase::VaultWait && loop.phase != LoopPhase::BankWait)
                return TripFailed(loop, "I could not get there in time.");
            std::string const rank = RankText(loop.plan.learned);

            switch (loop.phase)
            {
                case LoopPhase::Vault:
                {
                    if (bot->GetExactDist(loop.vault.x, loop.vault.y, loop.vault.z) > TRAIN_ARRIVE_DISTANCE)
                        return Walk(loop, loop.vault.x, loop.vault.y, loop.vault.z);
                    GameObject* vault = bot->FindNearestGameObject(loop.vault.entry, TRAIN_FIND_RANGE + TRAIN_ARRIVE_DISTANCE, true);
                    if (!vault)
                        return TripFailed(loop, "The guild bank is not there.");
                    if (!bot->IsWithinDistInMap(vault, INTERACTION_DISTANCE - 1.0f))
                        return Walk(loop, vault);
                    bot->StopMoving();
                    uint32 const money = bot->GetMoney();
                    loop.need = money >= loop.plan.cost ? 0 : loop.plan.cost - money;
                    if (loop.need)
                    {
                        QueueWithdraw(guid, loop.need);
                        loop.phase = LoopPhase::VaultWait;
                        loop.askedMs = getMSTime();
                        TrainLog(bot, "asked the guild bank for " + std::to_string(loop.need) + " copper");
                    }
                    else
                        loop.phase = LoopPhase::Trainer;
                    SetLoop(guid, loop);
                    return true;
                }
                case LoopPhase::VaultWait:
                {
                    if (std::optional<bool> ok = TakeWithdrawResult(guid))
                    {
                        if (!*ok)
                        {
                            // Ask the master instead (said by the next check), and keep fishing.
                            loop.vaultRefusedMs = getMSTime();
                            loop.vaultRefused = true;
                            TrainLog(bot, "the guild bank refused " + std::to_string(loop.need) + " copper");
                            return BackToDecide(loop);
                        }
                        TrainLog(bot, "took " + std::to_string(loop.need) + " copper from the guild bank");
                        loop.phase = LoopPhase::Trainer;
                        SetLoop(guid, loop);
                        return true;
                    }
                    if (getMSTimeDiff(loop.askedMs, getMSTime()) > BANK_RESULT_WAIT_MS)
                    {
                        loop.vaultRefusedMs = getMSTime();
                        loop.vaultRefused = true;
                        return BackToDecide(loop);
                    }
                    SetLoop(guid, loop);
                    return true;
                }
                case LoopPhase::Trainer:
                {
                    TrainerSpawn const& spawn = loop.plan.trainer;
                    if (bot->GetExactDist(spawn.x, spawn.y, spawn.z) > TRAIN_ARRIVE_DISTANCE)
                        return Walk(loop, spawn.x, spawn.y, spawn.z);
                    Creature* npc = bot->FindNearestCreature(spawn.entry, TRAIN_FIND_RANGE + TRAIN_ARRIVE_DISTANCE, true);
                    if (!npc)
                        return TripFailed(loop, "The fishing trainer is not there.");
                    if (!bot->IsWithinDistInMap(npc, INTERACTION_DISTANCE - 1.0f))
                        return Walk(loop, npc);
                    bot->StopMoving();
                    Trainer::Trainer* trainer = sObjectMgr->GetTrainer(npc->GetEntry());
                    uint32 const before = bot->GetMoney();
                    if (trainer)
                        trainer->TeachSpell(npc, bot, loop.plan.spellId);
                    if (!trainer || !bot->HasSpell(loop.plan.learned))
                    {
                        uint32 const price = static_cast<uint32>(loop.plan.cost * bot->GetReputationPriceDiscount(npc));
                        if (bot->GetMoney() < price)
                        {
                            TrainLog(bot, "short of gold at the trainer");
                            return BackToDecide(loop); // the next check asks for the gold
                        }
                        return TripFailed(loop, "I could not learn " + rank + " from " + npc->GetName() + ".");
                    }
                    uint32 const paid = before > bot->GetMoney() ? before - bot->GetMoney() : 0;
                    loop.rankTripFails = 0;
                    TrainSay(bot, botAI, "Learned " + rank + ", back to fishing", ChatHelper::formatMoney(paid));
                    return BackToDecide(loop);
                }
                case LoopPhase::Vendor:
                {
                    if (bot->GetExactDist(loop.vendor.x, loop.vendor.y, loop.vendor.z) > TRAIN_ARRIVE_DISTANCE)
                        return Walk(loop, loop.vendor.x, loop.vendor.y, loop.vendor.z);
                    Creature* vendor = bot->FindNearestCreature(loop.vendor.entry, TRAIN_FIND_RANGE + TRAIN_ARRIVE_DISTANCE, true);
                    if (vendor && !bot->IsWithinDistInMap(vendor, INTERACTION_DISTANCE - 1.0f))
                        return Walk(loop, vendor);
                    if (vendor)
                    {
                        bot->StopMoving();
                        uint32 sold = 0;
                        uint32 money = 0;
                        if (TofuAutonomousAlt::SellJunk(bot, vendor, sold, money) && sold)
                            TrainSay(bot, botAI, "Sold junk", std::to_string(sold) + " items for " + ChatHelper::formatMoney(money));
                    }
                    else
                        TrainLog(bot, "the vendor was not at its spawn point");
                    if (!loop.hasBank)
                        return EndBagTrip(loop);
                    loop.phase = LoopPhase::Bank;
                    SetLoop(guid, loop);
                    return true;
                }
                case LoopPhase::Bank:
                {
                    if (bot->GetExactDist(loop.vault.x, loop.vault.y, loop.vault.z) > TRAIN_ARRIVE_DISTANCE)
                        return Walk(loop, loop.vault.x, loop.vault.y, loop.vault.z);
                    GameObject* bank = bot->FindNearestGameObject(loop.vault.entry, TRAIN_FIND_RANGE + TRAIN_ARRIVE_DISTANCE, true);
                    if (!bank)
                    {
                        TrainLog(bot, "the guild bank was not at its spawn point");
                        return EndBagTrip(loop);
                    }
                    if (!bot->IsWithinDistInMap(bank, INTERACTION_DISTANCE - 1.0f))
                        return Walk(loop, bank);
                    bot->StopMoving();
                    loop.bankGuid = bank->GetGUID();
                    QueueBankRequest(guid, bank->GetGUID());
                    loop.phase = LoopPhase::BankWait;
                    loop.askedMs = getMSTime();
                    SetLoop(guid, loop);
                    return true;
                }
                case LoopPhase::BankWait:
                {
                    if (std::optional<BankResult> result = TakeBankResult(guid))
                    {
                        loop.bankFull = result->ran && result->failed;
                        if (result->ran && result->deposited)
                            TrainSay(bot, botAI, "Deposited in the guild bank", std::to_string(result->deposited) + " items");
                        return EndBagTrip(loop);
                    }
                    if (getMSTimeDiff(loop.askedMs, getMSTime()) > BANK_RESULT_WAIT_MS)
                        return EndBagTrip(loop);
                    SetLoop(guid, loop);
                    return true;
                }
                case LoopPhase::Water:
                {
                    if (bot->GetExactDist(loop.goX, loop.goY, loop.goZ) > RESUME_DISTANCE)
                        return Walk(loop, loop.goX, loop.goY, loop.goZ);
                    if (bot->isMoving())
                        bot->StopMoving();
                    loop.phase = LoopPhase::Decide;
                    loop.wake = true;
                    // Arrived but no water in reach after all: forget the spot so the next check searches again; twice in a row stops.
                    if (!FaceWater(bot))
                    {
                        loop.haveSpot = false;
                        if (++loop.castFails >= MAX_CAST_FAILS)
                            return Stop(loop, "I could not find a spot to fish from within " + YardsText(settings.waterRange) + ".");
                    }
                    SetLoop(guid, loop);
                    return true;
                }
                case LoopPhase::Decide:
                    break;
            }
            return false;
        }

        bool Walk(TrainLoop& loop, float x, float y, float z)
        {
            // MoveTo also returns false while an earlier move is still running, so only a bot that cannot move at all gives up.
            if (!MoveTo(loop.mapId, x, y, z) && !IsMovingAllowed())
                return TripFailed(loop, "I cannot move right now.");
            return true;
        }

        bool Walk(TrainLoop& loop, WorldObject* target)
        {
            if (!MoveTo(target, 2.0f) && !IsMovingAllowed())
                return TripFailed(loop, "I cannot move right now.");
            return true;
        }

        bool BackToDecide(TrainLoop& loop)
        {
            loop.phase = LoopPhase::Decide;
            loop.wake = true;
            SetLoop(bot->GetGUID(), loop);
            return true;
        }

        bool EndBagTrip(TrainLoop& loop)
        {
            loop.afterBagTrip = true;
            loop.keepShut.clear(); // there may be room for their loot now
            return BackToDecide(loop);
        }

        // A trip that failed: a bag trip goes on to the guild bank when the vendor was the problem, else it ends (step 4 decides), a rank trip waits TRAIN_RETRY_MS, a water walk searches again.
        bool TripFailed(TrainLoop& loop, std::string const& text)
        {
            TrainLog(bot, "trip failed: " + text);
            switch (loop.phase)
            {
                case LoopPhase::Vendor:
                    if (loop.hasBank)
                    {
                        loop.phase = LoopPhase::Bank;
                        BeginTrip(loop, 2.0f * bot->GetExactDist(loop.vault.x, loop.vault.y, loop.vault.z));
                        return true;
                    }
                    [[fallthrough]];
                case LoopPhase::Bank:
                case LoopPhase::BankWait:
                    TrainSayOnce(bot, botAI, text);
                    return EndBagTrip(loop);
                case LoopPhase::Water:
                    loop.haveSpot = false;
                    if (++loop.castFails >= MAX_CAST_FAILS)
                        return Stop(loop, "I could not reach any water within " + YardsText(settings.waterRange) + ".");
                    return BackToDecide(loop);
                default:
                    if (++loop.rankTripFails >= MAX_RANK_TRIP_FAILS)
                        return Stop(loop, text);
                    loop.trainFailedMs = getMSTime();
                    TrainSayOnce(bot, botAI, text + " I will keep fishing and try again in 5 minutes.");
                    return BackToDecide(loop);
            }
        }

        // Ends the loop with the reason; the weapons go back on, and its own stance and movement mode go on.
        bool Stop(TrainLoop const& /*loop*/, std::string const& reason)
        {
            std::string const what = LoopTrains(bot) ? "Stopped training Fishing" : "Stopped fishing";
            std::string text;
            EndFishing(bot, botAI, text);
            std::string why = reason;
            while (!why.empty() && why.back() == '.')
                why.pop_back();
            TrainSay(bot, botAI, what, why);
            return true;
        }
    };

    // While weapons are stored, stock equip upgrades must not swap the pole for the bot's usual weapon. What else a fishing bot leaves alone: the profession work multiplier (BotTools.cpp).
    class TofuFishingMultiplier : public Multiplier
    {
    public:
        TofuFishingMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, MULTIPLIER_NAME) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot || action->getName() != EQUIP_UPGRADES_ACTION)
                return 1.0f;
            return HasStoredGear(bot) ? 0.0f : 1.0f;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuFishingStrategy : public Strategy
    {
    public:
        TofuFishingStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_FISH, { NextAction(ACT_FISH, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_STOP, { NextAction(ACT_STOP, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(RESTORE, { NextAction(RESTORE, ACTION_EMERGENCY + 5.0f) }));
            triggers.push_back(new TriggerNode(SERVICE, { NextAction(SERVICE, ACTION_MOVE + 9.0f) }));
            triggers.push_back(new TriggerNode(TRAIN, { NextAction(TRAIN, ACTION_MOVE + 9.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuFishingMultiplier(botAI));
        }
    };

    class TofuFishingStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuFishingStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuFishingStrategy(botAI); };
        }
    };

    class TofuFishingTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuFishingTriggerContext()
        {
            creators[CMD_FISH] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_FISH); };
            creators[CMD_STOP] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_STOP); };
            creators[RESTORE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFishingRestoreTrigger(botAI); };
            creators[SERVICE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFishingServiceTrigger(botAI); };
            creators[TRAIN] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFishingTrainTrigger(botAI); };
        }
    };

    class TofuFishingActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuFishingActionContext()
        {
            creators[ACT_FISH] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishAction(botAI); };
            creators[ACT_STOP] = [](PlayerbotAI* botAI) -> Action* { return new TofuStopFishingAction(botAI); };
            creators[RESTORE] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishingRestoreAction(botAI); };
            creators[SERVICE] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishingServiceAction(botAI); };
            creators[TRAIN] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishingTrainAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuFishingStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuFishingTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuFishingActionContext());
    }
}

class TofuBotFishing_WorldScript : public WorldScript
{
public:
    TofuBotFishing_WorldScript() : WorldScript("TofuBotFishing_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        // World thread: the guild bank deposits and fish train withdrawals fishing bots asked for.
        ProcessBankRequests();
        ProcessWithdrawRequests();
        if (registered)
        {
            if (appended)
                AppendAll();
            return;
        }
        registered = true;
        // Registered even with fishing off, so a bot left with a fishing gear record keeps its weapons.
        TofuAutonomousAlt::SetHeldItemCheck(IsHeldForFishing);
        if (!settings.enable)
            return;
        TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::Fishing, { [](Player* bot) { return LoopOn(bot) || HasServiceJob(bot->GetGUID()); }, StopFishing, LoopTrains, [](Player* bot)
        {
            // It fishes where it was summoned to, not at its old spot. A trip to a trainer, vendor, or vault goes on.
            std::optional<TrainLoop> loop = GetLoop(bot->GetGUID());
            if (!loop)
                return;
            loop->haveSpot = false;
            if (loop->phase == LoopPhase::Water)
                loop->phase = LoopPhase::Decide;
            loop->wake = true;
            SetLoop(bot->GetGUID(), *loop);
        } });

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
        LOG_INFO("module", "TofuBotsAdjustments: bot fishing enabled (fish, fish train, stop fishing; an override of stance and movement mode that any movement command ends; weapons back on in combat and at the end, never sold or deposited meanwhile; vendor and guild bank within {} yards after stop fishing; a guild vault, a vendor, and below 450 for fish train a trainer within {} yards, and water within {} yards).", static_cast<uint32>(settings.serviceRange), static_cast<uint32>(settings.trainRange), static_cast<uint32>(settings.waterRange));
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

class TofuBotFishing_PlayerScript : public PlayerScript
{
public:
    TofuBotFishing_PlayerScript() : PlayerScript("TofuBotFishing_PlayerScript", { PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_UPDATE_SKILL, PLAYERHOOK_ON_LOOT_ITEM }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        ForgetService(player->GetGUID());
        // Fishing ends with the session (Chris, 2026-12-24). The gear record stays, so the restore trigger puts its weapons back on at the next login.
        if (LoopOn(player))
            SetLoopOff(player);
    }

    // fish train: a Fishing skill-up wakes the loop (the next rank may be ready).
    void OnPlayerUpdateSkill(Player* player, uint32 skillId, uint32 /*value*/, uint32 /*max*/, uint32 /*step*/, uint32 /*newValue*/) override
    {
        if (player && skillId == SKILL_FISHING && LoopOn(player))
            WakeLoop(player->GetGUID());
    }

    // The fishing loop: every looted item wakes it (the bags, and items to open).
    void OnPlayerLootItem(Player* player, Item* /*item*/, uint32 /*count*/, ObjectGuid /*lootguid*/) override
    {
        if (player && LoopOn(player))
            WakeLoop(player->GetGUID());
    }
};

void AddSC_tofubots_fishing()
{
    new TofuBotFishing_WorldScript();
    new TofuBotFishing_PlayerScript();
}
