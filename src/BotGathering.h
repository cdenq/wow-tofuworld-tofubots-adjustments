/*
 * mod-tofubots-adjustments, gathering (Tofu Worldview): paladin bot strategies for gathering trips with their master. "gathering defensive" rides along and only fights when its master is on foot in a fight (or it is knocked off its mount); "gathering aggressive" pulls every skinnable mob it can keep inside their leash, then fights them all at once, so its master can skin.
 */

#ifndef TOFUBOTS_GATHERING_H
#define TOFUBOTS_GATHERING_H

#include "Define.h"

#include <string>

namespace TofuBots::Gathering
{
    // Strategy names (in both engines); each is also the name of the per-character toggle that turns it on.
    std::string const DEFENSIVE = "gathering defensive";
    std::string const AGGRESSIVE = "gathering aggressive";

    // Turns both gathering toggles off for the character (by low GUID). Dailies and passive follow call this when they turn on; the 2-second sync then removes the strategies.
    void TurnOff(uint32 guidLow);
}

#endif
