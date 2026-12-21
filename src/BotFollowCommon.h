/*
 * mod-tofubots-adjustments (Tofu Worldview): helpers shared by the strategies that keep a bot mounted beside its master (passive follow and gathering).
 */

#ifndef TOFUBOTS_FOLLOW_COMMON_H
#define TOFUBOTS_FOLLOW_COMMON_H

#include "Define.h"

class Player;
class PlayerbotAI;
class Unit;

namespace TofuBots::FollowCommon
{
    // True when loot is waiting for the bot (stock value "has available loot").
    bool HasLootWaiting(PlayerbotAI* botAI);

    // Out of combat, outdoors, not already in a druid flight form, and free to cast a mount (the stock CheckMountStateAction::isUseful rules where they apply). With waitForLoot, false while loot is waiting (stock looting removes the mount aura).
    bool CanMountNow(Player* bot, PlayerbotAI* botAI, bool waitForLoot);

    // What a mount action would cast now: 0 when nothing (already on its best mount, or no usable mount). An unmounted bot gets its fastest flyer usable here, else its fastest ground mount; a bot on a ground mount, or a druid in Travel Form, that can now fly gets its flyer. Beside a master who rides on the ground an unmounted bot gets its ground mount, and nothing changes to a flyer. Druid forms count as mounts (BotMountPick.h). fallback, when given, receives the mount to cast if that cast fails (0 for none).
    uint32 MountToCast(Player* bot, PlayerbotAI* botAI, bool waitForLoot, uint32* fallback);

    // Casts what MountToCast picks (instant), leaving any shapeshift form first and taking a ground mount off for a swap; falls back to the ground mount when the flyer cast fails. True when a mount was cast; cast, when given, receives the spell that was cast (0 for none).
    bool MountNow(Player* bot, PlayerbotAI* botAI, bool waitForLoot, uint32* cast = nullptr);

    // The nearest living attacker of the bot that it may attack, on its map and in line of sight; nullptr when none.
    Unit* NearestAttacker(Player* bot);
}

#endif
