/*
 * mod-tofubots-adjustments (Tofu Worldview): "role" for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * "role": the bot says its role (Tank, Healer, Melee, Ranged). "role all" (Unbot's Check Role with no bot targeted, in party chat): one of his bots, the one with the lowest GUID, lists the whole party or raid by role, players and random bots included, and who is offline. The role comes from the talents (PlayerbotAI::IsTank, IsHeal, and IsRanged with bySpec), not from the strategies that are on.
 *
 * No playerbots file is edited and there is no conf key: the strategy "tofu roles" is registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"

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

#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace
{
    char const* const STRATEGY_NAME = "tofu roles";
    char const* const STRATEGY_ENTRY = "+tofu roles";
    char const* const CMD_ROLE = "role";
    char const* const ACT_ROLE = "tofu role";
    char const* const PARAM_ALL = "all";

    std::array<char const*, 4> const ROLES = { "Tank", "Healer", "Melee", "Ranged" };

    size_t RoleOf(Player* player)
    {
        if (PlayerbotAI::IsTank(player, true))
            return 0;
        if (PlayerbotAI::IsHeal(player, true))
            return 1;
        return PlayerbotAI::IsRanged(player, true) ? 3 : 2;
    }

    bool IsRolesBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        return master && master != bot && TofuBots::IsClientPlayer(master) && TofuBots::IsOwnBot(bot);
    }

    // Every own bot of the master in the group hears "role all"; the one with the lowest GUID answers for all.
    bool Speaks(Player* bot, Player* master, Group* group)
    {
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == bot || member->GetGUID().GetRawValue() > bot->GetGUID().GetRawValue() || !TofuBots::IsOwnBot(member))
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            if (memberAI && memberAI->GetMaster() == master)
                return false;
        }
        return true;
    }

    class TofuRoleAction : public Action
    {
    public:
        TofuRoleAction(PlayerbotAI* botAI) : Action(botAI, ACT_ROLE) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!IsRolesBot(bot, botAI) || event.getOwner() != master)
                return false;
            Group* group = bot->GetGroup();
            if (event.getParam() != PARAM_ALL || !group)
            {
                TofuBotReport::Say(bot, ROLES[RoleOf(bot)]);
                return true;
            }
            if (!Speaks(bot, master, group))
                return true;
            std::array<std::vector<std::pair<std::string, std::string>>, ROLES.size()> names;
            std::vector<std::pair<std::string, std::string>> offline;
            for (Group::MemberSlot const& slot : group->GetMemberSlots())
            {
                Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
                if (member)
                    names[RoleOf(member)].push_back({ member->GetName(), "" });
                else
                    offline.push_back({ slot.name, "" });
            }
            for (size_t i = 0; i < ROLES.size(); ++i)
                Tell(std::string(ROLES[i]) + " " + std::to_string(names[i].size()), names[i]);
            Tell("Offline", offline);
            return true;
        }

    private:
        void Tell(std::string const& label, std::vector<std::pair<std::string, std::string>> const& names)
        {
            if (names.empty())
                return;
            for (std::string const& line : TofuBotReport::ResultLines(label, names))
                botAI->TellMaster(line);
        }
    };

    class TofuRolesStrategy : public Strategy
    {
    public:
        TofuRolesStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_ROLE, { NextAction(ACT_ROLE, ACTION_PASSTHROUGH) }));
        }
    };

    class TofuRolesStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuRolesStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuRolesStrategy(botAI); };
        }
    };

    class TofuRolesTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuRolesTriggerContext()
        {
            creators[CMD_ROLE] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_ROLE); };
        }
    };

    class TofuRolesActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuRolesActionContext()
        {
            creators[ACT_ROLE] = [](PlayerbotAI* botAI) -> Action* { return new TofuRoleAction(botAI); };
        }
    };

    void AppendStrategy(std::string& list)
    {
        if (list.find(STRATEGY_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += STRATEGY_ENTRY;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuRolesStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuRolesTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuRolesActionContext());
    }
}

class TofuBotRoles_WorldScript : public WorldScript
{
public:
    TofuBotRoles_WorldScript() : WorldScript("TofuBotRoles_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
            RegisterIn<WarriorAiObjectContext>();
            RegisterIn<PaladinAiObjectContext>();
            RegisterIn<DruidAiObjectContext>();
            RegisterIn<DKAiObjectContext>();
            RegisterIn<HunterAiObjectContext>();
            RegisterIn<MageAiObjectContext>();
            RegisterIn<PriestAiObjectContext>();
            RegisterIn<RogueAiObjectContext>();
            RegisterIn<ShamanAiObjectContext>();
            RegisterIn<WarlockAiObjectContext>();
            LOG_INFO("module", "TofuBotsAdjustments: role command enabled (role for one bot, role all for the whole group, from talents).");
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

void AddSC_tofubots_roles()
{
    new TofuBotRoles_WorldScript();
}
