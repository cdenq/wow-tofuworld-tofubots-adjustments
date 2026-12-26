/*
 * mod-tofubots-adjustments (Tofu Worldview): the controller (Chris, 2026-12-22, live since 2026-12-24): for each bot of a player it works out which behavior the model (BotModel.h) has it in, from the world and the master's commands (BotCommandTable.h), writes every change with its cause to Server.log, and at mode 2 makes the bot follow it.
 *
 * Who: altbots, class bots, and autonomous alts while grouped with their player, each by its own key (TofuBotsAdjustments.Controller.AltBots, .ClassBots, .AutonomousAlts: 0 off, 1 log only, 2 live; reloads). Not in battlegrounds and arenas. At 0 and 1 the bots fight and eat as before.
 *
 * Every CHECK_MS on the bot's own update (Tick): the master's lines heard since the last check are read through the table and obeyed, then the world is read into Facts and looked at.
 *   - In a fight (Reactive: the bot itself or its pet; Defensive and up: also a group member within STANCE_RANGE, or his pet): it damaged an enemy or cast a spell on it that causes aggro (SpellInfo::HasInitialAggro; Hunter's Mark does not), or an enemy damaged it (a hit absorbed whole counts) or cast any harmful spell on it. Being chased is not enough (Chris, 2026-12-24). The hooks note it per member (Member); it counts until that enemy is dead, gone, or out of the fight. Once a bot is in Combat, whatever has one of them as a threat counts too, so adds are fought.
 *   - Targets of their own (Aggressive, Belligerent, Driven; SearchTargets): within PICK_RANGE of the master on Follow, within STANCE_RANGE of the bot on Guard and Stay, in line of sight, inside the leash, attackable; never a critter or a training dummy. Aggressive takes every hostile one, Belligerent also the others but no neutral creature of a faction players have a reputation with (town guards), Driven only creatures the bot or its master needs for a quest (BotQuestMobs.h). The job makes no difference. Raid icons mean nothing.
 *   - No fight in the air, more than FOLLOW_LEASH from the master on Follow, or on the way back to him (Fight::Recalling).
 *
 * Live, on top:
 *   - Gate (multiplier "tofu controller", both engines): outside Combat nothing that starts a fight runs, whatever stock strategy asks for it; in Combat the stock class strategies fight. Stock "eat" and "drink" never run (BotRest.cpp), but for a Hardcore alt below its rest threshold.
 *   - Entering Combat: stock picks among the group's attackers; what it does not pick itself (a target of its own, Reactive's enemy, an enemy player) the controller attacks (Engage). Leaving it: the bot drops a target that is still alive.
 *   - Tasks: a fight ends the task, with one report; a task the model has ended and today's code still runs is stopped after LEFTOVER_MS.
 *   - Stance: kept by the controller and written to the strategies "passive", "pacifist", and "grind" when they differ, so a stock strategy reset does not lose it. It starts at Defensive.
 *   - Automatic Rest Up: sent in Default, within STANCE_RANGE of the master on Follow, not on Passive.
 *   - Automatic Loot Nearby (BotLoot.cpp): sent in Default, not on Passive. The stock loot actions never run.
 *   - In a vehicle the stock tactics decide.
 *   - Round Up (BotGathering.cpp) is a task that fights by itself: no gate but the meals, and no Engage.
 *
 * Threads: hooks and chat run on other threads than the bot, so they only leave notes in its Inbox. Everything else in Watch is touched by the bot's own update alone.
 */

#include "BotController.h"

#include "Battleground.h"
#include "BattlegroundWS.h"
#include "CellImpl.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "Unit.h"

