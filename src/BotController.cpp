/*
 * mod-tofubots-adjustments (Tofu Worldview): the controller in log-only mode (Chris, 2026-12-22): for each bot of a player it works out which behavior the model (BotModel.h) would have it in and writes that to Server.log, with the cause of every change, what each command of the master would do (BotCommandTable.h), and where today's code does something else. It changes nothing on any bot.
 *
 * Who: altbots, class bots, and autonomous alts while grouped with their player, each by its own key (TofuBotsAdjustments.Controller.AltBots, .ClassBots, .AutonomousAlts: 0 off, 1 log only; reloads). Not in battlegrounds and arenas.
 *
 * Every CHECK_MS on the bot's own update (Tick): the master's lines heard since the last check are read through the table and obeyed, then the world is read into Facts and looked at.
 *   - Settings: the stance and the anchor are read from the strategies today's buttons set, so the log follows them. "set stance <name>" (the only way to Reactive and Furious yet) changes the stance in the log alone, until the next stance or Follow, Stay, or "grind" command.
 *   - Attacked (Reactive): an enemy's damage above 0 (UnitScript::OnDamage, after absorbs), or an aura of an enemy that stuns, roots, or causes aggro (SpellInfo::HasInitialAggro; Hunter's Mark does not), on the bot or its pet. It counts until that enemy is dead, gone, or out of the fight.
 *   - The group is attacked (Defensive): something the bot may attack is on, or has as a threat, the bot, a group member within STANCE_RANGE of it, or one of their pets. Once in the fight the range is FIGHT_RANGE. Enemy players are on no threat list, so who is attacking counts too.
 *   - Targets of their own (Aggressive, Furious): within STANCE_RANGE, in line of sight, inside the leash, attackable; never a creature of a faction players have a reputation with (town guards, whatever the standing), a critter, or a training dummy. Raid icons mean nothing.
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

#include "AiObjectContext.h"
#include "ChatFilter.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"

#include "BotCommandTable.h"
#include "BotStances.h"
#include "BotToggles.h"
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

    // The one test of whether the controller has a bot.
    bool Has(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        switch (TofuBots::GetBotType(bot))
        {
            case TofuBots::BotType::AltBot:
                return altBotsMode != 0;
            case TofuBots::BotType::AddclassBot:
                return classBotsMode != 0;
            case TofuBots::BotType::AutonomousAlt:
                return autonomousAltsMode != 0 && TofuBots::IsOwnBot(bot);
            default:
                return false;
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

    std::array<bool (*)(Player*), static_cast<size_t>(Task::Count)> taskRunning{}; // set on the first world tick, before any bot is in the world

    bool Runs(Player* bot, Task task)
    {
        auto const running = taskRunning[static_cast<size_t>(task)];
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

    bool MayFight(Player* bot, PlayerbotAI* botAI) { return !bot->GetVehicle() || botAI->IsInVehicle(false, false, true); }

    // Alive, here, attackable, and not running home.
    bool CanFight(Player* bot, Unit* enemy)
    {
        if (!enemy || !enemy->IsInWorld() || !enemy->IsAlive() || !enemy->IsInMap(bot) || !bot->IsValidAttackTarget(enemy))
            return false;
        Creature const* creature = enemy->ToCreature();
        return !creature || !creature->IsInEvadeMode();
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

    // Dailies and Gathering bots go for their own targets (quest mobs, skinnable mobs) until those jobs are in the model.
    bool PicksItsOwn(Player* bot)
    {
        uint32 const guid = bot->GetGUID().GetCounter();
        return TofuBots::Toggles::IsOn(guid, "dailies") || TofuBots::Toggles::IsOn(guid, "gathering aggressive") || TofuBots::Toggles::IsOn(guid, "gathering defensive");
    }

    // What Aggressive and Furious would start on.
    void SearchTargets(Player* bot, PlayerbotAI* botAI, Watch& watch)
    {
        watch.hostileFound = watch.neutralFound = false;
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(bot, bot, STANCE_RANGE);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, units, check);
        Cell::VisitObjects(bot, searcher, STANCE_RANGE);
        for (Unit* unit : units)
        {
            if (!CanFight(bot, unit) || unit->IsCritter())
                continue;
            if (!unit->GetCharmerOrOwnerPlayerOrPlayerItself() && (HasReputation(unit) || unit->GetName().find("Dummy") != std::string::npos))
                continue;
            bool const hostile = bot->IsHostileTo(unit);
            if ((!hostile && watch.state.stance != Stance::Furious) || !InLeash(bot, botAI, watch.state.anchor, unit) || !bot->IsWithinLOSInMap(unit))
                continue;
            watch.enemy = unit->GetName();
            if (hostile)
            {
                watch.hostileFound = true;
                watch.neutralFound = false;
                return;
            }
            watch.neutralFound = true;
        }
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

    // Notes a change: forgets what belonged to the behavior left, and writes the line.
    void Changed(Player* bot, Watch& watch, Task before, Change const& change, std::string const& detail)
    {
        if (before != Task::None && before != Task::Moment && watch.state.task != before)
            watch.leftover[static_cast<size_t>(before)] = Runs(bot, before);
        watch.differsMs = 0;
        watch.differsTold = false;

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
                bool const forLog = Tidy(text).rfind("set stance", 0) == 0;
                watch.logStance = forLog ? command->stance : std::nullopt;
                command->stance.reset(); // Tick takes it from the bot's strategies, or from logStance: the buttons send two lines, and the bot acts on them a moment later
                break;
            }
            case Kind::SetAnchor:
                kind = "setting";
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
                    command.taskName = std::string(row.taskName.empty() ? row.name : row.taskName);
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
            watch.known = false;
            watch.state = State();
            watch.attackers.clear();
            return;
        }
        watch.paused = false;

        State& state = watch.state;
        if (!watch.known)
        {
            watch.known = true;
            state.stance = StanceOf(botAI);
            state.anchor = AnchorOf(botAI);
            Say(bot, std::string("watching, log only. ") + Name(state.behavior) + " [" + SettingsText(state) + "].");
        }

        Facts facts;
        facts.alive = bot->IsAlive();
        facts.mayFight = MayFight(bot, botAI);
        facts.healer = PlayerbotAI::IsHeal(bot, true);

        for (HeardLine const& line : lines)
            Hear(bot, botAI, watch, line, facts, now);

        // The settings as today's code has them. A stance that a command changed ends a fight by the model's own rule.
        Stance const stance = watch.logStance.value_or(StanceOf(botAI));
        if (stance != state.stance)
        {
            Command command;
            command.kind = Kind::SetStance;
            command.stance = stance;
            Say(bot, std::string("stance ") + Name(state.stance) + " -> " + Name(stance) + (watch.logStance ? " (in this log only)." : "."));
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
                watch.enemy = attacker->GetName();
                detail = watch.enemy;
            }
            if (state.stance != Stance::Passive && state.stance != Stance::Reactive)
                if (Found const found = AttackerOfGroup(bot, state.behavior == Behavior::Combat ? FIGHT_RANGE : STANCE_RANGE); found.enemy)
                {
                    facts.groupAttacked = true;
                    if (!facts.provoked || state.stance == Stance::Pacifist)
                    {
                        watch.enemy = found.enemy->GetName();
                        detail = watch.enemy + " on " + found.victim->GetName();
                    }
                }
            bool const picks = !PicksItsOwn(bot) && state.stance >= Stance::Aggressive && facts.mayFight && !facts.provoked && !facts.groupAttacked && !state.ordered && state.behavior != Behavior::Specialized;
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
        if (facts.alive)
            Compare(bot, botAI, watch, now);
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

void TofuBots::Controller::RegisterTask(Model::Task task, bool (*running)(Player* bot))
{
    taskRunning[static_cast<size_t>(task)] = running;
}

class TofuBotController_WorldScript : public WorldScript
{
public:
    TofuBotController_WorldScript() : WorldScript("TofuBotController_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        Settings const s = LoadSettings();
        if (!s.Any())
        {
            LOG_INFO("module", "TofuBotsAdjustments: controller off.");
            return;
        }
        LOG_INFO("module", "TofuBotsAdjustments: controller enabled, log only (altbots {}, class bots {}, autonomous alts {}; it changes nothing on any bot).", s.altBots, s.classBots, s.autonomousAlts);
        if (std::max({ s.altBots, s.classBots, s.autonomousAlts }) > 1)
            LOG_WARN("module", "TofuBotsAdjustments: controller: values above 1 (live) are not built yet and count as 1, log only.");
    }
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
        if (!Has(player, botAI))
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
