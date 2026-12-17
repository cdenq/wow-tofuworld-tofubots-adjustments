/*
 * mod-tofubots-adjustments (Tofu Worldview): stock "passive" made like a pet's passive stance for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * Stock passive (playerbots PassiveMultiplier) zeroes every action whose name is not on a short list (co, nc, reset botAI, check mount state, lfg, and names containing follow, move from group, stay, or chat shortcut), so a passive bot ignores most commands (Chris, 2026-12-17: passive should only mean it does not join fights). With Passive.Enable this module registers its own strategy under the stock name "passive" (so Unbot's "co +passive" and "nc +passive" keep working) whose multiplier, for an own bot:
 *  - never starts a fight on its own: assist (dps assist, dps aoe, tank assist), attack anything, attack enemy player, and the Tofu pull and opener actions are 0; out of a fight, every attack and every spell on a unit it could attack is 0;
 *  - fights when it is attacked itself (it has attackers) or after its master's "attack" command (stock "attack my target"), until that fight ends;
 *  - runs every other action: commands, follow and stay, heals and buffs, looting, crafting, and the Tofu commands.
 * Random bots and selfbots keep stock passive (the stock multiplier). No playerbots file is edited: the strategy context is added to the ten class registries on the first world tick, which replaces the stock creator of "passive".
 */

#include "Config.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"

#include "Action.h"
#include "AttackAction.h"
#include "GenericSpellActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "PassiveMultiplier.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Strategy.h"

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

#include "TofuBotsCommon.h"

#include <memory>
#include <set>
#include <string>

namespace
{
    std::string const STOCK_NAME = "passive";
    std::string const MULTIPLIER_NAME = "tofu passive";
    std::string const COMMANDED_ATTACK = "attack my target"; // stock action of the chat command "attack"

    // Actions that pick a fight on their own (assist, grind, Tofu pulls and openers).
    std::set<std::string> const STARTS_FIGHTS = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "attack least hp target", "tofu dailies engage", "tofu dailies opener", "tofu death grip", "tofu dark command", "tofu gathering pull", "tofu gathering engage" };

    bool enable = false;

    void LoadSettings()
    {
        enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Passive.Enable", false);
    }

    bool IsOwnPassiveBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    class TofuPassiveMultiplier : public Multiplier
    {
    public:
        TofuPassiveMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, MULTIPLIER_NAME), stock(botAI) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;
            if (!IsOwnPassiveBot(bot, botAI))
                return stock.GetValue(action);

            std::string const name = action->getName();
            if (name == COMMANDED_ATTACK)
                return 1.0f;

            // In a fight: it was attacked, or it attacked on command (its victim is alive).
            Unit* victim = bot->GetVictim();
            bool const fighting = !bot->getAttackers().empty() || (victim && victim->IsAlive());
            if (fighting)
                return 1.0f;

            if (STARTS_FIGHTS.count(name))
                return 0.0f;
            if (dynamic_cast<AttackAction*>(action))
                return 0.0f;
            if (CastSpellAction* cast = dynamic_cast<CastSpellAction*>(action))
            {
                Unit* target = cast->GetTarget();
                if (target && target != bot && bot->IsValidAttackTarget(target))
                    return 0.0f;
            }
            return 1.0f;
        }

    private:
        PassiveMultiplier stock;
    };

    class TofuPassiveStrategy : public Strategy
    {
    public:
        TofuPassiveStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STOCK_NAME; }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuPassiveMultiplier(botAI));
        }
    };

    class TofuPassiveStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuPassiveStrategyContext()
        {
            creators[STOCK_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuPassiveStrategy(botAI); };
        }
    };

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuPassiveStrategyContext());
    }
}

class TofuBotPassive_WorldScript : public WorldScript
{
public:
    TofuBotPassive_WorldScript() : WorldScript("TofuBotPassive_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (registered)
            return;
        registered = true;
        if (!enable)
            return;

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
        LOG_INFO("module", "TofuBotsAdjustments: passive for own bots enabled (they take every command and only stop starting fights; random bots keep stock passive).");
    }

private:
    bool registered = false;
};

void AddSC_tofubots_passive()
{
    new TofuBotPassive_WorldScript();
}
