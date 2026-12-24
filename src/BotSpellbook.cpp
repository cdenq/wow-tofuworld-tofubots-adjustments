/*
 * mod-tofubots-adjustments (Tofu Worldview): the server side of TofuBot's Cast Spells window: one own bot's spellbook, and "selfcast". No conf keys.
 *
 * ".tofuspell list <name>" on the core's addon command channel (as BotInvite.cpp) is answered with hidden addon whispers with the prefix TofuSpell: "B<name>", "T<tab>^<title>" per tab (0 is General, the class's skill lines follow), "R<spell>^<tab>^<kind>^<cooldown left, s>^<cooldown, s>^<skill>^<skill's maximum>" entries joined with '~' (skill 0 for a spell of no profession), and "E". TofuBot reads name, rank, and icon from its own client. Kinds:
 *   c castable, f castable and lands at the bot's feet; not castable: p passive, w opens a profession's window, i needs an item, o needs an object or a corpse, t needs a target.
 *
 * What is listed is what the client shows in its spellbook: the bot's active spells of its active spec, the highest rank only, without recipes (SPELL_ATTR0_IS_TRADESKILL), hidden spells (SPELL_ATTR0_DO_NOT_DISPLAY), languages, mounts, and companions.
 *
 * "selfcast <spell ID>" (whisper): the bot casts a castable spell, on itself or on the ground at its feet, as a normal cast with every stock check. It breaks off its own cast for it, gets off its mount, stops for a spell with a cast time, leaves a druid or Ghost Wolf form the spell does not allow, and waits up to WAIT_MS for the global cooldown. One line says that it was cast, or why not.
 */

#include "Chat.h"
#include "CommandScript.h"
#include "DBCStores.h"
#include "Log.h"
#include "MotionMaster.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "ChatHelper.h"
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

