/*
 * mod-tofubots-adjustments (Tofu Worldview): opening containers in a bot's bags (junk boxes, clams, unlocked lockboxes) and using its items, for the fishing loop and the inventory window. Call on the bot's own thread or the world thread.
 */

#ifndef TOFUBOTS_CONTAINERS_H
#define TOFUBOTS_CONTAINERS_H

#include "Define.h"

class Item;
class Player;

namespace TofuBots::Containers
{
    // It holds loot, is not a wrapped gift, and is not locked.
    bool CanOpen(Item* item);

    // A clam of the other kind: using it casts a spell that creates a random item.
    bool OpensByUse(Item* item);

    // Opens it through the client's handler, takes everything that fits, and closes it (an emptied item is destroyed). False when the core refused to open it.
    bool Open(Player* bot, Item* item);

    // The spell a right click on it casts, or 0.
    uint32 UseSpell(Item* item);

    // Uses it on the bot itself, through the client's handler. False when it has no spell to use.
    bool Use(Player* bot, Item* item);
}

#endif
