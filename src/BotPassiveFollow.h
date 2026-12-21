/*
 * mod-tofubots-adjustments, passive follow (Tofu Worldview): a player's bot that stays on its mount beside him and fights only when it is on foot in combat. Toggled by the whisper "passive follow" (BotDailies.cpp, which adds or removes the strategy); this file holds the strategy.
 */

#ifndef TOFUBOTS_PASSIVE_FOLLOW_H
#define TOFUBOTS_PASSIVE_FOLLOW_H

#include <string>

namespace TofuBots::PassiveFollow
{
    // The strategy name, in both the combat and the non-combat engine.
    std::string const STRATEGY = "passive follow";

    // Whether mounts are logged (TofuBotsAdjustments.Mount.Log, read by BotDailies.cpp at startup and on .reload config).
    void Configure(bool log);

    // Registers the strategy, its triggers, and its actions into all ten class registries. Called once, on the first world tick, before any bot logs in.
    void Register();
}

#endif
