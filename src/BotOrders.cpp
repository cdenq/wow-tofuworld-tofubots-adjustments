/*
 * mod-tofubots-adjustments (Tofu Worldview): the master's one-off commands as overrides of a bot's baseline, for his own bots (altbots, class bots, autonomous alts while grouped with him). Chris, 2026-12-22. Conf key: TofuBotsAdjustments.Summon.WayfarerRange.
 *
 * Every bot has a baseline: a stance (BotModel.h, BotPassive.cpp) and a movement mode (Follow, Stay, Guard; BotStances.cpp). A command runs over it until it is finished, then the baseline goes on. The movement mode's limits hold during a command too. This file adds:
 *  - Attack ("attack", "pull", "pull rti", and "do attack rti target", each also with an "@role" prefix; stock actions, replaced by ones that note the order when the master gave it; raid strategies start some of them too, which is no order and does nothing on Pacifist and Passive): on Pacifist and Passive the stance rests while the order runs, so the bot fights, heals, and cures as its class does (Attacking() is what BotPassive.cpp asks), and it goes back to the stance silently. The order ends when the target is dead or gone, when the bot is more than ATTACK_LEASH yards from its master or on another map, when the bot dies, and on the master's Follow, Pacifist, or Passive command. If the bot loses the target before that (out of sight, after a summon), it attacks it again every ORDER_CHECK_MS.
 *  - Summon ("summon", stock action replaced): always teleports the bot to its master, in combat too (the bot stays in combat and goes on fighting), and dead or as a ghost without reviving it. What it was doing goes on where it lands: a fight, a job, an errand, a corpse run; on Stay and Guard the new place is its spot (Chris, 2026-12-24). A bot that steers a vehicle brings it along, unless a player sits in it, it is a player's mount, it is rooted, or he is on another map: then the bot leaves it. A bot in a seat that does not steer (a passenger, a gunner on a scripted flight, a fixed turret) is not touched and says so. It never repairs (Chris, 2026-12-23): "sell and restock" does. Only an entry the core refuses (another copy of the instance included), a battleground the bot is not in, or a master on a flight path stops it, and the bot says why. (The core itself revives a ghost that is teleported into the instance its corpse lies in, as it does at the portal.)
 *  - Summon limits (Chris, 2026-12-25): a bot on the Wayfarer challenge comes only from Summon.WayfarerRange yards away or less, on the same map, since from farther it would be a free trip; a bot on the Exiled challenge does not come onto GM Island. CheckSummon is also handed to playerbots (TofuAutonomousAlt::SetSummonCheck), whose group invites bring a faraway bot along.
 *  - Ghosts: a dead own bot does nothing by itself: no release, no run to its corpse, no revival there, no graveyard teleport (stock "auto release", "find corpse", "revive from corpse", and "repop" are off; in a battleground all stock). Resurrections cast on it, a soulstone, and Reincarnation still work. It releases on "release" and when its master releases. As a ghost it follows its master when its movement mode is Follow (playerbots fork: FollowAction::CanDeadFollow). "release" on a living bot does nothing (stock switched it to stay).
 *  - "reclaim" (TofuBot's Revive at Corpse): one look, as a player clicking the button would, with the core's own reclaim check: a ghost at its body revives when its timer is done, else it says how long the timer still runs and the order is over; nothing revives it later (Chris, 2026-12-25). A ghost farther away runs to its body first, on every movement mode, but only while its master is alive; with a dead master it goes on following him. It never releases: that is "release". A ghost that has not moved on for STUCK_MS gives up. One report per command: "Revived at their bodies: x/y bots: a, b." and one line per reason; when no dead bot has released: "Nobody can revive at a corpse yet, press Release Spirit first: a, b." A movement command (IsMoveCommand) ends the run.
 * The actions and the strategy "dead" are added to the ten class registries on the first world tick, which replaces the stock creators. Random bots and selfbots keep stock.
 */

#include "BotOrders.h"
#include "BotChannel.h"
#include "BotStances.h"
#include "BotTools.h"
#include "TofuAutonomousAlt.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#if __has_include("ChallengeModes.h")
#include "ChallengeModes.h"
#define TOFU_HAS_CHALLENGE_MODES
#endif

