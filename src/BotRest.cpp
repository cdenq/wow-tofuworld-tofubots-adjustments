/*
 * mod-tofubots-adjustments (Tofu Worldview): Rest Up (Chris, 2026-12-24). Eating and drinking is always an order, never something the bot does on its own: the controller (BotController.cpp) turns stock eating off. The order is "eat" or "drink" (TofuBot's Rest Up), or the automatic behavior "rest" (BotAutoBehaviors.cpp), which the controller sends silently in Default at LOW_PCT health or mana or less.
 *
 * The task is one of the jobs in BotTools.h, so a movement command, a stop command, or another job ends it and the bot does not follow meanwhile. It is done when health and mana are both full. A meal under the food cheat asks for a wait of up to 20 s in which the bot reads no command, so the task looks again every LOOK_MS instead.
 *
 * Undead bots cannibalize instead of eating whenever the spell is ready and a humanoid or undead corpse lies within FEAST_RANGE (Chris, 2026-12-25). They walk to it, but never break Stay or Guard for it. By a bot the spell restores FEAST_PCT of health and of mana a second; a player's own stays at the stock 7% health every 2 s. The world thread adds the difference (Feed). A feast that is broken off goes on as a meal.
 *
 * Bots the controller does not run live keep the stock "eat" and "drink".
 */

#include "BotRest.h"

