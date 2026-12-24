/*
 * mod-tofubots-adjustments (Tofu Worldview): "skills" for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * Whispered (or said in party chat) by the master, each bot answers with its primary professions and secondary skills (SkillLine category 11; First Aid, Cooking, and Fishing), each as pure skill out of 450, the rank cap when its trained rank tops out below 450, and the specializations it knows, and its riding skill when that is not the same as its master's (Alchemy, Blacksmithing, Engineering, Leatherworking, Tailoring; spell IDs read from Spell.dbc 2026-12-18).
 *
 * No playerbots file is edited and there is no conf key: the strategy "tofu skills" is registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "DBCStores.h"
#include "Log.h"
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

#include "TofuBotsCommon.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace
{
    char const* const STRATEGY_NAME = "tofu skills";
    char const* const STRATEGY_ENTRY = "+tofu skills";
    char const* const CMD_SKILLS = "skills";
    char const* const ACT_SKILLS = "tofu skills";

    constexpr uint32 SKILL_SHOWN_MAX = 450;
    // SkillLine.dbc category 9 also holds the racial skill lines and the riding lines, so the secondary skills are named.
    uint32 const SECONDARY_SKILLS[] = { 129, 185, 356 }; // First Aid, Cooking, Fishing

    struct Specialization
    {
        uint32 skill;
        uint32 spell;
        char const* name;
    };

    // Spell.dbc names and SkillLineAbility skill lines checked 2026-12-18.
    Specialization const SPECIALIZATIONS[] = {
        { 171, 28677, "Elixir Master" },
        { 171, 28675, "Potion Master" },
        { 171, 28672, "Transmutation Master" },
        { 164, 9788, "Armorsmith" },
        { 164, 9787, "Weaponsmith" },
        { 164, 17041, "Master Axesmith" },
        { 164, 17040, "Master Hammersmith" },
        { 164, 17039, "Master Swordsmith" },
        { 202, 20219, "Gnomish Engineer" },
        { 202, 20222, "Goblin Engineer" },
        { 165, 10656, "Dragonscale Leatherworking" },
        { 165, 10658, "Elemental Leatherworking" },
        { 165, 10660, "Tribal Leatherworking" },
        { 197, 26798, "Mooncloth Tailoring" },
        { 197, 26801, "Shadoweave Tailoring" },
        { 197, 26797, "Spellfire Tailoring" },
    };

    bool IsSkillsBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    // "<Skill> <value>/450", " (rank cap <n>)" below 450, " (<specializations>)" when it knows any.
    std::string SkillText(Player* bot, uint32 skill, std::string const& name)
    {
        uint32 const value = bot->GetPureSkillValue(skill);
        uint32 const cap = bot->GetPureMaxSkillValue(skill);
        std::string text = name + " " + std::to_string(value) + "/" + std::to_string(SKILL_SHOWN_MAX);
        std::vector<std::string> notes;
        if (cap < SKILL_SHOWN_MAX)
            notes.push_back("rank cap " + std::to_string(cap));
        for (Specialization const& spec : SPECIALIZATIONS)
            if (spec.skill == skill && bot->HasSpell(spec.spell))
                notes.push_back(spec.name);
        if (!notes.empty())
        {
            text += " (";
            for (size_t i = 0; i < notes.size(); ++i)
                text += (i ? ", " : "") + notes[i];
            text += ")";
        }
        return text;
    }

    bool IsSecondary(uint32 skill)
    {
        return std::find(std::begin(SECONDARY_SKILLS), std::end(SECONDARY_SKILLS), skill) != std::end(SECONDARY_SKILLS);
    }

    // Primary: SkillLine category 11 (SKILL_CATEGORY_PROFESSION); secondary: SECONDARY_SKILLS. Sorted by name.
    std::string SkillLine(Player* bot, bool primary)
    {
        std::vector<std::pair<std::string, uint32>> skills;
        for (uint32 i = 0; i < sSkillLineStore.GetNumRows(); ++i)
        {
            SkillLineEntry const* entry = sSkillLineStore.LookupEntry(i);
            if (!entry || !bot->HasSkill(entry->id))
                continue;
            bool const wanted = primary ? entry->categoryId == SKILL_CATEGORY_PROFESSION : IsSecondary(entry->id);
            if (wanted)
                skills.emplace_back(entry->name[0], entry->id);
        }
        char const* const label = primary ? "Primary" : "Secondary";
        std::sort(skills.begin(), skills.end());
        std::string text = std::string(label) + ": ";
        if (skills.empty())
            return text + "none.";
        for (size_t i = 0; i < skills.size(); ++i)
            text += (i ? ", " : "") + SkillText(bot, skills[i].second, skills[i].first);
        return text + ".";
    }

    class TofuSkillsAction : public Action
    {
    public:
        TofuSkillsAction(PlayerbotAI* botAI) : Action(botAI, ACT_SKILLS) {}

        bool Execute(Event event) override
        {
            if (!IsSkillsBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            botAI->TellMaster(SkillLine(bot, true));
            botAI->TellMaster(SkillLine(bot, false));
            uint32 const riding = bot->GetPureSkillValue(SKILL_RIDING);
            uint32 const wanted = botAI->GetMaster()->GetPureSkillValue(SKILL_RIDING);
            if (riding != wanted)
                botAI->TellMaster("Riding: " + std::to_string(riding) + ", yours is " + std::to_string(wanted) + ".");
            return true;
        }
    };

    class TofuSkillsStrategy : public Strategy
    {
    public:
        TofuSkillsStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_SKILLS, { NextAction(ACT_SKILLS, ACTION_PASSTHROUGH) }));
        }
    };

    class TofuSkillsStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuSkillsStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuSkillsStrategy(botAI); };
        }
    };

    class TofuSkillsTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuSkillsTriggerContext()
        {
            creators[CMD_SKILLS] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_SKILLS); };
        }
    };

    class TofuSkillsActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuSkillsActionContext()
        {
            creators[ACT_SKILLS] = [](PlayerbotAI* botAI) -> Action* { return new TofuSkillsAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuSkillsStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuSkillsTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuSkillsActionContext());
    }
}

class TofuBotSkills_WorldScript : public WorldScript
{
public:
    TofuBotSkills_WorldScript() : WorldScript("TofuBotSkills_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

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
            LOG_INFO("module", "TofuBotsAdjustments: skills command enabled (primary and secondary skills out of {}, rank caps, specializations).", SKILL_SHOWN_MAX);
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

void AddSC_tofubots_skills()
{
    new TofuBotSkills_WorldScript();
}
