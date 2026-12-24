/*
 * mod-tofubots-adjustments, ride report (Tofu Worldview): the "ride" command's one report, and the vehicle spell report ("vcast ?").
 *
 * Every bot of a master that hears "ride" in party or raid chat joins his open report (BotQuesting.cpp calls Begin, Failed, Clicked). The world thread watches the bots until each one sits in a vehicle, failed, or ran out of time (ROUND_LIMIT_MS: the 30 s ride job plus SEAT_WAIT_MS), then posts, in the Playerbots channel:
 *   Got on <vehicle>: x/y bots: a, b.          ("a vehicle" when they got on different kinds, then one line per kind)
 *   <why not>: c.                              one line per reason
 *   Equipped a lance: a, b.
 *   the vehicle spell blocks (below) of the bots that got a seat that can cast
 *
 * Vehicle spell report: every bot that hears "vcast ?" in party or raid chat, or that took a casting seat outside a ride report, joins its master's open spell report; GATHER_MS after the last one joined, the world thread reads their seats and posts one block of seven lines per kind of vehicle and seat:
 *   <vehicle>, <driver|gunner|passenger> spells n/m: a, b.   n bots in that kind of seat, of the m bots of the report that sit in a vehicle; driver: the seat steers, gunner: it only casts, passenger: neither
 *   1. <link>                                                bar slots 1 to 6, "n/a" for a slot without a castable spell
 *   ...
 *   6. n/a
 * With nobody in a vehicle, "vcast ?" gets "Vehicle spells: no bots in a vehicle."
 *
 * A "ride" or "vcast ?" whispered to one bot opens no report: that bot answers as before (TofuBot reads whispered answers).
 */

#include "BotRideReport.h"
#include "BotChannel.h"
#include "TofuBotsCommon.h"

#include "ChatHelper.h"
#include "Creature.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "TofuBotReport.h"
#include "Vehicle.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <mutex>
#include <unordered_map>

namespace
{
    constexpr uint32 CHECK_MS = 250;
    constexpr uint32 GATHER_MS = 1500;       // bots act on a party message on their own ticks: wait this long after the last one joined
    constexpr uint32 SEAT_WAIT_MS = 3000;    // a click that summons the vehicle seats the bot a moment later
    constexpr uint32 ROUND_LIMIT_MS = 33000; // BotQuesting's JOB_TIMEOUT_MS plus SEAT_WAIT_MS
    constexpr uint32 WHISPER_MS = 5000;      // a whispered command is acted on within this time
    constexpr uint32 HOLD_MS = 3000;         // after the report, bots it listed still keep their spell list to themselves
    constexpr uint8 BAR_SLOTS = 6;

    using SlotTexts = std::array<std::string, BAR_SLOTS>; // the bar slots' spell links, "n/a" for none

    // A bot's seat for the spell blocks; vehicle empty: it sits in none.
    struct Seat
    {
        std::string bot;
        std::string vehicle;
        std::string kind; // "driver", "gunner", or "passenger"
        SlotTexts spells;
    };

    enum class State
    {
        Pending,
        Riding,
        Failed,
        Outside // not counted: it sat in a vehicle before the command
    };

    struct Entry
    {
        ObjectGuid bot;
        std::string name;
        State state = State::Pending;
        std::string result;
        std::string detail;
        Seat seat;
        bool lance = false;
        uint32 startMs = 0;
        uint32 clickMs = 0; // 0 = not yet
    };

    struct Round
    {
        uint32 lastJoinMs = 0;
        std::vector<Entry> entries;
    };

    std::mutex lock;
    std::unordered_map<ObjectGuid, Round> rounds;       // by master
    std::unordered_map<ObjectGuid, uint32> whispered;   // bot -> when a player whispered it "ride"
    std::unordered_map<ObjectGuid, uint32> whisperedSpells; // bot -> when a player whispered it "vcast ?"
    std::unordered_map<ObjectGuid, uint32> listed;      // bot -> when a report with its vehicle spells was posted

    struct SpellRound
    {
        uint32 lastJoinMs = 0;
        bool asked = false; // by "vcast ?": answered even when nobody sits in a vehicle
        std::vector<ObjectGuid> bots;
    };
    std::unordered_map<ObjectGuid, SpellRound> spellRounds; // by master