#include "Config.h"
#include "Corpse.h"
#include "Creature.h"
#include "Group.h"
#include "InstanceSaveMgr.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"
#include "Transport.h"
#include "Vehicle.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "Action.h"
#include "AttackAction.h"
#include "ChooseTargetActions.h"
#include "DeadStrategy.h"
#include "Event.h"
#include "FleeManager.h"
#include "LastMovementValue.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PositionValue.h"
#include "PullActions.h"
#include "PullStrategy.h"
#include "ReleaseSpiritAction.h"
#include "ReviveFromCorpseAction.h"
#include "Trigger.h"
#include "UseMeetingStoneAction.h"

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

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
    std::string const DEAD_NAME = "dead";             // stock strategy
    std::string const STAY_NAME = "stay";             // stock strategy and position
    std::string const FOLLOW_NAME = "follow";         // stock strategy and action
    std::string const SUMMON_ACTION = "summon";       // stock action
    std::string const M_GHOST = "tofu ghost";
    std::string const A_ATTACK_AGAIN = "tofu order attack";
    std::string const RECLAIM_JOB = "tofu reclaim job"; // trigger and action
    std::string const CMD_RECLAIM = "reclaim";
    std::string const NOT_RELEASED = "Spirit not released"; // a result of "reclaim"

    constexpr float ATTACK_LEASH = 100.0f;           // yards from the master (Chris, 2026-12-22)
    constexpr uint32 ORDER_CHECK_MS = 500;
    constexpr uint32 TARGET_GONE_MS = 3 * IN_MILLISECONDS;
    constexpr float PROGRESS_YARDS = 3.0f;
    constexpr uint32 STUCK_MS = 20 * IN_MILLISECONDS;
    constexpr uint32 RECLAIM_LIMIT_MS = 10 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 GATHER_MS = 1500;               // a report waits this long after the command
    constexpr uint32 REPORT_CHECK_MS = 250;

    bool IsOrdersBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    std::string Trimmed(std::string msg)
    {
        std::transform(msg.begin(), msg.end(), msg.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        size_t const start = msg.find_first_not_of(' ');
        if (start == std::string::npos)
            return "";
        return msg.substr(start, msg.find_last_not_of(' ') - start + 1);
    }

    bool IsStrategyCommand(std::string const& text) { return text.rfind("nc ", 0) == 0 || text.rfind("co ", 0) == 0; }

    // Commands that call an attack off: Follow, stop, and a switch to Pacifist or Passive.
    bool EndsAttack(std::string const& text)
    {
        if (text == FOLLOW_NAME || text == "stop" || text == "set stance passive" || text == "set stance pacifist")
            return true;
        return IsStrategyCommand(text) && (text.find("+follow") != std::string::npos || text.find("+passive") != std::string::npos || text.find("+pacifist") != std::string::npos);
    }

    // An attack or pull command, with or without an "@role" prefix.
    bool StartsAttack(std::string const& text)
    {
        if (IsStrategyCommand(text))
            return false;
        return text.find("attack") != std::string::npos || text.find("pull") != std::string::npos;
    }

    // ---------------------------------------------------------------- attack orders

    struct AttackOrder
    {
        ObjectGuid master;
        ObjectGuid target;
        uint32 lastCheckMs = 0;
        uint32 goneSinceMs = 0; // the target could not be found or attacked since then; 0 = it can
        bool cancelled = false; // called off by the master, dropped on the bot's next update
    };

    std::mutex orderLock;
    std::unordered_map<ObjectGuid, AttackOrder> orders; // by bot
    std::unordered_set<ObjectGuid> calledOff;           // bots whose last word from the master was one that ends attacks: an attack command still waiting in the bot's queue starts no order

    void StartOrder(Player* bot, Player* master, ObjectGuid target)
    {
        AttackOrder order;
        order.master = master->GetGUID();
        order.target = target;
        order.lastCheckMs = getMSTime();
        std::lock_guard<std::mutex> guard(orderLock);
        if (!calledOff.count(bot->GetGUID()))
            orders[bot->GetGUID()] = order;
    }

    // The bot lets go of the ordered target. What its stance makes it do next is up to the stance.
    void DropTarget(Player* bot, PlayerbotAI* botAI, ObjectGuid target)
    {
        if (PullStrategy* pull = PullStrategy::Get(botAI))
            if (pull->HasTarget())
                pull->OnPullEnded();
        AiObjectContext* context = botAI->GetAiObjectContext();
        context->GetValue<GuidVector>("prioritized targets")->Reset();
        context->GetValue<ObjectGuid>("pull target")->Set(ObjectGuid::Empty);
        if (!bot->IsAlive())
            return;
        // It may be on another enemy already (tank assist, an add): that fight goes on.
        Unit* current = context->GetValue<Unit*>("current target")->Get();
        if (current && current->GetGUID() != target)
            return;
        bot->AttackStop();
        bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
        context->GetValue<Unit*>("current target")->Set(nullptr);
        bot->SetSelection(ObjectGuid::Empty);
    }

    // On the bot's own update: ends the order, or puts the bot back on its target.
    void CheckOrder(Player* bot, PlayerbotAI* botAI)
    {
        uint32 const now = getMSTime();
        AttackOrder order;
        {
            std::lock_guard<std::mutex> guard(orderLock);
            auto it = orders.find(bot->GetGUID());
            if (it == orders.end())
                return;
            if (!it->second.cancelled && getMSTimeDiff(it->second.lastCheckMs, now) < ORDER_CHECK_MS)
                return;
            it->second.lastCheckMs = now;
            order = it->second;
        }
        if (!order.cancelled && bot->IsBeingTeleported())
            return;

        Player* master = botAI->GetMaster();
        bool over = order.cancelled || !bot->IsAlive() || !master || master->GetGUID() != order.master || !IsOrdersBot(bot, botAI);
        if (!over && !master->IsBeingTeleported())
            over = !master->IsInWorld() || master->FindMap() != bot->FindMap() || bot->GetExactDist(master) > ATTACK_LEASH;

        Unit* target = over ? nullptr : ObjectAccessor::GetUnit(*bot, order.target);
        if (target && !target->IsAlive())
            over = true;
        else if (!over && (!target || !bot->IsValidAttackTarget(target)))
        {
            if (!order.goneSinceMs)
                order.goneSinceMs = now ? now : 1;
            else if (getMSTimeDiff(order.goneSinceMs, now) >= TARGET_GONE_MS)
                over = true;
        }
        else
            order.goneSinceMs = 0;

        {
            std::lock_guard<std::mutex> guard(orderLock);
            auto it = orders.find(bot->GetGUID());
            if (it == orders.end())
                return;
            if (over)
                orders.erase(it);
            else
                it->second.goneSinceMs = order.goneSinceMs;
        }
        if (over)
        {
            DropTarget(bot, botAI, order.target);
            return;
        }
        if (order.goneSinceMs || bot->GetVehicle())
            return;
        Unit* current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
        if (!current || !current->IsAlive())
            botAI->DoSpecificAction(A_ATTACK_AGAIN, Event(), true);
    }

    // A stock attack command that also notes the order when it comes from the master (a chat command's event has an owner; a raid strategy's has none). Base picks and attacks the target; where it cannot yet (no line of sight), the order still stands and CheckOrder tries again.
    template <class Base>
    class TofuOrderedAttack : public Base
    {
    public:
        TofuOrderedAttack(PlayerbotAI* botAI, std::string const& fallbackTarget = "") : Base(botAI), fallback(fallbackTarget) {}

        // Stock never lets a healer attack the marked target; on an order it takes part as its class does. Execute sorts out the rest.
        bool isUseful() override { return IsOrdersBot(this->bot, this->botAI) || Base::isUseful(); }

        bool Execute(Event event) override
        {
            Player* const self = this->bot;
            PlayerbotAI* const ai = this->botAI;
            bool const own = IsOrdersBot(self, ai);
            if (own && !event.getOwner())
            {
                bool const quiet = ai->HasStrategy("pacifist", BOT_STATE_NON_COMBAT) || ai->HasStrategy("pacifist", BOT_STATE_COMBAT) || ai->HasStrategy("passive", BOT_STATE_NON_COMBAT) || ai->HasStrategy("passive", BOT_STATE_COMBAT);
                if (!Base::isUseful() || (quiet && !TofuBots::Orders::Attacking(self)))
                    return false;
            }
            bool const done = Base::Execute(event);
            if (!own || !event.getOwner() || !self->IsAlive())
                return done;
            AiObjectContext* context = ai->GetAiObjectContext();
            Unit* target = done ? context->template GetValue<Unit*>("current target")->Get() : nullptr;
            if (!target)
                target = fallback.empty() ? ai->GetMaster()->GetSelectedUnit() : context->template GetValue<Unit*>(fallback)->Get();
            if (target && target->IsAlive() && self->IsValidAttackTarget(target))
                StartOrder(self, ai->GetMaster(), target->GetGUID());
            return done;
        }

    private:
        std::string fallback; // the value with the target when Base attacked nothing; empty: the master's selection
    };

    // The ordered target again, after the bot lost it.
    class TofuAttackAgainAction : public AttackAction
    {
    public:
        TofuAttackAgainAction(PlayerbotAI* botAI) : AttackAction(botAI, A_ATTACK_AGAIN) {}

        bool Execute(Event /*event*/) override
        {
            verbose = false;
            ObjectGuid guid;
            {
                std::lock_guard<std::mutex> guard(orderLock);
                auto it = orders.find(bot->GetGUID());
                if (it == orders.end())
                    return false;
                guid = it->second.target;
            }
            Unit* target = ObjectAccessor::GetUnit(*bot, guid);
            if (!target)
                return false;
            context->GetValue<GuidVector>("prioritized targets")->Set({ guid });
            return Attack(target);
        }
    };

    // ---------------------------------------------------------------- summon

    char const* RefusalText(Map::EnterState state)
    {
        switch (state)
        {
            case Map::CANNOT_ENTER_DIFFICULTY_UNAVAILABLE:
                return "Could not come, this difficulty is closed to it";
            case Map::CANNOT_ENTER_NOT_IN_RAID:
                return "Could not come, the group is not a raid";
            case Map::CANNOT_ENTER_CORPSE_IN_DIFFERENT_INSTANCE:
                return "Could not come, its body is somewhere else";
            case Map::CANNOT_ENTER_INSTANCE_BIND_MISMATCH:
                return "Could not come, saved to another copy of the instance";
            case Map::CANNOT_ENTER_TOO_MANY_INSTANCES:
                return "Could not come, too many instances this hour";
            case Map::CANNOT_ENTER_MAX_PLAYERS:
                return "Could not come, the instance is full";
            case Map::CANNOT_ENTER_ZONE_IN_COMBAT:
                return "Could not come, a boss fight is running";
            default:
                return "Could not come, it may not enter this place";
        }
    }

    // What the bot rides, with every vehicle that one rides on (a turret seat of a siege engine), or nullptr when it should leave it: a player sits in it or carries it, or it cannot move.
    Unit* VehicleToBring(Player* bot)
    {
        Unit* base = bot->GetVehicleBase();
        while (base && base->GetVehicleBase())
            base = base->GetVehicleBase();
        if (!base || !base->IsCreature() || !base->IsAlive() || base->HasUnitState(UNIT_STATE_ROOT) || base->GetSpeed(MOVE_RUN) <= 0.0f)
            return nullptr;
        std::vector<Unit*> open{ base };
        while (!open.empty())
        {
            Unit* unit = open.back();
            open.pop_back();
            Vehicle* kit = unit->GetVehicleKit();
            if (!kit)
                continue;
            for (auto const& seat : kit->Seats)
            {
                Unit* passenger = ObjectAccessor::GetUnit(*unit, seat.second.Passenger.Guid);
                if (!passenger)
                    continue;
                if (Player* player = passenger->ToPlayer())
                    if (TofuBots::IsClientPlayer(player))
                        return nullptr;
                open.push_back(passenger);
            }
        }
        return base;
    }

    // The bot decides where its vehicle goes. The seat's flag alone does not say so: the gunner of a turret bolted to a transport has it too (Assault by Air), and that transport flies its own path.
    bool Steers(Player* bot, PlayerbotAI* botAI)
    {
        Unit* base = bot->GetVehicleBase();
        return base && botAI->IsInVehicle(true) && !base->GetVehicleBase() && !base->HasUnitState(UNIT_STATE_ROOT) && base->GetSpeed(MOVE_RUN) > 0.0f && base->GetMotionMaster()->GetCurrentMovementGeneratorType() != WAYPOINT_MOTION_TYPE;
    }

    // The bot and its master sit in, or ride on, the same vehicle.
    bool SharesVehicle(Player* bot, Player* master)
    {
        auto root = [](Unit* unit)
        {
            while (unit->GetVehicleBase())
                unit = unit->GetVehicleBase();
            return unit;
        };
        return bot->GetVehicleBase() && root(bot) == root(master);
    }

    std::atomic<float> wayfarerRange{ 10.0f };

    // False, with a line for the master, when the bot's challenge keeps it from coming.
    bool CheckSummon([[maybe_unused]] Player* summoner, [[maybe_unused]] Player* bot)
    {
#ifdef TOFU_HAS_CHALLENGE_MODES
        if (!summoner->IsInWorld() || !bot->IsInWorld())
            return true;
        if (sChallengeModes->challengeEnabledForPlayer(SETTING_QUEST_XP_ONLY, bot) && (summoner->FindMap() != bot->FindMap() || bot->GetExactDist(summoner) > wayfarerRange))
        {
            TofuBotReport::Say(bot, "Too far to summon, on the Wayfarer challenge");
            return false;
        }
        if (sChallengeModes->isExiled(bot) && ChallengeModes::isOnGMIsland(summoner->GetMapId(), summoner->GetPositionX(), summoner->GetPositionY(), summoner->GetPositionZ()) && !ChallengeModes::isOnGMIsland(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()))
        {
            TofuBotReport::Say(bot, "Could not come, Exiled from GM Island");
            return false;
        }
#endif
        return true;
    }

    class TofuSummonAction : public SummonAction
    {
    public:
        TofuSummonAction(PlayerbotAI* botAI) : SummonAction(botAI, SUMMON_ACTION) {}

        bool Execute(Event event) override
        {
            if (!IsOrdersBot(bot, botAI))
                return SummonAction::Execute(event);

            Player* master = botAI->GetMaster();
            if (!master->IsInWorld() || master->IsBeingTeleported() || bot->IsBeingTeleported())
                return false;
            if (SharesVehicle(bot, master))
                return true;
            if (!CheckSummon(master, bot))
                return false;
            if (master->IsInFlight())
            {
                botAI->TellMaster("Could not come, you are on a flight path.");
                return false;
            }

            // Only a vehicle it steers comes along. A passenger, or a gunner on a fixed turret or on a scripted flight, is left where it is (Chris, 2026-12-24): Leave Vehicle first.
            if (bot->GetVehicle() && !Steers(bot, botAI))
            {
                TofuBotReport::Say(bot, "Did not come, it rides something it cannot steer");
                return false;
            }

            bool const sameMap = master->FindMap() == bot->FindMap();
            if (!sameMap)
            {
                if (master->GetMap()->IsBattlegroundOrArena())
                {
                    botAI->TellMaster("Could not come, you are in a battleground.");
                    return false;
                }
                if (Map::EnterState const state = sMapMgr->PlayerCannotEnter(master->GetMapId(), bot, false))
                {
                    botAI->TellMaster(std::string(RefusalText(state)) + ".");
                    return false;
                }
                // The core sends a bot with its own save to its own copy of the instance.
                if (master->GetMap()->IsDungeon())
                {
                    uint32 const copy = sInstanceSaveMgr->PlayerGetDestinationInstanceId(bot, master->GetMapId(), bot->GetDifficulty(master->GetMap()->IsRaid()));
                    if (copy && copy != master->GetInstanceId())
                    {
                        botAI->TellMaster(std::string(RefusalText(Map::CANNOT_ENTER_INSTANCE_BIND_MISMATCH)) + ".");
                        return false;
                    }
                }
            }

            float const facing = master->GetOrientation();
            float x = master->GetPositionX();
            float y = master->GetPositionY();
            float const z = master->GetPositionZ();
            float const start = GetFollowAngle() - static_cast<float>(M_PI);
            for (uint8 i = 0; i < 8; ++i)
            {
                float const angle = start + i * static_cast<float>(M_PI) / 4.0f;
                float const px = master->GetPositionX() + std::cos(angle) * sPlayerbotAIConfig.FollowDistance;
                float const py = master->GetPositionY() + std::sin(angle) * sPlayerbotAIConfig.FollowDistance;
                if (master->IsWithinLOS(px, py, z))
                {
                    x = px;
                    y = py;
                    break;
                }
            }

            if (bot->GetPet())
                botAI->PetFollow();
            AI_VALUE(std::list<FleeInfo>&, "recently flee info").clear();
            AI_VALUE(LastMovement&, "last movement").clear();

            if (bot->GetVehicle())
            {
                if (Unit* vehicle = sameMap ? VehicleToBring(bot) : nullptr)
                {
                    vehicle->GetMotionMaster()->Clear();
                    vehicle->StopMoving();
                    vehicle->NearTeleportTo(x, y, z, facing);
                    TofuBots::Stances::SpotMoved(bot);
                    TofuBots::Tools::HomeMoved(bot, master->GetMapId(), x, y, z);
                    return true;
                }
                bot->ExitVehicle();
            }

            bot->GetMotionMaster()->Clear();
            // In combat on the same map the bot stays in combat and keeps its target. Another copy of the same instance map needs a full map change.
            uint32 const options = sameMap && bot->IsInCombat() ? uint32(TELE_TO_NOT_LEAVE_COMBAT) : 0;
            bool const otherCopy = !sameMap && master->GetMapId() == bot->GetMapId();
            if (!bot->TeleportTo(master->GetMapId(), x, y, z, facing, options, nullptr, otherCopy))
            {
                botAI->TellMaster("Could not come, it may not enter this place.");
                return false;
            }
            if (sameMap)
            {
                if (bot->GetPet())
                    bot->GetPet()->NearTeleportTo(x, y, z, facing);
                if (bot->GetGuardianPet())
                    bot->GetGuardianPet()->NearTeleportTo(x, y, z, facing);
            }
            TofuBots::Tools::HomeMoved(bot, master->GetMapId(), x, y, z);
            if (botAI->HasStrategy(STAY_NAME, BOT_STATE_NON_COMBAT))
            {
                PositionMap& positions = AI_VALUE(PositionMap&, "position");
                PositionInfo stay = positions[STAY_NAME];
                stay.Set(x, y, z, master->GetMapId());
                positions[STAY_NAME] = stay;
            }
            return true;
        }
    };

    // ---------------------------------------------------------------- reclaim: one report per command

    enum class State
    {
        Pending,
        Done,
        Failed
    };

    struct Entry
    {
        ObjectGuid bot;
        std::string name;
        State state = State::Pending;
        std::string result;
        std::string detail;
        // the run, touched on the bot's own thread only (under the lock)
        uint32 startMs = 0;
        uint32 progressMs = 0;
        Position lastPosition;
        bool running = false; // has set out for its body
    };

    struct Round
    {
        uint32 lastCommandMs = 0;
        std::vector<Entry> entries;
    };

    std::mutex reclaimLock;
    std::unordered_map<ObjectGuid, Round> rounds; // by master

    // Under the lock. The bot's unfinished entry, or nullptr.
    Entry* FindRun(ObjectGuid bot)
    {
        for (auto& [master, round] : rounds)
            for (Entry& entry : round.entries)
                if (entry.bot == bot && entry.state == State::Pending)
                    return &entry;
        return nullptr;
    }

    bool HasRun(ObjectGuid bot)
    {
        std::lock_guard<std::mutex> guard(reclaimLock);
        return FindRun(bot) != nullptr;
    }

    bool HasStartedRunning(ObjectGuid bot)
    {
        std::lock_guard<std::mutex> guard(reclaimLock);
        Entry const* entry = FindRun(bot);
        return entry && entry->running;
    }

    void EndRun(ObjectGuid bot, State state, std::string const& result = "", std::string const& detail = "")
    {
        std::lock_guard<std::mutex> guard(reclaimLock);
        if (Entry* entry = FindRun(bot))
        {
            entry->state = state;
            entry->result = result;
            entry->detail = detail;
        }
    }

    // The master said "reclaim": a round opens even when none of the bots is dead, so he gets an answer.
    void BeginRound(Player* master, std::vector<Player*> const& bots)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(reclaimLock);
        Round& round = rounds[master->GetGUID()];
        round.lastCommandMs = now;
        for (Player* bot : bots)
        {
            Entry entry;
            entry.bot = bot->GetGUID();
            entry.name = bot->GetName();
            entry.startMs = entry.progressMs = now;
            auto it = std::find_if(round.entries.begin(), round.entries.end(), [bot](Entry const& other) { return other.bot == bot->GetGUID(); });
            if (it == round.entries.end())
                round.entries.push_back(entry);
            else if (it->state != State::Pending)
                *it = entry;
        }
    }

    // World thread: posts every round whose bots are all done.
    void UpdateRounds()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, Round>> ready;
        {
            std::lock_guard<std::mutex> guard(reclaimLock);
            for (auto it = rounds.begin(); it != rounds.end();)
            {
                bool open = getMSTimeDiff(it->second.lastCommandMs, now) < GATHER_MS;
                for (Entry& entry : it->second.entries)
                {
                    if (entry.state != State::Pending)
                        continue;
                    if (!ObjectAccessor::FindConnectedPlayer(entry.bot))
                    {
                        entry.state = State::Failed;
                        entry.result = "Offline";
                    }
                    else if (getMSTimeDiff(entry.startMs, now) >= RECLAIM_LIMIT_MS)
                    {
                        entry.state = State::Failed;
                        entry.result = "Could not reach its body";
                    }
                    else
                        open = true;
                }
                if (open)
                {
                    ++it;
                    continue;
                }
                ready.emplace_back(it->first, std::move(it->second));
                it = rounds.erase(it);
            }
        }
        for (auto const& [masterGuid, round] : ready)
        {
            Player* master = ObjectAccessor::FindPlayer(masterGuid);
            if (!master)
                continue;
            if (!round.entries.empty() && std::all_of(round.entries.begin(), round.entries.end(), [](Entry const& entry) { return entry.result == NOT_RELEASED; }))
            {
                std::vector<std::pair<std::string, std::string>> names;
                for (Entry const& entry : round.entries)
                    names.emplace_back(entry.name, "");
                for (std::string const& line : TofuBotReport::ResultLines("Nobody can revive at a corpse yet, press Release Spirit first", names, 0))
                    TofuBots::Channel::MasterLine(master, line);
                continue;
            }
            std::vector<TofuBotReport::BotResult> results;
            for (Entry const& entry : round.entries)
                results.push_back({ entry.name, entry.result, entry.detail, true });
            for (std::string const& line : TofuBotReport::Format("Revived", "at their bodies", results))
                TofuBots::Channel::MasterLine(master, line);
        }
    }

    class TofuReclaimJobTrigger : public Trigger
    {
    public:
        TofuReclaimJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, RECLAIM_JOB) {}

        bool IsActive() override { return bot && HasRun(bot->GetGUID()); }
    };

    class TofuReclaimJobAction : public MovementAction
    {
    public:
        TofuReclaimJobAction(PlayerbotAI* botAI) : MovementAction(botAI, RECLAIM_JOB) {}

        // True while the ghost runs to its body, so follow (below it) cannot call the bot back between two steps. At the body it looks once: it revives or says why not, and the order is over either way (Chris, 2026-12-25).
        bool Execute(Event /*event*/) override
        {
            ObjectGuid const guid = bot->GetGUID();
            if (!IsOrdersBot(bot, botAI))
            {
                EndRun(guid, State::Failed, "No longer yours");
                return false;
            }
            if (bot->IsBeingTeleported())
                return true; // on its way to the graveyard, or summoned
            if (!bot->HasPlayerFlag(PLAYER_FLAGS_GHOST))
            {
                EndRun(guid, State::Failed, NOT_RELEASED);
                return false;
            }
            Corpse* corpse = bot->GetCorpse();
            if (!corpse)
            {
                bool const elsewhere = bot->HasCorpse();
                EndRun(guid, State::Failed, elsewhere ? "Body is on another map, summon it there first" : "No body to return to");
                return false;
            }
            // The core's own test (WorldSession::HandleReclaimCorpseOpcode).
            if (corpse->IsInMap(bot) && corpse->IsWithinDist(bot, CORPSE_RECLAIM_RADIUS, true))
            {
                if (HasStartedRunning(guid))
                {
                    bot->GetMotionMaster()->Clear();
                    bot->StopMoving();
                }
                time_t const allowed = time_t(corpse->GetGhostTime() + bot->GetCorpseReclaimDelay(corpse->GetType() == CORPSE_RESURRECTABLE_PVP));
                time_t const today = GameTime::GetGameTime().count();
                if (allowed > today)
                {
                    EndRun(guid, State::Failed, "Timer not done", std::to_string(allowed - today) + " s");
                    return false;
                }
                WorldPacket reclaim(CMSG_RECLAIM_CORPSE);
                reclaim << guid;
                bot->GetSession()->HandleReclaimCorpseOpcode(reclaim);
                if (bot->IsAlive())
                    EndRun(guid, State::Done);
                else
                    EndRun(guid, State::Failed, "The server refused to revive it");
                return true;
            }

            // A ghost runs to its body only while its master lives; with a dead master it stays with him (Chris, 2026-12-25).
            if (!botAI->GetMaster()->IsAlive())
            {
                EndRun(guid, State::Failed, "Too far from its body", std::to_string(static_cast<uint32>(bot->GetExactDist(corpse))) + " yd");
                return false;
            }

            uint32 const now = getMSTime();
            bool stuck = false;
            {
                std::lock_guard<std::mutex> guard(reclaimLock);
                Entry* entry = FindRun(guid);
                if (!entry)
                    return false;
                if (!entry->running || bot->GetExactDist(&entry->lastPosition) > PROGRESS_YARDS)
                {
                    entry->running = true;
                    entry->lastPosition = bot->GetPosition();
                    entry->progressMs = now;
                }
                stuck = getMSTimeDiff(entry->progressMs, now) >= STUCK_MS;
            }
            if (stuck)
            {
                EndRun(guid, State::Failed, "Could not reach its body");
                return false;
            }
            MoveTo(corpse->GetMapId(), corpse->GetPositionX(), corpse->GetPositionY(), corpse->GetPositionZ(), false, false);
            return true;
        }
    };

    // ---------------------------------------------------------------- ghosts

    // A stock action an own bot does not do by itself outside battlegrounds.
    template <class Base>
    class TofuNotByItself : public Base
    {
    public:
        TofuNotByItself(PlayerbotAI* botAI) : Base(botAI) {}

        bool isUseful() override
        {
            if (!this->bot->InBattleground() && IsOrdersBot(this->bot, this->botAI))
                return false;
            return Base::isUseful();
        }
    };

    class TofuReleaseAction : public ReleaseSpiritAction
    {
    public:
        TofuReleaseAction(PlayerbotAI* botAI) : ReleaseSpiritAction(botAI) {}

        bool Execute(Event event) override
        {
            if (bot->InBattleground() || !IsOrdersBot(bot, botAI))
                return ReleaseSpiritAction::Execute(event);
            bool const masterReleased = !event.getPacket().empty(); // his own release, not a command
            if (bot->IsAlive())
            {
                if (!masterReleased)
                    botAI->TellMaster("Not dead, nothing to release.");
                return false;
            }
            if (bot->HasPlayerFlag(PLAYER_FLAGS_GHOST))
            {
                if (!masterReleased)
                    botAI->TellMaster("Released already.");
                return false;
            }
            IncrementDeathCount();
            bot->DurabilityRepairAll(false, 1.0f, false);
            WorldPacket release(CMSG_REPOP_REQUEST);
            release << uint8(0);
            bot->GetSession()->HandleRepopRequestOpcode(release);
            botAI->TellMaster("Released its spirit.");
            return true;
        }
    };

    // A ghost keeps the movement mode it had alive: only a bot on Follow follows (the dead engine has its own "follow").
    class TofuGhostMultiplier : public Multiplier
    {
    public:
        TofuGhostMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_GHOST) {}

        float GetValue(Action* action) override
        {
            if (!action || action->getName() != FOLLOW_NAME || !IsOrdersBot(bot, botAI))
                return 1.0f;
            return botAI->HasStrategy(FOLLOW_NAME, BOT_STATE_NON_COMBAT) ? 1.0f : 0.0f;
        }
    };

    class TofuDeadStrategy : public DeadStrategy
    {
    public:
        TofuDeadStrategy(PlayerbotAI* botAI) : DeadStrategy(botAI) {}

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            DeadStrategy::InitTriggers(triggers);
            triggers.push_back(new TriggerNode(RECLAIM_JOB, { NextAction(RECLAIM_JOB, ACTION_MOVE + 9.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            DeadStrategy::InitMultipliers(multipliers);
            multipliers.push_back(new TofuGhostMultiplier(botAI));
        }
    };

    // ---------------------------------------------------------------- registration

    class TofuOrdersStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuOrdersStrategyContext() { creators[DEAD_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDeadStrategy(botAI); }; }
    };

    class TofuOrdersTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuOrdersTriggerContext() { creators[RECLAIM_JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuReclaimJobTrigger(botAI); }; }
    };

    class TofuOrdersActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuOrdersActionContext()
        {
            creators["attack my target"] = [](PlayerbotAI* botAI) -> Action* { return new TofuOrderedAttack<AttackMyTargetAction>(botAI); };
            creators["attack rti target"] = [](PlayerbotAI* botAI) -> Action* { return new TofuOrderedAttack<AttackRtiTargetAction>(botAI, "rti target"); };
            creators["pull my target"] = [](PlayerbotAI* botAI) -> Action* { return new TofuOrderedAttack<PullMyTargetAction>(botAI); };
            creators["pull rti target"] = [](PlayerbotAI* botAI) -> Action* { return new TofuOrderedAttack<PullRtiTargetAction>(botAI, "rti target"); };
            creators[A_ATTACK_AGAIN] = [](PlayerbotAI* botAI) -> Action* { return new TofuAttackAgainAction(botAI); };
            creators[SUMMON_ACTION] = [](PlayerbotAI* botAI) -> Action* { return new TofuSummonAction(botAI); };
            creators[RECLAIM_JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuReclaimJobAction(botAI); };
            creators["release"] = [](PlayerbotAI* botAI) -> Action* { return new TofuReleaseAction(botAI); };
            creators["auto release"] = [](PlayerbotAI* botAI) -> Action* { return new TofuNotByItself<AutoReleaseSpiritAction>(botAI); };
            creators["find corpse"] = [](PlayerbotAI* botAI) -> Action* { return new TofuNotByItself<FindCorpseAction>(botAI); };
            creators["revive from corpse"] = [](PlayerbotAI* botAI) -> Action* { return new TofuNotByItself<ReviveFromCorpseAction>(botAI); };
            creators["repop"] = [](PlayerbotAI* botAI) -> Action* { return new TofuNotByItself<RepopAction>(botAI); };
        }
    };

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuOrdersStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuOrdersTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuOrdersActionContext());
    }

    // ---------------------------------------------------------------- the master's chat

    // The own bots of the master among those who hear the line.
    bool Hears(Player* master, Player* bot)
    {
        if (!bot || bot == master || !bot->IsInWorld())
            return false;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        return botAI && botAI->GetMaster() == master && IsOrdersBot(bot, botAI) && !TofuReception::Ignoring(bot);
    }

    void OnMasterLine(Player* master, std::vector<Player*> const& bots, std::string const& msg)
    {
        std::string const text = Trimmed(msg);
        if (StartsAttack(text))
        {
            std::lock_guard<std::mutex> guard(orderLock);
            for (Player* bot : bots)
                calledOff.erase(bot->GetGUID());
        }
        if (EndsAttack(text))
        {
            std::lock_guard<std::mutex> guard(orderLock);
            for (Player* bot : bots)
            {
                calledOff.insert(bot->GetGUID());
                auto it = orders.find(bot->GetGUID());
                if (it != orders.end() && it->second.master == master->GetGUID())
                    it->second.cancelled = true;
            }
        }
        if (TofuBots::Orders::IsMoveCommand(text))
            for (Player* bot : bots)
                EndRun(bot->GetGUID(), State::Failed, "Called away by your movement command");
        if (text == "stop" || text == "stop action")
            for (Player* bot : bots)
                EndRun(bot->GetGUID(), State::Failed, "Stopped by you");
        if (text == CMD_RECLAIM)
        {
            std::vector<Player*> dead;
            for (Player* bot : bots)
                if (!bot->IsAlive() && !bot->InBattleground())
                    dead.push_back(bot);
            BeginRound(master, dead);
        }
    }

    bool IsOrderLine(std::string const& msg)
    {
        std::string const text = Trimmed(msg);
        return text == CMD_RECLAIM || StartsAttack(text) || EndsAttack(text) || TofuBots::Orders::IsMoveCommand(text);
    }
}

