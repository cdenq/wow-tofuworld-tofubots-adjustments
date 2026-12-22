/*
 * mod-tofubots-adjustments (Tofu Worldview): a player's own bots set their hearthstone where he sets his.
 *
 * The core (Spell::EffectBind) stores the player's new home (Player::SetHomebind) and then sends him SMSG_PLAYERBOUND, which it sends at no other time. ServerScript::CanPacketSend sees that packet on his map thread and queues the place; the world thread gives the same home to every own bot of his party or raid that is online, wherever it stands. No playerbots file is edited and there is no conf key.
 *
 * Skipped: a bot whose faction the innkeeper attacks, since it could not stay there. One report by the report standard: "Hearthstone set to <place>: all <n> bots."
 */

#include "Creature.h"
#include "DBCStores.h"
#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "BotChannel.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
    struct Bound
    {
        ObjectGuid player;
        WorldLocation home;
        uint32 areaId = 0;
        std::unordered_set<ObjectGuid> hostile; // bots the innkeeper is hostile to
    };

    std::mutex queueLock;
    std::vector<Bound> queue;

    std::vector<Player*> OwnBotsInGroup(Player* main)
    {
        std::vector<Player*> bots;
        Group* group = main->GetGroup();
        if (!group)
            return bots;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* bot = ref->GetSource();
            if (!bot || bot == main || !bot->IsInWorld() || !TofuBots::IsOwnBot(bot))
                continue;
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            if (botAI && botAI->GetMaster() == main)
                bots.push_back(bot);
        }
        return bots;
    }

    std::string AreaName(uint32 areaId)
    {
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaId);
        return area && area->area_name[0] ? area->area_name[0] : "your inn";
    }

    void SetHomes(Bound const& bound)
    {
        Player* main = ObjectAccessor::FindConnectedPlayer(bound.player);
        if (!main)
            return;
        std::vector<TofuBotReport::BotResult> results;
        for (Player* bot : OwnBotsInGroup(main))
        {
            TofuBotReport::BotResult result;
            result.bot = bot->GetName();
            if (bound.hostile.count(bot->GetGUID()))
            {
                result.result = "Innkeeper is hostile";
                result.counted = false;
            }
            else
                bot->SetHomebind(bound.home, bound.areaId);
            results.push_back(result);
        }
        if (results.empty())
            return;
        for (std::string const& line : TofuBotReport::Format("Hearthstone set to", AreaName(bound.areaId), results))
            TofuBots::Channel::MasterLine(main, line);
    }
}

class TofuBotHearthstone_ServerScript : public ServerScript
{
public:
    TofuBotHearthstone_ServerScript() : ServerScript("TofuBotHearthstone_ServerScript", { SERVERHOOK_CAN_PACKET_SEND }) {}

    bool CanPacketSend(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != SMSG_PLAYERBOUND || !session)
            return true;
        Player* player = session->GetPlayer();
        if (!TofuBots::IsClientPlayer(player))
            return true;
        Bound bound;
        bound.player = player->GetGUID();
        bound.home = WorldLocation(player->m_homebindMapId, player->m_homebindX, player->m_homebindY, player->m_homebindZ, 0.0f);
        bound.areaId = player->m_homebindAreaId;
        WorldPacket copy(packet);
        copy.rpos(0);
        ObjectGuid innkeeperGuid;
        copy >> innkeeperGuid;
        if (Creature* innkeeper = ObjectAccessor::GetCreature(*player, innkeeperGuid))
            for (Player* bot : OwnBotsInGroup(player))
                if (innkeeper->GetReactionTo(bot) <= REP_HOSTILE)
                    bound.hostile.insert(bot->GetGUID());
        std::lock_guard<std::mutex> guard(queueLock);
        queue.push_back(std::move(bound));
        return true;
    }
};

class TofuBotHearthstone_WorldScript : public WorldScript
{
public:
    TofuBotHearthstone_WorldScript() : WorldScript("TofuBotHearthstone_WorldScript", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnStartup() override
    {
        LOG_INFO("module", "TofuBotsAdjustments: own bots set their hearthstone with their master.");
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        std::vector<Bound> taken;
        {
            std::lock_guard<std::mutex> guard(queueLock);
            taken.swap(queue);
        }
        for (Bound const& bound : taken)
            SetHomes(bound);
    }
};

void AddSC_tofubots_hearthstone()
{
    new TofuBotHearthstone_ServerScript();
    new TofuBotHearthstone_WorldScript();
}