#include "Action.h"
#include "AiObjectContext.h"
#include "AttackAction.h"
#include "AttackersValue.h"
#include "BattleGroundTactics.h"
#include "ChatFilter.h"
#include "ChooseTargetActions.h"
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "FollowActions.h"
#include "GenericSpellActions.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "Multiplier.h"
#include "PaladinAiObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "UseItemAction.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotAutoBehaviors.h"
#include "BotCommandTable.h"
#include "BotFight.h"
#include "BotJobs.h"
#include "BotLoot.h"
#include "BotOrderedCast.h"
#include "BotOrders.h"
#include "BotQuestMobs.h"
#include "BotRest.h"
#include "BotRiding.h"
#include "BotRoles.h"
#include "BotStances.h"
#include "BotTools.h"
#include "TofuBattleDirector.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    using namespace TofuBots::Model;

    constexpr uint32 CHECK_MS = 500;
    constexpr uint32 SEARCH_MS = 1000;            // how often a stance with targets of its own looks for one
    constexpr float STANCE_RANGE = 30.0f;         // yards from the bot (Chris, 2026-12-22)
    constexpr float PICK_RANGE = 40.0f;           // yards from the master, on Follow, for targets of its own (Chris, 2026-12-24)
    constexpr float FIGHT_RANGE = 100.0f;         // a fight it is in goes on this far
    constexpr float FOLLOW_LEASH = 100.0f;        // yards from the master
    constexpr uint32 TASK_START_MS = 5000;        // an order may take this long to begin
    constexpr uint32 ENEMY_KEEP_MS = 5000;        // an enemy counts this long after the last blow without being in the fight
    constexpr uint32 TARGET_GONE_MS = 3000;       // an ordered target may be out of reach this long
    constexpr uint32 DIFFERS_MS = 3000;           // today's code must differ this long before it is logged
    constexpr size_t MAX_NOTES = 32;
    constexpr size_t MAX_ENEMIES = 32;
    constexpr uint32 LIVE = 2;
    constexpr uint32 ENGAGE_WAIT_MS = 1500;       // stock picks among the group's attackers first
    constexpr uint32 ENGAGE_AGAIN_MS = 1000;
    constexpr uint32 LEFTOVER_MS = 3000;
    constexpr uint32 REST_AGAIN_MS = 3000;        // from the start of one automatic rest to the next

    std::string const STRATEGY_NAME = "tofu controller"; // strategy and multiplier
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const ENGAGE = "tofu controller engage";

    struct Settings
    {
        uint32 altBots = 0;
        uint32 classBots = 0;
        uint32 autonomousAlts = 0;
        bool Any() const { return altBots || classBots || autonomousAlts; }
    };

    std::atomic<uint32> altBotsMode{ 0 };
    std::atomic<uint32> classBotsMode{ 0 };
    std::atomic<uint32> autonomousAltsMode{ 0 };
    std::atomic<bool> warsongOn{ false }; // also in Warsong Gulch

    Settings LoadSettings()
    {
        Settings s;
        s.altBots = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Controller.AltBots", 0);
        s.classBots = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Controller.ClassBots", 0);
        s.autonomousAlts = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Controller.AutonomousAlts", 0);
        altBotsMode = s.altBots;
        classBotsMode = s.classBots;
        autonomousAltsMode = s.autonomousAlts;
        warsongOn = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Controller.WarsongGulch", false);
        return s;
    }

    bool AnyOn() { return altBotsMode || classBotsMode || autonomousAltsMode; }

    // The one test of whether the controller has a bot: its mode, 0 when it does not.
    uint32 ModeOf(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return 0;
        switch (TofuBots::GetBotType(bot))
        {
            case TofuBots::BotType::AltBot:
                return altBotsMode;
            case TofuBots::BotType::AddclassBot:
                return classBotsMode;
            case TofuBots::BotType::AutonomousAlt:
                return TofuBots::IsOwnBot(bot) ? autonomousAltsMode.load() : 0;
            default:
                return 0;
        }
    }

    // ---------------------------------------------------------------- Warsong Gulch

    // The bot's player is in the same Warsong Gulch, so it obeys him there as everywhere (Chris, 2026-12-25). Any other battleground or arena is left to the stock tactics.
    bool ObeysInBattleground(Player* bot, PlayerbotAI* botAI)
    {
        Battleground* bg = bot->GetBattleground();
        return warsongOn && bg && bg->GetBgTypeID(true) == BATTLEGROUND_WS && botAI->GetMaster()->GetBattleground() == bg;
    }

    constexpr float SCORE_RANGE = 25.0f; // where the stock tactics see our flag from

    // It has the enemy flag, and ours is at home and near.
    bool MayScore(Player* bot, BattlegroundWS* bg)
    {
        TeamId const team = bot->GetTeamId();
        if (bg->GetStatus() != STATUS_IN_PROGRESS || bg->GetFlagPickerGUID(bg->GetOtherTeamId(team)) != bot->GetGUID() || bg->GetFlagState(team) != BG_WS_FLAG_STATE_ON_BASE)
            return false;
        GameObject* flag = bg->GetBGObject(team == TEAM_ALLIANCE ? BG_WS_OBJECT_A_FLAG : BG_WS_OBJECT_H_FLAG);
        return flag && flag->isSpawned() && bot->IsWithinDistInMap(flag, SCORE_RANGE);
    }

    // The stock tactics for the flags walk the bot and pick its targets on their own, so none runs. Told by class, because their names in the engine are not those they are registered with. Nothing for an action that is none of them.
    std::optional<float> WarsongGate(Player* bot, Action* action)
    {
        Battleground* bg = bot->GetBattleground();
        if (!bg || bg->GetBgTypeID(true) != BATTLEGROUND_WS)
            return std::nullopt;
        // "check flag" walks a carrier the last steps to our flag and scores. Following would call it back on every step.
        if (dynamic_cast<BGTactics*>(action))
            return action->getName() == "check flag" && MayScore(bot, static_cast<BattlegroundWS*>(bg)) ? 1.0f : 0.0f;
        if (dynamic_cast<WsgSupportAttackAction*>(action) || dynamic_cast<WsgRegroupAction*>(action) || dynamic_cast<AttackEnemyFlagCarrierAction*>(action))
            return 0.0f;
        if (dynamic_cast<FollowAction*>(action) && MayScore(bot, static_cast<BattlegroundWS*>(bg)))
            return 0.0f;
        return std::nullopt;
    }

    // A battleground gives its bots no anchor.
    void FollowUnlessAnchored(PlayerbotAI* botAI)
    {
        for (char const* anchor : { "follow", "stay", "hold ground" })
            if (botAI->HasStrategy(anchor, BOT_STATE_NON_COMBAT))
                return;
        botAI->ChangeStrategy("+follow", BOT_STATE_NON_COMBAT);
    }

    // ---------------------------------------------------------------- per bot

    struct HeardLine
    {
        std::string text;
        ObjectGuid target; // what the master had targeted
        bool whisper = false;
        uint32 ms = 0; // heard at
    };

    struct Inbox
    {
        std::mutex lock;
        std::vector<HeardLine> lines;
    };

    struct Watch
    {
        Inbox inbox;
        std::atomic<bool> live{ false };       // read by other threads

        // The bot's own thread only from here on.
        uint32 checkMs = 0;
        bool known = false;                    // the settings were read once
        State state;
        std::optional<Stance> logStance;       // "set stance": this stance in the log instead of the bot's own
        ObjectGuid orderTarget;
        uint32 orderGoneMs = 0;
        uint32 taskMs = 0;                     // the order was given
        bool taskSeen = false;                 // it has run
        std::array<bool, static_cast<size_t>(Task::Count)> leftover{}; // tasks the model has ended and today's code still runs
        uint32 searchMs = 0;
        bool hostileFound = false;
        bool neutralFound = false;
        bool questFound = false;
        ObjectGuid pick;                       // the last target it picked itself
        std::string enemy;                     // who the last answer was about, for the log
        ObjectGuid enemyGuid;                  // and for Engage
        Stance want = Stance::Defensive;       // live: the stance the bot is kept on
        uint32 noTargetMs = 0;                 // live, in Combat: without a target since then
        uint32 engageMs = 0;
        uint32 leftoverMs = 0;                 // live: the last change of behavior
        uint32 restMs = 0;                     // live: the last automatic rest began
        uint32 differsMs = 0;
        bool differsTold = false;
        bool calledOff = false;                // the last command that decides about a quest item or spell on order was not that order itself
        bool paused = false;                   // in a battleground or arena
    };

    std::mutex watchLock;
    std::unordered_map<ObjectGuid, std::shared_ptr<Watch>> watches;
    std::atomic<bool> watching{ false }; // any at all, for the hooks

    std::shared_ptr<Watch> Find(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(watchLock);
        auto it = watches.find(guid);
        return it == watches.end() ? nullptr : it->second;
    }

    std::shared_ptr<Watch> FindOrAdd(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(watchLock);
        std::shared_ptr<Watch>& watch = watches[guid];
        if (!watch)
            watch = std::make_shared<Watch>();
        watching = true;
        return watch;
    }

    // ---------------------------------------------------------------- who fights whom

    struct Enemy
    {
        ObjectGuid guid;
        uint32 lastMs = 0;
        bool sure = false; // a blow, or a spell on the member; else only a spell the member cast, which counts once it brought the enemy into the fight
    };

    // A group member of a watched bot (players and bots alike), and the enemies it or its pet exchanged blows or spells with. Written by the hooks, read by every bot of its group.
    struct Member
    {
        std::mutex lock;
        std::vector<Enemy> enemies;
    };

    std::shared_mutex memberLock;
    std::unordered_map<ObjectGuid, std::shared_ptr<Member>> members;

    std::shared_ptr<Member> FindMember(ObjectGuid guid)
    {
        std::shared_lock<std::shared_mutex> guard(memberLock);
        auto it = members.find(guid);
        return it == members.end() ? nullptr : it->second;
    }

    std::shared_ptr<Member> FindOrAddMember(ObjectGuid guid)
    {
        if (std::shared_ptr<Member> known = FindMember(guid))
            return known;
        std::unique_lock<std::shared_mutex> guard(memberLock);
        std::shared_ptr<Member>& member = members[guid];
        if (!member)
            member = std::make_shared<Member>();
        return member;
    }

    void DropMember(ObjectGuid guid)
    {
        std::unique_lock<std::shared_mutex> guard(memberLock);
        members.erase(guid);
    }

    // side: the member or something of his. Any thread.
    void NoteEnemyOf(Unit* side, Unit* enemy, bool sure)
    {
        if (!side || !enemy || side == enemy)
            return;
        Player* player = side->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (!player || player == enemy->GetCharmerOrOwnerPlayerOrPlayerItself())
            return;
        std::shared_ptr<Member> const member = FindMember(player->GetGUID());
        if (!member)
            return;
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(member->lock);
        auto it = std::find_if(member->enemies.begin(), member->enemies.end(), [enemy](Enemy const& known) { return known.guid == enemy->GetGUID(); });
        if (it != member->enemies.end())
        {
            it->lastMs = now;
            it->sure = it->sure || sure;
        }
        else if (member->enemies.size() < MAX_ENEMIES)
            member->enemies.push_back({ enemy->GetGUID(), now, sure });
    }

    void Drop(ObjectGuid guid)
    {
        bool last = false;
        {
            std::lock_guard<std::mutex> guard(watchLock);
            watches.erase(guid);
            last = watches.empty();
            watching = !last;
        }
        if (!last)
            return;
        std::unique_lock<std::shared_mutex> guard(memberLock);
        members.clear();
    }

    struct TaskHooks
    {
        bool (*running)(Player*) = nullptr;
        TofuBots::Controller::StopTask stop = nullptr;
        bool job = false;
    };

    std::array<TaskHooks, static_cast<size_t>(Task::Count)> taskHooks{}; // set on the first world tick, before any bot is in the world

    bool Runs(Player* bot, Task task)
    {
        auto const running = taskHooks[static_cast<size_t>(task)].running;
        return running && running(bot);
    }

    void Say(Player* bot, std::string const& text)
    {
        LOG_INFO("module", "TofuBotsAdjustments: controller: {}: {}", bot->GetName(), text);
    }

    // ---------------------------------------------------------------- reading the world

    bool HasEither(PlayerbotAI* botAI, char const* name) { return botAI->HasStrategy(name, BOT_STATE_NON_COMBAT) || botAI->HasStrategy(name, BOT_STATE_COMBAT); }

    Stance StanceOf(PlayerbotAI* botAI)
    {
        if (HasEither(botAI, "passive"))
            return Stance::Passive;
        if (HasEither(botAI, "pacifist"))
            return Stance::Pacifist;
        return botAI->HasStrategy("grind", BOT_STATE_NON_COMBAT) ? Stance::Aggressive : Stance::Defensive;
    }

    Anchor AnchorOf(PlayerbotAI* botAI)
    {
        if (botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return Anchor::Stay;
        return botAI->HasStrategy("hold ground", BOT_STATE_NON_COMBAT) && !botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT) ? Anchor::HoldGround : Anchor::Follow;
    }

    // Not from a seat that does not let it, and not in the air: it would fall to get at the enemy.
    bool MayFight(Player* bot, PlayerbotAI* botAI)
    {
        if (bot->IsInFlight() || (!bot->GetVehicle() && bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING)))
            return false;
        return !bot->GetVehicle() || botAI->IsInVehicle(false, false, true);
    }

    // Alive, here, attackable, not running home, and nothing stock refuses as a target (immune to all damage, claimed by a stranger, an unflagged player).
    bool CanFight(Player* bot, Unit* enemy)
    {
        if (!enemy || !enemy->IsInWorld() || !enemy->IsAlive() || !enemy->IsInMap(bot) || !bot->IsValidAttackTarget(enemy))
            return false;
        return AttackersValue::IsPossibleTarget(enemy, bot);
    }

    // Something the bot may attack that is on this unit, or has it on its threat list; nullptr when nothing is.
    Unit* ThreatOn(Player* bot, Unit* unit)
    {
        for (Unit* enemy : unit->getAttackers())
            if (CanFight(bot, enemy))
                return enemy;
        for (auto const& [guid, ref] : unit->GetThreatMgr().GetThreatenedByMeList())
            if (Unit* enemy = ref->GetOwner())
                if (CanFight(bot, enemy))
                    return enemy;
        return nullptr;
    }

    // The enemies this member (on the bot's map) is in a fight with, the ones that are over dropped.
    std::vector<ObjectGuid> EnemiesOf(Player* member, uint32 now)
    {
        std::vector<ObjectGuid> enemies;
        std::shared_ptr<Member> const notes = FindOrAddMember(member->GetGUID());
        Pet* pet = member->GetPet();
        std::lock_guard<std::mutex> guard(notes->lock);
        std::erase_if(notes->enemies, [&](Enemy const& known)
        {
            Unit* enemy = ObjectAccessor::GetUnit(*member, known.guid);
            bool const fresh = getMSTimeDiff(known.lastMs, now) <= ENEMY_KEEP_MS;
            if (!enemy || !enemy->IsAlive())
                return true;
            bool const inFight = enemy->IsInCombatWith(member) || (pet && enemy->IsInCombatWith(pet));
            if (!inFight && !fresh)
                return true;
            if (inFight || known.sure)
                enemies.push_back(known.guid);
            return false;
        });
        return enemies;
    }

    // The first of them the bot can fight. inFight: the bot is in Combat, where a mob that only has the member as a threat counts too.
    Unit* EnemyOf(Player* bot, Player* member, bool inFight, uint32 now)
    {
        for (ObjectGuid const guid : EnemiesOf(member, now))
            if (Unit* enemy = ObjectAccessor::GetUnit(*bot, guid); CanFight(bot, enemy) && bot->IsWithinDistInMap(enemy, FIGHT_RANGE))
                return enemy;
        if (!inFight)
            return nullptr;
        if (Unit* enemy = ThreatOn(bot, member))
            return enemy;
        Pet* pet = member->GetPet();
        return pet && pet->IsInWorld() && pet->IsAlive() && pet->IsInMap(bot) ? ThreatOn(bot, pet) : nullptr;
    }

    struct Found
    {
        Unit* enemy = nullptr;
        Unit* victim = nullptr;
    };

    // The fight of another group member near the bot.
    Found FightOfGroup(Player* bot, bool inFight, uint32 now)
    {
        Group* group = bot->GetGroup();
        if (!group)
            return {};
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == bot || !member->IsInWorld() || !member->IsAlive() || !member->IsInMap(bot))
                continue;
            // Before the range test, so the hooks note a member from the start.
            FindOrAddMember(member->GetGUID());
            if (!bot->IsWithinDistInMap(member, inFight ? FIGHT_RANGE : STANCE_RANGE))
                continue;
            if (Unit* enemy = EnemyOf(bot, member, inFight, now))
                return { enemy, member };
        }
        return {};
    }

    // Inside the leash of the anchor: near the master, near the spot, or already in reach.
    bool InLeash(Player* bot, PlayerbotAI* botAI, Anchor anchor, Unit* enemy)
    {
        float const reach = PlayerbotAI::IsRanged(bot) ? botAI->GetRange("spell") : sPlayerbotAIConfig.MeleeDistance;
        switch (anchor)
        {
            case Anchor::Follow:
                return enemy->IsWithinDistInMap(botAI->GetMaster(), FOLLOW_LEASH);
            case Anchor::HoldGround:
                return TofuBots::Stances::MayWalkTo(bot, botAI, enemy, reach);
            case Anchor::Stay:
                return bot->IsWithinDistInMap(enemy, reach);
        }
        return false;
    }

    TofuBots::Jobs::Hooks const& JobOf(Player* bot) { return TofuBots::Jobs::HooksOf(TofuBots::Jobs::Of(bot)); }

    void NoteEnemy(Watch& watch, Unit* enemy)
    {
        watch.enemy = enemy->GetName();
        watch.enemyGuid = enemy->GetGUID();
    }

    // No target for a stance to pick: a training dummy (by name, as stock AttackAnythingAction), or what a hit would free.
    bool LeftAlone(Unit* unit) { return unit->IsPolymorphed() || (!unit->GetCharmerOrOwnerPlayerOrPlayerItself() && unit->GetName().find("Dummy") != std::string::npos); }

    // What a stance with targets of its own starts on: the nearest one to the bot, on Belligerent a hostile one first.
    void SearchTargets(Player* bot, PlayerbotAI* botAI, Watch& watch)
    {
        watch.hostileFound = watch.neutralFound = watch.questFound = false;
        Stance const stance = watch.state.stance;
        Player* master = botAI->GetMaster();
        bool const nearMaster = watch.state.anchor == Anchor::Follow && master->IsInMap(bot);
        WorldObject* center = nearMaster ? static_cast<WorldObject*>(master) : bot;
        float const range = nearMaster ? PICK_RANGE : STANCE_RANGE;

        Unit* best = nullptr;
        bool bestHostile = false;
        float bestDistance = 0.0f;
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(center, bot, range);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(center, units, check);
        Cell::VisitObjects(center, searcher, range);
        for (Unit* unit : units)
        {
            bool const hostile = bot->IsHostileTo(unit);
            float const distance = bot->GetExactDistSq(unit);
            if (best && (stance == Stance::Belligerent && hostile != bestHostile ? bestHostile : distance >= bestDistance))
                continue;
            if (stance == Stance::Aggressive && !hostile)
                continue;
            if (stance == Stance::Driven)
            {
                Creature* creature = unit->ToCreature();
                if (!creature || LeftAlone(unit) || !CanFight(bot, unit))
                    continue;
                if (!TofuBots::QuestMobs::Needed(bot, creature) && !(master->IsInMap(bot) && TofuBots::QuestMobs::Needed(master, creature)))
                    continue;
            }
            else if (!TofuBots::Controller::Viable(bot, unit))
                continue;
            if (!InLeash(bot, botAI, watch.state.anchor, unit) || !bot->IsWithinLOSInMap(unit))
                continue;
            best = unit;
            bestHostile = hostile;
            bestDistance = distance;
        }
        if (!best)
            return;
        NoteEnemy(watch, best);
        watch.pick = best->GetGUID();
        (stance == Stance::Driven ? watch.questFound : bestHostile ? watch.hostileFound : watch.neutralFound) = true;
    }

    bool OrderTargetUp(Player* bot, PlayerbotAI* botAI, Watch& watch, uint32 now)
    {
        Player* master = botAI->GetMaster();
        if (!master->IsInMap(bot) || !bot->IsWithinDistInMap(master, FOLLOW_LEASH))
            return false;
        Unit* target = ObjectAccessor::GetUnit(*bot, watch.orderTarget);
        if (target && !target->IsAlive())
            return false;
        if (CanFight(bot, target))
        {
            watch.orderGoneMs = 0;
            return true;
        }
        if (!watch.orderGoneMs)
            watch.orderGoneMs = std::max<uint32>(now, 1);
        return getMSTimeDiff(watch.orderGoneMs, now) < TARGET_GONE_MS;
    }

    bool TaskHolds(Player* bot, Watch& watch, uint32 now)
    {
        if (watch.state.task == Task::None)
            return false;
        if (watch.state.task == Task::Moment)
            return TofuBots::OrderedCast::Holds(bot); // "selfcast" with a cast time
        if (Runs(bot, watch.state.task))
        {
            watch.taskSeen = true;
            return true;
        }
        return !watch.taskSeen && getMSTimeDiff(watch.taskMs, now) < TASK_START_MS;
    }

    // ---------------------------------------------------------------- the log

    std::string SettingsText(State const& state) { return std::string(Name(state.stance)) + ", " + Name(state.anchor) + (state.ignoring ? ", Ignoring" : ""); }

    void Changed(Player* bot, Watch& watch, Task before, Change const& change, std::string const& detail);

    // ---------------------------------------------------------------- live

    // How a report names a task: "Fishing".
    std::string TaskText(Task task)
    {
        for (Row const& row : COMMANDS)
            if (row.task == task)
                return std::string(row.taskName.empty() ? row.name : row.taskName);
        return "";
    }

    // The strategies that carry a stance: Reactive is none of them, and every stance with targets of its own is "grind" (what stock does in a battleground or with the controller off; live, the gate stops stock's own search). Every name rebuilds an engine, so only differences are written.
    void WriteStance(PlayerbotAI* botAI, Stance stance)
    {
        auto write = [botAI](BotState engine, char const* name, bool on)
        {
            if (botAI->HasStrategy(name, engine) != on)
                botAI->ChangeStrategy(std::string(on ? "+" : "-") + name, engine);
        };
        for (BotState const engine : { BOT_STATE_COMBAT, BOT_STATE_NON_COMBAT })
        {
            write(engine, "passive", stance == Stance::Passive);
            write(engine, "pacifist", stance == Stance::Pacifist);
        }
        write(BOT_STATE_NON_COMBAT, "grind", PicksItself(stance));
    }

    // The stance a button's line asks for: TofuBot sends a "co" and an "nc" line, and only "nc" tells Defensive from Aggressive. Read from the line, because a bot that casts carries it out later.
    Stance PressedStance(std::string const& text, Stance now)
    {
        auto has = [&text](char const* part) { return text.find(part) != std::string::npos; };
        if (has("+passive"))
            return Stance::Passive;
        if (has("+pacifist"))
            return Stance::Pacifist;
        if (has("+grind") || text == "grind")
            return Stance::Aggressive;
        if (has("-grind"))
            return Stance::Defensive;
        return (now == Stance::Passive && has("-passive")) || (now == Stance::Pacifist && has("-pacifist")) ? Stance::Defensive : now;
    }

    // The stance of a live bot: the one last asked for, written back when a stock strategy reset lost it.
    Stance KeepStance(PlayerbotAI* botAI, Watch const& watch)
    {
        WriteStance(botAI, watch.want);
        return watch.want;
    }

    // What cut a task short, for the report, where nothing else says so. Jobs say themselves that a movement command or another order stopped them (BotTools.cpp), and Stop answers for every task.
    char const* Interruption(Cause cause, bool job)
    {
        switch (cause)
        {
            case Cause::Attacked:
            case Cause::GroupAttacked:
                return "attacked";
            case Cause::AttackOrder:
                return "attack order";
            case Cause::Died:
                return "died";
            case Cause::Movement:
                return job ? nullptr : "movement command";
            case Cause::TaskOrder:
                return job ? nullptr : "another order";
            case Cause::QuietStance:
                return job ? nullptr : "stance";
            default:
                return nullptr;
        }
    }

    // What a change of behavior does to the bot at once. Every task that is cut short is told to the master (Chris, 2026-12-26), but for the rests and loot runs the bot begins by itself, which are silent.
    void Act(Player* bot, PlayerbotAI* botAI, Watch& watch, Task before, Change const& change)
    {
        // One action each, and they go on in a fight: a bot in Combat casts and fights on.
        if (before == Task::QuestItem || before == Task::Mark || before == Task::Tag)
        {
            if (change.to == Behavior::Combat)
                watch.leftover[static_cast<size_t>(before)] = false;
            else if (char const* why = Interruption(change.cause, false); why && before == Task::QuestItem && watch.state.task != before && watch.taskSeen)
                TofuBotReport::Say(bot, change.endedTask + " interrupted, " + why);
            return;
        }
        TaskHooks const& hooks = taskHooks[static_cast<size_t>(before)];
        char const* const why = Interruption(change.cause, hooks.job);
        if (!why || !change.interrupted || before == Task::None || before == Task::Moment || watch.state.task == before)
            return;
        bool const silent = (before == Task::Resting && TofuBots::Rest::Silent(bot)) || (before == Task::Looting && TofuBots::Loot::Silent(bot));
        bool const runs = Runs(bot, before);
        if (runs && hooks.stop)
        {
            hooks.stop(bot, botAI);
            watch.leftover[static_cast<size_t>(before)] = false;
        }
        // Some tasks have ended themselves by now: a job when its bot dies, a round-up when its command is over.
        if ((runs || (watch.taskSeen && (change.cause == Cause::Died || !hooks.job))) && !silent && before != Task::QuestGiver) // the errand has a report of its own
            TofuBotReport::Say(bot, change.endedTask + " interrupted, " + why);
    }

    // A task the model ended and the bot still runs, such as one it was told to leave by a movement command.
    void EndLeftovers(Player* bot, PlayerbotAI* botAI, Watch& watch, uint32 now)
    {
        if ((watch.state.behavior != Behavior::Default && watch.state.behavior != Behavior::Specialized) || getMSTimeDiff(watch.leftoverMs, now) < LEFTOVER_MS)
            return;
        for (size_t i = 1; i < watch.leftover.size(); ++i)
            if (watch.leftover[i] && taskHooks[i].stop && static_cast<Task>(i) != watch.state.task)
            {
                taskHooks[i].stop(bot, botAI);
                watch.leftover[i] = false;
            }
    }

    Unit* CurrentTarget(PlayerbotAI* botAI) { return botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get(); }

    // In Combat: puts the bot on the enemy when stock has not picked one. Healers choose for themselves, and Pacifist never attacks.
    void Engage(Player* bot, PlayerbotAI* botAI, Watch& watch, Facts const& facts, uint32 now)
    {
        State const& state = watch.state;
        if (state.ordered || state.stance <= Stance::Pacifist || !facts.mayFight || bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
            return;
        Unit* target = CurrentTarget(botAI);
        bool const reactive = state.stance == Stance::Reactive;
        auto isMine = [bot, now](Unit* enemy)
        {
            std::vector<ObjectGuid> const mine = EnemiesOf(bot, now);
            return std::find(mine.begin(), mine.end(), enemy->GetGUID()) != mine.end() || enemy->GetVictim() == bot || enemy->GetVictim() == bot->GetPet();
        };
        bool const fits = target && target->IsAlive() && (!reactive || isMine(target));
        if (fits)
        {
            watch.noTargetMs = 0;
            return;
        }
        // A job may ride on through the group's fights, never past a target the stance picked.
        if (auto const ridesOn = JobOf(bot).ridesOn; ridesOn && (facts.provoked || facts.groupAttacked) && ridesOn(bot, botAI))
            return;
        if (!watch.noTargetMs)
            watch.noTargetMs = std::max<uint32>(now, 1);
        bool const stockPicks = !reactive && facts.groupAttacked;
        if (stockPicks && (facts.healer || getMSTimeDiff(watch.noTargetMs, now) < ENGAGE_WAIT_MS))
            return;
        if (watch.engageMs && getMSTimeDiff(watch.engageMs, now) < ENGAGE_AGAIN_MS)
            return;
        watch.engageMs = std::max<uint32>(now, 1);
        botAI->DoSpecificAction(ENGAGE, Event(), true);
    }

    // Out of Combat: lets go of a living target. A dead one is left to stock, which loots it. Mark, Tag, and casts on order are no fights.
    void StayOutOfFights(Player* bot, PlayerbotAI* botAI, Watch& watch)
    {
        if (bot->GetVehicle() || TofuBots::Orders::Attacking(bot) || watch.state.task == Task::Mark || watch.state.task == Task::Tag)
            return;
        Unit* target = CurrentTarget(botAI);
        if (!bot->GetVictim() && !(target && target->IsAlive() && botAI->GetState() == BOT_STATE_COMBAT))
            return;
        TofuBots::Fight::StopFighting(bot, botAI);
        botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
        if (botAI->GetState() == BOT_STATE_COMBAT)
            botAI->ChangeEngine(BOT_STATE_NON_COMBAT);
    }

    // A task that fights by itself sits down between two fights as one of its own steps, whatever the switch says: it could not go on without.
    void RestInTask(Player* bot, Watch& watch, uint32 now)
    {
        if (!TofuBots::Rest::Low(bot) || !TofuBots::Rest::MayRest(bot) || TofuBots::Rest::Resting(bot) || TofuBots::Rest::FailedLately(bot) || bot->duel)
            return;
        if (watch.restMs && getMSTimeDiff(watch.restMs, now) < REST_AGAIN_MS)
            return;
        watch.restMs = std::max<uint32>(now, 1);
        TofuBots::Rest::StartSilently(bot);
    }

    // Low, and nothing keeps it from the automatic Rest Up. Until it has rested, no stance picks a target.
    bool WantsRest(Player* bot, PlayerbotAI* botAI, State const& state)
    {
        if (state.stance == Stance::Passive || !TofuBots::Rest::Low(bot) || !TofuBots::Rest::MayRest(bot) || bot->duel)
            return false;
        if (TofuBots::Fight::Recalling(bot) || TofuBots::Tools::Working(bot) || TofuBots::Rest::FailedLately(bot) || !TofuBots::AutoBehaviors::RestsByItself(bot))
            return false;
        return state.anchor != Anchor::Follow || bot->IsWithinDistInMap(botAI->GetMaster(), STANCE_RANGE);
    }

    // The automatic behavior Rest Up: the same order, given silently.
    void RestIfLow(Player* bot, PlayerbotAI* botAI, Watch& watch, uint32 now)
    {
        State& state = watch.state;
        if (state.behavior != Behavior::Default || !WantsRest(bot, botAI, state))
            return;
        if (watch.restMs && getMSTimeDiff(watch.restMs, now) < REST_AGAIN_MS)
            return;
        watch.restMs = std::max<uint32>(now, 1);
        TofuBots::Rest::StartSilently(bot);
        Command command;
        command.kind = Kind::TaskOrder;
        command.name = "Rest Up";
        command.task = Task::Resting;
        command.taskName = TaskText(Task::Resting);
        Obeyed const obeyed = Obey(state, command, Facts());
        watch.taskMs = now;
        watch.taskSeen = true;
        watch.leftover[static_cast<size_t>(Task::Resting)] = false;
        if (obeyed.change)
            Changed(bot, watch, Task::None, *obeyed.change, "automatic Rest Up");
    }

    // The automatic behavior Loot Nearby: the same order, given silently, for corpses and needed quest objects.
    void LootIfAny(Player* bot, PlayerbotAI* botAI, Watch& watch, uint32 now)
    {
        State& state = watch.state;
        if (state.behavior != Behavior::Default || state.stance == Stance::Passive || bot->duel || TofuBots::Fight::Recalling(bot) || TofuBots::Tools::Working(bot))
            return;
        if (!TofuBots::AutoBehaviors::LootsByItself(bot) || !TofuBots::Loot::StartSilently(bot, botAI))
            return;
        Command command;
        command.kind = Kind::TaskOrder;
        command.name = "Loot Nearby";
        command.task = Task::Looting;
        command.taskName = TaskText(Task::Looting);
        Obeyed const obeyed = Obey(state, command, Facts());
        watch.taskMs = now;
        watch.taskSeen = true;
        watch.leftover[static_cast<size_t>(Task::Looting)] = false;
        if (obeyed.change)
            Changed(bot, watch, Task::None, *obeyed.change, "automatic Loot Nearby");
    }

    // 0 for an action the model does not allow the bot now, else 1.
    float Gate(Player* bot, PlayerbotAI* botAI, Action* action)
    {
        if (!watching)
            return 1.0f;
        std::shared_ptr<Watch> const watch = Find(bot->GetGUID());
        if (!watch || !watch->live)
            return 1.0f;
        std::string const name = action->getName();
        if (bot->InBattleground())
            if (std::optional<float> const answer = WarsongGate(bot, action))
                return *answer;
        if (name == "eat" || name == "drink")
            return TofuAutonomousAlt::IsHardcore(bot) && bot->GetHealthPct() < TofuAutonomousAlt::GetSettings().hardcoreRestHealthPct ? 1.0f : 0.0f;
        // Looting is a task of its own (BotLoot.cpp), by order or by the switch.
        if (name == "loot" || name == "move to loot" || name == "open loot" || name == "add all loot" || name == "add gathering loot")
            return 0.0f;
        // In a vehicle the stock tactics decide, seats that do not let the bot itself fight included.
        // A cast on order is finished first: no step, spell, item, or attack of the bot's own breaks it.
        bool const typed = name == "use" || name == "open items" || name == "go"; // stock chat commands the table does not know
        if (TofuBots::OrderedCast::Holds(bot) && !typed && name != TofuBots::OrderedCast::QUEST_JOB_ACTION && !TofuBots::Fight::IsCommand(action))
            if (dynamic_cast<MovementAction*>(action) || dynamic_cast<CastSpellAction*>(action) || dynamic_cast<UseItemAction*>(action))
                return 0.0f;
        if (bot->duel || bot->GetVehicle() || TofuBots::Orders::Attacking(bot) || TofuBots::Fight::IsCommand(action))
            return 1.0f;
        // The controller's own targets take the place of stock "grind" and "pvp".
        if (name == "attack anything" || name == "attack enemy player")
            return 0.0f;
        State const& state = watch->state;
        if (FightsItself(state.task))
            return 1.0f;
        if (state.behavior == Behavior::Combat)
            return state.stance == Stance::Reactive && TofuBots::Fight::PicksTarget(action) ? 0.0f : 1.0f;
        if (TofuBots::Fight::StartsFight(bot, botAI, action))
            return 0.0f;
        // Reactive leaves friends in a fight alone until it is hit itself, heals included.
        if (state.stance == Stance::Reactive)
            if (CastSpellAction* cast = dynamic_cast<CastSpellAction*>(action))
                if (Unit* target = cast->GetTarget(); target && target != bot && target->IsInCombat())
                    return 0.0f;
        return 1.0f;
    }

    class TofuControllerMultiplier : public Multiplier
    {
    public:
        TofuControllerMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, STRATEGY_NAME) {}

        float GetValue(Action* action) override { return action && bot ? Gate(bot, botAI, action) : 1.0f; }
    };

    class TofuControllerEngageAction : public AttackAction
    {
    public:
        TofuControllerEngageAction(PlayerbotAI* botAI) : AttackAction(botAI, ENGAGE) {}

        bool Execute(Event /*event*/) override
        {
            verbose = false;
            std::shared_ptr<Watch> const watch = Find(bot->GetGUID());
            Unit* enemy = watch ? ObjectAccessor::GetUnit(*bot, watch->enemyGuid) : nullptr;
            // Stock drops a polymorphed target at once, and a hit would break the spell.
            if (!CanFight(bot, enemy) || enemy->IsPolymorphed())
                return false;
            // Gathering has stock's dismounting off (BotGathering.cpp).
            if (bot->IsMounted() && TofuBots::Jobs::Of(bot) == TofuBots::Jobs::Job::Gathering)
                TofuBots::Riding::GetOff(bot);
            return Attack(enemy);
        }
    };

    class TofuControllerStrategy : public Strategy
    {
    public:
        TofuControllerStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuControllerMultiplier(botAI)); }
    };

    class TofuControllerStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuControllerStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuControllerStrategy(botAI); }; }
    };

    class TofuControllerActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuControllerActionContext() { creators[ENGAGE] = [](PlayerbotAI* botAI) -> Action* { return new TofuControllerEngageAction(botAI); }; }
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
        Ctx::sharedStrategyContexts.Add(new TofuControllerStrategyContext());
        Ctx::sharedActionContexts.Add(new TofuControllerActionContext());
    }

    // Notes a change: forgets what belonged to the behavior left, and writes the line.
    void Changed(Player* bot, Watch& watch, Task before, Change const& change, std::string const& detail)
    {
        if (before != Task::None && before != Task::Moment && watch.state.task != before)
            watch.leftover[static_cast<size_t>(before)] = Runs(bot, before) && !(watch.live && taskHooks[static_cast<size_t>(before)].job); // live, a job ends itself (BotTools.h); what still runs then is its own end, such as the sell trip after "stop fishing"
        watch.differsMs = 0;
        watch.differsTold = false;
        watch.leftoverMs = getMSTime();
        watch.noTargetMs = 0;
        watch.engageMs = 0;
        if (watch.live)
            Act(bot, GET_PLAYERBOT_AI(bot), watch, before, change);

        std::string text = std::string(Name(change.from)) + " -> " + Name(change.to);
        if (change.to == Behavior::Specialized)
            text += " (" + watch.state.taskName + ")";
        text += std::string(": ") + Name(change.cause);
        if (!detail.empty())
            text += ", " + detail;
        text += " [" + SettingsText(watch.state) + "].";
        if (!change.endedTask.empty())
            text += " " + change.endedTask + (change.interrupted ? " interrupted." : watch.taskSeen || before == Task::Moment ? " over." : " never began.");
        Say(bot, text);
    }

    // Passive or Pacifist asked for by a bot that is on it already and fights on an attack order: Tick sees no new stance, so the fight is called off here.
    void CallOffFight(Player* bot, Watch& watch, Stance asked, Facts const& facts, std::string const& detail)
    {
        State& state = watch.state;
        if (asked > Stance::Pacifist || state.stance != asked || state.behavior != Behavior::Combat)
            return;
        Command command;
        command.kind = Kind::SetStance;
        command.stance = asked;
        if (Obeyed const obeyed = Obey(state, command, facts); obeyed.change)
            Changed(bot, watch, Task::None, *obeyed.change, detail);
    }

    void Hear(Player* bot, PlayerbotAI* botAI, Watch& watch, HeardLine const& line, Facts const& facts, uint32 now)
    {
        std::string text = line.text;
        CompositeChatFilter filter(botAI);
        text = filter.Filter(text);
        if (Tidy(text).empty())
            return; // "@tank ..." and the like, for others
        std::optional<Command> command = Classify(text);
        if (!command)
        {
            if (line.whisper)
                Say(bot, "heard '" + text + "': not in the command table.");
            return;
        }

        State& state = watch.state;
        Task const before = state.task;
        std::string detail = "'" + Tidy(text) + "'";
        std::string kind;
        switch (command->kind)
        {
            case Kind::SetStance:
            {
                kind = "setting";
                bool const named = Tidy(text).rfind("set stance", 0) == 0;
                if (watch.live && named)
                {
                    CallOffFight(bot, watch, *command->stance, facts, detail);
                    TofuBots::Controller::SetStance(bot, botAI, *command->stance);
                    TofuBotReport::Say(bot, Name(*command->stance));
                    return;
                }
                watch.logStance = named ? command->stance : std::nullopt;
                watch.want = PressedStance(Tidy(text), watch.want);
                if (watch.live)
                    CallOffFight(bot, watch, watch.want, facts, detail);
                command->stance.reset(); // Tick takes it from the bot's strategies, or from logStance: the buttons send two lines, and the bot acts on them a moment later
                break;
            }
            case Kind::SetAnchor:
                kind = "setting";
                if (!watch.live)
                    watch.logStance.reset();
                break;
            case Kind::SetMount:
            case Kind::SetOther:
                kind = "setting";
                break;
            case Kind::Attack:
            {
                kind = "order";
                bool const marked = text.find("rti") != std::string::npos;
                Unit* target = marked ? botAI->GetAiObjectContext()->GetValue<Unit*>("rti target")->Get() : ObjectAccessor::GetUnit(*bot, line.target);
                if (facts.alive && facts.mayFight && !CanFight(bot, target))
                {
                    Say(bot, "order " + command->name + ": no target it can attack, so nothing changes.");
                    return;
                }
                if (target)
                {
                    watch.orderTarget = target->GetGUID();
                    watch.orderGoneMs = 0;
                    detail += " on " + target->GetName();
                }
                break;
            }
            case Kind::TaskOrder:
            case Kind::OneAction:
            case Kind::PickOne:
            case Kind::WhileDead:
                kind = "order";
                break;
            case Kind::End:
            case Kind::Control:
                kind = "control";
                break;
        }

        Obeyed const obeyed = Obey(state, *command, facts);
        switch (obeyed.refusal)
        {
            case Refusal::CannotFight:
                Say(bot, "order " + command->name + ": refused, its seat does not let it fight.");
                return;
            case Refusal::Dead:
                Say(bot, "order " + command->name + ": refused, it is dead.");
                return;
            case Refusal::Alive:
                Say(bot, "order " + command->name + ": refused, it is not dead.");
                return;
            case Refusal::None:
                break;
        }
        if (watch.live)
        {
            // An order given before this line, and never the one that this line gives.
            if (command->kind == Kind::SetAnchor || command->kind == Kind::End || command->kind == Kind::Attack || command->kind == Kind::TaskOrder || command->kind == Kind::OneAction)
            {
                TofuBots::OrderedCast::CallOff(bot, line.ms);
                watch.calledOff = command->kind != Kind::OneAction;
            }
            if (Tidy(text) == "reset" || Tidy(text) == "reset botai")
                TofuBots::Controller::StopEverything(bot, botAI, line.ms);
        }
        if (!obeyed.change)
        {
            // The second half of a button, or a stance: Tick writes the new stance.
            if (command->kind == Kind::SetStance || Tidy(text).rfind("co ", 0) == 0)
                return;
            std::string const why = command->kind == Kind::PickOne ? "for one bot, the others go on" : command->kind == Kind::OneAction ? "one action, it fights on" : command->kind == Kind::WhileDead ? "it stays dead until it revives" : "no change of behavior";
            Say(bot, kind + " " + command->name + ": " + why + " (" + Name(state.behavior) + ").");
            return;
        }
        Changed(bot, watch, before, *obeyed.change, kind + " " + command->name + " " + detail);
        if (state.behavior == Behavior::Specialized)
        {
            watch.taskMs = now;
            watch.taskSeen = false;
            // The same task again: it is not a leftover any more.
            watch.leftover[static_cast<size_t>(state.task)] = false;
        }
    }

    // A task that runs without an order the model heard: the bot picked for a mark or tag, or an order from before the first check.
    void SeeTasks(Player* bot, Watch& watch, uint32 now)
    {
        for (size_t i = 1; i < static_cast<size_t>(Task::Count); ++i)
        {
            Task const task = static_cast<Task>(i);
            bool const runs = Runs(bot, task);
            if (!runs)
            {
                watch.leftover[i] = false;
                continue;
            }
            if (watch.leftover[i] || watch.state.behavior != Behavior::Default)
                continue;
            Command command;
            command.kind = Kind::TaskOrder;
            command.task = task;
            for (Row const& row : COMMANDS)
                if (row.task == task)
                {
                    command.name = std::string(row.name);
                    command.taskName = TaskText(task);
                    break;
                }
            Facts facts;
            Obeyed const obeyed = Obey(watch.state, command, facts);
            watch.taskMs = now;
            watch.taskSeen = true;
            if (obeyed.change)
                Changed(bot, watch, Task::None, *obeyed.change, "it is on it already");
        }
    }

    // Where today's code does something else for DIFFERS_MS, once until they agree again.
    void Compare(Player* bot, PlayerbotAI* botAI, Watch& watch, uint32 now)
    {
        Unit* target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
        bool const fights = botAI->GetState() == BOT_STATE_COMBAT && target && target->IsAlive();
        bool const inFight = watch.state.behavior == Behavior::Combat;
        std::string differs;
        if (inFight && !fights && watch.state.stance != Stance::Pacifist)
            differs = "today it does not fight, the model has it in Combat (" + watch.enemy + ").";
        else if (!inFight && fights)
            differs = "today it fights " + target->GetName() + ", the model has it in " + Name(watch.state.behavior) + ".";
        else
            for (size_t i = 1; i < watch.leftover.size() && differs.empty(); ++i)
                if (watch.leftover[i] && watch.state.behavior == Behavior::Default)
                    differs = "today it goes on with a task the model has ended.";
        if (differs.empty())
        {
            watch.differsMs = 0;
            watch.differsTold = false;
            return;
        }
        if (!watch.differsMs)
            watch.differsMs = std::max<uint32>(now, 1);
        if (watch.differsTold || getMSTimeDiff(watch.differsMs, now) < DIFFERS_MS)
            return;
        watch.differsTold = true;
        Say(bot, "DIFFERS: " + differs + " [" + SettingsText(watch.state) + "]");
    }

    bool HasLines(Watch& watch)
    {
        std::lock_guard<std::mutex> guard(watch.inbox.lock);
        return !watch.inbox.lines.empty();
    }

    void Tick(Player* bot, PlayerbotAI* botAI, Watch& watch)
    {
        uint32 const now = getMSTime();
        // A command is read at once, before the engine carries it out (this runs first in the bot's update): it may end a cast on order, and the gate would drop it.
        if (watch.checkMs && getMSTimeDiff(watch.checkMs, now) < CHECK_MS && !HasLines(watch))
            return;
        watch.checkMs = now;
        if (bot->IsBeingTeleported() || !botAI->GetMaster()->IsInWorld())
            return;

        std::vector<HeardLine> lines;
        {
            std::lock_guard<std::mutex> guard(watch.inbox.lock);
            lines.swap(watch.inbox.lines);
        }

        // Stock tactics run there (claude/todo/bot-behavior-model.md, Pinned), but in Warsong Gulch it goes on.
        bool const inBattleground = bot->InBattleground() || bot->InArena();
        if (inBattleground && !ObeysInBattleground(bot, botAI))
        {
            if (!watch.paused)
                Say(bot, "in a battleground or arena: the controller rests.");
            watch.paused = true;
            watch.live = false;
            watch.known = false;
            watch.state = State();
            return;
        }
        watch.paused = false;
        watch.live = ModeOf(bot, botAI) >= LIVE;
        if (inBattleground && watch.live)
            FollowUnlessAnchored(botAI);

        State& state = watch.state;
        state.ignoring = TofuReception::Ignoring(bot);
        if (!watch.known)
        {
            watch.known = true;
            state.stance = StanceOf(botAI);
            state.anchor = AnchorOf(botAI);
            Say(bot, std::string(watch.live ? "live. " : "watching, log only. ") + Name(state.behavior) + " [" + SettingsText(state) + "].");
        }

        Facts facts;
        facts.alive = bot->IsAlive();
        facts.mayFight = MayFight(bot, botAI);
        facts.healer = TofuBots::Roles::Of(bot) == TofuBots::Roles::Role::Healer;

        for (HeardLine const& line : lines)
            Hear(bot, botAI, watch, line, facts, now);

        // The settings as the strategies have them; live, the stance the controller keeps. A stance that a command changed ends a fight by the model's own rule.
        Stance const stance = watch.live ? KeepStance(botAI, watch) : watch.logStance.value_or(StanceOf(botAI));
        if (stance != state.stance)
        {
            Command command;
            command.kind = Kind::SetStance;
            command.stance = stance;
            Say(bot, std::string("stance ") + Name(state.stance) + " -> " + Name(stance) + (watch.logStance && !watch.live ? " (in this log only)." : "."));
            Task const before = state.task;
            if (Obeyed const obeyed = Obey(state, command, facts); obeyed.change)
                Changed(bot, watch, before, *obeyed.change, "");
            watch.searchMs = 0;
            watch.hostileFound = watch.neutralFound = watch.questFound = false;
        }
        state.anchor = AnchorOf(botAI);

        std::string detail;
        if (facts.alive)
        {
            bool const inFight = state.behavior == Behavior::Combat;
            if (Unit* enemy = EnemyOf(bot, bot, inFight, now))
            {
                facts.provoked = facts.groupAttacked = true;
                NoteEnemy(watch, enemy);
                detail = watch.enemy;
            }
            // Looked up on every stance, so the hooks know the group; Reactive and Passive do not answer it.
            if (Found const found = FightOfGroup(bot, inFight, now); found.enemy)
            {
                facts.groupAttacked = true;
                if (state.stance != Stance::Reactive && (!facts.provoked || state.stance == Stance::Pacifist))
                {
                    NoteEnemy(watch, found.enemy);
                    detail = watch.enemy + " and " + found.victim->GetName();
                }
            }
            // On its way back to the master, or too far from him: nothing holds it in a fight, and nothing starts one. A bot that ignores him was left behind on purpose, so it defends itself wherever it is, but it still picks no targets of its own there.
            bool const leftBehind = state.anchor == Anchor::Follow && botAI->GetMaster()->IsInMap(bot) && !bot->IsWithinDistInMap(botAI->GetMaster(), FOLLOW_LEASH);
            bool const away = TofuBots::Fight::Recalling(bot) || (leftBehind && !state.ignoring);
            if (away)
                facts.provoked = facts.groupAttacked = false;
            bool const picks = !away && !leftBehind && PicksItself(state.stance) && facts.mayFight && !facts.provoked && !facts.groupAttacked && !state.ordered && state.behavior != Behavior::Specialized && !(watch.live && WantsRest(bot, botAI, state));
            if (!picks)
                watch.hostileFound = watch.neutralFound = watch.questFound = false;
            else if (!watch.searchMs || getMSTimeDiff(watch.searchMs, now) >= SEARCH_MS)
            {
                watch.searchMs = now;
                SearchTargets(bot, botAI, watch);
            }
            facts.hostileInRange = watch.hostileFound;
            facts.neutralInRange = watch.neutralFound;
            facts.questInRange = watch.questFound;
            if (watch.hostileFound || watch.neutralFound || watch.questFound)
                detail = watch.enemy;
            facts.orderTargetUp = state.ordered && OrderTargetUp(bot, botAI, watch, now);
            facts.taskRunning = TaskHolds(bot, watch, now);
            // Until the order has begun, whether it will be a run for a flag.
            facts.taskInFight = state.task == Task::Looting && inBattleground && watch.live && (TofuBots::Loot::RunsForFlag(bot) || (!watch.taskSeen && TofuBots::Loot::FlagNear(bot, botAI)));
        }

        Task const before = state.task;
        if (std::optional<Change> const change = Look(state, facts))
            Changed(bot, watch, before, *change, change->to == Behavior::Combat ? detail : "");
        SeeTasks(bot, watch, now);
        if (!facts.alive)
            return;
        if (!watch.live)
        {
            Compare(bot, botAI, watch, now);
            return;
        }
        EndLeftovers(bot, botAI, watch, now);
        // On a stance that answers no attack the task goes on in a fight, but nobody eats or loots in one, and the job would hold the bot where it stands.
        if (bot->IsInCombat() && TofuBots::Rest::Resting(bot))
        {
            if (!TofuBots::Rest::Silent(bot))
                TofuBotReport::Say(bot, "Resting interrupted, attacked");
            TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Rest);
        }
        if (bot->IsInCombat() && TofuBots::Loot::Looting(bot) && !TofuBots::Loot::RunsForFlag(bot))
        {
            if (!TofuBots::Loot::Silent(bot))
                TofuBotReport::Say(bot, "Looting interrupted, attacked");
            TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Loot);
        }
        if (FightsItself(state.task))
        {
            RestInTask(bot, watch, now);
            return;
        }
        // A meal of its own does not outlast its master's leaving: it follows him.
        if (TofuBots::Rest::Silent(bot) && state.anchor == Anchor::Follow && !(botAI->GetMaster()->IsInMap(bot) && bot->IsWithinDistInMap(botAI->GetMaster(), STANCE_RANGE)))
            TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Rest);
        // A cast on order is finished first, then the bot fights, eats, or loots.
        if (bot->duel || TofuBots::OrderedCast::Holds(bot))
            return;
        if (state.behavior == Behavior::Combat)
            Engage(bot, botAI, watch, facts, now);
        else
            StayOutOfFights(bot, botAI, watch);
        RestIfLow(bot, botAI, watch, now);
        LootIfAny(bot, botAI, watch, now);
    }

    // ---------------------------------------------------------------- notes from other threads

    void NoteLine(Player* master, Player* bot, std::string const& text, bool whisper)
    {
        if (!bot || bot == master)
            return;
        std::shared_ptr<Watch> const watch = Find(bot->GetGUID());
        PlayerbotAI* botAI = watch ? GET_PLAYERBOT_AI(bot) : nullptr;
        if (!botAI || botAI->GetMaster() != master || TofuReception::Ignoring(bot))
            return;
        std::lock_guard<std::mutex> guard(watch->inbox.lock);
        if (watch->inbox.lines.size() < MAX_NOTES)
            watch->inbox.lines.push_back({ text, master->GetTarget(), whisper, getMSTime() });
    }
}

