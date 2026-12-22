/*
 * mod-tofubots-adjustments (Tofu Worldview): daily, weekly, and monthly quest resets for bots that are online.
 *
 * World::ResetDailyQuests, ResetWeeklyQuests, and ResetMonthlyQuests delete the saved rows of every character, then clear the lists in memory only for the sessions WorldSessionMgr knows. Playerbots run on headless sessions that are never added there, so an online bot kept its lists, could not take or turn in those quests again, and wrote the old list back to the database with its next turn-in. This file clears the same lists for every headless player when the core moves the reset time forward. The core resets on the world thread before the maps update, and WorldScript::OnUpdate runs on the same thread after them, in the same world tick.
 *
 * No conf keys: without it the bots miss a reset the core means for everyone.
 */

#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldSession.h"
#include "WorldState.h"
#include "WorldStateDefines.h"

#include <array>
#include <shared_mutex>

namespace
{
    struct Reset
    {
        uint32 worldState; // holds the time of the next reset
        char const* name;
        void (Player::*clear)();
        uint64 next = 0;   // as last seen, 0 before the first look
    };

    std::array<Reset, 3> resets = { {
        { WORLD_STATE_CUSTOM_DAILY_QUEST_RESET_TIME, "daily", &Player::ResetDailyQuestStatus },
        { WORLD_STATE_CUSTOM_WEEKLY_QUEST_RESET_TIME, "weekly", &Player::ResetWeeklyQuestStatus },
        { WORLD_STATE_CUSTOM_MONTHLY_QUEST_RESET_TIME, "monthly", &Player::ResetMonthlyQuestStatus },
    } };

    uint32 ClearOnBots(void (Player::*clear)())
    {
        uint32 bots = 0;
        std::shared_lock<std::shared_mutex> guard(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
            if (player && player->GetSession() && player->GetSession()->IsHeadless())
            {
                (player->*clear)();
                ++bots;
            }
        return bots;
    }
}

class TofuBotResets_WorldScript : public WorldScript
{
public:
    TofuBotResets_WorldScript() : WorldScript("TofuBotResets_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 /*diff*/) override
    {
        for (Reset& reset : resets)
        {
            uint64 const next = sWorldState->getWorldState(reset.worldState);
            if (next == reset.next)
                continue;
            bool const passed = reset.next && next > reset.next;
            reset.next = next;
            if (passed)
                LOG_INFO("module", "TofuBotsAdjustments: {} quest reset: cleared on {} online bot(s).", reset.name, ClearOnBots(reset.clear));
        }
    }
};

void AddSC_tofubots_resets()
{
    new TofuBotResets_WorldScript();
}
