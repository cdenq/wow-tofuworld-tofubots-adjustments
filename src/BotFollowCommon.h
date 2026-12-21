/*
 * mod-tofubots-adjustments (Tofu Worldview): helpers shared by the strategies that keep a bot mounted beside its master (passive follow and gathering).
 */

#ifndef TOFUBOTS_FOLLOW_COMMON_H
#define TOFUBOTS_FOLLOW_COMMON_H

#include "Define.h"

#include <vector>

class Player;
class PlayerbotAI;
class Unit;

namespace TofuBots::FollowCommon
{
    // True when loot is waiting for the bot (stock value "has available loot").
    bool HasLootWaiting(PlayerbotAI* botAI);

    // Out of combat, outdoors, not held for an errand, and free to cast a mount (the stock CheckMountStateAction::isUseful rules where they apply). With waitForLoot, false while loot is waiting (stock looting removes the mount aura).
    bool CanMountNow(Player* bot, PlayerbotAI* botAI, bool waitForLoot);

    // What a mount action would cast now, best first; empty when the bot stays as it is. While its master rides, the riding table's answer (BotRiding.h). While he is on foot, an unmounted bot gets its fastest flyer usable here, else its fastest ground mount (a druid without one: Travel Form), and a bot on a ground mount or in Travel Form that can now fly gets its flyer.
    std::vector<uint32> MountsToCast(Player* bot, PlayerbotAI* botAI, bool waitForLoot);

    // Casts the first of MountsToCast that works (instant); the spell cast, 0 for none.
    uint32 MountNow(Player* bot, PlayerbotAI* botAI, bool waitForLoot);

    // The nearest living attacker of the bot that it may attack, on its map and in line of sight; nullptr when none.
    Unit* NearestAttacker(Player* bot);
}

#endif
