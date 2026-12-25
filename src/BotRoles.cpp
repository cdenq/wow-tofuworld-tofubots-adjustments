/*
 * mod-tofubots-adjustments (Tofu Worldview): the role of a player's own bots (altbots, class bots, autonomous alts while grouped with him), and "role".
 *
 * The setting (TofuBot's Strategy Editor, BotEditor.cpp): Auto (no row) or a role, saved as the toggle "role". Auto follows the talents. A chosen role loads the class's rotation for it (BotRoleTable.h) in place of the one its talents would get; playerbots reads tank, healer, and ranged from the loaded rotation, so targets, distance, and mana follow. The class strategies "aoe", "cc", and "boost" still read the talents. BotJobs.cpp calls Apply after the jobs, every 2 s, so a stock strategy reset is undone within that time; it writes only when another role's rotation is loaded. On Auto that also takes off a rotation a saved strategy list brought back at login.
 * A Frost or Unholy death knight on Dailies keeps the rotation of the job (JobDecides).
 *
 * "role": the bot says its role. "role <auto|tank|healer|melee|ranged>": sets it. "role all" (TofuBot's Group Roles, in party chat): one of his bots, the one with the lowest GUID, counts the whole party or raid by role, players and random bots included, and lists the names of each and who is offline.
 *
 * No playerbots file is edited and there is no conf key: the strategy "tofu roles" is registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "BotRoles.h"

#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"

#include "Action.h"
#include "AiFactory.h"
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

#include "BotJobs.h"
#include "BotToggles.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace
{
    char const* const STRATEGY_NAME = "tofu roles";
    char const* const STRATEGY_ENTRY = "+tofu roles";
    char const* const CMD_ROLE = "role";
    char const* const ACT_ROLE = "tofu role";
    char const* const PARAM_ALL = "all";

    char const* const TOGGLE = "role";

    constexpr uint32 SPELL_CAT_FORM = 768;
    constexpr uint32 AURA_THICK_HIDE = 16931;     // AiFactory's own test for a bear
    constexpr uint32 AURA_RIGHTEOUS_FURY = 25780; // stays on a paladin that stops tanking, and draws the mobs to a healer

    using TofuBots::Roles::Role;

    bool IsRolesBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        return master && master != bot && TofuBots::IsClientPlayer(master) && TofuBots::IsOwnBot(bot);
    }

    // Every own bot of the master in the group hears "role all"; the one with the lowest GUID answers for all.
    bool Speaks(Player* bot, Player* master, Group* group)
    {
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == bot || member->GetGUID().GetRawValue() > bot->GetGUID().GetRawValue() || !TofuBots::IsOwnBot(member))
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            if (memberAI && memberAI->GetMaster() == master)
                return false;
        }
        return true;
    }

    class TofuRoleAction : public Action
    {
    public:
        TofuRoleAction(PlayerbotAI* botAI) : Action(botAI, ACT_ROLE) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!IsRolesBot(bot, botAI) || event.getOwner() != master)
                return false;
            Group* group = bot->GetGroup();
            std::string const param = event.getParam();
            if (std::optional<Role> const role = TofuBots::Roles::Named(param))
            {
                if (!TofuBots::Roles::Offers(bot, *role))
                {
                    TofuBotReport::Say(bot, std::string("Cannot play the role ") + TofuBots::Roles::Name(*role));
                    return true;
                }
                TofuBots::Roles::Set(bot, *role); // BotJobs.cpp applies it within 2 s, outside the engine's own run
            }
            if (param != PARAM_ALL || !group)
            {
                TofuBotReport::Say(bot, TofuBots::Roles::Name(TofuBots::Roles::Of(bot)));
                return true;
            }
            if (!Speaks(bot, master, group))
                return true;
            using Names = std::vector<std::pair<std::string, std::string>>;
            std::map<Role, Names> names;
            std::size_t offTanks = 0;
            std::size_t offHealers = 0;
            Names offline;
            for (Group::MemberSlot const& slot : group->GetMemberSlots())
            {
                if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid))
                {
                    Names& list = names[TofuBots::Roles::Of(member)];
                    switch (TofuBots::Roles::OffRoleOf(member))
                    {
                        case TofuOffRoles::OffRole::Tank: // first, as in the formations
                            list.insert(list.begin() + static_cast<std::ptrdiff_t>(offTanks++), { member->GetName(), "off-tank" });
                            break;
                        case TofuOffRoles::OffRole::Healer: // last
                            list.push_back({ member->GetName(), "off-healer" });
                            ++offHealers;
                            break;
                        default:
                            list.insert(list.end() - static_cast<std::ptrdiff_t>(&list == &names[Role::Ranged] ? offHealers : 0), { member->GetName(), "" });
                            break;
                    }
                }
                else
                    offline.push_back({ slot.name, "" });
            }
            auto count = [&names](Role role, char const* one, char const* many)
            {
                size_t const n = names[role].size();
                return std::to_string(n) + " " + (n == 1 ? one : many);
            };
            botAI->TellMaster("Group roles: " + count(Role::Tank, "tank", "tanks") + ", " + count(Role::Healer, "healer", "healers") + ", " + count(Role::Melee, "melee DPS", "melee DPS") + Off(offTanks, " (", "off-tank", ")") + ", and " + count(Role::Ranged, "ranged DPS", "ranged DPS") + Off(offHealers, " (", "off-healer", ")") + ".");
            Tell("Tanks", names[Role::Tank]);
            Tell("Healers", names[Role::Healer]);
            Tell("Melee DPS", names[Role::Melee], Off(offTanks, ", ", "off-tank", ""));
            Tell("Ranged DPS", names[Role::Ranged], Off(offHealers, ", ", "off-healer", ""));
            Tell("Offline", offline);
            return true;
        }

    private:
        // " (2 off-tanks)"; nothing for none.
        static std::string Off(std::size_t n, char const* before, char const* one, char const* after)
        {
            return n ? before + std::to_string(n) + " " + one + (n == 1 ? "" : "s") + after : "";
        }

        void Tell(std::string const& label, std::vector<std::pair<std::string, std::string>> const& names, std::string const& more = "")
        {
            if (names.empty())
                return;
            for (std::string const& line : TofuBotReport::ResultLines(label + " (" + std::to_string(names.size()) + more + ")", names))
                botAI->TellMaster(line);
        }
    };

    class TofuRolesStrategy : public Strategy
    {
    public:
        TofuRolesStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_ROLE, { NextAction(ACT_ROLE, ACTION_PASSTHROUGH) }));
        }
    };

    class TofuRolesStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuRolesStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuRolesStrategy(botAI); };
        }
    };

    class TofuRolesTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuRolesTriggerContext()
        {
            creators[CMD_ROLE] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_ROLE); };
        }
    };

    class TofuRolesActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuRolesActionContext()
        {
            creators[ACT_ROLE] = [](PlayerbotAI* botAI) -> Action* { return new TofuRoleAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuRolesStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuRolesTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuRolesActionContext());
    }
}

namespace TofuBots::Roles
{
    Role FromTalents(Player* player)
    {
        uint8 const tree = AiFactory::GetPlayerSpecTab(player);
        switch (player->getClass())
        {
            case CLASS_WARRIOR: return tree == WARRIOR_TAB_PROTECTION ? Role::Tank : Role::Melee;
            case CLASS_PALADIN: return tree == PALADIN_TAB_PROTECTION ? Role::Tank : tree == PALADIN_TAB_HOLY ? Role::Healer : Role::Melee;
            case CLASS_PRIEST: return tree == PRIEST_TAB_SHADOW ? Role::Ranged : Role::Healer;
            case CLASS_DEATH_KNIGHT: return tree == DEATH_KNIGHT_TAB_BLOOD ? Role::Tank : Role::Melee;
            case CLASS_SHAMAN: return tree == SHAMAN_TAB_ELEMENTAL ? Role::Ranged : tree == SHAMAN_TAB_RESTORATION ? Role::Healer : Role::Melee;
            case CLASS_DRUID:
                if (tree == DRUID_TAB_BALANCE)
                    return Role::Ranged;
                if (tree == DRUID_TAB_RESTORATION)
                    return Role::Healer;
                return player->HasSpell(SPELL_CAT_FORM) && !player->HasAura(AURA_THICK_HIDE) ? Role::Melee : Role::Tank;
            case CLASS_ROGUE: return Role::Melee;
            default: return Role::Ranged;
        }
    }

    Role Setting(Player* bot) { return bot ? Named(TofuBots::Toggles::GetValue(bot->GetGUID().GetCounter(), TOGGLE)).value_or(Role::Auto) : Role::Auto; }

    bool JobDecides(Player* bot)
    {
        return bot->getClass() == CLASS_DEATH_KNIGHT && AiFactory::GetPlayerSpecTab(bot) != DEATH_KNIGHT_TAB_BLOOD && TofuBots::Jobs::Of(bot) == TofuBots::Jobs::Job::Dailies;
    }

    bool Offers(Player* bot, Role role)
    {
        if (role == Role::Auto)
            return true;
        return FindRotation(bot->getClass(), role, AiFactory::GetPlayerSpecTab(bot), [bot](uint32 spell) { return bot->HasSpell(spell); }) != nullptr;
    }

    Role Of(Player* player)
    {
        if (TofuBots::IsOwnBot(player))
            if (Role const role = Setting(player); role != Role::Auto && !JobDecides(player) && Offers(player, role))
                return role;
        return FromTalents(player);
    }

    TofuOffRoles::OffRole OffRoleOf(Player* player)
    {
        Role const role = Of(player);
        uint8 const cls = player->getClass();
        if (role == Role::Ranged)
            return cls == CLASS_DRUID || cls == CLASS_PRIEST || cls == CLASS_SHAMAN ? TofuOffRoles::OffRole::Healer : TofuOffRoles::OffRole::None;
        if (role != Role::Melee)
            return TofuOffRoles::OffRole::None;
        bool offTank = cls == CLASS_DEATH_KNIGHT || cls == CLASS_DRUID || cls == CLASS_PALADIN || cls == CLASS_WARRIOR;
        if (TofuBots::IsOwnBot(player) && TofuBots::Jobs::Of(player) == TofuBots::Jobs::Job::Dailies)
            offTank = cls == CLASS_DEATH_KNIGHT && AiFactory::GetPlayerSpecTab(player) == DEATH_KNIGHT_TAB_UNHOLY;
        return offTank ? TofuOffRoles::OffRole::Tank : TofuOffRoles::OffRole::None;
    }

    void Set(Player* bot, Role role)
    {
        uint32 const guid = bot->GetGUID().GetCounter();
        if (role == Role::Auto)
            TofuBots::Toggles::Set(guid, TOGGLE, false);
        else
            TofuBots::Toggles::SetValue(guid, TOGGLE, Word(role));
    }

    void Apply(Player* bot, PlayerbotAI* botAI)
    {
        // An autonomous alt on its own goes by its talents; one that never had a role chosen is left alone.
        if ((!TofuBots::IsOwnBot(bot) && Setting(bot) == Role::Auto) || JobDecides(bot))
            return;
        uint8 const cls = bot->getClass();
        Role const want = Of(bot);
        Rotation const* row = FindRotation(cls, want, AiFactory::GetPlayerSpecTab(bot), [bot](uint32 spell) { return bot->HasSpell(spell); });
        if (!row)
            return;
        auto inCombat = [botAI](std::string const& name) { return botAI->HasStrategy(name, BOT_STATE_COMBAT); };
        auto outOfCombat = [botAI](std::string const& name) { return botAI->HasStrategy(name, BOT_STATE_NON_COMBAT); };
        std::optional<Role> const loaded = LoadedRole(cls, inCombat);
        // On Auto a rotation the table does not know stays: a raid setup, or one set by hand.
        if (loaded == want || (!loaded && Setting(bot) == Role::Auto))
            return;

        std::vector<std::string> combat = SplitNames(row->combat);
        std::vector<std::string> nonCombat = SplitNames(row->nonCombat);
        std::set<std::string> governed = Governed(cls, true);
        std::set<std::string> governedOut = Governed(cls, false);
        if (cls != CLASS_WARLOCK)
        {
            governed.insert({ std::string(HEALER_SAVES_MANA), std::string(HEALER_DPS) });
            governedOut.insert(std::string(HEALER_SAVES_MANA));
            if (want == Role::Healer)
            {
                if (sPlayerbotAIConfig.AutoSaveMana)
                {
                    combat.emplace_back(HEALER_SAVES_MANA);
                    nonCombat.emplace_back(HEALER_SAVES_MANA);
                }
                if (!sPlayerbotAIConfig.IsRestrictedHealerDPSMap(bot->GetMapId()))
                    combat.emplace_back(HEALER_DPS);
            }
        }
        if (std::string const line = ChangeLine(governed, combat, inCombat); !line.empty())
            botAI->ChangeStrategy(line, BOT_STATE_COMBAT);
        if (std::string const line = ChangeLine(governedOut, nonCombat, outOfCombat); !line.empty())
            botAI->ChangeStrategy(line, BOT_STATE_NON_COMBAT);
        if (cls == CLASS_PALADIN && want != Role::Tank)
            bot->RemoveAurasDueToSpell(AURA_RIGHTEOUS_FURY);
        LOG_INFO("module", "TofuBotsAdjustments: role: {} plays {} ({}).", bot->GetName(), Name(want), Setting(bot) == Role::Auto ? "Auto, from its talents" : "chosen");
    }

    char const* Name(Role role)
    {
        switch (role)
        {
            case Role::Tank: return "Tank";
            case Role::Healer: return "Healer";
            case Role::Melee: return "Melee DPS";
            case Role::Ranged: return "Ranged DPS";
            default: return "Auto";
        }
    }

    char const* Word(Role role)
    {
        switch (role)
        {
            case Role::Tank: return "tank";
            case Role::Healer: return "healer";
            case Role::Melee: return "melee";
            case Role::Ranged: return "ranged";
            default: return "auto";
        }
    }

    std::optional<Role> Named(std::string const& word)
    {
        for (Role const role : { Role::Auto, Role::Tank, Role::Healer, Role::Melee, Role::Ranged })
            if (word == Word(role))
                return role;
        return std::nullopt;
    }
}

class TofuBotRoles_WorldScript : public WorldScript
{
public:
    TofuBotRoles_WorldScript() : WorldScript("TofuBotRoles_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
            TofuOffRoles::SetLookup(TofuBots::Roles::OffRoleOf);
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
            LOG_INFO("module", "TofuBotsAdjustments: roles enabled (Auto from the talents, or one chosen per bot; role for one bot, role all for the whole group).");
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

void AddSC_tofubots_roles()
{
    new TofuBotRoles_WorldScript();
}
