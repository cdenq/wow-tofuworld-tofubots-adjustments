/*
 * mod-tofubots-adjustments (Tofu Worldview): the controller: one per bot of a player, it knows which behavior the bot is in by the rules in BotModel.h. Log only for now: it changes nothing on any bot.
 */

#ifndef TOFUBOTS_CONTROLLER_H
#define TOFUBOTS_CONTROLLER_H

#include "BotModel.h"

class Player;

namespace TofuBots::Controller
{
    // Tells the controller how to see that a task holds a bot. Once per task, on the first world tick; running is called on the bot's own thread.
    void RegisterTask(Model::Task task, bool (*running)(Player* bot));
}

#endif
