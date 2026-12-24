/*
 * mod-tofubots-adjustments (Tofu Worldview): the behavior model (Chris, 2026-12-22): the rules for which behavior a player's bot is in and what may change it. A bot is in exactly one behavior: Default, Specialized (one task), Combat, or Dead. Stance decides what the world may start, the master's commands what he starts; whatever ends goes to Default, and nothing is remembered.
 *
 * BotController.cpp reads the world into Facts and the master's lines into Commands (BotCommandTable.h), asks here, and acts on the answer. No feature decides on its own when a fight or a command ends it.
 *
 * No game headers, so every rule can be tested outside the server (tests/bot_model_test.cpp).
 */

#ifndef TOFUBOTS_MODEL_H
#define TOFUBOTS_MODEL_H

#include <optional>
#include <string>
#include <utility>

namespace TofuBots::Model
{
    enum class Behavior
    {
        Default,     // at its anchor: follow or hold, loot, buff, heal, cure; never eats (Task::Resting)
        Specialized, // one task the master ordered
        Combat,
        Dead,
    };

    // From quietest to most violent: a later stance answers everything an earlier one answers, except that Pacifist only heals.
    enum class Stance
    {
        Passive,    // nothing starts a fight
        Pacifist,   // a healer heals a fighting group; no attacks
        Reactive,   // an enemy hurt, stunned, rooted, or cursed the bot itself or its pet
        Defensive,  // an enemy attacks the bot or a group member near it
        Aggressive, // also a hostile target in range
        Furious,    // also a neutral or unfriendly one
    };

    enum class Anchor
    {
        Follow,
        HoldGround,
        Stay,
    };

    enum class Mount
    {
        Auto,
        Ground,
        Flying,
        Form,
        Foot,
    };

    // The tasks a bot can be on. Several commands can share one (fish and fish train).
    enum class Task
    {
        None,
        Training,   // train <profession>
        Fishing,    // fish, fish train
        Gathering,  // harvest
        RideShop,   // train riding, buy mount
        Tools,      // buy tools
        QuestGiver, // qnpc
        Ride,       // ride
        QuestItem,  // qitem
        Mark,
        Tag,
        Reviving,   // revive party
        Errand,     // sell and restock, deposit guild bank
        Resting,    // eat, drink, and the automatic Rest Up
        Looting,    // add all loot, and the automatic Loot Nearby
        Moment,     // done in one go or too short to follow: leave vehicle, a vehicle spell, rebuff
        Count,
    };

    // What the bot sees at one check.
    struct Facts
    {
        bool alive = true;
        bool mayFight = true;         // false in a vehicle seat that does not let its rider fight
        bool healer = false;
        bool provoked = false;        // an enemy that hurt, stunned, rooted, or cursed the bot itself or its pet is still there
        bool groupAttacked = false;   // an enemy attacks the bot, or a group member or his pet, within the stance range (in a fight: the wider fight range)
        bool hostileInRange = false;  // only looked up on Aggressive and Furious
        bool neutralInRange = false;  // only looked up on Furious
        bool orderTargetUp = false;   // the target of the attack order can still be fought
        bool taskRunning = false;     // the current task holds the bot, or has not had time to begin
    };

    struct State
    {
        Behavior behavior = Behavior::Default;
        Stance stance = Stance::Defensive;
        Anchor anchor = Anchor::Follow;
        Task task = Task::None;       // while Specialized
        std::string taskName;         // for the reports: "Fishing"
        bool ordered = false;         // while in Combat: on the master's attack order
    };

    enum class Cause
    {
        Died,
        Revived,
        Attacked,       // Reactive
        GroupAttacked,  // Pacifist healer, Defensive, and up
        SawHostile,
        SawNeutral,
        FightOver,
        OrderDone,      // the ordered target is dead or gone
        CannotFight,    // took a seat that does not let it fight
        TaskEnded,      // done, or it gave up
        AttackOrder,
        TaskOrder,
        Command,        // Follow, Stay, Guard, Stop, a reset
        QuietStance,    // Passive or Pacifist set during a fight
    };

    struct Change
    {
        Behavior from = Behavior::Default;
        Behavior to = Behavior::Default;
        Cause cause = Cause::Command;
        std::string endedTask;    // the task this ended, empty for none
        bool interrupted = false; // it was cut short, not done
    };

