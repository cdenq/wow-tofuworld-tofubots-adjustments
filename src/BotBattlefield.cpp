/*
 * mod-tofubots-adjustments, battlefield (Tofu Worldview): a player's own bots accept the Wintergrasp war invite once their master is in the battle.
 *
 * Why (core 03fe795, Battlefield.cpp): while the battle runs, every character that enters the zone gets a war invite (InvitePlayerToWar records it in InvitedPlayers for TimeForAcceptInvite, 20 s) that only the client's Accept button answers (CMSG_BATTLEFIELD_MGR_ENTRY_INVITE_RESPONSE, WorldSession::HandleBfEntryInviteResponse, which calls Battlefield::PlayerAcceptInviteToWar). Playerbots has no battlefield handling, so a bot never answers; the 5 s invite sweep then calls KickPlayerFromBattlefield and teleports it to the battlefield's kick position.
 *
 * Every CHECK_INTERVAL_MS, on the world thread (WorldScript::OnUpdate; BattlefieldMgr::Update runs on the same thread), while the Wintergrasp battle is on: each invited player that is a player's own bot (TofuBots::IsOwnBot) whose master is a client player already in the war gets Battlefield::PlayerAcceptInviteToWar, the same call the Accept button makes. The core's own checks stay: who is invited at all (level, free slots on the side, not on a flight path), and the invite's expiry. The bot then joins the first battlefield raid of its side with room (Battlefield::AddOrSetPlayerToCorrectBfGroup); its own party is kept as the original group, as for a player.
 *
 * Pull (PullBots): a player who joins from outside the zone (the Dalaran battlemaster queue) is teleported in by BattlefieldWG::OnPlayerJoinWar, but his bots are never invited, because the core invites only characters in the zone or in the queue. Once per join, the first check that finds a client player in the war set takes the own bots from his normal party (his original group while he is in the battlefield raid), invites each with Battlefield::InvitePlayerToWar, the call the Dalaran battlemaster gossip makes, and accepts at once with PlayerAcceptInviteToWar. OnPlayerJoinWar then teleports each bot to its side's start point (the fortress or the faction camp), where its master landed. Skipped, and not tried again until the master leaves and rejoins the war: bots dead, on a taxi, in an instance (dungeon, raid, battleground, arena), below Wintergrasp.PlayerMinLvl, already invited or in the war, or when their side is full.
 *
 * Join on request (TofuBattlefield::JoinWintergrasp, TofuBattlefieldJoin.h): the Journal's Join and Group Join. Both use the same invite and accept as the pull. A player who joined alone is remembered (soloJoins), so that PullBots leaves its bots where they are; the mark goes when it leaves the battle, the invite, or the queue. A bot that is in the zone by itself when the core invites it still follows its master in (AcceptBotInvites), because the core would teleport it out of the zone otherwise.
 */

#include "Battlefield.h"
#include "BattlefieldMgr.h"
#include "Config.h"
#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "TofuBattlefieldJoin.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"
#include "World.h"
#include "WorldConfig.h"

#include <array>
#include <iterator>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr uint32 CHECK_INTERVAL_MS = 1000;
    // The core opens the queue this long before a battle (BattlefieldWG::SetupBattlefield, StartGroupingTimer; npc_wg_queue has the same 15 minutes).
    constexpr uint32 QUEUE_OPENS_MS = 15 * MINUTE * IN_MILLISECONDS;

    struct Settings
    {
        bool enable = false;
        bool pullBots = true;
        bool log = false;
    };

    Settings settings;

    // Client players already handled by the pull since they joined the war. A player who leaves the war set is dropped, so a rejoin pulls again.
    std::unordered_set<ObjectGuid> pulledMasters;

    // Players who asked to join without their bots (JoinWintergrasp), from the request until they leave the battle, the invite, or the queue.
    std::unordered_set<ObjectGuid> soloJoins;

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
            if (!botAI || botAI->GetMaster() != master || TofuReception::Ignoring(bot))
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
            if (soloJoins.find(guid) != soloJoins.end())
                continue;
            Player* master = ObjectAccessor::FindConnectedPlayer(guid);
            if (!master || !master->IsInWorld() || !TofuBots::IsClientPlayer(master))
                continue;
            PullBotsOf(bf, master);
        }
    }

    // Forgets who joined alone once they are in neither the battle, the invites, nor the queue.
    void PruneSoloJoins(Battlefield* bf)
    {
        for (auto itr = soloJoins.begin(); itr != soloJoins.end();)
        {
            bool found = false;
            for (uint8 team = 0; team < PVP_TEAMS_COUNT && !found; ++team)
                found = bf->GetPlayersInWarSet(TeamId(team)).count(*itr) || bf->GetInvitedPlayersMap(TeamId(team)).count(*itr) || bf->GetPlayersQueueSet(TeamId(team)).count(*itr);
            itr = found ? std::next(itr) : soloJoins.erase(itr);
        }
    }

    // Why a player can't be taken to the battle now, as a word of JoinWintergrasp, or nullptr when it can.
    char const* JoinRefusal(Player* player)
    {
        if (!player->IsInWorld() || player->IsBeingTeleported())
            return "busy";
        if (player->IsGameMaster())
            return "gm";
        if (player->GetLevel() < sWorld->getIntConfig(CONFIG_WINTERGRASP_PLR_MIN_LVL))
            return "level";
        if (!player->IsAlive())
            return "dead";
        if (player->IsInFlight())
            return "flight";
        if (player->GetMap()->Instanceable())
            return "instance";
        if (player->IsInCombat())
            return "combat";
        return nullptr;
    }

    uint32 RoomInWar(Battlefield* bf, TeamId team)
    {
        uint32 const taken = bf->GetPlayersInWarCount(team);
        return taken < bf->GetMaxPlayersPerTeam() ? bf->GetMaxPlayersPerTeam() - taken : 0;
    }
}

