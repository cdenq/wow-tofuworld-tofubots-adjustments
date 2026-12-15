/*
 * mod-tofubots-adjustments, battlefield (Tofu Worldview): a player's own bots accept the Wintergrasp war invite once their master is in the battle.
 *
 * Why (core 03fe795, Battlefield.cpp): while the battle runs, every character that enters the zone gets a war invite (InvitePlayerToWar records it in InvitedPlayers for TimeForAcceptInvite, 20 s) that only the client's Accept button answers (CMSG_BATTLEFIELD_MGR_ENTRY_INVITE_RESPONSE, WorldSession::HandleBfEntryInviteResponse, which calls Battlefield::PlayerAcceptInviteToWar). Playerbots has no battlefield handling, so a bot never answers; the 5 s invite sweep then calls KickPlayerFromBattlefield and teleports it to the battlefield's kick position.
 *
 * Every CHECK_INTERVAL_MS, on the world thread (WorldScript::OnUpdate; BattlefieldMgr::Update runs on the same thread), while the Wintergrasp battle is on: each invited player that is a player's own bot (TofuBots::IsOwnBot) whose master is a client player already in the war gets Battlefield::PlayerAcceptInviteToWar, the same call the Accept button makes. The core's own checks stay: who is invited at all (level, free slots on the side, not on a flight path), and the invite's expiry. The bot then joins the first battlefield raid of its side with room (Battlefield::AddOrSetPlayerToCorrectBfGroup); its own party is kept as the original group, as for a player.
 */

#include "Battlefield.h"
#include "BattlefieldMgr.h"
#include "Config.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "TofuBotsCommon.h"

#include <vector>

namespace
{
    constexpr uint32 CHECK_INTERVAL_MS = 1000;

    struct Settings
    {
        bool enable = false;
        bool log = false;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Battlefield.Enable", false);
        s.log = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Battlefield.Log", false);
        settings = s;
    }

    // The bot's master when the bot is a player's own bot and its master is a client player in this battlefield's war; else nullptr.
    Player* MasterInWar(Battlefield* bf, Player* bot)
    {
        if (!TofuBots::IsOwnBot(bot))
            return nullptr;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI)
            return nullptr;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master) || !master->IsInWorld())
            return nullptr;
        GuidUnorderedSet const& inWar = bf->GetPlayersInWarSet(master->GetTeamId());
        if (inWar.find(master->GetGUID()) == inWar.end())
            return nullptr;
        return master;
    }

    // World thread only.
    void AcceptBotInvites(Battlefield* bf)
    {
        for (uint8 team = 0; team < PVP_TEAMS_COUNT; ++team)
        {
            // Copy: PlayerAcceptInviteToWar erases from the invited map.
            std::vector<ObjectGuid> invited;
            for (auto const& entry : bf->GetInvitedPlayersMap(TeamId(team)))
                invited.push_back(entry.first);

            for (ObjectGuid const& guid : invited)
            {
                Player* bot = ObjectAccessor::FindPlayer(guid);
                if (!bot || !bot->IsInWorld() || bot->GetZoneId() != bf->GetZoneId())
                    continue;
                Player* master = MasterInWar(bf, bot);
                if (!master)
                    continue;

                bf->PlayerAcceptInviteToWar(bot);

                if (settings.log)
                {
                    GuidUnorderedSet const& inWar = bf->GetPlayersInWarSet(bot->GetTeamId());
                    bool const joined = inWar.find(bot->GetGUID()) != inWar.end();
                    LOG_INFO("module", "TofuBotsAdjustments: {} {} the war invite of battlefield {} with {}.", bot->GetName(), joined ? "accepted" : "could not accept", bf->GetBattleId(), master->GetName());
                }
            }
        }
    }
}

class TofuBotBattlefield_WorldScript : public WorldScript
{
public:
    TofuBotBattlefield_WorldScript() : WorldScript("TofuBotBattlefield_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnStartup() override
    {
        LOG_INFO("module", "TofuBotsAdjustments: battlefield invites {} (own bots accept the Wintergrasp war invite once their master is in the battle, log {}).", settings.enable ? "enabled" : "disabled", settings.log ? 1 : 0);
    }

    void OnUpdate(uint32 diff) override
    {
        timer += diff;
        if (timer < CHECK_INTERVAL_MS)
            return;
        timer = 0;
        if (!settings.enable)
            return;

        Battlefield* bf = sBattlefieldMgr->GetBattlefieldByBattleId(BATTLEFIELD_BATTLEID_WG);
        if (!bf || !bf->IsEnabled() || !bf->IsWarTime())
            return;
        AcceptBotInvites(bf);
    }

private:
    uint32 timer = 0;
};

void AddSC_tofubots_battlefield()
{
    new TofuBotBattlefield_WorldScript();
}