#include "CellImpl.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellAuraDefines.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "MovementActions.h"
#include "PaladinAiObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotController.h"
#include "BotOrderedCast.h"
#include "BotStances.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu rest";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const ACT_ORDER = "tofu rest order";
    std::string const JOB = "tofu rest job"; // trigger and action

    constexpr float LOW_PCT = 50.0f;
    constexpr uint32 LOOK_MS = 1000;    // not less: stock stands a bot up whose next look is under a second away
    constexpr uint32 MEAL_MS = 4000;    // a meal restores health every 2 s; a new one sooner would start that over
    constexpr uint32 HUNGRY_MS = 10000; // no meal helped for this long: it cannot rest here
    constexpr uint32 PAUSE_MS = 3000;   // without a look for longer than this the time before says nothing
    constexpr uint32 FAILED_MS = 30000;

    constexpr uint32 SPELL_CANNIBALIZE = 20577;
    constexpr uint32 AURA_CANNIBALIZE = 20578; // the channel it starts, 10 s
    constexpr float FEAST_RANGE = 15.0f;
    constexpr float FEAST_PCT = 17.5f;         // health and mana, a second
    constexpr float STOCK_FEAST_PCT = 3.5f;    // health only: 7% every 2 s
    constexpr uint32 FEED_MS = 1000;
    constexpr uint32 FEAST_WALK_MS = 8000;
    constexpr uint8 FEAST_TRIES = 2;

    struct Rest
    {
        bool silent = false;
        uint32 health = 0; // at the last look
        uint32 mana = 0;
        uint32 gainMs = 0; // the last look that found it better, or the start
        uint32 mealMs = 0; // the last meal began
        uint32 lookMs = 0; // the last look
        uint32 feastWalkMs = 0; // on its way to a corpse since
        uint8 feastTries = 0;
    };

    std::mutex restLock;
    std::unordered_map<ObjectGuid, Rest> rests; // by bot
    std::unordered_map<ObjectGuid, uint32> failed; // by bot: when it could not eat, under restLock

    std::optional<Rest> Get(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(restLock);
        auto it = rests.find(guid);
        return it == rests.end() ? std::nullopt : std::optional<Rest>(it->second);
    }

    void Put(ObjectGuid guid, Rest const& rest)
    {
        std::lock_guard<std::mutex> guard(restLock);
        rests[guid] = rest;
    }

    bool Drop(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(restLock);
        return rests.erase(guid) != 0;
    }

    // A corpse Cannibalize takes, the nearest the bot may walk to.
    WorldObject* FindFeast(Player* bot, PlayerbotAI* botAI)
    {
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(SPELL_CANNIBALIZE);
        if (!spell)
            return nullptr;
        std::list<WorldObject*> corpses;
        Acore::AnyDeadUnitSpellTargetInRangeCheck check(bot, FEAST_RANGE, spell, TARGET_CHECK_CORPSE);
        Acore::WorldObjectListSearcher<Acore::AnyDeadUnitSpellTargetInRangeCheck> searcher(bot, corpses, check);
        Cell::VisitObjects(bot, searcher, FEAST_RANGE);
        WorldObject* best = nullptr;
        for (WorldObject* corpse : corpses)
            if (!best || bot->GetDistance(corpse) < bot->GetDistance(best))
                if (bot->IsWithinDistInMap(corpse, spell->GetMaxRange(false)) || (TofuBots::Stances::MayWalkTo(bot, botAI, corpse, spell->GetMaxRange(false)) && bot->IsWithinLOSInMap(corpse)))
                    best = corpse;
        return best;
    }

    // World thread, once a second: what a bot's own Cannibalize restores on top of the spell.
    void Feed()
    {
        std::vector<ObjectGuid> bots;
        {
            std::lock_guard<std::mutex> guard(restLock);
            for (auto const& [guid, rest] : rests)
                if (rest.feastTries)
                    bots.push_back(guid);
        }
        for (ObjectGuid guid : bots)
        {
            Player* bot = ObjectAccessor::FindPlayer(guid);
            if (!bot || !bot->IsAlive() || !bot->HasAura(AURA_CANNIBALIZE))
                continue;
            bot->ModifyHealth(static_cast<int32>(CalculatePct(bot->GetMaxHealth(), FEAST_PCT - STOCK_FEAST_PCT)));
            if (uint32 const mana = bot->GetMaxPower(POWER_MANA))
                bot->ModifyPower(POWER_MANA, static_cast<int32>(CalculatePct(mana, FEAST_PCT)));
        }
    }

    bool IsFull(Player* bot) { return bot->IsFullHealth() && bot->GetPower(POWER_MANA) >= bot->GetMaxPower(POWER_MANA); }

    void Begin(Player* bot, bool silent)
    {
        Rest rest;
        rest.silent = silent;
        rest.health = bot->GetHealth();
        rest.mana = bot->GetPower(POWER_MANA);
        rest.gainMs = getMSTime();
        Put(bot->GetGUID(), rest);
    }

    // Stock food is refused in these forms (FoodActions.cpp, IsDisallowedFoodState).
    void LeaveForm(Player* bot)
    {
        switch (bot->GetShapeshiftForm())
        {
            case FORM_CAT:
            case FORM_BEAR:
            case FORM_DIREBEAR:
            case FORM_TRAVEL:
            case FORM_AQUA:
            case FORM_FLIGHT:
            case FORM_FLIGHT_EPIC:
                bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
                break;
            default:
                break;
        }
    }

    void StopFeast(Player* bot)
    {
        if (bot->HasAura(AURA_CANNIBALIZE))
        {
            bot->InterruptSpell(CURRENT_CHANNELED_SPELL, false);
            bot->RemoveAurasDueToSpell(AURA_CANNIBALIZE);
        }
    }

    class TofuRestOrderAction : public Action
    {
    public:
        TofuRestOrderAction(PlayerbotAI* botAI) : Action(botAI, ACT_ORDER) {}

        // Elsewhere the stock "eat" and "drink" answer the same command.
        bool isUseful() override { return TofuBots::Controller::Live(bot); }

        bool Execute(Event event) override
        {
            if (event.getOwner() != botAI->GetMaster() || !TofuBots::IsOwnBot(bot))
                return false;
            if (!bot->IsAlive())
                return false;
            if (IsFull(bot))
            {
                TofuBotReport::Say(bot, "Rested already");
                return true;
            }
            if (!TofuBots::Rest::MayRest(bot))
            {
                TofuBotReport::Say(bot, bot->IsInCombat() ? "Cannot rest, in combat" : "Cannot rest here");
                return true;
            }
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Rest);
            Begin(bot, false);
            return true;
        }
    };

    class TofuRestJobTrigger : public Trigger
    {
    public:
        TofuRestJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override { return bot && TofuBots::Rest::Resting(bot) && !TofuBots::Tools::Fighting(bot); }
    };

    class TofuRestJobAction : public MovementAction
    {
    public:
        TofuRestJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<Rest> rest = Get(bot->GetGUID());
            if (!rest)
                return false;
            if (!bot->IsAlive())
            {
                Drop(bot->GetGUID());
                return false;
            }
            if (IsFull(bot))
                return End(*rest, "Rested");

            uint32 const now = getMSTime();
            if (rest->lookMs && getMSTimeDiff(rest->lookMs, now) > PAUSE_MS)
                rest->gainMs = now;
            rest->lookMs = std::max<uint32>(now, 1);
            bool const better = bot->GetHealth() > rest->health || bot->GetPower(POWER_MANA) > rest->mana;
            rest->health = bot->GetHealth();
            rest->mana = bot->GetPower(POWER_MANA);
            if (better)
                rest->gainMs = now;
            if (Feast(*rest, now))
            {
                Put(bot->GetGUID(), *rest);
                return true;
            }
            bool const eating = bot->IsSitState() && (getMSTimeDiff(rest->gainMs, now) < MEAL_MS || (rest->mealMs && getMSTimeDiff(rest->mealMs, now) < MEAL_MS));
            if (!eating || !rest->mealMs)
            {
                if (bot->isMoving())
                    bot->StopMoving();
                LeaveForm(bot);
                // Under the food cheat either one restores both. A bot with no mana bar cannot drink.
                bool const meal = botAI->DoSpecificAction("drink", Event(), true) || botAI->DoSpecificAction("eat", Event(), true);
                if (meal)
                    rest->mealMs = std::max<uint32>(now, 1);
                if (getMSTimeDiff(rest->gainMs, now) >= HUNGRY_MS)
                {
                    {
                        std::lock_guard<std::mutex> guard(restLock);
                        failed[bot->GetGUID()] = now;
                    }
                    return End(*rest, "Could not rest");
                }
            }
            Put(bot->GetGUID(), *rest);
            botAI->SetNextCheckDelay(LOOK_MS);
            return true;
        }

    private:
        // True while it cannibalizes, or is on its way to a corpse.
        bool Feast(Rest& rest, uint32 now)
        {
            if (bot->HasAura(AURA_CANNIBALIZE))
            {
                rest.gainMs = now;
                botAI->SetNextCheckDelay(LOOK_MS);
                return true;
            }
            if (rest.feastTries >= FEAST_TRIES || !bot->HasSpell(SPELL_CANNIBALIZE) || bot->GetSpellHistory()->HasCooldown(SPELL_CANNIBALIZE) || (rest.feastWalkMs && getMSTimeDiff(rest.feastWalkMs, now) > FEAST_WALK_MS))
                return false;
            WorldObject* corpse = FindFeast(bot, botAI);
            if (!corpse)
                return false;
            if (!bot->IsStandState())
                bot->SetStandState(UNIT_STAND_STATE_STAND);
            rest.gainMs = now;
            if (!bot->IsWithinDistInMap(corpse, sSpellMgr->AssertSpellInfo(SPELL_CANNIBALIZE)->GetMaxRange(false) - 1.0f))
            {
                if (!rest.feastWalkMs)
                    rest.feastWalkMs = std::max<uint32>(now, 1);
                MoveTo(corpse, 1.0f);
                return true;
            }
            TofuBots::OrderedCast::Halt(bot, botAI);
            LeaveForm(bot);
            ++rest.feastTries;
            Put(bot->GetGUID(), rest); // before the cast: Feed looks at it
            if (!botAI->CastSpell(SPELL_CANNIBALIZE, bot))
                return false;
            botAI->SetNextCheckDelay(LOOK_MS);
            return true;
        }

        bool End(Rest const& rest, std::string const& result)
        {
            Drop(bot->GetGUID());
            StopFeast(bot);
            if (bot->IsSitState())
                bot->SetStandState(UNIT_STAND_STATE_STAND);
            if (!rest.silent)
                TofuBotReport::Say(bot, result);
            return true;
        }
    };

    class TofuRestStrategy : public Strategy
    {
    public:
        TofuRestStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode("eat", { NextAction(ACT_ORDER, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode("drink", { NextAction(ACT_ORDER, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuRestStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuRestStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuRestStrategy(botAI); }; }
    };

    class TofuRestTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuRestTriggerContext() { creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuRestJobTrigger(botAI); }; }
    };

    class TofuRestActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuRestActionContext()
        {
            creators[ACT_ORDER] = [](PlayerbotAI* botAI) -> Action* { return new TofuRestOrderAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuRestJobAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuRestStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuRestTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuRestActionContext());
    }

    std::optional<TofuBots::Tools::Stopped> StopRest(Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/)
    {
        std::optional<Rest> const rest = Get(bot->GetGUID());
        if (!rest)
            return std::nullopt;
        Drop(bot->GetGUID());
        StopFeast(bot);
        if (bot->IsSitState())
            bot->SetStandState(UNIT_STAND_STATE_STAND);
        if (rest->silent)
            return std::nullopt;
        return TofuBots::Tools::Stopped{ "resting", "" };
    }
}

namespace TofuBots::Rest
{
    bool Resting(Player* bot) { return bot && Get(bot->GetGUID()).has_value(); }

    bool Silent(Player* bot)
    {
        std::optional<::Rest> const rest = bot ? Get(bot->GetGUID()) : std::nullopt;
        return rest && rest->silent;
    }

    bool Low(Player* bot) { return bot->GetHealthPct() <= LOW_PCT || (bot->GetMaxPower(POWER_MANA) && bot->GetPowerPct(POWER_MANA) <= LOW_PCT); }

    bool MayRest(Player* bot)
    {
        return bot->IsAlive() && !bot->IsInCombat() && !bot->IsInFlight() && !bot->GetVehicle() && !bot->IsBeingTeleported() && !bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING) && !bot->IsFalling() && !bot->IsUnderWater() && !bot->HasUnitMovementFlag(MOVEMENTFLAG_SWIMMING) && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL);
    }

    bool FailedLately(Player* bot)
    {
        std::lock_guard<std::mutex> guard(restLock);
        auto it = failed.find(bot->GetGUID());
        return it != failed.end() && getMSTimeDiff(it->second, getMSTime()) < FAILED_MS;
    }

    void StartSilently(Player* bot) { Begin(bot, true); }
}

class TofuBotRest_WorldScript : public WorldScript
{
public:
    TofuBotRest_WorldScript() : WorldScript("TofuBotRest_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 diff) override
    {
        feedMs += diff;
        if (feedMs >= FEED_MS)
        {
            feedMs -= FEED_MS;
            Feed();
        }
        if (!registered)
        {
            registered = true;
            TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::Rest, { [](Player* bot) { return TofuBots::Rest::Resting(bot); }, StopRest });
            TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Resting, [](Player* bot) { return TofuBots::Rest::Resting(bot); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Rest); }, true);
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
            LOG_INFO("module", "TofuBotsAdjustments: rest up enabled (to full health and mana; by itself at {}% or less of either, for bots the controller runs live).", static_cast<uint32>(LOW_PCT));
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
    uint32 feedMs = 0;
};

class TofuBotRest_PlayerScript : public PlayerScript
{
public:
    TofuBotRest_PlayerScript() : PlayerScript("TofuBotRest_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        Drop(player->GetGUID());
        std::lock_guard<std::mutex> guard(restLock);
        failed.erase(player->GetGUID());
    }
};

void AddSC_tofubots_rest()
{
    new TofuBotRest_WorldScript();
    new TofuBotRest_PlayerScript();
}
