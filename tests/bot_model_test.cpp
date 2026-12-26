/*
 * Checks the behavior model (src/BotModel.h) and the command table (src/BotCommandTable.h) outside the server.
 * Build and run: g++ -std=c++20 -Wall -Wextra -Isrc tests/bot_model_test.cpp -o /tmp/bot_model_test && /tmp/bot_model_test
 * With a file of chat lines as its argument (for example every line TofuBot sends) it prints the kind of each and fails on one the table does not know.
 */

#include "BotCommandTable.h"

#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

using namespace TofuBots::Model;

namespace
{
    int checks = 0;
    int wrong = 0;

    void Expect(bool ok, std::string const& what)
    {
        ++checks;
        if (ok)
            return;
        ++wrong;
        std::cout << "WRONG: " << what << "\n";
    }

    std::vector<Stance> const STANCES = { Stance::Passive, Stance::Pacifist, Stance::Reactive, Stance::Defensive, Stance::Aggressive, Stance::Belligerent, Stance::Driven };

    char const* KindName(Kind kind)
    {
        switch (kind)
        {
            case Kind::SetStance: return "Setting: Stance";
            case Kind::SetAnchor: return "Setting: Anchor";
            case Kind::SetMount: return "Setting: Mount";
            case Kind::SetOther: return "Setting";
            case Kind::Attack: return "Order: Combat";
            case Kind::TaskOrder: return "Order: task";
            case Kind::OneAction: return "Order: one action";
            case Kind::PickOne: return "Order: one bot";
            case Kind::WhileDead: return "Order: while dead";
            case Kind::End: return "Control: ends";
            case Kind::Control: return "Control";
        }
        return "?";
    }

    State In(Behavior behavior, Stance stance, bool ordered = false)
    {
        State state;
        state.behavior = behavior;
        state.stance = stance;
        state.ordered = ordered;
        if (behavior == Behavior::Specialized)
        {
            state.task = Task::Fishing;
            state.taskName = "Fishing";
        }
        return state;
    }

    Command Line(std::string const& line)
    {
        std::optional<Command> const command = Classify(line);
        Expect(command.has_value(), "the table knows '" + line + "'");
        return command.value_or(Command());
    }

    // Every state against every set of facts: what must hold whatever happens.
    void TestInvariants()
    {
        for (Stance const stance : STANCES)
            for (Behavior const behavior : { Behavior::Default, Behavior::Specialized, Behavior::Combat, Behavior::Dead })
                for (int ordered = 0; ordered < (behavior == Behavior::Combat ? 2 : 1); ++ordered)
                    for (int bits = 0; bits < 1024; ++bits)
                    {
                        Facts facts;
                        facts.alive = bits & 1;
                        facts.mayFight = bits & 2;
                        facts.healer = bits & 4;
                        facts.provoked = bits & 8;
                        facts.groupAttacked = bits & 16;
                        facts.hostileInRange = bits & 32;
                        facts.neutralInRange = bits & 64;
                        facts.orderTargetUp = bits & 128;
                        facts.taskRunning = bits & 256;
                        facts.questInRange = bits & 512;
                        State state = In(behavior, stance, ordered);
                        std::optional<Change> const change = Look(state, facts);
                        std::string const where = std::string(Name(behavior)) + " on " + Name(stance) + ", facts " + std::to_string(bits);

                        Expect((state.behavior == Behavior::Dead) == !facts.alive, where + ": dead exactly when not alive");
                        Expect(change.has_value() == (state.behavior != behavior), where + ": a change is a change");
                        Expect(state.stance == stance, where + ": the world never changes the stance");
                        Expect((state.behavior == Behavior::Specialized) == (state.task != Task::None), where + ": a task only while Specialized");
                        if (change)
                            Expect(!state.ordered, where + ": nothing is remembered");
                        if (change && state.behavior == Behavior::Combat)
                        {
                            Expect(facts.mayFight, where + ": no fight from a seat that cannot");
                            Expect(stance != Stance::Passive, where + ": Passive starts nothing");
                            Expect(stance != Stance::Pacifist || facts.healer, where + ": only a healer on Pacifist");
                            Expect(stance != Stance::Reactive || facts.provoked, where + ": Reactive only in a fight of its own");
                            if (behavior == Behavior::Specialized)
                                Expect(facts.provoked || facts.groupAttacked, where + ": only an attack ends a task");
                        }
                        if (behavior == Behavior::Combat && ordered && facts.alive && facts.mayFight)
                            Expect((state.behavior == Behavior::Combat) == facts.orderTargetUp, where + ": an order lasts as long as its target");
                    }
    }

