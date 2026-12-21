/*
 * mod-tofubots-adjustments (Tofu Worldview): the Pacifist and Passive stances for a player's own bots (altbots, class bots, autonomous alts while grouped with him). Chris, 2026-12-19; reworked 2026-12-20.
 *
 * Unbot's stance buttons pick one of four stances; Defensive (no strategy) and Aggressive (stock "grind") are stock. Stance, movement mode (Follow, Hold Ground, Full Stay; BotStances.cpp), and the master's attack command are separate axes (Chris, 2026-12-20). This file adds:
 *  - "pacifist" (new strategy, both engines): the bot never fights, not even when a mob hits it or its master. Assist, grind, pulls, every attack, and every spell on a unit it could attack are 0. It still heals, cures, buffs, eats, drinks, loots, mounts, and takes every command but the attack commands.
 *  - "passive" (the stock name, so random bots keep stock passive): for an own bot, it does nothing but take commands, follow or stay, and mount. On top of the pacifist rules every spell cast (heals, cures, and buffs included) and eating and drinking are 0.
 * Pacifist also stops spells that harm or hit enemies around the bot (any spell that is not positive, such as Thunder Clap, Consecration, Frost Nova, or Fan of Knives, and the attacking totems and traps).
 * Switching to either stance mid-fight stops the fight at once: a check every STOP_CHECK_MS per own bot interrupts a hostile cast or channel, turns off auto attack and Auto Shot, clears the target, and sends its pet and guardians back to follow on passive (their stance goes back to Playerbots.DefaultPetStance when the bot leaves the stance). The movement mode is untouched: on Follow the bot follows its master also while still in combat (stock "follow" is only in the non-combat engine), on Full Stay it stays, and on Hold Ground it returns to its spot.
 * The master's attack commands ("attack", "pull", "attack rti", "pull rti") do nothing on these stances; the bot says it can't attack and why. "summon" and the Tofu "mark" always run; the Tofu "tag" runs on Pacifist only (BotMarkTag.cpp never picks a Passive bot).
 * Random bots and selfbots keep stock passive (the stock multiplier) and never get pacifist. No playerbots file is edited: the strategy and trigger contexts are added to the ten class registries on the first world tick, which replaces the stock creator of "passive".
 */

#include "Config.h"
#include "Log.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

#include "Action.h"
#include "AttackAction.h"
#include "GenericSpellActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "PassiveMultiplier.h"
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

