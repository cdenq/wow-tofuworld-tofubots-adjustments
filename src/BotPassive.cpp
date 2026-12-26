/*
 * mod-tofubots-adjustments (Tofu Worldview): the Pacifist and Passive stances for a player's own bots (altbots, class bots, autonomous alts while grouped with him). Chris, 2026-12-19; reworked 2026-12-20.
 *
 * TofuBot's stance buttons pick one of seven stances (BotModel.h); what starts a fight on each is the controller's (BotController.cpp). Stance, movement mode (Follow, Guard, Stay; BotStances.cpp), and the master's attack command are separate axes (Chris, 2026-12-20). This file adds:
 *  - "pacifist" (new strategy, both engines): the bot never fights, not even when a mob hits it or its master. Assist, grind, pulls, every attack, and every spell on a unit it could attack are 0. It still heals, cures, buffs, eats, drinks, loots, mounts, and takes every command.
 *  - "passive" (the stock name, so random bots keep stock passive): for an own bot, it does nothing but take commands, follow or stay, and mount. On top of the pacifist rules every spell cast (heals, cures, and buffs included) and eating and drinking are 0.
 * Pacifist also stops spells that harm or hit enemies around the bot (any spell that is not positive, such as Thunder Clap, Consecration, Frost Nova, or Fan of Knives, and the attacking totems and traps).
 * Switching to either stance mid-fight stops the fight at once: a check every STOP_CHECK_MS per own bot interrupts a hostile cast or channel, turns off auto attack and Auto Shot, clears the target, and sends its pet and guardians back to follow on passive (their stance goes back to Playerbots.DefaultPetStance when the bot leaves the stance). The movement mode is untouched: on Follow the bot follows its master also while still in combat (stock "follow" is only in the non-combat engine), on Stay it stays, and on Guard it returns to its spot.
 * The master's commands run over the stance (Chris, 2026-12-22): on an attack command the stance rests, pets included, until the order ends (BotOrders.cpp, Attacking), so the bot fights, heals, and cures as its class does, then it goes back to the stance without a word. "summon" and the Tofu "mark" and "tag" always run.
 * Follow in a fight (Chris, 2026-12-23): the master's Follow ("follow", or "nc" with "+follow") calls a bot on Defensive or Aggressive back too. A bot that fights more than RECALL_NEAR yards from him drops the fight and runs to him under the Passive rules, pets included; once there, or after RECALL_LIMIT_MS, its stance decides again, so it fights on when the group is still attacked. An attack command, Stay, Guard, Pacifist, and Passive end the way back. Strategy "tofu recall", both engines, on every own bot. A line with an "@..." prefix calls no one back.
 * Random bots and selfbots keep stock passive (the stock multiplier) and never get pacifist. No playerbots file is edited: the strategy and trigger contexts are added to the ten class registries on the first world tick, which replaces the stock creator of "passive".
 */

#include "Config.h"
#include "Group.h"
#include "Log.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "MoveSpline.h"
#include "TargetedMovementGenerator.h"
#include "Timer.h"

#include "Action.h"
#include "AttackAction.h"
#include "GenericSpellActions.h"
#include "MovementActions.h"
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

#include "BotFight.h"
#include "BotOrderedCast.h"
#include "BotOrders.h"
#include "TofuBotsCommon.h"
#include "TofuReception.h"

