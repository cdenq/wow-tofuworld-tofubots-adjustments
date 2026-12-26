/*
 * mod-tofubots-adjustments, bot questing (Tofu Worldview): questing commands for a player's own bots.
 *
 * Whisper commands (from the bot's master only; random bots and selfbots ignore them, autonomous alts obey only while grouped with that player):
 *   ride           the bot walks to the master's target and clicks it: vehicles and quest NPCs that seat or summon on click. When the master targets a player (this bot, another bot, or anyone) or nothing, the bot takes the nearest such creature to itself within RIDE_SEARCH_RANGE (which can be the master's own vehicle when it has a free seat). Stock "enter vehicle" works only within 5 yards and only on creatures that are vehicles; stock "leave vehicle" stays the exit. A mount that needs a lance (Argent Tournament and Trial of the Champion mounts: the core refuses them without aura 62853 Lance Equipped) makes the bot equip a lance from its bags as soon as it gets the command; when it does not end up on the mount, or once it leaves it, it puts its own weapons back on.
 *   vcast <x>      the bot casts a spell of the vehicle it sits in, by name, by bar slot 1 to 6, or by spell ID (or a spell link), on the master's target (ground spells at the target's position). "vcast ?" whispered to a bot is answered with its vehicle's spells as links, "Vehicle spells (<vehicle>): 1 <link> 2 <link> ..." (TofuBot's window reads that line); in party or raid chat all bots that hear it share one report, a block per kind of vehicle and seat (BotRideReport.cpp).
 *   qitem [item]   the bot takes the master's target (without attacking it), walks into range and line of sight, stops, gets off its mount, and uses the quest item on it. The order lasts until the cast is over: nothing the bot does by itself breaks it, Follow included (BotOrderedCast.h), a cast that something else broke is tried again up to three times, a fight waits for it, and a command of the master ends it. With no item named it picks the quest item that fits the target best, by the spell's conditions, nearby-entry conditions, and spell focus, by a creature whose SmartAI answers that spell, and by the open objectives of the item's own quest. With nothing targeted (or a player targeted) it searches QITEM_SEARCH_RANGE around the master for the creature or object that data or an open objective ties to one of its items, one that answered the item within ANSWERED_MS only when there is no other, and the master's other bots use the same target. Stock "use" checks the item's spell against the bot itself before it reads any target, so unit-targeted quest items fail silently. "qitem ?" whispers one line per usable quest item, "Quest item: <link>x<count>", the items qitem picks from.
 *   qsync          quest sync (BotQuestTally.cpp): the bot gets every quest of the master's log it lacks and can take, with his progress and quest items, and one report in the Playerbots channel says what each bot got, what it still lacks and what it must do to catch up (turn in or finish an earlier quest of the chain, pick one up from its giver, reach its level), and the quests a bot has that he does not. Bots that hear the same line share one run and one report.
 *   qhard [all]    quest wipe (BotQuestTally.cpp): the bot abandons every quest in its log and on its quest shelf and gets nothing back; "qhard all" does it for every own bot of his in his group. One report in the Playerbots channel.
 *   qnpc           the bot walks to the quest giver the master targets, turns in every quest it has complete there, then accepts the quests there that the master has in his log or has turned in (any quest it can take when he is not on its map), as a player at the NPC would (the giver's scripts run). For a quest of that giver with listed class and faction copies (TofuQuestVersions) that the bot cannot have for class or race, it turns in or accepts its own copy on the spot, as if that copy's own quest giver stood next to it. A targeted flight master works too: the bot learns its flight path. Each bot says what it did; the tally posts how many of his bots got it done.
 * Automatic, while the feature is on:
 *   vehicle follow a bot driving a vehicle moves the vehicle after the master, or after the master's vehicle, at the bot's formation slot (its distance and angle from the leader's facing), so vehicles keep the formation while moving; with no slot (melee) at VEHICLE_FOLLOW_DISTANCE and a random angle. Stock follow moves the bot's body, not the vehicle.
 *   spell mirror   when the master presses a spell of a vehicle he drives, whether or not his own cast works, each bot of his in another vehicle that has the same spell casts it once on the same target or position, as soon as its own range, line of sight, and cooldowns allow within MIRROR_HOLD_MS of the press. Pressing again renews it.
 *   spell list     when the bot takes a vehicle seat that can cast, its vehicle's spells are listed once, in the same blocks as "vcast ?" in party chat, together with the other bots that sat down in the same moment; again after it changes vehicle. After a "ride" in party or raid chat the ride report lists them instead (BotRideReport.cpp).
 *
 * No playerbots file is edited. Triggers, actions, and the strategy "tofu questing" are registered into the ten class registries (public statics of the class AiObjectContexts) on the first world tick, as bot spells does, and "+tofu questing" is appended to playerbots' CombatStrategies and NonCombatStrategies every tick so it survives strategy resets. Random bots are built from the RandomBot lists and never get it; who may command is also checked in the actions.
 */

#include "ConditionMgr.h"
#include "Config.h"
#include "Creature.h"
#include "GameObject.h"
#include "CellImpl.h"
#include "Group.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Transport.h"
#include "Vehicle.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "ItemPackets.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "Multiplier.h"
#include "ChatHelper.h"
#include "Event.h"
#include "Formations.h"
#include "LastMovementValue.h"
#include "MovementActions.h"
#include "NewRpgBaseAction.h"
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

