/*
 * mod-tofubots-adjustments, dailies healer (Tofu Worldview): a healer-spec bot that tags along like "dailies follow" and heals only the tank and itself.
 *
 * Strategy "dailies healer", in both engines, added by BotDailies.cpp (ApplyDailies) together with "dailies follow" to a player's bot with the dailies toggle on when its spec is a healer spec (PlayerbotAI::IsHeal by spec: Discipline or Holy priest, Restoration druid, Restoration shaman, Holy paladin). "dailies follow" keeps it mounted, following, and out of fights; this strategy adds the one exception:
 *   - Heal window: the tank (PlayerbotAI::GetMainTankGuid: the group's Main Tank assignment, else the first living group member with a tank spec) opens a window at or below HealerTankHealthPct when it is alive, on the bot's map, and within HealerRange yards of the master (or is the master); the bot itself opens one at or below the same percent. A window closes at or above HealerStopHealthPct, or when its unit dies, leaves, or (the tank) moves out of range of the master.
 *   - Trigger and action "tofu dailies heal" (ACTION_EMERGENCY + 2): heals the open window's unit with the lower health percent. Out of spell range or line of sight it walks there first (mounted if it is); in range it dismounts (never while flying: playerbots refuses to cast in the air), leaves any form but Tree of Life, and casts the first usable spell of its class list. Healing a unit that is in combat puts the bot in combat, so it does not remount until the fight is over.
 *   - Multiplier "tofu dailies healer": zeroes stock heals on any unit but the bot itself (CastHealingSpellAction, which HealPartyMemberAction derives from), every group heal (CastAoeHealSpellAction), and stock "reach party member to heal", so the bot's stock healer strategies heal only itself; while a window is open it also zeroes the follow mount, so the bot does not remount between heals.
 *
 * Spell names are matched by playerbots' "spell id" value (the bot's highest known rank of that name). Stock playerbots facts this relies on (read at mod-playerbots tofu e71f7f9): PlayerbotAI::CanCastSpell does not reject a target out of range, so range and line of sight are checked here; PlayerbotAI::CastSpell refuses while the bot is flying and does not dismount it.
 */

#include "BotDailiesHealer.h"

#include "Group.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "SpellAuraDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Unit.h"

#include "Action.h"
#include "Event.h"
#include "GenericSpellActions.h"
#include "MovementActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Strategy.h"
#include "Trigger.h"

