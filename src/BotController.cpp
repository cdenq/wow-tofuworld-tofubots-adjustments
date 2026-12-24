/*
 * mod-tofubots-adjustments (Tofu Worldview): the controller (Chris, 2026-12-22, live since 2026-12-24): for each bot of a player it works out which behavior the model (BotModel.h) has it in, from the world and the master's commands (BotCommandTable.h), writes every change with its cause to Server.log, and at mode 2 makes the bot follow it.
 *
 * Who: altbots, class bots, and autonomous alts while grouped with their player, each by its own key (TofuBotsAdjustments.Controller.AltBots, .ClassBots, .AutonomousAlts: 0 off, 1 log only, 2 live; reloads). Not in battlegrounds and arenas. At 0 and 1 the bots fight and eat as before.
 *
 * Every CHECK_MS on the bot's own update (Tick): the master's lines heard since the last check are read through the table and obeyed, then the world is read into Facts and looked at.
 *   - Attacked (Reactive): an enemy's damage above 0 (UnitScript::OnDamage, after absorbs), or an aura of an enemy that stuns, roots, or causes aggro (SpellInfo::HasInitialAggro; Hunter's Mark does not), on the bot or its pet. It counts until that enemy is dead, gone, or out of the fight.
 *   - The group is attacked (Defensive): something the bot may attack is on, or has as a threat, the bot, a group member within STANCE_RANGE of it, or one of their pets. Once in the fight the range is FIGHT_RANGE. Enemy players are on no threat list, so who is attacking counts too.
 *   - Targets of their own (Aggressive, Furious): within STANCE_RANGE, in line of sight, inside the leash, attackable; never a creature of a faction players have a reputation with (town guards, whatever the standing), a critter, or a training dummy. A job can name its own instead (BotJobs.h): Dailies only ever goes for quest mobs. Raid icons mean nothing.
 *   - No fight in the air, more than FOLLOW_LEASH from the master on Follow, or on the way back to him (Fight::Recalling).
 *
 * Live, on top:
 *   - Gate (multiplier "tofu controller", both engines): outside Combat nothing that starts a fight runs, whatever stock strategy asks for it; in Combat the stock class strategies fight. Stock "eat" and "drink" never run (BotRest.cpp), but for a Hardcore alt below its rest threshold.
 *   - Entering Combat: stock picks among the group's attackers; what it does not pick itself (a target of Aggressive or Furious, Reactive's attacker, an enemy player) the controller attacks (Engage). Leaving it: the bot drops a target that is still alive.
 *   - Tasks: a fight ends the task, with one report; a task the model has ended and today's code still runs is stopped after LEFTOVER_MS.
 *   - Stance: kept by the controller and written to the strategies "passive", "pacifist", and "grind" when they differ, so a stock strategy reset does not lose it. It starts at Defensive.
 *   - Automatic Rest Up: sent in Default, within STANCE_RANGE of the master on Follow, not on Passive.
 *   - Automatic Loot Nearby (BotLoot.cpp): sent in Default, not on Passive. The stock loot actions never run.
 *   - In a vehicle the stock tactics decide.
 *   - A job that fights by itself (Gathering) has no gate but the meals, and no Engage.
 *
 * Threads: hooks and chat run on other threads than the bot, so they only leave notes in its Inbox. Everything else in Watch is touched by the bot's own update alone.
 */

#include "BotController.h"

#include "CellImpl.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "Unit.h"