#include <algorithm>
#include <atomic>
#include <cctype>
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
    std::string const RECALL = "tofu recall"; // strategy, trigger, action, and multiplier
    std::string const RECALL_ENTRY = "+tofu recall";
    std::string const FOLLOW_ACTION = "follow";      // stock action
    std::string const STAY_NAME = "stay";            // stock strategy (Stay)
    std::string const HOLD_NAME = "hold ground";     // BotStances.cpp
    std::string const TOFU_MARK_PREFIX = "tofu mark"; // BotMarkTag.cpp: "tofu mark", "tofu mark tag job"
    std::string const TOFU_TAG_PREFIX = "tofu tag";   // BotMarkTag.cpp: "tofu tag"

    // The master's attack commands (stock action names; BotOrders.cpp notes the order).
    std::set<std::string> const ATTACK_COMMANDS = { "attack my target", "pull my target", "attack rti target", "pull rti target" };
    // Actions that pick a target or start a fight on the bot's own: 0 on Pacifist and Passive.
    std::set<std::string> const PICKS_TARGETS = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "attack least hp target", "pet attack", "tofu dailies opener", "tofu death grip", "tofu dark command", "tofu gathering pull", "tofu gathering engage", "tofu gathering help", "tofu gathering taunt" };
    // Walking to the current target: 0 on Pacifist and Passive.
    std::set<std::string> const ENGAGES = { "reach melee", "reach spell", "reach pull" };
    // Master's commands that always run.
    std::set<std::string> const COMMANDS = { "summon" };
    // Spells that hurt nearby enemies without being "not positive" (a summon): the attacking totems and the hunter traps.
    std::set<std::string> const HARMFUL_SUMMONS = { "searing totem", "magma totem", "fire elemental totem", "fire nova", "fire nova totem", "stoneclaw totem", "earth elemental totem", "immolation trap", "explosive trap", "freezing trap", "frost trap", "snake trap" };
    std::set<std::string> const FOOD = { "eat", "drink" };

    constexpr uint32 STOP_CHECK_MS = 200;               // how often an own bot on Pacifist or Passive is checked for a fight to drop
    constexpr uint32 STANCE_FOLLOW_CHECK_MS = 500;
    constexpr float RECALL_NEAR = 10.0f;                // a called back bot has arrived this close to its master
    constexpr uint32 RECALL_LIMIT_MS = 15 * IN_MILLISECONDS;
    constexpr uint32 RECALL_WAIT_MS = 10 * IN_MILLISECONDS; // a heard Follow waits this long for its strategy to come on
    constexpr float RECALL_RELEVANCE = ACTION_EMERGENCY + 5.0f;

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

    bool OnStance(PlayerbotAI* botAI) { return HasEither(botAI, PASSIVE_NAME) || HasEither(botAI, PACIFIST_NAME); }

    bool StartsWith(std::string const& text, std::string const& prefix) { return text.compare(0, prefix.size(), prefix) == 0; }

    // ---------------------------------------------------------------- per-bot state

    struct StanceState
    {
        uint32 lastCheckMs = 0;
        bool petsHeld = false; // this file set the bot's pets passive
    };

    struct Recall
    {
        uint32 sinceMs = 0;   // heard, or running since then
        bool running = false;
    };

    std::mutex stateLock;
    std::unordered_map<ObjectGuid, StanceState> states; // by bot
    std::unordered_map<ObjectGuid, Recall> recalls;     // by bot, under stateLock
    std::atomic<uint32> recallCount{ 0 };               // its size: no lock while nobody is called back

    bool Recalling(Player* bot)
    {
        if (!recallCount)
            return false;
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = recalls.find(bot->GetGUID());
        return it != recalls.end() && it->second.running;
    }

    // The master's Follow, as TofuBot's button and the stock shortcut send it.
    bool IsFollowLine(std::string msg)
    {
        std::transform(msg.begin(), msg.end(), msg.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        size_t const start = msg.find_first_not_of(' ');
        if (start == std::string::npos)
            return false;
        msg = msg.substr(start, msg.find_last_not_of(' ') - start + 1);
        return msg == FOLLOW_ACTION || (StartsWith(msg, "nc ") && msg.find("+" + FOLLOW_ACTION) != std::string::npos);
    }

    void NoteFollow(Player* master, Player* bot)
    {
        if (!bot || bot == master || !bot->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI || botAI->GetMaster() != master || !IsOwnStanceBot(bot, botAI) || TofuReception::Ignoring(bot))
            return;
        std::lock_guard<std::mutex> guard(stateLock);
        recalls[bot->GetGUID()] = { getMSTime(), false };
        recallCount = static_cast<uint32>(recalls.size());
    }

    // On the bot's own update: starts the way back once Follow is on, and ends it.
    void CheckRecall(Player* bot, PlayerbotAI* botAI)
    {
        if (!recallCount)
            return;
        Recall recall;
        {
            std::lock_guard<std::mutex> guard(stateLock);
            auto it = recalls.find(bot->GetGUID());
            if (it == recalls.end())
                return;
            recall = it->second;
        }
        Player* master = botAI->GetMaster();
        uint32 const age = getMSTimeDiff(recall.sinceMs, getMSTime());
        bool const follows = botAI->HasStrategy(FOLLOW_ACTION, BOT_STATE_NON_COMBAT) && !HasEither(botAI, STAY_NAME); // follow turns Guard off (BotStances.cpp)
        bool const fits = bot->IsAlive() && master->IsInWorld() && master->GetMap() == bot->GetMap() && !bot->IsInFlight() && !bot->GetVehicle() && !OnStance(botAI) && !TofuBots::Orders::Attacking(bot) && bot->GetExactDist(master) > RECALL_NEAR;
        bool over = !fits || age >= (recall.running ? RECALL_LIMIT_MS : RECALL_WAIT_MS);
        if (!over && recall.running)
            over = !follows;
        else if (!over && follows)
            over = !bot->IsInCombat() && !bot->GetVictim();
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = recalls.find(bot->GetGUID());
        if (it == recalls.end() || it->second.sinceMs != recall.sinceMs)
            return;
        if (over)
            recalls.erase(it);
        else if (!recall.running && follows)
            it->second = { getMSTime(), true };
        recallCount = static_cast<uint32>(recalls.size());
    }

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

    // A cast or channel in progress that hits an enemy: aimed at a unit the bot may attack, or not positive while the bot is in combat (Fishing and crafting out of combat are left alone). Never one that its master ordered ("qitem", "selfcast").
    bool HostileCast(Player* bot, Spell* spell)
    {
        if (!spell || !spell->m_spellInfo || TofuBots::OrderedCast::Is(bot, spell))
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

    // ---------------------------------------------------------------- shared rule

    // 1 or 0 for the actions both stances decide the same way; -1 when the stance's own rule decides.
    float CommonRule(Player* bot, PlayerbotAI* botAI, Action* action, std::string const& name)
    {
        if (TofuBots::Orders::Attacking(bot) || ATTACK_COMMANDS.count(name))
            return 1.0f;
        if (COMMANDS.count(name) || StartsWith(name, TOFU_MARK_PREFIX) || StartsWith(name, TOFU_TAG_PREFIX))
            return 1.0f;
        if (PICKS_TARGETS.count(name))
            return 0.0f;
        TofuBots::Fight::StopFighting(bot, botAI);
        if (TofuBots::Fight::StartsFight(bot, botAI, action))
            return 0.0f;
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
            float const common = CommonRule(bot, botAI, action, action->getName());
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
            float const common = CommonRule(bot, botAI, action, name);
            if (common >= 0.0f)
                return common;
            if (FOOD.count(name) || dynamic_cast<CastSpellAction*>(action))
                return 0.0f;
            return 1.0f;
        }

    private:
        PassiveMultiplier stock;
    };

    // ---------------------------------------------------------------- called back by Follow

    // The Passive rules for the way back: no fight, spell, or meal of its own.
    class TofuRecallMultiplier : public Multiplier
    {
    public:
        TofuRecallMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, RECALL) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot || !Recalling(bot))
                return 1.0f;
            std::string const name = action->getName();
            if (name == RECALL)
                return 1.0f;
            float const common = CommonRule(bot, botAI, action, name);
            if (common >= 0.0f)
                return common;
            return FOOD.count(name) || dynamic_cast<CastSpellAction*>(action) ? 0.0f : 1.0f;
        }
    };

    class TofuRecallTrigger : public Trigger
    {
    public:
        TofuRecallTrigger(PlayerbotAI* botAI) : Trigger(botAI, RECALL) {}

        bool IsActive() override { return bot && Recalling(bot); }
    };

    // True all the way, so nothing below it moves the bot elsewhere.
    class TofuRecallAction : public MovementAction
    {
    public:
        TofuRecallAction(PlayerbotAI* botAI) : MovementAction(botAI, RECALL) {}

        bool Execute(Event /*event*/) override
        {
            Player* master = botAI->GetMaster();
            if (!master || master->GetMap() != bot->GetMap() || bot->HasUnitState(UNIT_STATE_LOST_CONTROL) || bot->HasUnitState(UNIT_STATE_ROOT))
                return false;
            // A follow left over from before may be of someone else, or stopped: the core moves it again only when its target moves.
            if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE && !bot->movespline->Finalized())
            {
                auto* current = static_cast<FollowMovementGenerator<Player>*>(bot->GetMotionMaster()->top());
                if (current && current->GetTarget() == master)
                    return true;
            }
            UpdateMovementState();
            bot->InterruptNonMeleeSpells(false);
            bot->GetMotionMaster()->Clear();
            bot->GetMotionMaster()->MoveFollow(master, sPlayerbotAIConfig.FollowDistance, GetFollowAngle());
            return true;
        }
    };

    class TofuRecallStrategy : public Strategy
    {
    public:
        TofuRecallStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return RECALL; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override { triggers.push_back(new TriggerNode(RECALL, { NextAction(RECALL, RECALL_RELEVANCE) })); }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuRecallMultiplier(botAI)); }
    };

    // ---------------------------------------------------------------- following in combat

    // On Follow (stock "follow" in the non-combat engine, no Stay or Guard) the bot keeps following its master while it is still in combat; stock "follow" exists only in the non-combat engine.
    class TofuStanceFollowTrigger : public Trigger
    {
    public:
        TofuStanceFollowTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_STANCE_FOLLOW, STANCE_FOLLOW_CHECK_MS) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || !bot->IsInCombat() || !IsOwnStanceBot(bot, botAI) || TofuBots::Orders::Attacking(bot))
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
            creators[RECALL] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuRecallStrategy(botAI); };
        }
    };

    class TofuStanceTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuStanceTriggerContext()
        {
            creators[T_STANCE_FOLLOW] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuStanceFollowTrigger(botAI); };
            creators[RECALL] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuRecallTrigger(botAI); };
        }
    };

    class TofuStanceActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuStanceActionContext() { creators[RECALL] = [](PlayerbotAI* botAI) -> Action* { return new TofuRecallAction(botAI); }; }
    };

    void AppendStrategy(std::string& list)
    {
        if (list.find(RECALL_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += RECALL_ENTRY;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuStanceStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuStanceTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuStanceActionContext());
    }

    std::atomic<bool> registered{ false }; // the contexts are in the registries (set on the world thread before any bot uses them)
}

