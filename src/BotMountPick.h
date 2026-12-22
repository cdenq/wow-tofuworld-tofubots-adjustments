/*
 * mod-tofubots-adjustments (Tofu Worldview): which mounts and forms a bot can take where it stands, and casting one. Which of them it takes is the riding table's business (BotRideTable.h, BotRiding.cpp).
 *
 * Scaling mounts (Invincible, Celestial Steed, and others, whose base spell carries no speed aura) are ranked by the bot's riding skill. CastMount casts instantly (TRIGGERED_CAST_DIRECTLY | TRIGGERED_IGNORE_GCD), so follow movement cannot interrupt it; the cast's own location, combat, and flying checks still run.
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
        uint32 spellId = 0; // 0 when none
        int32 speed = -1;
    };

    // The fastest of each kind the bot may take where it stands.
    struct Mounts
    {
        MountChoice flyer;  // a flying mount, or a druid's flight form, that can take off here
        MountChoice ground; // a real ground mount
        MountChoice walker; // a flying mount by its speed on the ground
    };

    // On something that flies: a flying mount (mounted flight speed aura, which retail and scaling flyers also get while they may fly) or a druid flight form (Fly aura).
    bool OnFlyer(Player* bot);

    // Whether the bot may take off where it stands with this spell: area flyable without the no-fly flag, no battlefield forbidding flight, and Player::canFlyInZone (its OnPlayerCanFlyInZone hooks and Cold Weather Flying).
    bool CanFlyHere(Player* bot, SpellInfo const* info);

    // A druid's fastest flight form it may take and fly here (Swift Flight Form, else Flight Form), 0 when none.
    uint32 BestFlightForm(Player* bot);

    // Travel Form for a druid, Ghost Wolf for a shaman, when it knows the form and may take it here (outdoors); 0 otherwise.
    uint32 TravelFormOf(Player* bot);

    Mounts ChooseMounts(Player* bot);

    // Percent speed bonuses wherever the mount works, 0 for none. A flying mount has no ground speed here: it does not count as a ground mount.
    struct Speeds
    {
        int32 ground = 0;
        int32 flight = 0;
    };

    // What a mount spell gives a rider with this riding skill (both 0 when the spell is no mount or needs more skill).
    Speeds SpeedsOf(uint32 spellId, uint32 ridingSkill);

    // The fastest ground mount and the fastest flyer (a druid's flight form included) among the spells the bot knows, wherever it stands.
    Speeds OwnedSpeeds(Player* bot);

    // Stops the bot and casts the mount or form instantly.
    SpellCastResult CastMount(Player* bot, uint32 spellId);

    // The spell's name for log lines ("?" when unknown).
    std::string SpellName(uint32 spellId);
}

#endif
