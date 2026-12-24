/*
 * mod-tofubots-adjustments (Tofu Worldview): Rest Up as a task: the bot eats and drinks until its health and mana are full.
 */

#ifndef TOFUBOTS_REST_H
#define TOFUBOTS_REST_H

class Player;

namespace TofuBots::Rest
{
    // The bot is on the Rest Up task. Any thread.
    bool Resting(Player* bot);

    // The task was begun by the automatic behavior, so nothing is said about it. Any thread.
    bool Silent(Player* bot);

    // Health or mana at or below the automatic threshold (Chris, 2026-12-24: 50%).
    bool Low(Player* bot);

    // It can sit down and eat where it is: alive, out of combat, on the ground, in no vehicle.
    bool MayRest(Player* bot);

    // A rest ended a short while ago because the bot could not eat where it was. Any thread.
    bool FailedLately(Player* bot);

    // Begins the task without a word. Bot's thread.
    void StartSilently(Player* bot);
}

#endif
