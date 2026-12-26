/*
 * mod-tofubots-adjustments (Tofu Worldview): a player's own bots set their hearthstone where he sets his.
 *
 * The core (Spell::EffectBind) stores the player's new home (Player::SetHomebind) and then sends him SMSG_PLAYERBOUND, which it sends at no other time. ServerScript::CanPacketSend sees that packet on his map thread and queues the place; the world thread gives the same home to every own bot of his party or raid that is online, wherever it stands. No playerbots file is edited and there is no conf key.
 *
 * A bot whose automatic hearthstone is off (BotAutoBehaviors.h) is left alone. "sync hearthstone" (TofuBot) sets it at any time, wherever the bot stands, to the home its master has now.
 *
 * Skipped: a bot whose faction the innkeeper attacks, since it could not stay there. One report by the report standard: "Hearthstone set to <place>: all <n> bots."
 */

#include "Creature.h"
#include "DBCEnums.h"
#include "DBCStores.h"
#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "Event.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Strategy.h"
#include "Trigger.h"

#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotAutoBehaviors.h"
#include "BotChannel.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
    using TofuBots::AutoBehaviors::OwnBots;

    std::string const STRATEGY_NAME = "tofu hearthstone";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const CMD_SYNC = "sync hearthstone";
    std::string const ACT_SYNC = "tofu sync hearthstone";

    struct Bound
    {
        ObjectGuid player;
        WorldLocation home;
        uint32 areaId = 0;
        std::unordered_set<ObjectGuid> hostile; // bots the innkeeper is hostile to
    };

    std::mutex queueLock;
    std::vector<Bound> queue;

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
        for (Player* bot : OwnBots(main))
        {
            if (!TofuBots::AutoBehaviors::IsOn(bot, TofuAutonomousAlt::AutoBehavior::Hearthstone) || TofuReception::Ignoring(bot))
                continue;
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

    // An inn town of the other faction, whose innkeeper would attack the bot.
    bool HostileHome(Player* bot, uint32 areaId)
    {
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaId);
        if (!area)
            return false;
        return area->team == (bot->GetTeamId() == TEAM_ALLIANCE ? AREATEAM_HORDE : AREATEAM_ALLY);
    }

    class TofuSyncHearthstoneAction : public Action
    {
    public:
        TofuSyncHearthstoneAction(PlayerbotAI* botAI) : Action(botAI, ACT_SYNC) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!master || event.getOwner() != master || !TofuBots::IsClientPlayer(master) || !TofuBots::IsOwnBot(bot))
                return false;
            uint32 const areaId = master->m_homebindAreaId;
            if (HostileHome(bot, areaId))
            {
                TofuBotReport::Say(bot, "Could not set the hearthstone, " + AreaName(areaId) + " is hostile");
                return false;
            }
            bot->SetHomebind(WorldLocation(master->m_homebindMapId, master->m_homebindX, master->m_homebindY, master->m_homebindZ, 0.0f), areaId);
            TofuBotReport::Say(bot, "Hearthstone set to " + AreaName(areaId));
            return true;
        }
    };

    class TofuHearthstoneStrategy : public Strategy
    {
    public:
        TofuHearthstoneStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_SYNC, { NextAction(ACT_SYNC, ACTION_PASSTHROUGH) }));
        }
    };

    class TofuHearthstoneStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuHearthstoneStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuHearthstoneStrategy(botAI); };
        }
    };

    class TofuHearthstoneTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuHearthstoneTriggerContext()
        {
            creators[CMD_SYNC] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_SYNC); };
        }
    };

    class TofuHearthstoneActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuHearthstoneActionContext()
        {
            creators[ACT_SYNC] = [](PlayerbotAI* botAI) -> Action* { return new TofuSyncHearthstoneAction(botAI); };
        }
    };

    template <class... Ctx>
    void RegisterIn()
    {
        (Ctx::sharedStrategyContexts.Add(new TofuHearthstoneStrategyContext()), ...);
        (Ctx::sharedTriggerContexts.Add(new TofuHearthstoneTriggerContext()), ...);
        (Ctx::sharedActionContexts.Add(new TofuHearthstoneActionContext()), ...);
    }

    void AppendStrategy(std::string& list)
    {
        if (list.find(STRATEGY_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += STRATEGY_ENTRY;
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
            for (Player* bot : OwnBots(player))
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
        if (!registered)
        {
            registered = true;
            RegisterIn<WarriorAiObjectContext, PaladinAiObjectContext, DruidAiObjectContext, DKAiObjectContext, HunterAiObjectContext, MageAiObjectContext, PriestAiObjectContext, RogueAiObjectContext, ShamanAiObjectContext, WarlockAiObjectContext>();
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);

        std::vector<Bound> taken;
        {
            std::lock_guard<std::mutex> guard(queueLock);
            taken.swap(queue);
        }
        for (Bound const& bound : taken)
            SetHomes(bound);
    }

private:
    bool registered = false;
};

void AddSC_tofubots_hearthstone()
{
    new TofuBotHearthstone_ServerScript();
    new TofuBotHearthstone_WorldScript();
}
