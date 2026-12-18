/*
 * mod-tofubots-adjustments (Tofu Worldview): fishing for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * Whisper or party chat commands from the bot's master:
 * - "fish": when the bot is not fishing yet, it puts its weapons away and equips a fishing pole from its bags (the weapons it took off are stored in tofubots_bot_toggles, toggle "fishing gear"; a bot already holding a pole stores "0:0", put its best weapons back), takes the stock Hold stance ("stay chat shortcut"), turns to the nearest water, and casts mod-autofish's Auto-Fishing (900020). Repeating it while the buff Fishing the Day Away... (900021) is on does nothing.
 * - "fish train" (playerbots splits the whisper at its last space, so this is "fish" with the parameter "train"): trains Fishing to 450 hands off (toggle "fishing training"; Chris, 2026-12-18). One loop per bot checks, in order: Fishing and Auto-Fishing known, a pole, the next rank (to the nearest fishing trainer within Fishing.TrainRange; short of gold, to the nearest guild vault, else it asks its master), the bags (opens unlocked loot items such as junk boxes, then sells junk and deposits when fewer than 2 slots are free), and water (where it stands, its last spot, or the nearest shore within Fishing.WaterRange). Anything it cannot do ends training with the reason. Skill-ups and loot wake the loop at once. Follow ends it; plain "fish" leaves it on.
 * - "stop fishing": ends the buff and puts the stored weapons back; a bot still holding a pole afterwards (no record, weapons gone, or the pole was on before "fish") puts on its best weapons from its bags with the stock gear pick (EquipUpgradeAction). The stance is left as it is. Then, with a friendly vendor or a guild bank within Fishing.ServiceRange, it walks there, sells its junk and deposits its items by mod-autonomous-altbots' multibox rules (TofuAutonomousAlt::SellJunk and DepositToGuildBank), and the stay strategy brings it back.
 * - Bags full while it holds its spot with the pole (mod-autofish ended the buff): the same trip with the pole on, then back to its spot and fishing again (Chris, 2026-12-17).
 * While a fishing gear record exists, the sale and deposit (this trip, and mod-autonomous-altbots' own when the player opens a vendor or guild bank) skip the put-away weapons and every other weapon, shield, or off-hand item of common quality or better (TofuAutonomousAlt::SetHeldItemCheck; Chris, 2026-12-18: fishing bots had sold their weapons).
 * Follow while it fishes (Chris, 2026-12-18): a bot with the buff on ignores Follow (Unbot's "nc +follow,-stay" and "co -stay", stock "follow", party or whisper): trigger "tofu fishing hold" puts the stay strategy back where it stands, and the multiplier zeroes stock "follow" and "follow chat shortcut" so it never takes a step. A bot that did not start fishing (no buff) follows as before, so Follow gathers only the idle ones. "stop fishing", then Follow, brings a fishing bot along.
 * Trigger "tofu fishing restore" puts the stored weapons back by itself when the bot is in combat, or when the buff is gone and the bot no longer holds the stay strategy (stock "follow", or Unbot's Follow "nc +follow,-stay", replaced it). Multiplier "tofu fishing" keeps stock "equip upgrades packet action" from swapping the pole for a weapon while weapons are stored, and, while the bot is out of combat with weapons stored, keeps it out of fights and in place: no assist, attack, or spell cast (heals and buffs included) and no walking off to loot, eat, drink, or reach a target, while every chat command still runs (a commanded "attack" too). Before 2026-12-17 the bot went stock "passive" instead, which also dropped every chat command but follow and stay ones, "stop fishing" included.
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
#include "Group.h"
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
#include "AttackAction.h"
#include "ChatCommandTrigger.h"
#include "ChatHelper.h"
#include "EquipAction.h"
#include "Event.h"
#include "FishingAction.h"
#include "GenericSpellActions.h"
#include "MovementActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PositionValue.h"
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

#include "BotToggles.h"
#include "TofuAutonomousAlt.h"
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
    std::string const RESUME = "tofu fishing resume";                         // fish again at its spot after a bags-full trip
    std::string const BAGS_FULL = "tofu fishing bags full";                   // the catch no longer fits while it holds its spot
    std::string const TRAIN = "tofu fishing train";                           // fish train: the loop (checks, trips, fishing)
    std::string const HOLD = "tofu fishing hold";                             // a bot with the buff on lost stay (Follow): put it back where it stands
    std::string const FOLLOW_ACTION = "follow";                               // stock: walks the bot to its formation spot by its master
    std::string const FOLLOW_SHORTCUT = "follow chat shortcut";              // stock action of the chat command "follow"
    std::string const PARAM_TRAIN = "train";
    std::string const TRAIN_TOGGLE = "fishing training";                      // value "1" while fish train is on
    std::string const MULTIPLIER_NAME = "tofu fishing";
    std::string const EQUIP_UPGRADES_ACTION = "equip upgrades packet action"; // stock: swaps in "better" gear now and then, which would take the pole off
    std::string const STAY_SHORTCUT = "stay chat shortcut";                   // stock "stay" whisper: Hold where it stands
    std::string const GEAR_TOGGLE = "fishing gear";                           // value "<main hand item GUID low>:<off hand item GUID low>", 0 for an empty slot
    std::string const COMMANDED_ATTACK = "attack my target";                  // stock action of the chat command "attack" (and "@<role> attack")
    // Stock and Tofu actions that start or join a fight, or walk the bot off its spot, none of them a chat command; zeroed while it fishes out of combat.
    std::set<std::string> const WHILE_FISHING = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "tofu dailies engage", "tofu dailies opener", "tofu death grip", "tofu dark command", "reach melee", "reach spell", "reach party member to heal", "reach party member to resurrect", "loot", "move to loot", "open loot", "eat", "drink" };

    // Owned by mod-autofish (registry 900020 to 900029).
    constexpr uint32 SPELL_AUTO_FISHING = 900020;
    constexpr uint32 SPELL_FISHING_BUFF = 900021;

    // Where the cast can land: stock FishingAction's MIN_DISTANCE_TO_WATER and MAX_DISTANCE_TO_WATER (playerbots fork c84a3f3).
    constexpr float WATER_MIN_DISTANCE = 10.0f;
    constexpr float WATER_MAX_DISTANCE = 20.0f;
    constexpr float WATER_SEARCH_STEP = 2.5f;
    constexpr int WATER_DIRECTIONS = 32;
    constexpr int32 RESTORE_INTERVAL_MS = 1000;
    constexpr int32 SERVICE_CHECK_MS = 1000;           // bags-full check while holding with the pole
    constexpr uint32 SERVICE_BASE_MS = 30 * IN_MILLISECONDS;
    constexpr float SERVICE_WALK_SPEED = 7.0f;         // yards per second on foot, for the trip timeout
    constexpr uint32 BANK_RESULT_WAIT_MS = 5 * IN_MILLISECONDS;
    constexpr float RESUME_DISTANCE = 2.0f;            // back within this of its stay point: fish again
    constexpr uint32 LOOP_CHECK_MS = 5000;             // fish train: the loop checks this often without a skill-up or loot
    constexpr uint32 BAG_MARGIN = 2;                   // fish train: fewer free bag slots than this starts the bag trip (a catch can be 2 items)
    constexpr uint32 FOLLOW_WINDOW_MS = 10000;         // fish train: losing stay this soon after a follow command from the master is Follow, else a strategy reset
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
    // guild bank, each only when one is within Fishing.ServiceRange of where the bot stood. With refish (its bags filled
    // while it held its spot) it goes back to its spot and fishes again.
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
        bool refish = false;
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
    std::unordered_map<ObjectGuid, bool> resumePending;           // bot -> fish again once back at its spot
    std::unordered_map<ObjectGuid, bool> fullSaid;                // bot -> already said its bags are full (no trip possible)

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

    bool IsResumePending(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        return resumePending.count(guid) != 0;
    }

    void SetResumePending(ObjectGuid guid, bool pending)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        if (pending)
            resumePending[guid] = true;
        else
            resumePending.erase(guid);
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
        resumePending.erase(guid);
        fullSaid.erase(guid);
    }

    bool FullSaid(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        return fullSaid.count(guid) != 0;
    }

    void SetFullSaid(ObjectGuid guid, bool said)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        if (said)
            fullSaid[guid] = true;
        else
            fullSaid.erase(guid);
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

    // Starts the trip when a vendor or a guild bank is near. Returns false when neither is (nothing to do).
    bool StartService(Player* bot, bool refish)
    {
        if (settings.serviceRange <= 0.0f || HasServiceJob(bot->GetGUID()))
            return false;
        Creature* vendor = NearestVendor(bot, settings.serviceRange);
        GameObject* bank = bot->GetGuildId() ? NearestGuildBank(bot, settings.serviceRange) : nullptr;
        if (!vendor && !bank)
            return false;
        ServiceJob job;
        job.phase = vendor ? ServicePhase::Vendor : ServicePhase::Bank;
        job.vendor = vendor ? vendor->GetGUID() : ObjectGuid::Empty;
        job.bank = bank ? bank->GetGUID() : ObjectGuid::Empty;
        job.startMs = getMSTime();
        // There and back, twice the range on foot, plus slack.
        job.timeoutMs = SERVICE_BASE_MS + static_cast<uint32>(4.0f * settings.serviceRange / SERVICE_WALK_SPEED * IN_MILLISECONDS);
        job.refish = refish;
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


    // ---------------------------------------------------------------- fish train: fish, learn each rank, stop at 450

    bool TrainingOn(Player* bot)
    {
        return bot && TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), TRAIN_TOGGLE);
    }

    void SetTraining(Player* bot, bool on)
    {
        TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), TRAIN_TOGGLE, on);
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
    //   2. A fishing pole equipped or in the bags, else stop and report.
    //   3. At 450: done. When the next rank can be learned: no fishing trainer within TrainRange -> stop and report; enough gold -> to the trainer;
    //      short -> to the nearest guild vault for the rest; no guild, no vault, or the bank refused -> ask the master for the gold (said once) and keep fishing,
    //      going as soon as its money covers it. A rank the trainer will not teach yet (level) is skipped.
    //   4. Open every lootable, unlocked item in the bags (junk boxes, clams); locked lockboxes stay shut. Fewer than BAG_MARGIN free slots -> sell junk at the
    //      nearest vendor and deposit at the nearest guild vault within TrainRange; neither, or still short afterwards -> stop and report.
    //   5. Fishing: cast from where it stands when water is in reach, else walk to its last spot, else to the nearest shore with water within WaterRange; none -> stop and report.
    // A skill-up of Fishing and every looted item wake the loop at once; otherwise it checks every LOOP_CHECK_MS. A fight puts the weapons back on and the loop goes on after it.
    // Follow (a follow command from the master) ends training; a strategy reset (relog, group change) does not: the loop puts the stay strategy back at its spot.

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
        bool afterBagTrip = false;  // the last bag trip just ended: still short means stop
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
    std::unordered_map<ObjectGuid, uint32> followAsked;           // bot -> getMSTime() of the master's last follow command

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

    // On the move for the loop (a trip, or walking to water): the stock stay strategy must not walk it back.
    bool LoopTraveling(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = loops.find(guid);
        return itr != loops.end() && itr->second.phase != LoopPhase::Decide;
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

    void NoteFollow(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        followAsked[guid] = getMSTime();
    }

    bool FollowAskedRecently(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = followAsked.find(guid);
        return itr != followAsked.end() && getMSTimeDiff(itr->second, getMSTime()) <= FOLLOW_WINDOW_MS;
    }

    void ForgetFollow(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        followAsked.erase(guid);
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
        followAsked.erase(guid);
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

    // An item in the bags the bot can open: it carries loot (junk boxes, clams, crates), is not a wrapped gift, and is not locked (a lockbox that was never picked).
    bool CanOpen(Item* item)
    {
        ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
        if (!proto || !proto->HasFlag(ITEM_FLAG_HAS_LOOT) || item->IsWrapped())
            return false;
        if (proto->LockID && item->IsLocked())
            return false;
        return !item->IsInTrade() && !item->IsEquipped();
    }

    // Opens one such item through the client's handler (WorldSession::HandleOpenItemOpcode: the core's checks and OnPlayerBeforeOpenItem hooks run), takes everything that fits, and closes the loot (an emptied item is destroyed). Returns true when it opened one.
    bool OpenOneItem(Player* bot, std::string& opened, std::set<ObjectGuid::LowType>& keepShut)
    {
        if (!bot->GetLootGUID().IsEmpty())
            return false;
        for (Item* item : BagItems(bot))
        {
            if (!CanOpen(item) || keepShut.count(item->GetGUID().GetCounter()))
                continue;
            ObjectGuid const itemGuid = item->GetGUID();
            opened = item->GetTemplate()->Name1;
            WorldPacket packet(CMSG_OPEN_ITEM, 2);
            packet << item->GetBagSlot() << item->GetSlot();
            bot->GetSession()->HandleOpenItemOpcode(packet);
            if (bot->GetLootGUID() != itemGuid)
            {
                keepShut.insert(itemGuid.GetCounter()); // the core refused it; nothing is open, and it is not tried again (the next item gets its turn)
                return false;
            }
            Item* open = bot->GetItemByGuid(itemGuid);
            if (open)
            {
                Loot* loot = &open->loot;
                uint32 slots = uint32(loot->items.size());
                QuestItemMap const& questItems = loot->GetPlayerQuestItems();
                auto questItr = questItems.find(bot->GetGUID());
                if (questItr != questItems.end())
                    slots += uint32(questItr->second->size());
                for (uint32 slot = 0; slot < slots && slot <= 0xFF; ++slot)
                {
                    QuestItem* questItem = nullptr;
                    QuestItem* ffaItem = nullptr;
                    QuestItem* condItem = nullptr;
                    LootItem* lootItem = loot->LootItemInSlot(slot, bot, &questItem, &ffaItem, &condItem);
                    if (!lootItem)
                        continue;
                    bool const looted = questItem ? questItem->is_looted : (ffaItem ? ffaItem->is_looted : (condItem ? condItem->is_looted : lootItem->is_looted));
                    if (looted || !lootItem->AllowedForPlayer(bot, loot->sourceWorldObjectGUID))
                        continue;
                    InventoryResult msg = EQUIP_ERR_OK;
                    bot->StoreLootItem(uint8(slot), loot, msg);
                }
                if (loot->gold > 0)
                {
                    bot->ModifyMoney(loot->gold);
                    loot->gold = 0;
                }
            }
            bot->GetSession()->DoLootRelease(itemGuid);
            // An emptied item is destroyed by the release; one still holding loot (it did not fit, or is not the bot's to take) is left shut from now on.
            if (bot->GetItemByGuid(itemGuid))
                keepShut.insert(itemGuid.GetCounter());
            return true;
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

    // Active when stored weapons should go back on: in combat, or the buff is gone and the bot no longer holds the stay strategy.
    class TofuFishingRestoreTrigger : public Trigger
    {
    public:
        TofuFishingRestoreTrigger(PlayerbotAI* botAI) : Trigger(botAI, RESTORE, RESTORE_INTERVAL_MS) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || !HasStoredGear(bot))
                return false;
            if (bot->IsInCombat())
                return true;
            // fish train: the loop decides (Follow ends training and restores the weapons; a strategy reset puts stay back).
            if (TrainingOn(bot))
                return false;
            return !bot->HasAura(SPELL_FISHING_BUFF) && !botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT);
        }
    };

    // Active while the bot fishes (buff on) out of combat and has lost the stay strategy: Follow (Unbot's "nc +follow,-stay" and "co -stay") or a strategy reset.
    class TofuFishingHoldTrigger : public Trigger
    {
    public:
        TofuFishingHoldTrigger(PlayerbotAI* botAI) : Trigger(botAI, HOLD) {}

        bool IsActive() override
        {
            return bot && bot->IsAlive() && !bot->IsInCombat() && bot->HasAura(SPELL_FISHING_BUFF) && !botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT);
        }
    };

    // Fishing bots ignore Follow (Chris, 2026-12-18): stay goes back on in both engines, held where it stands (it has not moved: the multiplier zeroes stock follow while the buff is on). Silent, so a group Follow does not make every fishing bot speak. Not the stock "stay chat shortcut": it calls PlayerbotAI::Reset and says "Staying".
    class TofuFishingHoldAction : public Action
    {
    public:
        TofuFishingHoldAction(PlayerbotAI* botAI) : Action(botAI, HOLD) {}

        bool Execute(Event /*event*/) override
        {
            botAI->ChangeStrategy("+stay,-follow", BOT_STATE_NON_COMBAT);
            botAI->ChangeStrategy("+stay,-follow", BOT_STATE_COMBAT);
            PositionMap& positions = context->GetValue<PositionMap&>("position")->Get();
            for (char const* key : { "stay", "return" })
            {
                PositionInfo pos = positions[key];
                pos.Set(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetMapId());
                positions[key] = pos;
            }
            // fish train: this Follow does not end training.
            ForgetFollow(bot->GetGUID());
            return true;
        }
    };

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

            bool const train = param == PARAM_TRAIN;
            if (train)
            {
                if (FishingSkill(bot) >= FISHING_MAX_SKILL)
                    botAI->TellMaster("My Fishing is already at 450, so I will just fish.");
                else
                {
                    // The loop does everything from here: checks, trips, and fishing. Every "fish train" starts it fresh at once.
                    bool const wasOn = TrainingOn(bot);
                    ForgetTraining(bot->GetGUID());
                    DropServiceJob(bot->GetGUID());
                    SetResumePending(bot->GetGUID(), false);
                    SetFullSaid(bot->GetGUID(), false);
                    SetTraining(bot, true);
                    TrainLoop loop;
                    SetLoop(bot->GetGUID(), loop);
                    if (!wasOn)
                        TrainSay(bot, botAI, "Training Fishing to 450: I will fish, learn each rank, keep my bags clear, and tell you if anything stops me.");
                    if (!bot->IsInCombat())
                        botAI->DoSpecificAction(STAY_SHORTCUT, Event(), true);
                    return true;
                }
            }
            else if (TrainingOn(bot))
            {
                botAI->TellMaster("I am training Fishing to 450. Whisper 'stop fishing' to end it.");
                return true;
            }

            // Already fishing: nothing to change, so clicking again never takes the pole off.
            if (bot->HasAura(SPELL_FISHING_BUFF))
                return true;
            if (bot->IsInCombat())
                return false;

            std::string text;
            if (!EquipPole(bot, text))
            {
                botAI->TellMaster(text);
                return false;
            }

            // Hold where it stands (stock "stay"). The fishing multiplier keeps it out of fights while its weapons are stored.
            botAI->DoSpecificAction(STAY_SHORTCUT, Event(), true);

            // A trip after an earlier session is over: this one starts here.
            DropServiceJob(bot->GetGUID());
            SetResumePending(bot->GetGUID(), false);
            SetFullSaid(bot->GetGUID(), false);

            // With no Auto-Fishing (class bots never learn it) or no water in reach, it says why and holds with the pole (Chris, 2026-12-18; silent before).
            if (!bot->HasSpell(SPELL_AUTO_FISHING))
            {
                botAI->TellMaster("I can't use Auto-Fishing.");
                return false;
            }
            if (!FaceWater(bot))
            {
                botAI->TellMaster("I see no water 10 to 20 yards from me.");
                return false;
            }
            bot->StopMoving();
            if (bot->CastSpell(bot, SPELL_AUTO_FISHING, false) != SPELL_CAST_OK)
            {
                botAI->TellMaster("Auto-Fishing would not start here.");
                return false;
            }
            return true;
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
            if (bot->HasAura(SPELL_FISHING_BUFF))
                bot->RemoveAurasDueToSpell(SPELL_FISHING_BUFF);
            bot->InterruptNonMeleeSpells(false);
            SetResumePending(bot->GetGUID(), false);
            SetFullSaid(bot->GetGUID(), false);
            DropServiceJob(bot->GetGUID());
            ForgetTraining(bot->GetGUID());
            SetTraining(bot, false);
            // With nothing stored, a bot still holding a pole puts on its best weapons all the same.
            bool const holdingPole = IsFishingPole(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND));
            std::string const text = RestoreGear(bot, botAI, holdingPole);
            botAI->TellMaster(text.empty() ? "I am not fishing." : text);
            // Then sell and deposit when a vendor or guild bank is near (it walks back to its spot afterwards while on Hold).
            if (!bot->IsInCombat())
                StartService(bot, false);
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
            // A fight keeps fish train on: the loop goes on after it (the trigger leaves training bots out of combat to the loop).
            std::string const text = RestoreGear(bot, botAI, false);
            if (!text.empty())
                botAI->TellMaster(text);
            return !text.empty();
        }
    };

    // Holding its spot with the pole, the buff gone, and no bag slot free: the catch no longer fits (mod-autofish ended
    // the buff). Checked every SERVICE_CHECK_MS.
    class TofuFishingBagsFullTrigger : public Trigger
    {
    public:
        TofuFishingBagsFullTrigger(PlayerbotAI* botAI) : Trigger(botAI, BAGS_FULL, SERVICE_CHECK_MS) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || bot->IsInCombat() || !HasStoredGear(bot) || bot->HasAura(SPELL_FISHING_BUFF))
                return false;
            if (!botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT) || bot->GetFreeInventorySpace() > 0)
                return false;
            ObjectGuid const guid = bot->GetGUID();
            return !TrainingOn(bot) && !HasServiceJob(guid) && !IsResumePending(guid) && !FullSaid(guid);
        }
    };

    class TofuFishingBagsFullAction : public Action
    {
    public:
        TofuFishingBagsFullAction(PlayerbotAI* botAI) : Action(botAI, BAGS_FULL) {}

        bool Execute(Event /*event*/) override
        {
            if (!IsFishingBot(bot, botAI))
                return false;
            if (StartService(bot, true))
                return true;
            SetFullSaid(bot->GetGUID(), true);
            botAI->TellMaster("My bags are full, and no vendor or guild bank is near.");
            return true;
        }
    };

    class TofuFishingServiceTrigger : public Trigger
    {
    public:
        TofuFishingServiceTrigger(PlayerbotAI* botAI) : Trigger(botAI, SERVICE) {}

        bool IsActive() override
        {
            return bot && !bot->IsInCombat() && HasServiceJob(bot->GetGUID());
        }
    };

    // Walks to the vendor and sells, then to the guild bank and deposits (on the world thread), then ends; a bot on
    // Hold walks back to its spot by the stock stay strategy afterwards.
    class TofuFishingServiceAction : public MovementAction
    {
    public:
        TofuFishingServiceAction(PlayerbotAI* botAI) : MovementAction(botAI, SERVICE) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<ServiceJob> job = GetServiceJob(bot->GetGUID());
            if (!job)
                return false;
            // Called away (follow replaced stay), dead, or no longer an own bot: the trip ends without a word.
            if (!IsFishingBot(bot, botAI) || !bot->IsAlive() || !botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            {
                DropServiceJob(bot->GetGUID());
                SetResumePending(bot->GetGUID(), false);
                return false;
            }
            if (getMSTimeDiff(job->startMs, getMSTime()) > job->timeoutMs)
            {
                botAI->TellMaster("I could not finish selling and banking in time.");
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
                            botAI->TellMaster("Sold " + std::to_string(sold) + " items for " + ChatHelper::formatMoney(money) + ".");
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
                            botAI->TellMaster("Deposited " + std::to_string(result->deposited) + " items in the guild bank.");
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
                botAI->TellMaster("I cannot move right now.");
                std::optional<ServiceJob> job = GetServiceJob(bot->GetGUID());
                return job ? Finish(*job) : false;
            }
            return true;
        }

        bool Finish(ServiceJob const& job)
        {
            DropServiceJob(bot->GetGUID());
            if (job.refish)
                SetResumePending(bot->GetGUID(), true);
            return true;
        }
    };

    // After a bags-full trip: back at its stay point, out of combat and still holding with the pole, it fishes again.
    class TofuFishingResumeTrigger : public Trigger
    {
    public:
        TofuFishingResumeTrigger(PlayerbotAI* botAI) : Trigger(botAI, RESUME, SERVICE_CHECK_MS) {}

        bool IsActive() override
        {
            return bot && bot->IsAlive() && !bot->IsInCombat() && !TrainingOn(bot) && IsResumePending(bot->GetGUID()) && !HasServiceJob(bot->GetGUID());
        }
    };

    class TofuFishingResumeAction : public Action
    {
    public:
        TofuFishingResumeAction(PlayerbotAI* botAI) : Action(botAI, RESUME) {}

        bool Execute(Event /*event*/) override
        {
            ObjectGuid const guid = bot->GetGUID();
            if (!IsFishingBot(bot, botAI) || !HasStoredGear(bot) || !botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT) || bot->HasAura(SPELL_FISHING_BUFF))
            {
                SetResumePending(guid, false);
                return false;
            }
            PositionInfo stay = context->GetValue<PositionMap&>("position")->Get()["stay"];
            if (stay.isSet() && bot->GetExactDist(stay.x, stay.y, stay.z) > RESUME_DISTANCE)
                return false; // the stay strategy is still walking it back
            if (bot->isMoving())
                return false;
            SetResumePending(guid, false);
            if (bot->GetFreeInventorySpace() == 0)
            {
                SetFullSaid(guid, true);
                botAI->TellMaster("My bags are still full.");
                return true;
            }
            return CastAutoFishing(bot);
        }
    };


    // fish train: every tick while training is on, out of combat (a fight pauses the loop; the restore trigger puts the weapons on for it).
    class TofuFishingTrainTrigger : public Trigger
    {
    public:
        TofuFishingTrainTrigger(PlayerbotAI* botAI) : Trigger(botAI, TRAIN) {}

        bool IsActive() override
        {
            return bot && bot->IsAlive() && !bot->IsInCombat() && TrainingOn(bot) && IsFishingBot(bot, botAI);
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

            // Follow ends training; a strategy reset (relog, group change) only took the stay strategy away: put it back at its spot.
            if (!botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            {
                if (FollowAskedRecently(guid))
                    return Stop(loop, "following you.");
                botAI->ChangeStrategy("+stay", BOT_STATE_NON_COMBAT);
                botAI->ChangeStrategy("+stay", BOT_STATE_COMBAT);
                if (loop.haveSpot && loop.spotMap == bot->GetMapId())
                    HoldHere(loop.spotX, loop.spotY, loop.spotZ);
                else
                    HoldHere(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
                TrainLog(bot, "put the stay strategy back after a strategy reset");
                loop.wake = true;
                SetLoop(guid, loop);
                return true;
            }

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
                return Stop(loop, "I have no fishing pole.");

            // 3. The next rank.
            if (FishingSkill(bot) >= FISHING_MAX_SKILL)
                return Finish();
            if (RankMayBeReady(bot) && !Elapsed(loop.trainFailedMs, TRAIN_RETRY_MS))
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

            // 4. Bags: open what can be opened, then keep BAG_MARGIN slots free.
            std::string opened;
            if (bot->GetFreeInventorySpace() >= BAG_MARGIN && OpenOneItem(bot, opened, loop.keepShut))
            {
                TrainLog(bot, "opened " + opened);
                loop.wake = true;
                SetLoop(guid, loop);
                return true;
            }
            if (bot->GetFreeInventorySpace() < BAG_MARGIN)
            {
                if (loop.afterBagTrip)
                    return Stop(loop, "My bags are still full after selling and banking.");
                return StartBagTrip(loop);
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
            std::string text = "Off to learn " + rank + " (" + ChatHelper::formatMoney(plan.cost) + ").";
            if (loop.need)
                text += " I am taking " + ChatHelper::formatMoney(loop.need) + " from the guild bank first.";
            TrainSay(bot, botAI, text);
            return true;
        }

        bool StartBagTrip(TrainLoop& loop)
        {
            std::optional<VendorSpawn> vendor = NearestVendorSpawn(bot, settings.trainRange);
            std::optional<VaultSpawn> bank = bot->GetGuildId() ? NearestVault(bot, settings.trainRange) : std::nullopt;
            if (!vendor && !bank)
                return Stop(loop, "My bags are full, and no vendor or guild bank is within " + YardsText(settings.trainRange) + ".");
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
                    HoldHere(loop.spotX, loop.spotY, loop.spotZ);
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
                    TrainSay(bot, botAI, "Learned " + rank + " for " + ChatHelper::formatMoney(paid) + ". Back to fishing.");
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
                            TrainSay(bot, botAI, "Sold " + std::to_string(sold) + " items for " + ChatHelper::formatMoney(money) + ".");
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
                        if (result->ran && result->deposited)
                            TrainSay(bot, botAI, "Deposited " + std::to_string(result->deposited) + " items in the guild bank.");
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
                    HoldHere(loop.goX, loop.goY, loop.goZ);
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
            return BackToDecide(loop);
        }

        // A trip that failed: a bag trip ends (the next check stops when the bags are still full), a rank trip waits TRAIN_RETRY_MS, a water walk searches again.
        bool TripFailed(TrainLoop& loop, std::string const& text)
        {
            TrainLog(bot, "trip failed: " + text);
            switch (loop.phase)
            {
                case LoopPhase::Vendor:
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

        // The stock stay position, so the stay strategy keeps it here (its return action moves the stay point to wherever a bot more than ReactDistance away stands).
        void HoldHere(float x, float y, float z)
        {
            PositionMap& positions = context->GetValue<PositionMap&>("position")->Get();
            PositionInfo stay = positions["stay"];
            stay.Set(x, y, z, bot->GetMapId());
            positions["stay"] = stay;
        }

        // Ends training with the reason: fishing stops, the weapons go back on, and the bot stays where it is (or follows, when Follow ended it).
        bool Stop(TrainLoop const& /*loop*/, std::string const& reason)
        {
            SetTraining(bot, false);
            ForgetTraining(bot->GetGUID());
            if (bot->HasAura(SPELL_FISHING_BUFF))
                bot->RemoveAurasDueToSpell(SPELL_FISHING_BUFF);
            bot->InterruptNonMeleeSpells(false);
            bool const holdingPole = IsFishingPole(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND));
            RestoreGear(bot, botAI, holdingPole);
            if (botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
                HoldHere(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
            TrainSay(bot, botAI, "Stopped training Fishing: " + reason);
            return true;
        }

        // 450: announce it, stop training and fishing, put the weapons back on, and sell and deposit when a vendor or guild bank is near.
        bool Finish()
        {
            TrainSay(bot, botAI, "Fishing is at 450. I am done training.");
            SetTraining(bot, false);
            ForgetTraining(bot->GetGUID());
            if (bot->HasAura(SPELL_FISHING_BUFF))
                bot->RemoveAurasDueToSpell(SPELL_FISHING_BUFF);
            bot->InterruptNonMeleeSpells(false);
            std::string const text = RestoreGear(bot, botAI, true);
            if (!text.empty())
                botAI->TellMaster(text);
            StartService(bot, false);
            return true;
        }
    };

    // While weapons are stored: stock equip upgrades must not swap the pole for the bot's usual weapon, and, out of combat, the bot stays out of fights and in place while every chat command still runs (Chris, 2026-12-17).
    class TofuFishingMultiplier : public Multiplier
    {
    public:
        TofuFishingMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, MULTIPLIER_NAME) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;
            std::string const name = action->getName();
            // A fish train trip or walk to water: the stock stay strategy must not walk it back, stop it, or move its stay point while it is away.
            if ((name == "return to stay position" || name == "stay") && LoopTraveling(bot->GetGUID()))
                return 0.0f;
            // Fishing (buff on) out of combat: Follow moves only the bots that are not fishing (Chris, 2026-12-18); the hold trigger puts stay back.
            if ((name == FOLLOW_ACTION || name == FOLLOW_SHORTCUT) && !bot->IsInCombat() && bot->HasAura(SPELL_FISHING_BUFF))
                return 0.0f;
            if (!HasStoredGear(bot))
                return 1.0f;

            if (name == EQUIP_UPGRADES_ACTION)
                return 0.0f;
            // Attacked itself: the restore trigger puts the weapons back and the bot fights as usual.
            if (bot->IsInCombat())
                return 1.0f;
            if (name == COMMANDED_ATTACK)
                return 1.0f;
            if (WHILE_FISHING.count(name))
                return 0.0f;
            // Auto attack (MeleeAction) and every other attack, and every spell cast, which would also break the fishing.
            if (dynamic_cast<AttackAction*>(action) || dynamic_cast<CastSpellAction*>(action))
                return 0.0f;
            return 1.0f;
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
            triggers.push_back(new TriggerNode(HOLD, { NextAction(HOLD, ACTION_EMERGENCY + 6.0f) }));
            triggers.push_back(new TriggerNode(RESTORE, { NextAction(RESTORE, ACTION_EMERGENCY + 5.0f) }));
            triggers.push_back(new TriggerNode(BAGS_FULL, { NextAction(BAGS_FULL, ACTION_MOVE + 10.0f) }));
            triggers.push_back(new TriggerNode(SERVICE, { NextAction(SERVICE, ACTION_MOVE + 9.0f) }));
            triggers.push_back(new TriggerNode(RESUME, { NextAction(RESUME, ACTION_MOVE + 8.0f) }));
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
            creators[HOLD] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFishingHoldTrigger(botAI); };
            creators[RESTORE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFishingRestoreTrigger(botAI); };
            creators[BAGS_FULL] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFishingBagsFullTrigger(botAI); };
            creators[SERVICE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFishingServiceTrigger(botAI); };
            creators[RESUME] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFishingResumeTrigger(botAI); };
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
            creators[HOLD] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishingHoldAction(botAI); };
            creators[RESTORE] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishingRestoreAction(botAI); };
            creators[BAGS_FULL] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishingBagsFullAction(botAI); };
            creators[SERVICE] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishingServiceAction(botAI); };
            creators[RESUME] = [](PlayerbotAI* botAI) -> Action* { return new TofuFishingResumeAction(botAI); };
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
        LOG_INFO("module", "TofuBotsAdjustments: bot fishing enabled (fish, fish train, stop fishing; Hold while fishing, out of fights but answering commands, weapons back on combat or follow, Follow ignored while the buff is on; vendor and guild bank within {} yards after fishing, put-away weapons never sold or deposited; fish train to 450 with a trainer, guild vault, and vendor within {} yards and water within {} yards).", static_cast<uint32>(settings.serviceRange), static_cast<uint32>(settings.trainRange), static_cast<uint32>(settings.waterRange));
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

