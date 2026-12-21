/*
 * mod-tofubots-adjustments, passive follow (Tofu Worldview): a bot that only tags along, staying mounted.
 *
 * Strategy "passive follow", in both engines, added by BotDailies.cpp (ApplyDailies) to a player's bot (any class) with the "passive follow" toggle on (the master whispers "passive follow"):
 *   - Mount: out of combat and outdoors, an unmounted bot casts its fastest flyer usable where it stands, else its fastest ground mount (BotFollowCommon.h and BotMountPick.h, instant cast); a bot on a ground mount that can now fly swaps to its flyer. It stays mounted while its master walks. It waits while loot is available to it (stock looting dismounts the bot), then mounts.
 *   - Never starts a fight: multiplier "tofu passive follow" zeroes the stock actions that choose a target (dps assist, dps aoe, tank assist, attack anything, attack enemy player) and the dailies pulls, opener, and engage at all times, and out of combat every other AttackAction but its own defend (attack my target, melee) and every spell cast on another unit that is hostile or in combat (so it never heals or buffs its way into its master's fight).
 *   - Keeps riding when attacked: while mounted (or in a druid travel or flight form, which stock mounting gives druid bots when the master flies), the multiplier also zeroes stock "check mount state" (which dismounts a bot whose master is on foot or that has a target close by), every AttackAction, every spell cast, and the stock reach actions.
 *   - Takes off and lands with its master (since 2026-12-20 through strategy "tofu follow fly", which every bot gets, not only passive follow): trigger and action "tofu follow fly" (a MovementAction) run the stock flight-flag step (MovementAction::UpdateMovementState) when the bot rides a flyer and its master is in the air but the bot is not, when its master is on the ground and the bot is flying within a yard of the ground, or when it flies with no flyer under it; after a take-off it restarts its follow of the master so the path is rebuilt in the air, at the bot's formation slot (distance and angle from the master's facing; the stock follow angle spread bots over a full circle with the last one straight in front of the master). Stock runs that step only inside its own movement actions, and stock "follow" moves only when the bot is more than Playerbots.FollowDistance from its master measured flat (2D), so a bot riding under a flying master never took off. Other strategies may use the same trigger and action by name (TofuBots::PassiveFollow::FLY).
 *   - Hovers over a master in Aquatic Form (every bot, since 2026-12-21; strategy "tofu follow fly"): a following bot on something that flies, out of combat, is moved by trigger and action "tofu follow hover" to its formation slot HOVER_HEIGHT above the water over him, at his pace. The action stands in for stock "follow" (just above its relevance, so commands, attacks, and errands come first); multiplier "tofu follow fly" zeroes "follow" and stock Aquatic Form meanwhile. It also zeroes stock "check mount state" (while the bot has no target) for a bot on a flyer whose master is in a flight form or Aquatic Form, which stock would dismount (Aquatic Form is on foot to it) or take out of a flight form other than his.
 *   - Big boss mode: while TofuBots::Dailies::InBigBossFight (a living elite above TofuBotsAdjustments.Dailies.BigBossLevel is fighting the bot, its master, or a group member nearby), the multiplier zeroes nothing and the mount trigger is off, so the bot's own class and spec strategies fight as they would without passive follow (stock "check mount state" dismounts it); afterwards it is back to follow mode and mounts once combat ends. Ordinary bosses (elites at or below BigBossLevel) stay in follow mode.
 *   - Fights back on foot: in combat, unmounted, with no current target, trigger "tofu passive follow defend" targets the nearest living attacker of the bot (Unit::getAttackers) with action "tofu passive follow defend", an AttackAction; from then on its class strategies (heals included) run as usual. When combat ends it mounts again on the next check.
 *
 * Stock playerbots facts this relies on (read at mod-playerbots tofu e71f7f9): Engine::DoNextAction applies every multiplier of every strategy in the engine to each action, after isUseful and before isPossible, and skips an action whose relevance becomes 0; stock CheckMountStateAction::isUseful has no side effects, but CastSpellAction::isUseful for the stock "mount" action dismounts a bot in combat (no stock strategy pushes that action); LootAction::Execute removes the bot's mount aura before it loots.
 */

