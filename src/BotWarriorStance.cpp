/*
 * mod-tofubots-adjustments, warrior stances (Tofu Worldview): keeps every warrior bot in the stance of its rotation, as one of its buffs (Chris, 2026-12-25).
 *
 * Stock playerbots casts a stance only in combat: Battle Stance for "arms", Berserker Stance for "fury", Defensive Stance for "prot". A death takes the stance away, and out of combat nothing puts it back.
 *
 * Which stance: the one of the rotation in the combat engine, so a role a player chose counts (BotRoles.cpp); with none of the three loaded, the one of the talents. When the bot does not know it (Defensive and Berserker Stance come from class quests): Battle Stance. When it does not know that either: none.
 *
 * Strategy "tofu warrior stance" (both engines, all ten class registries, rules only for warriors; appended to the altbot and random bot strategy lists every tick):
 *   Out of combat: whenever the bot is in another stance or in none. Not while it is mounted, in a vehicle, on a flight path, sitting, resting (BotRest.cpp), casting, or finishing an ordered cast, and not on Passive, which does without buffs.
 *   In combat: only when the bot does not know its rotation's own stance, since stock casts that one itself.
 *
 * No conf key. No playerbots file is edited.
 */
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Action.h"
#include "AiFactory.h"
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
#include "BotOrderedCast.h"
#include "BotRest.h"
#include <string>
#include <vector>

namespace
{
    std::string const STRATEGY = "tofu warrior stance"; // strategy, trigger, and action
    std::string const ENTRY = "+tofu warrior stance";

    constexpr int32 CHECK_MS = 2 * IN_MILLISECONDS;

    struct Stance
    {
        uint32 spell;
        ShapeshiftForm form;
    };

    constexpr Stance BATTLE = { 2457, FORM_BATTLESTANCE };
    constexpr Stance DEFENSIVE = { 71, FORM_DEFENSIVESTANCE };
    constexpr Stance BERSERKER = { 2458, FORM_BERSERKERSTANCE };

    // The stance the bot's rotation is made for, known or not.
    Stance const& OwnStance(PlayerbotAI* botAI, Player* bot)
    {
        if (botAI->HasStrategy("prot", BOT_STATE_COMBAT))
            return DEFENSIVE;
        if (botAI->HasStrategy("fury", BOT_STATE_COMBAT))
            return BERSERKER;
        if (botAI->HasStrategy("arms", BOT_STATE_COMBAT))
            return BATTLE;
        switch (AiFactory::GetPlayerSpecTab(bot))
        {
            case WARRIOR_TAB_PROTECTION: return DEFENSIVE;
            case WARRIOR_TAB_FURY: return BERSERKER;
            default: return BATTLE;
        }
    }

    // Its own stance, else Battle Stance, else nullptr.
    Stance const* BestStance(PlayerbotAI* botAI, Player* bot)
    {
        Stance const& own = OwnStance(botAI, bot);
        if (bot->HasSpell(own.spell))
            return &own;
        return bot->HasSpell(BATTLE.spell) ? &BATTLE : nullptr;
    }

    // The stance to take now, nullptr when there is nothing to do.
    Stance const* WantedStance(PlayerbotAI* botAI, Player* bot)
    {
        if (!bot || bot->getClass() != CLASS_WARRIOR || !bot->IsInWorld() || !bot->IsAlive())
            return nullptr;
        BotState const state = botAI->GetState();
        if (state != BOT_STATE_COMBAT && state != BOT_STATE_NON_COMBAT)
            return nullptr;
        if (bot->IsMounted() || bot->GetVehicle() || bot->IsInFlight() || !bot->IsStandState() || bot->IsNonMeleeSpellCast(false))
            return nullptr;
        if (botAI->HasStrategy("passive", state) || TofuBots::Rest::Resting(bot) || TofuBots::OrderedCast::Holds(bot))
            return nullptr;
        Stance const* best = BestStance(botAI, bot);
        if (!best || bot->GetShapeshiftForm() == best->form)
            return nullptr;
        if (state == BOT_STATE_COMBAT && bot->HasSpell(OwnStance(botAI, bot).spell))
            return nullptr;
        return best;
    }

    class TofuWarriorStanceTrigger : public Trigger
    {
    public:
        TofuWarriorStanceTrigger(PlayerbotAI* botAI) : Trigger(botAI, STRATEGY, CHECK_MS) {}

        bool IsActive() override { return WantedStance(botAI, bot) != nullptr; }

        bool IsBuffTrigger() override { return true; }
    };

    class TofuWarriorStanceAction : public Action
    {
    public:
        TofuWarriorStanceAction(PlayerbotAI* botAI) : Action(botAI, STRATEGY) {}

        bool isPossible() override
        {
            Stance const* stance = WantedStance(botAI, bot);
            return stance && botAI->CanCastSpell(stance->spell, bot);
        }

        bool Execute(Event /*event*/) override
        {
            Stance const* stance = WantedStance(botAI, bot);
            return stance && botAI->CastSpell(stance->spell, bot);
        }
    };

    class TofuWarriorStanceStrategy : public Strategy
    {
    public:
        TofuWarriorStanceStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            Player* bot = botAI->GetBot();
            if (!bot || bot->getClass() != CLASS_WARRIOR)
                return;
            // Where the stock rotations have their stance.
            triggers.push_back(new TriggerNode(STRATEGY, { NextAction(STRATEGY, ACTION_HIGH + 9.0f) }));
        }
    };

    class TofuWarriorStanceStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuWarriorStanceStrategyContext()
        {
            creators[STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuWarriorStanceStrategy(botAI); };
        }
    };

    class TofuWarriorStanceTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuWarriorStanceTriggerContext()
        {
            creators[STRATEGY] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuWarriorStanceTrigger(botAI); };
        }
    };

    class TofuWarriorStanceActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuWarriorStanceActionContext()
        {
            creators[STRATEGY] = [](PlayerbotAI* botAI) -> Action* { return new TofuWarriorStanceAction(botAI); };
        }
    };

    void AppendStrategy(std::string& list)
    {
        if (list.find(ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += ENTRY;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuWarriorStanceStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuWarriorStanceTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuWarriorStanceActionContext());
    }
}

class TofuBotWarriorStance_WorldScript : public WorldScript
{
public:
    TofuBotWarriorStance_WorldScript() : WorldScript("TofuBotWarriorStance_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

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
            LOG_INFO("module", "TofuBotsAdjustments: warrior stances enabled (every warrior bot: the stance of its rotation, else Battle Stance, else none).");
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.RandomBotCombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.RandomBotNonCombatStrategies);
    }

private:
    bool registered = false;
};

void AddSC_tofubots_warrior_stance()
{
    new TofuBotWarriorStance_WorldScript();
}