namespace
{
    // A follow command from the master: stock "follow" (with an optional role prefix), or a strategy change that adds follow or removes stay (Unbot's Follow sends "nc +follow,-stay" and "co -stay").
    bool IsFollowCommand(std::string msg)
    {
        std::transform(msg.begin(), msg.end(), msg.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        while (!msg.empty() && msg[0] == '@')
        {
            size_t const space = msg.find(' ');
            if (space == std::string::npos)
                return false;
            msg = msg.substr(space + 1);
        }
        size_t const first = msg.find_first_not_of(' ');
        if (first == std::string::npos)
            return false;
        msg = msg.substr(first);
        if (msg == "follow" || msg.rfind("follow ", 0) == 0)
            return true;
        if (msg.rfind("nc ", 0) == 0 || msg.rfind("co ", 0) == 0)
            return msg.find("+follow") != std::string::npos || msg.find("-stay") != std::string::npos;
        return false;
    }

    void NoteFollowIfTraining(Player* target)
    {
        // A bot fishing right now ignores Follow, so the command does not end its training.
        if (target && TrainingOn(target) && !target->HasAura(SPELL_FISHING_BUFF))
            NoteFollow(target->GetGUID());
    }
}

class TofuBotFishing_PlayerScript : public PlayerScript
{
public:
    TofuBotFishing_PlayerScript() : PlayerScript("TofuBotFishing_PlayerScript", { PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_UPDATE_SKILL, PLAYERHOOK_ON_LOOT_ITEM, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            ForgetService(player->GetGUID());
    }

    // fish train: a Fishing skill-up wakes the loop (the next rank may be ready).
    void OnPlayerUpdateSkill(Player* player, uint32 skillId, uint32 /*value*/, uint32 /*max*/, uint32 /*step*/, uint32 /*newValue*/) override
    {
        if (player && skillId == SKILL_FISHING && TrainingOn(player))
            WakeLoop(player->GetGUID());
    }

    // fish train: every looted item wakes the loop (the bags, and items to open).
    void OnPlayerLootItem(Player* player, Item* /*item*/, uint32 /*count*/, ObjectGuid /*lootguid*/) override
    {
        if (player && TrainingOn(player))
            WakeLoop(player->GetGUID());
    }

    // Follow commands from the master end fish train; the loop tells them from a strategy reset by this note. Never blocks the message.
    bool OnPlayerCanUseChat(Player* /*player*/, uint32 /*type*/, uint32 /*language*/, std::string& msg, Player* receiver) override
    {
        if (settings.enable && receiver && IsFollowCommand(msg))
            NoteFollowIfTraining(receiver);
        return true;
    }

    bool OnPlayerCanUseChat(Player* /*player*/, uint32 /*type*/, uint32 /*language*/, std::string& msg, Group* group) override
    {
        if (!settings.enable || !group || !IsFollowCommand(msg))
            return true;
        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
            NoteFollowIfTraining(itr->GetSource());
        return true;
    }
};

void AddSC_tofubots_fishing()
{
    new TofuBotFishing_WorldScript();
    new TofuBotFishing_PlayerScript();
}
