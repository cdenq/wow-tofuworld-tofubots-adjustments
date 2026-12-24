/*
 * mod-tofubots-adjustments, Playerbots channel (Tofu Worldview): a player's own bots report to him in a chat channel ("Playerbots" by default) instead of whispering, so their bookkeeping stays out of his whispers and general chat.
 *
 * - The playerbots fork offers every message a bot would whisper to its master (PlayerbotAI::TellMasterNoFacing) and its grouped error lines (PlayerbotMgr::CheckTellErrors) to TofuBotChannel's handlers, which this file sets. A message from one of a real player's own bots (altbot, class bot, or autonomous alt grouped with him) goes to the channel; with Channel.WhisperReplies = 1 a bot answering a whisper command of the last 2 seconds still whispers, because TofuBot reads those answers ("co ?", "vcast ?", "qitem ?").
 * - Channel lines are sent to the master alone (CHAT_MSG_CHANNEL with the channel's name, from the bot), not broadcast, so another player in the channel sees only his own bots.
 * - The master is put in the channel on the world thread within about a second of having an own bot in his group, or the first time one of his bots has something to say (as /join does), at least 5 s after he logs in, so the client's own rejoin of the channels it remembers comes first. The core has no hook for joining or leaving a channel and its member check is private, so his client's CMSG_JOIN_CHANNEL and CMSG_LEAVE_CHANNEL packets for this channel are watched (ServerScript::CanPacketReceive, by account). Until he is in it, and after he leaves it with /leave (respected until his next login), the bots whisper as before.
 * - Summary lines that no bot says (the quest tally, BotQuestTally.cpp) are sent with the master as the sender.
 * - Report standard (playerbots fork TofuBotReport.h; claude/reference/bot-reports.md): a line about an open event of the master (TofuBotReport::Covers: it names the quest of an open quest round, or is a stock quest reply while one is open) is held back and written to Server.log, because the event's summary reports it. Every other line from his own bots, except answers to a whisper command, waits FOLD_MS after his bots' last line and is folded by result: a result two or more bots gave becomes one line "<result>: a, b." ("all <n> bots" when it is every own bot in his group; a TofuBotReport::Say detail in parentheses after the name), sent by the master; a result one bot gave is sent by that bot as it said it. This works with the channel on or off (off: whispers and system messages, as BotLine and MasterLine do).
 * - Opened containers: stock playerbots says "Opened item: <name>" per bot and item, seconds apart. Those lines wait OPENED_QUIET_MS after the last one (at most OPENED_MAX_MS after the first) and go out as one line: "Opened <item>: a, b." for one kind of item, "Opened items: a (<item>, <item>), b (<item>)." for several.
 */

#include "BotChannel.h"
#include "BotQuestTally.h"

#include "Channel.h"
#include "ChannelMgr.h"
#include "Chat.h"
#include "Config.h"
#include "Log.h"
#include "Opcodes.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"

#include "Group.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "TofuBotReport.h"
#include "TofuBotChannel.h"