    void TestStories()
    {
        // Fishing, attacked on Defensive: fights, then Default, and never back to fishing.
        State state;
        Facts quiet;
        Obeyed obeyed = Obey(state, Line("fish"), quiet);
        Expect(state.behavior == Behavior::Specialized && state.task == Task::Fishing && obeyed.change.has_value(), "fish starts fishing");
        Facts fishing = quiet;
        fishing.taskRunning = true;
        Expect(!Look(state, fishing), "it keeps fishing");
        Facts hit = fishing;
        hit.provoked = hit.groupAttacked = true;
        std::optional<Change> change = Look(state, hit);
        Expect(change && change->to == Behavior::Combat && change->endedTask == "Fishing" && change->interrupted && change->cause == Cause::Attacked, "an attack interrupts fishing");
        change = Look(state, quiet);
        Expect(change && change->to == Behavior::Default && change->endedTask.empty() && change->cause == Cause::FightOver, "after the fight: Default");
        Expect(!Look(state, quiet) && state.behavior == Behavior::Default, "and it stays there");

        // Done and interrupted read differently.
        state = In(Behavior::Specialized, Stance::Defensive);
        change = Look(state, quiet);
        Expect(change && change->to == Behavior::Default && change->endedTask == "Fishing" && !change->interrupted, "a task that ends is done");
        state = In(Behavior::Specialized, Stance::Defensive);
        change = Obey(state, Line("follow"), fishing).change;
        Expect(change && change->to == Behavior::Default && change->interrupted && change->cause == Cause::Movement, "Follow interrupts a task");
        state = In(Behavior::Specialized, Stance::Defensive);
        change = Obey(state, Line("stop"), fishing).change;
        Expect(change && change->interrupted && change->cause == Cause::Command, "Stop is told apart from a movement command");
        state = In(Behavior::Specialized, Stance::Defensive);
        change = Look(state, [] { Facts dead; dead.alive = false; return dead; }());
        Expect(change && change->to == Behavior::Dead && change->interrupted && change->cause == Cause::Died, "dying interrupts a task");
        state = In(Behavior::Default, Stance::Defensive);
        Expect(!Obey(state, Line("follow"), quiet).change, "Follow on a bot at rest changes no behavior");

        // Summon moves the bot and ends nothing (Chris, 2026-12-24).
        Obey(state, Line("fish"), quiet);
        Expect(!Obey(state, Line("summon"), fishing).change && state.task == Task::Fishing, "Summon leaves a task alone");
        Obey(state, Line("attack"), quiet);
        Expect(!Obey(state, Line("summon"), quiet).change && state.behavior == Behavior::Combat && state.ordered, "Summon leaves an ordered fight alone");
        Obey(state, Line("follow"), quiet);
        Obey(state, Line("add all loot"), quiet);
        Expect(state.behavior == Behavior::Specialized && state.task == Task::Looting && state.taskName == "Looting", "Loot Nearby is a task");
        Obey(state, Line("follow"), quiet);

        // Passive while attacked: the task goes on.
        state = In(Behavior::Specialized, Stance::Passive);
        Expect(!Look(state, hit), "a Passive bot fishes on while attacked");
        // A Pacifist healer leaves its task for the group, another bot does not.
        state = In(Behavior::Specialized, Stance::Pacifist);
        Expect(!Look(state, hit), "a Pacifist bot that is no healer fishes on");
        hit.healer = true;
        Expect(Look(state, hit).has_value() && state.behavior == Behavior::Combat, "a Pacifist healer goes to help");

        // An attack order works on every stance and hands over to the stance afterwards.
        for (Stance const stance : STANCES)
        {
            state = In(Behavior::Default, stance);
            Expect(Obey(state, Line("attack"), quiet).change.has_value() && state.behavior == Behavior::Combat && state.ordered, std::string("attack works on ") + Name(stance));
            Facts up;
            up.orderTargetUp = true;
            Expect(!Look(state, up), "the ordered fight goes on");
            up.orderTargetUp = false;
            up.groupAttacked = true;
            Look(state, up);
            Expect(state.behavior == Behavior::Default, "the order is done");
            Look(state, up);
            Expect((state.behavior == Behavior::Combat) == (stance >= Stance::Defensive), std::string("what is left is up to ") + Name(stance));
        }

        // Reactive ignores the group's fight; Defensive joins it; Aggressive, Belligerent, and Driven also start, each on its own targets.
        Facts group;
        group.groupAttacked = true;
        Facts hostile;
        hostile.hostileInRange = true;
        Facts neutral;
        neutral.neutralInRange = true;
        Facts quest;
        quest.questInRange = true;
        for (Stance const stance : STANCES)
        {
            Expect(StanceAnswers(stance, group).has_value() == (stance >= Stance::Defensive), std::string("the group is attacked, ") + Name(stance));
            Expect(StanceAnswers(stance, hostile).has_value() == (stance == Stance::Aggressive || stance == Stance::Belligerent), std::string("a hostile mob, ") + Name(stance));
            Expect(StanceAnswers(stance, neutral).has_value() == (stance == Stance::Belligerent), std::string("a neutral mob, ") + Name(stance));
            Expect(StanceAnswers(stance, quest).has_value() == (stance == Stance::Driven), std::string("a quest mob, ") + Name(stance));
            Expect(StanceNamed(Tidy(Name(stance))) == stance, std::string("set stance finds ") + Name(stance));
        }

        // Quiet stances end a fight, ordered or not; the others do not.
        for (Stance const stance : STANCES)
        {
            state = In(Behavior::Combat, Stance::Defensive, true);
            Obey(state, Line(std::string("set stance ") + Name(stance)), group);
            Expect(state.stance == stance && (state.behavior == Behavior::Default) == (stance <= Stance::Pacifist), std::string("in a fight, set stance ") + Name(stance));
            state = In(Behavior::Specialized, Stance::Defensive);
            Obey(state, Line(std::string("set stance ") + Name(stance)), fishing);
            Expect(state.behavior == Behavior::Specialized, "a stance ends no task");
        }

        // One action: inside a fight the bot fights on, a task ends.
        state = In(Behavior::Combat, Stance::Passive, true);
        Expect(!Obey(state, Line("qitem"), group).change && state.ordered, "a quest item in a fight");
        state = In(Behavior::Specialized, Stance::Defensive);
        change = Obey(state, Line("qitem"), fishing).change;
        Expect(change && change->endedTask == "Fishing" && state.task == Task::QuestItem, "a quest item ends a task");

        // Round Up fights by itself: no attack ends it, a quiet stance, Follow, an attack order, and death do.
        Facts round;
        round.taskRunning = round.provoked = round.groupAttacked = true;
        state = State();
        Expect(Obey(state, Line("round up"), quiet).change.has_value() && state.task == Task::RoundUp && !Look(state, round), "a round-up goes on through its fight");
        Obey(state, Line("set stance aggressive"), round);
        Expect(state.task == Task::RoundUp, "a stance that fights leaves a round-up alone");
        change = Obey(state, Line("set stance pacifist"), round).change;
        Expect(change && change->to == Behavior::Default && change->interrupted && change->cause == Cause::QuietStance, "Pacifist ends a round-up");
        for (char const* line : { "follow", "attack", "fish", "stop" })
        {
            state = State();
            Obey(state, Line("round up"), quiet);
            change = Obey(state, Line(line), round).change;
            Expect(change && change->endedTask == "Rounding up" && change->interrupted && state.task != Task::RoundUp, std::string(line) + " ends a round-up");
        }

        // A run for a flag: no attack ends it, Follow, an attack order, and death do.
        Facts flag;
        flag.taskRunning = flag.taskInFight = flag.provoked = flag.groupAttacked = true;
        for (Behavior const from : { Behavior::Default, Behavior::Combat })
        {
            state = In(from, Stance::Defensive);
            Expect(Obey(state, Line("add all loot"), flag).change.has_value() && state.task == Task::Looting && !Look(state, flag), "a run for a flag goes on under attack");
        }
        for (char const* line : { "follow", "attack", "stop" })
        {
            state = In(Behavior::Default, Stance::Defensive);
            Obey(state, Line("add all loot"), flag);
            change = Obey(state, Line(line), flag).change;
            Expect(change && change->interrupted && state.task != Task::Looting, std::string(line) + " ends a run for a flag");
        }
        flag.taskInFight = false;
        state = In(Behavior::Default, Stance::Defensive);
        Obey(state, Line("add all loot"), flag);
        change = Look(state, flag);
        Expect(change && change->to == Behavior::Combat && change->endedTask == "Looting", "an attack ends ordinary looting");

        // One bot is picked: the others go on.
        state = In(Behavior::Specialized, Stance::Defensive);
        Expect(!Obey(state, Line("mark"), fishing).change && state.behavior == Behavior::Specialized, "mark disturbs nobody");

        // A seat that cannot fight.
        Facts seat;
        seat.mayFight = false;
        seat.groupAttacked = seat.provoked = true;
        state = In(Behavior::Default, Stance::Belligerent);
        Expect(Obey(state, Line("attack"), seat).refusal == Refusal::CannotFight && state.behavior == Behavior::Default, "attack is refused in such a seat");
        Expect(!Look(state, seat), "and the stance starts nothing");
        Expect(Obey(state, Line("vcast 1"), seat).change.has_value() && state.behavior == Behavior::Specialized, "a vehicle spell is a task");
        seat.taskRunning = false;
        change = Look(state, seat);
        Expect(change && change->to == Behavior::Default, "and then it follows again");

        // Reviving: a fight ends it, Follow too, and it is over when the dead are up.
        Facts reviving;
        reviving.taskRunning = true;
        state = In(Behavior::Default, Stance::Defensive);
        Expect(Obey(state, Line("revive party"), reviving).change.has_value() && state.task == Task::Reviving && !Look(state, reviving), "revive party holds the bot");
        reviving.groupAttacked = true;
        change = Look(state, reviving);
        Expect(change && change->to == Behavior::Combat && change->interrupted && change->endedTask == "Reviving", "a fight interrupts reviving");
        state = In(Behavior::Default, Stance::Passive);
        Obey(state, Line("revive party"), reviving);
        Expect(!Look(state, reviving), "on Passive it goes on");
        change = Obey(state, Line("nc +follow,-stay,-hold ground"), reviving).change;
        Expect(change && change->to == Behavior::Default && change->interrupted, "Follow ends reviving");

        // Dead: orders are refused, reviving leads to Default.
        Facts dead;
        dead.alive = false;
        state = In(Behavior::Specialized, Stance::Defensive);
        change = Look(state, dead);
        Expect(change && change->to == Behavior::Dead && change->interrupted, "death interrupts a task");
        Expect(Obey(state, Line("fish"), dead).refusal == Refusal::Dead && Obey(state, Line("attack"), dead).refusal == Refusal::Dead && Obey(state, Line("reclaim"), dead).refusal == Refusal::None, "orders to the dead");
        Expect(!Obey(state, Line("follow"), dead).change && state.behavior == Behavior::Dead, "Follow does not revive");
        change = Look(state, quiet);
        Expect(change && change->to == Behavior::Default && change->cause == Cause::Revived, "revived");
        Expect(Obey(state, Line("release"), quiet).refusal == Refusal::Alive, "release needs a dead bot");
    }

