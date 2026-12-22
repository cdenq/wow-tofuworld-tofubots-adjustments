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
    constexpr uint32 SPELL_GHOST_WOLF = 2645; // shaman, +40% run speed, outdoors only (Spell.dbc read 2026-12-21)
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

    void Consider(TofuBots::MountPick::MountChoice& best, uint32 spellId, int32 speed)
    {
        // Faster wins, and a mount considered first keeps a tie.
        if (speed > best.speed)
        {
            best.spellId = spellId;
            best.speed = speed;
        }
    }

    // A form the bot knows, can pay for, and may take here (the spell's own area rules, which include the outdoor and flying-area checks).
    bool FormUsable(Player* bot, uint32 spellId, SpellInfo const*& info)
    {
        info = nullptr;
        if (!bot->HasActiveSpell(spellId))
            return false;
        info = sSpellMgr->GetSpellInfo(spellId);
        if (!info)
            return false;
        // The cast below still takes its mana (a form the bot is in costs nothing more).
        if (!bot->HasAura(spellId) && int32(bot->GetPower(POWER_MANA)) < info->CalcPowerCost(bot, info->GetSchoolMask()))
            return false;
        return info->CheckLocation(bot->GetMapId(), bot->GetZoneId(), bot->GetAreaId(), bot) == SPELL_CAST_OK;
    }
}

namespace TofuBots::MountPick
{
    bool OnFlyer(Player* bot)
    {
        return bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura();
    }

    // The same rules as SpellInfo::CheckLocation for flying-only mounts plus Spell::CheckCast's flying checks.
    bool CanFlyHere(Player* bot, SpellInfo const* info)
    {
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

    Mounts ChooseMounts(Player* bot)
    {
        Mounts mounts;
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
                if (ridingSkill >= RIDING_EXPERT && CanFlyHere(bot, info))
                    Consider(mounts.flyer, spellId, ridingSkill >= RIDING_ARTISAN ? 280 : 150);
                else if (!InList(SCALING_FLYING_ONLY_BASES, spellId))
                    Consider(mounts.ground, spellId, ridingSkill >= RIDING_JOURNEYMAN ? 100 : 60);
                continue;
            }

            int32 const groundSpeed = AuraSpeed(info, SPELL_AURA_MOD_INCREASE_MOUNTED_SPEED);

            // A retail flyer flies with riding 225 or more (rank as its flight aura: 280 at 300, else 150) and walks at its ground speed.
            bool const retailFlyer = IsRetailFlyer(spellId);
            int32 const flightSpeed = retailFlyer ? (ridingSkill >= RIDING_ARTISAN ? 280 : 150) : AuraSpeed(info, SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED);
            if (flightSpeed > 0)
            {
                if ((!retailFlyer || ridingSkill >= RIDING_EXPERT) && CanFlyHere(bot, info))
                    Consider(mounts.flyer, spellId, flightSpeed);
                Consider(mounts.walker, spellId, groundSpeed);
            }
            else
                Consider(mounts.ground, spellId, groundSpeed);
        }

        // A druid's fastest flight form comes before every flying mount (Chris, 2026-12-20).
        if (uint32 const form = BestFlightForm(bot))
            mounts.flyer = { form, form == SPELL_SWIFT_FLIGHT_FORM ? SWIFT_FLIGHT_FORM_SPEED : FLIGHT_FORM_SPEED };
        return mounts;
    }

    Speeds SpeedsOf(uint32 spellId, uint32 ridingSkill)
    {
        Speeds speeds;
        if (spellId == SPELL_RANDOM_MOUNT || spellId == SPELL_RANDOM_GROUND_MOUNT)
            return speeds;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || info->IsPassive() || !info->HasAura(SPELL_AURA_MOUNTED))
            return speeds;
        if (PlayerbotSpellRepository::Instance().GetRequiredRidingSkill(info) > ridingSkill)
            return speeds;

        int32 const flightBySkill = ridingSkill >= RIDING_ARTISAN ? 280 : (ridingSkill >= RIDING_EXPERT ? 150 : 0);
        if (InList(SCALING_FLYER_BASES, spellId))
        {
            speeds.flight = flightBySkill;
            if (!InList(SCALING_FLYING_ONLY_BASES, spellId))
                speeds.ground = ridingSkill >= RIDING_JOURNEYMAN ? 100 : 60;
            return speeds;
        }
        if (IsRetailFlyer(spellId))
        {
            speeds.flight = flightBySkill;
            return speeds;
        }
        speeds.flight = AuraSpeed(info, SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED);
        if (speeds.flight <= 0)
            speeds.ground = AuraSpeed(info, SPELL_AURA_MOD_INCREASE_MOUNTED_SPEED);
        return speeds;
    }

    Speeds OwnedSpeeds(Player* bot)
    {
        Speeds best;
        uint32 const ridingSkill = bot->GetPureSkillValue(SKILL_RIDING);
        for (auto const& [spellId, playerSpell] : bot->GetSpellMap())
        {
            if (!playerSpell || playerSpell->State == PLAYERSPELL_REMOVED || !playerSpell->Active)
                continue;
            Speeds const speeds = SpeedsOf(spellId, ridingSkill);
            best.ground = std::max(best.ground, speeds.ground);
            best.flight = std::max(best.flight, speeds.flight);
        }
        if (bot->HasActiveSpell(SPELL_SWIFT_FLIGHT_FORM))
            best.flight = std::max(best.flight, SWIFT_FLIGHT_FORM_SPEED);
        else if (bot->HasActiveSpell(SPELL_FLIGHT_FORM))
            best.flight = std::max(best.flight, FLIGHT_FORM_SPEED);
        return best;
    }

    uint32 TravelFormOf(Player* bot)
    {
        SpellInfo const* info = nullptr;
        if (bot->getClass() == CLASS_DRUID && FormUsable(bot, SPELL_TRAVEL_FORM, info))
            return SPELL_TRAVEL_FORM;
        if (bot->getClass() == CLASS_SHAMAN && FormUsable(bot, SPELL_GHOST_WOLF, info))
            return SPELL_GHOST_WOLF;
        return 0;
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
