/*
 * mod-tofubots-adjustments (Tofu Worldview): fishing for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * Whisper or party chat commands from the bot's master:
 * - "fish": when the bot is not fishing yet, it puts its weapons away and equips a fishing pole from its bags (the weapons it took off are stored in tofubots_bot_toggles, toggle "fishing gear"), takes the stock Hold stance ("stay chat shortcut"), turns to the nearest water, and casts mod-autofish's Auto-Fishing (900020). Repeating it while the buff Fishing the Day Away... (900021) is on does nothing.
 * - "stop fishing": ends the buff and puts the stored weapons back. The stance is left as it is.
 * Trigger "tofu fishing restore" puts the stored weapons back by itself when the bot is in combat, or when the buff is gone and the bot no longer holds the stay strategy (stock "follow", or Unbot's Follow "nc +follow,-stay", replaced it). Multiplier "tofu fishing" keeps stock "equip upgrades packet action" from swapping the pole for a weapon while weapons are stored, and, while the bot is out of combat with weapons stored, keeps it out of fights and in place: no assist, attack, or spell cast (heals and buffs included) and no walking off to loot, eat, drink, or reach a target, while every chat command still runs (a commanded "attack" too). Before 2026-12-17 the bot went stock "passive" instead, which also dropped every chat command but follow and stay ones, "stop fishing" included.
 *
 * No playerbots file is edited: the strategy "tofu fishing", its triggers, and its actions are registered into the ten class registries on the first world tick (only when TofuBotsAdjustments.Fishing.Enable is 1 at startup), and "+tofu fishing" is appended to playerbots' CombatStrategies and NonCombatStrategies every tick so it survives strategy resets. Random bots are built from the RandomBot lists and never get it.
 */

#include "Config.h"
#include "Item.h"
#include "ItemPackets.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "Action.h"
#include "AttackAction.h"
#include "ChatCommandTrigger.h"
#include "ChatHelper.h"
#include "Event.h"
#include "FishingAction.h"
#include "GenericSpellActions.h"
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

#include "BotToggles.h"
#include "TofuBotsCommon.h"

#include <cstdlib>
#include <set>
#include <string>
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
    std::string const MULTIPLIER_NAME = "tofu fishing";
    std::string const EQUIP_UPGRADES_ACTION = "equip upgrades packet action"; // stock: swaps in "better" gear now and then, which would take the pole off
    std::string const STAY_SHORTCUT = "stay chat shortcut";                   // stock "stay" whisper: Hold where it stands
    std::string const GEAR_TOGGLE = "fishing gear";
    std::string const COMMANDED_ATTACK = "attack my target";                  // stock action of the chat command "attack" (and "@<role> attack")
    // Stock and Tofu actions that start or join a fight, or walk the bot off its spot, none of them a chat command; zeroed while it fishes out of combat.
    std::set<std::string> const WHILE_FISHING = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "tofu dailies engage", "tofu dailies opener", "tofu death grip", "tofu dark command", "reach melee", "reach spell", "reach party member to heal", "reach party member to resurrect", "loot", "move to loot", "open loot", "eat", "drink" };                           // value "<main hand item GUID low>:<off hand item GUID low>", 0 for an empty slot

    // Owned by mod-autofish (registry 900020 to 900029).
    constexpr uint32 SPELL_AUTO_FISHING = 900020;
    constexpr uint32 SPELL_FISHING_BUFF = 900021;

    // Where the cast can land: stock FishingAction's MIN_DISTANCE_TO_WATER and MAX_DISTANCE_TO_WATER (playerbots fork c84a3f3).
    constexpr float WATER_MIN_DISTANCE = 10.0f;
    constexpr float WATER_MAX_DISTANCE = 20.0f;
    constexpr float WATER_SEARCH_STEP = 2.5f;
    constexpr int WATER_DIRECTIONS = 32;
    constexpr int32 RESTORE_INTERVAL_MS = 1000;

    struct Settings
    {
        bool enable = false;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Fishing.Enable", false);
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

    // Puts the stored weapons back (the main hand into its slot, the pole goes to the main hand's place in the bags; then the off hand) and forgets them. Returns the text to say, or "" when nothing was stored.
    std::string RestoreGear(Player* bot)
    {
        StoredGear const gear = GetStoredGear(bot);
        if (!gear.stored)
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
        if (back.empty())
        {
            if ((gear.mainHand && !mainHand) || (gear.offHand && !offHand))
                return "I could not find my weapons to put back on.";
            return "I had no weapons to put back on.";
        }
        return "Put my " + (back.size() == 1 ? back[0] : back[0] + " and " + back[1]) + " back on.";
    }

    // Equips a fishing pole when none is in the main hand, storing the weapons it replaced. Returns false with the text to say.
    bool EquipPole(Player* bot, std::string& text)
    {
        Item* mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (IsFishingPole(mainHand))
            return true;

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

            // With no water in reach or no Auto-Fishing (class bots never learn it), nothing more happens.
            if (!bot->HasSpell(SPELL_AUTO_FISHING) || !FaceWater(bot))
                return false;
            bot->StopMoving();
            return bot->CastSpell(bot, SPELL_AUTO_FISHING, false) == SPELL_CAST_OK;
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
            std::string const text = RestoreGear(bot);
            botAI->TellMaster(text.empty() ? "I have no gear saved to put back on." : text);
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
            std::string const text = RestoreGear(bot);
            if (!text.empty())
                botAI->TellMaster(text);
            return !text.empty();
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
        LOG_INFO("module", "TofuBotsAdjustments: bot fishing enabled (fish, stop fishing; Hold while fishing, out of fights but answering commands, weapons back on combat or follow).");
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

void AddSC_tofubots_fishing()
{
    new TofuBotFishing_WorldScript();
}
