/*
 * mod-tofubots-adjustments (Tofu Worldview): choosing and casting a bot's mount (BotMountPick.h).
 */

#include "BotMountPick.h"

#include "BattlefieldMgr.h"
#include "DBCStores.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotSpellRepository.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

#include <algorithm>
#include <iterator>

namespace
{
    // The Random Mount spells (mod-tofu-random-mount); the mount they summon applies its own aura.
    constexpr uint32 SPELL_RANDOM_MOUNT = 900010;
    constexpr uint32 SPELL_RANDOM_GROUND_MOUNT = 900011;
    // Base spells of scaling mounts that become flyers where the rider may fly (spell_gen_mount registrations; table copied from mod-tofu-random-mount): Magic Broom, Headless Horseman's Mount, Winged Steed of the Ebon Blade, Big Love Rocket, Invincible, Blazing Hippogryph, Celestial Steed, X-53 Touring Rocket. Their base spells have the mount aura but no speed aura; the script casts the variant for the rider's skill.
    constexpr uint32 SCALING_FLYER_BASES[] = { 47977, 48025, 54729, 71342, 72286, 74856, 75614, 75973 };
    // Of those, the ones with no ground variant.
    constexpr uint32 SCALING_FLYING_ONLY_BASES[] = { 54729, 74856, 75973 };
    // mod-retail-pets' script on retail flyers (its own Whoofle, Dark Phoenix, and shop mounts, and mod-retail-collection's 693 flyers): the summon spell is a +100% ground mount, and while it is up the script gives the rider server-only flight aura 90230 (+150%, riding 225) or 90231 (+280%, riding 300) where a stock flyer could be summoned, so the spell itself carries no flight-speed effect.
    constexpr char const* RETAIL_FLYER_SCRIPT = "spell_retail_pets_flyer";
    constexpr uint32 RIDING_EXPERT = 225;
    constexpr uint32 RIDING_ARTISAN = 300;
    constexpr uint32 RIDING_JOURNEYMAN = 150;
    // Druid forms used as mounts (Spell.dbc read 2026-12-07): Flight Form and Swift Flight Form carry the Fly aura (201) and get their speed from passive spells 33948 (+150%) and 40121 (+280%, aura 206); Travel Form 783 gives +40% run speed (passive 5419).
    constexpr uint32 SPELL_TRAVEL_FORM = 783;
    constexpr uint32 SPELL_FLIGHT_FORM = 33943;
    constexpr uint32 SPELL_SWIFT_FLIGHT_FORM = 40120;
    constexpr int32 TRAVEL_FORM_SPEED = 40;
    constexpr int32 FLIGHT_FORM_SPEED = 150;
    constexpr int32 SWIFT_FLIGHT_FORM_SPEED = 280;
    constexpr TriggerCastFlags MOUNT_CAST_FLAGS = TriggerCastFlags(TRIGGERED_CAST_DIRECTLY | TRIGGERED_IGNORE_GCD);

    template <size_t N>
    bool InList(uint32 const (&list)[N], uint32 id)
    {
        return std::find(std::begin(list), std::end(list), id) != std::end(list);
    }