    // World thread. The seat the bot is in.
    Seat SeatOf(Player* bot)
    {
        Seat result;
        result.bot = bot->GetName();
        result.spells.fill("n/a");
        Vehicle* vehicle = bot->GetVehicle();
        if (!vehicle)
            return result;
        Unit* base = vehicle->GetBase();
        result.vehicle = base ? base->GetName() : "a vehicle";
        result.kind = "passenger";
        VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
        if (!seat)
            return result;
        bool const casts = (seat->m_flags & VEHICLE_SEAT_FLAG_CAN_CAST) != 0;
        if (seat->CanControl())
            result.kind = "driver";
        else if (casts)
            result.kind = "gunner";
        Creature* creature = base && base->IsAlive() ? base->ToCreature() : nullptr;
        if (!casts || !creature)
            return result;
        for (uint8 i = 0; i < BAR_SLOTS; ++i)
        {
            SpellInfo const* info = sSpellMgr->GetSpellInfo(creature->m_spells[i]);
            if (info && !info->IsPassive())
                result.spells[i] = ChatHelper::FormatSpell(info);
        }
        return result;
    }

    // One block per kind of vehicle and seat. total: the bots in a vehicle.
    void PostSpells(Player* master, std::vector<Seat> const& seats, std::size_t total)
    {
        std::vector<bool> told(seats.size(), false);
        for (std::size_t i = 0; i < seats.size(); ++i)
        {
            if (told[i])
                continue;
            std::vector<std::pair<std::string, std::string>> names;
            for (std::size_t j = i; j < seats.size(); ++j)
                if (seats[j].vehicle == seats[i].vehicle && seats[j].kind == seats[i].kind && seats[j].spells == seats[i].spells)
                {
                    told[j] = true;
                    names.push_back({ seats[j].bot, "" });
                }
            std::string const head = seats[i].vehicle + ", " + seats[i].kind + " spells " + std::to_string(names.size()) + "/" + std::to_string(total);
            for (std::string const& line : TofuBotReport::ResultLines(head, names))
                TofuBots::Channel::MasterLine(master, line);
            for (uint8 slot = 0; slot < BAR_SLOTS; ++slot)
                TofuBots::Channel::MasterLine(master, std::to_string(slot + 1) + ". " + seats[i].spells[slot]);
        }
    }

    // World thread: posts the spell reports no bot joined for GATHER_MS.
    void UpdateSpells(uint32 now)
    {
        std::vector<std::pair<ObjectGuid, SpellRound>> ready;
        {
            std::lock_guard<std::mutex> guard(lock);
            for (auto it = spellRounds.begin(); it != spellRounds.end();)
            {
                if (getMSTimeDiff(it->second.lastJoinMs, now) < GATHER_MS)
                {
                    ++it;
                    continue;
                }
                ready.emplace_back(it->first, std::move(it->second));
                it = spellRounds.erase(it);
            }
        }
        for (auto const& [masterGuid, round] : ready)
        {
            Player* master = ObjectAccessor::FindPlayer(masterGuid);
            if (!master)
                continue;
            std::vector<Seat> seats;
            for (ObjectGuid guid : round.bots)
                if (Player* bot = ObjectAccessor::FindPlayer(guid))
                    if (Seat seat = SeatOf(bot); !seat.vehicle.empty())
                        seats.push_back(std::move(seat));
            if (!seats.empty())
                PostSpells(master, seats, seats.size());
            else if (round.asked)
                TofuBots::Channel::MasterLine(master, "Vehicle spells: no bots in a vehicle.");
        }
    }

    // Under the lock. The bot's entry in any open report, or nullptr.
    Entry* Find(ObjectGuid bot)
    {
        for (auto& [master, round] : rounds)
            for (Entry& entry : round.entries)
                if (entry.bot == bot)
                    return &entry;
        return nullptr;
    }

    void Fail(Entry& entry, std::string const& result, std::string const& detail = "")
    {
        entry.state = State::Failed;
        entry.result = result;
        entry.detail = detail;
    }

