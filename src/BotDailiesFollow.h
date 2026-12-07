/*
 * mod-tofubots-adjustments, dailies follow (Tofu Worldview): the dailies strategy for a player's bots that have no class variant (every class but death knights with a Frost or Unholy variant and healer specs). BotDailies.cpp decides which bots run it and adds or removes it; this file holds the strategy.
 */

#ifndef TOFUBOTS_DAILIES_FOLLOW_H
#define TOFUBOTS_DAILIES_FOLLOW_H

#include <string>

namespace TofuBots::DailiesFollow
{
    // The strategy name, in both the combat and the non-combat engine.
    std::string const STRATEGY = "dailies follow";

    // Whether mounts, form casts, take-offs, and landings are logged (TofuBotsAdjustments.Mount.Log, read by BotDailies.cpp at startup and on .reload config).
    void Configure(bool log);

    // Registers the strategy, its triggers, and its actions into all ten class registries. Called once, on the first world tick, before any bot logs in.
    void Register();
}

#endif
