/*
 * mod-tofubots-adjustments, battlefield (Tofu Worldview): a player's own bots accept the Wintergrasp war invite once their master is in the battle.
 *
 * Why (core 03fe795, Battlefield.cpp): while the battle runs, every character that enters the zone gets a war invite (InvitePlayerToWar records it in InvitedPlayers for TimeForAcceptInvite, 20 s) that only the client's Accept button answers (CMSG_BATTLEFIELD_MGR_ENTRY_INVITE_RESPONSE, WorldSession::HandleBfEntryInviteResponse, which calls Battlefield::PlayerAcceptInviteToWar). Playerbots has no battlefield handling, so a bot never answers; the 5 s invite sweep then calls KickPlayerFromBattlefield and teleports it to the battlefield's kick position.
 *
 * Every CHECK_INTERVAL_MS, on the world thread (WorldScript::OnUpdate; BattlefieldMgr::Update runs on the same thread), while the Wintergrasp battle is on: each invited player that is a player's own bot (TofuBots::IsOwnBot) whose master is a client player already in the war gets Battlefield::PlayerAcceptInviteToWar, the same call the Accept button makes. The core's own checks stay: who is invited at all (level, free slots on the side, not on a flight path), and the invite's expiry. The bot then joins the first battlefield raid of its side with room (Battlefield::AddOrSetPlayerToCorrectBfGroup); its own party is kept as the original group, as for a player.
 *
 * Pull (PullBots): a player who joins from outside the zone (the Dalaran battlemaster queue) is teleported in by BattlefieldWG::OnPlayerJoinWar, but his bots are never invited, because the core invites only characters in the zone or in the queue. Once per join, the first check that finds a client player in the war set takes the own bots from his normal party (his original group while he is in the battlefield raid), invites each with Battlefield::InvitePlayerToWar, the call the Dalaran battlemaster gossip makes, and accepts at once with PlayerAcceptInviteToWar. OnPlayerJoinWar then teleports each bot to its side's start point (the fortress or the faction camp), where its master landed. Skipped, and not tried again until the master leaves and rejoins the war: bots dead, on a taxi, in an instance (dungeon, raid, battleground, arena), below Wintergrasp.PlayerMinLvl, already invited or in the war, or when their side is full.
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
#include "World.h"
#include "WorldConfig.h"

#include <unordered_set>
#include <vector>

namespace
{
    constexpr uint32 CHECK_INTERVAL_MS = 1000;

    struct Settings
    {
        bool enable = false;
        bool pullBots = true;
        bool log = false;
    };

    Settings settings;

    // Client players already handled by the pull since they joined the war. A player who leaves the war set is dropped, so a rejoin pulls again.
    std::unordered_set<ObjectGuid> pulledMasters;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Battlefield.Enable", false);
        s.pullBots = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Battlefield.PullBots", true);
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


    bool InWarOrInvited(Battlefield* bf, Player* player)
    {
        TeamId const team = player->GetTeamId();
        GuidUnorderedSet const& inWar = bf->GetPlayersInWarSet(team);
        if (inWar.find(player->GetGUID()) != inWar.end())
            return true;
        auto const& invited = bf->GetInvitedPlayersMap(team);
        return invited.find(player->GetGUID()) != invited.end();
    }

    // The reason a bot cannot be pulled now, or nullptr when it can.
    char const* PullRefusal(Battlefield* bf, Player* bot)
    {
        if (!bot->IsInWorld())
            return "not in world";
        if (!bot->IsAlive())
            return "dead";
        if (bot->IsInFlight())
            return "on a taxi";
        if (bot->GetMap()->Instanceable())
            return "in an instance";
        if (bot->GetLevel() < sWorld->getIntConfig(CONFIG_WINTERGRASP_PLR_MIN_LVL))
            return "below the minimum level";
        if (InWarOrInvited(bf, bot))
            return "already invited or in the battle";
        if (!bf->HasWarVacancy(bot->GetTeamId()))
            return "its side is full";
        return nullptr;
    }

    // World thread only. Pulls the own bots of one client player who has just joined the war.
    void PullBotsOf(Battlefield* bf, Player* master)
    {
        Group* party = master->GetOriginalGroup();
        if (!party)
            party = master->GetGroup();
        if (!party || party->isBGGroup() || party->isBFGroup())
            return;

        // Copy: joining the war changes the bot's group references.
        std::vector<ObjectGuid> members;
        for (Group::MemberSlot const& slot : party->GetMemberSlots())
            members.push_back(slot.guid);

        for (ObjectGuid const& guid : members)
        {
            Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
            if (!bot || bot == master || !TofuBots::IsOwnBot(bot))
                continue;
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            if (!botAI || botAI->GetMaster() != master)
                continue;

            if (char const* refusal = PullRefusal(bf, bot))
            {
                if (settings.log)
                    LOG_INFO("module", "TofuBotsAdjustments: {} was not pulled into battlefield {} with {} ({}).", bot->GetName(), bf->GetBattleId(), master->GetName(), refusal);
                continue;
            }

            uint32 const fromZone = bot->GetZoneId();
            bf->InvitePlayerToWar(bot);
            bf->PlayerAcceptInviteToWar(bot);

            if (settings.log)
            {
                GuidUnorderedSet const& inWar = bf->GetPlayersInWarSet(bot->GetTeamId());
                bool const joined = inWar.find(bot->GetGUID()) != inWar.end();
                if (joined)
                    LOG_INFO("module", "TofuBotsAdjustments: {} joined the battle of battlefield {} with {} from zone {}.", bot->GetName(), bf->GetBattleId(), master->GetName(), fromZone);
                else
                    LOG_INFO("module", "TofuBotsAdjustments: {} could not join the battle of battlefield {} with {}.", bot->GetName(), bf->GetBattleId(), master->GetName());
            }
        }
    }

    // World thread only. Pulls once for each client player new in the war set; forgets players no longer in it.
    void PullBots(Battlefield* bf)
    {
        std::unordered_set<ObjectGuid> inWarNow;
        std::vector<ObjectGuid> newMasters;
        for (uint8 team = 0; team < PVP_TEAMS_COUNT; ++team)
            for (ObjectGuid const& guid : bf->GetPlayersInWarSet(TeamId(team)))
            {
                inWarNow.insert(guid);
                if (pulledMasters.find(guid) == pulledMasters.end())
                    newMasters.push_back(guid);
            }

        for (auto itr = pulledMasters.begin(); itr != pulledMasters.end();)
        {
            if (inWarNow.find(*itr) == inWarNow.end())
                itr = pulledMasters.erase(itr);
            else
                ++itr;
        }

        for (ObjectGuid const& guid : newMasters)
        {
            // Bots in the war set are marked too, so they are never treated as a master later.
            pulledMasters.insert(guid);
            Player* master = ObjectAccessor::FindConnectedPlayer(guid);
            if (!master || !master->IsInWorld() || !TofuBots::IsClientPlayer(master))
                continue;
            PullBotsOf(bf, master);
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
        LOG_INFO("module", "TofuBotsAdjustments: battlefield invites {} (own bots accept the Wintergrasp war invite once their master is in the battle; pull bots {}; log {}).", settings.enable ? "enabled" : "disabled", settings.pullBots ? 1 : 0, settings.log ? 1 : 0);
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
        {
            pulledMasters.clear();
            return;
        }
        if (settings.pullBots)
            PullBots(bf);
        AcceptBotInvites(bf);
    }

private:
    uint32 timer = 0;
};

void AddSC_tofubots_battlefield()
{
    new TofuBotBattlefield_WorldScript();
}
