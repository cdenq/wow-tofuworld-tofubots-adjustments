/*
 * mod-tofubots-adjustments, battlefield (Tofu Worldview): joining the Wintergrasp battle on a player's request, for other modules (the Journal's Join and Group Join, behind __has_include). Code: BotBattlefield.cpp, beside the pull that brings a player's own bots.
 */

#ifndef TOFU_BATTLEFIELD_JOIN_H
#define TOFU_BATTLEFIELD_JOIN_H

class Player;

namespace TofuBattlefield
{
    // World thread only. While the battle runs, puts the player in it (the core teleports it to its side's start point); in the last 15 minutes before one, puts it in the queue, and the core's pop-up asks it in at the start.
    // Alone (withGroup false): the player stays in its party, but its own bots are not pulled in after it.
    // With the group: only the leader may. The other real players get the core's pop-up; each one's own bots follow it by the pull (TofuBotsAdjustments.Battlefield.PullBots).
    // Returns a word: "ok" in the battle, "queued" in the queue; refused: "off" Wintergrasp is off, "early" no battle within 15 minutes, "already" in the battle or the queue, "level", "gm", "dead", "combat", "flight", "instance", "busy" being teleported or in a battleground group, "alone" not in a group, "leader", "full" no room for the player or its group on a side, "failed" the core didn't take it.
    char const* JoinWintergrasp(Player* player, bool withGroup);
}

#endif
