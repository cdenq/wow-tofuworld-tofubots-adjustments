/*
 * mod-tofubots-adjustments (Tofu Worldview): the Pacifist and Passive stances for a player's own bots (altbots, class bots, autonomous alts while grouped with him). Chris, 2026-12-19.
 *
 * Unbot's stance buttons pick one of four stances; Defensive (no strategy) and Aggressive (stock "grind") are stock. This file adds:
 *  - "pacifist" (new strategy, both engines): the bot never fights, not even when a mob hits it or its master. Assist, grind, pulls, every attack, and every spell on a unit it could attack are 0. It still heals, cures, buffs, eats, drinks, loots, mounts, and takes every command.
 *  - "passive" (the stock name, so random bots keep stock passive): for an own bot, it does nothing but take commands, follow or stay, and mount. On top of the pacifist rules every spell cast (heals, cures, and buffs included) and eating and drinking are 0.
 * Pacifist also stops spells that harm or hit enemies around the bot (any spell that is not positive, such as Thunder Clap, Consecration, Frost Nova, or Fan of Knives, and the attacking totems and traps), and a bot that is still attacking when the stance applies stops (auto attack and Auto Shot off, no target).
 * In both, the master's "attack" (stock "attack my target") is a one-off: the bot fights that target with its normal class strategies (heals included, picking no other targets) until the target dies or can no longer be attacked, then goes back to its stance. The master's commands always run ("summon", "pull", "attack rti", and the Tofu "mark" and "tag").
 * Random bots and selfbots keep stock passive (the stock multiplier) and never get pacifist. No playerbots file is edited: the strategy context is added to the ten class registries on the first world tick, which replaces the stock creator of "passive".
 */

#include "Config.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"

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

