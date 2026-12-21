/*
 * mod-tofubots-adjustments, bot mount (Tofu Worldview): a player's bots mount with him, on a flyer when he flies.
 *
 * Stock mod-playerbots mounts a bot from its own AI tick (CheckMountStateAction): it reads the master's mount type from the first SPELL_AURA_MOUNTED aura's effects 1 and 2, so the base spell of a scaling mount (Invincible, Celestial Steed, Winged Steed of the Ebon Blade, which carry the mount aura but no flight speed) reads as a ground mount and bots take horses; it never swaps a ground mount for a flyer, and it has no ground fallback when the master flies.
 *
 * Here, while a real player rides (TofuBots::MountPick::MasterRideOf: a mount, or since 2026-12-21 a druid's Travel, Flight, Swift Flight, or Aquatic Form), his own bots in his group (same map, within TofuBotsAdjustments.Mount.Range yards) are checked once a second, and at once on the tick after his mount or shapeshift aura is applied:
 *   - an unmounted bot mounts its fastest usable flyer when he flies (any SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED aura on him, or a flight form), else its fastest ground mount;
 *   - a mounted bot matches his type (Chris, 2026-12-21): on a ground mount while he flies it swaps to its fastest usable flyer, and on a flyer while he rides on the ground (and once it has landed) to its fastest ground mount; it keeps the mount it has when it knows none of that type that works where it stands.
 *   - a druid bot in Travel Form or a flight form matches him (Chris, 2026-12-20): when he flies, its fastest flight form, else a flying mount; on the ground, a ground mount, else a flying mount on the ground, else Travel Form. A druid still in the air under a master on the ground lands first. An unmounted druid gets the same order through the mount pick (flight forms before flying mounts).
 *   - while he is in Aquatic Form, a bot that follows takes its fastest usable flyer, out of the water too (the core's water check on flying mounts reads Player::IsInWater, which only client movement packets set, so it never stops a bot), and hovers over him (BotPassiveFollow.cpp); a bot with no flyer that works there is left as it is.
 * Mounts are chosen and cast by BotMountPick.h (instant cast, so the bot's follow movement cannot interrupt it; the cast's own location, combat, and flying checks still run). Dismounting stays with stock playerbots (the playerbots fork keeps a following bot mounted until it is within 10 yards of its dismounted master).
 * With bot mount on, every bot also gets strategy "tofu follow fly" (BotPassiveFollow.cpp), so a bot on a flyer takes off within half a second of its master and lands with him.
 *
 * Runs on the master's map thread (PlayerScript::OnPlayerUpdate and UnitScript::OnAuraApply); only bots on the master's map are touched.
 */

#include "Config.h"
#include "Group.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "Timer.h"

#include "BotMountPick.h"
#include "BotPassiveFollow.h"

#include <mutex>
#include <unordered_map>

namespace
{
    using TofuBots::MountPick::CastMount;
    using TofuBots::MountPick::ChooseMounts;
    using TofuBots::MountPick::MasterRide;
    using TofuBots::MountPick::MasterRideOf;
    using TofuBots::MountPick::MountChoice;
    using TofuBots::MountPick::OnFlyer;
    using TofuBots::MountPick::SetFlying;
    using TofuBots::MountPick::SpellName;

    constexpr uint32 CHECK_INTERVAL_MS = 1000;
    constexpr uint32 LOG_REPEAT_MS = 30000;
    // A bot whose flyer did not fly over the water (a scaling mount whose script gave the ground variant) is not tried again for this long.
    constexpr uint32 WATER_RETRY_MS = 30000;

    struct Settings
    {
        bool enable = false;
        float range = 100.0f;
        bool log = false;
    };

    Settings settings;

    // Per master: when his bots were last checked, and whether his next update checks them regardless (set when a mount or shapeshift aura lands). Per bot: when a failure was last logged, and when its flyer last failed over water.
    struct CheckState
    {
        uint32 last = 0;
        bool force = false;
    };

    std::mutex stateLock;
    std::unordered_map<ObjectGuid, CheckState> checkState;
    std::unordered_map<ObjectGuid, uint32> lastFailureLog;
    std::unordered_map<ObjectGuid, uint32> lastWaterFailure;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Mount.Enable", false);
        s.range = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Mount.Range", 100.0f);
        s.log = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Mount.Log", false, false);
        settings = s;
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

    // Mirrors the eligibility rules of stock CheckMountStateAction::isUseful where they apply. A mounted bot passes only when allowMounted (the swaps between flyer and ground mount).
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

