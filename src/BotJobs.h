/*
 * mod-tofubots-adjustments (Tofu Worldview): the job of a player's bot (claude/todo/bot-behavior-model.md in the project docs): what Default and Combat contain. One at a time, saved per character. A job lists only its differences from Normal, which is the stock behavior of class and spec.
 */

#ifndef TOFUBOTS_JOBS_H
#define TOFUBOTS_JOBS_H

#include "Define.h"

#include <optional>
#include <string>

class Player;
class PlayerbotAI;
class Unit;

namespace TofuBots::Jobs
{
    enum class Job : uint8
    {
        Normal,
        Dailies,   // BotDailies.cpp
        Gathering, // BotGathering.cpp
        Count
    };

    struct Hooks
    {
        // The bot can have this job now (class, bot type, the feature's conf key). Any thread.
        bool (*fits)(Player* bot) = nullptr;
        // Brings the bot's strategies in line: the job's differences while the bot has it, none of them otherwise. Writes only what differs. Bot's thread.
        void (*apply)(Player* bot, PlayerbotAI* botAI) = nullptr;
        // What Aggressive and Furious go after on this job, instead of every hostile or neutral target. nullptr when there is none now. Bot's thread.
        Unit* (*target)(Player* bot, PlayerbotAI* botAI) = nullptr;
        // The job decides itself what it fights and when (Gathering's rounds of skinnable mobs): the controller starts and ends no fight for it.
        bool ownFight = false;
    };

    // Called once per job on the first world tick.
    void Register(Job job, Hooks const& hooks);

    // The job the bot has, Normal when the saved one does not fit it now. Any thread.
    Job Of(Player* bot);

    // Saves the job and applies it, and the role, at once. Bot's thread, or the world thread between map updates.
    void Set(Player* bot, PlayerbotAI* botAI, Job job);

    Hooks const& HooksOf(Job job);

    char const* Name(Job job);
    std::optional<Job> Named(std::string const& name);
}

#endif