    // Why the world may start (or keep up) a fight on this stance, if it may.
    inline std::optional<Cause> StanceAnswers(Stance stance, Facts const& facts)
    {
        if (!facts.mayFight)
            return std::nullopt;
        switch (stance)
        {
            case Stance::Passive:
                return std::nullopt;
            case Stance::Pacifist:
                return facts.healer && facts.groupAttacked ? std::optional<Cause>(Cause::GroupAttacked) : std::nullopt;
            case Stance::Reactive:
                return facts.provoked ? std::optional<Cause>(Cause::Attacked) : std::nullopt;
            case Stance::Defensive:
            case Stance::Aggressive:
            case Stance::Furious:
                break;
        }
        if (facts.provoked)
            return Cause::Attacked;
        if (facts.groupAttacked)
            return Cause::GroupAttacked;
        if (stance >= Stance::Aggressive && facts.hostileInRange)
            return Cause::SawHostile;
        if (stance == Stance::Furious && facts.neutralInRange)
            return Cause::SawNeutral;
        return std::nullopt;
    }

    // Moves the bot to another behavior and forgets everything about the one it leaves.
    inline Change MoveTo(State& state, Behavior to, Cause cause, bool interrupted)
    {
        Change change;
        change.from = state.behavior;
        change.to = to;
        change.cause = cause;
        change.endedTask = std::exchange(state.taskName, std::string());
        change.interrupted = interrupted && !change.endedTask.empty();
        state.behavior = to;
        state.task = Task::None;
        state.ordered = false;
        return change;
    }

    // One look at the world: the change it causes, if any.
    inline std::optional<Change> Look(State& state, Facts const& facts)
    {
        if (!facts.alive)
            return state.behavior == Behavior::Dead ? std::nullopt : std::optional<Change>(MoveTo(state, Behavior::Dead, Cause::Died, true));

        std::optional<Cause> const answer = StanceAnswers(state.stance, facts);
        switch (state.behavior)
        {
            case Behavior::Dead:
                return MoveTo(state, Behavior::Default, Cause::Revived, false);
            case Behavior::Combat:
                if (!facts.mayFight)
                    return MoveTo(state, Behavior::Default, Cause::CannotFight, false);
                if (state.ordered)
                    return facts.orderTargetUp ? std::nullopt : std::optional<Change>(MoveTo(state, Behavior::Default, Cause::OrderDone, false));
                return answer ? std::nullopt : std::optional<Change>(MoveTo(state, Behavior::Default, Cause::FightOver, false));
            case Behavior::Specialized:
                // Only an attack ends a task; a mob that is merely there does not.
                if (answer && *answer != Cause::SawHostile && *answer != Cause::SawNeutral)
                    return MoveTo(state, Behavior::Combat, *answer, true);
                return facts.taskRunning ? std::nullopt : std::optional<Change>(MoveTo(state, Behavior::Default, Cause::TaskEnded, false));
            case Behavior::Default:
                return answer ? std::optional<Change>(MoveTo(state, Behavior::Combat, *answer, false)) : std::nullopt;
        }
        return std::nullopt;
    }

    // ---------------------------------------------------------------- the master's commands

    enum class Kind
    {
        // Settings: never refused.
        SetStance,
        SetAnchor,     // also ends what the bot is doing, even when it is set already
        SetMount,
        SetOther,      // a formation, a job, a strategy: changes no behavior
        // Orders.
        Attack,
        TaskOrder,
        OneAction,     // one action inside the behavior the bot is in; it ends only a task
        PickOne,       // one bot of the group is chosen for it; the others are not disturbed
        WhileDead,     // release, reclaim
        // Controls.
        End,           // Stop, the resets: ends what the bot is doing
        Control,       // everything else the server does (Summon too: what the bot was doing goes on where it lands), and every report and window
    };

    struct Command
    {
        Kind kind = Kind::Control;
        std::string name;             // as on its button: "Fish"
        Task task = Task::None;       // TaskOrder, OneAction, PickOne
        std::string taskName;         // for the reports: "Fishing"
        std::optional<Stance> stance; // SetStance: when the line itself names it
        std::optional<Anchor> anchor;
        std::optional<Mount> mount;
    };

