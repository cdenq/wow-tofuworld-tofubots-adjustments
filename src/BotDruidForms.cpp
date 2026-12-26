/*
 * mod-tofubots-adjustments, druid forms (Tofu Worldview): travel form, the spec's own form out of combat, and shapeshift root breaks for every druid bot (Chris, 2026-12-19).
 *
 * Beside a master the riding table (BotRiding.cpp) gives the druid its mounts, Travel Form, and flight forms; this file has the forms he does not decide. Stock playerbots keeps cat, bear, moonkin, and tree forms only in combat (each spell's node prerequisite shifts the druid).
 *
 * Strategy "tofu druid forms" (both engines, all ten class registries, rules only for druids; appended to the altbot and random bot strategy lists every tick):
 *   Travel, out of combat, for a druid the riding table does not decide for (no master on its map, or not in his group): Travel Form when it has no real mount it can use there and more than TravelDistance yards to go (to its master, else to the end of its current path), until LEAVE_DISTANCE; never during a profession or fishing loop.
 *   Aquatic Form, out of combat (Chris, 2026-12-21): when it swims beside a master in the water, after QUIET_MS without a spell other than a form (stock takes it only fully underwater). The core ends the form when the druid leaves the water.
 *   Gap close, in combat (feral only): Travel Form, or Aquatic Form when it swims, when the current target is more than TravelDistance yards away, then its spec form at Feral Charge range when Feral Charge is ready, else in melee range. Any other druid that is in Travel or Aquatic Form in combat shifts to its spec form at once, whatever its mana, or leaves the form when it cannot pay for the shift (stock leaves Aquatic Form only above its medium mana).
 *   Spec form, out of combat: tree for Restoration, moonkin for Balance, bear for a bot with the stock "bear" strategy, else cat, when that form is known; after QUIET_MS without a spell other than a form, not while eating or drinking or below the stock medium health and mana (it leaves the form then, so stock food works), not mounted, in Travel, Flight, or Aquatic Form, swimming, or while its master rides.
 *   Root break, both engines: rooted, or slowed by SNARE_PCT or more, by an effect a shapeshift removes (Unit::RemoveAurasByShapeShift), and needing to move (in combat: a feral out of melee range of its target, a caster out of SpellDistance; out of combat: following and more than LEAVE_DISTANCE from its master): it cancels its form and casts it again (in caster form: its spec form), at most once every ROOT_BREAK_MS.
 *   Feral cleanse (Chris, 2026-12-19), out of combat: stock "nc" (every druid) removes curses and poisons from the party with a caster-form step; a feral druid is held back (multiplier 0) when another bot of its group, alive, on its map, and within OTHER_RANGE yards, knows a spell that removes that type (curse: Remove Curse, Remove Lesser Curse, Cleanse Spirit; poison: Cure Poison, Abolish Poison, Cure Toxins, Cleanse Spirit, Purify, Cleanse). A feral druid counts only when it comes before this bot in group order, so of several feral druids the first does it. Real players never count. In combat ferals never cleanse (stock has no "cure" for them).
 *   Multiplier "tofu druid forms": stock "check mount state" is 0 while in Travel Form, and in any fighting form with a target close by (it takes every form off there, to get a bot off its mount for a fight, and the first spell or attack put the form back a moment later); while traveling out of combat or closing a gap in combat, every spell action and every form change other than this strategy's is 0.
 *
 * Keys TofuBotsAdjustments.DruidForms.Enable (registration at startup) and .TravelDistance. No playerbots file is edited.
 */
