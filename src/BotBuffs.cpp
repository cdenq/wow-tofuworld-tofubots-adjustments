/*
 * mod-tofubots-adjustments (Tofu Worldview): group buffs only in combat, at most once per target per fight, for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * Why (Chris, 2026-12-18): paladin and druid bots recast Greater Blessings, Mark or Gift of the Wild, and Thorns on every buff check out of combat (every 4 s and 8 s in the 2026-12-18 Playerbots.log, each cast OK), so they keep seeing someone as unbuffed; the cause is not found yet. Buffing only in combat and capping the casts per target hides the loop.
 *
 * Buff groups and the action names they cover (stock playerbots names, plus the dailies Thorns action):
 *   blessing: "cast blessing" (spells named "Blessing of ..." or "Greater Blessing of ...")
 *   wild: "mark of the wild", "mark of the wild on party" (Mark of the Wild, Gift of the Wild)
 *   thorns: "thorns", "thorns on main tank", "tofu dailies thorns" (Thorns)
 *   shout: "commanding shout" (Commanding Shout)
 *   horn: "horn of winter" (combat only, no cap: death knights cast it for runic power)
 * Out of combat every one of these actions is zeroed. In combat a capped action runs only when its target has not had a spell of that group from this bot in this fight (the flags clear when the bot enters combat) and not in the last CAP_MS.
 *
 * Stock playerbots has the paladin and druid buff triggers in the non-combat strategies only, so strategy "tofu buffs" (combat engine) adds them for the combat engine by class; "tofu buffs nc" (non-combat engine) carries only the multiplier. Both are registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick (random bots use the RandomBot lists and never get them). No playerbots file is edited and there is no conf key.
 */
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "Action.h"
#include "Multiplier.h"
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
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    char const* const COMBAT_STRATEGY = "tofu buffs";
    char const* const NC_STRATEGY = "tofu buffs nc";
    char const* const COMBAT_ENTRY = "+tofu buffs";
    char const* const NC_ENTRY = "+tofu buffs nc";
    char const* const MULTIPLIER_NAME = "tofu buffs";

    constexpr uint32 CAP_MS = 60 * IN_MILLISECONDS;

    enum BuffGroup : uint8
    {
        GROUP_NONE,
        GROUP_BLESSING,
        GROUP_WILD,
        GROUP_THORNS,
        GROUP_SHOUT,
        GROUP_HORN,
    };

    BuffGroup GroupOfAction(std::string const& name)
    {
        if (name == "cast blessing")
            return GROUP_BLESSING;
        if (name == "mark of the wild" || name == "mark of the wild on party")
            return GROUP_WILD;
        if (name == "thorns" || name == "thorns on main tank" || name == "tofu dailies thorns")
            return GROUP_THORNS;
        if (name == "commanding shout")
            return GROUP_SHOUT;
        if (name == "horn of winter")
            return GROUP_HORN;
        return GROUP_NONE;
    }

    bool StartsWith(char const* text, char const* prefix)
    {
        return std::strncmp(text, prefix, std::strlen(prefix)) == 0;
    }

    // By the spell's English name (Spell.dbc locale 0), so every rank counts.
    BuffGroup GroupOfSpell(SpellInfo const* info)
    {
        if (!info || !info->SpellName[0])
            return GROUP_NONE;
        char const* const name = info->SpellName[0];
        if (StartsWith(name, "Blessing of ") || StartsWith(name, "Greater Blessing of "))
            return GROUP_BLESSING;
        if (!std::strcmp(name, "Mark of the Wild") || !std::strcmp(name, "Gift of the Wild"))
            return GROUP_WILD;
        if (!std::strcmp(name, "Thorns"))
            return GROUP_THORNS;
        if (!std::strcmp(name, "Commanding Shout"))
            return GROUP_SHOUT;
        return GROUP_NONE;
    }

    struct CastRecord
    {
        uint32 lastMs = 0;
        bool thisFight = false;
    };

    // Per bot (raw GUID): (group, target raw GUID) to its last cast.
    std::mutex stateLock;
    std::unordered_map<uint64, std::map<std::pair<uint8, uint64>, CastRecord>> casts;

    bool IsBuffBot(Player* bot)
    {
        if (!bot)
            return false;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    bool CapAllows(Player* bot, BuffGroup group, Unit* target)
    {
        uint64 const targetKey = target ? target->GetGUID().GetRawValue() : bot->GetGUID().GetRawValue();
        std::lock_guard<std::mutex> guard(stateLock);
        auto botIt = casts.find(bot->GetGUID().GetRawValue());
        if (botIt == casts.end())
            return true;
        auto it = botIt->second.find({ uint8(group), targetKey });
        if (it == botIt->second.end())
            return true;
        if (it->second.thisFight)
            return false;
        return getMSTimeDiff(it->second.lastMs, getMSTime()) >= CAP_MS;
    }

    class TofuBuffsMultiplier : public Multiplier
    {
    public:
        TofuBuffsMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, MULTIPLIER_NAME) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;
            BuffGroup const group = GroupOfAction(action->getName());
            if (group == GROUP_NONE || !IsBuffBot(bot))
                return 1.0f;
            if (!bot->IsInCombat())
                return 0.0f;
            if (group == GROUP_HORN)
                return 1.0f;
            return CapAllows(bot, group, action->GetTarget()) ? 1.0f : 0.0f;
        }
    };

    // Combat engine: the stock non-combat buff triggers, by class, plus the multiplier.
    class TofuBuffsStrategy : public Strategy
    {
    public:
        TofuBuffsStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return COMBAT_STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            Player* bot = botAI->GetBot();
            switch (bot ? bot->getClass() : 0)
            {
                case CLASS_PALADIN:
                    triggers.push_back(new TriggerNode("blessing needed", { NextAction("cast blessing", ACTION_HIGH + 1.0f) }));
                    break;
                case CLASS_DRUID:
                    triggers.push_back(new TriggerNode("mark of the wild", { NextAction("mark of the wild", ACTION_HIGH + 1.2f) }));
                    triggers.push_back(new TriggerNode("mark of the wild on party", { NextAction("mark of the wild on party", ACTION_HIGH + 1.1f) }));
                    triggers.push_back(new TriggerNode("thorns on main tank", { NextAction("thorns on main tank", ACTION_HIGH + 1.0f) }));
                    triggers.push_back(new TriggerNode("thorns", { NextAction("thorns", ACTION_HIGH + 0.9f) }));
                    break;
                default:
                    break;
            }
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuBuffsMultiplier(botAI));
        }
    };

    // Non-combat engine: only the multiplier, which zeroes the stock buff actions there.
    class TofuBuffsNonCombatStrategy : public Strategy
    {
    public:
        TofuBuffsNonCombatStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return NC_STRATEGY; }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuBuffsMultiplier(botAI));
        }
    };

    class TofuBuffsStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuBuffsStrategyContext()
        {
            creators[COMBAT_STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuBuffsStrategy(botAI); };
            creators[NC_STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuBuffsNonCombatStrategy(botAI); };
        }
    };

    void AppendStrategy(std::string& list, char const* entry)
    {
        // Exact entries only: "+tofu buffs" is a prefix of "+tofu buffs nc".
        std::string const wanted(entry);
        size_t start = 0;
        while (start <= list.size())
        {
            size_t const end = list.find(',', start);
            std::string const item = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (item == wanted)
                return;
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += wanted;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuBuffsStrategyContext());
    }
}

