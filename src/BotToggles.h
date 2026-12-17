/*
 * mod-tofubots-adjustments (Tofu Worldview): per-character bot toggles (for example "dailies"), some with a value (for example the weapons a fishing bot put away), stored in acore_characters.tofubots_bot_toggles and read from memory by the features on their bots' ticks.
 */

#ifndef TOFUBOTS_TOGGLES_H
#define TOFUBOTS_TOGGLES_H

#include "Define.h"

#include <string>

namespace TofuBots::Toggles
{
    // Purges rows of deleted characters, then reads every stored toggle into memory. Called once at startup.
    void Load();

    // True when the toggle is on for the character (by low GUID).
    bool IsOn(uint32 guidLow, std::string const& toggle);

    // Turns the toggle on or off for the character: memory at once, the database asynchronously.
    void Set(uint32 guidLow, std::string const& toggle, bool on);

    // The stored value of a toggle that is on, or an empty string when it is off (most toggles store '1').
    std::string GetValue(uint32 guidLow, std::string const& toggle);

    // Turns the toggle on with this value (at most 64 characters, the module's own text, never player text): memory at once, the database asynchronously.
    void SetValue(uint32 guidLow, std::string const& toggle, std::string const& value);

    // Drops every toggle of a character from memory (the character was deleted; its rows go in the delete transaction).
    void Forget(uint32 guidLow);
}

#endif
