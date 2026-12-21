/*
 * mod-tofubots-adjustments (Tofu Worldview): choosing and casting a bot's mount, shared by bot mount (BotMount.cpp) and passive follow (BotPassiveFollow.cpp).
 *
 * ChooseMounts picks the fastest flyer the bot may fly where it stands and its mount for the ground there (its fastest ground mount, else its flyer that is fastest on the ground), from the mounts it knows; scaling mounts (Invincible, Celestial Steed, and others, whose base spell carries no speed aura) are ranked by the bot's riding skill. Druid forms count too: the fastest flight form comes before every flying mount (Chris, 2026-12-20), and Travel Form is a ground mount only for a druid with no ground mount (flying mounts count on the ground at their ground speed). CastMount casts instantly (TRIGGERED_CAST_DIRECTLY | TRIGGERED_IGNORE_GCD), so follow movement cannot interrupt it; the cast's own location, combat, and flying checks still run.
 */

#ifndef TOFUBOTS_MOUNT_PICK_H
#define TOFUBOTS_MOUNT_PICK_H

#include "Define.h"
#include "SharedDefines.h"

#include <string>

class Player;
class SpellInfo;

namespace TofuBots::MountPick
{
    struct MountChoice
    {
        uint32 spellId = 0;
        int32 speed = -1;
        bool isFlyer = false;
        bool isForm = false;   // a druid form (Travel Form, Flight Form, Swift Flight Form), not a mount
    };

    // Whether the spell is one of the druid forms ChooseMounts may pick.
    bool IsMountForm(uint32 spellId);

    // On something that flies: a flying mount (mounted flight speed aura, which retail and scaling flyers also get while they may fly) or a druid flight form (Fly aura).
    bool OnFlyer(Player* bot);

    // Whether the bot may take off where it stands with this spell: not in water, area flyable without the no-fly flag, no battlefield forbidding flight, and Player::canFlyInZone (its OnPlayerCanFlyInZone hooks and Cold Weather Flying).
    bool CanFlyHere(Player* bot, SpellInfo const* info);

    // A druid's fastest flight form it may take and fly here (Swift Flight Form, else Flight Form), 0 when none.
    uint32 BestFlightForm(Player* bot);

    // The travel or flight form spell the bot is in (Travel Form, Flight Form, Swift Flight Form), 0 otherwise.
    uint32 FormSpellOf(Player* bot);

    // How a master moves, for his bots to match (Chris, 2026-12-21: a druid's forms count as mounts).
    enum class MasterRide
    {
        None,     // on foot
        Ground,   // a ground mount or Travel Form
        Flying,   // a mount with a flight speed aura, Flight Form, or Swift Flight Form
        Water,    // Aquatic Form: bots that can fly hover above the water over him (BotPassiveFollow.cpp)
    };

    MasterRide MasterRideOf(Player* master);

    // Sets the flight movement flags on a bot that rides something that flies (stock MovementAction::UpdateMovementState sets them only while the master flies), and takes it out of swimming.
    void SetFlying(Player* bot);

    // The fastest flyer the bot may fly here (flyer.spellId 0 when none), and its mount for the ground here: the fastest ground mount, else (ground.isFlyer) the flyer fastest on the ground, else Travel Form (ground.spellId 0 when none).
    void ChooseMounts(Player* bot, MountChoice& flyer, MountChoice& ground);

    // Stops the bot and casts the mount (or druid form) instantly.
    SpellCastResult CastMount(Player* bot, uint32 spellId);

    // The spell's name for log lines ("?" when unknown).
    std::string SpellName(uint32 spellId);
}

#endif