void TofuBots::Controller::RegisterTask(Model::Task task, bool (*running)(Player* bot), StopTask stop, bool job)
{
    taskHooks[static_cast<size_t>(task)] = { running, stop, job };
}

bool TofuBots::Controller::Live(Player* bot)
{
    if (!watching || !bot)
        return false;
    std::shared_ptr<Watch> const watch = Find(bot->GetGUID());
    return watch && watch->live;
}

bool TofuBots::Controller::PickedItself(Player* bot, Unit* target)
{
    std::shared_ptr<Watch> const watch = bot && target ? Find(bot->GetGUID()) : nullptr;
    return watch && watch->live && watch->pick == target->GetGUID();
}

bool TofuBots::Controller::OnTask(Player* bot, Model::Task task)
{
    std::shared_ptr<Watch> const watch = bot ? Find(bot->GetGUID()) : nullptr;
    return watch && watch->live && watch->state.task == task;
}

bool TofuBots::Controller::HasReputation(Unit* unit)
{
    FactionTemplateEntry const* factionTemplate = unit->GetFactionTemplateEntry();
    FactionEntry const* faction = factionTemplate ? sFactionStore.LookupEntry(factionTemplate->faction) : nullptr;
    return faction && faction->CanHaveReputation();
}

bool TofuBots::Controller::Viable(Player* bot, Unit* unit)
{
    if (!CanFight(bot, unit) || unit->IsCritter() || LeftAlone(unit))
        return false;
    return bot->IsHostileTo(unit) || unit->GetCharmerOrOwnerPlayerOrPlayerItself() || !HasReputation(unit);
}

