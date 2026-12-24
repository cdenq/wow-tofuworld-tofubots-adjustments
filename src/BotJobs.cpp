/*
 * mod-tofubots-adjustments (Tofu Worldview): the jobs (Chris, 2026-12-24): Normal, Dailies, and Gathering in one place. A bot has exactly one, saved as the toggle "job" (no row: Normal). Each job registers what it changes (Hooks); this file is the only one that applies them, every APPLY_MS on the bot's own update, so a stock strategy reset is undone within that time. The role (BotRoles.cpp) is applied right after the jobs.
 *
 * Commands (master only, whisper or party chat): "job <normal|dailies|gathering>", and "job" alone says which one it has. "dailies" and "gathering <defensive|aggressive|off>" set the same thing (BotDailies.cpp, BotGathering.cpp).
 *
 * Settings from before the jobs (toggles "dailies", "gathering defensive", and "gathering aggressive") become the job at the first look and are deleted.
 */

#include "BotJobs.h"

#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotRoles.h"
#include "BotToggles.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <array>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    using TofuBots::Jobs::Hooks;
    using TofuBots::Jobs::Job;

    std::string const TOGGLE = "job";
    std::string const STRATEGY_NAME = "tofu jobs";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const COMMAND = "job";
    std::string const ACT_COMMAND = "tofu job";
    constexpr uint32 APPLY_MS = 2000;

    std::array<Hooks, static_cast<size_t>(Job::Count)> hooks; // set on the first world tick, before any bot is in the world

    std::mutex lookLock;
    std::unordered_map<ObjectGuid, uint32> lastLook; // by bot

    // The saved job, whatever the bot is.
    Job Saved(uint32 guid)
    {
        if (std::string const value = TofuBots::Toggles::GetValue(guid, TOGGLE); !value.empty())
            return TofuBots::Jobs::Named(value).value_or(Job::Normal);
        Job old = Job::Normal;
        if (TofuBots::Toggles::IsOn(guid, "gathering aggressive") || TofuBots::Toggles::IsOn(guid, "gathering defensive"))
            old = Job::Gathering;
        else if (TofuBots::Toggles::IsOn(guid, "dailies"))
            old = Job::Dailies;
        if (old == Job::Normal)
            return old;
        TofuBots::Toggles::SetValue(guid, TOGGLE, TofuBots::Jobs::Name(old));
        for (char const* toggle : { "gathering aggressive", "gathering defensive", "dailies" })
            if (TofuBots::Toggles::IsOn(guid, toggle))
                TofuBots::Toggles::Set(guid, toggle, false);
        return old;
    }

    void ApplyAll(Player* bot, PlayerbotAI* botAI)
    {
        for (Hooks const& hook : hooks)
            if (hook.apply)
                hook.apply(bot, botAI);
        TofuBots::Roles::Apply(bot, botAI); // last: a job may put the talents' rotation back
    }

    class TofuJobAction : public Action
    {
    public:
        TofuJobAction(PlayerbotAI* botAI) : Action(botAI, ACT_COMMAND) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!master || master == bot || event.getOwner() != master || !TofuBots::IsClientPlayer(master) || !TofuBots::IsOwnBot(bot))
                return false;
            std::string const name = event.getParam();
            if (!name.empty())
            {
                std::optional<Job> const job = TofuBots::Jobs::Named(name);
                if (!job)
                {
                    botAI->TellMaster("Use: job normal, job dailies, or job gathering.");
                    return true;
                }
                Hooks const& hook = TofuBots::Jobs::HooksOf(*job);
                if (*job != Job::Normal && (!hook.fits || !hook.fits(bot)))
                {
                    TofuBotReport::Say(bot, std::string("Cannot take the job ") + TofuBots::Jobs::Name(*job));
                    return true;
                }
                TofuBots::Jobs::Set(bot, botAI, *job);
            }
            TofuBotReport::Say(bot, std::string("Job: ") + TofuBots::Jobs::Name(TofuBots::Jobs::Of(bot)));
            return true;
        }
    };

    class TofuJobsStrategy : public Strategy
    {
    public:
        TofuJobsStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override { triggers.push_back(new TriggerNode(COMMAND, { NextAction(ACT_COMMAND, ACTION_PASSTHROUGH) })); }
    };

    class TofuJobsStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuJobsStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuJobsStrategy(botAI); }; }
    };

    class TofuJobsTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuJobsTriggerContext() { creators[COMMAND] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, COMMAND); }; }
    };

    class TofuJobsActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuJobsActionContext() { creators[ACT_COMMAND] = [](PlayerbotAI* botAI) -> Action* { return new TofuJobAction(botAI); }; }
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
        Ctx::sharedStrategyContexts.Add(new TofuJobsStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuJobsTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuJobsActionContext());
    }
}

namespace TofuBots::Jobs
{
    void Register(Job job, Hooks const& jobHooks) { hooks[static_cast<size_t>(job)] = jobHooks; }

    Hooks const& HooksOf(Job job) { return hooks[static_cast<size_t>(job)]; }

    Job Of(Player* bot)
    {
        if (!bot)
            return Job::Normal;
        Job const job = Saved(bot->GetGUID().GetCounter());
        if (job == Job::Normal)
            return job;
        Hooks const& hook = HooksOf(job);
        return hook.fits && hook.fits(bot) ? job : Job::Normal;
    }

    void Set(Player* bot, PlayerbotAI* botAI, Job job)
    {
        uint32 const guid = bot->GetGUID().GetCounter();
        Saved(guid); // clears the settings from before the jobs
        if (job == Job::Normal)
            TofuBots::Toggles::Set(guid, TOGGLE, false);
        else
            TofuBots::Toggles::SetValue(guid, TOGGLE, Name(job));
        ApplyAll(bot, botAI);
    }

    char const* Name(Job job)
    {
        switch (job)
        {
            case Job::Dailies: return "dailies";
            case Job::Gathering: return "gathering";
            default: return "normal";
        }
    }

    std::optional<Job> Named(std::string const& name)
    {
        for (Job const job : { Job::Normal, Job::Dailies, Job::Gathering })
            if (name == Name(job))
                return job;
        return std::nullopt;
    }
}

class TofuBotJobs_WorldScript : public WorldScript
{
public:
    TofuBotJobs_WorldScript() : WorldScript("TofuBotJobs_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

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
            LOG_INFO("module", "TofuBotsAdjustments: jobs enabled (normal, dailies, gathering; one per bot, applied every {} s).", APPLY_MS / IN_MILLISECONDS);
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotJobs_PlayerScript : public PlayerScript
{
public:
    TofuBotJobs_PlayerScript() : PlayerScript("TofuBotJobs_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!player || !player->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI)
            return;
        uint32 const now = getMSTime();
        {
            std::lock_guard<std::mutex> guard(lookLock);
            uint32& last = lastLook[player->GetGUID()];
            if (last && getMSTimeDiff(last, now) < APPLY_MS)
                return;
            last = now ? now : 1;
        }
        // Random bots never have a job; an autonomous alt on its own does not fit one, so what it had is taken off.
        if (!sRandomPlayerbotMgr.IsRandomBot(player))
            ApplyAll(player, botAI);
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(lookLock);
        lastLook.erase(player->GetGUID());
    }
};

void AddSC_tofubots_jobs()
{
    new TofuBotJobs_WorldScript();
    new TofuBotJobs_PlayerScript();
}
