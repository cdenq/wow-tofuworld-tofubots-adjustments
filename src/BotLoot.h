/*
 * mod-tofubots-adjustments (Tofu Worldview): Loot Nearby as a task, by order and by itself.
 */

#ifndef TOFUBOTS_LOOT_H
#define TOFUBOTS_LOOT_H

class GameObject;
class Player;
class PlayerbotAI;

namespace TofuBots::Loot
{
    // The bot is on the Loot Nearby task. Any thread.
    bool Looting(Player* bot);

    // The task was begun by the automatic behavior, so nothing is said about it. Any thread.
    bool Silent(Player* bot);

    // On its way to a battleground flag by order: no fight ends that. Any thread.
    bool RunsForFlag(Player* bot);

    // A Loot Nearby order given now would send the bot to a flag. Bot's thread.
    bool FlagNear(Player* bot, PlayerbotAI* botAI);

    // Begins the task without a word when a corpse or a quest object it needs is near. False when there is nothing. Looks at most every LOOK_MS. Bot's thread.
    bool StartSilently(Player* bot, PlayerbotAI* botAI);

    // The object is an herb, an ore vein, or a fishing pool: Gather's and Fish's business, not Loot Nearby's.
    bool IsGatheringNode(GameObject const* go);
}

#endif