namespace TofuBots::Fight
{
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

    bool PicksTarget(Action* action) { return PICKS_TARGETS.count(action->getName()) != 0; }

    bool IsCommand(Action* action)
    {
        std::string const name = action->getName();
        return ATTACK_COMMANDS.count(name) || COMMANDS.count(name) || StartsWith(name, TOFU_MARK_PREFIX) || StartsWith(name, TOFU_TAG_PREFIX);
    }

    bool StartsFight(Player* bot, PlayerbotAI* botAI, Action* action)
    {
        if (PicksTarget(action) || ENGAGES.count(action->getName()) || dynamic_cast<AttackAction*>(action))
            return true;
        CastSpellAction* cast = dynamic_cast<CastSpellAction*>(action);
        if (!cast)
            return false;
        Unit* target = cast->GetTarget();
        if (target && target != bot && bot->IsValidAttackTarget(target))
            return true;
        // heals, cures, and buffs on others are positive; area spells around the bot are cast on itself (or on no target)
        return (!target || target == bot) && HarmfulSpell(botAI, cast);
    }

    bool Recalling(Player* bot) { return bot && ::Recalling(bot); }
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
        if (registered)
        {
            AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
            AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
        }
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
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
        LOG_INFO("module", "TofuBotsAdjustments: pacifist and passive stances for own bots enabled (pacifist never fights but heals and cures; passive does nothing; a fight stops at once on the switch, pets included; on Follow they follow in combat too; Follow calls bots on every stance back from a fight; attack rests the stance until the order ends; summon, mark, and tag always run; random bots keep stock passive).");
    }

