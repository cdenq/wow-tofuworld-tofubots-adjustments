/*
 * mod-tofubots-adjustments, bot mount (Tofu Worldview): a player's bots mount with him, on a flyer when he flies.
 *
 * Stock mod-playerbots mounts a bot from its own AI tick (CheckMountStateAction): it reads the master's mount type from the first SPELL_AURA_MOUNTED aura's effects 1 and 2, so the base spell of a scaling mount (Invincible, Celestial Steed, Winged Steed of the Ebon Blade, which carry the mount aura but no flight speed) reads as a ground mount and bots take horses; it never swaps a ground mount for a flyer, and it has no ground fallback when the master flies.
 *
 * Here, while a real player is mounted, his own bots in his group (same map, within TofuBotsAdjustments.Mount.Range yards) are checked once a second, and at once on the tick after his mount aura is applied:
 *   - an unmounted bot mounts its fastest usable flyer when he flies (any SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED aura on him), else its fastest ground mount;
 *   - a bot on a ground mount while he flies swaps to its fastest usable flyer, if it has one that works where it stands.
 * Mounts are cast instantly (TRIGGERED_CAST_DIRECTLY | TRIGGERED_IGNORE_GCD), so the bot's follow movement cannot interrupt them; the cast's own location, combat, and flying checks still run. Dismounting stays with stock playerbots.
 *
 * Runs on the master's map thread (PlayerScript::OnPlayerUpdate and UnitScript::OnAuraApply); only bots on the master's map are touched.
 */