    // World thread, under the lock: whether the bot sits, or can no longer get there.
    void Check(Entry& entry, uint32 now)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(entry.bot);
        if (!bot)
        {
            Fail(entry, "Offline");
            return;
        }
        if (bot->IsInWorld())
        {
            if (bot->GetVehicle())
            {
                entry.state = State::Riding;
                entry.seat = SeatOf(bot);
                return;
            }
            if (!bot->IsAlive())
            {
                Fail(entry, "Dead");
                return;
            }
        }
        if (entry.clickMs && getMSTimeDiff(entry.clickMs, now) >= SEAT_WAIT_MS)
            Fail(entry, "Clicked it but got no seat");
        else if (getMSTimeDiff(entry.startMs, now) >= ROUND_LIMIT_MS)
            Fail(entry, "Could not get there in time");
    }

    void Post(Player* master, Round const& round)
    {
        std::vector<std::string> kinds;
        for (Entry const& entry : round.entries)
            if (entry.state == State::Riding && std::find(kinds.begin(), kinds.end(), entry.seat.vehicle) == kinds.end())
                kinds.push_back(entry.seat.vehicle);

        std::vector<TofuBotReport::BotResult> results;
        std::vector<TofuBotReport::Note> notes;
        for (Entry const& entry : round.entries)
        {
            results.push_back({ entry.name, entry.result, entry.detail, entry.state != State::Outside });
            if (entry.state == State::Riding && kinds.size() > 1)
                notes.push_back({ entry.seat.vehicle, entry.name, "" });
        }
        for (Entry const& entry : round.entries)
            if (entry.state == State::Riding && entry.lance)
                notes.push_back({ "Equipped a lance", entry.name, "" });
        for (std::string const& line : TofuBotReport::Format("Got on", kinds.size() == 1 ? kinds.front() : "a vehicle", results, notes))
            TofuBots::Channel::MasterLine(master, line);

        std::vector<Seat> seats;
        std::size_t riding = 0;
        for (Entry const& entry : round.entries)
            if (entry.state == State::Riding)
            {
                ++riding;
                if (entry.seat.kind != "passenger")
                    seats.push_back(entry.seat);
            }
        PostSpells(master, seats, riding);
    }

    // World thread: checks the bots of every open report and posts the ones that are complete.
    void Update()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, Round>> ready;
        {
            std::lock_guard<std::mutex> guard(lock);
            std::erase_if(whispered, [now](auto const& item) { return getMSTimeDiff(item.second, now) >= WHISPER_MS; });
            std::erase_if(whisperedSpells, [now](auto const& item) { return getMSTimeDiff(item.second, now) >= WHISPER_MS; });
            std::erase_if(listed, [now](auto const& item) { return getMSTimeDiff(item.second, now) >= HOLD_MS; });
            for (auto it = rounds.begin(); it != rounds.end();)
            {
                bool open = getMSTimeDiff(it->second.lastJoinMs, now) < GATHER_MS;
                for (Entry& entry : it->second.entries)
                {
                    if (entry.state == State::Pending)
                        Check(entry, now);
                    if (entry.state == State::Pending)
                        open = true;
                }
                if (open)
                {
                    ++it;
                    continue;
                }
                for (Entry const& entry : it->second.entries)
                    if (entry.state == State::Riding)
                        listed[entry.bot] = now;
                ready.emplace_back(it->first, std::move(it->second));
                it = rounds.erase(it);
            }
        }
        for (auto const& [masterGuid, round] : ready)
            if (Player* master = ObjectAccessor::FindPlayer(masterGuid))
                Post(master, round);
        UpdateSpells(now);
    }
}

namespace TofuBots::RideReport
{
    void Begin(Player* master, Player* bot)
    {
        if (!master || !bot)
            return;
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(lock);
        if (whispered.erase(bot->GetGUID()))
            return;
        Round& round = rounds[master->GetGUID()];
        round.lastJoinMs = now;
        auto it = std::find_if(round.entries.begin(), round.entries.end(), [bot](Entry const& entry) { return entry.bot == bot->GetGUID(); });
        // The command came again while the report is open: a bot that got on keeps its result, any other starts over.
        if (it != round.entries.end() && it->state == State::Riding && bot->GetVehicle())
            return;
        Entry entry;
        entry.bot = bot->GetGUID();
        entry.name = bot->GetName();
        entry.startMs = now;
        if (it != round.entries.end())
        {
            entry.lance = it->lance;
            *it = entry;
        }
        else
            round.entries.push_back(entry);
    }

    bool Failed(Player* bot, std::string const& result, std::string const& detail)
    {
        std::lock_guard<std::mutex> guard(lock);
        Entry* entry = Find(bot->GetGUID());
        if (!entry)
            return false;
        if (entry->state == State::Pending)
            Fail(*entry, result, detail);
        return true;
    }

