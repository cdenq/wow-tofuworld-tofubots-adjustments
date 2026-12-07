/*
 * mod-tofubots-adjustments, dailies (Tofu Worldview): helpers BotDailies.cpp shares with the dailies follow and dailies healer strategies (defined in BotDailies.cpp, which reads the TofuBotsAdjustments.Dailies.* keys).
 */

#ifndef TOFUBOTS_DAILIES_COMMON_H
#define TOFUBOTS_DAILIES_COMMON_H

class Player;
class Unit;

namespace TofuBots::Dailies
{
    // Elite, rare elite, or boss rank above TofuBotsAdjustments.Dailies.BigBossLevel (a plain rare is not elite).
    bool IsBigBoss(Unit* unit);

    // The bot's group is fighting a big boss: a living big boss is the current victim of, or attacks, the bot, its master, or a group member on the bot's map within BIG_BOSS_RANGE yards of it. Cached per bot for BIG_BOSS_CACHE_MS; safe from map threads.
    bool InBigBossFight(Player* bot);
}

#endif
