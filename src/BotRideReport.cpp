/*
 * mod-tofubots-adjustments, ride report (Tofu Worldview): the "ride" command's one report.
 *
 * Every bot of a master that hears "ride" in party or raid chat joins his open report (BotQuesting.cpp calls Begin, Failed, Clicked). The world thread watches the bots until each one sits in a vehicle, failed, or ran out of time (ROUND_LIMIT_MS: the 30 s ride job plus SEAT_WAIT_MS), then posts, in the Playerbots channel:
 *   Got on <vehicle>: x/y bots: a, b.          ("a vehicle" when they got on different kinds, then one line per kind)
 *   <why not>: c.                              one line per reason
 *   Equipped a lance: a, b.
 *   Vehicle spells (<vehicle>): 1 <link> ...   once per kind of vehicle, split to fit
 * A "ride" whispered to one bot opens no report: that bot answers as before (Unbot reads whispered answers).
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
        std::string vehicle;
        std::vector<std::string> spells;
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
    std::unordered_map<ObjectGuid, uint32> listed;      // bot -> when a report with its vehicle spells was posted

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
            if (Vehicle* vehicle = bot->GetVehicle())
            {
                entry.state = State::Riding;
                Unit* base = vehicle->GetBase();
                entry.vehicle = base ? base->GetName() : "a vehicle";
                VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
                if (base && base->IsAlive() && seat && (seat->m_flags & VEHICLE_SEAT_FLAG_CAN_CAST))
                    entry.spells = TofuBots::RideReport::SpellPieces(base->ToCreature());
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
            if (entry.state == State::Riding && std::find(kinds.begin(), kinds.end(), entry.vehicle) == kinds.end())
                kinds.push_back(entry.vehicle);

        std::vector<TofuBotReport::BotResult> results;
        std::vector<TofuBotReport::Note> notes;
        for (Entry const& entry : round.entries)
        {
            results.push_back({ entry.name, entry.result, entry.detail, entry.state != State::Outside });
            if (entry.state == State::Riding && kinds.size() > 1)
                notes.push_back({ entry.vehicle, entry.name, "" });
        }
        for (Entry const& entry : round.entries)
            if (entry.state == State::Riding && entry.lance)
                notes.push_back({ "Equipped a lance", entry.name, "" });
        for (std::string const& line : TofuBotReport::Format("Got on", kinds.size() == 1 ? kinds.front() : "a vehicle", results, notes))
            TofuBots::Channel::MasterLine(master, line);

        std::vector<std::pair<std::string, std::vector<std::string>>> told;
        for (Entry const& entry : round.entries)
        {
            if (entry.state != State::Riding || entry.spells.empty())
                continue;
            std::pair<std::string, std::vector<std::string>> const list(entry.vehicle, entry.spells);
            if (std::find(told.begin(), told.end(), list) != told.end())
                continue;
            told.push_back(list);
            std::string const head = "Vehicle spells (" + entry.vehicle + "):";
            std::string line = head;
            for (std::string const& piece : entry.spells)
            {
                if (line.size() > head.size() && line.size() + 1 + piece.size() > TofuBotReport::MAX_LINE)
                {
                    TofuBots::Channel::MasterLine(master, line);
                    line = head;
                }
                line += " " + piece;
            }
            TofuBots::Channel::MasterLine(master, line);
        }
    }

    // World thread: checks the bots of every open report and posts the ones that are complete.
    void Update()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, Round>> ready;
        {
            std::lock_guard<std::mutex> guard(lock);
            std::erase_if(whispered, [now](auto const& item) { return getMSTimeDiff(item.second, now) >= WHISPER_MS; });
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
        LOG_INFO("module", "TofuBotsAdjustments: ride report enabled (one report per ride command given in party or raid chat, posted when every bot got on or failed, after {} s at most).", ROUND_LIMIT_MS / IN_MILLISECONDS);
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

// Notes a "ride" whispered to a bot, before the bot acts on it on its next tick.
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
        return true;
    }
};

void AddSC_tofubots_ride_report()
{
    new TofuBotRideReport_WorldScript();
    new TofuBotRideReport_PlayerScript();
}
