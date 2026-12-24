/*
 * mod-tofubots-adjustments (Tofu Worldview): the controller: one per bot of a player, it knows which behavior the bot is in by the rules in BotModel.h, and at mode 2 (live) makes the bot follow them.
 */

#ifndef TOFUBOTS_CONTROLLER_H
#define TOFUBOTS_CONTROLLER_H

#include "BotModel.h"

class Player;
class PlayerbotAI;

namespace TofuBots::Controller
{
    using StopTask = void (*)(Player* bot, PlayerbotAI* botAI);

    // Tells the controller how to see that a task holds a bot, and how to end it without a word. Once per task, on the first world tick; both are called on the bot's own thread. job: it is one of the jobs in BotTools.h, which end themselves on movement and stop commands and say so.
    void RegisterTask(Model::Task task, bool (*running)(Player* bot), StopTask stop, bool job = false);

    // The controller runs this bot: its stance, tasks, and meals follow the model. False in battlegrounds and arenas, and at mode 0 and 1. Any thread.
    bool Live(Player* bot);

    // Sets the stance, as its button does. Bot's thread.
    void SetStance(Player* bot, PlayerbotAI* botAI, Model::Stance stance);

    // For the "stop" command: ends the tasks that are no job in BotTools.h. False when there was none. Bot's thread.
    bool StopOtherTasks(Player* bot, PlayerbotAI* botAI);
}

#endif