#include "Config.h"
#include "Group.h"
#include "Log.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Action.h"
#include "AiFactory.h"
#include "Event.h"
#include "MovementActions.h"
#include "GenericSpellActions.h"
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
#include "BotController.h"
#include "BotDruidForms.h"
#include "BotRest.h"
#include "BotRoles.h"
#include "BotMountPick.h"
#include "BotRiding.h"
#include "BotToggles.h"
#include "TofuBotsCommon.h"
#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    using TofuBots::Riding::Swims;

    std::string const STRATEGY = "tofu druid forms";
    std::string const ENTRY = "+tofu druid forms";
    std::string const T_TRAVEL = "tofu druid travel";
    std::string const T_LEAVE_TRAVEL = "tofu druid leave travel";
    std::string const T_GAP_CLOSE = "tofu druid gap close";
    std::string const T_GAP_END = "tofu druid gap end";
    std::string const T_SPEC_FORM = "tofu druid spec form";
    std::string const T_AQUATIC = "tofu druid aquatic";
    std::string const T_REST = "tofu druid rest";
    std::string const T_ROOT_BREAK = "tofu druid root break";
    std::string const M_FORMS = "tofu druid forms";

    // Stock English spell names, resolved per bot by playerbots' "spell id" value (0 when unknown).
    std::string const CAT_FORM = "cat form";
    std::string const BEAR_FORM = "bear form";
    std::string const DIRE_BEAR_FORM = "dire bear form";
    std::string const TRAVEL_FORM = "travel form";
    std::string const AQUATIC_FORM = "aquatic form";
    std::string const MOONKIN_FORM = "moonkin form";
    std::string const TREE_FORM = "tree of life";
    std::string const FERAL_CHARGE_BEAR = "feral charge - bear";
    std::string const FERAL_CHARGE_CAT = "feral charge - cat";

    constexpr float LEAVE_DISTANCE = 10.0f;       // out of combat: Travel Form ends this close to the master or the path end
    constexpr float FERAL_CHARGE_RANGE = 25.0f;   // Feral Charge - Bear and - Cat, 8 to 25 yards (from recall)
    constexpr uint32 QUIET_MS = 5 * IN_MILLISECONDS;
    constexpr uint32 ROOT_BREAK_MS = 3 * IN_MILLISECONDS;
    constexpr int32 SNARE_PCT = 50;
    constexpr uint32 CHECK_MS = 1000;
    constexpr float OTHER_RANGE = 40.0f;

    struct Settings
    {
        bool enable = false;
        float travelDistance = 30.0f;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.DruidForms.Enable", false);
        s.travelDistance = std::clamp(sConfigMgr->GetOption<float>("TofuBotsAdjustments.DruidForms.TravelDistance", 30.0f), 15.0f, 100.0f);
        settings = s;
    }

    // Per bot: last spell other than a form (for QUIET_MS) and last root break.
    std::mutex stateLock;
    std::unordered_map<uint64, uint32> lastSpellMs;
    std::unordered_map<uint64, uint32> lastBreakMs;

    uint32 Since(std::unordered_map<uint64, uint32> const& map, Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = map.find(bot->GetGUID().GetRawValue());
        if (it == map.end())
            return UINT32_MAX;
        return getMSTimeDiff(it->second, getMSTime());
    }

    void Note(std::unordered_map<uint64, uint32>& map, Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        map[bot->GetGUID().GetRawValue()] = getMSTime();
    }

    void Forget(Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        lastSpellMs.erase(bot->GetGUID().GetRawValue());
        lastBreakMs.erase(bot->GetGUID().GetRawValue());
    }

    // ---------------------------------------------------------------- helpers

    uint32 SpellIdOf(PlayerbotAI* botAI, std::string const& name)
    {
        return botAI->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
    }

    // The shapeshift form a spell puts the caster in (its SPELL_AURA_MOD_SHAPESHIFT effect), FORM_NONE for any other spell.
    ShapeshiftForm FormOfSpell(uint32 spellId)
    {
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info)
            return FORM_NONE;
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.IsAura(SPELL_AURA_MOD_SHAPESHIFT))
                return ShapeshiftForm(effect.MiscValue);
        return FORM_NONE;
    }

    bool IsFormSpell(SpellInfo const* info)
    {
        if (!info)
            return false;
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.IsAura(SPELL_AURA_MOD_SHAPESHIFT))
                return true;
        return false;
    }

    bool IsDruidBot(Player* bot)
    {
        return settings.enable && bot && bot->getClass() == CLASS_DRUID && bot->IsInWorld() && bot->IsAlive() && GET_PLAYERBOT_AI(bot);
    }

    bool InCombat(PlayerbotAI* botAI, Player* bot)
    {
        return bot->IsInCombat() || botAI->GetState() == BOT_STATE_COMBAT;
    }

    bool InTravelForm(Player* bot) { return bot->GetShapeshiftForm() == FORM_TRAVEL; }

    // Travel or Aquatic Form: the forms that close a gap in combat.
    // Any druid form, Tree of Life included (stock RemoveShapeshift leaves it on).
    void LeaveForm(Player* bot) { bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT); }

    bool InGapForm(Player* bot) { return InTravelForm(bot) || bot->GetShapeshiftForm() == FORM_AQUA; }

    bool InMovementForm(Player* bot)
    {
        ShapeshiftForm const form = bot->GetShapeshiftForm();
        return form == FORM_TRAVEL || form == FORM_AQUA || form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC;
    }

    bool Underwater(Player* bot) { return bot->GetLiquidData().Status == LIQUID_MAP_UNDER_WATER; }

    // By the role it plays, which a player can choose against the talents (BotRoles.h).
    bool IsFeral(Player* bot)
    {
        TofuBots::Roles::Role const role = TofuBots::Roles::Of(bot);
        return role == TofuBots::Roles::Role::Tank || role == TofuBots::Roles::Role::Melee;
    }

    // The spec's own form: tree for Restoration, moonkin for Balance, bear for a bot running the stock "bear" strategy, else cat; 0 when that form is not known.
    uint32 SpecFormSpell(PlayerbotAI* botAI, Player* bot)
    {
        uint8 tree = AiFactory::GetPlayerSpecTab(bot);
        // A player's bot goes by the role it plays, which may not be the one of its talents (BotRoles.h).
        if (TofuBots::IsOwnBot(bot))
        {
            TofuBots::Roles::Role const role = TofuBots::Roles::Of(bot);
            tree = role == TofuBots::Roles::Role::Healer ? DRUID_TAB_RESTORATION : role == TofuBots::Roles::Role::Ranged ? DRUID_TAB_BALANCE : DRUID_TAB_FERAL;
        }
        switch (tree)
        {
            case DRUID_TAB_RESTORATION:
                return SpellIdOf(botAI, TREE_FORM);
            case DRUID_TAB_BALANCE:
                return SpellIdOf(botAI, MOONKIN_FORM);
            case DRUID_TAB_FERAL:
            {
                if (botAI->HasStrategy("bear", BOT_STATE_COMBAT) || !SpellIdOf(botAI, CAT_FORM))
                {
                    if (uint32 const dire = SpellIdOf(botAI, DIRE_BEAR_FORM))
                        return dire;
                    return SpellIdOf(botAI, BEAR_FORM);
                }
                return SpellIdOf(botAI, CAT_FORM);
            }
            default:
                return 0;
        }
    }

    // The known form spell that gives the form the bot is in, 0 in caster form.
    uint32 CurrentFormSpell(PlayerbotAI* botAI, Player* bot)
    {
        ShapeshiftForm const form = bot->GetShapeshiftForm();
        if (form == FORM_NONE)
            return 0;
        for (std::string const& name : { CAT_FORM, DIRE_BEAR_FORM, BEAR_FORM, TRAVEL_FORM, AQUATIC_FORM, MOONKIN_FORM, TREE_FORM })
        {
            uint32 const id = SpellIdOf(botAI, name);
            if (id && FormOfSpell(id) == form)
                return id;
        }
        return 0;
    }

    // A form spell the bot can cast now: known, off the global cooldown, mana for it (CanCastSpell ignores power), and CanCastSpell (outdoors for Travel Form, not in water, and the rest of Spell::CheckCast).
    bool CanShift(PlayerbotAI* botAI, Player* bot, uint32 spellId, bool checkCast = true)
    {
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info || !bot->HasSpell(spellId) || bot->HasUnitState(UNIT_STATE_LOST_CONTROL) || bot->IsNonMeleeSpellCast(false))
            return false;
        if (bot->GetSpellHistory()->HasGlobalCooldown(info))
            return false;
        if (int32(bot->GetPower(POWER_MANA)) < info->CalcPowerCost(bot, info->GetSchoolMask()))
            return false;
        return !checkCast || botAI->CanCastSpell(spellId, bot, true);
    }

    bool Shift(PlayerbotAI* botAI, Player* bot, uint32 spellId)
    {
        if (!CanShift(botAI, bot, spellId))
            return false;
        return botAI->CastSpell(spellId, bot);
    }

    // The bot's master when he is another player on its map.
    Player* MasterHere(PlayerbotAI* botAI, Player* bot)
    {
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !master->IsInWorld() || !master->IsInMap(bot))
            return nullptr;
        return master;
    }

    bool BusyWithLoop(Player* bot)
    {
        uint32 const guid = bot->GetGUID().GetCounter();
        return TofuBots::Toggles::IsOn(guid, "profession training") || TofuBots::Toggles::IsOn(guid, "fishing training") || TofuBots::Toggles::IsOn(guid, "fishing gear");
    }

    bool Follows(PlayerbotAI* botAI)
    {
        return botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT) && !botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT);
    }

    // Out of combat: how far the bot still has to go (to its master while it follows him, else to the end of its current path); negative when it has nowhere to go.
    float DistanceToGo(PlayerbotAI* botAI, Player* bot, Player* master)
    {
        if (master)
        {
            if (!Follows(botAI))
                return -1.0f;
            return bot->GetDistance2d(master);
        }
        if (botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT) || !bot->movespline || bot->movespline->Finalized())
            return -1.0f;
        auto const end = bot->movespline->FinalDestination();
        return bot->GetExactDist2d(end.x, end.y);
    }

    // Whether the bot has a mount it can use here other than a form.
    bool HasRealMount(Player* bot)
    {
        TofuBots::MountPick::Mounts const mounts = TofuBots::MountPick::ChooseMounts(bot);
        return mounts.ground.spellId != 0 || mounts.walker.spellId != 0;
    }

    bool CommonTravelChecks(PlayerbotAI* botAI, Player* bot)
    {
        return !bot->IsMounted() && !bot->IsInFlight() && !bot->GetVehicle() && !botAI->IsInVehicle() && !BusyWithLoop(bot);
    }

    // Out of combat, not beside a master the riding table answers for: whether the bot should be in Travel Form now (hysteresis: LEAVE_DISTANCE once in it).
    bool WantsTravel(PlayerbotAI* botAI, Player* bot)
    {
        if (InCombat(botAI, bot) || TofuBots::Riding::Owns(bot, botAI) || !CommonTravelChecks(botAI, bot) || !bot->IsOutdoors() || Swims(bot) || !SpellIdOf(botAI, TRAVEL_FORM))
            return false;
        ShapeshiftForm const form = bot->GetShapeshiftForm();
        if (form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC || form == FORM_AQUA)
            return false;
        float const distance = DistanceToGo(botAI, bot, MasterHere(botAI, bot));
        if (distance <= (form == FORM_TRAVEL ? LEAVE_DISTANCE : settings.travelDistance))
            return false;
        return !HasRealMount(bot);  // stock check mount state mounts it for long moves
    }

    // Out of combat, swimming beside a master in the water.
    bool WantsAquatic(PlayerbotAI* botAI, Player* bot)
    {
        if (InCombat(botAI, bot) || !Swims(bot) || InMovementForm(bot) || !CommonTravelChecks(botAI, bot))
            return false;
        Player* master = MasterHere(botAI, bot);
        if (!master || !Follows(botAI) || TofuBots::Riding::MainRideOf(master) != TofuBots::RideTable::MainRide::Water)
            return false;
        return Since(lastSpellMs, bot) >= QUIET_MS && CanShift(botAI, bot, SpellIdOf(botAI, AQUATIC_FORM));
    }

    Unit* CurrentTarget(PlayerbotAI* botAI)
    {
        Unit* target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
        return target && target->IsAlive() ? target : nullptr;
    }

    // A target this close makes stock "check mount state" take the bot off its mount and out of its form (CheckMountStateAction::CalculateDismountDistance).
    bool TargetClose(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!target || !target->IsInMap(bot))
            return false;
        float const distance = (PlayerbotAI::IsMelee(bot) ? sPlayerbotAIConfig.MeleeDistance : sPlayerbotAIConfig.SpellDistance) + 2.0f;
        return bot->GetExactDist(target) <= distance + bot->GetCombatReach() + target->GetCombatReach();
    }

    bool FeralChargeReady(PlayerbotAI* botAI, Player* bot)
    {
        for (std::string const& name : { FERAL_CHARGE_BEAR, FERAL_CHARGE_CAT })
        {
            uint32 const id = SpellIdOf(botAI, name);
            if (id && !bot->GetSpellHistory()->HasCooldown(id))
                return true;
        }
        return false;
    }

    // The form that closes a gap where the bot is: Aquatic Form when it swims, else Travel Form outdoors; 0 for none.
    uint32 GapFormSpell(PlayerbotAI* botAI, Player* bot)
    {
        if (Swims(bot))
            return SpellIdOf(botAI, AQUATIC_FORM);
        return bot->IsOutdoors() ? SpellIdOf(botAI, TRAVEL_FORM) : 0;
    }

    // In combat: a feral closing on a far target in Travel or Aquatic Form (hysteresis once in one: Feral Charge range when it is ready, else melee range).
    bool WantsGapClose(PlayerbotAI* botAI, Player* bot)
    {
        if (!InCombat(botAI, bot) || !IsFeral(bot) || !CommonTravelChecks(botAI, bot) || !GapFormSpell(botAI, bot))
            return false;
        Unit* target = CurrentTarget(botAI);
        if (!target || !target->IsInMap(bot))
            return false;
        if (!InGapForm(bot))
            return bot->GetDistance(target) > settings.travelDistance;
        if (bot->IsWithinMeleeRange(target))
            return false;
        return !(FeralChargeReady(botAI, bot) && bot->GetDistance(target) <= FERAL_CHARGE_RANGE);
    }

    // An effect Unit::RemoveAurasByShapeShift would remove: a root, or a snare of SNARE_PCT or more.
    bool ShiftableImpairment(Player* bot)
    {
        uint64 const mask = (1ULL << MECHANIC_SNARE) | (1ULL << MECHANIC_ROOT);
        for (auto const& [id, application] : bot->GetAppliedAuras())
        {
            Aura const* aura = application->GetBase();
            SpellInfo const* info = aura->GetSpellInfo();
            if (!(info->GetAllEffectsMechanicMask() & mask))
                continue;
            if (info->HasAttribute(SPELL_ATTR0_CU_AURA_CC) && !(info->SpellFamilyName == SPELLFAMILY_WARRIOR && (info->SpellFamilyFlags[1] & 0x20)))
                continue;
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            {
                AuraEffect const* effect = aura->GetEffect(i);
                if (!effect)
                    continue;
                if (effect->GetAuraType() == SPELL_AURA_MOD_ROOT)
                    return true;
                if (effect->GetAuraType() == SPELL_AURA_MOD_DECREASE_SPEED && effect->GetAmount() <= -SNARE_PCT)
                    return true;
            }
        }
        return false;
    }

    bool NeedsToMove(PlayerbotAI* botAI, Player* bot)
    {
        if (InCombat(botAI, bot))
        {
            Unit* target = CurrentTarget(botAI);
            if (!target || !target->IsInMap(bot))
                return false;
            if (IsFeral(bot) || InGapForm(bot))
                return !bot->IsWithinMeleeRange(target);
            return bot->GetDistance(target) > sPlayerbotAIConfig.SpellDistance;
        }
        Player* master = MasterHere(botAI, bot);
        return master && Follows(botAI) && bot->GetDistance2d(master) > LEAVE_DISTANCE;
    }

    bool WantsRootBreak(PlayerbotAI* botAI, Player* bot)
    {
        if (bot->IsMounted() || bot->IsInFlight() || bot->GetVehicle() || bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
            return false;
        if (!ShiftableImpairment(bot) || !NeedsToMove(botAI, bot))
            return false;
        if (Since(lastBreakMs, bot) < ROOT_BREAK_MS)
            return false;
        uint32 const form = CurrentFormSpell(botAI, bot);
        return form ? CanShift(botAI, bot, form, false) : CanShift(botAI, bot, SpecFormSpell(botAI, bot));
    }

    bool LowForRest(Player* bot)
    {
        // The controller's bots eat only on the Rest Up task (BotRest.cpp), which takes them out of the form itself.
        if (TofuBots::Controller::Live(bot))
            return false;
        if (bot->GetHealthPct() < float(sPlayerbotAIConfig.MediumHealth))
            return true;
        return bot->GetMaxPower(POWER_MANA) > 0 && bot->GetPowerPct(POWER_MANA) < float(sPlayerbotAIConfig.MediumMana);
    }

    // Out of combat, not traveling, not swimming: the bot may be in its spec form.
    bool SpecFormAllowed(PlayerbotAI* botAI, Player* bot)
    {
        if (InCombat(botAI, bot) || bot->IsMounted() || bot->IsInFlight() || bot->GetVehicle() || InMovementForm(bot))
            return false;
        if (Swims(bot) || Underwater(bot) || bot->IsSitState() || BusyWithLoop(bot))
            return false;
        if (Player* master = MasterHere(botAI, bot))
            if (TofuBots::Riding::MainRides(master))
                return false;
        return !WantsTravel(botAI, bot);
    }

    bool WantsSpecForm(PlayerbotAI* botAI, Player* bot)
    {
        if (!SpecFormAllowed(botAI, bot) || LowForRest(bot))
            return false;
        uint32 const spell = SpecFormSpell(botAI, bot);
        if (!spell || bot->GetShapeshiftForm() == FormOfSpell(spell))
            return false;
        if (Since(lastSpellMs, bot) < QUIET_MS)
            return false;
        return CanShift(botAI, bot, spell);
    }

    bool WantsRest(PlayerbotAI* botAI, Player* bot)
    {
        if (InCombat(botAI, bot) || bot->GetShapeshiftForm() == FORM_NONE || InMovementForm(bot))
            return false;
        return LowForRest(bot) && botAI->HasStrategy("food", BOT_STATE_NON_COMBAT);
    }

    // ---------------------------------------------------------------- triggers

    using Predicate = bool (*)(PlayerbotAI*, Player*);

    class TofuDruidTrigger : public Trigger
    {
    public:
        TofuDruidTrigger(PlayerbotAI* botAI, std::string const& name, Predicate predicate, int32 interval)
            : Trigger(botAI, name, interval), predicate(predicate) {}

        bool IsActive() override { return IsDruidBot(bot) && !TofuBots::Rest::Resting(bot) && predicate(botAI, bot); }

    private:
        Predicate predicate;
    };

    bool TravelNeeded(PlayerbotAI* botAI, Player* bot)
    {
        return !InTravelForm(bot) && WantsTravel(botAI, bot) && CanShift(botAI, bot, SpellIdOf(botAI, TRAVEL_FORM));
    }

    bool LeaveTravelNeeded(PlayerbotAI* botAI, Player* bot)
    {
        return InTravelForm(bot) && !InCombat(botAI, bot) && !TofuBots::Riding::Owns(bot, botAI) && !WantsTravel(botAI, bot);
    }

    bool GapCloseNeeded(PlayerbotAI* botAI, Player* bot)
    {
        // Also from Travel Form into Aquatic Form at the shore, and back.
        if (!WantsGapClose(botAI, bot))
            return false;
        uint32 const spell = GapFormSpell(botAI, bot);
        return bot->GetShapeshiftForm() != FormOfSpell(spell) && CanShift(botAI, bot, spell);
    }

    bool GapEndNeeded(PlayerbotAI* botAI, Player* bot)
    {
        return InGapForm(bot) && InCombat(botAI, bot) && !WantsGapClose(botAI, bot);
    }

    // ---------------------------------------------------------------- actions

    // Shifts into the form a rule picks.
    class TofuDruidShiftAction : public Action
    {
    public:
        using Pick = uint32 (*)(PlayerbotAI*, Player*);

        TofuDruidShiftAction(PlayerbotAI* botAI, std::string const& name, Pick pick) : Action(botAI, name), pick(pick) {}

        bool isUseful() override { return IsDruidBot(bot); }

        bool Execute(Event /*event*/) override { return Shift(botAI, bot, pick(botAI, bot)); }

    private:
        Pick pick;
    };

    // Out of combat: cancel Travel Form (free); the spec form follows after QUIET_MS.
    class TofuDruidLeaveTravelAction : public Action
    {
    public:
        TofuDruidLeaveTravelAction(PlayerbotAI* botAI) : Action(botAI, T_LEAVE_TRAVEL) {}

        bool isUseful() override { return IsDruidBot(bot) && InTravelForm(bot); }

        bool Execute(Event /*event*/) override
        {
            LeaveForm(bot);
            return true;
        }
    };

    // In combat: from Travel or Aquatic Form into the spec form (cat or bear for a feral at the end of a gap close), else back to caster form.
    class TofuDruidGapEndAction : public Action
    {
    public:
        TofuDruidGapEndAction(PlayerbotAI* botAI) : Action(botAI, T_GAP_END) {}

        bool isUseful() override { return IsDruidBot(bot) && InGapForm(bot); }

        bool Execute(Event /*event*/) override
        {
            uint32 const spell = SpecFormSpell(botAI, bot);
            if (spell && Shift(botAI, bot, spell))
                return true;
            SpellInfo const* info = spell && bot->HasSpell(spell) ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            if (info && int32(bot->GetPower(POWER_MANA)) >= info->CalcPowerCost(bot, info->GetSchoolMask()))
                return false;  // on the global cooldown: try again next tick
            LeaveForm(bot);
            return true;
        }
    };

    class TofuDruidRestAction : public Action
    {
    public:
        TofuDruidRestAction(PlayerbotAI* botAI) : Action(botAI, T_REST) {}

        bool isUseful() override { return IsDruidBot(bot) && bot->GetShapeshiftForm() != FORM_NONE; }

        bool Execute(Event /*event*/) override
        {
            LeaveForm(bot);
            return true;
        }
    };

    // Cancel the form and cast it again (in caster form: the spec form); entering a form removes roots and snares (Unit::RemoveAurasByShapeShift).
    class TofuDruidRootBreakAction : public Action
    {
    public:
        TofuDruidRootBreakAction(PlayerbotAI* botAI) : Action(botAI, T_ROOT_BREAK) {}

        bool isUseful() override { return IsDruidBot(bot); }

        bool Execute(Event /*event*/) override
        {
            uint32 const current = CurrentFormSpell(botAI, bot);
            uint32 const spell = current ? current : SpecFormSpell(botAI, bot);
            if (!CanShift(botAI, bot, spell, current == 0))
                return false;
            Note(lastBreakMs, bot);
            if (current)
                LeaveForm(bot);
            return botAI->CastSpell(spell, bot);
        }
    };

    // ---------------------------------------------------------------- feral cleanse

    // The dispel type of a stock druid cure action, 0 for any other action.
    uint32 CureType(std::string const& name)
    {
        if (name == "remove curse on party" || name == "remove curse")
            return DISPEL_CURSE;
        if (name == "abolish poison on party" || name == "cure poison on party" || name == "abolish poison" || name == "cure poison")
            return DISPEL_POISON;
        return 0;
    }

    std::vector<std::string> const& RemoversOf(uint32 dispelType)
    {
        static std::vector<std::string> const curse = { "remove curse", "remove lesser curse", "cleanse spirit" };
        static std::vector<std::string> const poison = { "cure poison", "abolish poison", "cure toxins", "cleanse spirit", "purify", "cleanse" };
        return dispelType == DISPEL_CURSE ? curse : poison;
    }

    // Another bot of the group that can remove this dispel type: alive, on the bot's map, within OTHER_RANGE, knowing a remover; a feral druid only when it comes before the bot in group order.
    bool OtherCanRemove(Player* bot, uint32 dispelType)
    {
        Group* group = bot->GetGroup();
        if (!group)
            return false;
        bool passedSelf = false;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member)
                continue;
            if (member == bot)
            {
                passedSelf = true;
                continue;
            }
            if (!member->IsInWorld() || !member->IsInMap(bot) || !member->IsAlive() || !bot->IsWithinDistInMap(member, OTHER_RANGE))
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            if (!memberAI)
                continue;
            if (passedSelf && member->getClass() == CLASS_DRUID && AiFactory::GetPlayerSpecTab(member) == DRUID_TAB_FERAL)
                continue;
            for (std::string const& spell : RemoversOf(dispelType))
                if (memberAI->HasSpell(spell))
                    return true;
        }
        return false;
    }

    // ---------------------------------------------------------------- multiplier

    bool IsFormChange(std::string const& name)
    {
        return name == "caster form" || name == "cat form" || name == "bear form" || name == "dire bear form" || name == "moonkin form" || name == "tree form" || name == "travel form" || name == "aquatic form" || name == "flight form" || name == "swift flight form";
    }

    class TofuDruidFormsMultiplier : public Multiplier
    {
    public:
        TofuDruidFormsMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_FORMS) {}

        float GetValue(Action* action) override
        {
            if (!action || !IsDruidBot(bot))
                return 1.0f;
            std::string const name = action->getName();
            if (uint32 const dispelType = CureType(name))
                if (!InCombat(botAI, bot) && IsFeral(bot) && OtherCanRemove(bot, dispelType))
                    return 0.0f;
            // On foot it has nothing to dismount from, so only the form would go.
            if (name == "check mount state" && bot->GetShapeshiftForm() != FORM_NONE && !InMovementForm(bot) && !bot->IsMounted() && TargetClose(botAI, bot))
                return 0.0f;
            if (!InGapForm(bot))
                return 1.0f;
            if (name == "check mount state" && InTravelForm(bot))
                return 0.0f;
            bool const holding = InCombat(botAI, bot) ? WantsGapClose(botAI, bot) : WantsTravel(botAI, bot);
            if (!holding)
                return 1.0f;
            if (IsFormChange(name) || dynamic_cast<CastSpellAction*>(action))
                return 0.0f;
            return 1.0f;
        }
    };

    // ---------------------------------------------------------------- strategy

    class TofuDruidFormsStrategy : public Strategy
    {
    public:
        TofuDruidFormsStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            Player* bot = botAI->GetBot();
            if (!bot || bot->getClass() != CLASS_DRUID)
                return;
            // Above stock movement (follow is a default action at 1, reach melee ACTION_HIGH + 1) and rotations, below stock food (4.1, 4.2) only for the spec form.
            triggers.push_back(new TriggerNode(T_ROOT_BREAK, { NextAction(T_ROOT_BREAK, ACTION_MOVE + 9.0f) }));
            triggers.push_back(new TriggerNode(T_GAP_END, { NextAction(T_GAP_END, ACTION_HIGH + 8.5f) }));
            triggers.push_back(new TriggerNode(T_GAP_CLOSE, { NextAction(T_GAP_CLOSE, ACTION_HIGH + 8.0f) }));
            triggers.push_back(new TriggerNode(T_TRAVEL, { NextAction(T_TRAVEL, ACTION_MOVE + 4.0f) }));
            triggers.push_back(new TriggerNode(T_LEAVE_TRAVEL, { NextAction(T_LEAVE_TRAVEL, ACTION_MOVE + 4.0f) }));
            triggers.push_back(new TriggerNode(T_REST, { NextAction(T_REST, 4.5f) }));
            triggers.push_back(new TriggerNode(T_AQUATIC, { NextAction(T_AQUATIC, 1.6f) }));
            triggers.push_back(new TriggerNode(T_SPEC_FORM, { NextAction(T_SPEC_FORM, 1.5f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuDruidFormsMultiplier(botAI));
        }
    };

    // ---------------------------------------------------------------- registration

    class TofuDruidFormsStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuDruidFormsStrategyContext()
        {
            creators[STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDruidFormsStrategy(botAI); };
        }
    };

    class TofuDruidFormsTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuDruidFormsTriggerContext()
        {
            creators[T_TRAVEL] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDruidTrigger(botAI, T_TRAVEL, TravelNeeded, CHECK_MS); };
            creators[T_LEAVE_TRAVEL] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDruidTrigger(botAI, T_LEAVE_TRAVEL, LeaveTravelNeeded, CHECK_MS); };
            creators[T_GAP_CLOSE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDruidTrigger(botAI, T_GAP_CLOSE, GapCloseNeeded, 1); };
            creators[T_GAP_END] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDruidTrigger(botAI, T_GAP_END, GapEndNeeded, 1); };
            creators[T_SPEC_FORM] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDruidTrigger(botAI, T_SPEC_FORM, WantsSpecForm, CHECK_MS); };
            creators[T_REST] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDruidTrigger(botAI, T_REST, WantsRest, CHECK_MS); };
            creators[T_ROOT_BREAK] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDruidTrigger(botAI, T_ROOT_BREAK, WantsRootBreak, 1); };
            creators[T_AQUATIC] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDruidTrigger(botAI, T_AQUATIC, WantsAquatic, CHECK_MS); };
        }
    };

    class TofuDruidFormsActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuDruidFormsActionContext()
        {
            creators[T_TRAVEL] = [](PlayerbotAI* botAI) -> Action* { return new TofuDruidShiftAction(botAI, T_TRAVEL, [](PlayerbotAI* ai, Player*) { return SpellIdOf(ai, TRAVEL_FORM); }); };
            creators[T_GAP_CLOSE] = [](PlayerbotAI* botAI) -> Action* { return new TofuDruidShiftAction(botAI, T_GAP_CLOSE, GapFormSpell); };
            creators[T_LEAVE_TRAVEL] = [](PlayerbotAI* botAI) -> Action* { return new TofuDruidLeaveTravelAction(botAI); };
            creators[T_GAP_END] = [](PlayerbotAI* botAI) -> Action* { return new TofuDruidGapEndAction(botAI); };
            creators[T_SPEC_FORM] = [](PlayerbotAI* botAI) -> Action* { return new TofuDruidShiftAction(botAI, T_SPEC_FORM, SpecFormSpell); };
            creators[T_REST] = [](PlayerbotAI* botAI) -> Action* { return new TofuDruidRestAction(botAI); };
            creators[T_ROOT_BREAK] = [](PlayerbotAI* botAI) -> Action* { return new TofuDruidRootBreakAction(botAI); };
            creators[T_AQUATIC] = [](PlayerbotAI* botAI) -> Action* { return new TofuDruidShiftAction(botAI, T_AQUATIC, [](PlayerbotAI* ai, Player*) { return SpellIdOf(ai, AQUATIC_FORM); }); };
        }
    };

    void AppendStrategy(std::string& list, std::string const& entry)
    {
        size_t start = 0;
        while (start <= list.size())
        {
            size_t const end = list.find(',', start);
            std::string const item = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (item == entry)
                return;
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += entry;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuDruidFormsStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuDruidFormsTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuDruidFormsActionContext());
    }
}

