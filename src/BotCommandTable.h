/*
 * mod-tofubots-adjustments (Tofu Worldview): every command a master gives his bots by chat, as one row: what kind it is (BotModel.h, Kind) and which task it starts. This is the only list of commands the behavior model knows; what a command ends, what may refuse it, and where the bot goes afterwards follow from its kind.
 *
 * A new command: one row here, and for a task a running test registered with the controller (BotController.h). The row with the longest text that fits a line wins, so "fish train" comes before "fish" whatever their order here.
 *
 * No game headers (tests/bot_model_test.cpp).
 */

#ifndef TOFUBOTS_COMMAND_TABLE_H
#define TOFUBOTS_COMMAND_TABLE_H

#include "BotModel.h"

#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace TofuBots::Model
{
    // What may stand after the row's text.
    enum class Rest
    {
        Nothing, // the line is the text
        Any,     // the text alone, or with more after a space
        Needed,  // only with more after a space
    };

    struct Row
    {
        std::string_view text;
        Rest rest;
        Kind kind;
        std::string_view name;
        Task task = Task::None;
        std::string_view taskName = {}; // empty: the name
    };

    inline constexpr Row COMMANDS[] = {
        // Settings. "follow", "stay", and "co"/"nc" lines are read in Classify.
        { "set stance", Rest::Needed, Kind::SetStance, "Stance" },
        { "set mount", Rest::Needed, Kind::SetMount, "Mount" },
        { "grind", Rest::Nothing, Kind::SetStance, "Aggressive" },
        { "formation", Rest::Needed, Kind::SetOther, "Formation" },
        { "job", Rest::Needed, Kind::SetOther, "Job" },
        { "role", Rest::Needed, Kind::SetOther, "Role" },
        { "dailies", Rest::Nothing, Kind::SetOther, "Job: Dailies" },
        { "gathering", Rest::Needed, Kind::SetOther, "Job: Gathering" },
        { "reception on", Rest::Nothing, Kind::SetOther, "Reception On" },
        { "reception off", Rest::Nothing, Kind::SetOther, "Reception Off" },

        // Orders: combat.
        { "attack", Rest::Nothing, Kind::Attack, "Attack Target" },
        { "tank attack", Rest::Nothing, Kind::Attack, "Attack Target" },
        { "do attack rti target", Rest::Nothing, Kind::Attack, "Attack Marked Target" },
        { "pull", Rest::Nothing, Kind::Attack, "Pull" },
        { "pull back", Rest::Nothing, Kind::Attack, "Pull" },
        { "pull rti", Rest::Nothing, Kind::Attack, "Pull Marked Target" },
        { "mark", Rest::Nothing, Kind::PickOne, "Group Mark", Task::Mark },
        { "tag", Rest::Nothing, Kind::PickOne, "Group Tag", Task::Tag },
        { "round up", Rest::Nothing, Kind::TaskOrder, "Round Up", Task::RoundUp, "Rounding up" },

        // Orders: professions, gear, and training.
        { "train", Rest::Needed, Kind::TaskOrder, "Train", Task::Training, "Training" },
        { "fish", Rest::Nothing, Kind::TaskOrder, "Fish", Task::Fishing, "Fishing" },
        { "fish train", Rest::Nothing, Kind::TaskOrder, "Train Fishing", Task::Fishing, "Training Fishing" },
        { "harvest", Rest::Nothing, Kind::TaskOrder, "Gather", Task::Gathering, "Gathering" },
        { "harvest herbs", Rest::Nothing, Kind::TaskOrder, "Pick", Task::Gathering, "Picking herbs" },
        { "harvest ore", Rest::Nothing, Kind::TaskOrder, "Mine", Task::Gathering, "Mining" },
        { "harvest skins", Rest::Nothing, Kind::TaskOrder, "Skin", Task::Gathering, "Skinning" },
        { "disenchant", Rest::Nothing, Kind::TaskOrder, "Disenchant", Task::GuildWork, "Disenchanting" },
        { "prospect", Rest::Nothing, Kind::TaskOrder, "Prospect", Task::GuildWork, "Prospecting" },
        { "mill", Rest::Nothing, Kind::TaskOrder, "Mill", Task::GuildWork, "Milling" },
        { "combine leather", Rest::Nothing, Kind::TaskOrder, "Combine Leather", Task::GuildWork, "Combining leather" },
        { "combine motes", Rest::Nothing, Kind::TaskOrder, "Combine Motes", Task::GuildWork, "Combining motes" },
        { "pick locks", Rest::Nothing, Kind::TaskOrder, "Pick Locks", Task::GuildWork, "Picking locks" },
        { "open containers", Rest::Nothing, Kind::TaskOrder, "Open Containers", Task::GuildWork, "Opening containers" },
        { "buy tools", Rest::Nothing, Kind::TaskOrder, "Purchase Gathering Tools", Task::Tools, "Getting tools" },
        { "train riding", Rest::Nothing, Kind::TaskOrder, "Train Riding", Task::RideShop, "Training riding" },
        { "buy mount", Rest::Nothing, Kind::TaskOrder, "Buy Mount", Task::RideShop, "Buying a mount" },
        { "trainer learn", Rest::Any, Kind::TaskOrder, "Learn Class Spells", Task::Moment, "Learning from the trainer" },
        { "sell and restock", Rest::Nothing, Kind::TaskOrder, "Sell and Restock", Task::Errand, "Selling and restocking" },
        { "deposit guild bank", Rest::Nothing, Kind::TaskOrder, "Deposit to Guild Bank", Task::Errand, "Depositing at the guild bank" },
        { "collect mail", Rest::Nothing, Kind::TaskOrder, "Collect Mail", Task::Mail, "Collecting mail" },
        { "add all loot", Rest::Nothing, Kind::TaskOrder, "Loot Nearby", Task::Looting, "Looting" },

        // Orders: preparing.
        { "rebuff", Rest::Nothing, Kind::TaskOrder, "Re-Buff", Task::Moment },
        { "eat", Rest::Nothing, Kind::TaskOrder, "Rest Up", Task::Resting, "Resting" },
        { "drink", Rest::Nothing, Kind::TaskOrder, "Rest Up", Task::Resting, "Resting" },
        { "revive party", Rest::Nothing, Kind::TaskOrder, "Revive via Spell or Item", Task::Reviving, "Reviving" },

        // Orders: a target, quests, vehicles.
        { "qnpc", Rest::Nothing, Kind::TaskOrder, "Interact with Target", Task::QuestGiver, "Quest giver" },
        { "qitem", Rest::Any, Kind::OneAction, "Use Quest Item", Task::QuestItem, "Quest item" },
        { "cast", Rest::Needed, Kind::OneAction, "Cast", Task::Moment, "Casting" },
        { "selfcast", Rest::Needed, Kind::OneAction, "Cast Spells", Task::Moment, "Casting" },
        { "ride", Rest::Nothing, Kind::TaskOrder, "Get On Vehicle", Task::Ride, "Getting on" },
        { "leave vehicle", Rest::Nothing, Kind::TaskOrder, "Leave Vehicle", Task::Moment, "Leaving the vehicle" },
        { "vcast", Rest::Needed, Kind::TaskOrder, "Vehicle Spell", Task::Moment },

        // Orders: while dead.
        { "release", Rest::Nothing, Kind::WhileDead, "Release Spirit" },
        { "reclaim", Rest::Nothing, Kind::WhileDead, "Revive at Corpse" },

        // Controls that end what the bot is doing.
        { "stop", Rest::Nothing, Kind::End, "Stop" },
        { "stop training", Rest::Nothing, Kind::End, "Stop Training" },
        { "stop action", Rest::Nothing, Kind::End, "Stop Action" },
        { "stop profession", Rest::Nothing, Kind::End, "Stop Profession" },
        { "stop fishing", Rest::Nothing, Kind::End, "Stop Fishing" },
        { "train stop", Rest::Nothing, Kind::End, "Stop Training" },
        { "reset", Rest::Nothing, Kind::End, "Reset Action" },
        { "reset botai", Rest::Nothing, Kind::End, "Reset AI" },

        // Controls that change no behavior.
        { "summon", Rest::Nothing, Kind::Control, "Summon" },
        { "qsync", Rest::Nothing, Kind::Control, "Sync Quests" },
        { "qhard", Rest::Any, Kind::Control, "Wipe Quests" },
        { "qitem ?", Rest::Nothing, Kind::Control, "Choose Quest Item" },
        { "vcast ?", Rest::Nothing, Kind::Control, "Repeat Vehicle Spells" },
        { "c", Rest::Any, Kind::Control, "Manage Inventory" },
        { "skills", Rest::Nothing, Kind::Control, "Check Skills" },
        { "check mail", Rest::Nothing, Kind::Control, "Check Mailbox" },
        { "sync hearthstone", Rest::Nothing, Kind::Control, "Sync Hearthstone" },
        { "role", Rest::Nothing, Kind::Control, "Show Role" },
        { "role all", Rest::Nothing, Kind::Control, "Check Group Roles" },
        { "formation", Rest::Nothing, Kind::Control, "Show Formation" },
        { "formation ?", Rest::Nothing, Kind::Control, "Show Formation" },
        { "gathering", Rest::Nothing, Kind::Control, "Show Gathering" },
        { "job", Rest::Nothing, Kind::Control, "Show Job" },
        { "spells", Rest::Any, Kind::Control, "Show Spells" },
        { "co ?", Rest::Nothing, Kind::Control, "Show Strategies" },
        { "nc ?", Rest::Nothing, Kind::Control, "Show Strategies" },

        // TofuBot buttons whose command does not exist yet.
        { "combat setup", Rest::Nothing, Kind::TaskOrder, "Combat Setup", Task::Moment },
        { "self buffs", Rest::Nothing, Kind::TaskOrder, "Self Buffs", Task::Moment },
        { "cooldowns", Rest::Nothing, Kind::Control, "Check Cooldowns" },
        { "craftlist", Rest::Nothing, Kind::Control, "Craft (window)" },
        { "enchantlist", Rest::Nothing, Kind::Control, "Enchant (window)" },
    };

    // Lower case, no spaces at the ends.
    inline std::string Tidy(std::string_view line)
    {
        size_t const from = line.find_first_not_of(" \t\r\n");
        if (from == std::string_view::npos)
            return {};
        std::string text(line.substr(from, line.find_last_not_of(" \t\r\n") - from + 1));
        for (char& c : text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }

    inline std::optional<Stance> StanceNamed(std::string_view word)
    {
        for (Stance const stance : { Stance::Passive, Stance::Pacifist, Stance::Reactive, Stance::Defensive, Stance::Aggressive, Stance::Belligerent, Stance::Driven })
            if (Tidy(Name(stance)) == word)
                return stance;
        return std::nullopt;
    }

    inline std::optional<Mount> MountNamed(std::string_view word)
    {
        if (word == "auto") return Mount::Auto;
        if (word == "ground") return Mount::Ground;
        if (word == "flying") return Mount::Flying;
        if (word == "form") return Mount::Form;
        if (word == "foot") return Mount::Foot;
        return std::nullopt;
    }

    // A "co" or "nc" line by what it changes: a movement mode it adds, else a stance name in it, else another strategy.
    inline Command ClassifyStrategies(std::string const& text)
    {
        auto has = [&text](std::string_view part) { return text.find(part) != std::string::npos; };
        Command command;
        std::optional<Anchor> anchor;
        if (has("+hold ground"))
            anchor = Anchor::HoldGround;
        else if (has("+stay"))
            anchor = Anchor::Stay;
        else if (has("+follow"))
            anchor = Anchor::Follow;
        if (anchor)
        {
            command.kind = Kind::SetAnchor;
            command.name = Name(*anchor);
            command.anchor = anchor;
            return command;
        }
        command.kind = Kind::SetOther;
        command.name = "Strategies";
        // The stance itself is read from the bot's strategies: the buttons send it in two lines.
        if (has("passive") || has("pacifist") || has("grind"))
        {
            command.kind = Kind::SetStance;
            command.name = "Stance";
            if (has("+passive"))
                command.stance = Stance::Passive;
            else if (has("+pacifist"))
                command.stance = Stance::Pacifist;
        }
        return command;
    }

    // The command in a line without its "@..." prefix, or nothing when the table has none.
    inline std::optional<Command> Classify(std::string_view line)
    {
        std::string const text = Tidy(line);
        if (text.empty())
            return std::nullopt;

        Row const* best = nullptr;
        for (Row const& row : COMMANDS)
        {
            if (text.compare(0, row.text.size(), row.text) != 0)
                continue;
            bool const alone = text.size() == row.text.size();
            bool const more = !alone && text[row.text.size()] == ' ';
            if ((alone && row.rest != Rest::Needed) || (more && row.rest != Rest::Nothing))
                if (!best || row.text.size() > best->text.size())
                    best = &row;
        }
        if (!best)
        {
            Command command;
            if (text == "follow" || text == "stay" || text == "flee")
            {
                command.kind = Kind::SetAnchor;
                command.anchor = text == "stay" ? Anchor::Stay : Anchor::Follow;
                command.name = Name(*command.anchor);
                return command;
            }
            if (text.compare(0, 3, "co ") == 0 || text.compare(0, 3, "nc ") == 0)
                return ClassifyStrategies(text);
            return std::nullopt;
        }

        Command command;
        command.kind = best->kind;
        command.name = std::string(best->name);
        command.task = best->task;
        command.taskName = std::string(best->taskName.empty() ? best->name : best->taskName);
        std::string const rest = text.size() > best->text.size() ? Tidy(std::string_view(text).substr(best->text.size())) : std::string();
        if (best->text == "set stance")
        {
            command.stance = StanceNamed(rest);
            if (!command.stance)
                return std::nullopt;
            command.name = Name(*command.stance);
        }
        else if (best->text == "set mount")
        {
            command.mount = MountNamed(rest);
            if (!command.mount)
                return std::nullopt;
            command.name += ": " + rest;
        }
        else if (best->text == "grind")
            command.stance = Stance::Aggressive;
        else if (best->text == "train")
        {
            command.name += " " + rest;
            command.taskName += " " + rest;
        }
        return command;
    }
}

#endif
