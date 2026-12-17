/*
 * mod-tofubots-adjustments (Tofu Worldview): fishing for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * Whisper or party chat commands from the bot's master:
 * - "fish": when the bot is not fishing yet, it puts its weapons away and equips a fishing pole from its bags (the weapons it took off are stored in tofubots_bot_toggles, toggle "fishing gear"; a bot already holding a pole stores "0:0", put its best weapons back), takes the stock Hold stance ("stay chat shortcut"), turns to the nearest water, and casts mod-autofish's Auto-Fishing (900020). Repeating it while the buff Fishing the Day Away... (900021) is on does nothing.
 * - "fish train" (playerbots splits the whisper at its last space, so this is "fish" with the parameter "train"): the same, and training Fishing (toggle "fishing training"): whenever the next Fishing rank can be learned, the bot walks to the nearest fishing trainer within Fishing.TrainRange, first to a guild vault there for the gold it lacks (Guild::HandleMemberWithdrawMoney on the world thread, so the rank's gold rights and daily limit apply), learns the rank (Trainer::TeachSpell), and walks back to its spot and fishes again (Chris, 2026-12-17). Plain "fish" turns training off.
 * - "stop fishing": ends the buff and puts the stored weapons back; a bot still holding a pole afterwards (no record, weapons gone, or the pole was on before "fish") puts on its best weapons from its bags with the stock gear pick (EquipUpgradeAction). The stance is left as it is. Then, with a friendly vendor or a guild bank within Fishing.ServiceRange, it walks there, sells its junk and deposits its items by mod-autonomous-altbots' multibox rules (TofuAutonomousAlt::SellJunk and DepositToGuildBank), and the stay strategy brings it back.
 * - Bags full while it holds its spot with the pole (mod-autofish ended the buff): the same trip with the pole on, then back to its spot and fishing again (Chris, 2026-12-17).
 * Trigger "tofu fishing restore" puts the stored weapons back by itself when the bot is in combat, or when the buff is gone and the bot no longer holds the stay strategy (stock "follow", or Unbot's Follow "nc +follow,-stay", replaced it). Multiplier "tofu fishing" keeps stock "equip upgrades packet action" from swapping the pole for a weapon while weapons are stored, and, while the bot is out of combat with weapons stored, keeps it out of fights and in place: no assist, attack, or spell cast (heals and buffs included) and no walking off to loot, eat, drink, or reach a target, while every chat command still runs (a commanded "attack" too). Before 2026-12-17 the bot went stock "passive" instead, which also dropped every chat command but follow and stay ones, "stop fishing" included.
 *
 * No playerbots file is edited: the strategy "tofu fishing", its triggers, and its actions are registered into the ten class registries on the first world tick (only when TofuBotsAdjustments.Fishing.Enable is 1 at startup), and "+tofu fishing" is appended to playerbots' CombatStrategies and NonCombatStrategies every tick so it survives strategy resets. Random bots are built from the RandomBot lists and never get it.
 */