    // Percent speed bonus of one aura type on a spell (BasePoints 59, 99, 149, 279, 309 in the DBC, so 60 to 310 here); 0 when absent.
    int32 AuraSpeed(SpellInfo const* info, AuraType type)
    {
        int32 speed = 0;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA && info->Effects[i].ApplyAuraName == type)
                speed = std::max(speed, info->Effects[i].BasePoints + 1);
        return speed;
    }

    // Whether spell_script_names gives this spell the retail flyer script.
    bool IsRetailFlyer(uint32 spellId)
    {
        SpellScriptsBounds const bounds = sObjectMgr->GetSpellScriptsBounds(spellId);
        for (auto itr = bounds.first; itr != bounds.second; ++itr)
            if (sObjectMgr->GetScriptName(itr->second) == RETAIL_FLYER_SCRIPT)
                return true;
        return false;
    }

    void Consider(TofuBots::MountPick::MountChoice& best, uint32 spellId, int32 speed, bool isFlyer, bool isForm = false)
    {
        // Faster wins, and a mount considered first (forms come last) keeps a tie.
        if (speed > best.speed)
        {
            best.spellId = spellId;
            best.speed = speed;
            best.isFlyer = isFlyer;
            best.isForm = isForm;
        }
    }

    // For the ground: a real ground mount beats any flyer walking, whatever their speeds (Chris, 2026-12-21: bots match the master's mount type); between two of a kind the faster wins.
    void ConsiderGround(TofuBots::MountPick::MountChoice& best, uint32 spellId, int32 speed, bool isFlyer)
    {
        if (best.spellId && best.isFlyer != isFlyer)
        {
            if (isFlyer)
                return;
            best = {};
        }
        Consider(best, spellId, speed, isFlyer);
    }

    // A form the druid knows and may take here (the spell's own area rules, which include the outdoor and flying-area checks).
    bool FormUsable(Player* bot, uint32 spellId, SpellInfo const*& info)
    {
        info = nullptr;
        if (!bot->HasActiveSpell(spellId))
            return false;
        info = sSpellMgr->GetSpellInfo(spellId);
        return info && info->CheckLocation(bot->GetMapId(), bot->GetZoneId(), bot->GetAreaId(), bot) == SPELL_CAST_OK;
    }
}

namespace TofuBots::MountPick
{
    bool IsMountForm(uint32 spellId)
    {
        return spellId == SPELL_TRAVEL_FORM || spellId == SPELL_FLIGHT_FORM || spellId == SPELL_SWIFT_FLIGHT_FORM;
    }

    bool OnFlyer(Player* bot)
    {
        return bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura();
    }

    // The same rules as SpellInfo::CheckLocation for flying-only mounts plus Spell::CheckCast's flying checks.
    bool CanFlyHere(Player* bot, SpellInfo const* info)
    {
        if (bot->IsInWater())
            return false;

        AreaTableEntry const* area = sAreaTableStore.LookupEntry(bot->GetAreaId());
        if (!area)
            area = sAreaTableStore.LookupEntry(bot->GetZoneId());
        if (!area || !area->IsFlyable() || (area->flags & AREA_FLAG_NO_FLY_ZONE))
            return false;

        if (Battlefield* bf = sBattlefieldMgr->GetBattlefieldToZoneId(bot->GetZoneId()))
            if (!bf->CanFlyIn())
                return false;

        return bot->canFlyInZone(bot->GetMapId(), bot->GetZoneId(), info);
    }

    void ChooseMounts(Player* bot, MountChoice& flyer, MountChoice& ground)
    {
        uint32 const ridingSkill = bot->GetPureSkillValue(SKILL_RIDING);
        uint32 const mapId = bot->GetMapId();
        uint32 const zoneId = bot->GetZoneId();
        uint32 const areaId = bot->GetAreaId();

        for (auto const& [spellId, playerSpell] : bot->GetSpellMap())
        {
            if (!playerSpell || playerSpell->State == PLAYERSPELL_REMOVED || !playerSpell->Active)
                continue;
            if (spellId == SPELL_RANDOM_MOUNT || spellId == SPELL_RANDOM_GROUND_MOUNT)
                continue;

            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info || info->IsPassive() || !info->HasAura(SPELL_AURA_MOUNTED))
                continue;

            // The core casts a known mount without checking Riding (as in CheckMountStateAction).
            if (PlayerbotSpellRepository::Instance().GetRequiredRidingSkill(info) > ridingSkill)
                continue;

            // Area rules of the spell, including where flying-only mounts may be summoned (the same check the cast makes).
            if (info->CheckLocation(mapId, zoneId, areaId, bot) != SPELL_CAST_OK)
                continue;

            if (InList(SCALING_FLYER_BASES, spellId))
            {
                // Where the rider may fly, its script gives the flying variant, so it is no ground mount there.
                bool const flies = ridingSkill >= RIDING_EXPERT && CanFlyHere(bot, info);
                if (flies)
                    Consider(flyer, spellId, ridingSkill >= RIDING_ARTISAN ? 280 : 150, true);
                if (!InList(SCALING_FLYING_ONLY_BASES, spellId))
                    ConsiderGround(ground, spellId, ridingSkill >= RIDING_JOURNEYMAN ? 100 : 60, flies);
                continue;
            }

            int32 const groundSpeed = AuraSpeed(info, SPELL_AURA_MOD_INCREASE_MOUNTED_SPEED);

            // A retail flyer flies with riding 225 or more (rank as its flight aura: 280 at 300, else 150) and walks at its ground speed.
            if (IsRetailFlyer(spellId))
            {
                if (ridingSkill >= RIDING_EXPERT && CanFlyHere(bot, info))
                    Consider(flyer, spellId, ridingSkill >= RIDING_ARTISAN ? 280 : 150, true);
                ConsiderGround(ground, spellId, groundSpeed, true);
                continue;
            }

            int32 const flightSpeed = AuraSpeed(info, SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED);
            if (flightSpeed > 0)
            {
                if (CanFlyHere(bot, info))
                    Consider(flyer, spellId, flightSpeed, true);
                ConsiderGround(ground, spellId, groundSpeed, true);
            }
            else
                ConsiderGround(ground, spellId, groundSpeed, false);
        }