#include <atomic>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace
{
    std::string const PASSIVE_NAME = "passive"; // stock name
    std::string const PACIFIST_NAME = "pacifist";
    std::string const PASSIVE_MULTIPLIER = "tofu passive";
    std::string const PACIFIST_MULTIPLIER = "tofu pacifist";
    std::string const T_STANCE_FOLLOW = "tofu stance follow";
    std::string const FOLLOW_ACTION = "follow";      // stock action
    std::string const STAY_NAME = "stay";            // stock strategy (Full Stay)
    std::string const HOLD_NAME = "hold ground";     // BotStances.cpp
    std::string const TOFU_MARK_PREFIX = "tofu mark"; // BotMarkTag.cpp: "tofu mark", "tofu mark tag job"
    std::string const TOFU_TAG_PREFIX = "tofu tag";   // BotMarkTag.cpp: "tofu tag"

    // The master's attack commands (stock actions of the chat commands "attack", "pull", "attack rti", "pull rti"): refused on Pacifist and Passive, with a reply.
    std::set<std::string> const ATTACK_COMMANDS = { "attack my target", "pull my target", "attack rti target", "pull rti target" };
    // Actions that pick a target or start a fight on the bot's own: 0 on Pacifist and Passive.
    std::set<std::string> const PICKS_TARGETS = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "attack least hp target", "pet attack", "tofu dailies engage", "tofu dailies opener", "tofu death grip", "tofu dark command", "tofu gathering pull", "tofu gathering engage", "tofu gathering taunt" };
    // Walking to the current target: 0 on Pacifist and Passive.
    std::set<std::string> const ENGAGES = { "reach melee", "reach spell", "reach pull" };
    // Master's commands that always run.
    std::set<std::string> const COMMANDS = { "summon" };
    // Spells that hurt nearby enemies without being "not positive" (a summon): the attacking totems and the hunter traps.
    std::set<std::string> const HARMFUL_SUMMONS = { "searing totem", "magma totem", "fire elemental totem", "fire nova", "fire nova totem", "stoneclaw totem", "earth elemental totem", "immolation trap", "explosive trap", "freezing trap", "frost trap", "snake trap" };
    std::set<std::string> const FOOD = { "eat", "drink" };

    constexpr uint32 STOP_CHECK_MS = 200;               // how often an own bot on Pacifist or Passive is checked for a fight to drop
    constexpr uint32 REFUSE_REPEAT_MS = 3 * IN_MILLISECONDS; // at most one "I can't attack" reply per bot in this time
    constexpr uint32 STANCE_FOLLOW_CHECK_MS = 500;

    bool enable = false;

    void LoadSettings()
    {
        enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Passive.Enable", false);
    }

    bool IsOwnStanceBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    bool HasEither(PlayerbotAI* botAI, std::string const& name) { return botAI->HasStrategy(name, BOT_STATE_NON_COMBAT) || botAI->HasStrategy(name, BOT_STATE_COMBAT); }

    // The stance name ("Pacifist" or "Passive") for the reply, or empty when the bot is on neither.
    std::string StanceOf(PlayerbotAI* botAI)
    {
        if (HasEither(botAI, PASSIVE_NAME))
            return "Passive";
        if (HasEither(botAI, PACIFIST_NAME))
            return "Pacifist";
        return "";
    }

    bool StartsWith(std::string const& text, std::string const& prefix) { return text.compare(0, prefix.size(), prefix) == 0; }

    // ---------------------------------------------------------------- per-bot state

    struct StanceState
    {
        uint32 lastCheckMs = 0;
        uint32 lastRefuseMs = 0;
        bool petsHeld = false; // this file set the bot's pets passive
    };

    std::mutex stateLock;
    std::unordered_map<ObjectGuid, StanceState> states; // by bot

    // ---------------------------------------------------------------- stopping a fight

    // A spell that is not positive (it harms its targets, or enemies around the caster) or one of the harmful summons.
    bool HarmfulSpell(PlayerbotAI* botAI, CastSpellAction* cast)
    {
        std::string const spell = cast->getSpell();
        if (HARMFUL_SUMMONS.count(spell))
            return true;
        uint32 const spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        return info && !info->IsPositive();
    }

    // A cast or channel in progress that hits an enemy: aimed at a unit the bot may attack, or not positive while the bot is in combat (Fishing and crafting out of combat are left alone).
    bool HostileCast(Player* bot, Spell* spell)
    {
        if (!spell || !spell->m_spellInfo)
            return false;
        Unit* target = spell->m_targets.GetUnitTarget();
        if (target && target != bot && bot->IsValidAttackTarget(target))
            return true;
        return bot->IsInCombat() && !spell->m_spellInfo->IsPositive();
    }

    // The bot's pet and its other controlled creatures (guardians such as ghouls or Army of the Dead).
    template <class Fn>
    void ForEachMinion(Player* bot, Fn fn)
    {
        Pet* pet = bot->GetPet();
        if (pet && pet->IsInWorld())
            fn(pet);
        for (Unit* unit : bot->m_Controlled)
        {
            Creature* creature = unit ? unit->ToCreature() : nullptr;
            if (!creature || creature == pet || !creature->IsInWorld() || creature->IsTotem())
                continue;
            fn(creature);
        }
    }

    // Pets and guardians stop, come back to follow, and stay passive (only acts when one is fighting or not passive yet, so the follow is not restarted every check).
    bool HoldMinions(Player* bot)
    {
        bool any = false;
        ForEachMinion(bot, [bot, &any](Creature* minion)
        {
            any = true;
            if (!minion->IsAlive() || (!minion->GetVictim() && minion->GetReactState() == REACT_PASSIVE))
                return;
            minion->AttackStop();
            minion->InterruptNonMeleeSpells(false);
            minion->SetReactState(REACT_PASSIVE);
            if (CharmInfo* charm = minion->GetCharmInfo())
            {
                charm->SetPlayerReactState(REACT_PASSIVE);
                charm->SetCommandState(COMMAND_FOLLOW);
                charm->SetIsCommandAttack(false);
                charm->SetIsAtStay(false);
                charm->SetIsReturning(true);
                charm->SetIsFollowing(false);
                charm->SetForcedSpell(0);
                charm->SetForcedTargetGUID();
            }
            minion->GetMotionMaster()->Clear(false);
            minion->GetMotionMaster()->MoveFollow(bot, PET_FOLLOW_DIST, minion->GetFollowAngle());
        });
        return any;
    }

    // Back to the stock pet stance (Playerbots.DefaultPetStance: 0 passive, 1 defensive, 2 aggressive).
    void ReleaseMinions(Player* bot)
    {
        ReactStates react = REACT_DEFENSIVE;
        if (sPlayerbotAIConfig.DefaultPetStance == 0)
            react = REACT_PASSIVE;
        else if (sPlayerbotAIConfig.DefaultPetStance == 2)
            react = REACT_AGGRESSIVE;
        ForEachMinion(bot, [react](Creature* minion)
        {
            minion->SetReactState(react);
            if (CharmInfo* charm = minion->GetCharmInfo())
                charm->SetPlayerReactState(react);
        });
    }

    // The bot drops a fight it is in: a hostile cast or channel interrupted, auto attack and Auto Shot off, no target.
    void StopFighting(Player* bot, PlayerbotAI* botAI)
    {
        for (CurrentSpellTypes type : { CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL })
            if (HostileCast(bot, bot->GetCurrentSpell(type)))
                bot->InterruptSpell(type, false);
        if (!bot->GetVictim() && !bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL))
            return;
        bot->AttackStop();
        bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
        botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
        bot->SetSelection(ObjectGuid::Empty);
    }

    // The reply to an attack command on Pacifist or Passive, at most once per REFUSE_REPEAT_MS.
    void RefuseAttack(Player* bot, PlayerbotAI* botAI, std::string const& stance)
    {
        uint32 const now = getMSTime();
        {
            std::lock_guard<std::mutex> guard(stateLock);
            StanceState& state = states[bot->GetGUID()];
            if (state.lastRefuseMs && getMSTimeDiff(state.lastRefuseMs, now) < REFUSE_REPEAT_MS)
                return;
            state.lastRefuseMs = now;
        }
        // Identical for every bot on that stance, so the channel folds it: "Refused to attack, set to Pacifist: a, b."
        botAI->TellMaster("Refused to attack, set to " + stance + ".");
    }

    // ---------------------------------------------------------------- shared rule

    // 1 or 0 for the actions both stances decide the same way; -1 when the stance's own rule decides.
    float CommonRule(Player* bot, PlayerbotAI* botAI, Action* action, std::string const& name, std::string const& stance)
    {
        if (ATTACK_COMMANDS.count(name))
        {
            RefuseAttack(bot, botAI, stance);
            return 0.0f;
        }
        if (COMMANDS.count(name) || StartsWith(name, TOFU_MARK_PREFIX) || StartsWith(name, TOFU_TAG_PREFIX))
            return 1.0f;
        if (PICKS_TARGETS.count(name))
            return 0.0f;
        StopFighting(bot, botAI);
        if (ENGAGES.count(name))
            return 0.0f;
        if (dynamic_cast<AttackAction*>(action))
            return 0.0f;
        if (CastSpellAction* cast = dynamic_cast<CastSpellAction*>(action))
        {
            Unit* target = cast->GetTarget();
            if (target && target != bot && bot->IsValidAttackTarget(target))
                return 0.0f;
            // heals, cures, and buffs on others are positive; area spells around the bot are cast on itself (or on no target)
            if ((!target || target == bot) && HarmfulSpell(botAI, cast))
                return 0.0f;
        }
        return -1.0f;
    }

    class TofuPacifistMultiplier : public Multiplier
    {
    public:
        TofuPacifistMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, PACIFIST_MULTIPLIER) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot || !IsOwnStanceBot(bot, botAI))
                return 1.0f;
            float const common = CommonRule(bot, botAI, action, action->getName(), "Pacifist");
            return common >= 0.0f ? common : 1.0f;
        }
    };

    class TofuPassiveMultiplier : public Multiplier
    {
    public:
        TofuPassiveMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, PASSIVE_MULTIPLIER), stock(botAI) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;
            if (!IsOwnStanceBot(bot, botAI))
                return stock.GetValue(action);
            std::string const name = action->getName();
            float const common = CommonRule(bot, botAI, action, name, "Passive");
            if (common >= 0.0f)
                return common;
            if (FOOD.count(name) || dynamic_cast<CastSpellAction*>(action))
                return 0.0f;
            return 1.0f;
        }

    private:
        PassiveMultiplier stock;
    };

    // ---------------------------------------------------------------- following in combat

    // On Follow (stock "follow" in the non-combat engine, no Full Stay or Hold Ground) the bot keeps following its master while it is still in combat; stock "follow" exists only in the non-combat engine.
    class TofuStanceFollowTrigger : public Trigger
    {
    public:
        TofuStanceFollowTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_STANCE_FOLLOW, STANCE_FOLLOW_CHECK_MS) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || !bot->IsInCombat() || !IsOwnStanceBot(bot, botAI))
                return false;
            Player* master = botAI->GetMaster();
            if (!master || master->GetMapId() != bot->GetMapId())
                return false;
            return botAI->HasStrategy(FOLLOW_ACTION, BOT_STATE_NON_COMBAT) && !HasEither(botAI, STAY_NAME) && !HasEither(botAI, HOLD_NAME);
        }
    };

    // Above heals and cures (the point is to get away with the master); stock follow does nothing once the bot is at its formation spot.
    float const STANCE_FOLLOW_RELEVANCE = ACTION_DISPEL + 5.0f;

    class TofuPacifistStrategy : public Strategy
    {
    public:
        TofuPacifistStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return PACIFIST_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override { triggers.push_back(new TriggerNode(T_STANCE_FOLLOW, { NextAction(FOLLOW_ACTION, STANCE_FOLLOW_RELEVANCE) })); }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuPacifistMultiplier(botAI)); }
    };

    class TofuPassiveStrategy : public Strategy
    {
    public:
        TofuPassiveStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return PASSIVE_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override { triggers.push_back(new TriggerNode(T_STANCE_FOLLOW, { NextAction(FOLLOW_ACTION, STANCE_FOLLOW_RELEVANCE) })); }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuPassiveMultiplier(botAI)); }
    };

    class TofuStanceStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuStanceStrategyContext()
        {
            creators[PASSIVE_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuPassiveStrategy(botAI); };
            creators[PACIFIST_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuPacifistStrategy(botAI); };
        }
    };

    class TofuStanceTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuStanceTriggerContext() { creators[T_STANCE_FOLLOW] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuStanceFollowTrigger(botAI); }; }
    };

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuStanceStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuStanceTriggerContext());
    }

    std::atomic<bool> registered{ false }; // the contexts are in the registries (set on the world thread before any bot uses them)
}

