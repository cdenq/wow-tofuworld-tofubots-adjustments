/*
 * mod-tofubots-adjustments (Tofu Worldview): the controller: one per bot of a player, it knows which behavior the bot is in by the rules in BotModel.h, and at mode 2 (live) makes the bot follow them.
 */

#ifndef TOFUBOTS_CONTROLLER_H
#define TOFUBOTS_CONTROLLER_H

#include "BotModel.h"

#include "Define.h"

class Player;
class PlayerbotAI;
class Unit;

namespace TofuBots::Controller
{
    using StopTask = void (*)(Player* bot, PlayerbotAI* botAI);

    // Tells the controller how to see that a task holds a bot, and how to end it without a word. Once per task, on the first world tick; both are called on the bot's own thread. job: it is one of the jobs in BotTools.h, which end themselves on movement and stop commands and say so.
    void RegisterTask(Model::Task task, bool (*running)(Player* bot), StopTask stop, bool job = false);

    // The controller runs this bot: its stance, tasks, and meals follow the model. False in battlegrounds (but Warsong Gulch, with its key on) and arenas, and at mode 0 and 1. Any thread.
    bool Live(Player* bot);

    // Sets the stance, as its button does. Bot's thread.
    void SetStance(Player* bot, PlayerbotAI* botAI, Model::Stance stance);

    // The stance made the bot pick this target itself (Aggressive, Belligerent, Driven): nobody was fighting it. Bot's thread.
    bool PickedItself(Player* bot, Unit* target);

    // The model has the bot on this task. Bot's thread.
    bool OnTask(Player* bot, Model::Task task);

    // A target for Belligerent: attackable, no idle critter, training dummy, or polymorphed creature, and no creature of a faction players have a reputation with unless it is hostile. Bot's thread.
    bool Viable(Player* bot, Unit* unit);

    // Belongs to a faction players have a reputation with: town guards, vendors, and the other faction's people, at any standing.
    bool HasReputation(Unit* unit);

    // For the "stop" command: ends the tasks that are no job in BotTools.h. False when there was none. Bot's thread.
    bool StopOtherTasks(Player* bot, PlayerbotAI* botAI);

    // Ends every job and every other task, each with its line: for the resets. Bot's thread, or the world thread between map updates.
    // beforeMs: a quest item or spell ordered after it goes on.
    void StopEverything(Player* bot, PlayerbotAI* botAI, uint32 beforeMs);

    // No later command has called off the quest item or spell order the bot is about to carry out: it reads its lines only when its own cast is over. Bot's thread.
    bool OrderStands(Player* bot);
}

#endif
