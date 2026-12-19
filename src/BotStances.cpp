/*
 * mod-tofubots-adjustments (Tofu Worldview): movement modes for a player's own bots (altbots, class bots, autonomous alts while grouped with him). Chris, 2026-12-19. Key TofuBotsAdjustments.Stances.Enable (read at startup).
 *
 * Unbot's movement buttons pick one mode; the stance (Defensive, Aggressive, Pacifist, Passive) is separate.
 *  - Follow (stock "follow") plus a reach check: strategy "tofu follow reach" (non-combat engine, on every bot through playerbots' NonCombatStrategies; acts only on own bots that follow). Every 2 s, while the bot is out of combat, follows, and is more than 15 yards from its master, it asks the path finder for a walkable path to him; master on another map, or no path (twice in a row), makes it unreachable: the bot stops, whispers once "I can't reach you from here, so I'm staying put. Summon me or come back.", and stock "follow" is 0 until a later check finds a path again (then it follows on its own and may whisper again the next time). Not checked while either is on a taxi, a transport, or a vehicle, while the master flies, or while the bot can fly.
 *  - Hold Ground (new strategy "hold ground", both engines; off while the bot also has "follow", which the stock "follow" whisper adds): the spot is where the bot stood when the strategy came on (taken again after a teleport, such as a summon). Within LEASH yards of the spot it moves as stock lets it (steps up to melee, backs off to cast or shoot, dodges, walks to heal). Trigger "tofu hold ground return" walks it back: out of combat whenever it is more than 2 yards off its spot, in combat when it is more than LEASH + LEASH_SLACK yards off. Multiplier "tofu hold ground": no fleeing and no stock follow; no reach (melee, spell, heal, pull) or movement spell toward a target farther than LEASH plus that reach from the spot; past LEASH + LEASH_SLACK none of the bot's own movement (AI_MOVES), only the return. Attacks, loot, commands, and job actions are not touched.
 *  - Full Stay (the stock name "stay", so Unbot's "co +stay" and "nc +stay" and the fishing loop keep working): the stock strategy plus multiplier "tofu full stay": for an own bot, the bot's own movement (AI_MOVES: fleeing, dodging, backing off, going behind, formation and random moves, walking to loot, stock follow, the dailies spread walk and the gathering pull), every reach (ReachTargetAction), and the movement spells (Charge, Intercept, Intervene, Feral Charge, Shadowstep, Blink, Disengage) are 0. Attacks still run, so it fights what is in reach or range, and it turns to face its target ("set facing"). Stock "move to position" (the walk back to the stay spot, which the fishing loop uses after its vendor trip) still runs, so a bot knocked off its spot returns to it. Summon, commands, and the Tofu job actions still move it.
 * Random bots and selfbots keep stock stay and follow. No playerbots file is edited: the strategy contexts are added to the ten class registries on the first world tick ("stay" replaces the stock creator).
 */

#include "Config.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "PathGenerator.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"

#include "Action.h"
#include "Event.h"
#include "GenericSpellActions.h"
#include "MovementActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ReachTargetActions.h"
#include "StayStrategy.h"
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

