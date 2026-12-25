/*
 * mod-tofubots-adjustments (Tofu Worldview): which creatures a character still needs for its quests (the stance Driven, BotController.cpp).
 */

#ifndef TOFUBOTS_QUEST_MOBS_H
#define TOFUBOTS_QUEST_MOBS_H

class Creature;
class Player;

namespace TofuBots::QuestMobs
{
    // World thread, once, before any bot is in the world.
    void Load();

    // Killing it gives credit that is still short, or it can drop an item still needed, for an incomplete quest in the player's log. Quests the database marks as credit for a spell instead of a kill count by their items only. On the player's own map thread.
    bool Needed(Player* player, Creature* creature);
}

#endif