#include "BotPassiveFollow.h"

#include "Log.h"
#include "MotionMaster.h"
#include "MoveSplineInit.h"
#include "Player.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Unit.h"

#include "Action.h"
#include "AttackAction.h"
#include "Event.h"
#include "Formations.h"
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

#include <algorithm>
#include <atomic>
#include <set>
#include <string>
#include <vector>

namespace
{
    using TofuBots::PassiveFollow::FLY;
    using TofuBots::PassiveFollow::STRATEGY;
    using TofuBots::Dailies::InBigBossFight;
    using TofuBots::FollowCommon::MountNow;
    using TofuBots::FollowCommon::MountToCast;
    using TofuBots::FollowCommon::NearestAttacker;
    using TofuBots::MountPick::MasterRide;
    using TofuBots::MountPick::MasterRideOf;
    using TofuBots::MountPick::OnFlyer;
    using TofuBots::MountPick::SetFlying;
    using TofuBots::MountPick::SpellName;

    std::string const T_MOUNT = "tofu passive follow mount";
    std::string const T_DEFEND = "tofu passive follow defend";
    std::string const T_FLY = FLY;
    std::string const A_FLY = FLY;
    std::string const HOVER = "tofu follow hover";
    std::string const M_FLY = "tofu follow fly";
    std::string const A_MOUNT = "tofu passive follow mount";
    std::string const A_DEFEND = "tofu passive follow defend";
    std::string const MULTIPLIER = "tofu passive follow";

    constexpr uint32 MOUNT_CHECK_INTERVAL_MS = 1000;
    constexpr uint32 FLY_CHECK_INTERVAL_MS = 500;
    // The stock flight-flag step treats a bot less than this far above the ground (or water) as on the ground (MovementAction::UpdateMovementState at playerbots tofu e71f7f9).
    constexpr float ON_GROUND_MARGIN = 1.0f;
    // Over a master in Aquatic Form: yards above the water, how far from its spot a bot may be before it moves, the time one move should take (a little over the check interval, so it glides at his pace instead of stopping between checks), and the slowest move (yards per second).
    constexpr float HOVER_HEIGHT = 8.0f;
    constexpr float HOVER_TOLERANCE = 1.0f;
    constexpr float HOVER_MOVE_SECONDS = 0.6f;
    constexpr float HOVER_MIN_SPEED = 2.5f;

    std::atomic<bool> logging{false};

