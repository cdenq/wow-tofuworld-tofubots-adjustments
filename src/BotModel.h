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

    // What the world may start (Chris, 2026-12-24). The same on every job, against creatures, players, and random bots alike. From Defensive on, each answers everything Defensive answers; from Aggressive on, each also picks targets of its own (PicksItself).
    enum class Stance
    {
        Passive,    // nothing starts a fight
        Pacifist,   // a healer heals a fighting group; no attacks
        Reactive,   // the bot itself or its pet attacks, or is hit or cast on
        Defensive,  // the same for the bot or a group member near it
        Aggressive, // also a hostile target in range
        Belligerent, // also a neutral or unfriendly one
        Driven,     // also a creature needed for an unfinished quest, hostile or not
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
        RoundUp,    // round up: pulls a pack and fights it, over and over; fights by itself
        Reviving,   // revive party
        Errand,     // sell and restock, deposit guild bank
        Resting,    // eat, drink, and the automatic Rest Up
        Looting,    // add all loot, and the automatic Loot Nearby
        GuildWork,  // disenchant, prospect, mill, combine, pick locks, open containers
        Mail,       // collect mail
        Moment,     // done in one go or too short to follow: leave vehicle, a vehicle spell, rebuff
        Count,
    };

    // What the bot sees at one check.
    struct Facts
    {
        bool alive = true;
        bool mayFight = true;         // false in a vehicle seat that does not let its rider fight
        bool healer = false;
        bool provoked = false;        // an enemy the bot itself or its pet attacked, or was hit or cast on by, is still there
        bool groupAttacked = false;   // the same for the bot or a group member within the stance range (in a fight: the wider fight range, and an enemy that only has one of them as a threat counts too)
        bool hostileInRange = false;  // only looked up on Aggressive and Belligerent
        bool neutralInRange = false;  // only looked up on Belligerent
        bool questInRange = false;    // only looked up on Driven
        bool orderTargetUp = false;   // the target of the attack order can still be fought
        bool taskRunning = false;     // the current task holds the bot, or has not had time to begin
        bool taskInFight = false;     // it goes on although the bot is attacked: a run for a battleground flag
    };

    struct State
    {
        Behavior behavior = Behavior::Default;
        Stance stance = Stance::Defensive;
        Anchor anchor = Anchor::Follow;
        Task task = Task::None;       // while Specialized
        std::string taskName;         // for the reports: "Fishing"
        bool ordered = false;         // while in Combat: on the master's attack order
        bool ignoring = false;        // Reception is off: no line of the master reaches the model (TofuReception.h in the playerbots fork), and the bot is not held to his side; the stance and the anchor go on as they are
    };

    enum class Cause
    {
        Died,
        Revived,
        Attacked,       // Reactive
        GroupAttacked,  // Pacifist healer, Defensive, and up
        SawHostile,
        SawNeutral,
        SawQuest,       // Driven
        FightOver,
        OrderDone,      // the ordered target is dead or gone
        CannotFight,    // took a seat that does not let it fight
        TaskEnded,      // done, or it gave up
        AttackOrder,
        TaskOrder,
        Movement,       // Follow, Stay, Guard
        Command,        // Stop, a reset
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

    // Stances that start fights with targets of their own.
    inline bool PicksItself(Stance stance) { return stance >= Stance::Aggressive; }

    // Tasks that are a fight of their own: no attack ends them, and the controller picks no targets meanwhile.
    inline bool FightsItself(Task task) { return task == Task::RoundUp; }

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
            case Stance::Belligerent:
            case Stance::Driven:
                break;
        }
        if (facts.provoked)
            return Cause::Attacked;
        if (facts.groupAttacked)
            return Cause::GroupAttacked;
        if ((stance == Stance::Aggressive || stance == Stance::Belligerent) && facts.hostileInRange)
            return Cause::SawHostile;
        if (stance == Stance::Belligerent && facts.neutralInRange)
            return Cause::SawNeutral;
        if (stance == Stance::Driven && facts.questInRange)
            return Cause::SawQuest;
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
                if (answer && (*answer == Cause::Attacked || *answer == Cause::GroupAttacked) && !FightsItself(state.task) && !facts.taskInFight)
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
        // Settings: never refused. With Reception off no command gets this far, settings and Stop included (Chris, 2026-12-26).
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
                if (command.stance && *command.stance <= Stance::Pacifist && (state.behavior == Behavior::Combat || FightsItself(state.task)))
                    return { toDefault(Cause::QuietStance), Refusal::None };
                return {};
            case Kind::SetAnchor:
                if (command.anchor)
                    state.anchor = *command.anchor;
                return { toDefault(Cause::Movement), Refusal::None };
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
            case Stance::Belligerent: return "Belligerent";
            case Stance::Driven: return "Driven";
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
            case Cause::Attacked: return "is in a fight";
            case Cause::GroupAttacked: return "the group is in a fight";
            case Cause::SawHostile: return "saw a hostile target";
            case Cause::SawNeutral: return "saw a neutral target";
            case Cause::SawQuest: return "saw a quest mob";
            case Cause::FightOver: return "nothing left to fight";
            case Cause::OrderDone: return "the ordered target is dead or gone";
            case Cause::CannotFight: return "its seat does not let it fight";
            case Cause::TaskEnded: return "the task ended";
            case Cause::AttackOrder: return "attack order";
            case Cause::TaskOrder: return "order";
            case Cause::Movement: return "movement command";
            case Cause::Command: return "command";
            case Cause::QuietStance: return "a quiet stance was set";
        }
        return "?";
    }
}

#endif
