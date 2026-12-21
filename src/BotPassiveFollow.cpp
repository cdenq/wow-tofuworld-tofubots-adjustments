/*
 * mod-tofubots-adjustments, passive follow (Tofu Worldview): a bot that only tags along, staying mounted.
 *
 * Strategy "passive follow", in both engines, added by BotDailies.cpp (ApplyDailies) to a player's bot (any class) with the "passive follow" toggle on (the master whispers "passive follow"):
 *   - Mount: out of combat and outdoors, an unmounted bot casts its fastest flyer usable where it stands, else its fastest ground mount (BotFollowCommon.h and BotMountPick.h, instant cast); a bot on a ground mount that can now fly swaps to its flyer. It stays mounted while its master walks; while he rides, it takes what the riding table gives (BotRiding.h). It waits while loot is available to it (stock looting dismounts the bot), then mounts.
 *   - Never starts a fight: multiplier "tofu passive follow" zeroes the stock actions that choose a target (dps assist, dps aoe, tank assist, attack anything, attack enemy player) and the dailies pulls, opener, and engage at all times, and out of combat every other AttackAction but its own defend (attack my target, melee) and every spell cast on another unit that is hostile or in combat (so it never heals or buffs its way into its master's fight).
 *   - Keeps riding when attacked: while mounted (or in a travel, flight, or ghost wolf form), the multiplier also zeroes stock "check mount state" (which dismounts a bot whose master is on foot or that has a target close by), every AttackAction, every spell cast, and the stock reach actions.
 *   - Takes off, lands, and flies over its master like every bot (strategy "tofu follow fly", BotRiding.cpp).
 *   - Big boss mode: while TofuBots::Dailies::InBigBossFight (a living elite above TofuBotsAdjustments.Dailies.BigBossLevel is fighting the bot, its master, or a group member nearby), the multiplier zeroes nothing and the mount trigger is off, so the bot's own class and spec strategies fight as they would without passive follow (stock "check mount state" dismounts it); afterwards it is back to follow mode and mounts once combat ends. Ordinary bosses (elites at or below BigBossLevel) stay in follow mode.
 *   - Fights back on foot: in combat, unmounted, with no current target, trigger "tofu passive follow defend" targets the nearest living attacker of the bot (Unit::getAttackers) with action "tofu passive follow defend", an AttackAction; from then on its class strategies (heals included) run as usual. When combat ends it mounts again on the next check.
 *
 * Stock playerbots facts this relies on (read at mod-playerbots tofu e71f7f9): Engine::DoNextAction applies every multiplier of every strategy in the engine to each action, after isUseful and before isPossible, and skips an action whose relevance becomes 0; stock CheckMountStateAction::isUseful has no side effects, but CastSpellAction::isUseful for the stock "mount" action dismounts a bot in combat (no stock strategy pushes that action); LootAction::Execute removes the bot's mount aura before it loots.
 */

#include "BotPassiveFollow.h"

#include "Log.h"
#include "Player.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Unit.h"

#include "Action.h"
#include "AttackAction.h"
#include "Event.h"
#include "GenericSpellActions.h"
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

#include "BotDailiesCommon.h"
#include "BotFollowCommon.h"
#include "BotMountPick.h"
#include "BotRiding.h"

#include <algorithm>
#include <atomic>
#include <set>
#include <string>
#include <vector>

namespace
{
    using TofuBots::PassiveFollow::STRATEGY;
    using TofuBots::Dailies::InBigBossFight;
    using TofuBots::FollowCommon::MountNow;
    using TofuBots::FollowCommon::MountsToCast;
    using TofuBots::FollowCommon::NearestAttacker;
    using TofuBots::MountPick::SpellName;

    std::string const T_MOUNT = "tofu passive follow mount";
    std::string const T_DEFEND = "tofu passive follow defend";
    std::string const A_MOUNT = "tofu passive follow mount";
    std::string const A_DEFEND = "tofu passive follow defend";
    std::string const MULTIPLIER = "tofu passive follow";

    constexpr uint32 MOUNT_CHECK_INTERVAL_MS = 1000;

    std::atomic<bool> logging{false};