#include "BattlefieldMgr.h"
#include "Config.h"
#include "DBCStores.h"
#include "Group.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotSpellRepository.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace
{
    // The Random Mount spells (mod-tofu-random-mount); the mount they summon applies its own aura, which is handled instead.
    constexpr uint32 SPELL_RANDOM_MOUNT = 900010;
    constexpr uint32 SPELL_RANDOM_GROUND_MOUNT = 900011;
    // Winged Steed of the Ebon Blade scales with riding skill and carries no flight speed aura on its base spell.
    constexpr uint32 SPELL_WINGED_STEED_OF_THE_EBON_BLADE = 54729;
    // Base spells of scaling mounts that become flyers where the rider may fly (spell_gen_mount registrations; table copied from mod-tofu-random-mount): Magic Broom, Headless Horseman's Mount, Winged Steed of the Ebon Blade, Big Love Rocket, Invincible, Blazing Hippogryph, Celestial Steed, X-53 Touring Rocket. Their base spells have the mount aura but no speed aura; the script casts the variant for the rider's skill.
    constexpr uint32 SCALING_FLYER_BASES[] = { 47977, 48025, 54729, 71342, 72286, 74856, 75614, 75973 };
    // Of those, the ones with no ground variant.
    constexpr uint32 SCALING_FLYING_ONLY_BASES[] = { 54729, 74856, 75973 };
    constexpr uint32 RIDING_EXPERT = 225;
    constexpr uint32 RIDING_ARTISAN = 300;
    constexpr uint32 RIDING_JOURNEYMAN = 150;

    constexpr uint32 CHECK_INTERVAL_MS = 1000;
    constexpr uint32 LOG_REPEAT_MS = 30000;
    constexpr TriggerCastFlags MOUNT_CAST_FLAGS = TriggerCastFlags(TRIGGERED_CAST_DIRECTLY | TRIGGERED_IGNORE_GCD);

    struct Settings
    {
        bool enable = false;
        float range = 100.0f;
        bool log = false;
    };

    Settings settings;

    // Per master: when his bots were last checked, and whether his next update checks them regardless (set when a mount aura lands). Per bot: when a failure was last logged.
    struct CheckState
    {
        uint32 last = 0;
        bool force = false;
    };

    std::mutex stateLock;
    std::unordered_map<ObjectGuid, CheckState> checkState;
    std::unordered_map<ObjectGuid, uint32> lastFailureLog;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Mount.Enable", false);
        s.range = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Mount.Range", 100.0f);
        s.log = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Mount.Log", false, false);
        settings = s;
    }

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

    // Whether the bot may take off where it stands with this spell: the same rules as SpellInfo::CheckLocation for flying-only mounts plus Spell::CheckCast's flying checks (area flyable, no no-fly flag, Player::canFlyInZone with its OnPlayerCanFlyInZone hooks and Cold Weather Flying, no battlefield forbidding flight, not in water).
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

    struct MountChoice
    {
        uint32 spellId = 0;
        int32 speed = -1;
        bool isFlyer = false;
    };

    void Consider(MountChoice& best, uint32 spellId, int32 speed, bool isFlyer)
    {
        // Faster wins; at equal speed on the ground a real ground mount beats a flyer walking.
        if (speed > best.speed || (speed == best.speed && best.isFlyer && !isFlyer))
        {
            best.spellId = spellId;
            best.speed = speed;
            best.isFlyer = isFlyer;
        }
    }

    // The fastest flyer the bot may fly here, and the fastest mount it may ride on the ground here.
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
                if (ridingSkill >= RIDING_EXPERT && CanFlyHere(bot, info))
                    Consider(flyer, spellId, ridingSkill >= RIDING_ARTISAN ? 280 : 150, true);
                if (!InList(SCALING_FLYING_ONLY_BASES, spellId))
                    Consider(ground, spellId, ridingSkill >= RIDING_JOURNEYMAN ? 100 : 60, false);
                continue;
            }

            int32 const flightSpeed = AuraSpeed(info, SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED);
            int32 const groundSpeed = AuraSpeed(info, SPELL_AURA_MOD_INCREASE_MOUNTED_SPEED);
            if (flightSpeed > 0)
            {
                if (CanFlyHere(bot, info))
                    Consider(flyer, spellId, flightSpeed, true);
                Consider(ground, spellId, groundSpeed, true);
            }
            else
                Consider(ground, spellId, groundSpeed, false);
        }
    }

    bool LogFailureNow(ObjectGuid botGuid)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(stateLock);
        auto itr = lastFailureLog.find(botGuid);
        if (itr != lastFailureLog.end() && getMSTimeDiff(itr->second, now) < LOG_REPEAT_MS)
            return false;
        lastFailureLog[botGuid] = now;
        return true;
    }

    std::string SpellName(uint32 spellId)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        return info && info->SpellName[0] ? info->SpellName[0] : "?";
    }

    // Mirrors the eligibility rules of stock CheckMountStateAction::isUseful where they apply. A mounted bot passes only when allowMounted (the ground-to-flyer swap).
    bool CanMountWithMaster(Player* master, Player* member, PlayerbotAI* ai, bool allowMounted)
    {
        if (!member->IsAlive() || member->IsInCombat() || ai->GetState() == BOT_STATE_COMBAT)
            return false;
        if (member->IsMounted() && !allowMounted)
            return false;
        if (member->IsInFlight() || member->GetVehicle() || member->InArena() || !member->IsOutdoors())
            return false;
        if (member->GetExactDist(master) > settings.range)
            return false;
        if (member->IsNonMeleeSpellCast(false))
            return false;
        if (member->GetLevel() < sPlayerbotAIConfig.UseGroundMountAtMinLevel)
            return false;
        if (member->HasAuraType(SPELL_AURA_TRANSFORM) && member->IsInDisallowedMountForm())
            return false;

        // Travel and flight forms already move the bot at mount speed.
        ShapeshiftForm const form = member->GetShapeshiftForm();
        if (form == FORM_TRAVEL || form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC)
            return false;

        if (!ai->HasStrategy("mount", BOT_STATE_NON_COMBAT) || ai->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return false;
        return true;
    }

    SpellCastResult CastMount(Player* member, uint32 spellId)
    {
        member->StopMoving();
        return member->CastSpell(member, spellId, MOUNT_CAST_FLAGS);
    }

    // An unmounted bot: the flyer when the master flies, else (or when the flyer fails) the ground mount.
    void MountBot(Player* master, Player* member, PlayerbotAI* ai, bool masterFlying)
    {
        MountChoice flyer;
        MountChoice ground;
        ChooseMounts(member, flyer, ground);

        uint32 const first = (masterFlying && flyer.spellId) ? flyer.spellId : ground.spellId;
        if (!first)
        {
            if (settings.log && LogFailureNow(member->GetGUID()))
                LOG_INFO("module", "TofuBotsAdjustments: {} has no mount it can use here (master {}, flying {}).", member->GetName(), master->GetName(), masterFlying ? 1 : 0);
            return;
        }

        if (member->GetShapeshiftForm() != FORM_NONE)
            ai->RemoveShapeshift();

        uint32 used = first;
        SpellCastResult result = CastMount(member, first);
        if (result != SPELL_CAST_OK && first == flyer.spellId && ground.spellId && ground.spellId != first)
        {
            used = ground.spellId;
            result = CastMount(member, used);
        }

        if (!settings.log)
            return;
        if (result == SPELL_CAST_OK)
            LOG_INFO("module", "TofuBotsAdjustments: {} mounted {} ({}) with {} (master flying {}).", member->GetName(), used, SpellName(used), master->GetName(), masterFlying ? 1 : 0);
        else if (LogFailureNow(member->GetGUID()))
            LOG_INFO("module", "TofuBotsAdjustments: {} could not mount {} ({}) with {} (cast result {}).", member->GetName(), used, SpellName(used), master->GetName(), uint32(result));
    }

    // A bot on a ground mount while the master flies: swap to its flyer when it has one that works here; otherwise leave it as it is.
    void SwapToFlyer(Player* master, Player* member)
    {
        MountChoice flyer;
        MountChoice ground;
        ChooseMounts(member, flyer, ground);
        if (!flyer.spellId)
            return;
        // Already on that mount: a scaling mount whose script gave the ground variant here (its stock script flies only in Outland and Northrend). Swapping again would only repeat that.
        if (member->HasAura(flyer.spellId))
            return;

        member->RemoveAurasByType(SPELL_AURA_MOUNTED);
        SpellCastResult result = CastMount(member, flyer.spellId);
        uint32 used = flyer.spellId;
        if (result != SPELL_CAST_OK && ground.spellId)
        {
            used = ground.spellId;
            CastMount(member, used);
        }

        if (!settings.log)
            return;
        if (result == SPELL_CAST_OK)
            LOG_INFO("module", "TofuBotsAdjustments: {} swapped its ground mount for {} ({}) to fly with {}.", member->GetName(), used, SpellName(used), master->GetName());
        else if (LogFailureNow(member->GetGUID()))
            LOG_INFO("module", "TofuBotsAdjustments: {} could not swap to flyer {} ({}) (cast result {}); back on {} ({}).", member->GetName(), flyer.spellId, SpellName(flyer.spellId), uint32(result), used, SpellName(used));
    }

    void CheckBots(Player* master)
    {
        Group* group = master->GetGroup();
        if (!group)
            return;

        // Any flight-speed aura: a scaling mount puts it on the variant, not on the base spell's mount aura.
        bool const masterFlying = master->HasIncreaseMountedFlightSpeedAura();

        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
        {
            Player* member = itr->GetSource();
            // Same map first: a member on another map belongs to another thread and is not touched.
            if (!member || member == master || !member->IsInWorld() || !member->IsInMap(master))
                continue;

            PlayerbotAI* ai = GET_PLAYERBOT_AI(member);
            if (!ai || ai->GetMaster() != master || IsSelfBot(member))
                continue;

            if (!member->IsMounted())
            {
                if (CanMountWithMaster(master, member, ai, false))
                    MountBot(master, member, ai, masterFlying);
            }
            else if (masterFlying && !member->HasIncreaseMountedFlightSpeedAura() && CanMountWithMaster(master, member, ai, true))
                SwapToFlyer(master, member);
        }
    }

    void Forget(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        checkState.erase(guid);
        lastFailureLog.erase(guid);
    }
}