#include "TofuBotsCommon.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <unordered_map>
#include <string>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr uint32 JOIN_CHECK_MS = 1000;
    constexpr uint32 LOGIN_GRACE_MS = 5000; // the client rejoins the custom channels it remembers right after login
    constexpr size_t MAX_LINE = 240; // the client cuts chat messages at 255 characters
    constexpr uint32 FOLD_MS = 1500; // a master's bot lines wait this long after his bots' last line, then fold by result
    constexpr uint32 FOLD_CHECK_MS = 250;
    constexpr uint32 OPENED_QUIET_MS = 4000; // opened containers: wait this long after the last one, because bots open theirs one at a time
    constexpr uint32 OPENED_MAX_MS = 20000;  // but no longer than this after the first
    std::string const OPENED_PREFIX = "Opened item: "; // stock OpenItemAction::OpenItem

    struct Settings
    {
        bool enable = false;
        std::string name = "Playerbots";
        bool whisperReplies = true;
    };

    Settings settings;

    // Whether each account's client is in the channel, from its own join and leave packets and from our joins. Unknown until either happens after login. Any thread.
    enum class Member
    {
        Unknown,
        Joined,
        Left
    };

    std::mutex lock;
    std::unordered_map<uint32, Member> members;      // account -> state
    std::unordered_map<uint32, uint32> loginMs;      // account -> login time
    std::unordered_set<ObjectGuid> pending;          // masters waiting to be put in the channel

    // Lines waiting to be folded, per master, in arrival order.
    struct FoldLine
    {
        ObjectGuid bot;
        std::string botName;
        std::string text;
        std::string result;
        std::string detail;
    };
    struct FoldQueue
    {
        uint32 lastMs = 0;
        std::vector<FoldLine> lines;
    };
    std::unordered_map<ObjectGuid, FoldQueue> folds;

    // Containers a master's bots opened, waiting for their one line: per bot (in arrival order) the names of what it opened, each once.
    struct OpenedQueue
    {
        uint32 firstMs = 0;
        uint32 lastMs = 0;
        std::vector<std::pair<std::string, std::vector<std::string>>> bots;
    };
    std::unordered_map<ObjectGuid, OpenedQueue> openedItems;

    void NoteOpened(ObjectGuid master, std::string const& botName, std::string const& item)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(lock);
        OpenedQueue& queue = openedItems[master];
        if (queue.bots.empty())
            queue.firstMs = now;
        queue.lastMs = now;
        auto it = std::find_if(queue.bots.begin(), queue.bots.end(), [&botName](auto const& entry) { return entry.first == botName; });
        if (it == queue.bots.end())
            queue.bots.push_back({ botName, { item } });
        else if (std::find(it->second.begin(), it->second.end(), item) == it->second.end())
            it->second.push_back(item);
    }

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Channel.Enable", false);
        s.name = sConfigMgr->GetOption<std::string>("TofuBotsAdjustments.Channel.Name", "Playerbots");
        s.whisperReplies = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Channel.WhisperReplies", true);
        if (s.name.empty())
            s.name = "Playerbots";
        settings = s;
    }

    std::string Lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    // True when the master is in the channel; otherwise asks the world thread to put him in it (unless he left it himself).
    bool ReadyFor(Player* master)
    {
        if (!settings.enable || !master || !master->GetSession())
            return false;
        uint32 const account = master->GetSession()->GetAccountId();
        std::lock_guard<std::mutex> guard(lock);
        auto it = members.find(account);
        Member const state = it == members.end() ? Member::Unknown : it->second;
        if (state == Member::Joined)
            return true;
        if (state == Member::Unknown)
            pending.insert(master->GetGUID());
        return false;
    }

    void SendChannel(Player* master, ObjectGuid sender, std::string const& senderName, std::string const& text)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_CHANNEL, LANG_UNIVERSAL, sender, ObjectGuid::Empty, text, CHAT_TAG_NONE, senderName, "", 0, false, settings.name);
        master->SendDirectMessage(&data);
    }

    void SendWhisper(Player* bot, Player* master, std::string const& text)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_UNIVERSAL, bot, nullptr, text);
        master->SendDirectMessage(&data);
    }

    // The bot is the master's own bot (not a random bot or selfbot) and the master plays through a client.
    bool IsOwnBotOf(Player* bot, Player* master)
    {
        if (!bot || !master || bot == master || !TofuBots::IsClientPlayer(master) || !TofuBots::IsOwnBot(bot))
            return false;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        return botAI && botAI->GetMaster() == master;
    }

    Channel* ChannelFor(Player* player)
    {
        ChannelMgr* mgr = ChannelMgr::forTeam(player->GetTeamId());
        return mgr ? mgr->GetJoinChannel(settings.name, 0) : nullptr;
    }

    bool TellHandler(Player* bot, Player* master, std::string const& text, bool answeringWhisper)
    {
        if (!IsOwnBotOf(bot, master))
            return false;
        // Answers to a whisper command stay whispers (TofuBot reads them); with the channel off, as stock.
        if (answeringWhisper && (!settings.enable || settings.whisperReplies))
            return false;
        // TofuBot reads the stock reward choice ("Select Reward") from whispers: never held or folded.
        if (text.find("Select Reward") != std::string::npos)
        {
            if (!settings.enable || !ReadyFor(master))
                return false;
            SendChannel(master, bot->GetGUID(), bot->GetName(), text);
            return true;
        }
        if (TofuBotReport::Covers(master->GetGUID(), text))
        {
            LOG_INFO("module", "TofuBotsAdjustments: report: {} to {} (in the summary): {}", bot->GetName(), master->GetName(), text);
            return true;
        }
        if (text.compare(0, OPENED_PREFIX.size(), OPENED_PREFIX) == 0)
        {
            NoteOpened(master->GetGUID(), bot->GetName(), text.substr(OPENED_PREFIX.size()));
            return true;
        }
        FoldLine line;
        line.bot = bot->GetGUID();
        line.botName = bot->GetName();
        line.text = text;
        if (!TofuBotReport::Structure(bot, text, line.result, line.detail))
        {
            line.result = text;
            // A plain line folds on its text without the closing period ("Staying.": "Staying: a, b.").
            while (!line.result.empty() && (line.result.back() == '.' || line.result.back() == ' '))
                line.result.pop_back();
        }
        std::lock_guard<std::mutex> guard(lock);
        FoldQueue& queue = folds[master->GetGUID()];
        queue.lastMs = getMSTime();
        queue.lines.push_back(std::move(line));
        return true;
    }

    // Own bots of the master in his group (for "all <n> bots"). World thread.
    std::size_t OwnBotCount(Player* master)
    {
        std::size_t count = 0;
        if (Group* group = master->GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->GetSource())
                    if (IsOwnBotOf(member, master))
                        ++count;
        return count;
    }

    // World thread: asks for the channel for every client player who has an own bot in his group and whose state is not known yet, so he is in it before his bots report. Joined and Left players are skipped (/leave holds until the next login).
    void QueueMasters()
    {
        if (!settings.enable)
            return;
        for (auto const& [account, session] : sWorldSessionMgr->GetAllSessions())
        {
            Player* player = session ? session->GetPlayer() : nullptr;
            if (!player || !player->IsInWorld() || !player->GetGroup())
                continue;
            {
                std::lock_guard<std::mutex> guard(lock);
                auto it = members.find(account);
                if (it != members.end() && it->second != Member::Unknown)
                    continue;
            }
            if (TofuBots::IsClientPlayer(player) && OwnBotCount(player))
                ReadyFor(player);
        }
    }

    // World thread: posts each master's one line about the containers his bots opened, once they have been quiet for OPENED_QUIET_MS.
    void FlushOpened()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, OpenedQueue>> ready;
        {
            std::lock_guard<std::mutex> guard(lock);
            for (auto it = openedItems.begin(); it != openedItems.end();)
            {
                if (getMSTimeDiff(it->second.lastMs, now) < OPENED_QUIET_MS && getMSTimeDiff(it->second.firstMs, now) < OPENED_MAX_MS)
                {
                    ++it;
                    continue;
                }
                ready.emplace_back(it->first, std::move(it->second));
                it = openedItems.erase(it);
            }
        }
        for (auto const& [masterGuid, queue] : ready)
        {
            Player* master = ObjectAccessor::FindPlayer(masterGuid);
            if (!master || !master->IsInWorld())
                continue;
            std::string const& first = queue.bots.front().second.front();
            bool const oneKind = std::all_of(queue.bots.begin(), queue.bots.end(), [&first](auto const& entry) { return entry.second.size() == 1 && entry.second.front() == first; });
            std::vector<std::pair<std::string, std::string>> names;
            for (auto const& [botName, items] : queue.bots)
            {
                std::string detail;
                if (!oneKind)
                    for (std::string const& item : items)
                        detail += (detail.empty() ? "" : ", ") + item;
                names.push_back({ botName, detail });
            }
            for (std::string const& text : TofuBotReport::ResultLines(oneKind ? "Opened " + first : "Opened items", names, OwnBotCount(master)))
                TofuBots::Channel::MasterLine(master, text);
        }
    }

    // World thread: sends the masters' folded lines once their bots have been quiet for FOLD_MS.
    void FlushFolds()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, std::vector<FoldLine>>> ready;
        {
            std::lock_guard<std::mutex> guard(lock);
            for (auto it = folds.begin(); it != folds.end();)
            {
                if (getMSTimeDiff(it->second.lastMs, now) < FOLD_MS)
                {
                    ++it;
                    continue;
                }
                ready.emplace_back(it->first, std::move(it->second.lines));
                it = folds.erase(it);
            }
        }
        for (auto& [masterGuid, lines] : ready)
        {
            Player* master = ObjectAccessor::FindPlayer(masterGuid);
            if (!master || !master->IsInWorld())
                continue;
            // Group by result, in the order each result was first said.
            std::vector<std::pair<std::string, std::vector<FoldLine const*>>> groups;
            for (FoldLine const& line : lines)
            {
                auto it = std::find_if(groups.begin(), groups.end(), [&line](auto const& g) { return g.first == line.result; });
                if (it == groups.end())
                    groups.push_back({ line.result, { &line } });
                else if (std::none_of(it->second.begin(), it->second.end(), [&line](FoldLine const* seen) { return seen->bot == line.bot && seen->detail == line.detail; }))
                    it->second.push_back(&line);
            }
            std::size_t const own = OwnBotCount(master);
            for (auto const& [result, said] : groups)
            {
                if (said.size() == 1)
                {
                    if (Player* bot = ObjectAccessor::FindPlayer(said.front()->bot))
                        TofuBots::Channel::BotLine(bot, master, said.front()->text);
                    else
                        TofuBots::Channel::MasterLine(master, said.front()->botName + ": " + said.front()->text);
                    continue;
                }
                std::vector<std::pair<std::string, std::string>> names;
                for (FoldLine const* line : said)
                    names.push_back({ line->botName, line->detail });
                for (std::string const& text : TofuBotReport::ResultLines(result, names, own))
                    TofuBots::Channel::MasterLine(master, text);
            }
        }
    }

    bool NoticeHandler(Player* master, std::string const& text)
    {
        if (!master || !TofuBots::IsClientPlayer(master))
            return false;
        // Stock grouped errors read "<names>|cfff00000: <text>": one about an open event is in its summary.
        std::string::size_type const mark = text.find("|cfff00000: ");
        if (mark != std::string::npos && TofuBotReport::Covers(master->GetGUID(), text.substr(mark + 12)))
        {
            LOG_INFO("module", "TofuBotsAdjustments: report: to {} (in the summary): {}", master->GetName(), text);
            return true;
        }
        if (!settings.enable || !ReadyFor(master))
            return false;
        SendChannel(master, master->GetGUID(), master->GetName(), text);
        return true;
    }
}

