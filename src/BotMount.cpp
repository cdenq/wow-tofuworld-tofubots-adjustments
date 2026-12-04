/*
 * mod-tofubots-adjustments, bot mount (Tofu Worldview): bots mount the moment their master mounts.
 *
 * Stock mod-playerbots mounts a bot from its own AI tick (CheckMountStateAction), so bots trail a mounted master for a while, and a bot without a matching flyer stays on the ground. Here, when a real player's mount aura is applied, every bot in the player's group whose master is that player, on the same map and within TofuBotsAdjustments.Mount.Range yards, casts its best known mount at once: the fastest flyer it can use here when the master flies, else the fastest ground mount. A bot with no usable mount is left to stock playerbots.
 *
 * Runs in UnitScript::OnAuraApply on the master's map thread; only bots on the master's map are touched.
 */

#include "Config.h"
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

namespace
{
    // The Random Mount spells of the master; the mount they summon applies its own aura, which is handled instead.
    constexpr uint32 SPELL_RANDOM_MOUNT_GROUND = 900010;
    constexpr uint32 SPELL_RANDOM_MOUNT_FLYING = 900011;
    // Winged Steed of the Ebon Blade scales with riding skill and carries no flight speed aura; stock playerbots counts it as a flyer.
    constexpr uint32 SPELL_WINGED_STEED_OF_THE_EBON_BLADE = 54729;

    struct Settings
    {
        bool enable = false;
        float range = 100.0f;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Mount.Enable", false);
        s.range = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Mount.Range", 100.0f);
        settings = s;
    }

    bool IsFlyingMount(SpellInfo const* info)
    {
        return info->HasAura(SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED) || info->Id == SPELL_WINGED_STEED_OF_THE_EBON_BLADE;
    }

    // Percent speed bonus of a mount spell (59, 99, 149, 279, 309 in the DBC, so 60 to 310 here).
    int32 MountSpeed(SpellInfo const* info)
    {
        int32 speed = 0;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            AuraType const aura = info->Effects[i].ApplyAuraName;
            if (aura != SPELL_AURA_MOD_INCREASE_MOUNTED_SPEED && aura != SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED)
                continue;
            if (info->Effects[i].BasePoints + 1 > speed)
                speed = info->Effects[i].BasePoints + 1;
        }
        return speed;
    }

    struct MountChoice
    {
        uint32 spellId = 0;
        int32 speed = -1;
    };

    // The fastest flyer and the fastest ground mount the bot knows, has the riding skill for, and may use where it stands.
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
            if (spellId == SPELL_RANDOM_MOUNT_GROUND || spellId == SPELL_RANDOM_MOUNT_FLYING)
                continue;

            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info || info->IsPassive() || !info->HasAura(SPELL_AURA_MOUNTED))
                continue;

            // The core casts a known mount without checking Riding (as in CheckMountStateAction).
            if (PlayerbotSpellRepository::Instance().GetRequiredRidingSkill(info) > ridingSkill)
                continue;

            // Area rules of the spell, including where flying is allowed (the same check the cast makes).
            if (info->CheckLocation(mapId, zoneId, areaId, bot) != SPELL_CAST_OK)
                continue;

            int32 const speed = MountSpeed(info);
            MountChoice& best = IsFlyingMount(info) ? flyer : ground;
            if (speed > best.speed)
            {
                best.spellId = spellId;
                best.speed = speed;
            }
        }
    }

    // Mirrors the eligibility rules of stock CheckMountStateAction::isUseful where they apply.
    bool CanMountWithMaster(Player* master, Player* member, PlayerbotAI* ai)
    {
        if (!member->IsAlive() || member->IsMounted() || member->IsInCombat() || ai->GetState() == BOT_STATE_COMBAT)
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

    void MountBot(Player* member, PlayerbotAI* ai, bool masterFlying)
    {
        MountChoice flyer;
        MountChoice ground;
        ChooseMounts(member, flyer, ground);

        uint32 const first = (masterFlying && flyer.spellId) ? flyer.spellId : ground.spellId;
        if (!first)
            return;

        if (member->GetShapeshiftForm() != FORM_NONE)
            ai->RemoveShapeshift();

        member->StopMoving();
        SpellCastResult result = member->CastSpell(member, first, false);
        // A flyer can still fail where the cast's own checks forbid flying; fall back to the best ground mount.
        if (result != SPELL_CAST_OK && first == flyer.spellId && ground.spellId)
            result = member->CastSpell(member, ground.spellId, false);

        if (result != SPELL_CAST_OK)
            LOG_DEBUG("module", "TofuBotsAdjustments: {} could not mount with its master (cast result {}).", member->GetName(), uint32(result));
    }
}

class TofuBotsMountWorldScript : public WorldScript
{
public:
    TofuBotsMountWorldScript() : WorldScript("TofuBotsMountWorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
        LOG_INFO("server.loading", "TofuBotsAdjustments: bot mount {} (range {:.0f} yards).", settings.enable ? "enabled" : "disabled", settings.range);
    }
};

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
        if (auraInfo->Id == SPELL_RANDOM_MOUNT_GROUND || auraInfo->Id == SPELL_RANDOM_MOUNT_FLYING)
            return;

        Player* player = unit->ToPlayer();
        if (!IsRealPlayer(player))
            return;

        Group* group = player->GetGroup();
        if (!group)
            return;

        bool const masterFlying = auraInfo->HasAura(SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED);

        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
        {
            Player* member = itr->GetSource();
            // Same map first: a member on another map belongs to another thread and is not touched.
            if (!member || member == player || !member->IsInMap(player))
                continue;

            PlayerbotAI* ai = GET_PLAYERBOT_AI(member);
            if (!ai || ai->GetMaster() != player || IsSelfBot(member))
                continue;

            if (!CanMountWithMaster(player, member, ai))
                continue;

            MountBot(member, ai, masterFlying);
        }
    }
};

void AddSC_tofubots_bot_mount()
{
    new TofuBotsMountWorldScript();
    new TofuBotsMountUnitScript();
}