void TofuBots::Controller::SetStance(Player* bot, PlayerbotAI* botAI, Model::Stance stance)
{
    if (std::shared_ptr<Watch> const watch = Find(bot->GetGUID()))
    {
        watch->want = stance;
    }
    WriteStance(botAI, stance);
}

bool TofuBots::Controller::StopOtherTasks(Player* bot, PlayerbotAI* botAI)
{
    bool any = false;
    for (size_t i = 1; i < taskHooks.size(); ++i)
    {
        TaskHooks const& hooks = taskHooks[i];
        if (hooks.job || !hooks.stop || !Runs(bot, static_cast<Task>(i)))
            continue;
        hooks.stop(bot, botAI);
        any = true;
        if (static_cast<Task>(i) == Task::QuestGiver)
            continue; // it has a report of its own
        std::string name = TaskText(static_cast<Task>(i));
        if (!name.empty())
            name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
        TofuBotReport::Say(bot, "Stopped " + name);
    }
    return any;
}

void TofuBots::Controller::StopEverything(Player* bot, PlayerbotAI* botAI, uint32 beforeMs)
{
    TofuBots::OrderedCast::CallOff(bot, beforeMs);
    TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Count);
    StopOtherTasks(bot, botAI);
    botAI->forceRebuff.End();
}

