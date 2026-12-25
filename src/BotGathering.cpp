/*
 * mod-tofubots-adjustments, gathering (Tofu Worldview): the Gathering job of a player's paladin bots (BotJobs.h; whispers "job gathering", "gathering on", "gathering off"), and Round Up, a task any of his bots can be ordered on ("round up"; Chris, 2026-12-24).
 *
 * Both:
 *   - Mount: out of combat and outdoors the bot mounts at once (instant cast, fastest flyer usable here, else ground; BotFollowCommon.h) and stays mounted while its master walks or dismounts.
 *   - Paladins: action "tofu gathering aura" keeps the aura of the moment up and the multiplier zeroes every stock paladin aura action. While mounted only an aura castable while mounted (SPELL_ATTR0_ALLOW_WHILE_MOUNTED) is cast; the bot never dismounts for an aura.
 *   - Stock "check mount state" (which dismounts a bot whose master is on foot) and the stock loot actions are zeroed.
 *
 * The Gathering job (strategy "tofu gathering"). Its stance decides what starts a fight, as on every job; the job only says how it joins one:
 *   - Stays mounted and follows through the group's fights (Hooks::ridesOn): while mounted the multiplier zeroes every attack, spell cast, and reach action.
 *   - Gets off only (a) when it is knocked off in a fight, (b) when its master is in combat and not mounted (a mount aura, Flight Form, or Swift Flight Form count as mounted), or (c) for a target its stance picked itself. For (b) trigger "tofu gathering help" removes the mount aura and attacks the mob attacking the master nearest to him, else a mob attacking a group member within 40 yards of the bot, else its own attacker.
 *   - Fights as a tank: Righteous Fury, stock "tank assist" (switches to a mob not attacking it), and "tofu gathering taunt" (Hand of Reckoning on a mob attacking another group member, else Righteous Defense on that member).
 *   - Crusader Aura, Devotion Aura while it fights on foot.
 *
 * Round Up (strategy "tofu round up", in place of the job's while it runs): only on Follow and not on Passive or Pacifist. Round after round, following its master in between, until Stop, a movement command, another order, a quiet stance, or its death. An attack does not end it: the task is a fight of its own (BotModel.h, FightsItself).
 *   - Out of combat with health and mana above StartPullHealthPct and StartPullManaPct and a candidate within SearchRange yards of the bot: it rides to a tag point, gets off, and tags the mob. Below them it rests (BotController.cpp, RestInTask).
 *   - Candidate: a living creature the stance Belligerent would take (Controller::Viable) and that has no reputation, not elite (rank 1, 2, or 3), at most MaxLevelAbove levels above the bot, within MASTER_RANGE of the master, not in combat, not in evade, not tapped by another, not owned by a player, in line of sight, and not the one another bot is on its way to; a mob that a tag failed to pull is skipped for 30 s. The nearest goes first; on the Gathering job skinnable ones (skinning loot, Skinning as its loot skill; not herb, mine, or engineering) go before all others.
 *   - Tags (TagSpells): the first spell of its class list that it knows, is off cooldown, has the power for, and has not failed in the last 10 s; when none is ready it runs in and starts auto attack. A tag counts once the mob is in combat with the bot; the bot then stops its auto attack and goes for the next.
 *   - Leash: the core makes a creature evade when it is more than CreatureLeashRadius (worldserver.conf) yards from its reset position (home, or the waypoint it left), except within its leash extension window (GetLeashTimer, 11 to 16 s, from when it engaged) or while taunted. The bot tags from a point within (leash - LeashMargin) yards of the reset position of the candidate and of every mob already on it, and keeps pulling only while that holds, so the pack never leaves any member's leash.
 *   - Pulling ends (phase Fighting until combat ends) when no candidate passes, when its health is at or below StopPullHealthPct, when MaxPull mobs are on it, when a mob on it evades, or when a mob on it is outside its leash with less than 2 s of extension left. While pulling, the multiplier zeroes its attacks (auto attack included), spells on other units, reach actions, and stock follow; once Fighting, "tofu gathering engage" attacks the nearest attacker and the spec strategy fights.
 *   - Paladins: Crusader Aura until it is in combat (the first tag landed), Retribution Aura in combat.
 *
 * Stock playerbots facts this relies on (read at mod-playerbots tofu e71f7f9): Engine::DoNextAction applies every multiplier of every strategy in the engine to each action, after isUseful and before isPossible, and skips an action whose relevance becomes 0; ExternalEventHelper::HandleCommand tries the whole whisper as a trigger name, then splits at the last space into name and parameter ("gathering aggressive" fires trigger "gathering" with parameter "aggressive"); PlayerbotAI::CastSpell refuses a spell with a cast time while the bot moves; Spell::CheckCast (core 03fe795) refuses a player's spell while mounted unless it has SPELL_ATTR0_ALLOW_WHILE_MOUNTED; EatAction and DrinkAction are impossible while mounted.
 */

#include "BotGathering.h"

#include "Cell.h"
#include "CellImpl.h"
#include "Creature.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Log.h"
#include "MotionMaster.h"
#include "MovementGenerator.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Unit.h"
#include "World.h"

#include "Action.h"
#include "AttackAction.h"
#include "ChatCommandTrigger.h"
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