        if (!ai->HasStrategy("mount", BOT_STATE_NON_COMBAT) || ai->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return false;
        return true;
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

    // A mounted bot on the other type of mount than its master (Chris, 2026-12-21): swap to its flyer when he flies, to a real ground mount when he rides on the ground. It keeps the mount it has when it knows none of the wanted type that works here.
    void SwapMount(Player* master, Player* member, bool toFlyer)
    {
        MountChoice flyer;
        MountChoice ground;
        ChooseMounts(member, flyer, ground);
        MountChoice const& want = toFlyer ? flyer : ground;
        MountChoice const& back = toFlyer ? ground : flyer;
        if (!want.spellId || want.isFlyer != toFlyer || (want.isForm && !toFlyer))
            return;
        // Already on that mount: a scaling mount whose script gave the other variant here (its stock script flies only in Outland and Northrend). Swapping again would only repeat that.
        if (member->HasAura(want.spellId))
            return;

        member->RemoveAurasByType(SPELL_AURA_MOUNTED);
        SpellCastResult const result = CastMount(member, want.spellId);
        if (result != SPELL_CAST_OK && back.spellId)
            CastMount(member, back.spellId);

        if (!settings.log)
            return;
        if (result == SPELL_CAST_OK)
            LOG_INFO("module", "TofuBotsAdjustments: {} swapped its mount for {} ({}) to match {} (master flying {}).", member->GetName(), want.spellId, SpellName(want.spellId), master->GetName(), toFlyer ? 1 : 0);
        else if (LogFailureNow(member->GetGUID()))
            LOG_INFO("module", "TofuBotsAdjustments: {} could not swap to {} ({}) (cast result {}); back on {} ({}).", member->GetName(), want.spellId, SpellName(want.spellId), uint32(result), back.spellId, SpellName(back.spellId));
    }

    // A druid bot in Travel Form or a flight form while the master rides (Chris, 2026-12-20): it matches him. When he flies: its fastest flight form, else a flying mount. On the ground: a ground mount, else a flying mount on the ground, else Travel Form (flight forms give no ground speed). A druid flying in a flight form under a master on the ground lands first (take-off and landing, "tofu follow fly").
    void ReformDruid(Player* master, Player* member, PlayerbotAI* ai, bool masterFlying)
    {
        uint32 const current = TofuBots::MountPick::FormSpellOf(member);
        if (!current)
            return;
        if (!CanMountWithMaster(master, member, ai, false))
            return;
        if (!masterFlying && member->HasUnitMovementFlag(MOVEMENTFLAG_FLYING))
            return;

        MountChoice flyer;
        MountChoice ground;
        ChooseMounts(member, flyer, ground);
        uint32 const want = (masterFlying && flyer.spellId) ? flyer.spellId : ground.spellId;
        if (!want || want == current)
            return;

        ai->RemoveShapeshift();
        SpellCastResult result = CastMount(member, want);
        uint32 used = want;
        if (result != SPELL_CAST_OK && want == flyer.spellId && ground.spellId && ground.spellId != want)
        {
            used = ground.spellId;
            result = CastMount(member, used);
        }

        if (!settings.log)
            return;
        if (result == SPELL_CAST_OK)
            LOG_INFO("module", "TofuBotsAdjustments: {} changed {} ({}) for {} ({}) to ride with {} (master flying {}).", member->GetName(), current, SpellName(current), used, SpellName(used), master->GetName(), masterFlying ? 1 : 0);
        else if (LogFailureNow(member->GetGUID()))
            LOG_INFO("module", "TofuBotsAdjustments: {} could not change {} ({}) for {} ({}) (cast result {}).", member->GetName(), current, SpellName(current), used, SpellName(used), uint32(result));
    }

    // The master in Aquatic Form: a bot that follows and is not on something that flies takes its best flyer, and its flight flags at once (without them the core removes a mount from a unit in water); the hover ("tofu follow fly", BotPassiveFollow.cpp) then lifts it over him. With no flyer that works here nothing changes.
    void FlyOverWater(Player* master, Player* member, PlayerbotAI* ai)
    {
        if (OnFlyer(member) || !ai->HasStrategy("follow", BOT_STATE_NON_COMBAT) || !CanMountWithMaster(master, member, ai, true))
            return;
        {
            std::lock_guard<std::mutex> guard(stateLock);
            auto itr = lastWaterFailure.find(member->GetGUID());
            if (itr != lastWaterFailure.end() && getMSTimeDiff(itr->second, getMSTime()) < WATER_RETRY_MS)
                return;
        }

        MountChoice flyer;
        MountChoice ground;
        ChooseMounts(member, flyer, ground);
        if (!flyer.spellId)
            return;

        if (member->GetShapeshiftForm() != FORM_NONE)
            ai->RemoveShapeshift();
        if (member->IsMounted())
            member->RemoveAurasByType(SPELL_AURA_MOUNTED);
        SpellCastResult const result = CastMount(member, flyer.spellId);
        bool const flies = result == SPELL_CAST_OK && OnFlyer(member);
        if (flies)
            SetFlying(member);
        else
        {
            member->RemoveAurasByType(SPELL_AURA_MOUNTED);
            std::lock_guard<std::mutex> guard(stateLock);
            lastWaterFailure[member->GetGUID()] = getMSTime();
        }

        if (settings.log)
            LOG_INFO("module", "TofuBotsAdjustments: {} {} {} ({}) over water with {} (cast result {}).", member->GetName(), flies ? "mounted" : "could not fly", flyer.spellId, SpellName(flyer.spellId), master->GetName(), uint32(result));
    }

    void CheckBots(Player* master)
    {
        Group* group = master->GetGroup();
        if (!group)
            return;

        MasterRide const ride = MasterRideOf(master);
        if (ride == MasterRide::None)
            return;
        bool const masterFlying = ride == MasterRide::Flying;

        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
        {
            Player* member = itr->GetSource();
            // Same map first: a member on another map belongs to another thread and is not touched.
            if (!member || member == master || !member->IsInWorld() || !member->IsInMap(master))
                continue;

            PlayerbotAI* ai = GET_PLAYERBOT_AI(member);
            if (!ai || ai->GetMaster() != master || IsSelfBot(member))
                continue;

            if (ride == MasterRide::Water)
                FlyOverWater(master, member, ai);
            else if (!member->IsMounted())
            {
                if (member->getClass() == CLASS_DRUID && TofuBots::MountPick::FormSpellOf(member))
                    ReformDruid(master, member, ai, masterFlying);
                else if (CanMountWithMaster(master, member, ai, false))
                    MountBot(master, member, ai, masterFlying);
            }
            // Never out of the air: a flying bot over a master on the ground lands first ("tofu follow fly").
            else if (masterFlying != OnFlyer(member) && !member->HasUnitMovementFlag(MOVEMENTFLAG_FLYING) && CanMountWithMaster(master, member, ai, true))
                SwapMount(master, member, masterFlying);
        }
    }

    void Forget(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        checkState.erase(guid);
        lastFailureLog.erase(guid);
        lastWaterFailure.erase(guid);
    }
}

class TofuBotsMountWorldScript : public WorldScript
{
public:
    TofuBotsMountWorldScript() : WorldScript("TofuBotsMountWorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
        LOG_INFO("server.loading", "TofuBotsAdjustments: bot mount {} (range {:.0f} yards, check every {} ms, log {}).", settings.enable ? "enabled" : "disabled", settings.range, CHECK_INTERVAL_MS, settings.log ? 1 : 0);
    }

