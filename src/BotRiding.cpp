/*
 * mod-tofubots-adjustments, riding (Tofu Worldview): how a bot rides beside its master. One owner for mounts, Travel Form, Ghost Wolf, flight forms, take-off, landing, and flying over him.
 *
 * The rules are the table in BotRideTable.h. Here:
 *   - Every RIDE_CHECK_MS each bot the table decides for (Owns) reads its master's row, its own column, and what it can take where it stands, and takes the first step that works (Tick, on the bot's own map thread, PlayerScript::OnPlayerUpdate). A bot in the air lands before it changes to anything that walks, or gets off. Not while it fights or has a living target close by (then stock "check mount state" runs), casts, has loot in reach, is held for an errand (GetOffFor), or is indoors; "stay" bots only get off.
 *   - Gathering bots mount on their own terms (when, and that they stay mounted while the master walks), but take what the table says while he rides (WantedMounts).
 *   - Strategy "tofu follow fly", on every bot in both engines: "tofu follow fly" takes off with a flying master and lands (the stock flight-flag step, which stock runs only inside its own movement actions), and "tofu follow glide" moves a bot over a master on the ground, to a far master on foot, or down to land. The glide is a straight spline of its own, because the core's follow would path along the ground; it stands in for stock "follow", just above its relevance, so commands, loot, and errands come first.
 *   - Its multiplier turns off stock "check mount state" for the bots the table decides for, "follow" while the bot glides, and spells and form changes of a bot riding in Travel Form, Ghost Wolf, or a flight form, which would drop the form.
 *   - "set mount <auto|ground|flying|form|foot>" (Chris, 2026-12-23) stores a bot's mount setting (toggle "mount", no row for Auto, the default). A fixed setting is kept while the master walks, also on Stay; the bot gets off to loot, eat, drink, heal, cure, work, and fight, not only to refresh buffs, and Ground, Form, and Foot stay down beside a flying master (TofuAutonomousAlt::StaysGrounded for the stock flight step).
 *   - When a fight starts, a bot leaves Ghost Wolf and flight forms (its spells do not work in them, and stock takes only mounts off); Travel and Aquatic Form: BotDruidForms.cpp.
 *
 * Keys TofuBotsAdjustments.Mount.Enable, .Log.
 */

#include "BotRiding.h"