namespace TofuBots::DruidForms
{
    float CatchUpDistance()
    {
        return settings.enable ? settings.travelDistance : 0.0f;
    }
}

class TofuBotDruidForms_WorldScript : public WorldScript
{
public:
    TofuBotDruidForms_WorldScript() : WorldScript("TofuBotDruidForms_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
            if (!settings.enable)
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
            active = true;
            LOG_INFO("module", "TofuBotsAdjustments: druid forms enabled (every druid bot: travel form past {} yards, spec form out of combat after {} s, root and snare breaks).", static_cast<uint32>(settings.travelDistance), QUIET_MS / IN_MILLISECONDS);
        }
        if (!active)
            return;
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies, ENTRY);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies, ENTRY);
        AppendStrategy(sPlayerbotAIConfig.RandomBotCombatStrategies, ENTRY);
        AppendStrategy(sPlayerbotAIConfig.RandomBotNonCombatStrategies, ENTRY);
    }

private:
    bool registered = false;
    bool active = false;
};

class TofuBotDruidForms_PlayerScript : public PlayerScript
{
public:
    TofuBotDruidForms_PlayerScript() : PlayerScript("TofuBotDruidForms_PlayerScript", { PLAYERHOOK_ON_SPELL_CAST, PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerSpellCast(Player* player, Spell* spell, bool /*skipCheck*/) override
    {
        if (!settings.enable || !player || !spell || player->getClass() != CLASS_DRUID || !GET_PLAYERBOT_AI(player))
            return;
        if (IsFormSpell(spell->GetSpellInfo()))
            return;
        Note(lastSpellMs, player);
    }

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            Forget(player);
    }
};

void AddSC_tofubots_druid_forms()
{
    new TofuBotDruidForms_WorldScript();
    new TofuBotDruidForms_PlayerScript();
}