#include "BotAutoBehaviors.h"
#include "BotRiding.h"
#include "TofuAutonomousAlt.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    char const* const ADDON_PREFIX = "TofuSpell";
    constexpr std::size_t ADDON_MAX = 240;

    std::string const STRATEGY_NAME = "tofu spellbook";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const COMMAND = "selfcast";
    std::string const ACT_COMMAND = "tofu self cast";
    std::string const RETRY = "tofu self cast retry"; // trigger and action

    constexpr uint32 WAIT_MS = 3 * IN_MILLISECONDS; // for the global cooldown, or a step the bot still takes

    void SendAddon(Player* player, std::string const& body)
    {
        if (!player->GetSession() || player->GetSession()->IsSocketClosed())
            return;
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, player, player, std::string(ADDON_PREFIX) + "\t" + body);
        player->GetSession()->SendPacket(&data);
    }

    // ---------------------------------------------------------------- the spellbook

    // See the top of the file.
    char KindOf(SpellInfo const* info)
    {
        if (info->IsPassive())
            return 'p';
        if (info->HasEffect(SPELL_EFFECT_TRADE_SKILL))
            return 'w';
        uint32 const mask = info->GetExplicitTargetMask() | info->Targets;
        if (mask & (TARGET_FLAG_ITEM_MASK | TARGET_FLAG_GLYPH_SLOT))
            return 'i';
        if (mask & (TARGET_FLAG_GAMEOBJECT_MASK | TARGET_FLAG_CORPSE_MASK))
            return 'o';
        if ((mask & TARGET_FLAG_UNIT_MASK) || info->HasEffect(SPELL_EFFECT_ATTACK) || info->IsAutoRepeatRangedSpell())
            return 't';
        return mask & TARGET_FLAG_DEST_LOCATION ? 'f' : 'c';
    }

    bool Castable(char kind) { return kind == 'c' || kind == 'f'; }

    // The skill line a spell stands under for this bot: its class's or profession's own first, for a spell that is under several.
    SkillLineEntry const* LineOf(Player* bot, uint32 spellId)
    {
        SkillLineEntry const* found = nullptr;
        SkillLineAbilityMapBounds const bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        for (auto it = bounds.first; it != bounds.second; ++it)
        {
            SkillLineAbilityEntry const* ability = it->second;
            if ((ability->RaceMask && !(ability->RaceMask & bot->getRaceMask())) || (ability->ClassMask && !(ability->ClassMask & bot->getClassMask())))
                continue;
            SkillLineEntry const* line = sSkillLineStore.LookupEntry(ability->SkillLine);
            if (!line)
                continue;
            if (line->categoryId == SKILL_CATEGORY_CLASS || line->categoryId == SKILL_CATEGORY_PROFESSION || line->categoryId == SKILL_CATEGORY_SECONDARY)
                return line;
            if (!found)
                found = line;
        }
        return found;
    }

    bool InSpellbook(Player* bot, SpellInfo const* info, SkillLineEntry const* line)
    {
        if (info->HasAttribute(SPELL_ATTR0_DO_NOT_DISPLAY) || info->HasAttribute(SPELL_ATTR0_IS_TRADESKILL) || info->HasEffect(SPELL_EFFECT_LANGUAGE))
            return false;
        if (line && (line->id == SKILL_MOUNTS || line->id == SKILL_COMPANIONS || line->categoryId == SKILL_CATEGORY_LANGUAGES))
            return false;
        return !TofuAutonomousAlt::IsSupersededRank(bot, info);
    }

    uint32 Seconds(uint32 ms) { return (ms + IN_MILLISECONDS - 1) / IN_MILLISECONDS; }

    void SendBook(Player* main, Player* bot)
    {
        std::map<uint32, std::string> lines; // class skill lines, in the order of their IDs
        struct Entry
        {
            uint32 spell;
            uint32 line; // 0: General
            std::string rest;
        };
        std::vector<Entry> entries;
        for (auto const& [spellId, known] : bot->GetSpellMap())
        {
            (void)known;
            if (!bot->HasActiveSpell(spellId))
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info)
                continue;
            SkillLineEntry const* line = LineOf(bot, spellId);
            if (!InSpellbook(bot, info, line))
                continue;
            Entry entry;
            entry.spell = spellId;
            entry.line = 0;
            if (line && line->categoryId == SKILL_CATEGORY_CLASS)
            {
                entry.line = line->id;
                lines[line->id] = line->name[LOCALE_enUS] ? line->name[LOCALE_enUS] : "Class";
            }
            bool const trade = line && (line->categoryId == SKILL_CATEGORY_PROFESSION || line->categoryId == SKILL_CATEGORY_SECONDARY);
            uint32 const left = bot->GetSpellHistory()->HasCooldown(info) ? bot->GetSpellHistory()->GetRemainingCooldown(info) : 0;
            entry.rest = std::string("^") + KindOf(info) + "^" + std::to_string(Seconds(left)) + "^" + std::to_string(Seconds(std::max(info->RecoveryTime, info->CategoryRecoveryTime))) + "^" + std::to_string(trade ? bot->GetPureSkillValue(line->id) : 0) + "^" + std::to_string(trade ? bot->GetPureMaxSkillValue(line->id) : 0);
            entries.push_back(entry);
        }

        SendAddon(main, "B" + bot->GetName());
        std::map<uint32, uint32> tabs = { { 0, 0 } };
        SendAddon(main, "T0^General");
        for (auto const& [id, title] : lines)
        {
            uint32 const tab = static_cast<uint32>(tabs.size());
            tabs[id] = tab;
            SendAddon(main, "T" + std::to_string(tab) + "^" + title);
        }
        std::string body;
        for (Entry const& entry : entries)
        {
            std::string const text = std::to_string(entry.spell) + "^" + std::to_string(tabs[entry.line]) + entry.rest;
            if (!body.empty() && body.size() + text.size() + 1 > ADDON_MAX)
            {
                SendAddon(main, body);
                body.clear();
            }
            body += (body.empty() ? "R" : "~") + text;
        }
        if (!body.empty())
            SendAddon(main, body);
        SendAddon(main, "E");
    }

    // ---------------------------------------------------------------- selfcast

    struct Pending
    {
        uint32 spell = 0;
        uint32 sinceMs = 0;
    };

    std::mutex pendingLock;
    std::unordered_map<ObjectGuid, Pending> pendings; // casts that wait for the global cooldown

    std::optional<Pending> GetPending(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(pendingLock);
        auto it = pendings.find(guid);
        return it == pendings.end() ? std::nullopt : std::optional<Pending>(it->second);
    }

    void SetPending(ObjectGuid guid, std::optional<Pending> const& pending)
    {
        std::lock_guard<std::mutex> guard(pendingLock);
        if (pending)
            pendings[guid] = *pending;
        else
            pendings.erase(guid);
    }

    std::string WhyNot(SpellCastResult result)
    {
        switch (result)
        {
            case SPELL_FAILED_NOT_READY: return "not ready yet";
            case SPELL_FAILED_NO_POWER: return "not enough mana, rage, energy, or runes";
            case SPELL_FAILED_REAGENTS: return "a reagent is missing";
            case SPELL_FAILED_TOTEMS:
            case SPELL_FAILED_TOTEM_CATEGORY: return "a tool or totem is missing";
            case SPELL_FAILED_REQUIRES_SPELL_FOCUS: return "it has to stand at the right object";
            case SPELL_FAILED_AFFECTING_COMBAT: return "not in combat";
            case SPELL_FAILED_ONLY_SHAPESHIFT: return "wrong stance or form";
            case SPELL_FAILED_NOT_SHAPESHIFT: return "not in this form";
            case SPELL_FAILED_ONLY_OUTDOORS: return "only outdoors";
            case SPELL_FAILED_ONLY_STEALTHED: return "only while stealthed";
            case SPELL_FAILED_NO_PET: return "it has no pet";
            case SPELL_FAILED_NO_COMBO_POINTS: return "it has no combo points";
            case SPELL_FAILED_CASTER_AURASTATE: return "only after a certain event in a fight";
            case SPELL_FAILED_STUNNED:
            case SPELL_FAILED_SILENCED:
            case SPELL_FAILED_CONFUSED:
            case SPELL_FAILED_FLEEING: return "it has no control of itself";
            default: return "error " + std::to_string(static_cast<uint32>(result));
        }
    }

    bool IsSpellbookBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        return master && master != bot && TofuBots::IsClientPlayer(master) && TofuBots::IsOwnBot(bot);
    }

    void Fail(Player* bot, SpellInfo const* info, std::string const& why)
    {
        SetPending(bot->GetGUID(), std::nullopt);
        TofuBotReport::Say(bot, "Could not cast " + ChatHelper::FormatSpell(info), why);
    }

    // One try; keeps or drops the pending cast.
    void Try(Player* bot, Pending const& pending)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(pending.spell);
        if (!info || !bot->HasActiveSpell(pending.spell))
        {
            SetPending(bot->GetGUID(), std::nullopt);
            TofuBotReport::Say(bot, "Does not know that spell");
            return;
        }
        char const kind = KindOf(info);
        if (!Castable(kind))
            return Fail(bot, info, "it needs a target");
        if (!bot->IsAlive())
            return Fail(bot, info, "it is dead");
        if (bot->IsInFlight() || bot->GetVehicle())
            return Fail(bot, info, "not from a flight or a vehicle");
        if (bot->GetSpellHistory()->HasCooldown(info))
            return Fail(bot, info, "on cooldown for " + std::to_string(Seconds(bot->GetSpellHistory()->GetRemainingCooldown(info))) + " s");
        bool const late = getMSTimeDiff(pending.sinceMs, getMSTime()) >= WAIT_MS;
        if (!late && bot->GetSpellHistory()->HasGlobalCooldown(info))
            return SetPending(bot->GetGUID(), pending);

        bot->InterruptNonMeleeSpells(false);
        if (!bot->IsStandState())
            bot->SetStandState(UNIT_STAND_STATE_STAND);
        if (bot->IsMounted() && !info->HasAttribute(SPELL_ATTR0_ALLOW_WHILE_MOUNTED))
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
        if (bot->isMoving() && (info->CalcCastTime() > 0 || info->IsChanneled()))
        {
            bot->GetMotionMaster()->Clear();
            bot->StopMoving();
        }

        auto cast = [&]() -> SpellCastResult
        {
            if (kind == 'f')
                return bot->CastSpell(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), info->Id, false);
            return bot->CastSpell(bot, info, false);
        };
        SpellCastResult result = cast();
        if (result == SPELL_FAILED_NOT_SHAPESHIFT && (bot->getClass() == CLASS_DRUID || bot->getClass() == CLASS_SHAMAN))
        {
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            result = cast();
        }
        if (result == SPELL_CAST_OK)
        {
            SetPending(bot->GetGUID(), std::nullopt);
            TofuBotReport::Say(bot, "Cast " + ChatHelper::FormatSpell(info));
            return;
        }
        if (!late && (result == SPELL_FAILED_NOT_READY || result == SPELL_FAILED_SPELL_IN_PROGRESS || result == SPELL_FAILED_MOVING || result == SPELL_FAILED_NOT_STANDING || result == SPELL_FAILED_NOT_MOUNTED))
            return SetPending(bot->GetGUID(), pending);
        Fail(bot, info, WhyNot(result));
    }

    class TofuSelfCastAction : public Action
    {
    public:
        TofuSelfCastAction(PlayerbotAI* botAI) : Action(botAI, ACT_COMMAND) {}

        bool Execute(Event event) override
        {
            if (!IsSpellbookBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            std::string const param = event.getParam();
            Pending pending;
            if (std::from_chars(param.data(), param.data() + param.size(), pending.spell).ec != std::errc())
                return false;
            pending.sinceMs = getMSTime();
            Try(bot, pending);
            return true;
        }
    };

    class TofuSelfCastRetryTrigger : public Trigger
    {
    public:
        TofuSelfCastRetryTrigger(PlayerbotAI* botAI) : Trigger(botAI, RETRY) {}

        bool IsActive() override { return bot && GetPending(bot->GetGUID()).has_value(); }
    };

    class TofuSelfCastRetryAction : public Action
    {
    public:
        TofuSelfCastRetryAction(PlayerbotAI* botAI) : Action(botAI, RETRY) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<Pending> const pending = GetPending(bot->GetGUID());
            if (!pending)
                return false;
            Try(bot, *pending);
            return true;
        }
    };

    // ---------------------------------------------------------------- registration

    class TofuSpellbookStrategy : public Strategy
    {
    public:
        TofuSpellbookStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(COMMAND, { NextAction(ACT_COMMAND, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(RETRY, { NextAction(RETRY, ACTION_PASSTHROUGH) }));
        }
    };

    class TofuSpellbookStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuSpellbookStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuSpellbookStrategy(botAI); }; }
    };

    class TofuSpellbookTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuSpellbookTriggerContext()
        {
            creators[COMMAND] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, COMMAND); };
            creators[RETRY] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuSelfCastRetryTrigger(botAI); };
        }
    };

    class TofuSpellbookActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuSpellbookActionContext()
        {
            creators[ACT_COMMAND] = [](PlayerbotAI* botAI) -> Action* { return new TofuSelfCastAction(botAI); };
            creators[RETRY] = [](PlayerbotAI* botAI) -> Action* { return new TofuSelfCastRetryAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuSpellbookStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuSpellbookTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuSpellbookActionContext());
    }
}