#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace
{
    // ---------------------------------------------------------------- names and numbers

    std::string const STAY_NAME = "stay"; // stock name
    std::string const HOLD_NAME = "hold ground";
    std::string const REACH_NAME = "tofu follow reach";
    std::string const REACH_ENTRY = "+tofu follow reach";

    std::string const M_FULL_STAY = "tofu full stay";
    std::string const M_HOLD = "tofu hold ground";
    std::string const M_REACH = "tofu follow reach";

    std::string const T_HOLD_RETURN = "tofu hold ground return";
    std::string const A_HOLD_RETURN = "tofu hold ground return";
    std::string const T_REACH = "tofu follow reach";
    std::string const A_REACH_STOP = "tofu follow reach stop";

    std::string const SUMMON = "summon";       // stock Summon to Me (a MovementAction)
    std::string const FOLLOW_ACTION = "follow"; // stock: walks the bot to its formation spot

    std::set<std::string> const MOVEMENT_SPELLS = { "charge", "intercept", "intervene", "feral charge - bear", "feral charge - cat", "shadowstep", "blink", "disengage" };
    std::set<std::string> const FLEE = { "flee", "flee with pet", "runaway" };
    // Stock and Tofu movement the bot starts on its own (action names read in playerbots fork tofu 7a13c78 and this module). Many other stock actions are MovementActions too (attacks, loot, area triggers, corpse runs), so only these are stopped.
    std::set<std::string> const AI_MOVES = { "flee", "flee with pet", "runaway", "avoid aoe", "combat formation move", "rear flank", "set behind", "move out of enemy contact", "move out of collision", "move random", "move to loot", "move to rpg target", "move to travel target", "travel", "wait for attack keep safe distance", "move from group", "return to pull position", "follow", "tofu dailies reach spread", "tofu gathering pull" };

    std::string const UNREACHABLE_TEXT = "I can't reach you from here, so I'm staying put. Summon me or come back.";

    constexpr float LEASH = 10.0f;              // Hold Ground: yards from the spot (Chris, 2026-12-19)
    constexpr float LEASH_SLACK = 3.0f;         // Hold Ground: in combat it walks back, and stops its own moves, only past LEASH + this (no back and forth at the line)
    constexpr float HOME_MARGIN = 2.0f;         // Hold Ground: out of combat it walks back when farther than this
    constexpr float RESPOT_DISTANCE = 60.0f;    // Hold Ground: farther than this from the spot (a teleport) takes the spot again
    constexpr uint32 SPOT_STALE_MS = 3000;      // Hold Ground: a spot not seen for this long (the strategy was off) is taken again
    constexpr uint32 HOLD_CHECK_MS = 500;
    constexpr uint32 REACH_CHECK_MS = 2000;
    constexpr float REACH_MIN_DISTANCE = 15.0f; // closer than this the master counts as reachable
    constexpr float PATH_END_MARGIN = 10.0f;    // an incomplete path ending farther than this from the master,
    constexpr float PATH_PROGRESS = 5.0f;       // and not at least this much closer to him than the bot is, is no path
    constexpr uint32 REACH_FAILS_NEEDED = 2;

    bool enable = false;

    void LoadSettings()
    {
        enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Stances.Enable", false);
    }

    bool IsOwnMovementBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!enable || !bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    float ReachFor(PlayerbotAI* botAI, std::string const& name)
    {
        if (name == "reach melee")
            return sPlayerbotAIConfig.MeleeDistance;
        if (name == "reach party member to heal")
            return botAI->GetRange("heal");
        return botAI->GetRange("spell");
    }

    // ---------------------------------------------------------------- Hold Ground spot

    struct Spot
    {
        uint32 mapId = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        uint32 seenMs = 0;
    };

    std::mutex spotLock;
    std::unordered_map<ObjectGuid, Spot> spots; // by bot

    // The bot's Hold Ground spot, taken now when it has none, the old one is stale, or the bot was teleported away from it.
    Spot CurrentSpot(Player* bot)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(spotLock);
        Spot& spot = spots[bot->GetGUID()];
        bool const retake = !spot.seenMs || getMSTimeDiff(spot.seenMs, now) > SPOT_STALE_MS || spot.mapId != bot->GetMapId() || bot->GetExactDist(spot.x, spot.y, spot.z) > RESPOT_DISTANCE;
        if (retake)
        {
            spot.mapId = bot->GetMapId();
            spot.x = bot->GetPositionX();
            spot.y = bot->GetPositionY();
            spot.z = bot->GetPositionZ();
        }
        spot.seenMs = now;
        return spot;
    }

    float DistanceFromSpot(WorldObject const* unit, Spot const& spot) { return unit->GetExactDist(spot.x, spot.y, spot.z); }

    // Hold Ground applies: an own bot with the strategy and without "follow" (the stock "follow" whisper adds follow and leaves hold ground on).
    bool HoldsGround(Player* bot, PlayerbotAI* botAI) { return IsOwnMovementBot(bot, botAI) && !botAI->HasStrategy(FOLLOW_ACTION, BOT_STATE_NON_COMBAT); }

    bool CanWalkNow(Player* bot)
    {
        return bot->IsAlive() && bot->IsInWorld() && !bot->IsInFlight() && !bot->GetVehicle() && !bot->GetTransport() && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL) && !bot->HasUnitState(UNIT_STATE_ROOT);
    }

    class TofuHoldReturnTrigger : public Trigger
    {
    public:
        TofuHoldReturnTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_HOLD_RETURN, HOLD_CHECK_MS) {}

        bool IsActive() override
        {
            if (!HoldsGround(bot, botAI) || !CanWalkNow(bot))
                return false;
            Spot const spot = CurrentSpot(bot);
            float const away = DistanceFromSpot(bot, spot);
            return bot->IsInCombat() ? away > LEASH + LEASH_SLACK : away > HOME_MARGIN;
        }
    };

    class TofuHoldReturnAction : public MovementAction
    {
    public:
        TofuHoldReturnAction(PlayerbotAI* botAI) : MovementAction(botAI, A_HOLD_RETURN) {}

        bool Execute(Event /*event*/) override
        {
            if (!HoldsGround(bot, botAI) || !CanWalkNow(bot))
                return false;
            Spot const spot = CurrentSpot(bot);
            if (spot.mapId != bot->GetMapId())
                return false;
            return MoveTo(spot.mapId, spot.x, spot.y, spot.z);
        }
    };

    class TofuHoldMultiplier : public Multiplier
    {
    public:
        TofuHoldMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_HOLD) {}

        float GetValue(Action* action) override
        {
            if (!action || !HoldsGround(bot, botAI))
                return 1.0f;
            std::string const name = action->getName();
            if (FLEE.count(name) || name == FOLLOW_ACTION)
                return 0.0f;
            if (name == SUMMON || name == A_HOLD_RETURN)
                return 1.0f;

            Spot const spot = CurrentSpot(bot);
            if (ReachTargetAction* reach = dynamic_cast<ReachTargetAction*>(action))
            {
                Unit* target = reach->GetTarget();
                if (target && (target->GetMapId() != spot.mapId || DistanceFromSpot(target, spot) > LEASH + ReachFor(botAI, name)))
                    return 0.0f;
                return 1.0f;
            }
            if (MOVEMENT_SPELLS.count(name))
            {
                Unit* target = action->GetTarget();
                if (target && (target->GetMapId() != spot.mapId || DistanceFromSpot(target, spot) > LEASH))
                    return 0.0f;
                return 1.0f;
            }
            if (AI_MOVES.count(name) && DistanceFromSpot(bot, spot) > LEASH + LEASH_SLACK)
                return 0.0f;
            return 1.0f;
        }
    };

    class TofuHoldGroundStrategy : public Strategy
    {
    public:
        TofuHoldGroundStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return HOLD_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // above stock reach melee and reach spell (ACTION_HIGH + 1), loot, and follow
            triggers.push_back(new TriggerNode(T_HOLD_RETURN, { NextAction(A_HOLD_RETURN, ACTION_MOVE + 8.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuHoldMultiplier(botAI)); }
    };

    // ---------------------------------------------------------------- Full Stay

    class TofuFullStayMultiplier : public Multiplier
    {
    public:
        TofuFullStayMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_FULL_STAY) {}

        float GetValue(Action* action) override
        {
            if (!action || !IsOwnMovementBot(bot, botAI))
                return 1.0f;
            std::string const name = action->getName();
            if (AI_MOVES.count(name) || MOVEMENT_SPELLS.count(name) || name == A_HOLD_RETURN)
                return 0.0f;
            if (dynamic_cast<ReachTargetAction*>(action))
                return 0.0f;
            return 1.0f;
        }
    };

    class TofuFullStayStrategy : public StayStrategy
    {
    public:
        TofuFullStayStrategy(PlayerbotAI* botAI) : StayStrategy(botAI) {}

        std::string const getName() override { return STAY_NAME; }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            StayStrategy::InitMultipliers(multipliers);
            multipliers.push_back(new TofuFullStayMultiplier(botAI));
        }
    };

    // ---------------------------------------------------------------- Follow reach check

    struct ReachState
    {
        uint32 fails = 0;
        bool unreachable = false;
        bool told = false;
    };

    std::mutex reachLock;
    std::unordered_map<ObjectGuid, ReachState> reachStates; // by bot

    bool Unreachable(Player* bot)
    {
        std::lock_guard<std::mutex> guard(reachLock);
        auto it = reachStates.find(bot->GetGUID());
        return it != reachStates.end() && it->second.unreachable;
    }

    // Whether the check applies now; when it does not, the state is cleared.
    bool ReachCheckApplies(Player* bot, PlayerbotAI* botAI, Player* master)
    {
        return IsOwnMovementBot(bot, botAI) && master && bot->IsAlive() && bot->IsInWorld() && !bot->IsInCombat() && botAI->HasStrategy(FOLLOW_ACTION, BOT_STATE_NON_COMBAT) && !botAI->HasStrategy(STAY_NAME, BOT_STATE_NON_COMBAT) && !bot->IsInFlight() && !bot->GetTransport() && !bot->GetVehicle();
    }

    // True when there is no way to walk to the master now; false when he is reachable or the check cannot tell.
    bool NoWayTo(Player* bot, Player* master)
    {
        if (!master->IsInWorld() || master->IsBeingTeleported() || bot->IsBeingTeleported())
            return false;
        if (master->GetMapId() != bot->GetMapId() || master->GetInstanceId() != bot->GetInstanceId())
            return true;
        if (master->IsInFlight() || master->GetTransport() || master->GetVehicle() || master->IsFlying() || bot->CanFly())
            return false;
        if (bot->GetExactDist(master) <= REACH_MIN_DISTANCE)
            return false;
        PathGenerator path(bot);
        path.CalculatePath(master->GetPositionX(), master->GetPositionY(), master->GetPositionZ(), false);
        PathType const type = path.GetPathType();
        if (type & PATHFIND_NOPATH)
            return true;
        if (type & PATHFIND_INCOMPLETE)
        {
            // A long path is cut at the path finder's length cap and still ends much closer to him; a blocked one ends where the bot can get no closer.
            G3D::Vector3 const& end = path.GetActualEndPosition();
            float const endToMaster = master->GetExactDist(end.x, end.y, end.z);
            return endToMaster > PATH_END_MARGIN && endToMaster > bot->GetExactDist(master) - PATH_PROGRESS;
        }
        return false;
    }

    class TofuFollowReachTrigger : public Trigger
    {
    public:
        TofuFollowReachTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_REACH, REACH_CHECK_MS) {}

        // Updates the state; active once, when the bot has just become unreachable.
        bool IsActive() override
        {
            if (!bot)
                return false;
            Player* master = botAI->GetMaster();
            bool const applies = ReachCheckApplies(bot, botAI, master);
            bool const noWay = applies && NoWayTo(bot, master);
            std::lock_guard<std::mutex> guard(reachLock);
            ReachState& state = reachStates[bot->GetGUID()];
            if (!noWay)
            {
                state.fails = 0;
                state.unreachable = false;
                if (applies)
                    state.told = false;
                return false;
            }
            if (state.unreachable)
                return false;
            if (++state.fails < REACH_FAILS_NEEDED)
                return false;
            state.unreachable = true;
            return true;
        }
    };

    class TofuFollowReachStopAction : public Action
    {
    public:
        TofuFollowReachStopAction(PlayerbotAI* botAI) : Action(botAI, A_REACH_STOP) {}

        bool Execute(Event /*event*/) override
        {
            if (!bot)
                return false;
            bot->StopMoving();
            bot->GetMotionMaster()->Clear();
            bot->GetMotionMaster()->MoveIdle();
            bool tell = false;
            {
                std::lock_guard<std::mutex> guard(reachLock);
                ReachState& state = reachStates[bot->GetGUID()];
                tell = !state.told;
                state.told = true;
            }
            if (tell)
                botAI->TellMaster(UNREACHABLE_TEXT);
            return true;
        }
    };

    class TofuFollowReachMultiplier : public Multiplier
    {
    public:
        TofuFollowReachMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_REACH) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot || action->getName() != FOLLOW_ACTION)
                return 1.0f;
            return Unreachable(bot) ? 0.0f : 1.0f;
        }
    };

    class TofuFollowReachStrategy : public Strategy
    {
    public:
        TofuFollowReachStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return REACH_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // above stock follow (ACTION_IDLE + 1 to ACTION_MOVE)
            triggers.push_back(new TriggerNode(T_REACH, { NextAction(A_REACH_STOP, ACTION_MOVE + 9.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuFollowReachMultiplier(botAI)); }
    };

    // ---------------------------------------------------------------- registration

    class TofuMovementStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuMovementStrategyContext()
        {
            creators[STAY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuFullStayStrategy(botAI); };
            creators[HOLD_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuHoldGroundStrategy(botAI); };
            creators[REACH_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuFollowReachStrategy(botAI); };
        }
    };

    class TofuMovementTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuMovementTriggerContext()
        {
            creators[T_HOLD_RETURN] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuHoldReturnTrigger(botAI); };
            creators[T_REACH] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFollowReachTrigger(botAI); };
        }
    };

    class TofuMovementActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuMovementActionContext()
        {
            creators[A_HOLD_RETURN] = [](PlayerbotAI* botAI) -> Action* { return new TofuHoldReturnAction(botAI); };
            creators[A_REACH_STOP] = [](PlayerbotAI* botAI) -> Action* { return new TofuFollowReachStopAction(botAI); };
        }
    };

    void AppendStrategy(std::string& list)
    {
        if (list.find(REACH_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += REACH_ENTRY;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuMovementStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuMovementTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuMovementActionContext());
    }
}

class TofuBotStances_WorldScript : public WorldScript
{
public:
    TofuBotStances_WorldScript() : WorldScript("TofuBotStances_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool reload) override
    {
        if (!reload)
            LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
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
            LOG_INFO("module", "TofuBotsAdjustments: movement modes for own bots enabled (Follow with a reach check every {} s, Hold Ground with a {:.0f}-yard leash, Full Stay; random bots keep stock stay).", REACH_CHECK_MS / IN_MILLISECONDS, LEASH);
        }
        if (enable)
            AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

void AddSC_tofubots_stances()
{
    new TofuBotStances_WorldScript();
}
