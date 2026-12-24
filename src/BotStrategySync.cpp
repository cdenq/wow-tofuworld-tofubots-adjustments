/*
 * mod-tofubots-adjustments (Tofu Worldview): keeps the module's always-on strategies ("+tofu ..." in playerbots' CombatStrategies and NonCombatStrategies) on every bot that is not a random bot.
 *
 * Why: at an altbot's or class bot's login PlayerbotMgr runs ResetStrategies and then PlayerbotRepository::Load, which clears both engines and applies the co and nc lists saved in acore_playerbots.playerbots_db_store at the bot's last co/nc change (TofuBot's stance buttons save one). A list saved before a Tofu strategy existed drops that strategy until the next strategy reset, so its commands do nothing (seen 2026-12-18: "skills" on Aliveordead).
 *
 * How: the world thread copies the "+tofu ..." entries of both lists every SNAPSHOT_MS; each bot's own update (its map thread) checks them every CHECK_MS and adds the missing ones with ChangeStrategy. No conf key.
 */

#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"

#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"

#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    constexpr uint32 SNAPSHOT_MS = 5 * IN_MILLISECONDS;
    constexpr uint32 CHECK_MS = 5 * IN_MILLISECONDS;
    char const* const PREFIX = "+tofu ";

    std::mutex syncLock;
    std::vector<std::string> combatEntries;    // "+tofu ..." of CombatStrategies (under syncLock)
    std::vector<std::string> nonCombatEntries; // "+tofu ..." of NonCombatStrategies (under syncLock)
    std::unordered_map<ObjectGuid, uint32> lastCheck; // bot -> getMSTime() of its last check (under syncLock)

    std::vector<std::string> TofuEntries(std::string const& list)
    {
        std::vector<std::string> entries;
        size_t start = 0;
        while (start <= list.size())
        {
            size_t const end = list.find(',', start);
            std::string const entry = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (entry.rfind(PREFIX, 0) == 0)
                entries.push_back(entry);
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        return entries;
    }

    void Ensure(Player* bot, PlayerbotAI* botAI, std::vector<std::string> const& entries, BotState state, char const* engine)
    {
        for (std::string const& entry : entries)
        {
            std::string const name = entry.substr(1);
            if (botAI->HasStrategy(name, state))
                continue;
            botAI->ChangeStrategy(entry, state);
            LOG_INFO("module", "TofuBotsAdjustments: put strategy '{}' back on {} ({} engine; its saved strategy list did not have it).", name, bot->GetName(), engine);
        }
    }
}

class TofuBotStrategySync_WorldScript : public WorldScript
{
public:
    TofuBotStrategySync_WorldScript() : WorldScript("TofuBotStrategySync_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 diff) override
    {
        sinceSnapshot += diff;
        if (logged && sinceSnapshot < SNAPSHOT_MS)
            return;
        sinceSnapshot = 0;
        std::vector<std::string> combat = TofuEntries(sPlayerbotAIConfig.CombatStrategies);
        std::vector<std::string> nonCombat = TofuEntries(sPlayerbotAIConfig.NonCombatStrategies);
        {
            std::lock_guard<std::mutex> guard(syncLock);
            combatEntries = std::move(combat);
            nonCombatEntries = std::move(nonCombat);
        }
        if (!logged)
        {
            logged = true;
            LOG_INFO("module", "TofuBotsAdjustments: strategy sync enabled (Tofu strategies put back on bots whose saved strategy list lacks them, checked every {} s).", CHECK_MS / IN_MILLISECONDS);
        }
    }

private:
    uint32 sinceSnapshot = 0;
    bool logged = false;
};

class TofuBotStrategySync_PlayerScript : public PlayerScript
{
public:
    TofuBotStrategySync_PlayerScript() : PlayerScript("TofuBotStrategySync_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!player || !player->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI)
            return;
        std::vector<std::string> combat, nonCombat;
        {
            std::lock_guard<std::mutex> guard(syncLock);
            uint32 const now = getMSTime();
            auto itr = lastCheck.find(player->GetGUID());
            if (itr != lastCheck.end() && getMSTimeDiff(itr->second, now) < CHECK_MS)
                return;
            lastCheck[player->GetGUID()] = now;
            combat = combatEntries;
            nonCombat = nonCombatEntries;
        }
        if (sRandomPlayerbotMgr.IsRandomBot(player))
            return; // random bots use the RandomBot lists, which have no Tofu entries
        Ensure(player, botAI, combat, BOT_STATE_COMBAT, "combat");
        Ensure(player, botAI, nonCombat, BOT_STATE_NON_COMBAT, "non-combat");
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(syncLock);
        lastCheck.erase(player->GetGUID());
    }
};

void AddSC_tofubots_strategy_sync()
{
    new TofuBotStrategySync_WorldScript();
    new TofuBotStrategySync_PlayerScript();
}