#include "BotFollowCommon.h"
#include "BotRiding.h"
#include "BotController.h"
#include "BotJobs.h"
#include "BotRest.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    using TofuBots::FollowCommon::MountNow;
    using TofuBots::FollowCommon::MountsToCast;
    using TofuBots::FollowCommon::NearestAttacker;
    using TofuBots::Gathering::JOB;
    using TofuBots::Gathering::ROUND_UP;
    using TofuBots::Model::Task;

    // ---------------------------------------------------------------- names

    std::string const COMMAND = "gathering";                      // whisper command (trigger name)
    std::string const TOGGLE_STRATEGY = "tofu gathering toggle";  // every player-owned bot: the commands
    std::string const TOGGLE_ENTRY = "+" + TOGGLE_STRATEGY;
    std::string const ACT_COMMAND = "tofu gathering command";
    std::string const ROUND_COMMAND = "round up";                 // chat command (trigger name)
    std::string const ACT_ROUND_COMMAND = "tofu round up command";

    std::string const T_MOUNT = "tofu gathering mount";
    std::string const T_AURA = "tofu gathering aura";
    std::string const T_HELP = "tofu gathering help";
    std::string const T_TAUNT = "tofu gathering taunt";
    std::string const T_FURY = "tofu gathering righteous fury";
    std::string const T_PULL = "tofu gathering pull";
    std::string const T_ENGAGE = "tofu gathering engage";
    std::string const A_MOUNT = T_MOUNT;
    std::string const A_AURA = T_AURA;
    std::string const A_HELP = T_HELP;
    std::string const A_TAUNT = T_TAUNT;
    std::string const A_FURY = T_FURY;
    std::string const A_PULL = T_PULL;
    std::string const A_ENGAGE = T_ENGAGE;
    std::string const MULTIPLIER_JOB = JOB;
    std::string const MULTIPLIER_ROUND_UP = ROUND_UP;

    constexpr uint32 MOUNT_CHECK_INTERVAL_MS = 1000;
    constexpr uint32 CANDIDATE_CACHE_MS = 500;        // how long a candidate search result is reused (the pull trigger and action both ask every tick)
    constexpr uint32 PENDING_TAG_MS = 3000;           // a tag that has not put the mob in combat by then failed
    constexpr uint32 SKIP_CANDIDATE_MS = 30000;       // a mob a tag failed to pull is skipped this long
    constexpr uint32 FAILED_SPELL_MS = 10000;         // a tag spell whose cast failed is skipped this long
    constexpr uint32 CLAIM_MS = 1500;                 // the mob another bot is on its way to is left to it this long after its last search
    constexpr uint32 ORDER_START_MS = 5000;           // the controller hears the order a moment before or after the bot carries it out
    constexpr float MASTER_RANGE = 80.0f;             // no mob farther than this from the master
    constexpr float HELP_RANGE = 40.0f;               // group members' attackers count within this of the bot
    constexpr float TAUNT_RANGE = 30.0f;
    constexpr float RANGE_SLACK = 2.0f;               // tag from this far inside a spell's range
    constexpr time_t EXTENSION_SLACK_S = 2;           // a mob outside its leash with less extension than this ends the pull

    std::set<std::string> const PALADIN_AURAS = { "devotion aura", "retribution aura", "concentration aura", "crusader aura", "shadow resistance aura", "frost resistance aura", "fire resistance aura", "sanctity aura" };
    std::set<std::string> const LOOT_ACTIONS = { "loot", "move to loot", "open loot", "add all loot" };
    // Actions that choose a target or start a fight on their own, zeroed always.
    std::set<std::string> const NEVER = { "dps assist", "dps aoe", "attack anything", "attack enemy player", "check mount state", "tofu death grip", "tofu dark command" };
    std::set<std::string> const REACH = { "reach melee", "reach spell", "reach party member to heal", "reach party member to resurrect" };
    std::set<std::string> const FOOD = { "eat", "drink" };

    // In tag order. Paladins: Exorcism first (it has a cast time), then the instants; judgements need a seal. A cast that fails (no seal, wrong form or stance, no rune) has the spell skipped for FAILED_SPELL_MS.
    std::vector<std::string> const& TagSpells(uint8 playerClass)
    {
        static std::vector<std::string> const none;
        static std::unordered_map<uint8, std::vector<std::string>> const spells = {
            { CLASS_WARRIOR, { "heroic throw", "taunt" } },
            { CLASS_PALADIN, { "exorcism", "hand of reckoning", "avenger's shield", "holy shock", "judgement of light", "judgement of wisdom", "judgement of justice" } },
            { CLASS_HUNTER, { "arcane shot", "serpent sting", "concussive shot", "distracting shot" } },
            { CLASS_PRIEST, { "shadow word: pain", "smite" } },
            { CLASS_DEATH_KNIGHT, { "icy touch", "dark command", "death coil" } },
            { CLASS_SHAMAN, { "earth shock", "flame shock", "lightning bolt" } },
            { CLASS_MAGE, { "fire blast", "ice lance", "frostbolt" } },
            { CLASS_WARLOCK, { "curse of agony", "corruption", "shadow bolt" } },
            { CLASS_DRUID, { "faerie fire (feral)", "growl", "moonfire", "faerie fire" } },
        };
        auto const it = spells.find(playerClass);
        return it == spells.end() ? none : it->second;
    }

    // ---------------------------------------------------------------- settings

    struct Settings
    {
        bool enable = false;
        float searchRange = 40.0f;
        float leashMargin = 5.0f;
        uint32 maxPull = 6;
        float stopPullHealthPct = 55.0f;
        float startPullHealthPct = 50.0f;
        float startPullManaPct = 50.0f;
        uint32 maxLevelAbove = 2;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Gathering.Enable", false);
        s.searchRange = std::max(5.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Gathering.SearchRange", 40.0f));
        s.leashMargin = std::max(0.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Gathering.LeashMargin", 5.0f));
        s.maxPull = std::max<uint32>(1, sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Gathering.MaxPull", 6));
        s.stopPullHealthPct = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Gathering.StopPullHealthPct", 55.0f);
        s.startPullHealthPct = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Gathering.StartPullHealthPct", 50.0f);
        s.startPullManaPct = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Gathering.StartPullManaPct", 50.0f);
        s.maxLevelAbove = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Gathering.MaxLevelAbove", 2);
        settings = s;
    }

    // ---------------------------------------------------------------- mode

    enum class Mode
    {
        Off,
        Job,     // the Gathering job
        RoundUp  // the task, on any job
    };

    bool IsGatheringBot(Player* bot)
    {
        return bot && bot->getClass() == CLASS_PALADIN && TofuBots::IsOwnBot(bot);
    }

    bool RoundingUp(Player* bot);

    Mode ModeFor(Player* bot)
    {
        if (RoundingUp(bot))
            return Mode::RoundUp;
        return TofuBots::Jobs::Of(bot) == TofuBots::Jobs::Job::Gathering ? Mode::Job : Mode::Off;
    }

    // Adds a strategy to both engines when want, removes it from both otherwise. Only differences are written: each one rebuilds an engine.
    void ApplyBothEngines(PlayerbotAI* botAI, std::string const& name, bool want)
    {
        for (BotState const engine : { BOT_STATE_COMBAT, BOT_STATE_NON_COMBAT })
            if (botAI->HasStrategy(name, engine) != want)
                botAI->ChangeStrategy((want ? "+" : "-") + name, engine);
    }

    void EndRoundUp(Player* bot);
    bool RoundUpHolds(Player* bot, PlayerbotAI* botAI);

    // Brings the bot's strategies in line with its job and task. A round-up the controller has moved on from ends here.
    void ApplyGathering(Player* bot, PlayerbotAI* botAI)
    {
        if (RoundingUp(bot) && !RoundUpHolds(bot, botAI))
            EndRoundUp(bot);
        Mode const mode = ModeFor(bot);
        ApplyBothEngines(botAI, JOB, mode == Mode::Job);
        ApplyBothEngines(botAI, ROUND_UP, mode == Mode::RoundUp);
    }

    // ---------------------------------------------------------------- per-bot pull state

    enum class Phase
    {
        None,     // out of combat, no tag on the way
        Pulling,
        Fighting
    };

    struct PullState
    {
        bool ordered = false;                                // Round Up runs
        uint32 orderedAt = 0;
        Phase phase = Phase::None;
        ObjectGuid pending;                                  // the last tag's target, until it is in combat with the bot
        uint32 pendingAt = 0;
        std::unordered_map<ObjectGuid, uint32> skippedAt;    // candidates a tag failed to pull, and when
        std::unordered_map<std::string, uint32> spellFailedAt;  // tag spells whose cast failed, and when
        ObjectGuid cachedCandidate;
        uint32 cachedAt = 0;
    };

    std::mutex stateLock;
    std::unordered_map<uint32, PullState> states;

    bool RoundingUp(Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = states.find(bot->GetGUID().GetCounter());
        return it != states.end() && it->second.ordered;
    }

    void BeginRoundUp(Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        PullState& state = states[bot->GetGUID().GetCounter()];
        state = PullState();
        state.ordered = true;
        state.orderedAt = getMSTime();
    }

    void EndRoundUp(Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        states.erase(bot->GetGUID().GetCounter());
    }

    // ---------------------------------------------------------------- helpers

    Unit* CurrentTarget(PlayerbotAI* botAI)
    {
        return botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    }

    uint32 SpellIdOf(PlayerbotAI* botAI, std::string const& name)
    {
        return botAI->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
    }

    Player* MasterOnMap(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !master->IsInWorld() || !master->IsInMap(bot) || !master->IsAlive())
            return nullptr;
        return master;
    }

    bool HasHostileTarget(Player* bot, PlayerbotAI* botAI)
    {
        Unit* target = CurrentTarget(botAI);
        return target && target->IsAlive() && target->IsInMap(bot) && bot->IsValidAttackTarget(target);
    }

    // The core's leash radius (0: no leash).
    float LeashRadius()
    {
        return sWorld->getFloatConfig(CONFIG_CREATURE_LEASH_RADIUS);
    }

    // Where the core measures a creature's leash from (Creature::CanCreatureAttack): its idle movement's reset position, else its home.
    Position ResetPosition(Creature* creature)
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        MovementGenerator* idle = creature->GetMotionMaster()->GetMotionSlot(MOTION_SLOT_IDLE);
        if (idle && idle->GetResetPosition(x, y, z))
            return Position(x, y, z);
        return creature->GetHomePosition();
    }

    float Dist2d(Position const& a, Position const& b)
    {
        float const dx = a.GetPositionX() - b.GetPositionX();
        float const dy = a.GetPositionY() - b.GetPositionY();
        return std::sqrt(dx * dx + dy * dy);
    }

    // The creatures on the bot now: its living creature attackers on its map.
    std::vector<Creature*> PulledMobs(Player* bot)
    {
        std::vector<Creature*> mobs;
        for (Unit* attacker : bot->getAttackers())
            if (attacker && attacker->IsAlive() && attacker->IsInMap(bot))
                if (Creature* creature = attacker->ToCreature())
                    mobs.push_back(creature);
        return mobs;
    }

    bool InCombatWithBot(Creature* creature, Player* bot)
    {
        return creature->IsInCombatWith(bot) || creature->GetVictim() == bot;
    }

    bool IsSkinnable(Creature* creature)
    {
        CreatureTemplate const* info = creature->GetCreatureTemplate();
        return info->SkinLootId && info->GetRequiredLootSkill() == SKILL_SKINNING;
    }

    // Another bot is on its way to this mob, or has just tagged it. Under stateLock.
    bool TakenByOther(Player* bot, Creature* creature, uint32 now)
    {
        for (auto const& [guid, state] : states)
        {
            if (guid == bot->GetGUID().GetCounter() || !state.ordered)
                continue;
            if (state.pending == creature->GetGUID() || (state.cachedCandidate == creature->GetGUID() && getMSTimeDiff(state.cachedAt, now) < CLAIM_MS))
                return true;
        }
        return false;
    }

    bool IsElite(Creature* creature)
    {
        uint32 const rank = creature->GetCreatureTemplate()->rank;
        return rank == CREATURE_ELITE_ELITE || rank == CREATURE_ELITE_RAREELITE || rank == CREATURE_ELITE_WORLDBOSS;
    }

    bool IsCandidate(Player* bot, Creature* creature, PullState const& state, uint32 now)
    {
        if (!creature->IsAlive() || creature->IsInEvadeMode() || creature->IsInCombat() || IsElite(creature))
            return false;
        if (!TofuBots::Controller::Viable(bot, creature) || TofuBots::Controller::HasReputation(creature) || TakenByOther(bot, creature, now))
            return false;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        Player* master = botAI ? botAI->GetMaster() : nullptr;
        if (!master || !creature->IsWithinDistInMap(master, MASTER_RANGE))
            return false;
        if (creature->GetLevel() > bot->GetLevel() + settings.maxLevelAbove)
            return false;
        if (!creature->GetCharmerOrOwnerGUID().IsEmpty() || (creature->hasLootRecipient() && !creature->isTappedBy(bot)))
            return false;
        auto skip = state.skippedAt.find(creature->GetGUID());
        if (skip != state.skippedAt.end() && getMSTimeDiff(skip->second, now) < SKIP_CANDIDATE_MS)
            return false;
        return bot->IsWithinLOSInMap(creature);
    }

    struct Tag
    {
        std::string spell;   // empty: auto attack
        float range = 0.0f;
    };

    // The first tag spell the bot can use now (known, off cooldown, enough power, not failed recently); auto attack when none.
    Tag PickTag(Player* bot, PlayerbotAI* botAI, PullState const& state, uint32 now)
    {
        for (std::string const& name : TagSpells(bot->getClass()))
        {
            auto failed = state.spellFailedAt.find(name);
            if (failed != state.spellFailedAt.end() && getMSTimeDiff(failed->second, now) < FAILED_SPELL_MS)
                continue;
            uint32 const spellId = SpellIdOf(botAI, name);
            if (!spellId || !bot->HasSpell(spellId) || bot->GetSpellHistory()->HasCooldown(spellId))
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info)
                continue;
            int32 const cost = info->CalcPowerCost(bot, info->GetSchoolMask());
            if (cost > 0 && info->PowerType < MAX_POWERS && int32(bot->GetPower(Powers(info->PowerType))) < cost)
                continue;
            return { name, info->GetMaxRange(false, bot) };
        }
        return { "", 0.0f };
    }

    // How far from a candidate the bot tags it: inside the spell's range, and inside the candidate's own leash limit.
    float TagDistance(Player* bot, Creature* target, Tag const& tag, float limit)
    {
        float dist = tag.spell.empty() ? bot->GetMeleeRange(target) - 0.5f : tag.range - RANGE_SLACK;
        if (limit > 0.0f)
            dist = std::min(dist, limit - 1.0f);
        return std::max(dist, 1.0f);
    }

    // Where the bot would stand to tag the target: where it is when already close enough, else the point tagDist short of the target on the line to it.
    Position TagPoint(Player* bot, Creature* target, float tagDist)
    {
        float const dist = bot->GetExactDist2d(target);
        if (dist <= tagDist)
            return bot->GetPosition();
        float const t = (dist - tagDist) / dist;
        float const x = bot->GetPositionX() + (target->GetPositionX() - bot->GetPositionX()) * t;
        float const y = bot->GetPositionY() + (target->GetPositionY() - bot->GetPositionY()) * t;
        float z = target->GetPositionZ();
        bot->UpdateAllowedPositionZ(x, y, z);
        return Position(x, y, z);
    }

    // True when standing at point keeps every pulled mob, and the candidate when given, inside (leash - margin) of its reset position.
    bool InsideLeashes(Position const& point, std::vector<Creature*> const& pulled, Creature* candidate, float limit)
    {
        if (limit <= 0.0f)
            return true;
        for (Creature* mob : pulled)
            if (Dist2d(point, ResetPosition(mob)) > limit)
                return false;
        return !candidate || Dist2d(point, ResetPosition(candidate)) <= limit;
    }

    float LeashLimit()
    {
        float const leash = LeashRadius();
        if (leash <= 0.0f)
            return 0.0f;
        return std::max(leash - settings.leashMargin, 5.0f);
    }

    // The nearest candidate the bot can tag without taking any pulled mob out of its leash; tag and point describe how.
    Creature* FindCandidate(Player* bot, PlayerbotAI* botAI, PullState const& state, uint32 now, Tag& tag, Position& point)
    {
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, settings.searchRange);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, units, check);
        Cell::VisitObjects(bot, searcher, settings.searchRange);

        tag = PickTag(bot, botAI, state, now);
        float const limit = LeashLimit();
        std::vector<Creature*> const pulled = PulledMobs(bot);

        bool const skinner = TofuBots::Jobs::Of(bot) == TofuBots::Jobs::Job::Gathering;
        Creature* best = nullptr;
        bool bestFirst = false;
        float bestDist = 0.0f;
        for (Unit* unit : units)
        {
            Creature* creature = unit->ToCreature();
            if (!creature || !IsCandidate(bot, creature, state, now))
                continue;
            float const dist = bot->GetExactDist2d(creature);
            bool const first = skinner && IsSkinnable(creature);
            if (best && (first == bestFirst ? dist >= bestDist : bestFirst))
                continue;
            Position const at = TagPoint(bot, creature, TagDistance(bot, creature, tag, limit));
            if (!InsideLeashes(at, pulled, creature, limit))
                continue;
            best = creature;
            bestFirst = first;
            bestDist = dist;
            point = at;
        }
        return best;
    }

    bool IsQuiet(PlayerbotAI* botAI)
    {
        for (BotState const engine : { BOT_STATE_COMBAT, BOT_STATE_NON_COMBAT })
            if (botAI->HasStrategy("passive", engine) || botAI->HasStrategy("pacifist", engine))
                return true;
        return false;
    }

    bool FollowsMaster(PlayerbotAI* botAI) { return botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT) && !IsQuiet(botAI); }

    // The order still stands: the controller has the bot on it, or has not heard it yet.
    bool RoundUpHolds(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot->IsAlive() || !FollowsMaster(botAI))
            return false;
        if (TofuBots::Controller::OnTask(bot, Task::RoundUp))
            return true;
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = states.find(bot->GetGUID().GetCounter());
        return it != states.end() && getMSTimeDiff(it->second.orderedAt, getMSTime()) < ORDER_START_MS;
    }

    bool ReadyToPull(Player* bot)
    {
        // Above, not at: at the automatic threshold of Rest Up (BotRest.cpp, also 50%) the bot rests first.
        return bot->GetHealthPct() > settings.startPullHealthPct && (bot->GetMaxPower(POWER_MANA) == 0 || bot->GetPowerPct(POWER_MANA) > settings.startPullManaPct);
    }

    // True when a mob on the bot is outside its leash limit and its leash extension (and taunt) is about to run out.
    bool LeashAboutToBreak(Player* bot, std::vector<Creature*> const& pulled, float limit)
    {
        if (limit <= 0.0f)
            return false;
        time_t const now = GameTime::GetGameTime().count();
        for (Creature* mob : pulled)
        {
            if (Dist2d(bot->GetPosition(), ResetPosition(mob)) <= limit)
                continue;
            if (mob->HasTauntAura())
                continue;
            if (mob->GetLastLeashExtensionTime() + mob->GetLeashTimer() < now + EXTENSION_SLACK_S)
                return true;
        }
        return false;
    }

    // Updates the pull phase and the pending tag. Returns the candidate to tag now (nullptr when none); tag and point describe how. Called by the pull trigger and action on the bot's own tick.
    Creature* UpdatePull(Player* bot, PlayerbotAI* botAI, Tag& tag, Position& point)
    {
        uint32 const now = getMSTime();
        bool const resting = TofuBots::Rest::Resting(bot);
        std::lock_guard<std::mutex> guard(stateLock);
        auto const itr = states.find(bot->GetGUID().GetCounter());
        if (itr == states.end() || !itr->second.ordered)
            return nullptr;
        PullState& state = itr->second;

        // The pending tag: done when its mob is in combat with the bot, failed after PENDING_TAG_MS.
        bool pending = false;
        if (!state.pending.IsEmpty())
        {
            Creature* mob = ObjectAccessor::GetCreature(*bot, state.pending);
            if (mob && mob->IsAlive() && InCombatWithBot(mob, bot))
                state.pending.Clear();
            else if (!mob || !mob->IsAlive() || getMSTimeDiff(state.pendingAt, now) > PENDING_TAG_MS)
            {
                state.skippedAt[state.pending] = now;
                state.pending.Clear();
            }
            else
                pending = true;
        }

        bool const fighting = bot->IsInCombat();
        if (!fighting && !pending)
            state.phase = Phase::None;
        if (state.phase == Phase::Fighting)
            return nullptr;

        if (!bot->IsAlive() || resting || !FollowsMaster(botAI))
        {
            if (fighting)
                state.phase = Phase::Fighting;
            return nullptr;
        }

        std::vector<Creature*> const pulled = PulledMobs(bot);
        if (fighting)
        {
            float const limit = LeashLimit();
            bool stop = bot->GetHealthPct() <= settings.stopPullHealthPct || pulled.size() >= settings.maxPull || LeashAboutToBreak(bot, pulled, limit);
            for (Creature* mob : pulled)
                stop = stop || mob->IsInEvadeMode();
            if (stop)
            {
                state.phase = Phase::Fighting;
                return nullptr;
            }
        }
        else if (!pending && !ReadyToPull(bot))
            return nullptr;

        // Wait for the pending tag (or a cast in progress) before choosing the next mob.
        if (pending || bot->IsNonMeleeSpellCast(false))
            return nullptr;

        // Prune old skips.
        for (auto it = state.skippedAt.begin(); it != state.skippedAt.end();)
            it = getMSTimeDiff(it->second, now) >= SKIP_CANDIDATE_MS ? state.skippedAt.erase(it) : std::next(it);

        Creature* candidate = nullptr;
        if (!state.cachedCandidate.IsEmpty() && getMSTimeDiff(state.cachedAt, now) < CANDIDATE_CACHE_MS)
        {
            // Reuse the last search while it is fresh, if that mob still passes.
            Creature* cached = ObjectAccessor::GetCreature(*bot, state.cachedCandidate);
            if (cached && cached->IsInMap(bot) && IsCandidate(bot, cached, state, now))
            {
                float const limit = LeashLimit();
                tag = PickTag(bot, botAI, state, now);
                point = TagPoint(bot, cached, TagDistance(bot, cached, tag, limit));
                if (InsideLeashes(point, pulled, cached, limit))
                    candidate = cached;
            }
        }
        if (!candidate)
        {
            candidate = FindCandidate(bot, botAI, state, now, tag, point);
            state.cachedCandidate = candidate ? candidate->GetGUID() : ObjectGuid::Empty;
            state.cachedAt = now;
        }
        if (!candidate)
        {
            // Nothing more to pull: fight what is on the bot.
            if (fighting)
                state.phase = Phase::Fighting;
            return nullptr;
        }
        if (fighting)
            state.phase = Phase::Pulling;
        return candidate;
    }

    Phase PhaseOf(Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = states.find(bot->GetGUID().GetCounter());
        if (it == states.end())
            return Phase::None;
        if (!bot->IsInCombat() && it->second.pending.IsEmpty())
            return Phase::None;
        return it->second.phase;
    }

    void SetPending(Player* bot, ObjectGuid target)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto const itr = states.find(bot->GetGUID().GetCounter());
        if (itr == states.end())
            return;
        PullState& state = itr->second;
        state.pending = target;
        state.pendingAt = getMSTime();
        state.phase = Phase::Pulling;
    }

    void SpellFailed(Player* bot, std::string const& spell)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        if (auto const itr = states.find(bot->GetGUID().GetCounter()); itr != states.end())
            itr->second.spellFailedAt[spell] = getMSTime();
    }

    // ---------------------------------------------------------------- the job's helpers

    // The mob to attack when helping: the master's nearest attacker, else a group member's attacker within HELP_RANGE of the bot, else the bot's own.
    Unit* HelpTarget(Player* bot, Player* master)
    {
        auto nearest = [bot](Unit* around) -> Unit*
        {
            Unit* best = nullptr;
            float bestDist = 0.0f;
            for (Unit* attacker : around->getAttackers())
            {
                if (!attacker || !attacker->IsAlive() || !attacker->IsInMap(bot) || !bot->IsValidAttackTarget(attacker) || !bot->IsWithinLOSInMap(attacker))
                    continue;
                float const dist = around->GetExactDist(attacker);
                if (!best || dist < bestDist)
                {
                    best = attacker;
                    bestDist = dist;
                }
            }
            return best;
        };

        if (master)
            if (Unit* target = nearest(master))
                return target;
        if (Group* group = bot->GetGroup())
        {
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            {
                Player* member = ref->GetSource();
                if (!member || member == bot || member == master || !member->IsAlive() || !member->IsInMap(bot) || bot->GetExactDist(member) > HELP_RANGE)
                    continue;
                if (Unit* target = nearest(member))
                    return target;
            }
        }
        return NearestAttacker(bot);
    }

    // True when a bot on the job should be on foot fighting: knocked off in a fight, or its master on foot in one.
    bool WantsToHelp(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot->IsAlive() || bot->IsInFlight() || bot->GetVehicle())
            return false;
        if (!bot->IsMounted() && bot->IsInCombat())
            return true;
        Player* master = MasterOnMap(bot, botAI);
        return master && master->IsInCombat() && !TofuBots::Riding::MainRides(master);
    }

    // A mob attacking a group member other than the bot, within taunt range; victim receives that member.
    Unit* LooseMob(Player* bot, Player*& victim)
    {
        victim = nullptr;
        Group* group = bot->GetGroup();
        if (!group)
            return nullptr;
        Unit* best = nullptr;
        float bestDist = 0.0f;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == bot || !member->IsAlive() || !member->IsInMap(bot))
                continue;
            for (Unit* attacker : member->getAttackers())
            {
                if (!attacker || !attacker->IsAlive() || attacker->GetVictim() != member || !bot->IsValidAttackTarget(attacker) || !bot->IsWithinLOSInMap(attacker))
                    continue;
                float const dist = bot->GetExactDist(attacker);
                if (dist > TAUNT_RANGE || (best && dist >= bestDist))
                    continue;
                best = attacker;
                bestDist = dist;
                victim = member;
            }
        }
        return best;
    }

    bool SpellReady(Player* bot, PlayerbotAI* botAI, std::string const& name)
    {
        uint32 const spellId = SpellIdOf(botAI, name);
        return spellId && bot->HasSpell(spellId) && !bot->GetSpellHistory()->HasCooldown(spellId);
    }

    // ---------------------------------------------------------------- auras

    // The aura the bot should have now, or "" when it should leave its aura alone.
    std::string WantedAura(Player* bot, Mode mode)
    {
        bool const onFoot = !bot->IsMounted();
        if (mode == Mode::Job)
            return (onFoot && bot->IsInCombat()) ? "devotion aura" : "crusader aura";
        if (mode == Mode::RoundUp)
            return (onFoot && bot->IsInCombat()) ? "retribution aura" : "crusader aura";
        return "";
    }

    // The aura spell to cast now (0 when none): known, missing, and castable in the bot's mount state.
    uint32 AuraToCast(Player* bot, PlayerbotAI* botAI, Mode mode, std::string& name)
    {
        name = WantedAura(bot, mode);
        if (name.empty() || !bot->IsAlive() || bot->IsNonMeleeSpellCast(false) || bot->IsInFlight())
            return 0;
        uint32 const spellId = SpellIdOf(botAI, name);
        if (!spellId || !bot->HasSpell(spellId) || bot->HasAura(spellId))
            return 0;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || (bot->IsMounted() && !info->HasAttribute(SPELL_ATTR0_ALLOW_WHILE_MOUNTED)))
            return 0;
        return spellId;
    }

    // ---------------------------------------------------------------- triggers

    // A trigger whose IsActive is a function of the bot.
    class GatheringTrigger : public Trigger
    {
    public:
        using Predicate = bool (*)(Player*, PlayerbotAI*);

        GatheringTrigger(PlayerbotAI* botAI, std::string const& name, Predicate predicate, uint32 interval = 1) : Trigger(botAI, name, interval), predicate(predicate) {}

        bool IsActive() override { return bot && predicate(bot, botAI); }

    private:
        Predicate predicate;
    };

    bool MountActive(Player* bot, PlayerbotAI* botAI)
    {
        Mode const mode = ModeFor(bot);
        if (mode == Mode::Off || !bot->IsStandState() || HasHostileTarget(bot, botAI))
            return false;
        // On the job it stays on foot while its master fights on foot.
        if (mode == Mode::Job && WantsToHelp(bot, botAI))
            return false;
        // Rounding up it stays on foot while a tag is on the way, and below the start thresholds, where it rests.
        if (mode == Mode::RoundUp && (PhaseOf(bot) != Phase::None || !ReadyToPull(bot) || TofuBots::Rest::Resting(bot)))
            return false;
        return !MountsToCast(bot, botAI).empty();
    }

    bool AuraActive(Player* bot, PlayerbotAI* botAI)
    {
        std::string name;
        return AuraToCast(bot, botAI, ModeFor(bot), name) != 0;
    }

    bool HelpActive(Player* bot, PlayerbotAI* botAI)
    {
        if (ModeFor(bot) != Mode::Job || !WantsToHelp(bot, botAI))
            return false;
        if (!bot->IsMounted() && HasHostileTarget(bot, botAI))
            return false;
        return HelpTarget(bot, MasterOnMap(bot, botAI)) != nullptr;
    }

    bool TauntActive(Player* bot, PlayerbotAI* botAI)
    {
        if (ModeFor(bot) != Mode::Job || bot->IsMounted() || !bot->IsInCombat() || bot->IsNonMeleeSpellCast(false))
            return false;
        Player* victim = nullptr;
        if (!LooseMob(bot, victim))
            return false;
        return SpellReady(bot, botAI, "hand of reckoning") || SpellReady(bot, botAI, "righteous defense");
    }

    bool FuryActive(Player* bot, PlayerbotAI* botAI)
    {
        if (ModeFor(bot) != Mode::Job || bot->IsMounted() || !bot->IsInCombat() || bot->IsNonMeleeSpellCast(false))
            return false;
        return SpellReady(bot, botAI, "righteous fury") && !botAI->HasAura("righteous fury", bot);
    }

    bool PullActive(Player* bot, PlayerbotAI* botAI)
    {
        Tag tag;
        Position point;
        return UpdatePull(bot, botAI, tag, point) != nullptr;
    }

    bool EngageActive(Player* bot, PlayerbotAI* botAI)
    {
        if (ModeFor(bot) != Mode::RoundUp || !bot->IsAlive() || bot->IsMounted() || !bot->IsInCombat())
            return false;
        if (PhaseOf(bot) == Phase::Pulling || HasHostileTarget(bot, botAI))
            return false;
        return NearestAttacker(bot) != nullptr;
    }

    // ---------------------------------------------------------------- actions

    class TofuGatheringMountAction : public Action
    {
    public:
        TofuGatheringMountAction(PlayerbotAI* botAI) : Action(botAI, A_MOUNT) {}

        bool isUseful() override { return MountActive(bot, botAI); }

        bool Execute(Event /*event*/) override { return MountNow(bot, botAI) != 0; }
    };

    class TofuGatheringAuraAction : public Action
    {
    public:
        TofuGatheringAuraAction(PlayerbotAI* botAI) : Action(botAI, A_AURA) {}

        bool Execute(Event /*event*/) override
        {
            std::string name;
            if (!AuraToCast(bot, botAI, ModeFor(bot), name))
                return false;
            return botAI->CastSpell(name, bot);
        }
    };

    // Off the mount and onto the mob that most needs taking off the group.
    class TofuGatheringHelpAction : public AttackAction
    {
    public:
        TofuGatheringHelpAction(PlayerbotAI* botAI) : AttackAction(botAI, A_HELP) {}

        bool Execute(Event /*event*/) override
        {
            Unit* target = HelpTarget(bot, MasterOnMap(bot, botAI));
            if (!target)
                return false;
            TofuBots::Riding::GetOff(bot);
            return Attack(target);
        }
    };

    class TofuGatheringTauntAction : public Action
    {
    public:
        TofuGatheringTauntAction(PlayerbotAI* botAI) : Action(botAI, A_TAUNT) {}

        bool Execute(Event /*event*/) override
        {
            Player* victim = nullptr;
            Unit* mob = LooseMob(bot, victim);
            if (!mob)
                return false;
            if (SpellReady(bot, botAI, "hand of reckoning") && botAI->CastSpell("hand of reckoning", mob))
                return true;
            return victim && SpellReady(bot, botAI, "righteous defense") && botAI->CastSpell("righteous defense", victim);
        }
    };

    class TofuGatheringFuryAction : public Action
    {
    public:
        TofuGatheringFuryAction(PlayerbotAI* botAI) : Action(botAI, A_FURY) {}

        bool Execute(Event /*event*/) override { return botAI->CastSpell("righteous fury", bot); }
    };

    // Walks or rides to the tag point of the next candidate, then gets off and tags it.
    class TofuGatheringPullAction : public MovementAction
    {
    public:
        TofuGatheringPullAction(PlayerbotAI* botAI) : MovementAction(botAI, A_PULL) {}

        bool Execute(Event /*event*/) override
        {
            // Auto attack from a melee tag stops once that mob is on the bot.
            if (Unit* victim = bot->GetVictim())
                if (Creature* mob = victim->ToCreature())
                    if (InCombatWithBot(mob, bot))
                        bot->AttackStop();

            Tag tag;
            Position point;
            Creature* target = UpdatePull(bot, botAI, tag, point);
            if (!target)
                return false;

            float const tagDist = TagDistance(bot, target, tag, LeashLimit());
            bool const inReach = bot->GetExactDist2d(target) <= tagDist + 0.5f && bot->IsWithinLOSInMap(target);
            if (!inReach)
            {
                // Out of combat, ride there.
                if (!bot->IsMounted() && !bot->IsInCombat() && bot->IsStandState() && MountNow(bot, botAI))
                    return true;
                return MoveTo(target->GetMapId(), point.GetPositionX(), point.GetPositionY(), point.GetPositionZ(), false, false, false, false, MovementPriority::MOVEMENT_COMBAT);
            }

            TofuBots::Riding::GetOff(bot);

            if (tag.spell.empty())
            {
                // No spell ready: one swing (auto attack) puts it on the bot.
                if (!bot->IsWithinMeleeRange(target))
                    return MoveTo(target, 0.0f, MovementPriority::MOVEMENT_COMBAT);
                bot->SetSelection(target->GetGUID());
                bot->Attack(target, true);
                SetPending(bot, target->GetGUID());
                return true;
            }

            uint32 const spellId = SpellIdOf(botAI, tag.spell);
            SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
            if (info && info->CalcCastTime(bot) > 0 && bot->isMoving())
                bot->StopMoving();
            if (botAI->CastSpell(tag.spell, target))
            {
                SetPending(bot, target->GetGUID());
                return true;
            }
            SpellFailed(bot, tag.spell);
            return false;
        }
    };

    class TofuGatheringEngageAction : public AttackAction
    {
    public:
        TofuGatheringEngageAction(PlayerbotAI* botAI) : AttackAction(botAI, A_ENGAGE) {}

        bool Execute(Event /*event*/) override
        {
            Unit* target = NearestAttacker(bot);
            return target && Attack(target);
        }
    };

    class TofuGatheringCommandAction : public Action
    {
    public:
        TofuGatheringCommandAction(PlayerbotAI* botAI) : Action(botAI, ACT_COMMAND) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!master || master == bot || event.getOwner() != master || !TofuBots::IsClientPlayer(master))
                return false;
            if (bot->getClass() != CLASS_PALADIN)
            {
                botAI->TellMaster("Only paladins can gather.");
                return true;
            }
            if (!TofuBots::IsOwnBot(bot))
            {
                botAI->TellMaster("I cannot gather.");
                return true;
            }

            std::string const param = event.getParam();
            bool const on = TofuBots::Jobs::Of(bot) == TofuBots::Jobs::Job::Gathering;
            if (param.empty())
            {
                TofuBotReport::Say(bot, on ? "Gathering on" : "Gathering off");
                return true;
            }
            if (param == "off")
            {
                if (on)
                    TofuBots::Jobs::Set(bot, botAI, TofuBots::Jobs::Job::Normal);
                TofuBotReport::Say(bot, "Gathering off");
                return true;
            }
            if (param != "on")
            {
                botAI->TellMaster("Use: gathering on or gathering off. To pull mobs: round up.");
                return true;
            }
            TofuBots::Jobs::Set(bot, botAI, TofuBots::Jobs::Job::Gathering);
            TofuBotReport::Say(bot, "Gathering on");
            return true;
        }
    };

    class TofuRoundUpCommandAction : public Action
    {
    public:
        TofuRoundUpCommandAction(PlayerbotAI* botAI) : Action(botAI, ACT_ROUND_COMMAND) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!master || master == bot || event.getOwner() != master || !TofuBots::IsClientPlayer(master) || !TofuBots::IsOwnBot(bot))
                return false;
            if (std::string const why = Refusal(); !why.empty())
            {
                TofuBotReport::Say(bot, "Cannot round up, " + why);
                return true;
            }
            if (!RoundingUp(bot))
            {
                TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Count);
                TofuBots::Controller::StopOtherTasks(bot, botAI);
            }
            BeginRoundUp(bot);
            ApplyGathering(bot, botAI);
            TofuBotReport::Say(bot, "Rounding up", TofuBots::Jobs::Of(bot) == TofuBots::Jobs::Job::Gathering ? "skinnable first" : "");
            return true;
        }

    private:
        std::string Refusal()
        {
            if (!TofuBots::Controller::Live(bot))
                return "not possible here";
            if (!bot->IsAlive())
                return "dead";
            if (bot->GetVehicle() || bot->IsInFlight())
                return "on a vehicle or a flight path";
            if (IsQuiet(botAI))
                return "on Passive or Pacifist";
            if (!FollowsMaster(botAI))
                return "not on Follow";
            return "";
        }
    };

    // ---------------------------------------------------------------- multiplier

    class TofuGatheringMultiplier : public Multiplier
    {
    public:
        TofuGatheringMultiplier(PlayerbotAI* botAI, std::string const& name, Mode mode) : Multiplier(botAI, name), mode(mode) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;

            std::string const name = action->getName();
            if (name.rfind("tofu gathering ", 0) == 0)
                return 1.0f;
            if (NEVER.count(name) || LOOT_ACTIONS.count(name) || PALADIN_AURAS.count(name))
                return 0.0f;

            bool const mounted = bot->IsMounted();
            // Also on the way to a target its stance picked itself.
            bool const fighting = bot->IsInCombat() || TofuBots::Controller::PickedItself(bot, CurrentTarget(botAI));

            if (FOOD.count(name))
                return 0.0f;
            if (name == "tank assist" && (mode == Mode::RoundUp || mounted))
                return 0.0f;
            if (mounted && REACH.count(name))
                return 0.0f;

            bool const pulling = mode == Mode::RoundUp && PhaseOf(bot) == Phase::Pulling;
            if (pulling && (REACH.count(name) || name == "follow"))
                return 0.0f;

            // Attacks (auto attack included: MeleeAction is an AttackAction) only on foot in a fight, and not while pulling.
            if ((mounted || !fighting || pulling) && dynamic_cast<AttackAction*>(action))
                return 0.0f;

            if (CastSpellAction* cast = dynamic_cast<CastSpellAction*>(action))
            {
                if (mounted)
                    return 0.0f;
                Unit* target = cast->GetTarget();
                bool const onOther = target && target != bot;
                if (pulling && onOther)
                    return 0.0f;
                if (!fighting && onOther && (target->IsInCombat() || bot->IsValidAttackTarget(target)))
                    return 0.0f;
            }
            return 1.0f;
        }

    private:
        Mode mode;
    };

    // ---------------------------------------------------------------- strategies

    class TofuGatheringStrategyBase : public Strategy
    {
    public:
        TofuGatheringStrategyBase(PlayerbotAI* botAI, std::string const& name, Mode mode) : Strategy(botAI), name(name), mode(mode) {}

        std::string const getName() override { return name; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(T_AURA, { NextAction(A_AURA, ACTION_HIGH + 7.0f) }));
            // Above stock follow; false in combat (no mounting there).
            triggers.push_back(new TriggerNode(T_MOUNT, { NextAction(A_MOUNT, ACTION_MOVE + 7.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuGatheringMultiplier(botAI, mode == Mode::RoundUp ? MULTIPLIER_ROUND_UP : MULTIPLIER_JOB, mode));
        }

    private:
        std::string name;
        Mode mode;
    };

    class TofuGatheringJobStrategy : public TofuGatheringStrategyBase
    {
    public:
        TofuGatheringJobStrategy(PlayerbotAI* botAI) : TofuGatheringStrategyBase(botAI, JOB, Mode::Job) {}

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            TofuGatheringStrategyBase::InitTriggers(triggers);
            triggers.push_back(new TriggerNode(T_HELP, { NextAction(A_HELP, ACTION_RAID + 1.0f) }));
            triggers.push_back(new TriggerNode(T_FURY, { NextAction(A_FURY, ACTION_HIGH + 6.0f) }));
            triggers.push_back(new TriggerNode(T_TAUNT, { NextAction(A_TAUNT, ACTION_HIGH + 5.0f) }));
            triggers.push_back(new TriggerNode("tank assist", { NextAction("tank assist", 50.0f) }));
        }
    };

    class TofuRoundUpStrategy : public TofuGatheringStrategyBase
    {
    public:
        TofuRoundUpStrategy(PlayerbotAI* botAI) : TofuGatheringStrategyBase(botAI, ROUND_UP, Mode::RoundUp) {}

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            TofuGatheringStrategyBase::InitTriggers(triggers);
            // The pull runs in both engines: the first tag out of combat, the rest in combat. Above the spec rotation and reach melee, below emergencies.
            triggers.push_back(new TriggerNode(T_PULL, { NextAction(A_PULL, ACTION_RAID + 1.0f) }));
            triggers.push_back(new TriggerNode(T_ENGAGE, { NextAction(A_ENGAGE, ACTION_RAID) }));
        }
    };

    // On every player-owned bot of every class, in both engines: the commands.
    class TofuGatheringToggleStrategy : public Strategy
    {
    public:
        TofuGatheringToggleStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return TOGGLE_STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(COMMAND, { NextAction(ACT_COMMAND, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(ROUND_COMMAND, { NextAction(ACT_ROUND_COMMAND, ACTION_PASSTHROUGH) }));
        }
    };

    // ---------------------------------------------------------------- registration

    class ToggleStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        ToggleStrategyContext()
        {
            creators[TOGGLE_STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuGatheringToggleStrategy(botAI); };
        }
    };

    class ToggleTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        ToggleTriggerContext()
        {
            creators[COMMAND] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, COMMAND); };
            creators[ROUND_COMMAND] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, ROUND_COMMAND); };
        }
    };

    class ToggleActionContext : public NamedObjectContext<Action>
    {
    public:
        ToggleActionContext()
        {
            creators[ACT_COMMAND] = [](PlayerbotAI* botAI) -> Action* { return new TofuGatheringCommandAction(botAI); };
            creators[ACT_ROUND_COMMAND] = [](PlayerbotAI* botAI) -> Action* { return new TofuRoundUpCommandAction(botAI); };
        }
    };

    class GatheringStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        GatheringStrategyContext()
        {
            creators[JOB] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuGatheringJobStrategy(botAI); };
            creators[ROUND_UP] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuRoundUpStrategy(botAI); };
        }
    };

    class GatheringTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        GatheringTriggerContext()
        {
            creators[T_MOUNT] = [](PlayerbotAI* botAI) -> Trigger* { return new GatheringTrigger(botAI, T_MOUNT, MountActive, MOUNT_CHECK_INTERVAL_MS); };
            creators[T_AURA] = [](PlayerbotAI* botAI) -> Trigger* { return new GatheringTrigger(botAI, T_AURA, AuraActive); };
            creators[T_HELP] = [](PlayerbotAI* botAI) -> Trigger* { return new GatheringTrigger(botAI, T_HELP, HelpActive); };
            creators[T_TAUNT] = [](PlayerbotAI* botAI) -> Trigger* { return new GatheringTrigger(botAI, T_TAUNT, TauntActive); };
            creators[T_FURY] = [](PlayerbotAI* botAI) -> Trigger* { return new GatheringTrigger(botAI, T_FURY, FuryActive); };
            creators[T_PULL] = [](PlayerbotAI* botAI) -> Trigger* { return new GatheringTrigger(botAI, T_PULL, PullActive); };
            creators[T_ENGAGE] = [](PlayerbotAI* botAI) -> Trigger* { return new GatheringTrigger(botAI, T_ENGAGE, EngageActive); };
        }
    };

    class GatheringActionContext : public NamedObjectContext<Action>
    {
    public:
        GatheringActionContext()
        {
            creators[A_MOUNT] = [](PlayerbotAI* botAI) -> Action* { return new TofuGatheringMountAction(botAI); };
            creators[A_AURA] = [](PlayerbotAI* botAI) -> Action* { return new TofuGatheringAuraAction(botAI); };
            creators[A_HELP] = [](PlayerbotAI* botAI) -> Action* { return new TofuGatheringHelpAction(botAI); };
            creators[A_TAUNT] = [](PlayerbotAI* botAI) -> Action* { return new TofuGatheringTauntAction(botAI); };
            creators[A_FURY] = [](PlayerbotAI* botAI) -> Action* { return new TofuGatheringFuryAction(botAI); };
            creators[A_PULL] = [](PlayerbotAI* botAI) -> Action* { return new TofuGatheringPullAction(botAI); };
            creators[A_ENGAGE] = [](PlayerbotAI* botAI) -> Action* { return new TofuGatheringEngageAction(botAI); };
        }
    };

    void AppendToggleStrategy(std::string& list)
    {
        if (list.find(TOGGLE_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += TOGGLE_ENTRY;
    }

    template <class Ctx>
    void RegisterToggleIn()
    {
        Ctx::sharedStrategyContexts.Add(new ToggleStrategyContext());
        Ctx::sharedTriggerContexts.Add(new ToggleTriggerContext());
        Ctx::sharedActionContexts.Add(new ToggleActionContext());
        Ctx::sharedStrategyContexts.Add(new GatheringStrategyContext());
        Ctx::sharedTriggerContexts.Add(new GatheringTriggerContext());
        Ctx::sharedActionContexts.Add(new GatheringActionContext());
    }
}

class TofuBotGathering_WorldScript : public WorldScript
{
public:
    TofuBotGathering_WorldScript() : WorldScript("TofuBotGathering_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        bool const enabled = registered ? settings.enable : false;
        LoadSettings();
        // Registration happens once at startup; .reload config cannot turn the feature on after that.
        if (registered && !enabled)
            settings.enable = false;
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (registered)
        {
            if (appended)
                AppendAll();
            return;
        }
        registered = true;
        if (!settings.enable)
            return;

        RegisterToggleIn<WarriorAiObjectContext>();
        RegisterToggleIn<PaladinAiObjectContext>();
        RegisterToggleIn<DruidAiObjectContext>();
        RegisterToggleIn<DKAiObjectContext>();
        RegisterToggleIn<HunterAiObjectContext>();
        RegisterToggleIn<MageAiObjectContext>();
        RegisterToggleIn<PriestAiObjectContext>();
        RegisterToggleIn<RogueAiObjectContext>();
        RegisterToggleIn<ShamanAiObjectContext>();
        RegisterToggleIn<WarlockAiObjectContext>();

        TofuBots::Jobs::Register(TofuBots::Jobs::Job::Gathering, { [](Player* bot) { return settings.enable && IsGatheringBot(bot); }, [](Player* bot, PlayerbotAI* botAI) { ApplyGathering(bot, botAI); }, [](Player* bot, PlayerbotAI* botAI) { return !WantsToHelp(bot, botAI); } });
        TofuBots::Controller::RegisterTask(Task::RoundUp, RoundingUp, [](Player* bot, PlayerbotAI* botAI) { EndRoundUp(bot); ApplyGathering(bot, botAI); });

        AppendAll();
        appended = true;
        LOG_INFO("module", "TofuBotsAdjustments: gathering (paladins) and round up (every class) enabled (search {} yards, leash margin {} yards, at most {} mobs, stop pulling at {}% health, start at {}% health and {}% mana).", settings.searchRange, settings.leashMargin, settings.maxPull, settings.stopPullHealthPct, settings.startPullHealthPct, settings.startPullManaPct);
    }

private:
    static void AppendAll()
    {
        AppendToggleStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendToggleStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

    bool registered = false;
    bool appended = false;
};

class TofuBotGathering_PlayerScript : public PlayerScript
{
public:
    TofuBotGathering_PlayerScript() : PlayerScript("TofuBotGathering_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override { if (player)
            EndRoundUp(player); }
};

void AddSC_tofubots_gathering()
{
    new TofuBotGathering_WorldScript();
    new TofuBotGathering_PlayerScript();
}