#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace
{
    std::string const PASSIVE_NAME = "passive"; // stock name
    std::string const PACIFIST_NAME = "pacifist";
    std::string const PASSIVE_MULTIPLIER = "tofu passive";
    std::string const PACIFIST_MULTIPLIER = "tofu pacifist";
    std::string const COMMANDED_ATTACK = "attack my target"; // stock action of the chat command "attack"
    std::string const TOFU_MARK_PREFIX = "tofu mark";        // BotMarkTag.cpp: "tofu mark", "tofu mark tag job"
    std::string const TOFU_TAG_PREFIX = "tofu tag";          // BotMarkTag.cpp: "tofu tag"

    // Actions that pick a target or start a fight on the bot's own: 0 on Pacifist and Passive, also during a one-off (the bot keeps to the commanded target).
    std::set<std::string> const PICKS_TARGETS = { "dps assist", "dps aoe", "tank assist", "attack anything", "attack enemy player", "attack least hp target", "tofu dailies engage", "tofu dailies opener", "tofu death grip", "tofu dark command", "tofu gathering pull", "tofu gathering engage", "tofu gathering taunt" };
    // Walking to the current target: 0 on Pacifist and Passive, allowed during a one-off.
    std::set<std::string> const ENGAGES = { "reach melee", "reach spell", "reach pull" };
    // Master's commands that start a fight on his order (always run, like "attack my target").
    std::set<std::string> const COMMANDS = { "summon", "pull my target", "pull rti target", "attack rti target" };
    // Spells that hurt nearby enemies without being "not positive" (a summon): the attacking totems and the hunter traps.
    std::set<std::string> const HARMFUL_SUMMONS = { "searing totem", "magma totem", "fire elemental totem", "fire nova", "fire nova totem", "stoneclaw totem", "earth elemental totem", "immolation trap", "explosive trap", "freezing trap", "frost trap", "snake trap" };
    std::set<std::string> const FOOD = { "eat", "drink" };

    constexpr uint32 ONE_OFF_IDLE_MS = 60 * IN_MILLISECONDS; // a commanded target the bot has not fought for this long is dropped

    bool enable = false;

    void LoadSettings()
    {
        enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Passive.Enable", false);
    }

    bool IsOwnStanceBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    bool StartsWith(std::string const& text, std::string const& prefix) { return text.compare(0, prefix.size(), prefix) == 0; }

    // ---------------------------------------------------------------- one-off attack

    struct OneOff
    {
        ObjectGuid target;
        uint32 lastFightMs = 0;
    };

    std::mutex oneOffLock;
    std::unordered_map<ObjectGuid, OneOff> oneOffs; // by bot

    void StartOneOff(Player* bot, Player* master)
    {
        if (!master || master->GetMapId() != bot->GetMapId())
            return;
        Unit* target = ObjectAccessor::GetUnit(*bot, master->GetTarget());
        if (!target || !target->IsAlive() || !bot->IsValidAttackTarget(target))
            return;
        std::lock_guard<std::mutex> guard(oneOffLock);
        OneOff& entry = oneOffs[bot->GetGUID()];
        entry.target = target->GetGUID();
        entry.lastFightMs = getMSTime();
    }

    // True while the bot still has a commanded target that is alive and attackable; drops it otherwise.
    bool InOneOff(Player* bot)
    {
        ObjectGuid targetGuid;
        uint32 lastFightMs = 0;
        {
            std::lock_guard<std::mutex> guard(oneOffLock);
            auto it = oneOffs.find(bot->GetGUID());
            if (it == oneOffs.end())
                return false;
            targetGuid = it->second.target;
            lastFightMs = it->second.lastFightMs;
        }
        Unit* target = ObjectAccessor::GetUnit(*bot, targetGuid);
        bool keep = target && target->IsInWorld() && target->IsAlive() && bot->IsValidAttackTarget(target);
        bool const fighting = keep && (bot->GetVictim() == target || bot->IsInCombatWith(target));
        if (keep && !fighting && getMSTimeDiff(lastFightMs, getMSTime()) > ONE_OFF_IDLE_MS)
            keep = false;
        std::lock_guard<std::mutex> guard(oneOffLock);
        auto it = oneOffs.find(bot->GetGUID());
        if (it == oneOffs.end() || it->second.target != targetGuid)
            return it != oneOffs.end();
        if (!keep)
        {
            oneOffs.erase(it);
            return false;
        }
        if (fighting)
            it->second.lastFightMs = getMSTime();
        return true;
    }

    // ---------------------------------------------------------------- shared rule

    // A spell that is not positive (it harms its targets, or enemies around the caster) or one of the harmful summons.
    bool HarmfulSpell(PlayerbotAI* botAI, CastSpellAction* cast)
    {
        std::string const spell = cast->getSpell();
        if (HARMFUL_SUMMONS.count(spell))
            return true;
        uint32 const spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        return info && !info->IsPositive();
    }

    // The bot drops a fight it is still in (auto attack and Auto Shot off, no target); the stance keeps it out after that.
    void StopFighting(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot->GetVictim() && !bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL))
            return;
        bot->AttackStop();
        bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
        botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
    }

    // 1 or 0 for the actions both stances decide the same way; -1 when the stance's own rule decides.
    float CommonRule(Player* bot, PlayerbotAI* botAI, Action* action, std::string const& name)
    {
        if (name == COMMANDED_ATTACK)
        {
            StartOneOff(bot, botAI->GetMaster());
            return 1.0f;
        }
        if (COMMANDS.count(name) || StartsWith(name, TOFU_MARK_PREFIX) || StartsWith(name, TOFU_TAG_PREFIX))
            return 1.0f;
        if (PICKS_TARGETS.count(name))
            return 0.0f;
        if (InOneOff(bot))
            return 1.0f;
        StopFighting(bot, botAI);
        if (ENGAGES.count(name))
            return 0.0f;
        if (dynamic_cast<AttackAction*>(action))
            return 0.0f;
        if (CastSpellAction* cast = dynamic_cast<CastSpellAction*>(action))
        {
            Unit* target = cast->GetTarget();
            if (target && target != bot && bot->IsValidAttackTarget(target))
                return 0.0f;
            // heals, cures, and buffs on others are positive; area spells around the bot are cast on itself (or on no target)
            if ((!target || target == bot) && HarmfulSpell(botAI, cast))
                return 0.0f;
        }
        return -1.0f;
    }

    class TofuPacifistMultiplier : public Multiplier
    {
    public:
        TofuPacifistMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, PACIFIST_MULTIPLIER) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot || !IsOwnStanceBot(bot, botAI))
                return 1.0f;
            float const common = CommonRule(bot, botAI, action, action->getName());
            return common >= 0.0f ? common : 1.0f;
        }
    };

    class TofuPassiveMultiplier : public Multiplier
    {
    public:
        TofuPassiveMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, PASSIVE_MULTIPLIER), stock(botAI) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;
            if (!IsOwnStanceBot(bot, botAI))
                return stock.GetValue(action);
            std::string const name = action->getName();
            float const common = CommonRule(bot, botAI, action, name);
            if (common >= 0.0f)
                return common;
            if (FOOD.count(name) || dynamic_cast<CastSpellAction*>(action))
                return 0.0f;
            return 1.0f;
        }

    private:
        PassiveMultiplier stock;
    };

    class TofuPacifistStrategy : public Strategy
    {
    public:
        TofuPacifistStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return PACIFIST_NAME; }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuPacifistMultiplier(botAI)); }
    };

    class TofuPassiveStrategy : public Strategy
    {
    public:
        TofuPassiveStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return PASSIVE_NAME; }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuPassiveMultiplier(botAI)); }
    };

    class TofuStanceStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuStanceStrategyContext()
        {
            creators[PASSIVE_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuPassiveStrategy(botAI); };
            creators[PACIFIST_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuPacifistStrategy(botAI); };
        }
    };

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuStanceStrategyContext());
    }
}

class TofuBotPassive_WorldScript : public WorldScript
{
public:
    TofuBotPassive_WorldScript() : WorldScript("TofuBotPassive_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool reload) override
    {
        if (!reload)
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
        LOG_INFO("module", "TofuBotsAdjustments: pacifist and passive stances for own bots enabled (pacifist never fights but heals and cures; passive does nothing; attack is a one-off; summon, mark, and tag always run; random bots keep stock passive).");
    }

private:
    bool registered = false;
};

void AddSC_tofubots_passive()
{
    new TofuBotPassive_WorldScript();
}