private:
    bool tried = false;
};

// Every STOP_CHECK_MS per own bot on Pacifist or Passive: drop the fight and hold the pets; when it leaves the stance, give the pets their stock stance back.
class TofuBotPassive_PlayerScript : public PlayerScript
{
public:
    TofuBotPassive_PlayerScript() : PlayerScript("TofuBotPassive_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) {}

    using PlayerScript::OnPlayerCanUseChat; // keep the base overloads visible

    // Follow is only noted, never blocked.
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Player* receiver) override
    {
        if (registered && player && receiver && IsFollowLine(msg))
            NoteFollow(player, receiver);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Group* group) override
    {
        if (!registered || !player || !group || !IsFollowLine(msg))
            return true;
        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
            NoteFollow(player, itr->GetSource());
        return true;
    }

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

        CheckRecall(player, botAI);
        bool const onStance = (OnStance(botAI) && !TofuBots::Orders::Attacking(player)) || Recalling(player);
        if (onStance && player->IsAlive())
        {
            TofuBots::Fight::StopFighting(player, botAI);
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
        recalls.erase(player->GetGUID());
        recallCount = static_cast<uint32>(recalls.size());
    }
};

void AddSC_tofubots_passive()
{
    new TofuBotPassive_WorldScript();
    new TofuBotPassive_PlayerScript();
}