#include "BotController.h"
#include "BotOrderedCast.h"
#include "BotQuestTally.h"
#include "BotRideReport.h"
#include "BotRiding.h"
#include "BotOrders.h"
#include "BotStances.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"
#include "TofuQuestReward.h"
#include "TofuQuestVersions.h"
#include "TofuReception.h"
#include "CreatureAI.h"
#include "GameObjectAI.h"
#include "SmartAI.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu questing";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;

    std::string const CMD_RIDE = "ride";
    std::string const CMD_VCAST = "vcast";
    std::string const CMD_QITEM = "qitem";
    std::string const CMD_QSYNC = "qsync";
    std::string const CMD_QNPC = "qnpc";
    std::string const CMD_QHARD = "qhard";

    std::string const ACT_RIDE = "tofu ride";
    std::string const ACT_VCAST = "tofu vcast";
    std::string const ACT_QITEM = "tofu qitem";
    std::string const ACT_QSYNC = "tofu qsync";
    std::string const ACT_QNPC = "tofu qnpc";
    std::string const ACT_QHARD = "tofu qhard";
    std::string const QNPC_JOB = "tofu qnpc job";
    std::string const JOB = TofuBots::OrderedCast::QUEST_JOB_ACTION;
    std::string const VEHICLE_FOLLOW = "tofu vehicle follow";
    std::string const VEHICLE_MIRROR = "tofu vehicle mirror";
    std::string const VEHICLE_ANNOUNCE = "tofu vehicle announce";
    std::string const LANCE_RESTORE = "tofu lance restore";
    std::string const LANCE_MULTIPLIER = "tofu lance";
    std::string const EQUIP_UPGRADES_ACTION = "equip upgrades packet action"; // stock: swaps in "better" gear now and then, which would take the lance off

    // Lance-gated mounts (core 020e207): the spell script below refuses the click spells of the stabled Argent Tournament mounts, and the creature AI below refuses the Trial of the Champion mounts, without the aura that a lance gives on equip.
    constexpr uint32 SPELL_LANCE_EQUIPPED = 62853;
    std::string const TOURNAMENT_MOUNT_SCRIPT = "spell_gen_summon_tournament_mount";
    std::string const TOC5_VEHICLE_SCRIPT = "npc_toc5_player_vehicle";
    constexpr uint32 SEAT_GRACE_MS = 3 * IN_MILLISECONDS; // a click that summons the mount seats the bot a moment later

    constexpr uint32 JOB_TIMEOUT_MS = 30 * IN_MILLISECONDS;
    constexpr uint32 RETRY_MS = 700; // qitem: between two tries
    constexpr float RIDE_DISTANCE = 3.0f;
    constexpr float RIDE_SEARCH_RANGE = 40.0f;
    constexpr float NO_TARGET_DISTANCE = 4.0f;
    constexpr float GAMEOBJECT_SEARCH_RANGE = 15.0f;  // qitem: objects this close to the master's target count for object items
    constexpr float QITEM_SEARCH_RANGE = 8.0f;        // qitem with nothing targeted: creatures and objects this close to the master count (Chris, 2026-12-07)
    constexpr uint32 SHARED_PICK_MS = 3 * IN_MILLISECONDS;
    constexpr uint32 ANSWERED_MS = 60 * IN_MILLISECONDS; // qitem with nothing targeted: a creature whose script answered the item comes last for this long, since most answer once and then leave or fight
    constexpr int32 SCORE_ANSWERED = 1; // below any other pick with evidence
    constexpr int32 SCORE_DATA = 8;
    constexpr int32 SCORE_OBJECTIVE = 4;
    constexpr int32 SCORE_LOGGED = 2;
    constexpr float VEHICLE_FOLLOW_DISTANCE = 6.0f;      // vehicle follow with no formation slot (melee)
    constexpr float VEHICLE_SLOT_MOVE = 1.0f;            // vehicle follow: re-issue the follow when the slot's distance moves more than this many yards
    constexpr float VEHICLE_SLOT_TURN = static_cast<float>(M_PI) / 18.0f; // or its angle more than 10 degrees
    constexpr uint8 VEHICLE_BAR_SLOTS = 6;
    constexpr uint32 MIRROR_HOLD_MS = 3 * IN_MILLISECONDS; // spell mirror: how long after the master's press a bot may still cast the spell (Chris, 2026-12-21)

    struct Settings
    {
        bool enable = false;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Questing.Enable", false);
        settings = s;
    }

    enum class JobType
    {
        Ride,
        QuestItem
    };

    // A command that needs the bot to walk first. Created by the chat action, carried out over the next ticks by the job action, dropped when done, on failure, or after JOB_TIMEOUT_MS.
    struct Job
    {
        JobType type = JobType::Ride;
        ObjectGuid unitTarget;      // Ride: what to click. QuestItem: the unit the item is used on, or the unit the bot walks to.
        ObjectGuid goTarget;        // QuestItem: the object the item is used on.
        std::optional<Position> dest; // QuestItem: ground target, or the place to walk to when there is no target.
        bool destIsSpellTarget = false;
        ObjectGuid item;
        uint32 spellId = 0;
        uint32 startMs = 0;
        bool casting = false;       // QuestItem: the item is in use now (BotOrderedCast.h)
        uint8 tries = 0;            // QuestItem: how often it was used
        uint32 retryMs = 0;         // QuestItem: the last try was refused or broken then
        std::string text;           // QuestItem: "[item] on <target>", for the report
        bool needsLance = false;    // Ride: the target refuses riders without SPELL_LANCE_EQUIPPED
    };

    // A lance the ride command equipped, and the weapons it replaced, put back once the bot is not on the mount.
    struct LanceSwap
    {
        ObjectGuid lance;
        ObjectGuid mainHand;
        ObjectGuid offHand;
        bool seated = false;        // the bot has sat in a vehicle since the swap
        uint32 clickMs = 0;         // when the bot clicked the mount; 0 = not yet
    };

    // The master's last press of one vehicle spell, waiting for the bot to be able to cast it.
    struct MirrorCast
    {
        uint32 spellId = 0;
        ObjectGuid unitTarget;
        std::optional<Position> dest;
        uint32 pressMs = 0;
    };

    // Per-bot state, keyed by bot GUID. Bots update on their map's thread and the mirror's packet hook runs with the master's session, so every access takes the lock.
    std::mutex stateLock;
    std::unordered_map<ObjectGuid, Job> jobs;
    std::unordered_map<ObjectGuid, std::vector<MirrorCast>> mirrors; // bot -> one entry per spell, newest press last
    // The follow a bot's vehicle was last given: whom it follows, and at what distance and angle from his facing.
    struct VehicleFollow
    {
        ObjectGuid leader;
        float distance = 0.0f;
        float angle = 0.0f;
        bool slotted = false;   // from a formation slot; false = VEHICLE_FOLLOW_DISTANCE at a random angle
    };
    std::unordered_map<ObjectGuid, VehicleFollow> vehicleLeaders;
    std::unordered_map<ObjectGuid, ObjectGuid> announcedVehicles; // bot -> the vehicle whose spells it last whispered
    std::unordered_map<ObjectGuid, LanceSwap> lanceSwaps;

    // qnpc: the quest giver a bot is walking to, for which master, since when.
    struct GiverJob
    {
        ObjectGuid giver;
        ObjectGuid master;
        std::string giverName;
        uint32 startMs = 0;
    };
    std::unordered_map<ObjectGuid, GiverJob> giverJobs;

    // The target one bot of a master picked for qitem with nothing targeted, so his other bots use the same one. Kept for SHARED_PICK_MS.
    struct SharedPick
    {
        ObjectGuid target;
        uint32 timeMs = 0;
    };
    std::unordered_map<ObjectGuid, SharedPick> sharedPicks; // master -> pick

    // When a bot last used a quest item on a creature whose script answers it.
    struct Answered
    {
        uint32 spellId = 0;
        uint32 timeMs = 0;
    };
    std::unordered_map<ObjectGuid, Answered> answered; // creature -> last use

    void ClearState(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        jobs.erase(guid);
        mirrors.erase(guid);
        vehicleLeaders.erase(guid);
        announcedVehicles.erase(guid);
        lanceSwaps.erase(guid);
        sharedPicks.erase(guid);
        giverJobs.erase(guid);
    }

    void SetGiverJob(ObjectGuid guid, GiverJob const& job)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        giverJobs[guid] = job;
    }

    std::optional<GiverJob> GetGiverJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = giverJobs.find(guid);
        if (it == giverJobs.end())
            return std::nullopt;
        return it->second;
    }

    void DropGiverJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        giverJobs.erase(guid);
    }

    bool HasGiverJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        return giverJobs.count(guid) != 0;
    }

    void SetJob(ObjectGuid guid, Job const& job)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        jobs[guid] = job;
    }

    std::optional<Job> GetJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = jobs.find(guid);
        if (it == jobs.end())
            return std::nullopt;
        return it->second;
    }

    void DropJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        jobs.erase(guid);
    }

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        return jobs.count(guid) != 0;
    }

    // A command of the master ends a quest item order given before it, the cast included.
    bool CallOffQuestItem(Player* bot, uint32 beforeMs)
    {
        std::optional<Job> const job = GetJob(bot->GetGUID());
        if (!job || job->type != JobType::QuestItem || !TofuBots::OrderedCast::GivenBefore(job->startMs, beforeMs))
            return false;
        DropJob(bot->GetGUID());
        TofuBots::OrderedCast::Break(bot, TofuBots::OrderedCast::Owner::QuestItem);
        return true;
    }

    void SetLanceSwap(ObjectGuid guid, LanceSwap const& swap)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        lanceSwaps[guid] = swap;
    }

    std::optional<LanceSwap> GetLanceSwap(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = lanceSwaps.find(guid);
        if (it == lanceSwaps.end())
            return std::nullopt;
        return it->second;
    }

    bool HasLanceSwap(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        return lanceSwaps.count(guid) != 0;
    }

    void DropLanceSwap(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        lanceSwaps.erase(guid);
    }

    void NoteLanceClick(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = lanceSwaps.find(guid);
        if (it != lanceSwaps.end())
            it->second.clickMs = std::max<uint32>(1, getMSTime());
    }

    void NoteLanceSeated(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = lanceSwaps.find(guid);
        if (it != lanceSwaps.end())
            it->second.seated = true;
    }

    // A bot whose master is a real player playing through a client, and which is not a random bot or a selfbot. An autonomous alt counts only while it is grouped with that player.
    bool IsPlayersBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!settings.enable || !bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        switch (TofuBots::GetBotType(bot))
        {
            case TofuBots::BotType::AltBot:
            case TofuBots::BotType::AddclassBot:
                return true;
            case TofuBots::BotType::AutonomousAlt:
                return TofuAutonomousAlt::IsAltWithRealPlayer(bot);
            default:
                return false;
        }
    }

    // The master, when the command came from him and this bot obeys questing commands; nullptr otherwise.
    Player* CommandingMaster(Player* bot, PlayerbotAI* botAI, Event& event)
    {
        if (!IsPlayersBot(bot, botAI))
            return nullptr;
        Player* master = botAI->GetMaster();
        if (event.getOwner() != master)
            return nullptr;
        return master;
    }

    std::string Lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    std::string Trim(std::string const& text)
    {
        size_t const first = text.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return "";
        size_t const last = text.find_last_not_of(" \t\r\n");
        return text.substr(first, last - first + 1);
    }

    // ---------------------------------------------------------------- vehicles

    // The creature of the vehicle the bot sits in, when its seat may cast and the vehicle is alive; nullptr otherwise.
    Creature* CastingVehicle(Player* bot, VehicleSeatEntry const** seatOut = nullptr)
    {
        Vehicle* vehicle = bot->GetVehicle();
        if (!vehicle)
            return nullptr;
        VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
        if (!seat || !(seat->m_flags & VEHICLE_SEAT_FLAG_CAN_CAST))
            return nullptr;
        Unit* base = vehicle->GetBase();
        if (!base || !base->IsAlive())
            return nullptr;
        if (seatOut)
            *seatOut = seat;
        return base->ToCreature();
    }

    bool VehicleHasSpell(Creature* vehicle, uint32 spellId)
    {
        if (!vehicle || !spellId)
            return false;
        for (uint8 i = 0; i < MAX_CREATURE_SPELLS; ++i)
            if (vehicle->m_spells[i] == spellId)
                return true;
        return false;
    }

    // Vehicle spell by bar slot (1 to 6), by spell ID or spell link, or by name (case-insensitive), from the vehicle's own spell list.
    uint32 FindVehicleSpell(Creature* vehicle, std::string const& query)
    {
        if (!vehicle || query.empty())
            return 0;
        if (query.size() == 1 && query[0] >= '1' && query[0] < static_cast<char>('1' + VEHICLE_BAR_SLOTS))
        {
            uint32 const spellId = vehicle->m_spells[query[0] - '1'];
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            return (info && !info->IsPassive()) ? spellId : 0;
        }
        // A spell ID ("vcast 62345") or a spell link ("|Hspell:62345|h[...]|h").
        std::string digits = query;
        size_t const linkAt = query.find("Hspell:");
        if (linkAt != std::string::npos)
            digits = query.substr(linkAt + 7);
        size_t const digitsEnd = digits.find_first_not_of("0123456789");
        if (digitsEnd != 0 && (linkAt != std::string::npos || digitsEnd == std::string::npos))
        {
            uint32 const spellId = static_cast<uint32>(std::strtoul(digits.substr(0, digitsEnd).c_str(), nullptr, 10));
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            return (info && !info->IsPassive() && VehicleHasSpell(vehicle, spellId)) ? spellId : 0;
        }
        std::string const wanted = Lower(query);
        for (uint8 i = 0; i < MAX_CREATURE_SPELLS; ++i)
        {
            SpellInfo const* info = sSpellMgr->GetSpellInfo(vehicle->m_spells[i]);
            if (!info || info->IsPassive() || !info->SpellName[LOCALE_enUS])
                continue;
            if (Lower(info->SpellName[LOCALE_enUS]) == wanted)
                return info->Id;
        }
        return 0;
    }

    // "Vehicle spells (<vehicle>): 1 <link> 2 <link> ..." for the bar slots that hold a castable spell, or a line saying there are none.
    std::string VehicleSpellText(Creature* vehicle)
    {
        std::string list;
        for (std::string const& piece : TofuBots::RideReport::SpellPieces(vehicle))
            list += " " + piece;
        if (list.empty())
            return "My vehicle (" + vehicle->GetName() + ") has no spells I can cast.";
        return "Vehicle spells (" + vehicle->GetName() + "):" + list;
    }

    // Something the bot could get on: a click-to-ride creature with spell click data, or a vehicle with a free seat.
    bool CanRide(Unit* target)
    {
        if (!target || !target->IsAlive())
            return false;
        if (target->HasNpcFlag(UNIT_NPC_FLAG_SPELLCLICK) && target->IsCreature())
        {
            SpellClickInfoMapBounds const clicks = sObjectMgr->GetSpellClickInfoMapBounds(target->GetEntry());
            if (clicks.first != clicks.second)
                return true;
        }
        Vehicle* kit = target->GetVehicleKit();
        return kit && kit->GetAvailableSeatCount();
    }

    // The nearest creature to the bot, within RIDE_SEARCH_RANGE, that it could get on and that is not hostile to it.
    Unit* NearestRideTarget(Player* bot)
    {
        std::list<Unit*> units;
        Acore::AnyUnitInObjectRangeCheck check(bot, RIDE_SEARCH_RANGE);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, units, check);
        Cell::VisitObjects(bot, searcher, RIDE_SEARCH_RANGE);
        Unit* best = nullptr;
        float bestDist = RIDE_SEARCH_RANGE + 1.0f;
        for (Unit* unit : units)
        {
            if (!unit || !unit->IsCreature() || unit->IsPlayer() || bot->IsHostileTo(unit) || !CanRide(unit))
                continue;
            float const dist = bot->GetDistance(unit);
            if (dist < bestDist)
            {
                best = unit;
                bestDist = dist;
            }
        }
        return best;
    }

    // ---------------------------------------------------------------- lances

    std::vector<Item*> BagItems(Player* bot);

    // True when the core refuses to seat a rider on this creature without SPELL_LANCE_EQUIPPED: its AI is the Trial of the Champion player mount, or one of its click spells has the tournament mount script or needs the aura as a caster aura.
    bool NeedsLance(Unit* target)
    {
        Creature* creature = target ? target->ToCreature() : nullptr;
        if (!creature)
            return false;
        if (creature->GetScriptName() == TOC5_VEHICLE_SCRIPT)
            return true;
        uint32 const entry = target->GetVehicleKit() ? target->GetVehicleKit()->GetCreatureEntry() : target->GetEntry();
        SpellClickInfoMapBounds const clicks = sObjectMgr->GetSpellClickInfoMapBounds(entry);
        for (auto itr = clicks.first; itr != clicks.second; ++itr)
        {
            uint32 const spellId = itr->second.spellId;
            if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId))
                if (info->CasterAuraSpell == SPELL_LANCE_EQUIPPED)
                    return true;
            SpellScriptsBounds const scripts = sObjectMgr->GetSpellScriptsBounds(spellId);
            for (auto script = scripts.first; script != scripts.second; ++script)
                if (sObjectMgr->GetScriptName(script->second) == TOURNAMENT_MOUNT_SCRIPT)
                    return true;
        }
        return false;
    }

    // An item that gives SPELL_LANCE_EQUIPPED when equipped (Argent Lance 46106, Alliance Lance 46069, Horde Lance 46070 in stock data).
    bool IsLance(ItemTemplate const* proto)
    {
        if (!proto)
            return false;
        for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
            if (proto->Spells[i].SpellId == static_cast<int32>(SPELL_LANCE_EQUIPPED) && proto->Spells[i].SpellTrigger == ITEM_SPELLTRIGGER_ON_EQUIP)
                return true;
        return false;
    }

    std::string EquipErrorText(InventoryResult result)
    {
        switch (result)
        {
            case EQUIP_ERR_CANT_EQUIP_LEVEL_I:
                return "my level is too low";
            case EQUIP_ERR_CANT_EQUIP_SKILL:
            case EQUIP_ERR_NO_REQUIRED_PROFICIENCY:
            case EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM:
            case EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM2:
                return "I cannot use it";
            case EQUIP_ERR_INVENTORY_FULL:
            case EQUIP_ERR_BAG_FULL:
                return "my bags are full";
            case EQUIP_ERR_YOU_ARE_DEAD:
                return "I am dead";
            case EQUIP_ERR_NOT_IN_COMBAT:
            case EQUIP_ERR_NOT_DURING_ARENA_MATCH:
                return "not right now";
            default:
                return "equip error " + std::to_string(static_cast<uint32>(result));
        }
    }

    // Equips an item from the bags through the client's auto-equip handler, so the core's checks and the OnPlayerCanEquipItem hooks run as for a player.
    void AutoEquip(Player* bot, Item* item)
    {
        WorldPacket packet(CMSG_AUTOEQUIP_ITEM, 2);
        packet << item->GetBagSlot() << item->GetSlot();
        WorldPackets::Item::AutoEquipItem autoEquip(std::move(packet));
        autoEquip.Read();
        bot->GetSession()->HandleAutoEquipItemOpcode(autoEquip);
    }

    // Puts an item into one equipment slot through the client's handler (Player::SwapItem); what was there goes to the item's old place.
    void EquipToSlot(Player* bot, Item* item, uint8 slot)
    {
        WorldPacket packet(CMSG_AUTOEQUIP_ITEM_SLOT, 9);
        packet << item->GetGUID() << slot;
        WorldPackets::Item::AutoEquipItemSlot autoEquip(std::move(packet));
        autoEquip.Read();
        bot->GetSession()->HandleAutoEquipItemSlotOpcode(autoEquip);
    }

    // Equips a lance from the bot's bags and records the weapons it replaced. Returns false with the text to say.
    // text is what the bot says by itself; on failure, result and detail are the same for the ride report.
    bool EquipLance(Player* bot, std::string const& mountName, std::string& text, std::string& result, std::string& detail)
    {
        Item* lance = nullptr;
        InventoryResult equipResult = EQUIP_ERR_ITEM_NOT_FOUND;
        for (Item* item : BagItems(bot))
        {
            if (!IsLance(item->GetTemplate()))
                continue;
            uint16 dest = 0;
            InventoryResult const check = bot->CanEquipItem(NULL_SLOT, dest, item, true);
            if (check == EQUIP_ERR_OK)
            {
                lance = item;
                equipResult = check;
                break;
            }
            if (!lance)
            {
                lance = item;
                equipResult = check;
            }
        }
        if (!lance)
        {
            text = "I need a lance to ride " + mountName + ", and I have none (Argent Lance, Alliance Lance, or Horde Lance).";
            result = "No lance";
            return false;
        }
        std::string const lanceText = ChatHelper::FormatItem(lance->GetTemplate());
        if (equipResult != EQUIP_ERR_OK)
        {
            text = "I could not equip " + lanceText + ": " + EquipErrorText(equipResult) + ".";
            result = "Could not equip a lance";
            detail = EquipErrorText(equipResult);
            return false;
        }

        Item* mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        Item* offHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
        // A two-hander or polearm pushes the off hand into the bags; with no room the core mails it away (Player::AutoUnequipOffhandIfNeed).
        ItemTemplate const* proto = lance->GetTemplate();
        bool const dropsOffHand = proto->InventoryType == INVTYPE_2HWEAPON || proto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM || proto->SubClass == ITEM_SUBCLASS_WEAPON_STAFF;
        if (offHand && dropsOffHand)
        {
            ItemPosCountVec room;
            if (bot->CanStoreItem(NULL_BAG, NULL_SLOT, room, offHand, false) != EQUIP_ERR_OK)
            {
                text = "I could not equip " + lanceText + ": my bags have no room for my off hand.";
                result = "Could not equip a lance";
                detail = "no bag room for the off hand";
                return false;
            }
        }

        LanceSwap swap;
        swap.lance = lance->GetGUID();
        swap.mainHand = mainHand ? mainHand->GetGUID() : ObjectGuid::Empty;
        swap.offHand = offHand ? offHand->GetGUID() : ObjectGuid::Empty;
        AutoEquip(bot, lance);
        if (!lance->IsEquipped())
        {
            text = "I could not equip " + lanceText + ".";
            result = "Could not equip a lance";
            return false;
        }
        SetLanceSwap(bot->GetGUID(), swap);
        text = "Equipping " + lanceText + " to ride " + mountName + ".";
        return true;
    }

    // True when the spell is cast on a unit (or a corpse), as Spell::InitExplicitTargets decides it. Any other spell ignores the master's target.
    bool TakesUnitTarget(SpellInfo const* info)
    {
        return info->GetExplicitTargetMask() & (TARGET_FLAG_UNIT_MASK | TARGET_FLAG_CORPSE_MASK);
    }

    // Why the core refused a vehicle spell, in words; the number for the rare ones.
    std::string CastErrorText(SpellCastResult result)
    {
        switch (result)
        {
            case SPELL_FAILED_OUT_OF_RANGE:
                return "out of range";
            case SPELL_FAILED_LINE_OF_SIGHT:
                return "no line of sight";
            case SPELL_FAILED_NOT_READY:
                return "not ready yet";
            case SPELL_FAILED_SPELL_IN_PROGRESS:
                return "another cast is running";
            case SPELL_FAILED_NO_POWER:
                return "not enough power";
            case SPELL_FAILED_BAD_TARGETS:
            case SPELL_FAILED_BAD_IMPLICIT_TARGETS:
                return "wrong target";
            case SPELL_FAILED_REQUIRES_SPELL_FOCUS:
            case SPELL_FAILED_REQUIRES_AREA:
            case SPELL_FAILED_INCORRECT_AREA:
                return "not at the place it needs";
            default:
                return "error " + std::to_string(static_cast<uint32>(result));
        }
    }

    // Casts a spell of the bot's vehicle on a unit, at a position, or with no target, as the vehicle's driver or gunner would. Returns false with a reason. With checkOnly it only tells whether the cast would start now.
    bool CastVehicleSpell(Player* bot, uint32 spellId, Unit* target, std::optional<Position> const& dest, std::string& reason, bool checkOnly = false)
    {
        VehicleSeatEntry const* seat = nullptr;
        Creature* vehicle = CastingVehicle(bot, &seat);
        if (!vehicle)
        {
            reason = "I am not in a vehicle seat that can cast.";
            return false;
        }
        if (!VehicleHasSpell(vehicle, spellId))
        {
            reason = "My vehicle does not have that spell.";
            return false;
        }
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info)
        {
            reason = "Unknown spell.";
            return false;
        }
        if (vehicle->GetSpellHistory()->HasCooldown(spellId))
        {
            reason = "That vehicle spell is on cooldown.";
            return false;
        }

        uint32 const mask = info->GetExplicitTargetMask();
        SpellCastTargets targets;
        if (mask & TARGET_FLAG_DEST_LOCATION)
        {
            if (dest)
                targets.SetDst(*dest);
            else if (target)
                targets.SetDst(*target);
            else
            {
                reason = "That spell needs a target or a place.";
                return false;
            }
        }
        else if (mask & TARGET_FLAG_UNIT_MASK)
        {
            if (!target)
            {
                reason = "That spell needs a target.";
                return false;
            }
            targets.SetUnitTarget(target);
        }
        else if (target && TakesUnitTarget(info))
            targets.SetUnitTarget(target);
        // Any other spell gets no target: CheckPetCast runs before prepare drops a target the spell does not take, and would refuse the cast for the range or line of sight to it (Shredder Delivery).

        if (mask & TARGET_FLAG_SOURCE_LOCATION)
            targets.SetSrc(vehicle->GetPositionX(), vehicle->GetPositionY(), vehicle->GetPositionZ());

        // Checked before anything moves, as WorldSession::HandlePetCastSpellOpcode does: range, line of sight, cooldown, global cooldown, and a cast in progress, all from the bot's own vehicle.
        Spell* spell = new Spell(vehicle, info, TRIGGERED_NONE);
        spell->m_targets = targets;
        spell->LoadScripts();
        SpellCastResult result = spell->CheckPetCast(targets.GetUnitTarget());
        if (result != SPELL_CAST_OK || checkOnly)
        {
            spell->finish(false);
            delete spell;
            if (result == SPELL_CAST_OK)
                return true;
            reason = "The vehicle spell failed: " + CastErrorText(result) + ".";
            return false;
        }

        // Face what it shoots at when the seat may turn the vehicle.
        bool const canTurn = seat->CanControl() || (seat->m_flags & VEHICLE_SEAT_FLAG_ALLOW_TURNING);
        if (canTurn)
        {
            if (target && target != vehicle)
                vehicle->SetFacingToObject(target);
            else if (dest)
                vehicle->SetFacingTo(vehicle->GetAngle(dest->GetPositionX(), dest->GetPositionY()));
        }

        result = spell->prepare(&targets);
        if (result != SPELL_CAST_OK)
        {
            reason = "The vehicle spell failed: " + CastErrorText(result) + ".";
            return false;
        }
        return true;
    }

    // ---------------------------------------------------------------- vehicle spell mirror

    // The presses the bot may still act on, newest first; older ones are dropped.
    std::vector<MirrorCast> OpenMirrors(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = mirrors.find(guid);
        if (it == mirrors.end())
            return {};
        uint32 const now = getMSTime();
        std::erase_if(it->second, [now](MirrorCast const& cast) { return getMSTimeDiff(cast.pressMs, now) > MIRROR_HOLD_MS; });
        if (it->second.empty())
        {
            mirrors.erase(it);
            return {};
        }
        return std::vector<MirrorCast>(it->second.rbegin(), it->second.rend());
    }

    // A newer press of the same spell replaces the older one, so one press gives at most one cast.
    void AddMirror(ObjectGuid guid, MirrorCast const& cast)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        std::vector<MirrorCast>& open = mirrors[guid];
        std::erase_if(open, [&cast](MirrorCast const& other) { return other.spellId == cast.spellId; });
        open.push_back(cast);
    }

    // The bot cast it. A press that came in since then stays.
    void DropMirror(ObjectGuid guid, MirrorCast const& cast)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = mirrors.find(guid);
        if (it == mirrors.end())
            return;
        std::erase_if(it->second, [&cast](MirrorCast const& other) { return other.spellId == cast.spellId && other.pressMs == cast.pressMs; });
        if (it->second.empty())
            mirrors.erase(it);
    }

    bool CastMirror(Player* bot, PlayerbotAI* botAI, MirrorCast const& cast, bool checkOnly)
    {
        Unit* target = cast.unitTarget ? botAI->GetUnit(cast.unitTarget) : nullptr;
        // A target that is gone matters only to a spell that is cast on it.
        SpellInfo const* info = sSpellMgr->GetSpellInfo(cast.spellId);
        if (cast.unitTarget && !target && (!info || TakesUnitTarget(info)))
            return false;
        std::string reason;
        return CastVehicleSpell(bot, cast.spellId, target, cast.dest, reason, checkOnly);
    }

    // The vehicle spell a client's packet asks for, with its targets, when the player drives the vehicle and the spell is on its bar. The three ways HandlePetCastSpellOpcode, HandlePetAction, and HandleCastSpellOpcode take a vehicle spell.
    std::optional<MirrorCast> ReadVehiclePress(Player* driver, WorldPacket const& packet)
    {
        Unit* charm = driver->GetCharm();
        Creature* vehicle = charm ? charm->ToCreature() : nullptr;
        if (!vehicle || !vehicle->IsVehicle())
            return std::nullopt;

        MirrorCast cast;
        SpellCastTargets targets;
        try
        {
            WorldPacket copy(packet);
            copy.rpos(0);
            if (copy.GetOpcode() == CMSG_PET_ACTION)
            {
                ObjectGuid guid;
                ObjectGuid targetGuid;
                uint32 data = 0;
                copy >> guid >> data >> targetGuid;
                if (guid != vehicle->GetGUID() || UNIT_ACTION_BUTTON_TYPE(data) != ACT_ENABLED)
                    return std::nullopt;
                cast.spellId = UNIT_ACTION_BUTTON_ACTION(data);
                if (Unit* target = targetGuid ? ObjectAccessor::GetUnit(*driver, targetGuid) : nullptr)
                    targets.SetUnitTarget(target);
            }
            else
            {
                uint8 castCount = 0;
                uint8 castFlags = 0;
                if (copy.GetOpcode() == CMSG_PET_CAST_SPELL)
                {
                    ObjectGuid guid;
                    copy >> guid;
                    if (guid != vehicle->GetGUID())
                        return std::nullopt;
                }
                else if (driver->m_mover != vehicle)
                    return std::nullopt;
                copy >> castCount >> cast.spellId >> castFlags;
                if (!VehicleHasSpell(vehicle, cast.spellId))
                    return std::nullopt;
                targets.Read(copy, vehicle);
            }
        }
        catch (ByteBufferException const&)
        {
            return std::nullopt;
        }
        SpellInfo const* info = sSpellMgr->GetSpellInfo(cast.spellId);
        if (!info || info->IsPassive() || !VehicleHasSpell(vehicle, cast.spellId))
            return std::nullopt;

        Unit* target = targets.GetUnitTarget();
        if (!target && info->NeedsExplicitUnitTarget())
            target = driver->GetSelectedUnit();
        if (target && target != vehicle)
            cast.unitTarget = target->GetGUID();
        if (targets.HasDst())
            if (WorldLocation const* dst = targets.GetDstPos())
                cast.dest = Position(dst->GetPositionX(), dst->GetPositionY(), dst->GetPositionZ(), dst->GetOrientation());
        cast.pressMs = getMSTime();
        return cast;
    }

    // ---------------------------------------------------------------- quest items

    // The item's use spell (trigger on use), or 0.
    uint32 ItemUseSpell(ItemTemplate const* proto)
    {
        for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
        {
            if (proto->Spells[i].SpellId <= 0 || proto->Spells[i].SpellTrigger != ITEM_SPELLTRIGGER_ON_USE)
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(proto->Spells[i].SpellId);
            if (info && !info->IsPassive())
                return info->Id;
        }
        return 0;
    }

    // True when the item is the quest's start item or one of its source drops.
    bool ItemOfQuest(Quest const* quest, uint32 entry)
    {
        if (quest->GetSrcItemId() == entry)
            return true;
        for (uint8 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
            if (quest->ItemDrop[i] == entry)
                return true;
        return false;
    }

    // True when the item belongs to a quest in the bot's log (its source or start item).
    bool ItemOfLoggedQuest(Player* bot, uint32 entry)
    {
        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
        {
            uint32 const questId = bot->GetQuestSlotQuestId(slot);
            Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
            if (quest && ItemOfQuest(quest, entry))
                return true;
        }
        return false;
    }

    // False only when every quest in the bot's log that the item belongs to is no longer incomplete (done or failed); an item of no logged quest stays usable.
    bool ItemStillNeeded(Player* bot, uint32 entry)
    {
        bool owned = false;
        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
        {
            uint32 const questId = bot->GetQuestSlotQuestId(slot);
            Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
            if (!quest || !ItemOfQuest(quest, entry))
                continue;
            owned = true;
            if (bot->GetQuestStatus(questId) == QUEST_STATUS_INCOMPLETE)
                return true;
        }
        return !owned;
    }

    bool IsQuestUseItem(Player* bot, Item* item)
    {
        ItemTemplate const* proto = item->GetTemplate();
        if (!proto || proto->StartQuest || !ItemUseSpell(proto))
            return false;
        return proto->Class == ITEM_CLASS_QUEST || proto->Bonding == BIND_QUEST_ITEM || ItemOfLoggedQuest(bot, proto->ItemId);
    }

    bool SpellFitsUnit(Player* bot, SpellInfo const* info, Unit* target)
    {
        if (!target)
            return false;
        if (info->CheckExplicitTarget(bot, target) != SPELL_CAST_OK)
            return false;
        return info->CheckTarget(bot, target, false) == SPELL_CAST_OK;
    }

    std::vector<Item*> BagItems(Player* bot)
    {
        std::vector<Item*> items;
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                items.push_back(item);
        for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            if (Bag* container = bot->GetBagByPos(bag))
                for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                    if (Item* item = container->GetItemByPos(static_cast<uint8>(slot)))
                        items.push_back(item);
        return items;
    }

    // True when the candidate is an unfinished objective (a creature by its entry or kill credit entries, or an object) of an incomplete quest in the bot's log that the item belongs to.
    bool IsOpenObjectiveOfItemQuest(Player* bot, uint32 itemEntry, WorldObject* candidate)
    {
        std::vector<int32> ids;
        if (Creature* creature = candidate->ToCreature())
        {
            ids.push_back(static_cast<int32>(creature->GetEntry()));
            if (CreatureTemplate const* info = creature->GetCreatureTemplate())
                for (uint8 i = 0; i < MAX_KILL_CREDIT; ++i)
                    if (info->KillCredit[i])
                        ids.push_back(static_cast<int32>(info->KillCredit[i]));
        }
        else if (GameObject* go = candidate->ToGameObject())
            ids.push_back(-static_cast<int32>(go->GetEntry()));
        else
            return false;

        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
        {
            uint32 const questId = bot->GetQuestSlotQuestId(slot);
            Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
            if (!quest || bot->GetQuestStatus(questId) != QUEST_STATUS_INCOMPLETE || !ItemOfQuest(quest, itemEntry))
                continue;
            for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
            {
                int32 const required = quest->RequiredNpcOrGo[i];
                if (!required || bot->GetQuestSlotCounter(slot, i) >= quest->RequiredNpcOrGoCount[i])
                    continue;
                if (std::find(ids.begin(), ids.end(), required) != ids.end())
                    return true;
            }
        }
        return false;
    }

    bool HasTargetCondition(ConditionList const& conditions)
    {
        for (Condition const* condition : conditions)
            if (condition && condition->ConditionTarget == 1)
                return true;
        return false;
    }

    bool MatchesTargetType(SpellTargetObjectTypes type, WorldObject* candidate)
    {
        switch (type)
        {
            case TARGET_OBJECT_TYPE_UNIT:
            case TARGET_OBJECT_TYPE_UNIT_AND_DEST:
                return candidate->ToUnit() != nullptr;
            case TARGET_OBJECT_TYPE_GOBJ:
            case TARGET_OBJECT_TYPE_GOBJ_ITEM:
                return candidate->ToGameObject() != nullptr;
            case TARGET_OBJECT_TYPE_DEST:
                return true;
            default:
                return false;
        }
    }

    // True when the creature's SmartAI has an event for being hit by this spell, or by one it triggers. Nothing else in the data ties such a creature to the item (Maintaining Discipline: the rod's credit is a script action, not a kill credit).
    bool AnswersSpell(WorldObject* candidate, SpellInfo const* info)
    {
        Creature* creature = candidate->ToCreature();
        SmartAI* ai = creature && creature->IsAIEnabled ? dynamic_cast<SmartAI*>(creature->AI()) : nullptr;
        if (!ai)
            return false;
        for (SmartScriptHolder const& holder : ai->GetScript()->GetEvents())
        {
            if (holder.GetEventType() != SMART_EVENT_SPELLHIT || !holder.event.spellHit.spell)
                continue;
            if (holder.event.spellHit.spell == info->Id)
                return true;
            for (SpellEffectInfo const& effect : info->GetEffects())
                if (effect.IsEffect() && effect.TriggerSpell == holder.event.spellHit.spell)
                    return true;
        }
        return false;
    }

    void NoteAnswered(ObjectGuid target, uint32 spellId)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(stateLock);
        std::erase_if(answered, [now](auto const& entry) { return getMSTimeDiff(entry.second.timeMs, now) >= ANSWERED_MS; });
        answered[target] = Answered{ spellId, now };
    }

    bool AnsweredLately(ObjectGuid target, uint32 spellId)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = answered.find(target);
        return it != answered.end() && it->second.spellId == spellId && getMSTimeDiff(it->second.timeMs, getMSTime()) < ANSWERED_MS;
    }

    // How well the item's spell fits a candidate creature or object; -1 when it cannot be used on it. Evidence from data (the spell's conditions naming its target, nearby-entry conditions, its spell focus, or a creature script that answers it) scores SCORE_DATA; the candidate being an open objective of the item's own quest scores SCORE_OBJECTIVE; an item of a logged quest scores SCORE_LOGGED.
    int32 FitScore(Player* bot, Item* item, SpellInfo const* info, WorldObject* candidate)
    {
        uint32 const mask = info->GetExplicitTargetMask();
        Unit* unit = candidate->ToUnit();
        GameObject* go = candidate->ToGameObject();
        bool data = false;

        if (mask & TARGET_FLAG_UNIT_MASK)
        {
            if (!unit || !SpellFitsUnit(bot, info, unit))
                return -1;
        }
        else if (mask & TARGET_FLAG_GAMEOBJECT_MASK)
        {
            if (!go)
                return -1;
        }

        // The spell's own conditions (source type 17), checked by Spell::CheckCast with the caster as target 0 and the explicit target as target 1.
        ConditionList const spellConditions = sConditionMgr->GetConditionsForNotGroupedEntry(CONDITION_SOURCE_TYPE_SPELL, info->Id);
        if (!spellConditions.empty() && (mask & (TARGET_FLAG_UNIT_MASK | TARGET_FLAG_GAMEOBJECT_MASK)))
        {
            ConditionSourceInfo source(bot, candidate);
            if (!sConditionMgr->IsObjectMeetToConditions(source, spellConditions))
                return -1;
            if (HasTargetCondition(spellConditions))
                data = true;
        }

        // Nearby-entry targets (source type 13): the core picks the nearest object meeting the effect's conditions, with the target as target 0 and the caster as target 1.
        bool hasEntryTarget = false;
        bool entryMatch = false;
        for (uint8 eff = 0; eff < MAX_SPELL_EFFECTS; ++eff)
        {
            SpellEffectInfo const& effect = info->Effects[eff];
            ConditionList* conditions = effect.ImplicitTargetConditions;
            if (!effect.IsEffect() || !conditions || conditions->empty())
                continue;
            for (SpellImplicitTargetInfo const* target : { &effect.TargetA, &effect.TargetB })
            {
                if (target->GetCheckType() != TARGET_CHECK_ENTRY)
                    continue;
                hasEntryTarget = true;
                if (!MatchesTargetType(target->GetObjectType(), candidate))
                    continue;
                ConditionSourceInfo source(candidate, bot);
                if (sConditionMgr->IsObjectMeetToConditions(source, *conditions))
                    entryMatch = true;
            }
        }
        if (entryMatch)
            data = true;
        else if (hasEntryTarget && !(mask & (TARGET_FLAG_UNIT_MASK | TARGET_FLAG_GAMEOBJECT_MASK)))
            return -1;

        // Spell focus: the item works only near an object of that focus.
        if (info->RequiresSpellFocus)
        {
            if (go && go->GetGoType() == GAMEOBJECT_TYPE_SPELL_FOCUS && go->GetGOInfo()->spellFocus.focusId == info->RequiresSpellFocus)
                data = true;
            else if (!(mask & (TARGET_FLAG_UNIT_MASK | TARGET_FLAG_GAMEOBJECT_MASK)) && !entryMatch)
                return -1;
        }

        if (AnswersSpell(candidate, info))
            data = true;

        int32 score = data ? SCORE_DATA : 0;
        if (IsOpenObjectiveOfItemQuest(bot, item->GetEntry(), candidate))
            score += SCORE_OBJECTIVE;
        if (ItemOfLoggedQuest(bot, item->GetEntry()))
            score += SCORE_LOGGED;
        return score;
    }

    // The quest items qitem chooses from: the one named, else every usable quest item whose quest still needs it, one per item kind.
    std::vector<Item*> UsableQuestItems(Player* bot)
    {
        std::vector<Item*> items;
        std::vector<uint32> seen;
        for (Item* item : BagItems(bot))
        {
            if (std::find(seen.begin(), seen.end(), item->GetEntry()) != seen.end())
                continue;
            if (!IsQuestUseItem(bot, item) || !ItemStillNeeded(bot, item->GetEntry()))
                continue;
            seen.push_back(item->GetEntry());
            items.push_back(item);
        }
        return items;
    }

    struct QuestItemPick
    {
        Item* item = nullptr;
        WorldObject* target = nullptr; // nullptr: use the item where the master stands
        int32 score = -1;
        float distance = 0.0f;
    };

    // Keeps the better of two picks: higher score, then nearer.
    void KeepBetter(QuestItemPick& best, QuestItemPick const& candidate)
    {
        if (!candidate.item)
            return;
        if (!best.item || candidate.score > best.score || (candidate.score == best.score && candidate.distance < best.distance))
            best = candidate;
    }

    // The best item for one candidate. With evidenceOnly, a candidate counts only when data or an open quest objective ties it to the item.
    QuestItemPick PickItemFor(Player* bot, std::vector<Item*> const& items, WorldObject* candidate, WorldObject const* from, bool evidenceOnly)
    {
        QuestItemPick best;
        for (Item* item : items)
        {
            SpellInfo const* info = sSpellMgr->GetSpellInfo(ItemUseSpell(item->GetTemplate()));
            if (!info)
                continue;
            int32 const score = FitScore(bot, item, info, candidate);
            if (score < 0 || (evidenceOnly && score < SCORE_OBJECTIVE))
                continue;
            QuestItemPick pick;
            pick.item = item;
            pick.target = candidate;
            pick.score = evidenceOnly && AnsweredLately(candidate->GetGUID(), info->Id) ? SCORE_ANSWERED : score;
            pick.distance = from->GetExactDist(candidate);
            KeepBetter(best, pick);
        }
        return best;
    }

    struct CreaturesInRange
    {
        WorldObject const* center;
        float range;
        bool operator()(Unit* unit) const { return unit->IsCreature() && center->IsWithinDistInMap(unit, range); }
    };

    std::vector<WorldObject*> NearbyCandidates(WorldObject* center, float range, bool creatures, bool objects)
    {
        std::vector<WorldObject*> result;
        if (creatures)
        {
            std::list<Unit*> units;
            CreaturesInRange check{ center, range };
            Acore::UnitListSearcher<CreaturesInRange> searcher(center, units, check);
            Cell::VisitObjects(center, searcher, range);
            for (Unit* unit : units)
                result.push_back(unit);
        }
        if (objects)
        {
            std::list<GameObject*> gos;
            Acore::GameObjectInRangeCheck check(center->GetPositionX(), center->GetPositionY(), center->GetPositionZ(), range);
            Acore::GameObjectListSearcher<Acore::GameObjectInRangeCheck> searcher(center, gos, check);
            Cell::VisitObjects(center, searcher, range);
            for (GameObject* go : gos)
                if (go && go->isSpawned() && go->GetGoType() != GAMEOBJECT_TYPE_TRANSPORT && go->GetGoType() != GAMEOBJECT_TYPE_MO_TRANSPORT)
                    result.push_back(go);
        }
        return result;
    }

    // The master targets a creature: the item that fits it best, or an object item for the best object within GAMEOBJECT_SEARCH_RANGE of it. The targeted creature wins a tie.
    QuestItemPick PickForTarget(Player* bot, std::vector<Item*> const& items, Unit* target)
    {
        QuestItemPick best = PickItemFor(bot, items, target, target, false);
        if (best.item)
            best.score += 1;
        for (WorldObject* go : NearbyCandidates(target, GAMEOBJECT_SEARCH_RANGE, false, true))
            KeepBetter(best, PickItemFor(bot, items, go, target, false));
        return best;
    }

    // Nothing targeted: the best creature or object within QITEM_SEARCH_RANGE of the master that data or an open objective ties to one of the items; else an item whose spell is limited to an area the master stands in, used where he stands.
    QuestItemPick PickNearMaster(Player* bot, Player* master, std::vector<Item*> const& items)
    {
        QuestItemPick best;
        for (WorldObject* candidate : NearbyCandidates(master, QITEM_SEARCH_RANGE, true, true))
            KeepBetter(best, PickItemFor(bot, items, candidate, master, true));
        if (best.item)
            return best;

        uint32 zoneId = 0;
        uint32 areaId = 0;
        master->GetZoneAndAreaId(zoneId, areaId);
        for (Item* item : items)
        {
            SpellInfo const* info = sSpellMgr->GetSpellInfo(ItemUseSpell(item->GetTemplate()));
            if (!info || info->AreaGroupId <= 0 || (info->GetExplicitTargetMask() & (TARGET_FLAG_UNIT_MASK | TARGET_FLAG_GAMEOBJECT_MASK)))
                continue;
            if (info->CheckLocation(master->GetMapId(), zoneId, areaId, bot) != SPELL_CAST_OK)
                continue;
            QuestItemPick pick;
            pick.item = item;
            pick.score = ItemOfLoggedQuest(bot, item->GetEntry()) ? SCORE_LOGGED : 0;
            KeepBetter(best, pick);
        }
        return best;
    }

    ObjectGuid GetSharedPick(ObjectGuid master)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = sharedPicks.find(master);
        if (it == sharedPicks.end())
            return ObjectGuid::Empty;
        if (getMSTimeDiff(it->second.timeMs, getMSTime()) > SHARED_PICK_MS)
        {
            sharedPicks.erase(it);
            return ObjectGuid::Empty;
        }
        return it->second.target;
    }

    void SetSharedPick(ObjectGuid master, ObjectGuid target)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        sharedPicks[master] = SharedPick{ target, getMSTime() };
    }

    // Uses the item through the client's use-item packet, so item scripts and the core's checks run as for a player.
    void UseItemWithTargets(Player* bot, Item* item, uint32 spellId, SpellCastTargets& targets)
    {
        // A druid leaves its form when the item's spell works only in caster form (playerbots fork, PlayerbotAI::TofuLeaveDruidFormFor).
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
            botAI->TofuLeaveDruidFormFor(sSpellMgr->GetSpellInfo(spellId));
        WorldPacket packet(CMSG_USE_ITEM);
        uint8 const castCount = 1;
        uint32 const glyphIndex = 0;
        uint8 const castFlags = 0;
        packet << item->GetBagSlot() << item->GetSlot() << castCount << spellId << item->GetGUID() << glyphIndex << castFlags;
        targets.Write(packet);
        bot->GetSession()->HandleUseItemOpcode(packet);
    }

    // ---------------------------------------------------------------- triggers

    class TofuQuestJobTrigger : public Trigger
    {
    public:
        TofuQuestJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}
        bool IsActive() override { return bot && IsPlayersBot(bot, botAI) && HasJob(bot->GetGUID()); }
    };

    class TofuQNpcJobTrigger : public Trigger
    {
    public:
        TofuQNpcJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, QNPC_JOB) {}
        bool IsActive() override { return bot && HasGiverJob(bot->GetGUID()) && !bot->IsInCombat(); }
    };

    class TofuVehicleFollowTrigger : public Trigger
    {
    public:
        TofuVehicleFollowTrigger(PlayerbotAI* botAI) : Trigger(botAI, VEHICLE_FOLLOW) {}

        bool IsActive() override
        {
            if (!bot || !IsPlayersBot(bot, botAI) || !botAI->IsInVehicle(true))
                return false;
            Player* master = botAI->GetMaster();
            if (!master->IsInWorld() || master->GetMapId() != bot->GetMapId())
                return false;
            // The master rides in the bot's own vehicle: the bot drives where it likes.
            return master->GetVehicleBase() != bot->GetVehicleBase();
        }
    };

    // Active while the bot has a lance the ride command equipped and is not on a mount: no ride job, not in a vehicle, and either it has sat in one since (it left), it never clicked (the job failed or timed out), or the click is SEAT_GRACE_MS old without a seat.
    class TofuLanceRestoreTrigger : public Trigger
    {
    public:
        TofuLanceRestoreTrigger(PlayerbotAI* botAI) : Trigger(botAI, LANCE_RESTORE) {}

        bool IsActive() override
        {
            if (!bot || !bot->IsAlive())
                return false;
            std::optional<LanceSwap> swap = GetLanceSwap(bot->GetGUID());
            if (!swap)
                return false;
            if (bot->GetVehicle())
            {
                if (!swap->seated)
                    NoteLanceSeated(bot->GetGUID());
                return false;
            }
            if (HasJob(bot->GetGUID()))
                return false;
            return swap->seated || !swap->clickMs || getMSTimeDiff(swap->clickMs, getMSTime()) > SEAT_GRACE_MS;
        }
    };

    // Active while a press of the master is open and the bot's own vehicle can cast that spell right now.
    class TofuVehicleMirrorTrigger : public Trigger
    {
    public:
        TofuVehicleMirrorTrigger(PlayerbotAI* botAI) : Trigger(botAI, VEHICLE_MIRROR) {}

        bool IsActive() override
        {
            if (!bot || !IsPlayersBot(bot, botAI))
                return false;
            for (MirrorCast const& cast : OpenMirrors(bot->GetGUID()))
                if (CastMirror(bot, botAI, cast, true))
                    return true;
            return false;
        }
    };

    // Active once per vehicle: the bot sits in a seat that can cast and has not yet whispered this vehicle's spells.
    class TofuVehicleAnnounceTrigger : public Trigger
    {
    public:
        TofuVehicleAnnounceTrigger(PlayerbotAI* botAI) : Trigger(botAI, VEHICLE_ANNOUNCE) {}

        bool IsActive() override
        {
            if (!bot || !IsPlayersBot(bot, botAI))
                return false;
            Creature* vehicle = CastingVehicle(bot);
            std::lock_guard<std::mutex> guard(stateLock);
            auto it = announcedVehicles.find(bot->GetGUID());
            if (!vehicle)
            {
                if (it != announcedVehicles.end())
                    announcedVehicles.erase(it);
                return false;
            }
            return it == announcedVehicles.end() || it->second != vehicle->GetGUID();
        }
    };

    // ---------------------------------------------------------------- actions

    class TofuRideAction : public Action
    {
    public:
        TofuRideAction(PlayerbotAI* botAI) : Action(botAI, ACT_RIDE) {}

        bool Execute(Event event) override
        {
            Player* master = CommandingMaster(bot, botAI, event);
            if (!master)
                return false;
            TofuBots::RideReport::Begin(master, bot);
            if (bot->GetVehicle())
            {
                if (TofuBots::RideReport::AlreadyRiding(bot))
                    return false;
                botAI->TellMaster("I am already in a vehicle. Whisper 'leave vehicle' first.");
                return false;
            }
            // A creature the master targets is what to get on. A player (this bot, another bot, anyone) or no target means: the nearest thing this bot can get on.
            Unit* target = master->GetSelectedUnit();
            if (target && (target->IsPlayer() || !target->IsInWorld() || target->GetMapId() != bot->GetMapId()))
                target = nullptr;
            if (!target)
            {
                target = NearestRideTarget(bot);
                if (!target)
                {
                    if (!TofuBots::RideReport::Failed(bot, "Nothing to get on within " + std::to_string(static_cast<uint32>(RIDE_SEARCH_RANGE)) + " yards"))
                        botAI->TellMaster("I see nothing to get on within " + std::to_string(static_cast<uint32>(RIDE_SEARCH_RANGE)) + " yards. Target the vehicle or the NPC.");
                    return false;
                }
            }
            if (!CanRide(target))
            {
                if (!TofuBots::RideReport::Failed(bot, "Cannot get on that"))
                    botAI->TellMaster("I cannot get on that.");
                return false;
            }
            Job job;
            job.type = JobType::Ride;
            job.unitTarget = target->GetGUID();
            job.startMs = getMSTime();
            job.needsLance = NeedsLance(target);
            if (job.needsLance && !bot->HasAura(SPELL_LANCE_EQUIPPED))
            {
                std::string text, result, detail;
                bool const equipped = EquipLance(bot, target->GetName(), text, result, detail);
                if (!(equipped ? TofuBots::RideReport::LanceEquipped(bot) : TofuBots::RideReport::Failed(bot, result, detail)))
                    botAI->TellMaster(text);
                if (!equipped)
                    return false;
            }
            TofuBots::OrderedCast::CallOff(bot, job.startMs); // an older order
            SetJob(bot->GetGUID(), job);
            return true;
        }
    };

    class TofuVCastAction : public Action
    {
    public:
        TofuVCastAction(PlayerbotAI* botAI) : Action(botAI, ACT_VCAST) {}

        bool Execute(Event event) override
        {
            Player* master = CommandingMaster(bot, botAI, event);
            if (!master)
                return false;
            std::string const query = Trim(event.getParam());
            // Said in party or raid chat: one report for all bots that heard it, those outside a vehicle included.
            if (query == "?" && TofuBots::RideReport::ListSpells(master, bot, true))
                return true;
            Creature* vehicle = CastingVehicle(bot);
            if (!vehicle)
            {
                botAI->TellMaster("I am not in a vehicle seat that can cast.");
                return false;
            }
            if (query == "?")
            {
                botAI->TellMaster(VehicleSpellText(vehicle));
                return true;
            }
            uint32 const spellId = FindVehicleSpell(vehicle, query);
            if (!spellId)
            {
                botAI->TellMaster(query.empty() ? "Which vehicle spell? Give a name, a slot 1 to 6, or ? for the list." : "My vehicle has no spell '" + query + "'.");
                return false;
            }
            Unit* target = master->GetSelectedUnit();
            std::string reason;
            if (!CastVehicleSpell(bot, spellId, target, std::nullopt, reason))
            {
                botAI->TellMaster(reason);
                return false;
            }
            return true;
        }
    };

    class TofuQItemAction : public Action
    {
    public:
        TofuQItemAction(PlayerbotAI* botAI) : Action(botAI, ACT_QITEM) {}

        bool Execute(Event event) override
        {
            Player* master = CommandingMaster(bot, botAI, event);
            if (!master)
                return false;
            if (Trim(event.getParam()) == "?")
                return ListQuestItems();
            if (!TofuBots::Controller::OrderStands(bot))
                return true;
            if (bot->GetVehicle())
            {
                botAI->TellMaster("I cannot use items in a vehicle.");
                return false;
            }

            // A creature the master targets is the target; a player (himself, a bot, anyone) or nothing means "find it near me".
            Unit* target = master->GetSelectedUnit();
            if (target && (!target->IsInWorld() || target->GetMapId() != bot->GetMapId() || target->IsPlayer()))
                target = nullptr;

            std::vector<Item*> items;
            Item* named = nullptr;
            std::string const name = Trim(event.getParam());
            if (!name.empty())
            {
                std::vector<Item*> found = AI_VALUE2(std::vector<Item*>, "inventory items", name);
                if (found.empty())
                {
                    botAI->TellMaster("I do not have " + name + ".");
                    return false;
                }
                named = found.front();
                items.push_back(named);
            }
            else
                items = UsableQuestItems(bot);
            if (items.empty())
            {
                botAI->TellMaster("I have no quest item to use.");
                return false;
            }

            QuestItemPick pick;
            if (target)
                pick = PickForTarget(bot, items, target);
            else
            {
                // Another bot of this master already picked a target: use the same one when one of this bot's items fits it.
                ObjectGuid const shared = GetSharedPick(master->GetGUID());
                WorldObject* sharedTarget = nullptr;
                if (shared.IsUnit())
                    sharedTarget = ObjectAccessor::GetCreature(*master, shared);
                else if (shared.IsGameObject())
                    sharedTarget = ObjectAccessor::GetGameObject(*master, shared);
                if (sharedTarget && sharedTarget->IsInWorld() && sharedTarget->GetMapId() == bot->GetMapId())
                    pick = PickItemFor(bot, items, sharedTarget, master, true);
                if (!pick.item)
                {
                    pick = PickNearMaster(bot, master, items);
                    if (pick.item && pick.target)
                        SetSharedPick(master->GetGUID(), pick.target->GetGUID());
                }
                // A named item with no target and nothing found: use it where the master stands, as before.
                if (!pick.item && named)
                {
                    SpellInfo const* namedInfo = sSpellMgr->GetSpellInfo(ItemUseSpell(named->GetTemplate()));
                    if (namedInfo && !(namedInfo->GetExplicitTargetMask() & (TARGET_FLAG_UNIT_MASK | TARGET_FLAG_GAMEOBJECT_MASK)))
                        pick.item = named;
                }
            }

            if (!pick.item)
            {
                if (target)
                    botAI->TellMaster(named ? ChatHelper::FormatItem(named->GetTemplate()) + " does not work on that target." : "I have no quest item that works on that target.");
                else
                    botAI->TellMaster(named ? "I see nothing within 8 yards of you to use " + ChatHelper::FormatItem(named->GetTemplate()) + " on." : "I see nothing within 8 yards of you to use a quest item on.");
                return false;
            }
            Item* item = pick.item;
            uint32 const spellId = ItemUseSpell(item->GetTemplate());
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info)
            {
                botAI->TellMaster(ChatHelper::FormatItem(item->GetTemplate()) + " cannot be used.");
                return false;
            }

            Job job;
            job.type = JobType::QuestItem;
            job.item = item->GetGUID();
            job.spellId = spellId;
            job.startMs = getMSTime();
            Unit* unitTarget = pick.target ? pick.target->ToUnit() : nullptr;
            GameObject* goTarget = pick.target ? pick.target->ToGameObject() : nullptr;
            uint32 const mask = info->GetExplicitTargetMask();
            if (mask & TARGET_FLAG_DEST_LOCATION && !(mask & (TARGET_FLAG_UNIT_MASK | TARGET_FLAG_GAMEOBJECT_MASK)))
            {
                job.dest = pick.target ? pick.target->GetPosition() : master->GetPosition();
                job.destIsSpellTarget = true;
            }
            else if (unitTarget)
                job.unitTarget = unitTarget->GetGUID();
            else if (goTarget)
                job.goTarget = goTarget->GetGUID();
            else
                job.dest = master->GetPosition();

            TofuBots::OrderedCast::CallOff(bot, job.startMs); // an older order
            // Assist: take the target, without attacking it.
            if (unitTarget)
                bot->SetSelection(unitTarget->GetGUID());
            SetJob(bot->GetGUID(), job);
            return true;
        }

    private:
        // One whisper per usable quest item kind, "Quest item: <link>x<count>", in bag order.
        bool ListQuestItems()
        {
            std::vector<uint32> order;
            std::unordered_map<uint32, uint32> counts;
            for (Item* item : BagItems(bot))
            {
                if (!IsQuestUseItem(bot, item))
                    continue;
                uint32 const entry = item->GetEntry();
                if (!counts.count(entry))
                    order.push_back(entry);
                counts[entry] += item->GetCount();
            }
            if (order.empty())
            {
                botAI->TellMaster("I have no quest items I can use.");
                return true;
            }
            for (uint32 entry : order)
                if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry))
                    botAI->TellMaster("Quest item: " + ChatHelper::FormatItem(proto, counts[entry]));
            return true;
        }
    };

    // qsync: asks the quest tally to sync this bot with the master's quest log (one run and one report for all bots that heard it).
    class TofuQSyncAction : public Action
    {
    public:
        TofuQSyncAction(PlayerbotAI* botAI) : Action(botAI, ACT_QSYNC) {}

        bool Execute(Event event) override
        {
            Player* master = CommandingMaster(bot, botAI, event);
            if (!master)
                return false;
            if (!TofuBots::QuestTally::Enabled())
            {
                botAI->TellMaster("Quest sync is off (TofuBotsAdjustments.QuestTally.Enable).");
                return false;
            }
            TofuBots::QuestTally::RequestSync(master, bot);
            return true;
        }
    };

    // qhard: asks the quest tally to wipe this bot's quests, or with "all" every own bot of the master in his group (one run and one report however many bots heard it).
    class TofuQHardAction : public Action
    {
    public:
        TofuQHardAction(PlayerbotAI* botAI) : Action(botAI, ACT_QHARD) {}

        bool Execute(Event event) override
        {
            Player* master = CommandingMaster(bot, botAI, event);
            if (!master)
                return false;
            if (!TofuBots::QuestTally::Enabled())
            {
                botAI->TellMaster("Quest wipe is off (TofuBotsAdjustments.QuestTally.Enable).");
                return false;
            }
            TofuBots::QuestTally::RequestWipe(master, bot, event.getParam().find("all") != std::string::npos);
            return true;
        }
    };

    // qnpc: takes the quest giver the master targets as this bot's errand.
    class TofuQNpcAction : public Action
    {
    public:
        TofuQNpcAction(PlayerbotAI* botAI) : Action(botAI, ACT_QNPC) {}

        bool Execute(Event event) override
        {
            Player* master = CommandingMaster(bot, botAI, event);
            if (!master)
                return false;
            Unit* target = master->GetSelectedUnit();
            Creature* giver = target ? target->ToCreature() : nullptr;
            if (!giver || !giver->IsInWorld() || giver->GetMapId() != bot->GetMapId() || (!giver->IsQuestGiver() && !giver->HasNpcFlag(UNIT_NPC_FLAG_FLIGHTMASTER)))
            {
                botAI->TellMaster("Target a quest giver or flight master first.");
                return false;
            }
            if (bot->GetVehicle())
            {
                botAI->TellMaster("I am in a vehicle. Whisper 'leave vehicle' first.");
                return false;
            }
            TofuBots::QuestTally::StartGiverRound(master, giver->GetGUID(), giver->GetName());
            GiverJob job;
            job.giver = giver->GetGUID();
            job.master = master->GetGUID();
            job.giverName = giver->GetName();
            job.startMs = getMSTime();
            // A move still under way would hold up the first step.
            AI_VALUE(LastMovement&, "last movement").clear();
            SetGiverJob(bot->GetGUID(), job);
            return true;
        }
    };

    // qnpc errand: walks to the giver, turns in what is complete there, then accepts what the master wants, as a player at the NPC would. It is put in front of the bot's movement, not in place of it: until the bot arrives every tick counts as done, so follow (below it) cannot call the bot back between two steps, while heals, commands, and everything else above it still run; when it ends, follow, stay, or hold ground goes on by itself. Stay and Guard are kept, and a new movement command ends it (CallAway).
    class TofuQNpcJobAction : public NewRpgBaseAction
    {
    public:
        TofuQNpcJobAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, QNPC_JOB) {}

        bool isUseful() override { return true; }

        bool Execute(Event /*event*/) override
        {
            std::optional<GiverJob> job = GetGiverJob(bot->GetGUID());
            if (!job)
                return false;
            Player* master = ObjectAccessor::FindPlayer(job->master);
            if (!master || !IsPlayersBot(bot, botAI) || botAI->GetMaster() != master || !bot->IsAlive())
                return Finish(master, false, {});
            if (getMSTimeDiff(job->startMs, getMSTime()) > TofuBots::QuestTally::GiverTimeoutMs())
                return Finish(master, false, { "Could not reach it in time" });
            WorldObject* giver = ObjectAccessor::GetWorldObject(*bot, job->giver);
            if (!giver || !giver->IsInWorld() || giver->GetMapId() != bot->GetMapId())
                return Finish(master, false, { "Could not find it" });
            if (!IsWithinInteractionDist(giver))
            {
                if (!TofuBots::Stances::MayWalkTo(bot, botAI, giver, INTERACTION_DISTANCE))
                    return Finish(master, false, { "Holding its spot, too far from it" });
                WalkTo(giver);
                return true;
            }
            bot->StopMoving();

            // A flight master: learn its flight path, as a player does by talking to it.
            std::string flightPath;
            if (Creature* flightMaster = bot->GetNPCIfCanInteractWith(job->giver, UNIT_NPC_FLAG_FLIGHTMASTER))
            {
                uint32 const node = sObjectMgr->GetNearestTaxiNode(*flightMaster, bot->GetTeamId(true));
                TaxiNodesEntry const* entry = node ? sTaxiNodesStore.LookupEntry(node) : nullptr;
                if (entry && !bot->m_taxi.IsTaximaskNodeKnown(node) && bot->GetSession()->SendLearnNewTaxiNode(flightMaster))
                    flightPath = std::string("Learned the flight path ") + entry->name[0];
                if (!flightMaster->IsQuestGiver())
                    return Finish(master, true, { flightPath.empty() ? std::string("Already knew the flight path") : flightPath });
            }
            if (!bot->CanInteractWithQuestGiver(giver))
                return Finish(master, false, { "Could not talk to it" });

            std::vector<std::string> turnedIn;
            for (uint32 questId : MenuQuests(job->giver))
            {
                Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
                if (!quest || bot->GetQuestStatus(questId) != QUEST_STATUS_COMPLETE || !bot->CanRewardQuest(quest, false))
                    continue;
                TurnInQuest(quest, job->giver);
                if (bot->FindQuestSlot(questId) >= MAX_QUEST_LOG_SIZE)
                    turnedIn.push_back(ChatHelper::FormatQuest(quest));
            }

            bool const masterHere = master->IsInWorld() && master->IsInMap(bot);
            std::vector<std::string> accepted;
            std::vector<std::string> skipped;
            for (uint32 questId : MenuQuests(job->giver))
            {
                Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
                if (!quest || bot->GetQuestStatus(questId) != QUEST_STATUS_NONE || !bot->CanTakeQuest(quest, false))
                    continue;
                if (masterHere && !TofuBots::QuestTally::MasterWants(master, questId))
                {
                    skipped.push_back(ChatHelper::FormatQuest(quest));
                    continue;
                }
                if (!bot->CanAddQuest(quest, true)) // with a full log it shelves one of its quests first (the log-full hook)
                    continue;
                AcceptQuest(quest, job->giver);
                if (bot->GetQuestStatus(questId) != QUEST_STATUS_NONE)
                    accepted.push_back(ChatHelper::FormatQuest(quest));
            }

            OwnCopies(master, giver, masterHere, turnedIn, accepted);

            // Report standard: each thing done is a line of the giver round's summary ("Turned in <quest>: a, b.").
            std::vector<std::string> labels;
            if (!flightPath.empty())
                labels.push_back(flightPath);
            for (std::string const& quest : turnedIn)
                labels.push_back("Turned in " + quest);
            for (std::string const& quest : accepted)
                labels.push_back("Accepted " + quest);
            for (std::string const& quest : skipped)
                labels.push_back("Not in your log, left " + quest);
            if (labels.empty())
                labels.push_back("Nothing to do");
            return Finish(master, true, labels);
        }

    private:
        // One step toward the giver. MoveWorldObjectTo does nothing while its last move is still running; when the giver has moved away from where that move ends (a wandering NPC, or one on a ship the bot is not aboard), the move is dropped and a new one made.
        void WalkTo(WorldObject* giver)
        {
            if (bot->IsNonMeleeSpellCast(false))
                return;
            LastMovement& last = AI_VALUE(LastMovement&, "last movement");
            // Standing on the deck of the giver's ship without being aboard, the bot would be left behind as the ship moves (stock follow boards it, but does not run during an errand).
            Transport* ship = giver->GetTransport();
            if (ship && !ship->IsStaticTransport() && bot->GetTransport() != ship && !bot->IsFlying() && bot->GetMap()->GetTransportForPos(bot->GetPhaseMask(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot) == ship)
            {
                bot->StopMovingOnCurrentPos();
                ship->AddPassenger(bot, true);
                last.clear();
            }
            else if (last.lastMoveToMapId == giver->GetMapId() && giver->GetExactDist(last.lastMoveToX, last.lastMoveToY, last.lastMoveToZ) > 2.0f * INTERACTION_DISTANCE)
                last.clear();
            MoveWorldObjectTo(giver->GetGUID());
        }

        // Listed class and faction copies (TofuQuestVersions): for each listed quest this giver takes or offers that the bot cannot have for class or race, the bot turns in its own completed copy, or accepts its own copy the master wants, as if that copy's own quest giver stood next to it (its scripts run when it is spawned on this map). Copies this giver handles itself were done by the menu loops above.
        void OwnCopies(Player* master, WorldObject* giver, bool masterHere, std::vector<std::string>& turnedIn, std::vector<std::string>& accepted)
        {
            for (uint32 listedId : TofuQuestVersions::AllListed())
            {
                Quest const* listed = sObjectMgr->GetQuestTemplate(listedId);
                if (!listed || !TofuQuestVersions::ClassOrRaceBlocks(bot, listed))
                    continue;

                if (giver->hasInvolvedQuest(listedId))
                    if (Quest const* mine = TofuQuestVersions::Held(bot, listed))
                    {
                        uint32 const mineId = mine->GetQuestId();
                        if (!giver->hasInvolvedQuest(mineId) && bot->GetQuestStatus(mineId) == QUEST_STATUS_COMPLETE && bot->CanRewardQuest(mine, false))
                        {
                            Object* own = TofuQuestVersions::FindGiver(bot, mine, true);
                            bool upgrade = false;
                            uint32 const choice = TofuQuestReward::Pick(bot, botAI, mine, upgrade);
                            if (bot->CanRewardQuest(mine, choice, false))
                            {
                                bot->RewardQuest(mine, choice, own ? own : bot, false);
                                if (Creature* creature = own ? own->ToCreature() : nullptr)
                                {
                                    if (!sScriptMgr->OnQuestReward(bot, creature, mine, choice))
                                        creature->AI()->sQuestReward(bot, mine, choice);
                                }
                                else if (GameObject* object = own ? own->ToGameObject() : nullptr)
                                {
                                    if (!sScriptMgr->OnQuestReward(bot, object, mine, choice))
                                        object->AI()->QuestReward(bot, mine, choice);
                                }
                                if (upgrade)
                                    TofuQuestReward::EquipPicked(botAI, mine, choice);
                                if (bot->GetQuestRewardStatus(mineId) || bot->FindQuestSlot(mineId) >= MAX_QUEST_LOG_SIZE)
                                {
                                    turnedIn.push_back(ChatHelper::FormatQuest(mine) + " (my " + TofuQuestVersions::Label(listed, mine) + ")");
                                    LOG_INFO("module", "TofuBotsAdjustments: qnpc: {} turned in quest {} as the {} of quest {} (giver {}).", bot->GetName(), mineId, TofuQuestVersions::Label(listed, mine), listedId, own ? TofuQuestVersions::GiverName(own) : "none on its map");
                                }
                            }
                        }
                    }

                if (giver->hasQuest(listedId) && (!masterHere || TofuBots::QuestTally::MasterWants(master, listedId)))
                    if (Quest const* mine = TofuQuestVersions::ForTake(bot, listed))
                    {
                        uint32 const mineId = mine->GetQuestId();
                        if (giver->hasQuest(mineId) || mine->IsAutoComplete())
                            continue;
                        Object* own = TofuQuestVersions::FindGiver(bot, mine, false);
                        bot->AddQuestAndCheckCompletion(mine, own);
                        if (bot->GetQuestStatus(mineId) == QUEST_STATUS_NONE)
                            continue;
                        if (mine->GetSrcSpell() > 0)
                            bot->CastSpell(bot, mine->GetSrcSpell(), true);
                        accepted.push_back(ChatHelper::FormatQuest(mine) + " (my " + TofuQuestVersions::Label(listed, mine) + ")");
                        LOG_INFO("module", "TofuBotsAdjustments: qnpc: {} accepted quest {} as the {} of quest {} (giver {}).", bot->GetName(), mineId, TofuQuestVersions::Label(listed, mine), listedId, own ? TofuQuestVersions::GiverName(own) : "none on its map");
                    }
            }
        }

        std::vector<uint32> MenuQuests(ObjectGuid giver)
        {
            std::vector<uint32> ids;
            bot->PrepareQuestMenu(giver);
            QuestMenu const& menu = bot->PlayerTalkClass->GetQuestMenu();
            for (uint8 i = 0; i < menu.GetMenuItemCount(); ++i)
                ids.push_back(menu.GetItem(i).QuestId);
            return ids;
        }


        bool Finish(Player* master, bool ok, std::vector<std::string> const& labels)
        {
            DropGiverJob(bot->GetGUID());
            TofuBots::QuestTally::ReportGiver(master, bot, ok, labels);
            return ok;
        }
    };

    // Walks to the job's target, then clicks it (ride) or uses the item on it (qitem).
    class TofuQuestJobAction : public MovementAction
    {
    public:
        TofuQuestJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<Job> job = GetJob(bot->GetGUID());
            if (!job)
                return false;
            if (!IsPlayersBot(bot, botAI) || !bot->IsAlive())
            {
                DropJob(bot->GetGUID());
                TofuBots::OrderedCast::End(bot->GetGUID(), TofuBots::OrderedCast::Owner::QuestItem);
                return false;
            }
            // An item in use is never timed out or left for something else: the job ends when the cast is over.
            if (job->casting)
                return WatchCast(*job);
            if (getMSTimeDiff(job->startMs, getMSTime()) > JOB_TIMEOUT_MS)
            {
                DropJob(bot->GetGUID());
                TofuBots::OrderedCast::End(bot->GetGUID(), TofuBots::OrderedCast::Owner::QuestItem);
                if (job->type != JobType::Ride || !TofuBots::RideReport::Failed(bot, "Could not get there in time"))
                    botAI->TellMaster(job->tries ? "I could not use " + job->text + ": the cast was broken." : "I could not get there in time; gave up.");
                return false;
            }
            if (bot->IsNonMeleeSpellCast(false))
                return true;
            return job->type == JobType::Ride ? DoRide(*job) : DoQuestItem(*job);
        }

    private:
        bool Fail(std::string const& text)
        {
            DropJob(bot->GetGUID());
            TofuBots::OrderedCast::End(bot->GetGUID(), TofuBots::OrderedCast::Owner::QuestItem);
            botAI->TellMaster(text);
            return false;
        }

        // The item is in use: done, going on, or broken and to be tried again.
        bool WatchCast(Job job)
        {
            using namespace TofuBots::OrderedCast;
            Progress const progress = Look(bot, Owner::QuestItem);
            // The core may hold a use back for a moment (Player::SpellQueue) and start it by itself.
            if (progress == Progress::Running || (progress == Progress::Broken && !bot->SpellQueue.empty()))
                return true;
            if (progress == Progress::Broken && job.tries < MAX_TRIES)
            {
                job.casting = false;
                job.retryMs = getMSTime();
                SetJob(bot->GetGUID(), job);
                Wait(bot, Owner::QuestItem, job.spellId, job.item);
                return true;
            }
            End(bot->GetGUID(), Owner::QuestItem);
            if (progress == Progress::Done)
            {
                if (Unit* unit = job.unitTarget ? botAI->GetUnit(job.unitTarget) : nullptr)
                    if (SpellInfo const* info = sSpellMgr->GetSpellInfo(job.spellId); info && AnswersSpell(unit, info))
                        NoteAnswered(job.unitTarget, job.spellId);
                DropJob(bot->GetGUID());
                botAI->TellMaster("Used " + job.text + ".");
                return true;
            }
            if (progress == Progress::None)
            {
                DropJob(bot->GetGUID());
                return false;
            }
            return Fail("I could not use " + job.text + ": it was refused or broken " + std::to_string(MAX_TRIES) + " times.");
        }

        // A ride that failed: the ride report has the result, or the bot says the text itself.
        bool FailRide(std::string const& text, std::string const& result)
        {
            DropJob(bot->GetGUID());
            if (!TofuBots::RideReport::Failed(bot, result))
                botAI->TellMaster(text);
            return false;
        }

        bool DoRide(Job const& job)
        {
            Unit* target = botAI->GetUnit(job.unitTarget);
            if (!target || !target->IsInWorld() || target->GetMapId() != bot->GetMapId())
                return FailRide("What I should get on is gone.", "It is gone");
            if (bot->GetVehicle())
            {
                DropJob(bot->GetGUID());
                return true;
            }
            if (bot->GetDistance(target) > RIDE_DISTANCE)
            {
                // MoveTo also returns false while an earlier move is still running, so only a bot that cannot move at all gives up at once; otherwise the job timeout ends it.
                if (!MoveTo(target, RIDE_DISTANCE - 1.0f) && !IsMovingAllowed())
                    return FailRide("I cannot move right now.", "Cannot move");
                return true;
            }

            bot->StopMoving();
            if (job.needsLance && !bot->HasAura(SPELL_LANCE_EQUIPPED))
                return FailRide("I need a lance equipped to ride " + target->GetName() + ".", "Lost its lance on the way");
            // Mounted players cannot click vehicles; a druid leaves its form first (Chris, 2026-12-20; the core's vehicle entry removes mounts, not forms), and druid forms puts its spec form back after it gets out.
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            if (bot->getClass() == CLASS_DRUID && bot->GetShapeshiftForm() != FORM_NONE)
                bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            NoteLanceClick(bot->GetGUID());
            TofuBots::RideReport::Clicked(bot);
            target->HandleSpellClick(bot);
            if (!bot->GetVehicle())
            {
                Vehicle* kit = target->GetVehicleKit();
                if (kit && kit->GetAvailableSeatCount())
                    bot->EnterVehicle(target);
            }
            DropJob(bot->GetGUID());
            // A click that summons a vehicle seats the bot a moment later, so no failure is reported here.
            return true;
        }

        bool DoQuestItem(Job const& job)
        {
            Item* item = bot->GetItemByGuid(job.item);
            if (!item)
                return Fail("The quest item is gone.");
            SpellInfo const* info = sSpellMgr->GetSpellInfo(job.spellId);
            if (!info)
                return Fail("The quest item cannot be used.");
            std::string const itemText = ChatHelper::FormatItem(item->GetTemplate());

            Unit* unit = job.unitTarget ? botAI->GetUnit(job.unitTarget) : nullptr;
            GameObject* go = job.goTarget ? botAI->GetGameObject(job.goTarget) : nullptr;
            if (job.unitTarget && (!unit || !unit->IsInWorld() || unit->GetMapId() != bot->GetMapId()))
                return Fail("My target is gone.");
            if (job.goTarget && (!go || !go->isSpawned()))
                return Fail("The object is gone.");

            float range = info->GetMaxRange(info->IsPositive(), bot);
            if (range < NO_TARGET_DISTANCE)
                range = NO_TARGET_DISTANCE;
            float const stopAt = std::max(1.5f, range - 2.0f);

            WorldObject* walkTo = unit ? static_cast<WorldObject*>(unit) : static_cast<WorldObject*>(go);
            if (walkTo)
            {
                if (bot->GetDistance(walkTo) > stopAt || !bot->IsWithinLOSInMap(walkTo))
                {
                    if (!MoveTo(walkTo, bot->GetDistance(walkTo) > stopAt ? stopAt : 1.5f) && !IsMovingAllowed())
                        return Fail("I cannot move right now.");
                    return true;
                }
            }
            else if (job.dest)
            {
                float const closeEnough = job.destIsSpellTarget ? stopAt : NO_TARGET_DISTANCE;
                if (bot->GetExactDist(&*job.dest) > closeEnough)
                {
                    if (!MoveTo(bot->GetMapId(), job.dest->GetPositionX(), job.dest->GetPositionY(), job.dest->GetPositionZ()) && !IsMovingAllowed())
                        return Fail("I cannot move right now.");
                    return true;
                }
            }

            // No follow or walk may move it once it casts.
            if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
                return true;
            bool const taxi = bot->IsInFlight(); // some quest items are for a flight path
            bool const falls = !taxi && bot->Unit::IsFalling();
            if (!falls && !taxi)
                TofuBots::OrderedCast::Halt(bot, botAI);
            // The core refuses most items on a mount. It uses the item once it stands on the ground.
            bool const flies = bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING);
            if (!taxi && (bot->IsMounted() || flies) && !info->HasAttribute(SPELL_ATTR0_ALLOW_WHILE_MOUNTED))
            {
                TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
                return true;
            }
            // With little of the global cooldown left the core would queue the item for later, which looks like a refusal here.
            if (falls || bot->GetSpellHistory()->HasGlobalCooldown(info) || (job.retryMs && getMSTimeDiff(job.retryMs, getMSTime()) < RETRY_MS))
                return true;
            SpellCastTargets targets;
            std::string targetText;
            if (unit)
            {
                bot->SetSelection(unit->GetGUID());
                bot->SetFacingToObject(unit);
                targets.SetUnitTarget(unit);
                targetText = unit->GetName();
            }
            else if (go)
            {
                bot->SetFacingToObject(go);
                targets.SetGOTarget(go);
                targetText = go->GetName();
            }
            else if (job.dest && job.destIsSpellTarget)
            {
                targets.SetDst(*job.dest);
                targetText = "the ground";
            }
            // The job goes on until the cast is over, so the controller does not have the bot follow in the middle of it (Chris, 2026-12-24).
            Job cast = job;
            cast.casting = true;
            ++cast.tries;
            cast.text = targetText.empty() ? itemText : itemText + " on " + targetText;
            SetJob(bot->GetGUID(), cast);
            TofuBots::OrderedCast::Begin(bot, TofuBots::OrderedCast::Owner::QuestItem, job.spellId, job.item);
            UseItemWithTargets(bot, item, job.spellId, targets);
            return WatchCast(cast);
        }
    };

    // Lists the spells of the vehicle the bot just took a casting seat in, once per vehicle, in its master's spell report.
    class TofuVehicleAnnounceAction : public Action
    {
    public:
        TofuVehicleAnnounceAction(PlayerbotAI* botAI) : Action(botAI, VEHICLE_ANNOUNCE) {}

        bool Execute(Event /*event*/) override
        {
            Creature* vehicle = CastingVehicle(bot);
            if (!vehicle)
                return false;
            {
                std::lock_guard<std::mutex> guard(stateLock);
                announcedVehicles[bot->GetGUID()] = vehicle->GetGUID();
            }
            if (!TofuBots::RideReport::ListsSpellsOf(bot) && !TofuBots::RideReport::ListSpells(botAI->GetMaster(), bot, false))
                botAI->TellMaster(VehicleSpellText(vehicle));
            return true;
        }
    };

    // Drives the bot's vehicle after the master, or after the master's vehicle, at the bot's formation slot.
    class TofuVehicleFollowAction : public Action
    {
    public:
        TofuVehicleFollowAction(PlayerbotAI* botAI) : Action(botAI, VEHICLE_FOLLOW) {}

        bool Execute(Event /*event*/) override
        {
            Player* master = botAI->GetMaster();
            Unit* vehicle = bot->GetVehicleBase();
            if (!master || !vehicle)
                return false;
            // A charge or another forced move is running: a new follow would cut it short. The follow under it goes on when it ends.
            if (vehicle->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE)
                return true;
            Unit* leader = master->GetVehicleBase();
            if (!leader)
                leader = master;

            // The slot the formation gives this bot (computed from the master, who sits where his vehicle is), as a distance and an angle from the leader's facing, so the core follow holds it while the leader moves and turns. Melee has no slot.
            VehicleFollow wanted;
            wanted.leader = leader->GetGUID();
            if (Formation* formation = AI_VALUE(Formation*, "formation"))
            {
                WorldLocation const slot = formation->GetLocation();
                if (!Formation::IsNullLocation(slot) && slot.GetMapId() == leader->GetMapId())
                {
                    // MoveFollow keeps the follower at its own combat reach plus the range from the leader, so take the vehicle's reach off.
                    wanted.distance = std::max(0.0f, leader->GetExactDist2d(slot.GetPositionX(), slot.GetPositionY()) - vehicle->GetCombatReach());
                    wanted.angle = leader->GetRelativeAngle(slot.GetPositionX(), slot.GetPositionY());
                    wanted.slotted = true;
                }
            }

            VehicleFollow previous;
            {
                std::lock_guard<std::mutex> guard(stateLock);
                auto it = vehicleLeaders.find(bot->GetGUID());
                if (it != vehicleLeaders.end())
                    previous = it->second;
            }

            bool same = vehicle->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE && previous.leader == wanted.leader && previous.slotted == wanted.slotted;
            if (same && wanted.slotted)
            {
                float const turn = std::fabs(Position::NormalizeOrientation(wanted.angle - previous.angle));
                same = std::fabs(wanted.distance - previous.distance) <= VEHICLE_SLOT_MOVE && std::min(turn, 2.0f * static_cast<float>(M_PI) - turn) <= VEHICLE_SLOT_TURN;
            }
            if (same)
                return true;

            if (!wanted.slotted)
            {
                wanted.distance = VEHICLE_FOLLOW_DISTANCE;
                wanted.angle = frand(0.0f, 2.0f * static_cast<float>(M_PI));
            }
            vehicle->GetMotionMaster()->Clear();
            vehicle->GetMotionMaster()->MoveFollow(leader, wanted.distance, wanted.angle);
            {
                std::lock_guard<std::mutex> guard(stateLock);
                vehicleLeaders[bot->GetGUID()] = wanted;
            }
            // Returns true so stock follow, which would move the bot's body instead of the vehicle, does not run this tick.
            return true;
        }
    };

    // Casts the newest vehicle spell the master pressed that the bot's vehicle can cast now, once per press.
    class TofuVehicleMirrorAction : public Action
    {
    public:
        TofuVehicleMirrorAction(PlayerbotAI* botAI) : Action(botAI, VEHICLE_MIRROR) {}

        bool Execute(Event /*event*/) override
        {
            for (MirrorCast const& cast : OpenMirrors(bot->GetGUID()))
            {
                if (!CastMirror(bot, botAI, cast, false))
                    continue;
                DropMirror(bot->GetGUID(), cast);
                return true;
            }
            return false;
        }
    };

    // Puts back the weapons the lance replaced: the main hand into its slot (the lance goes to the main hand's place in the bags), then the off hand.
    class TofuLanceRestoreAction : public Action
    {
    public:
        TofuLanceRestoreAction(PlayerbotAI* botAI) : Action(botAI, LANCE_RESTORE) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<LanceSwap> swap = GetLanceSwap(bot->GetGUID());
            DropLanceSwap(bot->GetGUID());
            if (!swap)
                return false;
            Item* mainHand = swap->mainHand ? bot->GetItemByGuid(swap->mainHand) : nullptr;
            Item* offHand = swap->offHand ? bot->GetItemByGuid(swap->offHand) : nullptr;
            std::vector<std::string> back;
            if (mainHand && !mainHand->IsEquipped())
            {
                EquipToSlot(bot, mainHand, EQUIPMENT_SLOT_MAINHAND);
                if (mainHand->IsEquipped())
                    back.push_back(ChatHelper::FormatItem(mainHand->GetTemplate()));
            }
            if (offHand && !offHand->IsEquipped())
            {
                EquipToSlot(bot, offHand, EQUIPMENT_SLOT_OFFHAND);
                if (offHand->IsEquipped())
                    back.push_back(ChatHelper::FormatItem(offHand->GetTemplate()));
            }
            if (back.empty())
            {
                if ((swap->mainHand && !mainHand) || (swap->offHand && !offHand))
                    TofuBotReport::Say(bot, "Could not find the weapons to put back on");
                return false;
            }
            TofuBotReport::Say(bot, "Put weapons back on", back.size() == 1 ? back[0] : back[0] + " and " + back[1]);
            return true;
        }
    };

    // While the ride command's lance is on, stock equip upgrades must not swap it for the bot's usual weapon.
    class TofuLanceMultiplier : public Multiplier
    {
    public:
        TofuLanceMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, LANCE_MULTIPLIER) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot || action->getName() != EQUIP_UPGRADES_ACTION)
                return 1.0f;
            return HasLanceSwap(bot->GetGUID()) ? 0.0f : 1.0f;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuQuestingStrategy : public Strategy
    {
    public:
        TofuQuestingStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_RIDE, { NextAction(ACT_RIDE, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_VCAST, { NextAction(ACT_VCAST, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_QITEM, { NextAction(ACT_QITEM, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_QSYNC, { NextAction(ACT_QSYNC, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_QHARD, { NextAction(ACT_QHARD, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_QNPC, { NextAction(ACT_QNPC, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(QNPC_JOB, { NextAction(QNPC_JOB, ACTION_MOVE + 9.0f) }));
            triggers.push_back(new TriggerNode(VEHICLE_MIRROR, { NextAction(VEHICLE_MIRROR, ACTION_EMERGENCY + 6.0f) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
            triggers.push_back(new TriggerNode(VEHICLE_FOLLOW, { NextAction(VEHICLE_FOLLOW, ACTION_MOVE + 8.0f) }));
            triggers.push_back(new TriggerNode(VEHICLE_ANNOUNCE, { NextAction(VEHICLE_ANNOUNCE, ACTION_MOVE + 10.0f) }));
            triggers.push_back(new TriggerNode(LANCE_RESTORE, { NextAction(LANCE_RESTORE, ACTION_MOVE + 10.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuLanceMultiplier(botAI));
        }
    };

    class TofuQuestingStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuQuestingStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuQuestingStrategy(botAI); };
        }
    };

    class TofuQuestingTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuQuestingTriggerContext()
        {
            creators[CMD_RIDE] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_RIDE); };
            creators[CMD_VCAST] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_VCAST); };
            creators[CMD_QITEM] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_QITEM); };
            creators[CMD_QSYNC] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_QSYNC); };
            creators[CMD_QHARD] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_QHARD); };
            creators[CMD_QNPC] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_QNPC); };
            creators[QNPC_JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuQNpcJobTrigger(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuQuestJobTrigger(botAI); };
            creators[VEHICLE_FOLLOW] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuVehicleFollowTrigger(botAI); };
            creators[VEHICLE_MIRROR] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuVehicleMirrorTrigger(botAI); };
            creators[VEHICLE_ANNOUNCE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuVehicleAnnounceTrigger(botAI); };
            creators[LANCE_RESTORE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuLanceRestoreTrigger(botAI); };
        }
    };

    class TofuQuestingActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuQuestingActionContext()
        {
            creators[ACT_RIDE] = [](PlayerbotAI* botAI) -> Action* { return new TofuRideAction(botAI); };
            creators[ACT_VCAST] = [](PlayerbotAI* botAI) -> Action* { return new TofuVCastAction(botAI); };
            creators[ACT_QITEM] = [](PlayerbotAI* botAI) -> Action* { return new TofuQItemAction(botAI); };
            creators[ACT_QSYNC] = [](PlayerbotAI* botAI) -> Action* { return new TofuQSyncAction(botAI); };
            creators[ACT_QHARD] = [](PlayerbotAI* botAI) -> Action* { return new TofuQHardAction(botAI); };
            creators[ACT_QNPC] = [](PlayerbotAI* botAI) -> Action* { return new TofuQNpcAction(botAI); };
            creators[QNPC_JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuQNpcJobAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuQuestJobAction(botAI); };
            creators[VEHICLE_FOLLOW] = [](PlayerbotAI* botAI) -> Action* { return new TofuVehicleFollowAction(botAI); };
            creators[VEHICLE_MIRROR] = [](PlayerbotAI* botAI) -> Action* { return new TofuVehicleMirrorAction(botAI); };
            creators[VEHICLE_ANNOUNCE] = [](PlayerbotAI* botAI) -> Action* { return new TofuVehicleAnnounceAction(botAI); };
            creators[LANCE_RESTORE] = [](PlayerbotAI* botAI) -> Action* { return new TofuLanceRestoreAction(botAI); };
        }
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
        Ctx::sharedStrategyContexts.Add(new TofuQuestingStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuQuestingTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuQuestingActionContext());
    }
}

