/*
 * mod-tofubots-adjustments (Tofu Worldview): per-character bot toggles (for example "dailies"), kept in memory and read by the features on their bots' ticks.
 */

#ifndef TOFUBOTS_TOGGLES_H
#define TOFUBOTS_TOGGLES_H

#include "Define.h"

#include <string>

namespace TofuBots::Toggles
{
    // Reads every stored toggle into memory. Called once at startup.
    void Load();

    // True when the toggle is on for the character (by low GUID).
    bool IsOn(uint32 guidLow, std::string const& toggle);

    // Turns the toggle on or off for the character.
    void Set(uint32 guidLow, std::string const& toggle, bool on);

    // Drops every toggle of a character (the character was deleted).
    void Forget(uint32 guidLow);
}

#endif