class TofuBotBuffs_WorldScript : public WorldScript
{
public:
    TofuBotBuffs_WorldScript() : WorldScript("TofuBotBuffs_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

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
            LOG_INFO("module", "TofuBotsAdjustments: group buffs in combat only (blessings, Mark and Gift of the Wild, Thorns, Commanding Shout at most once per target per fight and per {} s; Horn of Winter in combat only).", CAP_MS / IN_MILLISECONDS);
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies, COMBAT_ENTRY);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies, NC_ENTRY);
    }

private:
    bool registered = false;
};

class TofuBotBuffs_PlayerScript : public PlayerScript
{
public:
    TofuBotBuffs_PlayerScript() : PlayerScript("TofuBotBuffs_PlayerScript", { PLAYERHOOK_ON_SPELL_CAST, PLAYERHOOK_ON_PLAYER_ENTER_COMBAT, PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerSpellCast(Player* player, Spell* spell, bool /*skipCheck*/) override
    {
        if (!player || !spell)
            return;
        BuffGroup const group = GroupOfSpell(spell->GetSpellInfo());
        if (group == GROUP_NONE || !IsBuffBot(player))
            return;
        Unit* target = spell->m_targets.GetUnitTarget();
        uint64 const targetKey = target ? target->GetGUID().GetRawValue() : player->GetGUID().GetRawValue();
        std::lock_guard<std::mutex> guard(stateLock);
        CastRecord& record = casts[player->GetGUID().GetRawValue()][{ uint8(group), targetKey }];
        record.lastMs = getMSTime();
        record.thisFight = player->IsInCombat();
    }

    void OnPlayerEnterCombat(Player* player, Unit* /*enemy*/) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = casts.find(player->GetGUID().GetRawValue());
        if (it == casts.end())
            return;
        for (auto& [key, record] : it->second)
            record.thisFight = false;
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(stateLock);
        casts.erase(player->GetGUID().GetRawValue());
    }
};

void AddSC_tofubots_buffs()
{
    new TofuBotBuffs_WorldScript();
    new TofuBotBuffs_PlayerScript();
}
