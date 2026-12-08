/*
 * mod-tofubots-adjustments, Playerbots channel (Tofu Worldview): a player's own bots report to him in a chat channel ("Playerbots" by default) instead of whispering, so their bookkeeping stays out of his whispers and general chat.
 *
 * - The playerbots fork offers every message a bot would whisper to its master (PlayerbotAI::TellMasterNoFacing) and its grouped error lines (PlayerbotMgr::CheckTellErrors) to TofuBotChannel's handlers, which this file sets. A message from one of a real player's own bots (altbot, class bot, or autonomous alt grouped with him) goes to the channel; with Channel.WhisperReplies = 1 a bot answering a whisper command of the last 2 seconds still whispers, because Unbot reads those answers ("co ?", "vcast ?", "qitem ?").
 * - Channel lines are sent to the master alone (CHAT_MSG_CHANNEL with the channel's name, from the bot), not broadcast, so another player in the channel sees only his own bots.
 * - The master is put in the channel on the world thread the first time one of his bots has something to say (as /join does), at least 5 s after he logs in, so the client's own rejoin of the channels it remembers comes first. The core has no hook for joining or leaving a channel and its member check is private, so his client's CMSG_JOIN_CHANNEL and CMSG_LEAVE_CHANNEL packets for this channel are watched (ServerScript::CanPacketReceive, by account). Until he is in it, and after he leaves it with /leave (respected until his next login), the bots whisper as before.
 * - Summary lines that no bot says (the quest tally, BotQuestTally.cpp) are sent with the master as the sender.
 */

#include "BotChannel.h"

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

#include "PlayerbotAI.h"
#include "Playerbots.h"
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
        if (!settings.enable || !IsOwnBotOf(bot, master))
            return false;
        if (answeringWhisper && settings.whisperReplies)
            return false;
        if (!ReadyFor(master))
            return false;
        SendChannel(master, bot->GetGUID(), bot->GetName(), text);
        return true;
    }

    bool NoticeHandler(Player* master, std::string const& text)
    {
        if (!settings.enable || !TofuBots::IsClientPlayer(master) || !ReadyFor(master))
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
        LOG_INFO("module", "TofuBotsAdjustments: Playerbots channel {} (channel '{}', whisper replies {}).", settings.enable ? "enabled" : "disabled", settings.name, settings.whisperReplies ? 1 : 0);
    }

    // World thread: puts waiting masters in the channel.
    void OnUpdate(uint32 diff) override
    {
        joinTimer += diff;
        if (joinTimer < JOIN_CHECK_MS)
            return;
        joinTimer = 0;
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
};

// Network threads: the client's own /join and /leave of the channel (and its rejoin at login).
class TofuBotChannel_ServerScript : public ServerScript
{
public:
    TofuBotChannel_ServerScript() : ServerScript("TofuBotChannel_ServerScript", { SERVERHOOK_CAN_PACKET_RECEIVE }) {}

    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        uint16 const opcode = packet.GetOpcode();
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