        // Druid forms (Chris, 2026-12-20): to fly, the fastest flight form the druid may take here comes before every flying mount (Cold Weather Flying in Northrend and the old-world permission apply as for flying mounts); on the ground the order is a ground mount, then a flying mount on the ground, then Travel Form (flight forms give no ground speed, so they are never a ground choice).
        if (bot->getClass() != CLASS_DRUID)
            return;
        if (uint32 const form = BestFlightForm(bot))
        {
            flyer.spellId = form;
            flyer.speed = form == SPELL_SWIFT_FLIGHT_FORM ? SWIFT_FLIGHT_FORM_SPEED : FLIGHT_FORM_SPEED;
            flyer.isFlyer = true;
            flyer.isForm = true;
        }
        SpellInfo const* info = nullptr;
        if (!ground.spellId && FormUsable(bot, SPELL_TRAVEL_FORM, info))
            Consider(ground, SPELL_TRAVEL_FORM, TRAVEL_FORM_SPEED, false, true);
    }

    uint32 BestFlightForm(Player* bot)
    {
        if (!bot || bot->getClass() != CLASS_DRUID)
            return 0;
        SpellInfo const* info = nullptr;
        if (FormUsable(bot, SPELL_SWIFT_FLIGHT_FORM, info) && CanFlyHere(bot, info))
            return SPELL_SWIFT_FLIGHT_FORM;
        if (FormUsable(bot, SPELL_FLIGHT_FORM, info) && CanFlyHere(bot, info))
            return SPELL_FLIGHT_FORM;
        return 0;
    }

    uint32 FormSpellOf(Player* bot)
    {
        switch (bot->GetShapeshiftForm())
        {
            case FORM_TRAVEL:
                return SPELL_TRAVEL_FORM;
            case FORM_FLIGHT:
                return SPELL_FLIGHT_FORM;
            case FORM_FLIGHT_EPIC:
                return SPELL_SWIFT_FLIGHT_FORM;
            default:
                return 0;
        }
    }

    MasterRide MasterRideOf(Player* master)
    {
        // Any flight speed aura: a scaling mount puts it on the variant, not on the base spell's mount aura.
        if (master->IsMounted())
            return master->HasIncreaseMountedFlightSpeedAura() ? MasterRide::Flying : MasterRide::Ground;
        switch (master->GetShapeshiftForm())
        {
            case FORM_TRAVEL:
                return MasterRide::Ground;
            case FORM_FLIGHT:
            case FORM_FLIGHT_EPIC:
                return MasterRide::Flying;
            case FORM_AQUA:
                return MasterRide::Water;
            default:
                return MasterRide::None;
        }
    }

    void SetFlying(Player* bot)
    {
        bot->SetSwim(false);
        bot->RemoveUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
        bot->AddUnitMovementFlag(MOVEMENTFLAG_CAN_FLY);
        bot->AddUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
        bot->AddUnitMovementFlag(MOVEMENTFLAG_FLYING);
        bot->SendMovementFlagUpdate();
    }

    SpellCastResult CastMount(Player* bot, uint32 spellId)
    {
        bot->StopMoving();
        return bot->CastSpell(bot, spellId, MOUNT_CAST_FLAGS);
    }

    std::string SpellName(uint32 spellId)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        return info && info->SpellName[0] ? info->SpellName[0] : "?";
    }
}
