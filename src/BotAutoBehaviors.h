/*
 * mod-tofubots-adjustments (Tofu Worldview): the automatic behaviors a player can turn off for his own bots (TofuBot's Manage Auto-Behaviors window).
 */

#ifndef TOFUBOTS_AUTO_BEHAVIORS_H
#define TOFUBOTS_AUTO_BEHAVIORS_H

#include "TofuAutonomousAlt.h"

#include <vector>

class Player;

namespace TofuBots::AutoBehaviors
{
    // On unless the bot's player turned it off. Any thread.
    bool IsOn(Player* bot, TofuAutonomousAlt::AutoBehavior behavior);

    // The automatic Rest Up is on. The controller asks (BotController.cpp); nothing in playerbots does, so it has no AutoBehavior value. Any thread.
    bool RestsByItself(Player* bot);

    // The same for the automatic Loot Nearby and the automatic riding training (off until turned on).
    bool LootsByItself(Player* bot);
    bool TrainsRidingByItself(Player* bot);

    // The player's own bots in his party or raid that are in the world and have him as their master.
    std::vector<Player*> OwnBots(Player* main);
}

#endif