namespace TofuBots::Orders
{
    // A line with a "@..." prefix may not be meant for every bot, so it is left out.
    bool IsMoveCommand(std::string const& msg)
    {
        std::string const text = Trimmed(msg);
        if (text == FOLLOW_NAME || text == STAY_NAME)
            return true;
        return IsStrategyCommand(text) && (text.find("+follow") != std::string::npos || text.find("+stay") != std::string::npos || text.find("+hold ground") != std::string::npos);
    }

    bool Attacking(Player* bot)
    {
        std::lock_guard<std::mutex> guard(orderLock);
        auto it = orders.find(bot->GetGUID());
        return it != orders.end() && !it->second.cancelled;
    }

    void CallOffAttack(Player* bot)
    {
        std::lock_guard<std::mutex> guard(orderLock);
        if (auto it = orders.find(bot->GetGUID()); it != orders.end())
            it->second.cancelled = true;
    }
}

class TofuBotOrders_WorldScript : public WorldScript
{
public:
    TofuBotOrders_WorldScript() : WorldScript("TofuBotOrders_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        wayfarerRange = std::max(0.0f, sConfigMgr->GetOption<float>("TofuBotsAdjustments.Summon.WayfarerRange", 10.0f));
        TofuAutonomousAlt::SetSummonCheck(&CheckSummon);
    }