#include "Config.h"
#include "Group.h"
#include "Log.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "Timer.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "CheckMountStateAction.h"
#include "Event.h"
#include "Formations.h"
#include "GenericSpellActions.h"
#include "MovementActions.h"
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
#include "BotGathering.h"
#include "BotDruidForms.h"
#include "BotOrderedCast.h"
#include "BotRest.h"
#include "BotMountPick.h"
#include "BotCommandTable.h"
#include "BotToggles.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    using namespace TofuBots::RideTable;
    using TofuBots::MountPick::CastMount;
    using TofuBots::MountPick::ChooseMounts;
    using TofuBots::MountPick::Mounts;
    using TofuBots::MountPick::SpellName;
    using TofuBots::MountPick::TravelFormOf;
    using TofuBots::Riding::GetOff;
    using TofuBots::Riding::MainRideOf;
    using TofuBots::Riding::MainRides;
    using TofuBots::Riding::MountOf;
    using TofuBots::Riding::Owns;
    using TofuBots::Riding::Swims;

    std::string const FLY = "tofu follow fly";     // strategy, trigger, action, and multiplier
    std::string const GLIDE = "tofu follow glide"; // trigger and action
    std::string const FLY_ENTRY = "+" + FLY;
    std::string const CMD_MOUNT = "set mount";
    std::string const ACT_MOUNT = "tofu set mount";
    std::string const MOUNT_TOGGLE = "mount";

    constexpr uint32 RIDE_CHECK_MS = 500;
    // A state older than this is not used: the table no longer decides for the bot (it fights, or lost its master).
    constexpr uint32 STATE_MS = 3 * RIDE_CHECK_MS;
    // No new try for this long after every step failed, and after the best one failed and a later one worked, so a bot does not flicker.
    constexpr uint32 FAIL_WAIT_MS = 5000;
    constexpr uint32 SECOND_BEST_WAIT_MS = 30000;
    constexpr uint32 LOG_REPEAT_MS = 30000;
    // A bot that got off for a spell it then could not cast stays on for this long.
    constexpr uint32 CAST_OFF_WAIT_MS = 30000;
    // The catch-up distance: a riding bot rides on to a master on foot until it is this close (Chris).
    constexpr float CATCH_UP_DISTANCE = 10.0f;
    // A druid shifts to catch up with a master on foot only when it is this much farther from him than its formation slot is.
    constexpr float CATCH_UP_SLOT_MARGIN = 15.0f;
    // On Flying, from how far a bot flies to a master on foot: beyond every formation slot (Wide reaches 26 yards beside a master on foot), or it would fly to him and walk back to its slot for ever.
    constexpr float FLY_TO_DISTANCE = 60.0f;
    // The stock flight-flag step treats a bot less than this far above the ground (or water) as on the ground (MovementAction::UpdateMovementState).
    constexpr float ON_GROUND_MARGIN = 1.0f;
    // A parachute (a flyer lost in the air) comes off this close to the ground, as stock "check mount state" does.
    constexpr float PARACHUTE_HEIGHT = 15.0f;

    // The glide.
    constexpr float OVER_HEIGHT = 8.0f;       // over a master on the ground
    constexpr float GLIDE_TOLERANCE = 1.0f;   // how far from its spot a bot may be before it moves
    constexpr float GLIDE_SECONDS = 0.6f;     // the time one move should take: a little over the check interval, so it keeps his pace instead of stopping between checks
    constexpr float GLIDE_MIN_SPEED = 2.5f;   // yards per second
    constexpr float ARRIVE = 6.0f;            // a flight to a far master ends this far from him, inside CATCH_UP_DISTANCE
    constexpr float CLIMB = 25.0f;            // a long flight goes through a point this high above him
    constexpr float CLIMB_FROM = 60.0f;       // flights longer than this are long
    constexpr float REPATH = 8.0f;            // a new path to a far master when he moved this far since the last one

    struct Settings
    {
        bool enable = false;
        bool log = false;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Mount.Enable", false);
        s.log = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Mount.Log", false, false);
        settings = s;
    }

    // Per bot. The tick writes it; the strategy's trigger and multiplier read it, so the table is worked out once per check.
    struct RideState
    {
        uint32 checked = 0;      // last tick the table decided for the bot, 0 never
        Air air = Air::Down;
        uint32 heldAt = 0;       // GetOffFor
        uint32 heldFor = 0;
        uint32 failedAt = 0;
        uint32 failedFor = 0;
        uint32 castOffFailedAt = 0; // got off for a spell it could not cast
        uint32 groundedSpell = 0; // a flyer that did not fly in groundedArea (a scaling mount whose script gave the ground variant)
        uint32 groundedArea = 0;
        uint32 loggedAt = 0;
        bool hasAnchor = false;  // where the master stood when the flight to him was made
        float anchorX = 0.0f;
        float anchorY = 0.0f;
    };

    std::mutex stateLock;
    std::unordered_map<ObjectGuid, RideState> states;

    uint32 Now() { return std::max<uint32>(getMSTime(), 1); }

    bool Within(uint32 since, uint32 ms) { return since && getMSTimeDiff(since, Now()) < ms; }

    RideState StateOf(Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = states.find(bot->GetGUID());
        return it == states.end() ? RideState() : it->second;
    }

    void SetChecked(Player* bot, Air air)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        RideState& state = states[bot->GetGUID()];
        state.checked = Now();
        state.air = air;
        if (air != Air::ToMain)
            state.hasAnchor = false;
    }

    // Stock "check mount state" decides until the next SetChecked.
    void Disown(Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = states.find(bot->GetGUID());
        if (it != states.end())
            it->second.checked = 0;
    }

    void WaitAfterFailure(Player* bot, uint32 ms)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        RideState& state = states[bot->GetGUID()];
        state.failedAt = Now();
        state.failedFor = ms;
    }

    bool LogFailureNow(Player* bot)
    {
        if (!settings.log)
            return false;
        std::lock_guard<std::mutex> guard(stateLock);
        RideState& state = states[bot->GetGUID()];
        if (Within(state.loggedAt, LOG_REPEAT_MS))
            return false;
        state.loggedAt = Now();
        return true;
    }

    // ---------------------------------------------------------------- reading the world

    bool InFlightForm(Player* player)
    {
        ShapeshiftForm const form = player->GetShapeshiftForm();
        return form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC;
    }

    bool InTravelForm(Player* player)
    {
        ShapeshiftForm const form = player->GetShapeshiftForm();
        return form == FORM_TRAVEL || form == FORM_GHOSTWOLF;
    }

    bool InAir(Player* player) { return player->HasUnitMovementFlag(MOVEMENTFLAG_FLYING); }

    BotRide BotRideOf(Player* bot)
    {
        if (TofuBots::MountPick::OnFlyer(bot))
            return InAir(bot) ? BotRide::Flying : BotRide::FlyerGrounded;
        if (bot->IsMounted())
            return BotRide::Ground;
        return InTravelForm(bot) ? BotRide::Form : BotRide::Foot;
    }

    bool Fighting(Player* bot, PlayerbotAI* botAI) { return bot->IsInCombat() || botAI->GetState() == BOT_STATE_COMBAT; }

    // The distance at which stock "check mount state" dismounts for a target (CheckMountStateAction::CalculateDismountDistance): a bot going for one is not put on a mount.
    bool TargetClose(Player* bot, PlayerbotAI* botAI)
    {
        Unit* target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
        if (!target || !target->IsAlive() || !target->IsInMap(bot))
            return false;
        float distance = (PlayerbotAI::IsMelee(bot) ? sPlayerbotAIConfig.MeleeDistance : sPlayerbotAIConfig.SpellDistance) + 2.0f;
        if (bot->getClass() == CLASS_WARRIOR)
            distance = std::max(18.0f, distance);
        return bot->GetExactDist(target) <= distance + bot->GetCombatReach() + target->GetCombatReach();
    }

    bool Stays(PlayerbotAI* botAI) { return botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT); }

    bool Follows(PlayerbotAI* botAI) { return botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT) && !Stays(botAI); }

    // These strategies decide themselves when the bot mounts.
    bool MountsOnItsOwn(PlayerbotAI* botAI)
    {
        return botAI->HasStrategy(TofuBots::Gathering::JOB, BOT_STATE_NON_COMBAT) || botAI->HasStrategy(TofuBots::Gathering::ROUND_UP, BOT_STATE_NON_COMBAT);
    }

    // Flat while either is off the ground, so a bot over its master, or one whose master dives, counts as near.
    float DistanceTo(Player* bot, Player* master, MainRide main)
    {
        return InAir(bot) || main == MainRide::Water ? bot->GetExactDist2d(master) : bot->GetExactDist(master);
    }

    bool WantsCatchUp(Player* bot, PlayerbotAI* botAI, MainRide main, float distance)
    {
        if ((main != MainRide::Foot && main != MainRide::Water) || bot->getClass() != CLASS_DRUID || !Follows(botAI))
            return false;
        float const from = TofuBots::DruidForms::CatchUpDistance();
        if (from <= 0.0f || distance <= from)
            return false;
        // A druid in or near a far formation slot has not been left behind: measured from its master alone it would shift, fly to him, walk back to its slot, and shift again.
        if (Formation* formation = botAI->GetAiObjectContext()->GetValue<Formation*>("formation")->Get())
        {
            Player* master = botAI->GetMaster();
            WorldLocation const slot = formation->GetLocation();
            if (master && !Formation::IsNullLocation(slot) && slot.GetMapId() == master->GetMapId() && distance <= master->GetExactDist2d(slot.GetPositionX(), slot.GetPositionY()) + CATCH_UP_SLOT_MARGIN)
                return false;
        }
        uint32 const guid = bot->GetGUID().GetCounter();
        return !TofuBots::Toggles::IsOn(guid, "profession training") && !TofuBots::Toggles::IsOn(guid, "fishing training") && !TofuBots::Toggles::IsOn(guid, "fishing gear");
    }

    struct Ride
    {
        MainRide main = MainRide::Foot;
        BotRide bot = BotRide::Foot;
        Can can;
        Mounts mounts;
        uint32 form = 0;
        std::vector<Step> steps;

        uint32 SpellOf(Step step) const
        {
            switch (step)
            {
                case Step::Form: return form;
                case Step::Fly: return mounts.flyer.spellId;
                case Step::Ground: return mounts.ground.spellId;
                case Step::Walk: return mounts.walker.spellId;
                default: return 0;
            }
        }
    };

    // With a fixed setting the bot is on a mount while its master walks, so it gets off to recover, by the levels at which stock eats and drinks, and until it is well above them.
    bool Recovers(Player* bot, bool rides)
    {
        if (!rides && bot->IsSitState())
            return true;
        // The controller's bots eat only on the Rest Up task.
        if (TofuBots::Controller::Live(bot))
            return TofuBots::Rest::Resting(bot);
        float const below = static_cast<float>(rides ? sPlayerbotAIConfig.MediumHealth : sPlayerbotAIConfig.AlmostFullHealth);
        float const manaBelow = static_cast<float>(rides ? sPlayerbotAIConfig.HighMana : sPlayerbotAIConfig.AlmostFullHealth);
        return bot->GetHealthPct() < below || (bot->GetMaxPower(POWER_MANA) && bot->GetPowerPct(POWER_MANA) < manaBelow);
    }

    // A fixed setting that keeps the bot on the ground: never up with a flying master. On Flying, only a bot on Stay that is down already.
    bool Grounded(Player* bot)
    {
        Mount const mount = MountOf(bot);
        if (mount == Mount::Auto)
            return false;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI || !Owns(bot, botAI))
            return false;
        return StaysDown(mount) || (Stays(botAI) && !InAir(bot));
    }

    Ride ReadRide(Player* bot, PlayerbotAI* botAI, Player* master, Mount mount)
    {
        Ride ride;
        ride.main = MainRideOf(master);
        ride.bot = BotRideOf(bot);
        float const distance = DistanceTo(bot, master, ride.main);
        ride.can.isFar = distance > (mount == Mount::Auto ? CATCH_UP_DISTANCE : FLY_TO_DISTANCE) && Follows(botAI);
        ride.can.catchUp = WantsCatchUp(bot, botAI, ride.main, distance);

        // The spellbook is read only when the cell has a choice in it: every step allowed, does the table want anything?
        Can any = ride.can;
        any.form = any.fly = any.ground = any.walk = true;
        if (Steps(mount, ride.main, ride.bot, any).size() > 1 || OnFlyer(ride.bot))
        {
            ride.mounts = ChooseMounts(bot);
            bool const swims = Swims(bot);
            // Out of the water only onto a flyer with a flying master: any other mount or form would be lost in it.
            ride.form = swims ? 0 : TravelFormOf(bot);
            ride.can.form = ride.form != 0;
            ride.can.ground = !swims && ride.mounts.ground.spellId != 0;
            ride.can.walk = !swims && ride.mounts.walker.spellId != 0;
            ride.can.fly = ride.mounts.flyer.spellId != 0 && (!swims || ride.main == MainRide::Flying || OnFlyer(ride.bot));
            // A scaling mount whose script gives the ground variant here is as fast as a ground mount; casting it again would change nothing.
            RideState const state = StateOf(bot);
            if (ride.can.fly && !OnFlyer(ride.bot) && (bot->HasAura(ride.mounts.flyer.spellId) || (state.groundedSpell == ride.mounts.flyer.spellId && state.groundedArea == bot->GetAreaId())))
                ride.can.fly = false;
        }
        ride.steps = Steps(mount, ride.main, ride.bot, ride.can);
        return ride;
    }

    // Whether the bot may take a mount or form now (the rules of stock CheckMountStateAction::isUseful, loot in reach, and errands). A bot on Stay mounts only with a fixed setting.
    bool MayMount(Player* bot, PlayerbotAI* botAI, Mount mount)
    {
        if ((mount == Mount::Auto && Stays(botAI)) || !botAI->HasStrategy("mount", BOT_STATE_NON_COMBAT) || !bot->IsOutdoors() || bot->IsNonMeleeSpellCast(false) || TofuBots::OrderedCast::Holds(bot))
            return false;
        if (bot->GetLevel() < sPlayerbotAIConfig.UseGroundMountAtMinLevel)
            return false;
        if (bot->HasAuraType(SPELL_AURA_TRANSFORM) && bot->IsInDisallowedMountForm())
            return false;
        if (!TofuBots::Riding::MayTry(bot))
            return false;
        return !botAI->GetAiObjectContext()->GetValue<bool>("can loot")->Get();
    }

    // ---------------------------------------------------------------- carrying it out

    void ClearFlight(Player* bot)
    {
        bot->RemoveUnitMovementFlag(MOVEMENTFLAG_CAN_FLY);
        bot->RemoveUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
        bot->RemoveUnitMovementFlag(MOVEMENTFLAG_FLYING);
        bot->SendMovementFlagUpdate();
    }

    // The flags the stock flight step sets only while the master flies.
    void SetFlight(Player* bot)
    {
        bot->SetSwim(false);
        bot->RemoveUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
        bot->AddUnitMovementFlag(MOVEMENTFLAG_CAN_FLY);
        bot->AddUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
        bot->AddUnitMovementFlag(MOVEMENTFLAG_FLYING);
        bot->SendMovementFlagUpdate();
    }

    // The mount or form spell the bot rides, 0 when none.
    uint32 RiddenSpell(Player* bot)
    {
        auto const& mounted = bot->GetAuraEffectsByType(SPELL_AURA_MOUNTED);
        if (!mounted.empty())
            return mounted.front()->GetId();
        if (!InTravelForm(bot) && !InFlightForm(bot))
            return 0;
        auto const& forms = bot->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT);
        return forms.empty() ? 0 : forms.front()->GetId();
    }

    // Takes the table's steps; when none works, no new try for FAIL_WAIT_MS.
    void TakeSteps(Player* bot, PlayerbotAI* botAI, Player* master, Ride const& ride)
    {
        std::vector<uint32> spells;
        for (Step const step : ride.steps)
            if (uint32 const spell = ride.SpellOf(step))
                spells.push_back(spell);
        SpellCastResult result = SPELL_FAILED_ERROR;
        if (uint32 const taken = TofuBots::Riding::Take(bot, botAI, spells, &result))
        {
            if (taken == ride.mounts.flyer.spellId && !TofuBots::MountPick::OnFlyer(bot))
            {
                std::lock_guard<std::mutex> guard(stateLock);
                RideState& state = states[bot->GetGUID()];
                state.groundedSpell = taken;
                state.groundedArea = bot->GetAreaId();
            }
            if (settings.log)
                LOG_INFO("module", "TofuBotsAdjustments: {} took {} ({}) to ride with {} (row {}, column {}).", bot->GetName(), taken, SpellName(taken), master->GetName(), uint32(ride.main), uint32(ride.bot));
            return;
        }
        if (LogFailureNow(bot))
            LOG_INFO("module", "TofuBotsAdjustments: {} could not take {} ({}) to ride with {} (cast result {}).", bot->GetName(), spells.front(), SpellName(spells.front()), master->GetName(), uint32(result));
    }

    void Tick(Player* bot)
    {
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI || !Owns(bot, botAI) || !bot->IsAlive() || bot->IsInFlight() || bot->GetVehicle())
            return;
        if (Fighting(bot, botAI))
        {
            // A bot cannot cast its spells in these forms, and stock takes only mounts off. High up with a flying master a druid stays in the air until it has a target close by, as mounted bots do.
            if (bot->GetShapeshiftForm() == FORM_GHOSTWOLF || (InFlightForm(bot) && (!InAir(botAI->GetMaster()) || TargetClose(bot, botAI))))
                GetOff(bot);
            return;
        }
        if (TargetClose(bot, botAI))
        {
            Disown(bot);
            return;
        }

        Player* master = botAI->GetMaster();
        // On a taxi the core flags him as mounted; his bots wait where they are (BotFlights.cpp flies them along).
        if (master->IsInFlight())
        {
            SetChecked(bot, Air::Down);
            return;
        }

        if (bot->HasFeatherFallAura() && bot->GetPositionZ() - bot->GetMapHeight(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) <= PARACHUTE_HEIGHT)
            bot->RemoveAurasByType(SPELL_AURA_FEATHER_FALL);

        Mount const mount = MountOf(bot);
        bool const fixed = mount != Mount::Auto;
        Ride const ride = ReadRide(bot, botAI, master, mount);
        Step const first = ride.steps.front();
        SetChecked(bot, WantedAir(mount, ride.main, ride.bot, first, ride.can, InAir(master), master->IsOutdoors()));

        // While the master rides, a bot stays on its mount as on Auto.
        if (fixed && !MainRides(master) && Recovers(bot, ride.bot != BotRide::Foot))
        {
            if (ride.bot != BotRide::Foot && ride.bot != BotRide::Flying)
                TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            return;
        }

        if (first == Step::Keep || Rides(ride.bot, first) || (MountsOnItsOwn(botAI) && !(fixed && first == Step::GetOff)))
            return;
        // Land first: the glide brings a following bot down, onto the water too. One that does not follow drops.
        if (ride.bot == BotRide::Flying && !Follows(botAI) && fixed)
        {
            GetOff(bot);
            return;
        }
        if (ride.bot == BotRide::Flying && !(first == Step::GetOff && !Follows(botAI)))
            return;
        if (first == Step::GetOff)
        {
            GetOff(bot);
            return;
        }
        if (MayMount(bot, botAI, mount))
            TakeSteps(bot, botAI, master, ride);
    }

    // ---------------------------------------------------------------- strategy "tofu follow fly"

    Player* MasterHere(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = botAI->GetMaster();
        return master && master != bot && master->IsInWorld() && master->IsInMap(bot) ? master : nullptr;
    }

    bool CannotMove(Player* bot)
    {
        return !bot->IsAlive() || bot->IsInFlight() || bot->GetVehicle() || bot->HasUnitState(UNIT_STATE_LOST_CONTROL) || bot->IsRooted() || bot->isFrozen() || bot->IsPolymorphed();
    }

    // Where the table wants a following bot on a flyer that must glide there now; false when stock movement does (with a flying master, or on the ground already).
    bool Glides(Player* bot, PlayerbotAI* botAI, Air& air)
    {
        if (!TofuBots::MountPick::OnFlyer(bot) || !Owns(bot, botAI) || Fighting(bot, botAI) || !Follows(botAI))
            return false;
        RideState const state = StateOf(bot);
        if (!Within(state.checked, STATE_MS))
            return false;
        air = state.air;
        // A master on a taxi is not followed.
        if (botAI->GetMaster()->IsInFlight())
            return false;
        return air == Air::Over || air == Air::ToMain || (air == Air::Down && InAir(bot));
    }

    enum class FlightChange
    {
        None,
        TakeOff,
        Land,
    };

    // What the stock flight-flag step would change now, in the cases it misses for a bot riding beside its master: take off (on a flyer, master in the air, bot not), land (master on the ground, bot flying at ground level), or drop stale flags (flying with no flyer under it). The conditions match the step's own, so the action never runs without an effect.
    FlightChange NeededFlightChange(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = MasterHere(bot, botAI);
        if (!master || CannotMove(bot))
            return FlightChange::None;
        Air air = Air::Down;
        if (Glides(bot, botAI, air) && air != Air::Down)
            return FlightChange::None;

        bool const wantsFly = TofuBots::MountPick::OnFlyer(bot);
        bool const mainUp = InAir(master) && !Grounded(bot);
        if (wantsFly && mainUp && !InAir(bot))
            return FlightChange::TakeOff;
        if (!wantsFly && (InAir(bot) || bot->HasUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY)) && !bot->HasUnitMovementFlag(MOVEMENTFLAG_WATERWALKING))
            return FlightChange::Land;
        if (wantsFly && !mainUp && InAir(bot))
        {
            float const groundZ = bot->GetMapWaterOrGroundLevel(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
            if (bot->GetPositionZ() < groundZ + ON_GROUND_MARGIN)
                return FlightChange::Land;
        }
        return FlightChange::None;
    }

    class TofuFlyTrigger : public Trigger
    {
    public:
        TofuFlyTrigger(PlayerbotAI* botAI) : Trigger(botAI, FLY, RIDE_CHECK_MS) {}

        bool IsActive() override { return bot && NeededFlightChange(bot, botAI) != FlightChange::None; }
    };

    class TofuGlideTrigger : public Trigger
    {
    public:
        TofuGlideTrigger(PlayerbotAI* botAI) : Trigger(botAI, GLIDE, RIDE_CHECK_MS) {}

        bool IsActive() override
        {
            Air air = Air::Down;
            return bot && Glides(bot, botAI, air);
        }
    };

    // The bot's flat place beside its master: the distance from him and the angle from his facing of its formation slot; queue, melee, and far have no slot here and keep FollowDistance and the stock follow angle.
    class TofuFollowSlotAction : public MovementAction
    {
    public:
        TofuFollowSlotAction(PlayerbotAI* botAI, std::string const& name) : MovementAction(botAI, name) {}

    protected:
        void FollowSlot(Player* master, float& distance, float& angle)
        {
            distance = sPlayerbotAIConfig.FollowDistance;
            angle = GetFollowAngle();
            if (Formation* formation = AI_VALUE(Formation*, "formation"))
            {
                WorldLocation const slot = formation->GetLocation();
                if (!Formation::IsNullLocation(slot) && slot.GetMapId() == master->GetMapId())
                {
                    distance = std::max(0.0f, master->GetExactDist2d(slot.GetPositionX(), slot.GetPositionY()) - bot->GetCombatReach());
                    angle = master->GetRelativeAngle(slot.GetPositionX(), slot.GetPositionY());
                }
            }
        }
    };

    // Sets or clears the flight flags with the stock step, then, after a take-off, restarts the follow so the follow movement rebuilds its path in the air.
    class TofuFlyAction : public TofuFollowSlotAction
    {
    public:
        TofuFlyAction(PlayerbotAI* botAI) : TofuFollowSlotAction(botAI, FLY) {}

        bool isUseful() override { return NeededFlightChange(bot, botAI) != FlightChange::None; }

        bool Execute(Event /*event*/) override
        {
            FlightChange const change = NeededFlightChange(bot, botAI);
            if (change == FlightChange::None)
                return false;

            UpdateMovementState();
            if (InAir(bot) != (change == FlightChange::TakeOff))
                return false;

            Player* master = botAI->GetMaster();
            if (change == FlightChange::TakeOff && bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
            {
                float distance = 0.0f;
                float angle = 0.0f;
                FollowSlot(master, distance, angle);
                bot->GetMotionMaster()->MoveFollow(master, distance, angle);
            }

            if (settings.log)
                LOG_INFO("module", "TofuBotsAdjustments: {} {} with {}.", bot->GetName(), change == FlightChange::TakeOff ? "took off" : "landed", master->GetName());
            return true;
        }
    };

    // Moves the bot to its place in the air, or down to the ground, along its own straight spline.
    class TofuGlideAction : public TofuFollowSlotAction
    {
    public:
        TofuGlideAction(PlayerbotAI* botAI) : TofuFollowSlotAction(botAI, GLIDE) {}

        bool isUseful() override
        {
            Air air = Air::Down;
            return Glides(bot, botAI, air);
        }

        bool Execute(Event /*event*/) override
        {
            Air air = Air::Down;
            if (!Glides(bot, botAI, air) || CannotMove(bot) || bot->IsNonMeleeSpellCast(false))
                return false;
            Player* master = botAI->GetMaster();
            if (!InAir(bot))
                SetFlight(bot);

            // The core follow left over from before would pull the bot along the ground.
            MotionMaster* motion = bot->GetMotionMaster();
            if (motion->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
            {
                motion->Clear();
                motion->MoveIdle();
            }
            return air == Air::ToMain ? FlyToMain(master) : GlideToSlot(master, air == Air::Over ? OVER_HEIGHT : 0.0f);
        }

    private:
        // The ground or water surface at a spot near the master; false when it is far off his own height (over a cliff, under a bridge).
        static bool SurfaceAt(Player* master, float x, float y, float& surface)
        {
            LiquidData const& liquid = master->GetLiquidData();
            float const z = liquid.Status == LIQUID_MAP_NO_WATER ? master->GetPositionZ() : std::max(master->GetPositionZ(), liquid.Level);
            surface = master->GetMapWaterOrGroundLevel(x, y, z + OVER_HEIGHT);
            if (std::fabs(surface - z) <= 2.0f * OVER_HEIGHT)
                return true;
            surface = z;
            return false;
        }

        void Launch(Movement::PointsArray const& path, float speed)
        {
            Movement::MoveSplineInit init(bot);
            init.MovebyPath(path);
            init.SetFly();
            if (speed > 0.0f)
                init.SetVelocity(speed);
            init.Launch();
        }

        bool GlideToSlot(Player* master, float height)
        {
            float distance = 0.0f;
            float angle = 0.0f;
            FollowSlot(master, distance, angle);
            float const facing = master->GetOrientation() + angle;
            float x = master->GetPositionX() + distance * std::cos(facing);
            float y = master->GetPositionY() + distance * std::sin(facing);
            float surface = 0.0f;
            bool const found = SurfaceAt(master, x, y, surface);
            if (height <= 0.0f)
            {
                if (!master->IsOutdoors() || (InAir(master) && Grounded(bot)))
                {
                    // Down where the bot is: a straight way to a master under a roof would go through it, and one in the air has no ground near him.
                    x = bot->GetPositionX();
                    y = bot->GetPositionY();
                    surface = bot->GetMapWaterOrGroundLevel(x, y, bot->GetPositionZ());
                    // The core looks for ground only 50 yards down.
                    if (surface <= INVALID_HEIGHT)
                        surface = bot->GetPositionZ() - 40.0f;
                }
                else if (!found)
                {
                    // No ground at its place: land where he stands.
                    x = master->GetPositionX();
                    y = master->GetPositionY();
                    SurfaceAt(master, x, y, surface);
                }
            }
            G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
            // Down: a little above the surface, inside the margin at which the landing step sees it as on the ground.
            G3D::Vector3 const to(x, y, surface + (height > 0.0f ? height : ON_GROUND_MARGIN / 4.0f));
            float const length = (to - from).length();
            if (length <= (height > 0.0f ? GLIDE_TOLERANCE : ON_GROUND_MARGIN / 4.0f))
                return false;
            Launch({ from, to }, std::clamp(length / GLIDE_SECONDS, GLIDE_MIN_SPEED, std::max(GLIDE_MIN_SPEED, bot->GetSpeed(MOVE_FLIGHT))));
            return true;
        }

        bool FlyToMain(Player* master)
        {
            {
                std::lock_guard<std::mutex> guard(stateLock);
                RideState& state = states[bot->GetGUID()];
                if (state.hasAnchor && !bot->movespline->Finalized() && master->GetExactDist2d(state.anchorX, state.anchorY) <= REPATH)
                    return false;
                state.hasAnchor = true;
                state.anchorX = master->GetPositionX();
                state.anchorY = master->GetPositionY();
            }
            float const angle = master->GetAngle(bot);
            float const x = master->GetPositionX() + ARRIVE * std::cos(angle);
            float const y = master->GetPositionY() + ARRIVE * std::sin(angle);
            float z = 0.0f;
            SurfaceAt(master, x, y, z);
            z += ON_GROUND_MARGIN;
            Movement::PointsArray path = { G3D::Vector3(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) };
            if (bot->GetExactDist2d(x, y) > CLIMB_FROM)
                path.push_back(G3D::Vector3((bot->GetPositionX() + x) / 2.0f, (bot->GetPositionY() + y) / 2.0f, std::max(bot->GetPositionZ(), z + CLIMB)));
            path.push_back(G3D::Vector3(x, y, z));
            Launch(path, 0.0f);
            return true;
        }
    };

    bool IsFormChange(std::string const& name)
    {
        return name == "caster form" || name == "cat form" || name == "bear form" || name == "dire bear form" || name == "moonkin form" || name == "tree form" || name == "travel form" || name == "aquatic form" || name == "flight form" || name == "swift flight form" || name == "ghost wolf";
    }

    class TofuFlyMultiplier : public Multiplier
    {
    public:
        TofuFlyMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, FLY) {}

        float GetValue(Action* action) override
        {
            // Cheap tests first: this runs for every action of every bot.
            if (!action || !bot || !botAI->GetMaster())
                return 1.0f;
            std::string const name = action->getName();
            if (name == "follow")
            {
                Air air = Air::Down;
                return Glides(bot, botAI, air) ? 0.0f : 1.0f;
            }
            bool const formChange = IsFormChange(name);
            bool const spell = formChange || dynamic_cast<CastSpellAction*>(action);
            if (spell && !formChange && GetsOffFor(action))
                return 1.0f;
            if (name != "check mount state" && !(spell && (InTravelForm(bot) || InFlightForm(bot))))
                return 1.0f;
            return Owns(bot, botAI) && !Fighting(bot, botAI) && Within(StateOf(bot).checked, STATE_MS) ? 0.0f : 1.0f;
        }

    private:
        // With a fixed setting and a master who walks: a heal, a cure, or an ordered rebuff takes the bot off its mount or form, and any spell it can cast then keeps it off. It does not get off only to refresh buffs. True when it is off for this spell.
        bool GetsOffFor(Action* action)
        {
            if (MountOf(bot) == Mount::Auto || Fighting(bot, botAI) || !Owns(bot, botAI) || MainRides(botAI->GetMaster()))
                return false;
            RideState const state = StateOf(bot);
            if (BotRideOf(bot) == BotRide::Foot)
            {
                if (Within(state.heldAt, state.heldFor) && action->isPossible())
                    TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
                return false;
            }
            if (InAir(bot) || Within(state.castOffFailedAt, CAST_OFF_WAIT_MS))
                return false;
            if (!botAI->forceRebuff.IsPending() && !dynamic_cast<CastHealingSpellAction*>(action) && !dynamic_cast<CastCureSpellAction*>(action) && !dynamic_cast<CurePartyMemberAction*>(action))
                return false;
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            if (action->isPossible())
                return true;
            std::lock_guard<std::mutex> guard(stateLock);
            states[bot->GetGUID()].castOffFailedAt = Now();
            return false;
        }
    };

    // "set mount <auto|ground|flying|form|foot>" from the bot's master.
    class TofuSetMountAction : public Action
    {
    public:
        TofuSetMountAction(PlayerbotAI* botAI) : Action(botAI, ACT_MOUNT) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!master || event.getOwner() != master || !TofuBots::IsClientPlayer(master) || !TofuBots::IsOwnBot(bot))
                return false;
            std::string const word = TofuBots::Model::Tidy(event.getParam());
            std::optional<Mount> const mount = TofuBots::Model::MountNamed(word);
            if (!mount)
            {
                botAI->TellMaster("Use set mount auto, ground, flying, form, or foot.");
                return false;
            }
            uint32 const guid = bot->GetGUID().GetCounter();
            if (*mount == Mount::Auto)
                TofuBots::Toggles::Set(guid, MOUNT_TOGGLE, false);
            else
                TofuBots::Toggles::SetValue(guid, MOUNT_TOGGLE, word);
            {
                // At once, not after a wait left from before.
                std::lock_guard<std::mutex> guard(stateLock);
                RideState& state = states[bot->GetGUID()];
                state.heldAt = state.failedAt = 0;
            }
            TofuBotReport::Say(bot, "Mount set to " + Title(*mount), Lacks(*mount));
            return true;
        }

    private:
        static std::string Title(Mount mount)
        {
            switch (mount)
            {
                case Mount::Ground: return "Ground";
                case Mount::Flying: return "Flying";
                case Mount::Form: return "Form";
                case Mount::Foot: return "Foot";
                default: return "Auto";
            }
        }

        // Why the bot will take something else.
        std::string Lacks(Mount mount)
        {
            TofuBots::MountPick::Speeds const owned = TofuBots::MountPick::OwnedSpeeds(bot);
            if (mount == Mount::Ground && !owned.ground)
                return "has no ground mount";
            if (mount == Mount::Flying && !owned.flight)
                return "has no flying mount";
            if (mount == Mount::Form && !bot->HasSpell(SPELL_TRAVEL_FORM) && !bot->HasSpell(SPELL_GHOST_WOLF))
                return "has no travel form, goes on foot";
            return "";
        }

        static constexpr uint32 SPELL_TRAVEL_FORM = 783;
        static constexpr uint32 SPELL_GHOST_WOLF = 2645;
    };

    class TofuFlyStrategy : public Strategy
    {
    public:
        TofuFlyStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return FLY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // It changes only movement flags (and restarts the follow after a take-off), so it never keeps another action from its turn for long.
            triggers.push_back(new TriggerNode(FLY, { NextAction(FLY, ACTION_MOVE + 6.0f) }));
            // In place of stock follow, a default action at 1.
            triggers.push_back(new TriggerNode(GLIDE, { NextAction(GLIDE, 1.2f) }));
            triggers.push_back(new TriggerNode(CMD_MOUNT, { NextAction(ACT_MOUNT, ACTION_PASSTHROUGH) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuFlyMultiplier(botAI));
        }
    };

    class FlyStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        FlyStrategyContext()
        {
            creators[FLY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuFlyStrategy(botAI); };
        }
    };

    class FlyTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        FlyTriggerContext()
        {
            creators[FLY] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFlyTrigger(botAI); };
            creators[GLIDE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuGlideTrigger(botAI); };
            creators[CMD_MOUNT] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_MOUNT); };
        }
    };

    class FlyActionContext : public NamedObjectContext<Action>
    {
    public:
        FlyActionContext()
        {
            creators[FLY] = [](PlayerbotAI* botAI) -> Action* { return new TofuFlyAction(botAI); };
            creators[GLIDE] = [](PlayerbotAI* botAI) -> Action* { return new TofuGlideAction(botAI); };
            creators[ACT_MOUNT] = [](PlayerbotAI* botAI) -> Action* { return new TofuSetMountAction(botAI); };
        }
    };

    template <class... Ctx>
    void RegisterIn()
    {
        (Ctx::sharedStrategyContexts.Add(new FlyStrategyContext()), ...);
        (Ctx::sharedTriggerContexts.Add(new FlyTriggerContext()), ...);
        (Ctx::sharedActionContexts.Add(new FlyActionContext()), ...);
    }

    bool flightRegistered = false;

    void AppendTo(std::string& list)
    {
        if (("," + list + ",").find("," + FLY_ENTRY + ",") != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += FLY_ENTRY;
    }
}