    // Actions that choose a target or start a fight, zeroed always. The dailies pulls, opener, and engage are listed in case a bot still has a dailies strategy while the sync catches up.
    std::set<std::string> const NEVER = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "tofu dailies engage", "tofu dailies opener", "tofu death grip", "tofu dark command" };

    // Movement toward a target, zeroed while mounted.
    std::set<std::string> const NOT_MOUNTED = { "check mount state", "reach melee", "reach spell", "reach party member to heal", "reach party member to resurrect" };

    // Passive follow waits for loot before it mounts (stock looting dismounts the bot).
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

    // The master, when the bot should hover over him now: he is in Aquatic Form on its map, and the bot follows, is out of combat, and rides something that flies.
    Player* HoverMaster(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot->IsAlive() || bot->IsInCombat() || botAI->GetState() == BOT_STATE_COMBAT || bot->IsInFlight() || bot->GetVehicle() || !OnFlyer(bot))
            return nullptr;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !master->IsInWorld() || !master->IsInMap(bot) || MasterRideOf(master) != MasterRide::Water)
            return nullptr;
        if (!botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT) || botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return nullptr;
        return master;
    }

    enum class FlightChange
    {
        None,
        TakeOff,
        Land,
    };

    // What the stock flight-flag step would change now, in the cases it misses for a bot riding beside its master: take off (on a flyer, master in the air, bot not), land (master on the ground, bot flying at ground level), or drop stale flags (flying with no flyer under it). The conditions match the step's own, so the action never runs without an effect.
    FlightChange NeededFlightChange(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot->IsAlive() || bot->IsInFlight() || bot->GetVehicle())
            return FlightChange::None;
        if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL) || bot->IsRooted() || bot->isFrozen() || bot->IsPolymorphed())
            return FlightChange::None;

        Player* master = botAI->GetMaster();
        if (!master || master == bot || !master->IsInWorld() || !master->IsInMap(bot))
            return FlightChange::None;

        if (HoverMaster(bot, botAI))
            return FlightChange::None;

        bool const wantsFly = OnFlyer(bot);
        bool const flying = bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING);
        bool const masterFlying = master->HasUnitMovementFlag(MOVEMENTFLAG_FLYING);

        if (wantsFly && masterFlying && !flying)
            return FlightChange::TakeOff;
        if (!wantsFly && (flying || bot->HasUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY)) && !bot->HasUnitMovementFlag(MOVEMENTFLAG_WATERWALKING))
            return FlightChange::Land;
        if (wantsFly && !masterFlying && flying)
        {
            float const groundZ = bot->GetMapWaterOrGroundLevel(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
            if (bot->GetPositionZ() < groundZ + ON_GROUND_MARGIN)
                return FlightChange::Land;
        }
        return FlightChange::None;
    }

    // ---------------------------------------------------------------- triggers

    class TofuFollowMountTrigger : public Trigger
    {
    public:
        TofuFollowMountTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_MOUNT, MOUNT_CHECK_INTERVAL_MS) {}

        bool IsActive() override { return bot && MountToCast(bot, botAI, WAIT_FOR_LOOT, nullptr) != 0 && !InBigBossFight(bot); }
    };

    class TofuFollowFlyTrigger : public Trigger
    {
    public:
        TofuFollowFlyTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_FLY, FLY_CHECK_INTERVAL_MS) {}

        bool IsActive() override { return bot && NeededFlightChange(bot, botAI) != FlightChange::None; }
    };

    class TofuFollowHoverTrigger : public Trigger
    {
    public:
        TofuFollowHoverTrigger(PlayerbotAI* botAI) : Trigger(botAI, HOVER, FLY_CHECK_INTERVAL_MS) {}

        bool IsActive() override { return bot && HoverMaster(bot, botAI) != nullptr; }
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

        bool isUseful() override { return MountToCast(bot, botAI, WAIT_FOR_LOOT, nullptr) != 0 && !InBigBossFight(bot); }

        bool Execute(Event /*event*/) override
        {
            uint32 cast = 0;
            if (!MountNow(bot, botAI, WAIT_FOR_LOOT, &cast))
                return false;
            if (logging.load())
                LOG_INFO("module", "TofuBotsAdjustments: passive follow {} mounted {} ({}).", bot->GetName(), cast, SpellName(cast));
            return true;
        }
    };

    // The bot's flat place beside its master: the distance from him and the angle from his facing of its formation slot; queue, melee, and far have no slot here and keep FollowDistance and the stock follow angle.
    class TofuFollowSlotAction : public MovementAction
    {
    public:
        TofuFollowSlotAction(PlayerbotAI* botAI, std::string const& name) : MovementAction(botAI, name) {}

    protected:
        void FollowSlot(Player* master, float& distance, float& angle)
        {
            distance = sPlayerbotAIConfig.FollowDistance;
            angle = GetFollowAngle();
            if (Formation* formation = AI_VALUE(Formation*, "formation"))
            {
                WorldLocation const slot = formation->GetLocation();
                if (!Formation::IsNullLocation(slot) && slot.GetMapId() == master->GetMapId())
                {
                    distance = std::max(0.0f, master->GetExactDist2d(slot.GetPositionX(), slot.GetPositionY()) - bot->GetCombatReach());
                    angle = master->GetRelativeAngle(slot.GetPositionX(), slot.GetPositionY());
                }
            }
        }
    };

    // Sets or clears the flight flags with the stock step, then, after a take-off, restarts the follow so the follow movement rebuilds its path in the air.
    class TofuFollowFlyAction : public TofuFollowSlotAction
    {
    public:
        TofuFollowFlyAction(PlayerbotAI* botAI) : TofuFollowSlotAction(botAI, A_FLY) {}

        bool isUseful() override { return NeededFlightChange(bot, botAI) != FlightChange::None; }

        bool Execute(Event /*event*/) override
        {
            FlightChange const change = NeededFlightChange(bot, botAI);
            if (change == FlightChange::None)
                return false;

            UpdateMovementState();
            bool const flying = bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING);
            if (change == FlightChange::TakeOff && !flying)
                return false;
            if (change == FlightChange::Land && flying)
                return false;

            Player* master = botAI->GetMaster();
            if (change == FlightChange::TakeOff && master && bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
            {
                // Fly at the bot's formation slot, so it flies where it would stand on the ground.
                float distance = 0.0f;
                float angle = 0.0f;
                FollowSlot(master, distance, angle);
                bot->GetMotionMaster()->MoveFollow(master, distance, angle);
            }

            if (logging.load())
                LOG_INFO("module", "TofuBotsAdjustments: {} {} with {}.", bot->GetName(), change == FlightChange::TakeOff ? "took off" : "landed", master ? master->GetName() : "?");
            return true;
        }
    };

    // Glides to the bot's formation slot above the water over its master. A straight spline of its own: the core's point and follow movement would path to him under the water.
    class TofuFollowHoverAction : public TofuFollowSlotAction
    {
    public:
        TofuFollowHoverAction(PlayerbotAI* botAI) : TofuFollowSlotAction(botAI, HOVER) {}

        bool isUseful() override { return HoverMaster(bot, botAI) != nullptr; }

        bool Execute(Event /*event*/) override
        {
            Player* master = HoverMaster(bot, botAI);
            if (!master || bot->HasUnitState(UNIT_STATE_LOST_CONTROL) || bot->IsRooted() || bot->IsNonMeleeSpellCast(false))
                return false;
            if (!bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING))
                SetFlying(bot);

            // The core follow left over from before would pull the bot down to him.
            MotionMaster* motion = bot->GetMotionMaster();
            if (motion->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
            {
                motion->Clear();
                motion->MoveIdle();
            }

            float distance = 0.0f;
            float angle = 0.0f;
            FollowSlot(master, distance, angle);
            float const facing = master->GetOrientation() + angle;
            LiquidData const& liquid = master->GetLiquidData();
            float const surface = liquid.Status == LIQUID_MAP_NO_WATER ? master->GetPositionZ() : std::max(liquid.Level, master->GetPositionZ());
            G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
            G3D::Vector3 const to(master->GetPositionX() + distance * std::cos(facing), master->GetPositionY() + distance * std::sin(facing), surface + HOVER_HEIGHT);
            float const length = (to - from).length();
            if (length <= HOVER_TOLERANCE)
                return false;

            Movement::PointsArray const path = { from, to };
            Movement::MoveSplineInit init(bot);
            init.MovebyPath(path);
            init.SetFly();
            init.SetVelocity(std::clamp(length / HOVER_MOVE_SECONDS, HOVER_MIN_SPEED, std::max(HOVER_MIN_SPEED, bot->GetSpeed(MOVE_FLIGHT))));
            init.Launch();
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
            if (name == A_MOUNT || name == A_DEFEND || name == A_FLY || name == HOVER)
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

    // Every bot: what stock would undo while its master is in a druid form that bots answer with a flyer (the file comment, Hovers).
    class TofuFollowFlyMultiplier : public Multiplier
    {
    public:
        TofuFollowFlyMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_FLY) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;
            // Cheap test first: this runs for every action of every bot.
            Player* master = botAI->GetMaster();
            if (!master || master == bot || !master->IsInWorld() || master->getClass() != CLASS_DRUID || master->IsMounted())
                return 1.0f;
            std::string const name = action->getName();
            if (name == HOVER)
                return 1.0f;
            if (name == "check mount state")
            {
                MasterRide const ride = MasterRideOf(master);
                if ((ride != MasterRide::Flying && ride != MasterRide::Water) || !OnFlyer(bot) || bot->IsInCombat())
                    return 1.0f;
                Unit* target = CurrentTarget(botAI);
                return target && target->IsAlive() ? 1.0f : 0.0f;
            }
            if ((name == "follow" || name == "aquatic form") && HoverMaster(bot, botAI))
                return 0.0f;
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
            // Take-off and landing come from strategy "tofu follow fly", which every bot has (TofuFollowFlyStrategy).
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuFollowMultiplier(botAI));
        }
    };

    // Every bot: take off and land with the master, and hover over him in Aquatic Form (the triggers need a master on the bot's map and a flyer under the bot, so they are idle for everyone else).
    class TofuFollowFlyStrategy : public Strategy
    {
    public:
        TofuFollowFlyStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return TofuBots::PassiveFollow::FLY_STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // Above stock follow and the passive follow mount action; it changes only movement flags (and restarts the follow after a take-off), so it never keeps another action from its turn for long.
            triggers.push_back(new TriggerNode(T_FLY, { NextAction(A_FLY, ACTION_MOVE + 6.0f) }));
            // In place of stock follow, a default action at 1.
            triggers.push_back(new TriggerNode(HOVER, { NextAction(HOVER, 1.2f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuFollowFlyMultiplier(botAI));
        }
    };

    class FlyStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        FlyStrategyContext()
        {
            creators[TofuBots::PassiveFollow::FLY_STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuFollowFlyStrategy(botAI); };
        }
    };

    class FlyTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        FlyTriggerContext()
        {
            creators[T_FLY] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFollowFlyTrigger(botAI); };
            creators[HOVER] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFollowHoverTrigger(botAI); };
        }
    };

    class FlyActionContext : public NamedObjectContext<Action>
    {
    public:
        FlyActionContext()
        {
            creators[A_FLY] = [](PlayerbotAI* botAI) -> Action* { return new TofuFollowFlyAction(botAI); };
            creators[HOVER] = [](PlayerbotAI* botAI) -> Action* { return new TofuFollowHoverAction(botAI); };
        }
    };

    template <class Ctx>
    void RegisterFlyIn()
    {
        Ctx::sharedStrategyContexts.Add(new FlyStrategyContext());
        Ctx::sharedTriggerContexts.Add(new FlyTriggerContext());
        Ctx::sharedActionContexts.Add(new FlyActionContext());
    }

    std::string const FLY_ENTRY = "+" + TofuBots::PassiveFollow::FLY_STRATEGY;

    void AppendFlyTo(std::string& list)
    {
        size_t start = 0;
        while (start <= list.size())
        {
            size_t const end = list.find(',', start);
            std::string const item = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (item == FLY_ENTRY)
                return;
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += FLY_ENTRY;
    }

    bool flyRegistered = false;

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

    void RegisterFly()
    {
        // World thread only (the first world tick of bot mount or dailies), before any bot logs in.
        if (flyRegistered)
            return;
        flyRegistered = true;
        RegisterFlyIn<WarriorAiObjectContext>();
        RegisterFlyIn<PaladinAiObjectContext>();
        RegisterFlyIn<DruidAiObjectContext>();
        RegisterFlyIn<DKAiObjectContext>();
        RegisterFlyIn<HunterAiObjectContext>();
        RegisterFlyIn<MageAiObjectContext>();
        RegisterFlyIn<PriestAiObjectContext>();
        RegisterFlyIn<RogueAiObjectContext>();
        RegisterFlyIn<ShamanAiObjectContext>();
        RegisterFlyIn<WarlockAiObjectContext>();
    }

    void AppendFly()
    {
        if (!flyRegistered)
            return;
        AppendFlyTo(sPlayerbotAIConfig.CombatStrategies);
        AppendFlyTo(sPlayerbotAIConfig.NonCombatStrategies);
        AppendFlyTo(sPlayerbotAIConfig.RandomBotCombatStrategies);
        AppendFlyTo(sPlayerbotAIConfig.RandomBotNonCombatStrategies);
    }

    void Register()
    {
        RegisterFly();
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