// A movement command ends the bot's qnpc errand for the same master.
static void CallAway(Player* master, Player* bot)
{
    if (!bot || bot == master || TofuReception::Ignoring(bot))
        return;
    std::optional<GiverJob> const job = GetGiverJob(bot->GetGUID());
    if (!job || job->master != master->GetGUID())
        return;
    DropGiverJob(bot->GetGUID());
    TofuBots::QuestTally::ReportGiver(master, bot, false, { "Called away by your movement command" });
}

class TofuBotQuesting_WorldScript : public WorldScript
{
public:
    TofuBotQuesting_WorldScript() : WorldScript("TofuBotQuesting_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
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
        AppendAll();
        appended = true;
        TofuBots::OrderedCast::RegisterCallOff(TofuBots::OrderedCast::Owner::QuestItem, CallOffQuestItem);
        TofuBots::Controller::RegisterTask(TofuBots::Model::Task::QuestGiver, [](Player* bot) { return HasGiverJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* botAI)
        {
            DropGiverJob(bot->GetGUID());
            if (Player* master = botAI->GetMaster())
                TofuBots::QuestTally::ReportGiver(master, bot, false, { "Interrupted" });
        });
        TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Ride, [](Player* bot)
        {
            std::optional<Job> const job = GetJob(bot->GetGUID());
            return job && job->type == JobType::Ride;
        }, [](Player* bot, PlayerbotAI* /*botAI*/) { DropJob(bot->GetGUID()); });
        TofuBots::Controller::RegisterTask(TofuBots::Model::Task::QuestItem, [](Player* bot)
        {
            std::optional<Job> const job = GetJob(bot->GetGUID());
            return job && job->type == JobType::QuestItem;
        }, [](Player* bot, PlayerbotAI* /*botAI*/)
        {
            DropJob(bot->GetGUID());
            TofuBots::OrderedCast::Break(bot, TofuBots::OrderedCast::Owner::QuestItem);
        });
        LOG_INFO("module", "TofuBotsAdjustments: bot questing enabled (ride with lances, vcast, qitem, qsync quest sync, qhard quest wipe, qnpc, vehicle follow, vehicle spell mirror, vehicle spell list).");
    }

