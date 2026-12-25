/*
 * mod-tofubots-adjustments (Tofu Worldview): what every profession job (train <profession>, fish, harvest, buy tools, train riding) and revive party share: one job at a time as an override of the bot's stance and movement mode, one way to stop them, and getting a profession's tools.
 */

#ifndef TOFUBOTS_TOOLS_H
#define TOFUBOTS_TOOLS_H

#include "Define.h"

#include <optional>
#include <string>

class Player;
class PlayerbotAI;

namespace TofuBots::Tools
{
    enum class Job : uint8
    {
        Training,
        Fishing,
        Harvest,
        RideShop,
        ToolTrip,
        Revive, // revive party (BotRevive.cpp): no profession, but the same kind of override
        Errand, // sell and restock, deposit guild bank (BotErrands.cpp), the same
        Rest,   // Rest Up (BotRest.cpp), the same
        Loot,   // Loot Nearby (BotLoot.cpp), the same
        GuildWork, // disenchant, prospect, mill, combine, pick locks, open containers (BotGuildWork.cpp)
        Mail,   // collect mail (BotMail.cpp), as an errand
        Count
    };

    // What a stopped job was, for the line "Stopped <what>": "training Jewelcrafting", "fishing".
    struct Stopped
    {
        std::string what;
        std::string detail;
    };

    struct JobHooks
    {
        // The job holds the bot now: it moves by itself, stays out of fights, and does not follow, stay, or return to its spot. Any thread.
        bool (*running)(Player* bot) = nullptr;
        // Ends the job and everything it left on the bot (paused jobs too); nothing when there was none. byCommand: "stop profession" and the like, not a movement command. Bot's thread.
        std::optional<Stopped> (*stop)(Player* bot, PlayerbotAI* botAI, bool byCommand) = nullptr;
        // What it does now is training: "stop training" ends it and "stop action" leaves it. nullptr: never. Any thread.
        bool (*training)(Player* bot) = nullptr;
        // A summon moved the bot: the job forgets places it would walk back to. nullptr: it has none. Bot's thread.
        void (*moved)(Player* bot) = nullptr;
    };

    // Called once per job on the first world tick.
    void RegisterJob(Job job, JobHooks const& hooks);

    // A profession job, or the walk back to its spot after one, holds the bot: its Stay or Guard spot waits for it. Any thread.
    bool Working(Player* bot);

    // Ends every other profession job of the bot and says so: a new one starts. Bot's thread.
    void StopOthers(Player* bot, PlayerbotAI* botAI, Job except);

    enum class ToolState : uint8
    {
        Ready,    // it has the tools of that skill
        Fetching, // a tool trip runs: the caller waits
        Missing   // it cannot get one; why says which and the reason
    };

    // The tools a job of this skill needs: bags, else its own bank, else the guild bank (every tab), else a vendor. Call it each tick until it is not Fetching. Bot's thread.
    ToolState Need(Player* bot, uint32 skill, std::string& why);

    // In combat, or on the master's attack command (BotOrders.h): a profession job waits. Any thread.
    bool Fighting(Player* bot);

    // Ends a tool trip and forgets its outcome: the job that needed the tool was stopped. Any thread.
    void DropTrip(Player* bot);

    // This job runs for the bot. Any thread.
    bool JobRuns(Player* bot, Job job);

    // Ends this one job without a word. Bot's thread.
    void EndQuietly(Player* bot, PlayerbotAI* botAI, Job job);

    // A summon put the bot here: a job goes on, and a Stay or Guard bot returns to this spot after it, not to the old one. Any thread.
    void HomeMoved(Player* bot, uint32 mapId, float x, float y, float z);

    // A tool trip runs for the bot. Any thread.
    bool Fetching(Player* bot);
}

#endif