namespace TofuBattlefield
{
    char const* JoinWintergrasp(Player* player, bool withGroup)
    {
        Battlefield* bf = sBattlefieldMgr->GetBattlefieldByBattleId(BATTLEFIELD_BATTLEID_WG);
        if (!player || !bf || !bf->IsEnabled())
            return "off";
        bool const war = bf->IsWarTime();
        if (!war && bf->GetTimer() > QUEUE_OPENS_MS)
            return "early";

        ObjectGuid const guid = player->GetGUID();
        TeamId const side = player->GetTeamId();
        if (war ? bf->GetPlayersInWarSet(side).count(guid) : bf->GetPlayersQueueSet(side).count(guid))
            return "already";
        if (char const* refusal = JoinRefusal(player))
            return refusal;

        Group* group = player->GetGroup();
        if (group && (group->isBGGroup() || group->isBFGroup()))
            return "busy";

        // The other real players of the group, and how many of the group each side must have room for. Members already in the battle or invited have their place.
        std::vector<Player*> friends;
        std::array<uint32, PVP_TEAMS_COUNT> coming{};
        coming[side] = 1;
        if (withGroup)
        {
            if (!group)
                return "alone";
            if (group->GetLeaderGUID() != guid)
                return "leader";
            for (Group::MemberSlot const& slot : group->GetMemberSlots())
            {
                Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
                if (!member || member == player || InWarOrInvited(bf, member))
                    continue;
                ++coming[member->GetTeamId()];
                if (TofuBots::IsClientPlayer(member) && !JoinRefusal(member))
                    friends.push_back(member);
            }
        }
        if (war)
        {
            // The presser's own open invite already holds its place.
            if (InWarOrInvited(bf, player))
                --coming[side];
            for (uint8 team = 0; team < PVP_TEAMS_COUNT; ++team)
                if (coming[team] > RoomInWar(bf, TeamId(team)))
                    return "full";
        }
        else
            for (uint8 team = 0; team < PVP_TEAMS_COUNT; ++team)
                if (coming[team] + bf->GetPlayersQueueSet(TeamId(team)).size() > bf->GetMaxPlayersPerTeam())
                    return "full";

        if (withGroup)
            soloJoins.erase(guid);
        else
            soloJoins.insert(guid);

        if (war)
        {
            // The invite's pop-up closes again at once: the client hides it when it enters the battle.
            bf->InvitePlayerToWar(player);
            bf->PlayerAcceptInviteToWar(player);
            if (!bf->GetPlayersInWarSet(player->GetTeamId()).count(guid))
            {
                soloJoins.erase(guid);
                return "failed";
            }
            for (Player* member : friends)
                bf->InvitePlayerToWar(member);
            return "ok";
        }

        bf->PlayerAcceptInviteToQueue(player);
        for (Player* member : friends)
            bf->InvitePlayerToQueue(member);
        return "queued";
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

        Battlefield* bf = sBattlefieldMgr->GetBattlefieldByBattleId(BATTLEFIELD_BATTLEID_WG);
        if (bf && !soloJoins.empty())
            PruneSoloJoins(bf);
        if (!settings.enable)
            return;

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