namespace TofuBots::Channel
{
    bool Enabled()
    {
        return settings.enable;
    }

    void BotLine(Player* bot, Player* master, std::string const& text)
    {
        if (!bot || !master || text.empty())
            return;
        if (ReadyFor(master))
            SendChannel(master, bot->GetGUID(), bot->GetName(), text);
        else
            SendWhisper(bot, master, text);
    }

    void MasterLine(Player* master, std::string const& text)
    {
        if (!master || text.empty())
            return;
        if (ReadyFor(master))
            SendChannel(master, master->GetGUID(), master->GetName(), text);
        else
            ChatHandler(master->GetSession()).SendSysMessage(text);
    }

    std::vector<std::string> ListLines(std::string const& prefix, std::vector<std::string> const& items)
    {
        std::vector<std::string> lines;
        std::string line = prefix;
        bool empty = true;
        for (std::string const& item : items)
        {
            std::string const piece = (empty ? " " : ", ") + item;
            if (!empty && line.size() + piece.size() > MAX_LINE)
            {
                lines.push_back(line);
                line = prefix + " " + item;
                continue;
            }
            line += piece;
            empty = false;
        }
        if (!empty || items.empty())
            lines.push_back(line);
        return lines;
    }
}

class TofuBotChannel_WorldScript : public WorldScript
{
public:
    TofuBotChannel_WorldScript() : WorldScript("TofuBotChannel_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnStartup() override
    {
        // Always set: each handler checks Channel.Enable, so .reload config turns the channel on and off.
        TofuBotChannel::SetTellHandler(TellHandler);
        TofuBotChannel::SetNoticeHandler(NoticeHandler);
        LOG_INFO("module", "TofuBotsAdjustments: Playerbots channel {} (channel '{}', whisper replies {}); bot reports by result (lines about an open event in its summary, others folded after {} ms).", settings.enable ? "enabled" : "disabled", settings.name, settings.whisperReplies ? 1 : 0, FOLD_MS);
    }

    // World thread: puts waiting masters in the channel, and sends folded bot lines.
    void OnUpdate(uint32 diff) override
    {
        foldTimer += diff;
        if (foldTimer >= FOLD_CHECK_MS)
        {
            foldTimer = 0;
            FlushFolds();
            FlushOpened();
        }
        joinTimer += diff;
        if (joinTimer < JOIN_CHECK_MS)
            return;
        joinTimer = 0;
        QueueMasters();
        JoinPending();
    }

private:
    static void JoinPending()
    {
        std::vector<ObjectGuid> waiting;
        uint32 const now = getMSTime();
        {
            std::lock_guard<std::mutex> guard(lock);
            waiting.assign(pending.begin(), pending.end());
            pending.clear();
        }
        if (!settings.enable)
            return;
        for (ObjectGuid guid : waiting)
        {
            Player* player = ObjectAccessor::FindPlayer(guid);
            if (!player || !player->IsInWorld() || !player->GetSession())
                continue;
            uint32 const account = player->GetSession()->GetAccountId();
            {
                std::lock_guard<std::mutex> guard(lock);
                auto state = members.find(account);
                if (state != members.end() && state->second != Member::Unknown)
                    continue;
                auto login = loginMs.find(account);
                if (login != loginMs.end() && getMSTimeDiff(login->second, now) < LOGIN_GRACE_MS)
                {
                    pending.insert(guid); // ask again next second
                    continue;
                }
            }
            ChannelMgr* mgr = ChannelMgr::forTeam(player->GetTeamId());
            ::Channel* channel = mgr ? mgr->GetJoinChannel(settings.name, 0) : nullptr;
            if (!channel)
                continue;
            channel->JoinChannel(player, "");
            std::lock_guard<std::mutex> guard(lock);
            members[account] = Member::Joined;
        }
    }

    uint32 joinTimer = 0;
    uint32 foldTimer = 0;
};

// Network threads: the client's own /join and /leave of the channel (and its rejoin at login).
class TofuBotChannel_ServerScript : public ServerScript
{
public:
    TofuBotChannel_ServerScript() : ServerScript("TofuBotChannel_ServerScript", { SERVERHOOK_CAN_PACKET_RECEIVE }) {}

    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        uint16 const opcode = packet.GetOpcode();
        if (session && opcode == CMSG_PUSHQUESTTOPARTY)
        {
            // The master shares a quest: the quest tally reports which of his bots took it (report standard).
            uint32 questId = 0;
            try
            {
                WorldPacket copy(packet);
                copy.rpos(0);
                copy >> questId;
            }
            catch (ByteBufferException const&)
            {
                return true;
            }
            if (Player* player = session->GetPlayer())
                TofuBots::QuestTally::RequestShare(player->GetGUID(), questId);
            return true;
        }
        if (!session || (opcode != CMSG_JOIN_CHANNEL && opcode != CMSG_LEAVE_CHANNEL))
            return true;
        std::string name;
        try
        {
            WorldPacket copy(packet);
            copy.rpos(0);
            if (opcode == CMSG_JOIN_CHANNEL)
            {
                uint32 channelId = 0;
                uint8 unknown1 = 0, unknown2 = 0;
                copy >> channelId >> unknown1 >> unknown2 >> name;
                if (channelId)
                    return true;
            }
            else
            {
                uint32 unknown = 0;
                copy >> unknown >> name;
            }
        }
        catch (ByteBufferException const&)
        {
            return true;
        }
        if (Lower(name) != Lower(settings.name))
            return true;
        std::lock_guard<std::mutex> guard(lock);
        members[session->GetAccountId()] = opcode == CMSG_JOIN_CHANNEL ? Member::Joined : Member::Left;
        return true;
    }
};

class TofuBotChannel_PlayerScript : public PlayerScript
{
public:
    TofuBotChannel_PlayerScript() : PlayerScript("TofuBotChannel_PlayerScript", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT }) {}

    // A client's channel state starts over at each login (its rejoin packets come right after).
    void OnPlayerLogin(Player* player) override
    {
        if (!TofuBots::IsClientPlayer(player))
            return;
        uint32 const account = player->GetSession()->GetAccountId();
        std::lock_guard<std::mutex> guard(lock);
        members.erase(account);
        loginMs[account] = getMSTime();
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player || !player->GetSession())
            return;
        uint32 const account = player->GetSession()->GetAccountId();
        std::lock_guard<std::mutex> guard(lock);
        if (TofuBots::IsClientPlayer(player))
        {
            members.erase(account);
            loginMs.erase(account);
        }
        pending.erase(player->GetGUID());
    }
};

void AddSC_tofubots_channel()
{
    new TofuBotChannel_WorldScript();
    new TofuBotChannel_ServerScript();
    new TofuBotChannel_PlayerScript();
}
