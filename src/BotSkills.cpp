/*
 * mod-tofubots-adjustments (Tofu Worldview): "skills" for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * Said in party or raid chat: one report for all bots, a line per skill (Chris, 2026-12-25): "Alchemy: Cents (435/450, Elixir Master), Sense (210/225)." Primary professions by name, then Cooking, First Aid, Fishing, Riding with the master's own, and Lockpicking; the highest skill first; skill and rank cap, then the specializations the bot knows (spell IDs read from Spell.dbc 2026-12-18). The bots join their master's open report, and the world thread posts it GATHER_MS after the last one joined.
 *
 * Whispered to one bot: that bot answers alone, "Primary: ..." and "Secondary: ...".
 *
 * No playerbots file is edited and there is no conf key: the strategy "tofu skills" is registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "DBCStores.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Timer.h"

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

#include "BotChannel.h"
#include "BotCommandTable.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    char const* const STRATEGY_NAME = "tofu skills";
    char const* const STRATEGY_ENTRY = "+tofu skills";
    char const* const CMD_SKILLS = "skills";
    char const* const ACT_SKILLS = "tofu skills";

    constexpr uint32 GATHER_MS = 1500;  // bots act on a party message on their own ticks: wait this long after the last one joined
    constexpr uint32 WHISPER_MS = 5000; // a whispered command is acted on within this time

    // Behind the professions, in this order. SkillLine.dbc category 9 also holds the racial skill lines, so they are named.
    uint32 const SECONDARY_SKILLS[] = { SKILL_COOKING, SKILL_FIRST_AID, SKILL_FISHING, SKILL_RIDING, SKILL_LOCKPICKING };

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

    // "435/450, Elixir Master"
    std::string ValueText(Player* bot, uint32 skill)
    {
        std::string text = std::to_string(bot->GetPureSkillValue(skill)) + "/" + std::to_string(bot->GetPureMaxSkillValue(skill));
        for (Specialization const& spec : SPECIALIZATIONS)
            if (spec.skill == skill && bot->HasSpell(spec.spell))
                text += std::string(", ") + spec.name;
        return text;
    }

    std::string NameOf(uint32 skill)
    {
        SkillLineEntry const* entry = sSkillLineStore.LookupEntry(skill);
        return entry ? entry->name[0] : "Skill " + std::to_string(skill);
    }

    // The primary professions (SkillLine category 11), by name.
    std::vector<uint32> const& Professions()
    {
        static std::vector<uint32> const professions = []
        {
            std::vector<uint32> found;
            for (uint32 i = 0; i < sSkillLineStore.GetNumRows(); ++i)
                if (SkillLineEntry const* entry = sSkillLineStore.LookupEntry(i); entry && entry->categoryId == SKILL_CATEGORY_PROFESSION)
                    found.push_back(entry->id);
            std::sort(found.begin(), found.end(), [](uint32 a, uint32 b) { return NameOf(a) < NameOf(b); });
            return found;
        }();
        return professions;
    }

    // One bot's own line: "Primary: Alchemy 435/450 (Elixir Master), Mining 300/300."
    template <class Skills>
    std::string OwnLine(Player* bot, char const* label, Skills const& skills)
    {
        std::string text;
        for (uint32 skill : skills)
            if (bot->HasSkill(skill))
                text += (text.empty() ? "" : ", ") + NameOf(skill) + " (" + ValueText(bot, skill) + ")";
        return std::string(label) + ": " + (text.empty() ? "none" : text) + ".";
    }

    // ---------------------------------------------------------------- the report

    struct Round
    {
        uint32 lastJoinMs = 0;
        std::vector<ObjectGuid> bots;
    };

    std::mutex roundLock;
    std::unordered_map<ObjectGuid, Round> rounds;     // by master
    std::unordered_map<ObjectGuid, uint32> whispered; // bot -> when a player whispered it "skills"

    // False: it was whispered to this bot, which answers itself.
    bool Join(Player* master, Player* bot)
    {
        std::lock_guard<std::mutex> guard(roundLock);
        if (whispered.erase(bot->GetGUID()))
            return false;
        Round& round = rounds[master->GetGUID()];
        round.lastJoinMs = getMSTime();
        if (std::find(round.bots.begin(), round.bots.end(), bot->GetGUID()) == round.bots.end())
            round.bots.push_back(bot->GetGUID());
        return true;
    }

    void PostSkill(Player* master, std::vector<Player*> const& bots, uint32 skill)
    {
        std::vector<Player*> having;
        for (Player* bot : bots)
            if (bot->HasSkill(skill))
                having.push_back(bot);
        if (having.empty())
            return;
        std::stable_sort(having.begin(), having.end(), [skill](Player* a, Player* b) { return a->GetPureSkillValue(skill) > b->GetPureSkillValue(skill); });
        std::vector<std::pair<std::string, std::string>> names;
        for (Player* bot : having)
            names.emplace_back(bot->GetName(), ValueText(bot, skill));
        std::string label = NameOf(skill);
        if (skill == SKILL_RIDING)
            label += " (yours is " + std::to_string(master->GetPureSkillValue(skill)) + ")";
        for (std::string const& line : TofuBotReport::ResultLines(label, names))
            TofuBots::Channel::MasterLine(master, line);
    }

    // World thread.
    void PostRounds()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, Round>> ready;
        {
            std::lock_guard<std::mutex> guard(roundLock);
            std::erase_if(whispered, [now](auto const& item) { return getMSTimeDiff(item.second, now) >= WHISPER_MS; });
            for (auto itr = rounds.begin(); itr != rounds.end();)
            {
                if (getMSTimeDiff(itr->second.lastJoinMs, now) < GATHER_MS)
                {
                    ++itr;
                    continue;
                }
                ready.emplace_back(itr->first, std::move(itr->second));
                itr = rounds.erase(itr);
            }
        }
        for (auto const& [masterGuid, round] : ready)
        {
            Player* master = ObjectAccessor::FindPlayer(masterGuid);
            if (!master)
                continue;
            std::vector<Player*> bots;
            for (ObjectGuid guid : round.bots)
                if (Player* bot = ObjectAccessor::FindPlayer(guid))
                    bots.push_back(bot);
            for (uint32 skill : Professions())
                PostSkill(master, bots, skill);
            for (uint32 skill : SECONDARY_SKILLS)
                PostSkill(master, bots, skill);
        }
    }

    class TofuSkillsAction : public Action
    {
    public:
        TofuSkillsAction(PlayerbotAI* botAI) : Action(botAI, ACT_SKILLS) {}

        bool Execute(Event event) override
        {
            if (!IsSkillsBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            if (Join(botAI->GetMaster(), bot))
                return true;
            botAI->TellMaster(OwnLine(bot, "Primary", Professions()));
            botAI->TellMaster(OwnLine(bot, "Secondary", SECONDARY_SKILLS));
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
            LOG_INFO("module", "TofuBotsAdjustments: skills command enabled (one line per skill with every bot that has it, rank caps, specializations).");
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
        PostRounds();
    }

private:
    bool registered = false;
};

// Notes a "skills" whispered to a bot, before the bot acts on it on its next tick.
class TofuBotSkills_PlayerScript : public PlayerScript
{
public:
    TofuBotSkills_PlayerScript() : PlayerScript("TofuBotSkills_PlayerScript", { PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT }) {}

    using PlayerScript::OnPlayerCanUseChat; // keep the base overloads visible

    bool OnPlayerCanUseChat(Player* /*player*/, uint32 type, uint32 lang, std::string& msg, Player* receiver) override
    {
        if (type != CHAT_MSG_WHISPER || lang == LANG_ADDON || !receiver || !GET_PLAYERBOT_AI(receiver))
            return true;
        if (TofuBots::Model::Tidy(msg) == CMD_SKILLS)
        {
            std::lock_guard<std::mutex> guard(roundLock);
            whispered[receiver->GetGUID()] = getMSTime();
        }
        return true;
    }
};

void AddSC_tofubots_skills()
{
    new TofuBotSkills_WorldScript();
    new TofuBotSkills_PlayerScript();
}
