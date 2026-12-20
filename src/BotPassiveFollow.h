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

    // The take-off and landing trigger and action (one name for both); registered with the strategy and also used by other strategies by name.
    std::string const FLY = "tofu follow fly";

    // The take-off and landing strategy (both engines), holding only the FLY trigger and action. Appended to playerbots' CombatStrategies, NonCombatStrategies, and their RandomBot lists (AppendFly), so every bot that follows a master takes off and lands with him when it rides something that flies; passive follow and dailies assist rely on it too.
    std::string const FLY_STRATEGY = "tofu follow fly";

    // Whether mounts, form casts, take-offs, and landings are logged (TofuBotsAdjustments.Mount.Log, read by BotDailies.cpp at startup and on .reload config).
    void Configure(bool log);

    // Registers the strategy, its triggers, and its actions into all ten class registries. Called once, on the first world tick, before any bot logs in.
    void Register();

    // Registers the FLY strategy, trigger, and action into all ten class registries; once only, whichever feature calls it first (bot mount or dailies, on the first world tick). Register calls it too.
    void RegisterFly();

    // Appends "+tofu follow fly" to the four playerbots strategy lists when missing; called every world tick after RegisterFly, so the strategy survives strategy resets.
    void AppendFly();
}

#endif