bool TofuBots::Controller::OrderStands(Player* bot)
{
    std::shared_ptr<Watch> const watch = Find(bot->GetGUID());
    return !watch || !watch->live || !watch->calledOff;
}

class TofuBotController_WorldScript : public WorldScript
{
public:
    TofuBotController_WorldScript() : WorldScript("TofuBotController_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        Settings const s = LoadSettings();
        if (!s.Any())
        {
            LOG_INFO("module", "TofuBotsAdjustments: controller off.");
            return;
        }
        LOG_INFO("module", "TofuBotsAdjustments: controller enabled (altbots {}, class bots {}, autonomous alts {}; 1 log only, 2 live).", s.altBots, s.classBots, s.autonomousAlts);
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
            // The bot tactics of the playerbots fork and mod-tofu-battle-director leave these bots out.
            TofuBattleDirector::SetObeysPlayerCheck([](Player* bot) { return bot->InBattleground() && TofuBots::Controller::Live(bot); });
            TofuBots::QuestMobs::Load();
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
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotController_PlayerScript : public PlayerScript
{
public:
    TofuBotController_PlayerScript() : PlayerScript("TofuBotController_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) {}

    using PlayerScript::OnPlayerCanUseChat; // keep the base overloads visible

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!player || !player->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI)
            return;
        // Reception is the playerbots fork's (TofuReception.h) and works at every controller mode.
        if (Player* master = botAI->GetMaster(); !master || master == player || !TofuBots::IsClientPlayer(master))
            TofuReception::Clear(player->GetGUID());
        else if (std::optional<bool> const on = TofuReception::TakeAnswer(player))
        {
            TofuBotReport::Say(player, *on ? "Reception on" : "Reception off");
            Say(player, *on ? "Reception on." : "Reception off: it hears nothing from its master but \"reception on\".");
        }
        if (!AnyOn() && !watching)
            return;
        if (!ModeOf(player, botAI))
        {
            if (watching)
                Drop(player->GetGUID());
            return;
        }
        Tick(player, botAI, *FindOrAdd(player->GetGUID()));
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player || !watching)
            return;
        Drop(player->GetGUID());
        DropMember(player->GetGUID());
    }