    // Actions that choose a target or start a fight, zeroed always. The dailies pulls, opener, and engage are listed in case a bot still has a dailies strategy while the sync catches up.
    std::set<std::string> const NEVER = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "tofu dailies engage", "tofu dailies opener", "tofu death grip", "tofu dark command" };

    // Movement toward a target, zeroed while mounted.
    std::set<std::string> const NOT_MOUNTED = { "check mount state", "reach melee", "reach spell", "reach party member to heal", "reach party member to resurrect" };

    // Passive follow waits for loot before it mounts (stock looting dismounts the bot).
    constexpr bool WAIT_FOR_LOOT = true;

    // On a mount, or in a travel, flight, or ghost wolf form (a form is not a mount, so IsMounted is false).
    bool Riding(Player* bot)
    {
        if (bot->IsMounted())
            return true;
        ShapeshiftForm const form = bot->GetShapeshiftForm();
        return form == FORM_TRAVEL || form == FORM_GHOSTWOLF || form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC;
    }

    Unit* CurrentTarget(PlayerbotAI* botAI)
    {
        return botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    }

    // ---------------------------------------------------------------- triggers

    class TofuFollowMountTrigger : public Trigger
    {
    public:
        TofuFollowMountTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_MOUNT, MOUNT_CHECK_INTERVAL_MS) {}

        bool IsActive() override { return bot && !MountsToCast(bot, botAI, WAIT_FOR_LOOT).empty() && !InBigBossFight(bot); }
    };

    class TofuFollowDefendTrigger : public Trigger
    {
    public:
        TofuFollowDefendTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_DEFEND) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || Riding(bot) || !bot->IsInCombat())
                return false;
            Unit* target = CurrentTarget(botAI);
            if (target && target->IsAlive())
                return false;
            return NearestAttacker(bot) != nullptr;
        }
    };

    // ---------------------------------------------------------------- actions

    class TofuFollowMountAction : public Action
    {
    public:
        TofuFollowMountAction(PlayerbotAI* botAI) : Action(botAI, A_MOUNT) {}

        bool isUseful() override { return !MountsToCast(bot, botAI, WAIT_FOR_LOOT).empty() && !InBigBossFight(bot); }

        bool Execute(Event /*event*/) override
        {
            uint32 const cast = MountNow(bot, botAI, WAIT_FOR_LOOT);
            if (!cast)
                return false;
            if (logging.load())
                LOG_INFO("module", "TofuBotsAdjustments: passive follow {} mounted {} ({}).", bot->GetName(), cast, SpellName(cast));
            return true;
        }
    };

    // Targets the nearest attacker; the class strategies take it from there.
    class TofuFollowDefendAction : public AttackAction
    {
    public:
        TofuFollowDefendAction(PlayerbotAI* botAI) : AttackAction(botAI, A_DEFEND) {}

        bool Execute(Event /*event*/) override
        {
            Unit* target = NearestAttacker(bot);
            return target && Attack(target);
        }
    };

    // ---------------------------------------------------------------- multiplier

    class TofuFollowMultiplier : public Multiplier
    {
    public:
        TofuFollowMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, MULTIPLIER) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;

            std::string const name = action->getName();
            if (name == A_MOUNT || name == A_DEFEND)
                return 1.0f;
            // Against a big boss the bot fights with its normal strategies.
            if (InBigBossFight(bot))
                return 1.0f;
            if (NEVER.count(name))
                return 0.0f;

            bool const mounted = Riding(bot);
            bool const fighting = bot->IsInCombat();
            if (mounted && NOT_MOUNTED.count(name))
                return 0.0f;
            // Attacking (auto attack included: MeleeAction is an AttackAction) only on foot in a fight it did not start.
            if ((mounted || !fighting) && dynamic_cast<AttackAction*>(action))
                return 0.0f;

            if (CastSpellAction* cast = dynamic_cast<CastSpellAction*>(action))
            {
                if (mounted)
                    return 0.0f;
                if (!fighting)
                {
                    Unit* target = cast->GetTarget();
                    if (target && target != bot && (target->IsInCombat() || bot->IsValidAttackTarget(target)))
                        return 0.0f;
                }
            }
            return 1.0f;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuPassiveFollowStrategy : public Strategy
    {
    public:
        TofuPassiveFollowStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // Above stock follow and loot; the mount trigger is false in combat and the defend trigger out of it, so each engine runs the one that applies.
            triggers.push_back(new TriggerNode(T_MOUNT, { NextAction(A_MOUNT, ACTION_MOVE + 5.0f) }));
            triggers.push_back(new TriggerNode(T_DEFEND, { NextAction(A_DEFEND, ACTION_RAID) }));
            // Take-off and landing come from strategy "tofu follow fly", which every bot has (BotRiding.cpp).
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuFollowMultiplier(botAI));
        }
    };

    class FollowStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        FollowStrategyContext()
        {
            creators[STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuPassiveFollowStrategy(botAI); };
        }
    };

    class FollowTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        FollowTriggerContext()
        {
            creators[T_MOUNT] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFollowMountTrigger(botAI); };
            creators[T_DEFEND] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFollowDefendTrigger(botAI); };
        }
    };

    class FollowActionContext : public NamedObjectContext<Action>
    {
    public:
        FollowActionContext()
        {
            creators[A_MOUNT] = [](PlayerbotAI* botAI) -> Action* { return new TofuFollowMountAction(botAI); };
            creators[A_DEFEND] = [](PlayerbotAI* botAI) -> Action* { return new TofuFollowDefendAction(botAI); };
        }
    };

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new FollowStrategyContext());
        Ctx::sharedTriggerContexts.Add(new FollowTriggerContext());
        Ctx::sharedActionContexts.Add(new FollowActionContext());
    }
}

namespace TofuBots::PassiveFollow
{
    void Configure(bool log)
    {
        logging.store(log);
    }

    void Register()
    {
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
    }
}