    // Take-off and landing for every bot that follows a master (strategy "tofu follow fly", BotPassiveFollow.cpp): registered on the first world tick when bot mount is on at startup, then kept in playerbots' strategy lists every tick.
    void OnUpdate(uint32 /*diff*/) override
    {
        if (!flyChecked)
        {
            flyChecked = true;
            flyOn = settings.enable;
            if (flyOn)
            {
                TofuBots::PassiveFollow::RegisterFly();
                LOG_INFO("module", "TofuBotsAdjustments: take-off and landing with the master for every bot (strategy tofu follow fly).");
            }
        }
        if (flyOn)
            TofuBots::PassiveFollow::AppendFly();
    }

private:
    bool flyChecked = false;
    bool flyOn = false;
};

// The master's mount aura or shapeshift: check his bots on his next update (by then a scaling mount's variant, which carries the flight speed, is applied too).
class TofuBotsMountUnitScript : public UnitScript
{
public:
    TofuBotsMountUnitScript() : UnitScript("TofuBotsMountUnitScript", true, { UNITHOOK_ON_AURA_APPLY }) { }

    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!settings.enable || !unit || !aura || !unit->IsPlayer())
            return;

        SpellInfo const* auraInfo = aura->GetSpellInfo();
        if (!auraInfo || !(auraInfo->HasAura(SPELL_AURA_MOUNTED) || auraInfo->HasAura(SPELL_AURA_MOD_SHAPESHIFT)))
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
        if (!settings.enable || !player || MasterRideOf(player) == MasterRide::None || !player->GetGroup() || !IsRealPlayer(player))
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