    // The lines are only noted, never blocked.
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 language, std::string& msg, Player* receiver) override
    {
        if (watching && player && receiver && language != LANG_ADDON)
            NoteLine(player, receiver, msg, true);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 language, std::string& msg, Group* group) override
    {
        if (watching && player && group && language != LANG_ADDON)
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                NoteLine(player, ref->GetSource(), msg, false);
        return true;
    }
};

class TofuBotController_UnitScript : public UnitScript
{
public:
    TofuBotController_UnitScript() : UnitScript("TofuBotController_UnitScript", true, { UNITHOOK_ON_DAMAGE, UNITHOOK_ON_AURA_APPLY }) {}

    // After absorbs: a hit a shield took whole comes with no damage, as a miss does. A miss is no hit on the one attacked, but it is an attack.
    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (!watching || !attacker || !victim || attacker == victim)
            return;
        NoteEnemyOf(attacker, victim, true);
        if (damage || victim->HasAuraType(SPELL_AURA_SCHOOL_ABSORB) || victim->HasAuraType(SPELL_AURA_MANA_SHIELD))
            NoteEnemyOf(victim, attacker, true);
    }

    // Area spells, which have no target of their own.
    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!watching || !unit || !aura || !unit->IsInWorld() || aura->GetCasterGUID() == unit->GetGUID())
            return;
        SpellInfo const* info = aura->GetSpellInfo();
        if (!info || info->IsPositive())
            return;
        NoteSpell(aura->GetCaster(), unit, info);
    }

    // A harmful spell: on a member any counts, from a member only one that causes aggro.
    static void NoteSpell(Unit* caster, Unit* target, SpellInfo const* info)
    {
        if (!caster || !target || caster == target || !caster->IsInWorld() || caster->IsFriendlyTo(target))
            return;
        NoteEnemyOf(target, caster, true);
        if (info->HasInitialAggro())
            NoteEnemyOf(caster, target, false);
    }
};

class TofuBotController_SpellScript : public AllSpellScript
{
public:
    TofuBotController_SpellScript() : AllSpellScript("TofuBotController_SpellScript", { ALLSPELLHOOK_ON_CAST }) {}

    // Also a spell that is resisted or leaves no aura (a taunt, a dispel).
    void OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* info, bool /*skipCheck*/) override
    {
        if (watching && spell && caster && info && !info->IsPositive())
            TofuBotController_UnitScript::NoteSpell(caster, spell->m_targets.GetUnitTarget(), info);
    }
};

void AddSC_tofubots_controller()
{
    new TofuBotController_WorldScript();
    new TofuBotController_PlayerScript();
    new TofuBotController_UnitScript();
    new TofuBotController_SpellScript();
}