private:
    static void AppendAll()
    {
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

    bool registered = false;
    bool appended = false;
};

// Notes the master's press of a vehicle spell for each of his bots in another vehicle with the same spell. It reads his client's request, not his cast, so his own range and cooldown do not matter. Only bots on his map are given it, and they cast on their own tick.
class TofuBotQuesting_ServerScript : public ServerScript
{
public:
    TofuBotQuesting_ServerScript() : ServerScript("TofuBotQuesting_ServerScript", { SERVERHOOK_CAN_PACKET_RECEIVE }) {}

    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        uint16 const opcode = packet.GetOpcode();
        if (!session || !settings.enable || (opcode != CMSG_PET_CAST_SPELL && opcode != CMSG_PET_ACTION && opcode != CMSG_CAST_SPELL))
            return true;
        Player* driver = session->GetPlayer();
        if (!driver || !driver->IsInWorld() || !driver->GetCharm() || !driver->GetGroup() || !TofuBots::IsClientPlayer(driver))
            return true;
        std::optional<MirrorCast> const cast = ReadVehiclePress(driver, packet);
        if (!cast)
            return true;

        for (GroupReference* ref = driver->GetGroup()->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == driver || !member->IsInWorld() || !member->IsInMap(driver))
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            if (!memberAI || memberAI->GetMaster() != driver || !IsPlayersBot(member, memberAI) || TofuReception::Ignoring(member))
                continue;
            Unit* memberVehicle = member->GetVehicleBase();
            if (!memberVehicle || memberVehicle == driver->GetCharm() || !VehicleHasSpell(memberVehicle->ToCreature(), cast->spellId))
                continue;
            AddMirror(member->GetGUID(), *cast);
        }
        return true;
    }
};

class TofuBotQuesting_PlayerScript : public PlayerScript
{
public:
    TofuBotQuesting_PlayerScript() : PlayerScript("TofuBotQuesting_PlayerScript", { PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            ClearState(player->GetGUID());
    }

    // The commands are only noted, never blocked.
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Player* receiver) override
    {
        if (settings.enable && player && receiver && TofuBots::Orders::IsMoveCommand(msg))
            CallAway(player, receiver);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Group* group) override
    {
        if (settings.enable && player && group && TofuBots::Orders::IsMoveCommand(msg))
            for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
                CallAway(player, itr->GetSource());
        return true;
    }
};

void AddSC_tofubots_questing()
{
    new TofuBotQuesting_WorldScript();
    new TofuBotQuesting_ServerScript();
    new TofuBotQuesting_PlayerScript();
}
