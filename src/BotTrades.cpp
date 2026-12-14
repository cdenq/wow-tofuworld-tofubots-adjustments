/*
 * mod-tofubots-adjustments, stuck trades (Tofu Worldview): a trade that the core leaves half open blocks every later trade of both characters, with players and bots alike.
 *
 * Why (core 03fe795, Handlers/TradeHandler.cpp): HandleInitiateTradeOpcode returns without any answer when the initiator still holds trade data (GetTradeData), so his client keeps waiting for an answer and says "You are already trading" at every later try. The trade data is created on both sides as soon as the request passes its checks, and the window opens only when the other side answers with CMSG_BEGIN_TRADE (a game client does so at once; a bot through playerbots' trade status action). When that answer never comes, nothing closes the trade until a logout or a flight path. HandleAcceptTradeOpcode also sends TRADE_STATUS_TRADE_CANCELED for an item that cannot be traded without deleting the trade data, so the client closes its window while the server keeps the trade.
 *
 * - Stale trade on a new request: ServerScript::CanPacketReceive for CMSG_INITIATE_TRADE runs in WorldSession::Update just before the handler, on the world thread (the opcode is PROCESS_THREADUNSAFE). When the sender still holds trade data, it is cancelled (Player::TradeCancel(true): "Trade canceled" to both clients, trade data of both deleted), then the stock handler starts the new trade.
 * - Unanswered request: CanPacketSend (any thread) notes each TRADE_STATUS_BEGIN_TRADE sent to the target (with the initiator from the packet) and forgets it on TRADE_STATUS_OPEN_WINDOW or any status that ends a trade. The world thread cancels a request still unanswered after OpenTimeoutSeconds, if the initiator still holds that same trade.
 * - Cancel the client saw but the server kept: a TRADE_STATUS_TRADE_CANCELED sent to a player is noted; at the next check (up to 1 s later), if he still holds trade data, it is cancelled. Player::TradeCancel sends that status itself before it deletes the trade data, so a normal cancel has nothing left by then; a new trade of the player in between (BEGIN_TRADE or OPEN_WINDOW for him) drops the note.
 *
 * Every cancel runs on the world thread (WorldScript::OnUpdate, before the maps update, or the THREADUNSAFE packet handler stage), the same thread as every stock trade handler.
 */

#include "Config.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Timer.h"
#include "TradeData.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr uint32 CHECK_INTERVAL_MS = 1000;

    struct Settings
    {
        bool enable = false;
        uint32 openTimeoutMs = 10000;
        bool log = false;
    };

    Settings settings;

    struct PendingRequest
    {
        ObjectGuid initiator;
        uint32 sentMs = 0;
    };

    std::mutex lock;
    std::unordered_map<ObjectGuid, PendingRequest> pending; // target -> request sent to it, not yet answered
    std::unordered_set<ObjectGuid> cancelSeen;              // players sent TRADE_STATUS_TRADE_CANCELED since the last check

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Trades.Enable", false);
        uint32 seconds = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Trades.OpenTimeoutSeconds", 10);
        if (seconds < 3)
            seconds = 3;
        if (seconds > 300)
            seconds = 300;
        s.openTimeoutMs = seconds * IN_MILLISECONDS;
        s.log = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Trades.Log", false);
        settings = s;
    }

    void Forget(ObjectGuid player)
    {
        pending.erase(player);
        for (auto it = pending.begin(); it != pending.end();)
        {
            if (it->second.initiator == player)
                it = pending.erase(it);
            else
                ++it;
        }
    }

    // World thread only.
    void CancelTrade(Player* player, char const* why)
    {
        TradeData* trade = player->GetTradeData();
        if (!trade)
            return;
        Player* trader = trade->GetTrader();
        if (settings.log)
            LOG_INFO("module", "TofuBotsAdjustments: cancelled the trade of {} with {} ({}).", player->GetName(), trader ? trader->GetName() : "nobody", why);
        player->TradeCancel(true);
    }

    void CheckTrades()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, ObjectGuid>> expired; // target, initiator
        std::vector<ObjectGuid> cancelled;
        {
            std::lock_guard<std::mutex> guard(lock);
            for (auto it = pending.begin(); it != pending.end();)
            {
                if (getMSTimeDiff(it->second.sentMs, now) >= settings.openTimeoutMs)
                {
                    expired.emplace_back(it->first, it->second.initiator);
                    it = pending.erase(it);
                }
                else
                    ++it;
            }
            cancelled.assign(cancelSeen.begin(), cancelSeen.end());
            cancelSeen.clear();
        }

        for (auto const& [targetGuid, initiatorGuid] : expired)
        {
            Player* initiator = ObjectAccessor::FindConnectedPlayer(initiatorGuid);
            if (!initiator || !initiator->GetTradeData())
                continue;
            Player* trader = initiator->GetTradeData()->GetTrader();
            if (!trader || trader->GetGUID() != targetGuid)
                continue; // a different trade by now
            CancelTrade(initiator, "the trade window never opened");
        }

        for (ObjectGuid guid : cancelled)
            if (Player* player = ObjectAccessor::FindConnectedPlayer(guid))
                CancelTrade(player, "the client was told the trade was cancelled, the server still held it");
    }
}

