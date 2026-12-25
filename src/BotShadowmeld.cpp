/*
 * mod-tofubots-adjustments (Tofu Worldview): Shadowmeld as an escape (Chris, 2026-12-25). A player's own Night Elf bot that is under attack at LOW_PCT health or less, and is not a tank, drops everything and melds into the shadows: its attackers turn to someone else. It stands still, so healers can reach it, until it is back above SAFE_PCT or HOLD_MS are over; then it goes on as before. The core gives the threat back when the spell ends, so it only helps while somebody uses the time.
 *
 * The master's commands still work meanwhile, and one that makes the bot act breaks the spell. No conf keys. The strategy "tofu shadowmeld" is registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick; its action sits just below the commands, so while the bot holds still nothing of its own runs.
 */

#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellAuraDefines.h"
#include "SpellHistory.h"
#include "Timer.h"

#include "Action.h"
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "NamedObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "Strategy.h"
#include "Trigger.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotFight.h"
#include "BotOrderedCast.h"
#include "BotRoles.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu shadowmeld";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const ESCAPE = "tofu shadowmeld"; // trigger and action

    constexpr uint32 SPELL_SHADOWMELD = 58984;
    constexpr float LOW_PCT = 25.0f;
    constexpr float SAFE_PCT = 50.0f;
    constexpr uint32 HOLD_MS = 10 * IN_MILLISECONDS;
    constexpr uint32 LOOK_MS = 500;

    std::mutex meldLock;
    std::unordered_map<ObjectGuid, uint32> melds; // bot -> when it melded

    uint32 MeldedAt(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(meldLock);
        auto const itr = melds.find(guid);
        return itr == melds.end() ? 0 : itr->second;
    }

    void Forget(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(meldLock);
        melds.erase(guid);
    }

    bool ShouldMeld(Player* bot)
    {
        if (!bot->IsAlive() || !bot->IsInCombat() || bot->GetHealthPct() > LOW_PCT || !bot->HasSpell(SPELL_SHADOWMELD) || bot->GetSpellHistory()->HasCooldown(SPELL_SHADOWMELD))
            return false;
        if (bot->getAttackers().empty() || bot->duel || bot->GetVehicle() || bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
            return false;
        return TofuBots::IsOwnBot(bot) && TofuBots::Roles::Of(bot) != TofuBots::Roles::Role::Tank;
    }

    class TofuShadowmeldTrigger : public Trigger
    {
    public:
        TofuShadowmeldTrigger(PlayerbotAI* botAI) : Trigger(botAI, ESCAPE) {}

        bool IsActive() override { return bot && (MeldedAt(bot->GetGUID()) || ShouldMeld(bot)); }
    };

    class TofuShadowmeldAction : public Action
    {
    public:
        TofuShadowmeldAction(PlayerbotAI* botAI) : Action(botAI, ESCAPE) {}

        bool Execute(Event /*event*/) override
        {
            if (uint32 const since = MeldedAt(bot->GetGUID()))
                return Hold(since);
            TofuBots::Fight::StopFighting(bot, botAI);
            bot->InterruptNonMeleeSpells(false);
            TofuBots::OrderedCast::Halt(bot, botAI);
            if (bot->GetShapeshiftForm() != FORM_NONE && bot->getClass() == CLASS_DRUID)
                bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            if (!botAI->CastSpell(SPELL_SHADOWMELD, bot) || !bot->HasAura(SPELL_SHADOWMELD))
                return false;
            {
                std::lock_guard<std::mutex> guard(meldLock);
                melds[bot->GetGUID()] = std::max<uint32>(getMSTime(), 1);
            }
            botAI->SetNextCheckDelay(LOOK_MS);
            LOG_INFO("module", "TofuBotsAdjustments: shadowmeld: {} escaped at {}% health.", bot->GetName(), static_cast<uint32>(bot->GetHealthPct()));
            return true;
        }

    private:
        bool Hold(uint32 since)
        {
            bool const melded = bot->IsAlive() && bot->HasAura(SPELL_SHADOWMELD);
            if (melded && bot->GetHealthPct() <= SAFE_PCT && getMSTimeDiff(since, getMSTime()) < HOLD_MS)
            {
                botAI->SetNextCheckDelay(LOOK_MS);
                return true;
            }
            Forget(bot->GetGUID());
            if (melded)
                bot->RemoveAurasDueToSpell(SPELL_SHADOWMELD);
            return false;
        }
    };

    class TofuShadowmeldStrategy : public Strategy
    {
    public:
        TofuShadowmeldStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override { triggers.push_back(new TriggerNode(ESCAPE, { NextAction(ESCAPE, ACTION_PASSTHROUGH - 1.0f) })); }
    };

    class TofuShadowmeldStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuShadowmeldStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuShadowmeldStrategy(botAI); }; }
    };

    class TofuShadowmeldTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuShadowmeldTriggerContext() { creators[ESCAPE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuShadowmeldTrigger(botAI); }; }
    };

    class TofuShadowmeldActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuShadowmeldActionContext() { creators[ESCAPE] = [](PlayerbotAI* botAI) -> Action* { return new TofuShadowmeldAction(botAI); }; }
    };

    template <class... Ctx>
    void RegisterIn()
    {
        (Ctx::sharedStrategyContexts.Add(new TofuShadowmeldStrategyContext()), ...);
        (Ctx::sharedTriggerContexts.Add(new TofuShadowmeldTriggerContext()), ...);
        (Ctx::sharedActionContexts.Add(new TofuShadowmeldActionContext()), ...);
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

class TofuBotShadowmeld_WorldScript : public WorldScript
{
public:
    TofuBotShadowmeld_WorldScript() : WorldScript("TofuBotShadowmeld_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
            RegisterIn<WarriorAiObjectContext, PaladinAiObjectContext, DruidAiObjectContext, DKAiObjectContext, HunterAiObjectContext, MageAiObjectContext, PriestAiObjectContext, RogueAiObjectContext, ShamanAiObjectContext, WarlockAiObjectContext>();
            LOG_INFO("module", "TofuBotsAdjustments: shadowmeld enabled (own Night Elf bots that are no tanks, under attack at {}% health or less).", static_cast<uint32>(LOW_PCT));
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotShadowmeld_PlayerScript : public PlayerScript
{
public:
    TofuBotShadowmeld_PlayerScript() : PlayerScript("TofuBotShadowmeld_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            Forget(player->GetGUID());
    }
};

void AddSC_tofubots_shadowmeld()
{
    new TofuBotShadowmeld_WorldScript();
    new TofuBotShadowmeld_PlayerScript();
}