namespace TofuBots::Riding
{
    bool Swims(Player const* player)
    {
        LiquidData const& liquid = player->GetLiquidData();
        return (liquid.Status & MAP_LIQUID_STATUS_SWIMMING) && liquid.Level - player->GetPositionZ() > player->GetCollisionHeight() * 0.75f;
    }

    MainRide MainRideOf(Player* master)
    {
        // Any flight speed aura: a scaling or retail mount has it on a second aura, not on the mount spell.
        if (master->IsMounted())
        {
            if (!master->HasIncreaseMountedFlightSpeedAura())
                return MainRide::Ground;
            return InAir(master) ? MainRide::Flying : MainRide::FlyerGrounded;
        }
        if (InFlightForm(master))
            return MainRide::Flying;
        if (InTravelForm(master))
            return MainRide::Form;
        return master->GetShapeshiftForm() == FORM_AQUA || (!master->GetVehicle() && Swims(master)) ? MainRide::Water : MainRide::Foot;
    }

    bool MainRides(Player* master)
    {
        MainRide const main = MainRideOf(master);
        return main != MainRide::Foot && main != MainRide::Water;
    }

    bool Owns(Player* bot, PlayerbotAI* botAI)
    {
        if (!settings.enable || bot->InBattleground() || bot->InArena() || IsSelfBot(bot))
            return false;
        Player* master = MasterHere(bot, botAI);
        if (!master || !bot->GetGroup() || bot->GetGroup() != master->GetGroup())
            return false;
        return IsRealPlayer(master) || (bot->getClass() == CLASS_DRUID && TofuBots::DruidForms::CatchUpDistance() > 0.0f);
    }