    void OnUpdate(uint32 diff) override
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
            LOG_INFO("module", "TofuBotsAdjustments: orders for own bots enabled (attack until the target is dead or {:.0f} yards from the master; summon always, vehicles included, without reviving; dead bots wait for release or reclaim and follow as ghosts).", ATTACK_LEASH);
        }
        timer += diff;
        if (timer < REPORT_CHECK_MS)
            return;
        timer = 0;
        UpdateRounds();
    }

private:
    bool registered = false;
    uint32 timer = 0;
};

class TofuBotOrders_PlayerScript : public PlayerScript
{
public:
    TofuBotOrders_PlayerScript() : PlayerScript("TofuBotOrders_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_PLAYER_RESURRECT, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) {}

    using PlayerScript::OnPlayerCanUseChat; // keep the base overloads visible

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!player || !player->IsInWorld())
            return;
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
            CheckOrder(player, botAI);
    }

    // However it came back to life (its corpse, a resurrection, an instance portal), the run is over.
    void OnPlayerResurrect(Player* player, float /*restore_percent*/, bool& /*applySickness*/) override
    {
        if (player && GET_PLAYERBOT_AI(player))
            EndRun(player->GetGUID(), State::Done);
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        EndRun(player->GetGUID(), State::Failed, "Offline");
        std::lock_guard<std::mutex> guard(orderLock);
        orders.erase(player->GetGUID());
        calledOff.erase(player->GetGUID());
    }

    // The lines are only noted, never blocked.
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Player* receiver) override
    {
        if (player && receiver && IsOrderLine(msg) && Hears(player, receiver))
            OnMasterLine(player, { receiver }, msg);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Group* group) override
    {
        if (!player || !group || !IsOrderLine(msg))
            return true;
        std::vector<Player*> bots;
        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
            if (Hears(player, itr->GetSource()))
                bots.push_back(itr->GetSource());
        OnMasterLine(player, bots, msg);
        return true;
    }
};

void AddSC_tofubots_orders()
{
    new TofuBotOrders_WorldScript();
    new TofuBotOrders_PlayerScript();
}
