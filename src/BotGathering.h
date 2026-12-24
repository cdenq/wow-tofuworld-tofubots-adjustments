/*
 * mod-tofubots-adjustments, gathering (Tofu Worldview): paladin bot strategies for gathering trips with their master. "gathering defensive" rides along and only fights when its master is on foot in a fight (or it is knocked off its mount); "gathering aggressive" pulls every skinnable mob it can keep inside their leash, then fights them all at once, so its master can skin.
 */

#ifndef TOFUBOTS_GATHERING_H
#define TOFUBOTS_GATHERING_H

#include <string>

namespace TofuBots::Gathering
{
    // Strategy names (in both engines) of the two halves of the Gathering job (BotJobs.h); the stance picks one.
    std::string const DEFENSIVE = "gathering defensive";
    std::string const AGGRESSIVE = "gathering aggressive";
}

#endif