    void TestTable()
    {
        std::set<std::string> seen;
        for (Row const& row : COMMANDS)
        {
            std::string const text(row.text);
            Expect(Tidy(text) == text, "'" + text + "' is lower case without spaces at the ends");
            Expect(seen.insert(text + (row.rest == Rest::Needed ? " ..." : "")).second, "'" + text + "' is there once");
            bool const starts = row.kind == Kind::TaskOrder || row.kind == Kind::OneAction || row.kind == Kind::PickOne;
            Expect(starts == (row.task != Task::None), "'" + text + "' has a task exactly when it is an order for one");
            if (row.rest != Rest::Needed)
            {
                std::optional<Command> const command = Classify(text);
                Expect(command && command->kind == row.kind && command->name == row.name, "'" + text + "' is found by its own text");
            }
        }
        Expect(Line("fish train").taskName == "Training Fishing" && Line(" FISH ").taskName == "Fishing", "fish and fish train");
        Expect(Line("train jewelcrafting").task == Task::Training && Line("train jewelcrafting").taskName == "Training jewelcrafting", "train a profession");
        Expect(Line("train riding").task == Task::RideShop && Line("train stop").kind == Kind::End, "train riding and train stop");
        Expect(Line("Revive Party").task == Task::Reviving && !Classify("revive"), "revive party is a task, stock revive is not in the table");
        Expect(Line("eat").task == Task::Resting && Line("drink").task == Task::Resting && Line("eat").taskName == "Resting", "eat and drink are the Rest Up task");
        Expect(Line("stop").kind == Kind::End && Line("stop profession").kind == Kind::End, "stop ends what the bot does");
        Expect(Line("job dailies").kind == Kind::SetOther && Line("job").kind == Kind::Control, "job");
        Expect(Line("role tank").kind == Kind::SetOther && Line("role").kind == Kind::Control && Line("role all").kind == Kind::Control && Line("role all").name == "Check Group Roles", "role");
        Expect(Line("reception on").kind == Kind::SetOther && Line("Reception Off").kind == Kind::SetOther && !Classify("reception") && !Classify("reception maybe"), "reception");
        Expect(Line("selfcast 57623").kind == Kind::OneAction && Line("selfcast 57623").name == "Cast Spells" && !Classify("selfcast"), "selfcast");
        {
            // Rest Up runs until it is done, a fight ends it, and nothing brings it back.
            State state;
            Facts facts;
            facts.taskRunning = true;
            Expect(Obey(state, Line("eat"), facts).change.has_value() && !Look(state, facts), "resting goes on");
            facts.groupAttacked = true;
            std::optional<Change> const change = Look(state, facts);
            Expect(change && change->to == Behavior::Combat && change->endedTask == "Resting" && change->interrupted, "a fight interrupts Rest Up");
            facts = Facts();
            Expect(Look(state, facts).has_value() && state.behavior == Behavior::Default && state.task == Task::None, "after the fight: Default, not resting");
            Expect(Obey(state, Line("eat"), facts).change.has_value() && Obey(state, Line("follow"), facts).change.has_value() && state.behavior == Behavior::Default, "Follow ends Rest Up");
        }
        Expect(Line("vcast ?").kind == Kind::Control && Line("vcast 3").kind == Kind::TaskOrder, "vcast");
        Expect(Line("reset botAI").kind == Kind::End, "reset botAI");
        Expect(Line("nc +follow,-stay,-hold ground").anchor == Anchor::Follow && Line("nc +stay,-follow,-hold ground").anchor == Anchor::Stay && Line("nc +hold ground,-follow,-stay").anchor == Anchor::HoldGround, "the anchor buttons");
        Expect(Line("co -stay,-hold ground").kind == Kind::SetOther, "the second half of Follow presses nothing");
        Expect(Line("co +passive,-pacifist").stance == Stance::Passive && Line("co -passive,-pacifist").kind == Kind::SetStance && !Line("co -passive,-pacifist").stance, "the stance buttons");
        Expect(Line("co +threat").kind == Kind::SetOther, "another strategy");
        Expect(!Classify("set stance angry") && !Classify("set mount cow") && !Classify("hello there") && !Classify("fishing is fun") && !Classify("") && !Classify("   "), "no command");
    }

    void TestLines(char const* path)
    {
        std::ifstream file(path);
        Expect(static_cast<bool>(file), std::string("can read ") + path);
        std::string line;
        while (std::getline(file, line))
        {
            if (Tidy(line).empty())
                continue;
            std::optional<Command> const command = Classify(line);
            Expect(command.has_value(), "the table knows '" + line + "'");
            if (command)
                std::cout << line << "  ->  " << KindName(command->kind) << ", " << command->name << "\n";
        }
    }
}

int main(int argc, char** argv)
{
    TestInvariants();
    TestStories();
    TestTable();
    if (argc > 1)
        TestLines(argv[1]);
    std::cout << checks << " checks, " << wrong << " wrong\n";
    return wrong ? 1 : 0;
}
