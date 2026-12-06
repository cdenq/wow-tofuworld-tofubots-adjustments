/*
 * mod-tofubots-adjustments (Tofu Worldview): helpers shared by the module's features.
 */

#ifndef TOFUBOTS_COMMON_H
#define TOFUBOTS_COMMON_H

#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "TofuAutonomousAlt.h"
#include "WorldSession.h"

namespace TofuBots
{
    // A person playing through a game client: a session that is not headless and no PlayerbotAI.
    inline bool IsClientPlayer(Player* player)
    {
        return player && player->GetSession() && !player->GetSession()->IsHeadless() && IsRealPlayer(player);
    }

    enum class BotType
    {
        None,          // no PlayerbotAI: not a playerbot
        SelfBot,       // a player's own character run by playerbots (its master is itself)
        AutonomousAlt, // enrolled with mod-autonomous-altbots and currently running as a bot
        RandomBot,
        AddclassBot,   // .playerbots bot addclass
        AltBot         // any other playerbot: an altbot summoned on demand
    };

    // The kind of playerbot, checked in this order: SelfBot, AutonomousAlt, RandomBot, AddclassBot, AltBot.
    inline BotType GetBotType(Player* player)
    {
        if (!player || !GET_PLAYERBOT_AI(player))
            return BotType::None;
        if (IsSelfBot(player))
            return BotType::SelfBot;
        if (TofuAutonomousAlt::IsActive(player))
            return BotType::AutonomousAlt;
        if (sRandomPlayerbotMgr.IsRandomBot(player))
            return BotType::RandomBot;
        if (sRandomPlayerbotMgr.IsAddclassBot(player))
            return BotType::AddclassBot;
        return BotType::AltBot;
    }

    // A player's own bot: an altbot or class bot, or an autonomous alt while grouped with its player. Random bots and selfbots are not (dailies and gathering run only on own bots).
    inline bool IsOwnBot(Player* bot)
    {
        switch (GetBotType(bot))
        {
            case BotType::AltBot:
            case BotType::AddclassBot:
                return true;
            case BotType::AutonomousAlt:
                return TofuAutonomousAlt::IsAltWithRealPlayer(bot);
            default:
                return false;
        }
    }
}

#endif