class TofuBotSpellbook_CommandScript : public CommandScript
{
public:
    TofuBotSpellbook_CommandScript() : CommandScript("TofuBotSpellbook_CommandScript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable spellTable =
        {
            { "list", HandleList, SEC_PLAYER, Console::No },
        };
        static ChatCommandTable commandTable =
        {
            { "tofuspell", spellTable },
        };
        return commandTable;
    }

    static bool HandleList(ChatHandler* handler, std::string name)
    {
        Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!TofuBots::IsClientPlayer(player) || !normalizePlayerName(name))
            return true;
        for (Player* bot : TofuBots::AutoBehaviors::OwnBots(player))
            if (bot->GetName() == name)
            {
                SendBook(player, bot);
                return true;
            }
        // Not one of his bots: an empty book, so the window does not wait.
        SendAddon(player, "B" + name);
        SendAddon(player, "E");
        return true;
    }
};

class TofuBotSpellbook_WorldScript : public WorldScript
{
public:
    TofuBotSpellbook_WorldScript() : WorldScript("TofuBotSpellbook_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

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
            LOG_INFO("module", "TofuBotsAdjustments: spellbook enabled (.tofuspell list, and selfcast for spells without a target).");
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotSpellbook_PlayerScript : public PlayerScript
{
public:
    TofuBotSpellbook_PlayerScript() : PlayerScript("TofuBotSpellbook_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            SetPending(player->GetGUID(), std::nullopt);
    }
};

void AddSC_tofubots_spellbook()
{
    new TofuBotSpellbook_CommandScript();
    new TofuBotSpellbook_WorldScript();
    new TofuBotSpellbook_PlayerScript();
}