    enum class Refusal
    {
        None,
        CannotFight, // the seat it sits in
        Dead,
        Alive,       // an order for the dead
    };

    struct Obeyed
    {
        std::optional<Change> change;
        Refusal refusal = Refusal::None;
    };

    inline Obeyed Obey(State& state, Command const& command, Facts const& facts)
    {
        bool const dead = state.behavior == Behavior::Dead || !facts.alive;
        auto toDefault = [&](Cause cause) -> std::optional<Change>
        {
            if (dead || state.behavior == Behavior::Default)
                return std::nullopt;
            return MoveTo(state, Behavior::Default, cause, true);
        };

        switch (command.kind)
        {
            case Kind::SetStance:
                if (command.stance)
                    state.stance = *command.stance;
                if (command.stance && *command.stance <= Stance::Pacifist && state.behavior == Behavior::Combat)
                    return { toDefault(Cause::QuietStance), Refusal::None };
                return {};
            case Kind::SetAnchor:
                if (command.anchor)
                    state.anchor = *command.anchor;
                return { toDefault(Cause::Command), Refusal::None };
            case Kind::End:
                return { toDefault(Cause::Command), Refusal::None };
            case Kind::Attack:
            {
                if (dead)
                    return { std::nullopt, Refusal::Dead };
                if (!facts.mayFight)
                    return { std::nullopt, Refusal::CannotFight };
                Change const change = MoveTo(state, Behavior::Combat, Cause::AttackOrder, true);
                state.ordered = true;
                return { change, Refusal::None };
            }
            case Kind::OneAction:
                if (dead)
                    return { std::nullopt, Refusal::Dead };
                if (state.behavior == Behavior::Combat)
                    return {}; // it acts and fights on
                [[fallthrough]];
            case Kind::TaskOrder:
            {
                if (dead)
                    return { std::nullopt, Refusal::Dead };
                Change const change = MoveTo(state, Behavior::Specialized, Cause::TaskOrder, true);
                state.task = command.task;
                state.taskName = command.taskName;
                return { change, Refusal::None };
            }
            case Kind::WhileDead:
                return { std::nullopt, dead ? Refusal::None : Refusal::Alive };
            case Kind::PickOne:
            case Kind::SetMount:
            case Kind::SetOther:
            case Kind::Control:
                return {};
        }
        return {};
    }

    // ---------------------------------------------------------------- names

    inline char const* Name(Behavior behavior)
    {
        switch (behavior)
        {
            case Behavior::Default: return "Default";
            case Behavior::Specialized: return "Specialized";
            case Behavior::Combat: return "Combat";
            case Behavior::Dead: return "Dead";
        }
        return "?";
    }

    inline char const* Name(Stance stance)
    {
        switch (stance)
        {
            case Stance::Passive: return "Passive";
            case Stance::Pacifist: return "Pacifist";
            case Stance::Reactive: return "Reactive";
            case Stance::Defensive: return "Defensive";
            case Stance::Aggressive: return "Aggressive";
            case Stance::Furious: return "Furious";
        }
        return "?";
    }

    inline char const* Name(Anchor anchor)
    {
        switch (anchor)
        {
            case Anchor::Follow: return "Follow";
            case Anchor::HoldGround: return "Guard";
            case Anchor::Stay: return "Stay";
        }
        return "?";
    }

    inline char const* Name(Cause cause)
    {
        switch (cause)
        {
            case Cause::Died: return "died";
            case Cause::Revived: return "is alive again";
            case Cause::Attacked: return "was attacked";
            case Cause::GroupAttacked: return "the group was attacked";
            case Cause::SawHostile: return "saw a hostile target";
            case Cause::SawNeutral: return "saw a neutral target";
            case Cause::FightOver: return "nothing left to fight";
            case Cause::OrderDone: return "the ordered target is dead or gone";
            case Cause::CannotFight: return "its seat does not let it fight";
            case Cause::TaskEnded: return "the task ended";
            case Cause::AttackOrder: return "attack order";
            case Cause::TaskOrder: return "order";
            case Cause::Command: return "command";
            case Cause::QuietStance: return "a quiet stance was set";
        }
        return "?";
    }
}

#endif
