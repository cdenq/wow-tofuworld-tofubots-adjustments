/*
 * mod-tofubots-adjustments (Tofu Worldview): "harvest" for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * The bot gathers every herb, ore node, and skinnable corpse within Harvest.Range yards of itself that it has the skill and the tool for (stock playerbots' LootObject rules: Herbalism, Mining with a pick, Skinning with a knife), nearest first. It uses stock playerbots' loot list and its "move to loot" and "open loot" actions, so gathering, looting, and storing work as for any bot. It trains nothing. It is an override of its stance and movement mode (BotTools.h): "stop profession", any movement command of the master, or another profession job ends it, and a Stay or Guard bot walks back to its spot afterwards. TofuBot calls it Gather.
 *
 * No playerbots file is edited: the strategy "tofu harvest" is registered into the ten class registries on the first world tick (only when TofuBotsAdjustments.Harvest.Enable is 1 at startup) and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "Config.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Timer.h"

#include "Action.h"
#include "AiObjectContext.h"
#include "ChatCommandTrigger.h"
#include "Event.h"
#include "LootObjectStack.h"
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

#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>

namespace
{
    std::string const STRATEGY_NAME = "tofu harvest";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;

    // One order for everything the bot has the skill for, and one for each kind (Chris, 2026-12-25).
    struct Order
    {
        char const* command;
        char const* action;
        uint32 skill;        // 0: all three
        char const* started; // "Picking herbs (4)."
        char const* nothing;
        char const* cannot;
        char const* done;
    };

    constexpr Order ORDERS[] = {
        { "harvest", "tofu harvest", 0, "Gathering", "Nothing to gather nearby", "", "Done gathering" },
        { "harvest herbs", "tofu harvest herbs", SKILL_HERBALISM, "Picking herbs", "No herbs nearby that it can pick", "Has no Herbalism", "Done picking herbs" },
        { "harvest ore", "tofu harvest ore", SKILL_MINING, "Mining", "No ore nearby that it can mine", "Has no Mining", "Done mining" },
        { "harvest skins", "tofu harvest skins", SKILL_SKINNING, "Skinning", "Nothing nearby that it can skin", "Has no Skinning", "Done skinning" },
    };
    std::string const JOB = "tofu harvest job";

    constexpr uint32 JOB_BASE_MS = 30 * IN_MILLISECONDS;
    constexpr uint32 JOB_PER_TARGET_MS = 20 * IN_MILLISECONDS;
    constexpr uint32 IDLE_END_MS = 3 * IN_MILLISECONDS; // nothing left to do this long: done

    constexpr float LOST_MARGIN = 10.0f; // yards past Harvest.Range: a target this far away is given up

    struct Settings
    {
        bool enable = false;
        float range = 40.0f;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Harvest.Enable", false);
        s.range = std::clamp(sConfigMgr->GetOption<float>("TofuBotsAdjustments.Harvest.Range", 40.0f), 5.0f, 100.0f);
        settings = s;
    }

    struct HarvestJob
    {
        uint32 startMs = 0;
        uint32 timeoutMs = 0;
        uint32 idleSinceMs = 0;
        uint32 targets = 0;
        std::size_t order = 0; // in ORDERS
    };

    std::mutex jobLock;
    std::unordered_map<ObjectGuid, HarvestJob> jobs;

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        return jobs.count(guid) != 0;
    }

    bool GetJob(ObjectGuid guid, HarvestJob& job)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto itr = jobs.find(guid);
        if (itr == jobs.end())
            return false;
        job = itr->second;
        return true;
    }

    void SetJob(ObjectGuid guid, HarvestJob const& job)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs[guid] = job;
    }

    void DropJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs.erase(guid);
    }

    bool IsHarvestBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!settings.enable || !bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    bool IsGatheringSkill(uint32 skill)
    {
        return skill == SKILL_HERBALISM || skill == SKILL_MINING || skill == SKILL_SKINNING;
    }

    class TofuHarvestJobTrigger : public Trigger
    {
    public:
        TofuHarvestJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override
        {
            return bot && !TofuBots::Tools::Fighting(bot) && HasJob(bot->GetGUID());
        }
    };

    class TofuHarvestAction : public Action
    {
    public:
        TofuHarvestAction(PlayerbotAI* botAI, std::size_t order) : Action(botAI, ORDERS[order].action), _order(order) {}

        bool Execute(Event event) override
        {
            if (!IsHarvestBot(bot, botAI) || event.getOwner() != botAI->GetMaster() || !bot->IsAlive())
                return false;

            if (bot->IsInCombat())
            {
                TofuBotReport::Say(bot, "Cannot gather, in combat");
                return true;
            }

            Order const& order = ORDERS[_order];
            if (order.skill && !bot->HasSkill(order.skill))
            {
                TofuBotReport::Say(bot, order.cannot);
                return true;
            }

            LootObjectStack* available = AI_VALUE(LootObjectStack*, "available loot");
            uint32 targets = 0;
            auto consider = [&](ObjectGuid guid)
            {
                WorldObject* object = botAI->GetWorldObject(guid);
                if (!object || bot->GetExactDist(object) > settings.range)
                    return;
                LootObject loot(bot, guid);
                if (loot.IsEmpty() || !IsGatheringSkill(loot.skillId) || (order.skill && loot.skillId != order.skill) || !loot.IsLootPossible(bot))
                    return;
                available->Add(guid); // false when stock has it on its list already
                ++targets;
            };
            for (ObjectGuid guid : AI_VALUE(GuidVector, "nearest game objects"))
                consider(guid);
            for (ObjectGuid guid : AI_VALUE(GuidVector, "nearest corpses"))
                consider(guid);

            if (!targets)
            {
                TofuBotReport::Say(bot, order.nothing);
                return true;
            }
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Harvest);
            HarvestJob job;
            job.startMs = getMSTime();
            job.timeoutMs = JOB_BASE_MS + targets * JOB_PER_TARGET_MS;
            job.targets = targets;
            job.order = _order;
            SetJob(bot->GetGUID(), job);
            TofuBotReport::Say(bot, order.started, std::to_string(targets));
            return true;
        }

    private:
        std::size_t _order;
    };

    // Runs the stock loot actions in their stock order until nothing is left to gather.
    class TofuHarvestJobAction : public Action
    {
    public:
        TofuHarvestJobAction(PlayerbotAI* botAI) : Action(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            HarvestJob job;
            if (!GetJob(bot->GetGUID(), job))
                return false;
            if (!IsHarvestBot(bot, botAI) || !bot->IsAlive() || getMSTimeDiff(job.startMs, getMSTime()) > job.timeoutMs)
            {
                DropJob(bot->GetGUID());
                return false;
            }

            bool acted = false;
            uint32 const skill = ORDERS[job.order].skill;
            LootObjectStack* available = AI_VALUE(LootObjectStack*, "available loot");
            if (bot->IsNonMeleeSpellCast(false) || bot->GetLootGUID() || available->IsLootPending())
                acted = true; // gathering cast or loot window under way
            else if (WorldObject* object = botAI->GetWorldObject(AI_VALUE(LootObject, "loot target").guid); object && bot->GetExactDist(object) > settings.range + LOST_MARGIN)
            {
                // A summon took the bot away from it.
                available->Remove(object->GetGUID());
                context->GetValue<LootObject>("loot target")->Set(LootObject());
                acted = true;
            }
            else if (AI_VALUE(bool, "can loot"))
                acted = botAI->DoSpecificAction("open loot", Event(), true);
            else
            {
                LootObject target = AI_VALUE(LootObject, "loot target");
                if (!target.IsEmpty() && available->CanAttemptLoot(target.guid) && target.IsLootPossible(bot))
                    acted = botAI->DoSpecificAction("move to loot", Event(), true);
                // Not stock "loot": it refuses in a Free For All group and looks only LootDistance yards far.
                if (!acted)
                    if (LootObject next = available->GetLoot(settings.range); !next.IsEmpty())
                    {
                        // An order for one kind leaves the rest of the stock list alone.
                        if (skill && next.skillId != skill)
                            available->Remove(next.guid);
                        else
                            context->GetValue<LootObject>("loot target")->Set(next);
                        acted = true;
                    }
            }

            if (acted)
                job.idleSinceMs = 0;
            else if (!job.idleSinceMs)
                job.idleSinceMs = getMSTime();
            else if (getMSTimeDiff(job.idleSinceMs, getMSTime()) > IDLE_END_MS)
            {
                DropJob(bot->GetGUID());
                TofuBotReport::Say(bot, ORDERS[job.order].done);
                return true;
            }
            SetJob(bot->GetGUID(), job);
            return true;
        }
    };

    class TofuHarvestStrategy : public Strategy
    {
    public:
        TofuHarvestStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            for (Order const& order : ORDERS)
                triggers.push_back(new TriggerNode(order.command, { NextAction(order.action, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuHarvestStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuHarvestStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuHarvestStrategy(botAI); };
        }
    };

    class TofuHarvestTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuHarvestTriggerContext()
        {
            Add<0>();
            Add<1>();
            Add<2>();
            Add<3>();
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuHarvestJobTrigger(botAI); };
        }

    private:
        template <std::size_t I>
        void Add()
        {
            creators[ORDERS[I].command] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, ORDERS[I].command); };
        }
    };

    class TofuHarvestActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuHarvestActionContext()
        {
            Add<0>();
            Add<1>();
            Add<2>();
            Add<3>();
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuHarvestJobAction(botAI); };
        }

    private:
        template <std::size_t I>
        void Add()
        {
            creators[ORDERS[I].action] = [](PlayerbotAI* botAI) -> Action* { return new TofuHarvestAction(botAI, I); };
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
        Ctx::sharedStrategyContexts.Add(new TofuHarvestStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuHarvestTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuHarvestActionContext());
    }
}

class TofuBotHarvest_WorldScript : public WorldScript
{
public:
    TofuBotHarvest_WorldScript() : WorldScript("TofuBotHarvest_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (registered)
        {
            if (appended)
                AppendAll();
            return;
        }
        registered = true;
        if (!settings.enable)
            return;

        TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::Harvest, { [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/) -> std::optional<TofuBots::Tools::Stopped>
        {
            if (!HasJob(bot->GetGUID()))
                return std::nullopt;
            DropJob(bot->GetGUID());
            return TofuBots::Tools::Stopped{ "gathering", "" };
        } });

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
        AppendAll();
        appended = true;
        LOG_INFO("module", "TofuBotsAdjustments: harvest enabled (herbs, ore, and skinnable corpses within {} yards).", static_cast<uint32>(settings.range));
    }

private:
    static void AppendAll()
    {
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

    bool registered = false;
    bool appended = false;
};

class TofuBotHarvest_PlayerScript : public PlayerScript
{
public:
    TofuBotHarvest_PlayerScript() : PlayerScript("TofuBotHarvest_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            DropJob(player->GetGUID());
    }
};

void AddSC_tofubots_harvest()
{
    new TofuBotHarvest_WorldScript();
    new TofuBotHarvest_PlayerScript();
}