    bool AlreadyRiding(Player* bot)
    {
        std::lock_guard<std::mutex> guard(lock);
        Entry* entry = Find(bot->GetGUID());
        if (!entry)
            return false;
        if (entry->state == State::Pending)
        {
            entry->state = State::Outside;
            entry->result = "Already in a vehicle";
        }
        return true;
    }

    bool LanceEquipped(Player* bot)
    {
        std::lock_guard<std::mutex> guard(lock);
        Entry* entry = Find(bot->GetGUID());
        if (!entry)
            return false;
        entry->lance = true;
        return true;
    }

    void Clicked(Player* bot)
    {
        std::lock_guard<std::mutex> guard(lock);
        if (Entry* entry = Find(bot->GetGUID()))
            entry->clickMs = std::max<uint32>(1, getMSTime());
    }

    bool ListsSpellsOf(Player* bot)
    {
        std::lock_guard<std::mutex> guard(lock);
        if (Entry const* entry = Find(bot->GetGUID()))
            return entry->state == State::Pending || entry->state == State::Riding;
        return listed.count(bot->GetGUID()) != 0;
    }

    bool ListSpells(Player* master, Player* bot, bool asked)
    {
        if (!master || !bot)
            return false;
        std::lock_guard<std::mutex> guard(lock);
        if (asked && whisperedSpells.erase(bot->GetGUID()))
            return false;
        SpellRound& round = spellRounds[master->GetGUID()];
        round.lastJoinMs = getMSTime();
        round.asked = round.asked || asked;
        if (std::find(round.bots.begin(), round.bots.end(), bot->GetGUID()) == round.bots.end())
            round.bots.push_back(bot->GetGUID());
        return true;
    }

    std::vector<std::string> SpellPieces(Creature* vehicle)
    {
        std::vector<std::string> pieces;
        if (!vehicle)
            return pieces;
        for (uint8 i = 0; i < BAR_SLOTS; ++i)
        {
            SpellInfo const* info = sSpellMgr->GetSpellInfo(vehicle->m_spells[i]);
            if (info && !info->IsPassive())
                pieces.push_back(std::to_string(i + 1) + " " + ChatHelper::FormatSpell(info));
        }
        return pieces;
    }
}

class TofuBotRideReport_WorldScript : public WorldScript
{
public:
    TofuBotRideReport_WorldScript() : WorldScript("TofuBotRideReport_WorldScript", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnStartup() override
    {
        LOG_INFO("module", "TofuBotsAdjustments: ride report enabled (one report per ride command given in party or raid chat, posted when every bot got on or failed, after {} s at most; vehicle spells as one block per kind of vehicle and seat).", ROUND_LIMIT_MS / IN_MILLISECONDS);
    }

    void OnUpdate(uint32 diff) override
    {
        timer += diff;
        if (timer < CHECK_MS)
            return;
        timer = 0;
        Update();
    }

private:
    uint32 timer = 0;
};

// Notes a "ride" or "vcast ?" whispered to a bot, before the bot acts on it on its next tick.
class TofuBotRideReport_PlayerScript : public PlayerScript
{
public:
    TofuBotRideReport_PlayerScript() : PlayerScript("TofuBotRideReport_PlayerScript", { PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT }) {}

    using PlayerScript::OnPlayerCanUseChat; // keep the base overloads visible

    bool OnPlayerCanUseChat(Player* /*player*/, uint32 type, uint32 lang, std::string& msg, Player* receiver) override
    {
        if (type != CHAT_MSG_WHISPER || lang == LANG_ADDON || !receiver || !GET_PLAYERBOT_AI(receiver))
            return true;
        std::string text = msg;
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (text.find("ride") != std::string::npos)
        {
            std::lock_guard<std::mutex> guard(lock);
            whispered[receiver->GetGUID()] = getMSTime();
        }
        if (text.find("vcast") != std::string::npos && text.find('?') != std::string::npos)
        {
            std::lock_guard<std::mutex> guard(lock);
            whisperedSpells[receiver->GetGUID()] = getMSTime();
        }
        return true;
    }
};

void AddSC_tofubots_ride_report()
{
    new TofuBotRideReport_WorldScript();
    new TofuBotRideReport_PlayerScript();
}