    Model::Mount MountOf(Player* bot)
    {
        std::string const value = TofuBots::Toggles::GetValue(bot->GetGUID().GetCounter(), MOUNT_TOGGLE);
        if (value.empty() || TofuBots::Tools::Working(bot))
            return Mount::Auto;
        return TofuBots::Model::MountNamed(value).value_or(Mount::Auto);
    }

    bool WantedMounts(Player* bot, PlayerbotAI* botAI, std::vector<uint32>& spells)
    {
        spells.clear();
        if (!Owns(bot, botAI))
            return false;
        Mount const mount = MountOf(bot);
        if (mount == Mount::Auto && !MainRides(botAI->GetMaster()))
            return false;
        if (botAI->GetMaster()->IsInFlight())
            return true;
        Ride const ride = ReadRide(bot, botAI, botAI->GetMaster(), mount);
        // In the air it lands first.
        if (ride.steps.front() == Step::Keep || Rides(ride.bot, ride.steps.front()) || ride.bot == BotRide::Flying)
            return true;
        for (Step const step : ride.steps)
            if (uint32 const spell = ride.SpellOf(step))
                spells.push_back(spell);
        return true;
    }

    bool MayTry(Player* bot)
    {
        RideState const state = StateOf(bot);
        return !Within(state.heldAt, state.heldFor) && !Within(state.failedAt, state.failedFor);
    }