#include "CellImpl.h"
#include "Config.h"
#include "Creature.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "ItemPackets.h"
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
    std::string const TRAIN = "tofu fishing train";                           // fish train: learn the next Fishing rank when it can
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
    constexpr int32 TRAIN_CHECK_MS = 5000;             // fish train: is the next rank learnable
    constexpr uint32 FISHING_MAX_SKILL = 450;          // Grand Master: nothing left to learn
    constexpr uint32 RANK_LEARN_MARGIN = 25;           // a rank can be learned 25 points below the current rank's cap (trainer list 97: 50, 125, 200, 275, 350)

    struct Settings
    {
        bool enable = false;
        float serviceRange = 50.0f; // vendor and guild bank within this many yards of the bot when fishing stops (0 = off)
        float trainRange = 150.0f;  // fish train: fishing trainer and guild vault within this many yards of the bot
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Fishing.Enable", false);
        s.serviceRange = std::max(0.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Fishing.ServiceRange", 50.0f));
        s.trainRange = std::max(10.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Fishing.TrainRange", 150.0f));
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
            std::lock_guard<std::mutex> guard(serviceLock);
            if (serviceJobs.count(botGuid))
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


    // ---------------------------------------------------------------- fish train: the next Fishing rank

    bool TrainingOn(Player* bot)
    {
        return bot && TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), TRAIN_TOGGLE);
    }

    void SetTraining(Player* bot, bool on)
    {
        TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), TRAIN_TOGGLE, on);
    }

    // The cap of the bot's Fishing rank (0 without Fishing): the key of the "already said" note, so a new rank asks again.
    uint32 FishingCap(Player* bot)
    {
        return bot->HasSkill(SKILL_FISHING) ? bot->GetPureMaxSkillValue(SKILL_FISHING) : 0;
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

    struct TrainOffer
    {
        Creature* trainer = nullptr;
        uint32 spellId = 0;   // trainer spell
        uint32 learned = 0;   // the rank spell it teaches
        uint32 cost = 0;      // copper, after the reputation discount
    };

    struct FishingTrainerCheck
    {
        Player* bot;
        float range;
        bool operator()(Creature* creature) const
        {
            return creature->IsAlive() && creature->IsTrainer() && !creature->IsHostileTo(bot) && bot->IsWithinDistInMap(creature, range);
        }
    };

    // The nearest trainer within range that can teach the bot a Fishing rank now (Trainer::CanTeachSpell: skill, level, earlier rank).
    std::optional<TrainOffer> FindRankOffer(Player* bot, float range)
    {
        std::list<Creature*> found;
        FishingTrainerCheck check{ bot, range };
        Acore::CreatureListSearcher<FishingTrainerCheck> searcher(bot, found, check);
        Cell::VisitObjects(bot, searcher, range);
        found.sort([bot](Creature* a, Creature* b) { return bot->GetExactDistSq(a) < bot->GetExactDistSq(b); });
        for (Creature* creature : found)
        {
            Trainer::Trainer* trainer = sObjectMgr->GetTrainer(creature->GetEntry());
            if (!trainer || !trainer->IsTrainerValidForPlayer(bot))
                continue;
            for (Trainer::Spell const& spell : trainer->GetSpells())
            {
                uint32 const learned = LearnedSpell(spell.SpellId);
                if (!learned || !IsFishingRank(learned) || !trainer->CanTeachSpell(bot, &spell))
                    continue;
                TrainOffer offer;
                offer.trainer = creature;
                offer.spellId = spell.SpellId;
                offer.learned = learned;
                offer.cost = static_cast<uint32>(spell.MoneyCost * bot->GetReputationPriceDiscount(creature));
                return offer;
            }
        }
        return std::nullopt;
    }

    enum class TrainPhase
    {
        Vault,
        VaultWait,
        Trainer
    };

    struct TrainJob
    {
        TrainPhase phase = TrainPhase::Trainer;
        ObjectGuid trainer;
        ObjectGuid vault;
        uint32 spellId = 0;
        uint32 learned = 0;
        uint32 cost = 0;
        uint32 need = 0;        // copper to take from the guild bank
        uint32 startMs = 0;
        uint32 timeoutMs = 0;
        uint32 askedMs = 0;
    };

    std::unordered_map<ObjectGuid, TrainJob> trainJobs;           // under serviceLock
    std::unordered_map<ObjectGuid, uint32> withdrawRequests;      // bot -> copper, for the world thread
    std::unordered_map<ObjectGuid, bool> withdrawResults;         // bot -> the guild gave it
    std::unordered_map<ObjectGuid, uint32> trainSaid;             // bot -> Fishing cap it already said it cannot train past

    std::optional<TrainJob> GetTrainJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = trainJobs.find(guid);
        if (itr == trainJobs.end())
            return std::nullopt;
        return itr->second;
    }

    bool HasTrainJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        return trainJobs.count(guid) != 0;
    }

    void SetTrainJob(ObjectGuid guid, TrainJob const& job)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        trainJobs[guid] = job;
    }

    void DropTrainJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        trainJobs.erase(guid);
        withdrawRequests.erase(guid);
        withdrawResults.erase(guid);
    }

    bool TrainSaid(Player* bot)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        auto itr = trainSaid.find(bot->GetGUID());
        return itr != trainSaid.end() && itr->second == FishingCap(bot);
    }

    void SetTrainSaid(Player* bot, bool said)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        if (said)
            trainSaid[bot->GetGUID()] = FishingCap(bot);
        else
            trainSaid.erase(bot->GetGUID());
    }

    void ForgetTraining(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(serviceLock);
        trainJobs.erase(guid);
        withdrawRequests.erase(guid);
        withdrawResults.erase(guid);
        trainSaid.erase(guid);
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
            if (trainJobs.count(botGuid))
                withdrawResults[botGuid] = ok;
        }
    }

    // Starts a training trip when a trainer in range can teach the next rank now. Says why once per rank when it cannot.
    bool StartTraining(Player* bot, PlayerbotAI* botAI)
    {
        std::optional<TrainOffer> offer = FindRankOffer(bot, settings.trainRange);
        if (!offer)
        {
            // Only when the rank is learnable by skill (and level) somewhere: below level 10 (5 for Apprentice) stay quiet.
            if (bot->GetLevel() >= (bot->HasSkill(SKILL_FISHING) ? 10u : 5u))
                botAI->TellMaster("I can learn the next Fishing rank, but no fishing trainer is within " + std::to_string(static_cast<uint32>(settings.trainRange)) + " yards.");
            SetTrainSaid(bot, true);
            return false;
        }
        std::string const rank = RankText(offer->learned);
        TrainJob job;
        job.trainer = offer->trainer->GetGUID();
        job.spellId = offer->spellId;
        job.learned = offer->learned;
        job.cost = offer->cost;
        uint32 const money = bot->GetMoney();
        if (money < offer->cost)
        {
            job.need = offer->cost - money;
            GameObject* vault = bot->GetGuildId() ? NearestGuildBank(bot, settings.trainRange) : nullptr;
            if (!vault)
            {
                botAI->TellMaster("I need " + ChatHelper::formatMoney(job.need) + " more for " + rank + ", and no guild bank is near.");
                SetTrainSaid(bot, true);
                return false;
            }
            job.vault = vault->GetGUID();
            job.phase = TrainPhase::Vault;
        }
        job.startMs = getMSTime();
        // To the vault, to the trainer, and back, on foot, plus slack.
        job.timeoutMs = SERVICE_BASE_MS + static_cast<uint32>(4.0f * settings.trainRange / SERVICE_WALK_SPEED * IN_MILLISECONDS);
        if (bot->HasAura(SPELL_FISHING_BUFF))
            bot->RemoveAurasDueToSpell(SPELL_FISHING_BUFF);
        bot->InterruptNonMeleeSpells(false);
        SetTrainJob(bot->GetGUID(), job);
        return true;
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
            return !bot->HasAura(SPELL_FISHING_BUFF) && !botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT);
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

            // "fish train" turns training on, plain "fish" off; said only when it changes.
            bool const train = param == PARAM_TRAIN;
            // Every "fish train" checks the next rank again (it may have levelled, or the gold may be there now).
            if (train)
                SetTrainSaid(bot, false);
            if (train != TrainingOn(bot))
            {
                SetTraining(bot, train);
                SetTrainSaid(bot, false);
                botAI->TellMaster(train ? "Training Fishing: I will learn each rank as soon as I can." : "Training Fishing off.");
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
            DropTrainJob(bot->GetGUID());
            SetResumePending(bot->GetGUID(), false);
            SetFullSaid(bot->GetGUID(), false);

            // With no water in reach or no Auto-Fishing (class bots never learn it), nothing more happens (fish train still trains: a bot without Fishing learns Apprentice, then fishes).
            return CastAutoFishing(bot);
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
            DropTrainJob(bot->GetGUID());
            SetTraining(bot, false);
            SetTrainSaid(bot, false);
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
            DropTrainJob(bot->GetGUID());
            SetTraining(bot, false);
            SetTrainSaid(bot, false);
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
            return !HasServiceJob(guid) && !HasTrainJob(guid) && !IsResumePending(guid) && !FullSaid(guid);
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
            return bot && bot->IsAlive() && !bot->IsInCombat() && IsResumePending(bot->GetGUID()) && !HasServiceJob(bot->GetGUID()) && !HasTrainJob(bot->GetGUID());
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

    // fish train: holding its spot with the pole, out of combat, no trip under way, and the next rank may be learnable (and not already said it cannot be). Checked every TRAIN_CHECK_MS.
    class TofuFishingTrainTrigger : public Trigger
    {
    public:
        TofuFishingTrainTrigger(PlayerbotAI* botAI) : Trigger(botAI, TRAIN, TRAIN_CHECK_MS) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || bot->IsInCombat() || !TrainingOn(bot) || !HasStoredGear(bot))
                return false;
            ObjectGuid const guid = bot->GetGUID();
            if (!botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT) || HasServiceJob(guid) || HasTrainJob(guid))
                return false;
            return RankMayBeReady(bot) && !TrainSaid(bot);
        }
    };

    // Walks to the guild vault for the gold it lacks (taken on the world thread), then to the trainer, learns the rank, and fishes again once back at its spot (the resume trigger).
    class TofuFishingTrainAction : public MovementAction
    {
    public:
        TofuFishingTrainAction(PlayerbotAI* botAI) : MovementAction(botAI, TRAIN) {}

        bool Execute(Event /*event*/) override
        {
            if (!IsFishingBot(bot, botAI))
                return false;
            std::optional<TrainJob> job = GetTrainJob(bot->GetGUID());
            if (!job)
            {
                // The trigger fired: start a trip, or say once why not.
                if (!StartTraining(bot, botAI))
                    return true;
                job = GetTrainJob(bot->GetGUID());
                if (!job)
                    return false;
            }
            // Called away (follow replaced stay) or dead: the trip ends without a word.
            if (!bot->IsAlive() || !botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            {
                DropTrainJob(bot->GetGUID());
                return false;
            }
            std::string const rank = RankText(job->learned);
            if (getMSTimeDiff(job->startMs, getMSTime()) > job->timeoutMs)
            {
                Creature* trainer = botAI->GetCreature(job->trainer);
                std::string const where = job->phase == TrainPhase::Trainer && trainer ? trainer->GetName() : "the guild bank";
                return Fail("I could not reach " + where + " in time.");
            }
            if (bot->IsNonMeleeSpellCast(false))
                return true;

            switch (job->phase)
            {
                case TrainPhase::Vault:
                {
                    GameObject* vault = botAI->GetGameObject(job->vault);
                    if (!vault)
                        return Fail("I need " + ChatHelper::formatMoney(job->need) + " more for " + rank + ", and no guild bank is near.");
                    if (!bot->IsWithinDistInMap(vault, INTERACTION_DISTANCE - 1.0f))
                        return Walk(vault);
                    bot->StopMoving();
                    // What it carries may have changed on the way.
                    uint32 const money = bot->GetMoney();
                    job->need = money >= job->cost ? 0 : job->cost - money;
                    if (job->need)
                    {
                        QueueWithdraw(bot->GetGUID(), job->need);
                        job->phase = TrainPhase::VaultWait;
                        job->askedMs = getMSTime();
                    }
                    else
                        job->phase = TrainPhase::Trainer;
                    SetTrainJob(bot->GetGUID(), *job);
                    return true;
                }
                case TrainPhase::VaultWait:
                {
                    if (std::optional<bool> ok = TakeWithdrawResult(bot->GetGUID()))
                    {
                        if (!*ok)
                            return Fail("The guild bank would not give me " + ChatHelper::formatMoney(job->need) + " for " + rank + " (no gold, or my rank's daily gold limit).");
                        job->phase = TrainPhase::Trainer;
                        SetTrainJob(bot->GetGUID(), *job);
                        return true;
                    }
                    if (getMSTimeDiff(job->askedMs, getMSTime()) > BANK_RESULT_WAIT_MS)
                        return Fail("The guild bank would not give me " + ChatHelper::formatMoney(job->need) + " for " + rank + " (no gold, or my rank's daily gold limit).");
                    return true;
                }
                case TrainPhase::Trainer:
                {
                    Creature* npc = botAI->GetCreature(job->trainer);
                    if (!npc || !npc->IsAlive())
                        return Fail("I can learn " + rank + ", but no fishing trainer is within " + std::to_string(static_cast<uint32>(settings.trainRange)) + " yards.");
                    if (!bot->IsWithinDistInMap(npc, INTERACTION_DISTANCE - 1.0f))
                        return Walk(npc);
                    bot->StopMoving();
                    Trainer::Trainer* trainer = sObjectMgr->GetTrainer(npc->GetEntry());
                    if (!trainer)
                        return Fail("I could not learn " + rank + " from " + npc->GetName() + ".");
                    uint32 const before = bot->GetMoney();
                    trainer->TeachSpell(npc, bot, job->spellId);
                    if (!bot->HasSpell(job->learned))
                    {
                        if (bot->GetMoney() < job->cost)
                            return Fail("I need " + ChatHelper::formatMoney(job->cost - bot->GetMoney()) + " more for " + rank + ".");
                        return Fail("I could not learn " + rank + " from " + npc->GetName() + ".");
                    }
                    uint32 const paid = before > bot->GetMoney() ? before - bot->GetMoney() : 0;
                    botAI->TellMaster("Learned " + rank + " for " + ChatHelper::formatMoney(paid) + ".");
                    SetTrainSaid(bot, false);
                    return Done();
                }
            }
            return false;
        }

    private:
        bool Walk(WorldObject* target)
        {
            // MoveTo also returns false while an earlier move is still running, so only a bot that cannot move at all gives up.
            if (!MoveTo(target, 2.0f) && !IsMovingAllowed())
                return Fail("I cannot move right now.");
            return true;
        }

        // Back to its spot (the stay strategy walks it) and fishing again (the resume trigger).
        bool Done()
        {
            DropTrainJob(bot->GetGUID());
            SetResumePending(bot->GetGUID(), true);
            return true;
        }

        bool Fail(std::string const& text)
        {
            botAI->TellMaster(text);
            SetTrainSaid(bot, true);
            return Done();
        }
    };

    // While weapons are stored: stock equip upgrades must not swap the pole for the bot's usual weapon, and, out of combat, the bot stays out of fights and in place while every chat command still runs (Chris, 2026-12-17).
    class TofuFishingMultiplier : public Multiplier
    {
    public:
        TofuFishingMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, MULTIPLIER_NAME) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot || !HasStoredGear(bot))
                return 1.0f;

            std::string const name = action->getName();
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
        LOG_INFO("module", "TofuBotsAdjustments: bot fishing enabled (fish, fish train, stop fishing; Hold while fishing, out of fights but answering commands, weapons back on combat or follow; vendor and guild bank within {} yards after fishing; trainer and guild vault within {} yards for fish train).", static_cast<uint32>(settings.serviceRange), static_cast<uint32>(settings.trainRange));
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
    TofuBotFishing_PlayerScript() : PlayerScript("TofuBotFishing_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            ForgetService(player->GetGUID());
    }
};

void AddSC_tofubots_fishing()
{
    new TofuBotFishing_WorldScript();
    new TofuBotFishing_PlayerScript();
}
