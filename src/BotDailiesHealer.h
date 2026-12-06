/*
 * mod-tofubots-adjustments, dailies healer (Tofu Worldview): the dailies strategy for a player's bots in a healer spec. BotDailies.cpp decides which bots run it (together with "dailies follow") and adds or removes it; this file holds the strategy.
 */

#ifndef TOFUBOTS_DAILIES_HEALER_H
#define TOFUBOTS_DAILIES_HEALER_H

#include <string>

namespace TofuBots::DailiesHealer
{
    // The strategy name, in both the combat and the non-combat engine.
    std::string const STRATEGY = "dailies healer";

    // Thresholds, read from the TofuBotsAdjustments.Dailies.Healer* keys by BotDailies.cpp at startup and on .reload config.
    void Configure(float startHealthPct, float stopHealthPct, float range);

    // Registers the strategy, its trigger, and its action into the four registries of the classes with a healer spec (druid, paladin, priest, shaman). Called once, on the first world tick, before any bot logs in.
    void Register();
}

#endif