#include "DruidAiObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PriestAiObjectContext.h"
#include "ShamanAiObjectContext.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    using TofuBots::DailiesHealer::STRATEGY;

    std::string const T_HEAL = "tofu dailies heal";
    std::string const A_HEAL = "tofu dailies heal";
    std::string const MULTIPLIER = "tofu dailies healer";
    std::string const FOLLOW_MOUNT = "tofu dailies follow mount";   // BotDailiesFollow.cpp

    constexpr float CRITICAL_PCT = 25.0f;     // Nature's Swiftness and Guardian Spirit
    constexpr float LAY_ON_HANDS_PCT = 15.0f;
    constexpr float BIG_HEAL_PCT = 35.0f;     // paladin Holy Light before Flash of Light
    constexpr float WALK_TO = 5.0f;           // yards inside the spell range the bot walks to

    std::atomic<float> startPct{55.0f};
    std::atomic<float> stopPct{80.0f};
    std::atomic<float> masterRange{40.0f};

    // Open heal windows per bot (raw GUID of the bot to raw GUIDs of the units it is healing). Bots of different maps update in parallel.
    std::mutex windowLock;
    std::unordered_map<uint64, std::set<uint64>> windows;

    bool HasOpenWindow(Player* bot)
    {
        std::lock_guard<std::mutex> guard(windowLock);
        auto it = windows.find(bot->GetGUID().GetRawValue());
        return it != windows.end() && !it->second.empty();
    }

    // Updates the bot's window for one unit and returns whether it is open. keep: the unit may still be healed (alive, on the map, in range).
    bool UpdateWindow(Player* bot, Unit* unit, bool keep)
    {
        uint64 const key = bot->GetGUID().GetRawValue();
        uint64 const id = unit->GetGUID().GetRawValue();
        float const pct = unit->GetHealthPct();

        std::lock_guard<std::mutex> guard(windowLock);
        std::set<uint64>& open = windows[key];
        bool result;
        if (!keep || pct >= stopPct.load())
        {
            open.erase(id);
            result = false;
        }
        else if (pct <= startPct.load())
        {
            open.insert(id);
            result = true;
        }
        else
            result = open.count(id) > 0;
        if (open.empty())
            windows.erase(key);
        return result;
    }

    // Drops windows for units that are no longer the bot or its tank (the tank changed, or left).
    void PruneWindows(Player* bot, Unit* tank)
    {
        uint64 const key = bot->GetGUID().GetRawValue();
        uint64 const self = key;
        uint64 const tankId = tank ? tank->GetGUID().GetRawValue() : 0;

        std::lock_guard<std::mutex> guard(windowLock);
        auto it = windows.find(key);
        if (it == windows.end())
            return;
        for (auto id = it->second.begin(); id != it->second.end();)
            id = (*id == self || (tankId && *id == tankId)) ? std::next(id) : it->second.erase(id);
        if (it->second.empty())
            windows.erase(it);
    }

    Player* TankFor(Player* bot)
    {
        Group* group = bot->GetGroup();
        if (!group)
            return nullptr;
        ObjectGuid const guid = PlayerbotAI::GetMainTankGuid(group);
        if (guid.IsEmpty() || guid == bot->GetGUID())
            return nullptr;
        return ObjectAccessor::GetPlayer(*bot, guid);
    }

    // The tank may be healed: alive, on the bot's map, and the master's own character or within range of him.
    bool TankHealable(Player* bot, PlayerbotAI* botAI, Player* tank)
    {
        if (!tank || !tank->IsAlive() || !tank->IsInWorld() || !tank->IsInMap(bot))
            return false;
        Player* master = botAI->GetMaster();
        if (!master || !master->IsInMap(bot))
            return false;
        return tank == master || tank->GetExactDist(master) <= masterRange.load();
    }

    // The unit to heal now: the open window with the lower health percent (the bot or its tank), or none.
    Unit* HealTarget(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot->IsAlive())
            return nullptr;
        Player* tank = TankFor(bot);
        PruneWindows(bot, tank);

        bool const tankOpen = tank && UpdateWindow(bot, tank, TankHealable(bot, botAI, tank));
        bool const selfOpen = UpdateWindow(bot, bot, true);
        if (tankOpen && selfOpen)
            return bot->GetHealthPct() < tank->GetHealthPct() ? static_cast<Unit*>(bot) : static_cast<Unit*>(tank);
        if (tankOpen)
            return tank;
        if (selfOpen)
            return bot;
        return nullptr;
    }

    // Not on a taxi or vehicle, not in the air, not already casting.
    bool FreeToHeal(Player* bot)
    {
        if (!bot->IsAlive() || bot->IsInFlight() || bot->GetVehicle() || bot->IsFlying())
            return false;
        return !bot->IsNonMeleeSpellCast(false);
    }

    // ---------------------------------------------------------------- class spell lists

    struct HealContext
    {
        Player* bot;
        PlayerbotAI* botAI;
        Unit* target;
        float pct;
    };

    struct HealStep
    {
        char const* spell;
        bool onSelf;                                    // cast on the bot (Nature's Swiftness), not on the target
        std::function<bool(HealContext const&)> when;
    };

    bool OwnAura(HealContext const& c, char const* name) { return c.botAI->HasAura(name, c.target, false, true); }
    bool AnyAura(HealContext const& c, Unit* unit, char const* name) { return c.botAI->HasAura(name, unit); }
    bool Always(HealContext const&) { return true; }

    std::vector<HealStep> const DRUID = {
        { "nature's swiftness", true, [](HealContext const& c) { return c.pct <= CRITICAL_PCT && !AnyAura(c, c.bot, "nature's swiftness"); } },
        { "healing touch", false, [](HealContext const& c) { return AnyAura(c, c.bot, "nature's swiftness"); } },
        { "swiftmend", false, [](HealContext const& c) { return OwnAura(c, "rejuvenation") || OwnAura(c, "regrowth"); } },
        { "rejuvenation", false, [](HealContext const& c) { return !OwnAura(c, "rejuvenation"); } },
        { "regrowth", false, [](HealContext const& c) { return !OwnAura(c, "regrowth"); } },
        { "nourish", false, Always },
        { "healing touch", false, Always },
    };

    std::vector<HealStep> const PRIEST = {
        { "guardian spirit", false, [](HealContext const& c) { return c.pct <= CRITICAL_PCT; } },
        { "power word: shield", false, [](HealContext const& c) { return !AnyAura(c, c.target, "weakened soul") && !AnyAura(c, c.target, "power word: shield"); } },
        { "penance", false, Always },
        { "renew", false, [](HealContext const& c) { return !OwnAura(c, "renew"); } },
        { "prayer of mending", false, [](HealContext const& c) { return !AnyAura(c, c.target, "prayer of mending"); } },
        { "flash heal", false, Always },
        { "greater heal", false, Always },
        { "heal", false, Always },
        { "lesser heal", false, Always },
    };

    std::vector<HealStep> const SHAMAN = {
        { "nature's swiftness", true, [](HealContext const& c) { return c.pct <= CRITICAL_PCT && !AnyAura(c, c.bot, "nature's swiftness"); } },
        { "healing wave", false, [](HealContext const& c) { return AnyAura(c, c.bot, "nature's swiftness"); } },
        { "riptide", false, [](HealContext const& c) { return !OwnAura(c, "riptide"); } },
        { "earth shield", false, [](HealContext const& c) { return c.target != c.bot && !AnyAura(c, c.target, "earth shield"); } },
        { "lesser healing wave", false, Always },
        { "healing wave", false, Always },
    };

    std::vector<HealStep> const PALADIN = {
        { "lay on hands", false, [](HealContext const& c) { return c.pct <= LAY_ON_HANDS_PCT && !AnyAura(c, c.target, "forbearance"); } },
        { "holy shock", false, Always },
        { "holy light", false, [](HealContext const& c) { return c.pct <= BIG_HEAL_PCT; } },
        { "flash of light", false, Always },
        { "holy light", false, Always },
    };

    std::vector<HealStep> const* StepsFor(Player* bot)
    {
        switch (bot->getClass())
        {
            case CLASS_DRUID: return &DRUID;
            case CLASS_PRIEST: return &PRIEST;
            case CLASS_SHAMAN: return &SHAMAN;
            case CLASS_PALADIN: return &PALADIN;
            default: return nullptr;
        }
    }

    SpellInfo const* InfoFor(PlayerbotAI* botAI, char const* spell)
    {
        uint32 const id = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
        return id ? sSpellMgr->GetSpellInfo(id) : nullptr;
    }

    // The bot is in range and in line of sight of the target for this spell (always, for itself).
    bool InHealRange(Player* bot, Unit* target, SpellInfo const* info)
    {
        if (target == bot)
            return true;
        float const range = info->GetMaxRange(true, bot);
        return bot->IsWithinDistInMap(target, range) && bot->IsWithinLOSInMap(target);
    }

    // The first step of the class list the bot knows, wants, and can cast on its target.
    HealStep const* PickStep(HealContext const& c)
    {
        std::vector<HealStep> const* steps = StepsFor(c.bot);
        if (!steps)
            return nullptr;
        for (HealStep const& step : *steps)
        {
            if (!c.botAI->HasSpell(step.spell) || !step.when(c))
                continue;
            if (!c.botAI->CanCastSpell(step.spell, step.onSelf ? c.bot : c.target))
                continue;
            return &step;
        }
        return nullptr;
    }

    // The longest friendly range of the class's spells the bot knows (where it must stand to heal the target), 0 when it knows none.
    float HealRange(Player* bot, PlayerbotAI* botAI)
    {
        std::vector<HealStep> const* steps = StepsFor(bot);
        float best = 0.0f;
        if (!steps)
            return best;
        for (HealStep const& step : *steps)
        {
            if (step.onSelf || !botAI->HasSpell(step.spell))
                continue;
            if (SpellInfo const* info = InfoFor(botAI, step.spell))
                best = std::max(best, info->GetMaxRange(true, bot));
        }
        return best;
    }

    // ---------------------------------------------------------------- trigger and action

    class TofuDailiesHealTrigger : public Trigger
    {
    public:
        TofuDailiesHealTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_HEAL) {}

        bool IsActive() override { return bot && FreeToHeal(bot) && HealTarget(bot, botAI); }
    };

    class TofuDailiesHealAction : public MovementAction
    {
    public:
        TofuDailiesHealAction(PlayerbotAI* botAI) : MovementAction(botAI, A_HEAL) {}

        bool isUseful() override { return FreeToHeal(bot) && HealTarget(bot, botAI); }

        bool Execute(Event /*event*/) override
        {
            Unit* target = HealTarget(bot, botAI);
            if (!target || !FreeToHeal(bot))
                return false;

            // Walk (or ride) into range first.
            if (target != bot)
            {
                float const range = HealRange(bot, botAI);
                if (range <= 0.0f)
                    return false;
                if (!bot->IsWithinDistInMap(target, range) || !bot->IsWithinLOSInMap(target))
                    return MoveNear(target, std::max(range - WALK_TO, 1.0f));
            }

            if (bot->IsMounted())
                bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
            ShapeshiftForm const form = bot->GetShapeshiftForm();
            if (form != FORM_NONE && form != FORM_TREE)
                botAI->RemoveShapeshift();

            HealContext const context{ bot, botAI, target, target->GetHealthPct() };
            HealStep const* step = PickStep(context);
            if (!step)
                return false;
            Unit* castOn = step->onSelf ? bot : target;
            SpellInfo const* info = InfoFor(botAI, step->spell);
            if (!info || !InHealRange(bot, castOn, info))
                return false;
            if (info->CalcCastTime() > 0 && bot->isMoving())
                bot->StopMoving();
            return botAI->CastSpell(step->spell, castOn);
        }
    };

    // ---------------------------------------------------------------- multiplier

    class TofuHealerMultiplier : public Multiplier
    {
    public:
        TofuHealerMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, MULTIPLIER) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;

            std::string const name = action->getName();
            if (name == A_HEAL)
                return 1.0f;
            if (name == "reach party member to heal")
                return 0.0f;
            if (name == FOLLOW_MOUNT)
                return HasOpenWindow(bot) ? 0.0f : 1.0f;
            if (dynamic_cast<CastAoeHealSpellAction*>(action))
                return 0.0f;
            if (CastHealingSpellAction* heal = dynamic_cast<CastHealingSpellAction*>(action))
            {
                Unit* target = heal->GetTarget();
                if (target && target != bot)
                    return 0.0f;
            }
            return 1.0f;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuDailiesHealerStrategy : public Strategy
    {
    public:
        TofuDailiesHealerStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // Above the follow defend (ACTION_RAID) and mount (ACTION_MOVE + 5) actions.
            triggers.push_back(new TriggerNode(T_HEAL, { NextAction(A_HEAL, ACTION_EMERGENCY + 2.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuHealerMultiplier(botAI));
        }
    };

    class HealerStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        HealerStrategyContext()
        {
            creators[STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDailiesHealerStrategy(botAI); };
        }
    };

    class HealerTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        HealerTriggerContext()
        {
            creators[T_HEAL] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesHealTrigger(botAI); };
        }
    };

    class HealerActionContext : public NamedObjectContext<Action>
    {
    public:
        HealerActionContext()
        {
            creators[A_HEAL] = [](PlayerbotAI* botAI) -> Action* { return new TofuDailiesHealAction(botAI); };
        }
    };

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new HealerStrategyContext());
        Ctx::sharedTriggerContexts.Add(new HealerTriggerContext());
        Ctx::sharedActionContexts.Add(new HealerActionContext());
    }
}

namespace TofuBots::DailiesHealer
{
    void Configure(float startHealthPct, float stopHealthPct, float range)
    {
        startPct.store(startHealthPct);
        stopPct.store(std::max(stopHealthPct, startHealthPct));
        masterRange.store(range);
    }

    void Register()
    {
        RegisterIn<DruidAiObjectContext>();
        RegisterIn<PaladinAiObjectContext>();
        RegisterIn<PriestAiObjectContext>();
        RegisterIn<ShamanAiObjectContext>();
    }
}