    uint32 Take(Player* bot, PlayerbotAI* botAI, std::vector<uint32> const& spells, SpellCastResult* result)
    {
        uint32 const before = RiddenSpell(bot);
        bool const swam = Swims(bot);
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        if (bot->GetShapeshiftForm() != FORM_NONE)
            botAI->RemoveShapeshift();
        // Stock RemoveShapeshift leaves Tree of Life on, and a mount cast fails in it (SPELL_FAILED_NOT_SHAPESHIFT).
        if (bot->GetShapeshiftForm() == FORM_TREE)
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);

        for (uint32 const spell : spells)
        {
            SpellCastResult const cast = CastMount(bot, spell);
            if (result)
                *result = cast;
            if (cast != SPELL_CAST_OK)
                continue;
            // Without the flags the core takes a mount off a unit in water.
            if (swam && TofuBots::MountPick::OnFlyer(bot))
                SetFlight(bot);
            if (spell != spells.front())
                WaitAfterFailure(bot, SECOND_BEST_WAIT_MS);
            return spell;
        }

        if (before)
            CastMount(bot, before);
        WaitAfterFailure(bot, FAIL_WAIT_MS);
        return 0;
    }

    void GetOff(Player* bot)
    {
        bool const mounted = bot->IsMounted();
        bool const form = InTravelForm(bot) || InFlightForm(bot);
        bool const flying = InAir(bot) || bot->HasUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
        LiquidData const liquid = bot->GetLiquidData();
        // Playerbots answers the end of a mount with a fall to the ground (CheckMountStateAction::CompleteDismount), the lake bed included; a form ends without one.
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        if (form)
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        if (!mounted && !flying)
            return;
        // Above water, a bridge or a pier counts as ground.
        bool const water = liquid.Status != LIQUID_MAP_NO_WATER && bot->GetMapWaterOrGroundLevel(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) <= liquid.Level + 0.1f;
        if (!water)
        {
            if (flying && !mounted)
                CheckMountStateAction::CompleteDismount(bot);
        }
        else
        {
            bot->StopMoving();
            bot->GetMotionMaster()->Clear();
            bot->GetMotionMaster()->MoveIdle();
            if (bot->GetPositionZ() > liquid.Level + ON_GROUND_MARGIN)
            {
                Movement::MoveSplineInit init(bot);
                init.MovebyPath({ G3D::Vector3(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()), G3D::Vector3(bot->GetPositionX(), bot->GetPositionY(), liquid.Level) });
                init.SetFall();
                init.Launch();
            }
        }
        if (flying)
            ClearFlight(bot);
    }

    void GetOffFor(Player* bot, uint32 ms)
    {
        GetOff(bot);
        std::lock_guard<std::mutex> guard(stateLock);
        RideState& state = states[bot->GetGUID()];
        state.heldAt = Now();
        state.heldFor = ms;
    }

    void RegisterFlight()
    {
        // World thread only (the first world tick of riding or dailies), before any bot logs in.
        if (flightRegistered)
            return;
        flightRegistered = true;
        RegisterIn<WarriorAiObjectContext, PaladinAiObjectContext, DruidAiObjectContext, DKAiObjectContext, HunterAiObjectContext, MageAiObjectContext, PriestAiObjectContext, RogueAiObjectContext, ShamanAiObjectContext, WarlockAiObjectContext>();
    }

    void AppendFlight()
    {
        if (!flightRegistered)
            return;
        AppendTo(sPlayerbotAIConfig.CombatStrategies);
        AppendTo(sPlayerbotAIConfig.NonCombatStrategies);
        AppendTo(sPlayerbotAIConfig.RandomBotCombatStrategies);
        AppendTo(sPlayerbotAIConfig.RandomBotNonCombatStrategies);
    }
}

