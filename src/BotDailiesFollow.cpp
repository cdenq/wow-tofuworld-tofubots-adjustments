/*
 * mod-tofubots-adjustments, dailies follow (Tofu Worldview): a bot that only tags along for quest credit.
 *
 * Strategy "dailies follow", in both engines, added by BotDailies.cpp (ApplyDailies) to a player's bot with the dailies toggle on when its class and tree have no other dailies strategy:
 *   - Mount: out of combat and outdoors, an unmounted bot casts its fastest flyer usable where it stands, else its fastest ground mount (BotFollowCommon.h and BotMountPick.h, instant cast); a bot on a ground mount that can now fly swaps to its flyer. It stays mounted while its master walks. It waits while loot is available to it (stock looting dismounts the bot), then mounts.
 *   - Never starts a fight: multiplier "tofu dailies follow" zeroes the stock actions that choose a target (dps assist, dps aoe, tank assist, attack anything, attack enemy player) and the dailies death knight pulls and engage at all times, and out of combat every other AttackAction but its own defend (attack my target, melee) and every spell cast on another unit that is hostile or in combat (so it never heals or buffs its way into its master's fight).
 *   - Keeps riding when attacked: while mounted (or in a druid travel or flight form, which stock mounting gives druid bots when the master flies), the multiplier also zeroes stock "check mount state" (which dismounts a bot whose master is on foot or that has a target close by), every AttackAction, every spell cast, and the stock reach actions.
 *   - Fights back on foot: in combat, unmounted, with no current target, trigger "tofu dailies follow defend" targets the nearest living attacker of the bot (Unit::getAttackers) with action "tofu dailies follow defend", an AttackAction; from then on its class strategies (heals included) run as usual. When combat ends it mounts again on the next check.
 *
 * Stock playerbots facts this relies on (read at mod-playerbots tofu e71f7f9): Engine::DoNextAction applies every multiplier of every strategy in the engine to each action, after isUseful and before isPossible, and skips an action whose relevance becomes 0; stock CheckMountStateAction::isUseful has no side effects, but CastSpellAction::isUseful for the stock "mount" action dismounts a bot in combat (no stock strategy pushes that action); LootAction::Execute removes the bot's mount aura before it loots.
 */

#include "BotDailiesFollow.h"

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

#include "BotFollowCommon.h"

#include <set>
#include <string>
#include <vector>

namespace
{
    using TofuBots::DailiesFollow::STRATEGY;
    using TofuBots::FollowCommon::MountNow;
    using TofuBots::FollowCommon::MountToCast;
    using TofuBots::FollowCommon::NearestAttacker;

    std::string const T_MOUNT = "tofu dailies follow mount";
    std::string const T_DEFEND = "tofu dailies follow defend";
    std::string const A_MOUNT = "tofu dailies follow mount";
    std::string const A_DEFEND = "tofu dailies follow defend";
    std::string const MULTIPLIER = "tofu dailies follow";

    constexpr uint32 MOUNT_CHECK_INTERVAL_MS = 1000;

    // Actions that choose a target or start a fight, zeroed always. The dailies death knight pulls and engage are listed for Blood death knights, which run follow.
    std::set<std::string> const NEVER = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "tofu dailies engage", "tofu death grip", "tofu dark command" };

    // Movement toward a target, zeroed while mounted.
    std::set<std::string> const NOT_MOUNTED = { "check mount state", "reach melee", "reach spell", "reach party member to heal", "reach party member to resurrect" };

    // Follow mode waits for loot before it mounts (stock looting dismounts the bot).
    constexpr bool WAIT_FOR_LOOT = true;

    // Riding: on a mount, or in a druid travel or flight form (stock "check mount state" puts druid bots in Flight Form or Swift Flight Form when the master flies, and a form is not a mount, so IsMounted is false).
    bool Riding(Player* bot)
    {
        if (bot->IsMounted())
            return true;
        ShapeshiftForm const form = bot->GetShapeshiftForm();
        return form == FORM_TRAVEL || form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC;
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

        bool IsActive() override { return bot && MountToCast(bot, botAI, WAIT_FOR_LOOT, nullptr) != 0; }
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

        bool isUseful() override { return MountToCast(bot, botAI, WAIT_FOR_LOOT, nullptr) != 0; }

        bool Execute(Event /*event*/) override { return MountNow(bot, botAI, WAIT_FOR_LOOT); }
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

    class TofuDailiesFollowStrategy : public Strategy
    {
    public:
        TofuDailiesFollowStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // Above stock follow and loot; the mount trigger is false in combat and the defend trigger out of it, so each engine runs the one that applies.
            triggers.push_back(new TriggerNode(T_MOUNT, { NextAction(A_MOUNT, ACTION_MOVE + 5.0f) }));
            triggers.push_back(new TriggerNode(T_DEFEND, { NextAction(A_DEFEND, ACTION_RAID) }));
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
            creators[STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDailiesFollowStrategy(botAI); };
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

namespace TofuBots::DailiesFollow
{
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