class TofuBotPassive_WorldScript : public WorldScript
{
public:
    TofuBotPassive_WorldScript() : WorldScript("TofuBotPassive_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool reload) override
    {
        if (!reload)
            LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (tried)
            return;
        tried = true;
        if (!enable)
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
        registered = true;
        LOG_INFO("module", "TofuBotsAdjustments: pacifist and passive stances for own bots enabled (pacifist never fights but heals and cures; passive does nothing; a fight stops at once on the switch, pets included; on Follow they follow in combat too; attack and pull are refused; summon and mark always run, tag on pacifist only; random bots keep stock passive).");
    }

private:
    bool tried = false;
};

// Every STOP_CHECK_MS per own bot on Pacifist or Passive: drop the fight and hold the pets; when it leaves the stance, give the pets their stock stance back.
class TofuBotPassive_PlayerScript : public PlayerScript
{
public:
    TofuBotPassive_PlayerScript() : PlayerScript("TofuBotPassive_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!registered || !player || !player->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI)
            return;
        Player* master = botAI->GetMaster();
        if (!master || master == player || !TofuBots::IsClientPlayer(master))
            return;

        uint32 const now = getMSTime();
        bool held = false;
        {
            std::lock_guard<std::mutex> guard(stateLock);
            StanceState& state = states[player->GetGUID()];
            if (state.lastCheckMs && getMSTimeDiff(state.lastCheckMs, now) < STOP_CHECK_MS)
                return;
            state.lastCheckMs = now;
            held = state.petsHeld;
        }
        if (!TofuBots::IsOwnBot(player))
            return;

        bool const onStance = !StanceOf(botAI).empty();
        if (onStance && player->IsAlive())
        {
            StopFighting(player, botAI);
            bool const any = HoldMinions(player);
            if (any && !held)
            {
                std::lock_guard<std::mutex> guard(stateLock);
                states[player->GetGUID()].petsHeld = true;
            }
        }
        else if (!onStance && held)
        {
            ReleaseMinions(player);
            std::lock_guard<std::mutex> guard(stateLock);
            states[player->GetGUID()].petsHeld = false;
        }
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(stateLock);
        states.erase(player->GetGUID());
    }
};

void AddSC_tofubots_passive()
{
    new TofuBotPassive_WorldScript();
    new TofuBotPassive_PlayerScript();
}