class TofuBotsRidingWorldScript : public WorldScript
{
public:
    TofuBotsRidingWorldScript() : WorldScript("TofuBotsRidingWorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
        LOG_INFO("server.loading", "TofuBotsAdjustments: riding {} (check every {} ms, log {}).", settings.enable ? "enabled" : "disabled", RIDE_CHECK_MS, settings.log ? 1 : 0);
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!checked)
        {
            checked = true;
            on = settings.enable;
            if (on)
            {
                TofuBots::Riding::RegisterFlight();
                TofuAutonomousAlt::SetGroundedCheck(Grounded);
            }
        }
        if (on)
            TofuBots::Riding::AppendFlight();
    }

private:
    bool checked = false;
    bool on = false;
};

class TofuBotsRidingPlayerScript : public PlayerScript
{
public:
    TofuBotsRidingPlayerScript() : PlayerScript("TofuBotsRidingPlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerUpdate(Player* player, uint32 diff) override
    {
        // Cheap tests first: this runs for every player and bot each tick. The check falls due when the clock, shifted per bot, passes a multiple of RIDE_CHECK_MS.
        if (!settings.enable || !player || !player->GetGroup() || !player->IsInWorld())
            return;
        uint32 const clock = getMSTime() + player->GetGUID().GetCounter() * 37;
        if (clock / RIDE_CHECK_MS == (clock - diff) / RIDE_CHECK_MS)
            return;
        Tick(player);
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(stateLock);
        states.erase(player->GetGUID());
    }
};

void AddSC_tofubots_riding()
{
    new TofuBotsRidingWorldScript();
    new TofuBotsRidingPlayerScript();
}