class TofuBotsMountWorldScript : public WorldScript
{
public:
    TofuBotsMountWorldScript() : WorldScript("TofuBotsMountWorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
        LOG_INFO("server.loading", "TofuBotsAdjustments: bot mount {} (range {:.0f} yards, check every {} ms, log {}).", settings.enable ? "enabled" : "disabled", settings.range, CHECK_INTERVAL_MS, settings.log ? 1 : 0);
    }
};

// The master's mount aura: check his bots on his next update (by then a scaling mount's variant, which carries the flight speed, is applied too).
class TofuBotsMountUnitScript : public UnitScript
{
public:
    TofuBotsMountUnitScript() : UnitScript("TofuBotsMountUnitScript", true, { UNITHOOK_ON_AURA_APPLY }) { }

    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!settings.enable || !unit || !aura || !unit->IsPlayer())
            return;

        SpellInfo const* auraInfo = aura->GetSpellInfo();
        if (!auraInfo || !auraInfo->HasAura(SPELL_AURA_MOUNTED))
            return;

        Player* player = unit->ToPlayer();
        if (!IsRealPlayer(player))
            return;

        std::lock_guard<std::mutex> guard(stateLock);
        checkState[player->GetGUID()].force = true;
    }
};

class TofuBotsMountPlayerScript : public PlayerScript
{
public:
    TofuBotsMountPlayerScript() : PlayerScript("TofuBotsMountPlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        // Cheap tests first: this runs for every player and bot each tick.
        if (!settings.enable || !player || !player->IsMounted() || !player->GetGroup() || !IsRealPlayer(player))
            return;

        uint32 const now = getMSTime();
        {
            std::lock_guard<std::mutex> guard(stateLock);
            CheckState& state = checkState[player->GetGUID()];
            if (!state.force && state.last != 0 && getMSTimeDiff(state.last, now) < CHECK_INTERVAL_MS)
                return;
            state.last = now ? now : 1;
            state.force = false;
        }

        CheckBots(player);
    }

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            Forget(player->GetGUID());
    }
};

void AddSC_tofubots_bot_mount()
{
    new TofuBotsMountWorldScript();
    new TofuBotsMountUnitScript();
    new TofuBotsMountPlayerScript();
}