#include "Action.h"
#include "AiObjectContext.h"
#include "AttackAction.h"
#include "AttackersValue.h"
#include "ChatFilter.h"
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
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
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotAutoBehaviors.h"
#include "BotCommandTable.h"
#include "BotFight.h"
#include "BotJobs.h"
#include "BotLoot.h"
#include "BotOrders.h"
#include "BotRest.h"
#include "BotRoles.h"
#include "BotStances.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    using namespace TofuBots::Model;

    constexpr uint32 CHECK_MS = 500;
    constexpr uint32 SEARCH_MS = 1000;            // how often Aggressive and Furious look for a target
    constexpr float STANCE_RANGE = 30.0f;         // yards from the bot, every stance (Chris, 2026-12-22)
    constexpr float FIGHT_RANGE = 100.0f;         // a fight it is in goes on this far
    constexpr float FOLLOW_LEASH = 100.0f;        // yards from the master
    constexpr uint32 TASK_START_MS = 5000;        // an order may take this long to begin
    constexpr uint32 ATTACKER_KEEP_MS = 5000;     // an enemy that hit the bot counts this long without being in the fight
    constexpr uint32 TARGET_GONE_MS = 3000;       // an ordered target may be out of reach this long
    constexpr uint32 DIFFERS_MS = 3000;           // today's code must differ this long before it is logged
    constexpr size_t MAX_NOTES = 32;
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

    Settings LoadSettings()
    {
        Settings s;
        s.altBots = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Controller.AltBots", 0);
        s.classBots = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Controller.ClassBots", 0);
        s.autonomousAlts = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Controller.AutonomousAlts", 0);
        altBotsMode = s.altBots;
        classBotsMode = s.classBots;
        autonomousAltsMode = s.autonomousAlts;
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

    // ---------------------------------------------------------------- per bot

    struct HeardLine
    {
        std::string text;
        ObjectGuid target; // what the master had targeted
        bool whisper = false;
    };

    struct Inbox
    {
        std::mutex lock;
        std::vector<HeardLine> lines;
        std::vector<ObjectGuid> attackers;
    };

    struct Attacker
    {
        ObjectGuid guid;
        uint32 lastMs = 0;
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
        std::vector<Attacker> attackers;
        uint32 searchMs = 0;
        bool hostileFound = false;
        bool neutralFound = false;
        std::string enemy;                     // who the last answer was about, for the log
        ObjectGuid enemyGuid;                  // and for Engage
        Stance want = Stance::Defensive;       // live: the stance the bot is kept on
        uint32 noTargetMs = 0;                 // live, in Combat: without a target since then
        uint32 engageMs = 0;
        uint32 leftoverMs = 0;                 // live: the last change of behavior
        uint32 restMs = 0;                     // live: the last automatic rest began
        uint32 differsMs = 0;
        bool differsTold = false;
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

    void Drop(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(watchLock);
        watches.erase(guid);
        watching = !watches.empty();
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
    Unit* EnemyOn(Player* bot, Unit* unit)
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

    struct Found
    {
        Unit* enemy = nullptr;
        Unit* victim = nullptr;
    };

    Found AttackerOfGroup(Player* bot, float range)
    {
        auto check = [bot](Player* member) -> Found
        {
            if (Unit* enemy = EnemyOn(bot, member))
                return { enemy, member };
            if (Pet* pet = member->GetPet())
                if (pet->IsInWorld() && pet->IsAlive() && pet->IsInMap(bot))
                    if (Unit* enemy = EnemyOn(bot, pet))
                        return { enemy, pet };
            return {};
        };
        if (Found const own = check(bot); own.enemy)
            return own;
        Group* group = bot->GetGroup();
        if (!group)
            return {};
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == bot || !member->IsInWorld() || !member->IsAlive() || !member->IsInMap(bot) || !bot->IsWithinDistInMap(member, range))
                continue;
            if (Found const other = check(member); other.enemy)
                return other;
        }
        return {};
    }

    // Belongs to a faction players have a reputation with: town guards, vendors, and the other faction's people, at any standing.
    bool HasReputation(Unit* unit)
    {
        FactionTemplateEntry const* factionTemplate = unit->GetFactionTemplateEntry();
        FactionEntry const* faction = factionTemplate ? sFactionStore.LookupEntry(factionTemplate->faction) : nullptr;
        return faction && faction->CanHaveReputation();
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

    // What Aggressive and Furious start on: the job's own target, else the nearest hostile one, else on Furious the nearest neutral one.
    void SearchTargets(Player* bot, PlayerbotAI* botAI, Watch& watch)
    {
        watch.hostileFound = watch.neutralFound = false;
        if (auto const target = JobOf(bot).target)
        {
            Unit* unit = target(bot, botAI);
            if (CanFight(bot, unit) && InLeash(bot, botAI, watch.state.anchor, unit))
            {
                NoteEnemy(watch, unit);
                watch.hostileFound = true;
            }
            return;
        }
        Unit* best = nullptr;
        bool bestHostile = false;
        float bestDistance = 0.0f;
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, STANCE_RANGE);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, units, check);
        Cell::VisitObjects(bot, searcher, STANCE_RANGE);
        for (Unit* unit : units)
        {
            if (!CanFight(bot, unit) || unit->IsCritter() || unit->IsPolymorphed())
                continue;
            if (!unit->GetCharmerOrOwnerPlayerOrPlayerItself() && (HasReputation(unit) || unit->GetName().find("Dummy") != std::string::npos))
                continue;
            bool const hostile = bot->IsHostileTo(unit);
            if (!hostile && watch.state.stance != Stance::Furious)
                continue;
            float const distance = bot->GetExactDistSq(unit);
            if (best && (bestHostile > hostile || (bestHostile == hostile && distance >= bestDistance)))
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
        (bestHostile ? watch.hostileFound : watch.neutralFound) = true;
    }

    // Takes the hooks' notes in and drops who is dead, gone, or out of the fight. The first one left, if any.
    Unit* PruneAttackers(Player* bot, Watch& watch, std::vector<ObjectGuid> const& heard, uint32 now)
    {
        for (ObjectGuid const guid : heard)
        {
            auto it = std::find_if(watch.attackers.begin(), watch.attackers.end(), [guid](Attacker const& attacker) { return attacker.guid == guid; });
            if (it == watch.attackers.end())
                watch.attackers.push_back({ guid, now });
            else
                it->lastMs = now;
        }
        Unit* first = nullptr;
        std::erase_if(watch.attackers, [&](Attacker const& attacker)
        {
            Unit* enemy = ObjectAccessor::GetUnit(*bot, attacker.guid);
            if (!CanFight(bot, enemy) || !bot->IsWithinDistInMap(enemy, FIGHT_RANGE))
                return true;
            if (!enemy->IsInCombatWith(bot) && getMSTimeDiff(attacker.lastMs, now) > ATTACKER_KEEP_MS)
                return true;
            if (!first)
                first = enemy;
            return false;
        });
        return first;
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
        if (watch.state.task == Task::Moment || watch.state.task == Task::None)
            return false;
        if (Runs(bot, watch.state.task))
        {
            watch.taskSeen = true;
            return true;
        }
        return !watch.taskSeen && getMSTimeDiff(watch.taskMs, now) < TASK_START_MS;
    }

    // ---------------------------------------------------------------- the log

    std::string SettingsText(State const& state) { return std::string(Name(state.stance)) + ", " + Name(state.anchor); }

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

    // The strategies that carry a stance: Reactive is none of them, and Furious is "grind" like Aggressive. Every name rebuilds an engine, so only differences are written.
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
        write(BOT_STATE_NON_COMBAT, "grind", stance >= Stance::Aggressive);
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

    // What a change of behavior does to the bot at once.
    void Act(Player* bot, PlayerbotAI* botAI, Watch& watch, Task before, Change const& change)
    {
        // One action each, and they go on in a fight: a bot in Combat casts and fights on.
        if (before == Task::QuestItem || before == Task::Mark || before == Task::Tag)
        {
            if (change.to == Behavior::Combat)
                watch.leftover[static_cast<size_t>(before)] = false;
            return;
        }
        TaskHooks const& hooks = taskHooks[static_cast<size_t>(before)];
        bool const fight = change.cause == Cause::Attacked || change.cause == Cause::GroupAttacked || change.cause == Cause::AttackOrder;
        if (before != Task::None && watch.state.task != before && hooks.stop && (fight || change.cause == Cause::Died) && Runs(bot, before))
        {
            bool const silent = (before == Task::Resting && TofuBots::Rest::Silent(bot)) || (before == Task::Looting && TofuBots::Loot::Silent(bot));
            hooks.stop(bot, botAI);
            watch.leftover[static_cast<size_t>(before)] = false;
            if (fight && !silent && before != Task::QuestGiver) // the errand has a report of its own
                TofuBotReport::Say(bot, change.endedTask + (change.cause == Cause::AttackOrder ? " interrupted, attack order" : " interrupted, attacked"));
        }
    }

    // A task the model ended and the bot still runs, such as one it was told to leave by a movement command.
    void EndLeftovers(Player* bot, PlayerbotAI* botAI, Watch& watch, uint32 now)
    {
        if (watch.state.behavior != Behavior::Default || getMSTimeDiff(watch.leftoverMs, now) < LEFTOVER_MS)
            return;
        for (size_t i = 1; i < watch.leftover.size(); ++i)
            if (watch.leftover[i] && taskHooks[i].stop)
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
        bool const fits = target && target->IsAlive() && (!reactive || std::any_of(watch.attackers.begin(), watch.attackers.end(), [target](Attacker const& attacker) { return attacker.guid == target->GetGUID(); }));
        if (fits)
        {
            watch.noTargetMs = 0;
            return;
        }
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

    // The automatic behavior Rest Up: the same order, given silently.
    void RestIfLow(Player* bot, PlayerbotAI* botAI, Watch& watch, uint32 now)
    {
        State& state = watch.state;
        if (state.behavior != Behavior::Default || state.stance == Stance::Passive || !TofuBots::Rest::Low(bot) || !TofuBots::Rest::MayRest(bot) || bot->duel)
            return;
        if (TofuBots::Fight::Recalling(bot) || TofuBots::Tools::Working(bot) || TofuBots::Rest::FailedLately(bot) || !TofuBots::AutoBehaviors::RestsByItself(bot))
            return;
        if (state.anchor == Anchor::Follow && !bot->IsWithinDistInMap(botAI->GetMaster(), STANCE_RANGE))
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
        if (name == "eat" || name == "drink")
            return TofuAutonomousAlt::IsHardcore(bot) && bot->GetHealthPct() < TofuAutonomousAlt::GetSettings().hardcoreRestHealthPct ? 1.0f : 0.0f;
        // Looting is a task of its own (BotLoot.cpp), by order or by the switch.
        if (name == "loot" || name == "move to loot" || name == "open loot" || name == "add all loot" || name == "add gathering loot")
            return 0.0f;
        // In a vehicle the stock tactics decide, seats that do not let the bot itself fight included.
        if (bot->duel || bot->GetVehicle() || TofuBots::Orders::Attacking(bot) || TofuBots::Fight::IsCommand(action) || JobOf(bot).ownFight)
            return 1.0f;
        // The controller's own targets take the place of stock "grind" and "pvp".
        if (name == "attack anything" || name == "attack enemy player")
            return 0.0f;
        State const& state = watch->state;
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
            return CanFight(bot, enemy) && !enemy->IsPolymorphed() && Attack(enemy);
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
                    TofuBots::Controller::SetStance(bot, botAI, *command->stance);
                    TofuBotReport::Say(bot, Name(*command->stance));
                    return;
                }
                watch.logStance = named ? command->stance : std::nullopt;
                watch.want = PressedStance(Tidy(text), watch.want);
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

    void Tick(Player* bot, PlayerbotAI* botAI, Watch& watch)
    {
        uint32 const now = getMSTime();
        if (watch.checkMs && getMSTimeDiff(watch.checkMs, now) < CHECK_MS)
            return;
        watch.checkMs = now;
        if (bot->IsBeingTeleported() || !botAI->GetMaster()->IsInWorld())
            return;

        std::vector<HeardLine> lines;
        std::vector<ObjectGuid> heard;
        {
            std::lock_guard<std::mutex> guard(watch.inbox.lock);
            lines.swap(watch.inbox.lines);
            heard.swap(watch.inbox.attackers);
        }

        // Stock tactics run there (claude/todo/bot-behavior-model.md, Pinned).
        if (bot->InBattleground() || bot->InArena())
        {
            if (!watch.paused)
                Say(bot, "in a battleground or arena: the controller rests.");
            watch.paused = true;
            watch.live = false;
            watch.known = false;
            watch.state = State();
            watch.attackers.clear();
            return;
        }
        watch.paused = false;
        watch.live = ModeOf(bot, botAI) >= LIVE;

        State& state = watch.state;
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
            watch.hostileFound = watch.neutralFound = false;
        }
        state.anchor = AnchorOf(botAI);

        std::string detail;
        if (facts.alive)
        {
            if (Unit* attacker = PruneAttackers(bot, watch, heard, now))
            {
                facts.provoked = true;
                NoteEnemy(watch, attacker);
                detail = watch.enemy;
            }
            if (state.stance != Stance::Passive && state.stance != Stance::Reactive)
                if (Found const found = AttackerOfGroup(bot, state.behavior == Behavior::Combat ? FIGHT_RANGE : STANCE_RANGE); found.enemy)
                {
                    facts.groupAttacked = true;
                    if (!facts.provoked || state.stance == Stance::Pacifist)
                    {
                        NoteEnemy(watch, found.enemy);
                        detail = watch.enemy + " on " + found.victim->GetName();
                    }
                }
            // On its way back to the master, or too far from him: nothing holds it in a fight, and nothing starts one.
            bool const away = TofuBots::Fight::Recalling(bot) || (state.anchor == Anchor::Follow && botAI->GetMaster()->IsInMap(bot) && !bot->IsWithinDistInMap(botAI->GetMaster(), FOLLOW_LEASH));
            if (away)
                facts.provoked = facts.groupAttacked = false;
            bool const picks = !away && !JobOf(bot).ownFight && state.stance >= Stance::Aggressive && facts.mayFight && !facts.provoked && !facts.groupAttacked && !state.ordered && state.behavior != Behavior::Specialized;
            if (!picks)
                watch.hostileFound = watch.neutralFound = false;
            else if (!watch.searchMs || getMSTimeDiff(watch.searchMs, now) >= SEARCH_MS)
            {
                watch.searchMs = now;
                SearchTargets(bot, botAI, watch);
            }
            facts.hostileInRange = watch.hostileFound;
            facts.neutralInRange = watch.neutralFound;
            if (watch.hostileFound || watch.neutralFound)
                detail = watch.enemy;
            facts.orderTargetUp = state.ordered && OrderTargetUp(bot, botAI, watch, now);
            facts.taskRunning = TaskHolds(bot, watch, now);
        }
        else
            watch.attackers.clear();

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
            TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Rest);
        if (bot->IsInCombat() && TofuBots::Loot::Looting(bot))
        {
            if (!TofuBots::Loot::Silent(bot))
                TofuBotReport::Say(bot, "Looting interrupted, attacked");
            TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Loot);
        }
        if (bot->duel || JobOf(bot).ownFight)
        {
            RestIfLow(bot, botAI, watch, now);
            return;
        }
        if (state.behavior == Behavior::Combat)
            Engage(bot, botAI, watch, facts, now);
        else
            StayOutOfFights(bot, botAI, watch);
        RestIfLow(bot, botAI, watch, now);
        LootIfAny(bot, botAI, watch, now);
    }

    // ---------------------------------------------------------------- notes from other threads

    void NoteAttacker(Unit* attacker, Unit* victim)
    {
        if (!attacker || !victim || attacker == victim)
            return;
        Player* bot = victim->ToPlayer();
        if (!bot && victim->IsPet())
            bot = victim->GetOwner() ? victim->GetOwner()->ToPlayer() : nullptr;
        if (!bot || bot == attacker)
            return;
        std::shared_ptr<Watch> const watch = Find(bot->GetGUID());
        if (!watch)
            return;
        std::lock_guard<std::mutex> guard(watch->inbox.lock);
        std::vector<ObjectGuid>& attackers = watch->inbox.attackers;
        if (attackers.size() < MAX_NOTES && std::find(attackers.begin(), attackers.end(), attacker->GetGUID()) == attackers.end())
            attackers.push_back(attacker->GetGUID());
    }

    void NoteLine(Player* master, Player* bot, std::string const& text, bool whisper)
    {
        if (!bot || bot == master)
            return;
        std::shared_ptr<Watch> const watch = Find(bot->GetGUID());
        PlayerbotAI* botAI = watch ? GET_PLAYERBOT_AI(bot) : nullptr;
        if (!botAI || botAI->GetMaster() != master)
            return;
        std::lock_guard<std::mutex> guard(watch->inbox.lock);
        if (watch->inbox.lines.size() < MAX_NOTES)
            watch->inbox.lines.push_back({ text, master->GetTarget(), whisper });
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
        if ((!AnyOn() && !watching) || !player || !player->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI)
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
        if (player && watching)
            Drop(player->GetGUID());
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

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (watching && damage)
            NoteAttacker(attacker, victim);
    }

    // A stun, a root, or a harmful spell that would bring a mob down on its caster.
    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!watching || !unit || !aura || !unit->IsInWorld() || !(unit->IsPlayer() || unit->IsPet()))
            return;
        SpellInfo const* info = aura->GetSpellInfo();
        if (!info || info->IsPositive() || aura->GetCasterGUID() == unit->GetGUID())
            return;
        if (!info->HasInitialAggro() && !info->HasAura(SPELL_AURA_MOD_STUN) && !info->HasAura(SPELL_AURA_MOD_ROOT))
            return;
        Unit* caster = aura->GetCaster();
        if (caster && caster->IsInWorld() && !caster->IsFriendlyTo(unit))
            NoteAttacker(caster, unit);
    }
};

void AddSC_tofubots_controller()
{
    new TofuBotController_WorldScript();
    new TofuBotController_PlayerScript();
    new TofuBotController_UnitScript();
}