class TofuBotTrades_ServerScript : public ServerScript
{
public:
    TofuBotTrades_ServerScript() : ServerScript("TofuBotTrades_ServerScript", { SERVERHOOK_CAN_PACKET_RECEIVE, SERVERHOOK_CAN_PACKET_SEND }) {}

    // WorldSession::Update, just before the handler; CMSG_INITIATE_TRADE is PROCESS_THREADUNSAFE, so this is the world thread.
    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != CMSG_INITIATE_TRADE || !settings.enable || !session)
            return true;
        Player* player = session->GetPlayer();
        if (!player || !player->IsInWorld() || !player->GetTradeData())
            return true;
        CancelTrade(player, "a new trade request while the old trade was still open");
        {
            std::lock_guard<std::mutex> guard(lock);
            Forget(player->GetGUID());
        }
        return true;
    }

    // Any thread: only notes trade states.
    bool CanPacketSend(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != SMSG_TRADE_STATUS || !settings.enable || !session || packet.size() < sizeof(uint32))
            return true;
        Player* player = session->GetPlayer();
        if (!player)
            return true;

        uint32 const status = packet.read<uint32>(0);
        ObjectGuid const guid = player->GetGUID();
        std::lock_guard<std::mutex> guard(lock);
        switch (status)
        {
            case TRADE_STATUS_BEGIN_TRADE:
                if (packet.size() >= sizeof(uint32) + sizeof(uint64))
                {
                    PendingRequest request;
                    request.initiator = ObjectGuid(packet.read<uint64>(sizeof(uint32)));
                    request.sentMs = getMSTime();
                    pending[guid] = request;
                    // A new trade of either side: what they hold now is not the cancelled one.
                    cancelSeen.erase(guid);
                    cancelSeen.erase(request.initiator);
                }
                break;
            case TRADE_STATUS_TRADE_CANCELED:
                cancelSeen.insert(guid);
                Forget(guid);
                break;
            case TRADE_STATUS_OPEN_WINDOW:
                cancelSeen.erase(guid);
                Forget(guid);
                break;
            case TRADE_STATUS_BUSY:
            case TRADE_STATUS_TRADE_COMPLETE:
            case TRADE_STATUS_IGNORE_YOU:
            case TRADE_STATUS_YOU_LOGOUT:
            case TRADE_STATUS_TARGET_LOGOUT:
                Forget(guid);
                break;
            default:
                break;
        }
        return true;
    }
};

class TofuBotTrades_WorldScript : public WorldScript
{
public:
    TofuBotTrades_WorldScript() : WorldScript("TofuBotTrades_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnStartup() override
    {
        LOG_INFO("module", "TofuBotsAdjustments: stuck trade fix {} (unanswered trade requests cancelled after {} s, log {}).", settings.enable ? "enabled" : "disabled", settings.openTimeoutMs / IN_MILLISECONDS, settings.log ? 1 : 0);
    }

    // World thread, before the maps update: the cancels.
    void OnUpdate(uint32 diff) override
    {
        timer += diff;
        if (timer < CHECK_INTERVAL_MS)
            return;
        timer = 0;
        if (!settings.enable)
        {
            std::lock_guard<std::mutex> guard(lock);
            pending.clear();
            cancelSeen.clear();
            return;
        }
        CheckTrades();
    }

private:
    uint32 timer = 0;
};

class TofuBotTrades_PlayerScript : public PlayerScript
{
public:
    TofuBotTrades_PlayerScript() : PlayerScript("TofuBotTrades_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        std::lock_guard<std::mutex> guard(lock);
        Forget(player->GetGUID());
        cancelSeen.erase(player->GetGUID());
    }
};

void AddSC_tofubots_trades()
{
    new TofuBotTrades_ServerScript();
    new TofuBotTrades_WorldScript();
    new TofuBotTrades_PlayerScript();
}
