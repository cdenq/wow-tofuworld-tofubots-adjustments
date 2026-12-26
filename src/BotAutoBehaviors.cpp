/*
 * mod-tofubots-adjustments (Tofu Worldview): the automatic behaviors a player can turn off per bot (Chris, 2026-12-23): guild bank deposit, sell and restock, hearthstone sync, class spells, talent points, better gear, Rest Up, riding, looting, and loot rolls. Off stops only what happens by itself; the bot's commands still do it. No conf keys.
 *
 * Most are on or off, on by default but for riding. Two are a choice of several (Chris, 2026-12-24): Equip Better Items (off, soulbound, traded, anything; soulbound by default) and Roll for Loot (upgrades, greedy, unneeding; upgrades by default). Only what differs from the default is stored, per bot (BotToggles.h): "auto off <key>", "auto on <key>" for one that starts off, and "auto pick <key>" with the option's word. Equip's Off is "auto off equip".
 *
 * Gear handed over in a trade: when a player accepts a trade with one of his bots, the items on his side are noted by GUID, in memory; the note means something only once the item is in the bot's bags.
 *
 * The features ask TofuAutonomousAlt::IsAutoBehaviorOn (playerbots fork), whose check is set here: mod-autonomous-altbots for the guild bank, vendor, class trainer, and gear on receipt, the fork for level-up spells, talents, and gear, and BotHearthstone.cpp.
 *
 * TofuBot's window talks to it like the invite windows (BotInvite.cpp): ".tofuauto state [name]" and ".tofuauto set <key> <on, off, or an option's word> [name]" on the core's addon command channel, for the named bot of the player's group or, without a name, all of his bots there. The answer to both is the state, as hidden addon whispers with the prefix TofuAuto: "B<name or empty>", "R<bot>^<one digit per behavior in the order of BEHAVIORS: 1 on and 0 off, or the option's place in its list>" entries joined with '~', and "E". A change is reported to him by the report standard.
 */

#include "BotAutoBehaviors.h"

#include "Chat.h"
#include "CommandScript.h"
#include "Group.h"
#include "Item.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "TradeData.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "BotChannel.h"
#include "BotToggles.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"
#include "TofuGearRules.h"
#include "TofuReception.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    using TofuAutonomousAlt::AutoBehavior;

    char const* const ADDON_PREFIX = "TofuAuto";
    constexpr std::size_t ADDON_MAX = 240;

    struct Entry
    {
        std::optional<AutoBehavior> behavior; // empty: only this module asks for it
        char const* key;
        char const* title; // as in TofuBot's window
        bool startsOn = true;
        std::vector<char const*> options = {}; // a choice instead of on and off: the words, in the order of their digits
        std::size_t start = 0;                 // and the option it starts on
    };

    // The order of the digits TofuBot reads (AutoBehaviors.lua): AutoBehavior's first, then this module's own.
    Entry const BEHAVIORS[] = {
        { AutoBehavior::GuildBank, "bank", "Deposit to Guild Bank" },
        { AutoBehavior::Vendor, "vendor", "Sell and Restock" },
        { AutoBehavior::Hearthstone, "hearth", "Sync Hearthstone" },
        { AutoBehavior::Spells, "spells", "Learn Class Spells" },
        { AutoBehavior::Talents, "talents", "Spend Talent Points" },
        { AutoBehavior::Equip, "equip", "Equip Better Items", true, { "off", "soulbound", "traded", "anything" }, 1 },
        { std::nullopt, "rest", "Rest Up" },
        { std::nullopt, "riding", "Train Riding", false },
        { std::nullopt, "loot", "Loot Nearby" },
        { std::nullopt, "roll", "Roll for Loot", true, { "upgrades", "greedy", "unneeding" }, 0 },
    };
    static_assert(std::size(BEHAVIORS) == static_cast<std::size_t>(AutoBehavior::Count) + 4);

    Entry const& Named(std::string_view key)
    {
        for (Entry const& entry : BEHAVIORS)
            if (key == entry.key)
                return entry;
        return BEHAVIORS[0]; // not reached: every caller names one of them
    }

    std::string OffToggle(Entry const& entry) { return std::string("auto off ") + entry.key; }
    std::string OnToggle(Entry const& entry) { return std::string("auto on ") + entry.key; }
    std::string PickToggle(Entry const& entry) { return std::string("auto pick ") + entry.key; }

    // 0 or 1, or the option's place in the list.
    std::size_t ValueOf(Player* bot, Entry const& entry)
    {
        if (!bot)
            return entry.options.empty() ? 1 : entry.start;
        uint32 const guid = bot->GetGUID().GetCounter();
        if (entry.options.empty())
            return entry.startsOn ? !TofuBots::Toggles::IsOn(guid, OffToggle(entry)) : TofuBots::Toggles::IsOn(guid, OnToggle(entry));
        auto place = [&entry](std::string_view word) -> std::optional<std::size_t>
        {
            for (std::size_t i = 0; i < entry.options.size(); ++i)
                if (word == entry.options[i])
                    return i;
            return std::nullopt;
        };
        if (std::optional<std::size_t> const off = place("off"); off && TofuBots::Toggles::IsOn(guid, OffToggle(entry)))
            return *off;
        return place(TofuBots::Toggles::GetValue(guid, PickToggle(entry))).value_or(entry.start);
    }

    bool EntryOn(Player* bot, Entry const& entry) { return ValueOf(bot, entry) != 0; }

    // False for a word this behavior does not have.
    bool Set(Player* bot, Entry const& entry, std::string const& word)
    {
        uint32 const guid = bot->GetGUID().GetCounter();
        if (entry.options.empty())
        {
            if (word != "on" && word != "off")
                return false;
            if (entry.startsOn)
                TofuBots::Toggles::Set(guid, OffToggle(entry), word == "off");
            else
                TofuBots::Toggles::Set(guid, OnToggle(entry), word == "on");
            return true;
        }
        auto const it = std::find_if(entry.options.begin(), entry.options.end(), [&word](char const* option) { return word == option; });
        if (it == entry.options.end())
            return false;
        TofuBots::Toggles::Set(guid, OffToggle(entry), word == "off");
        if (word == "off")
            return true;
        if (static_cast<std::size_t>(it - entry.options.begin()) == entry.start)
            TofuBots::Toggles::Set(guid, PickToggle(entry), false);
        else
            TofuBots::Toggles::SetValue(guid, PickToggle(entry), word);
        return true;
    }

    // ---------------------------------------------------------------- the gear rules playerbots asks for (TofuGearRules.h)

    constexpr std::size_t TRADED_MAX = 200; // per bot; more than its bags hold

    std::mutex tradedLock;
    std::unordered_map<ObjectGuid, std::unordered_map<ObjectGuid, uint32>> traded; // by bot: items handed to it, with their entries

    // Not the player's own bots: stock rules.
    TofuGearRules::Wear WearOf(Player* bot)
    {
        if (!TofuBots::IsOwnBot(bot))
            return TofuGearRules::Wear::Anything;
        switch (ValueOf(bot, Named("equip")))
        {
            case 2: return TofuGearRules::Wear::Traded;
            case 3: return TofuGearRules::Wear::Anything;
            default: return TofuGearRules::Wear::Soulbound; // Off is asked before (IsAutoBehaviorOn)
        }
    }

    TofuGearRules::Roll RollOf(Player* bot)
    {
        if (!TofuBots::IsOwnBot(bot))
            return TofuGearRules::Roll::Stock;
        switch (ValueOf(bot, Named("roll")))
        {
            case 1: return TofuGearRules::Roll::Greedy;
            case 2: return TofuGearRules::Roll::Unneeding;
            default: return TofuGearRules::Roll::Upgrades;
        }
    }

    bool WasTraded(Player* bot, Item const* item)
    {
        std::lock_guard<std::mutex> guard(tradedLock);
        auto it = traded.find(bot->GetGUID());
        if (it == traded.end())
            return false;
        if (it->second.count(item->GetGUID()))
            return true;
        // Playerbots' gear check asks with a test item made from the template, which is in no bag.
        return !bot->GetItemByGuid(item->GetGUID()) && std::any_of(it->second.begin(), it->second.end(), [item](auto const& entry) { return entry.second == item->GetEntry(); });
    }

    void NoteTrade(Player* giver)
    {
        TradeData* mine = giver->GetTradeData();
        Player* bot = giver->GetTrader();
        if (!mine || !bot || !TofuBots::IsOwnBot(bot))
            return;
        std::lock_guard<std::mutex> guard(tradedLock);
        std::unordered_map<ObjectGuid, uint32>& items = traded[bot->GetGUID()];
        if (items.size() > TRADED_MAX)
            items.clear();
        for (uint8 slot = 0; slot < TRADE_SLOT_TRADED_COUNT; ++slot)
            if (Item* item = mine->GetItem(static_cast<TradeSlots>(slot)))
                items[item->GetGUID()] = item->GetEntry();
    }

    void SendAddon(Player* player, std::string const& body)
    {
        if (!player->GetSession() || player->GetSession()->IsSocketClosed())
            return;
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, player, player, std::string(ADDON_PREFIX) + "\t" + body);
        player->GetSession()->SendPacket(&data);
    }

    // The named bot, or all of them without a name. Empty when the name is none of the player's bots.
    std::vector<Player*> Chosen(Player* main, std::string const& name)
    {
        std::vector<Player*> bots = TofuBots::AutoBehaviors::OwnBots(main);
        if (!name.empty())
            std::erase_if(bots, [&name](Player* bot) { return bot->GetName() != name; });
        std::sort(bots.begin(), bots.end(), [](Player* a, Player* b) { return a->GetName() < b->GetName(); });
        return bots;
    }

    void SendState(Player* main, std::string const& name)
    {
        SendAddon(main, "B" + name);
        std::string body;
        for (Player* bot : Chosen(main, name))
        {
            std::string entry = bot->GetName() + "^";
            for (Entry const& behavior : BEHAVIORS)
                entry += std::to_string(ValueOf(bot, behavior));
            if (!body.empty() && body.size() + entry.size() + 1 > ADDON_MAX)
            {
                SendAddon(main, body);
                body.clear();
            }
            body += (body.empty() ? "R" : "~") + entry;
        }
        if (!body.empty())
            SendAddon(main, body);
        SendAddon(main, "E");
    }

    // The player who may ask: one with a game client. A name is put in the case the server keeps.
    Player* Asker(ChatHandler* handler, std::string& name)
    {
        Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!TofuBots::IsClientPlayer(player) || (!name.empty() && !normalizePlayerName(name)))
            return nullptr;
        return player;
    }
}

namespace TofuBots::AutoBehaviors
{
    bool IsOn(Player* bot, AutoBehavior behavior)
    {
        for (Entry const& entry : BEHAVIORS)
            if (entry.behavior == behavior)
                return EntryOn(bot, entry);
        return true;
    }

    bool RestsByItself(Player* bot) { return EntryOn(bot, Named("rest")); }
    bool LootsByItself(Player* bot) { return EntryOn(bot, Named("loot")); }
    bool TrainsRidingByItself(Player* bot) { return EntryOn(bot, Named("riding")); }

    std::vector<Player*> OwnBots(Player* main)
    {
        std::vector<Player*> bots;
        Group* group = main ? main->GetGroup() : nullptr;
        if (!group)
            return bots;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* bot = ref->GetSource();
            if (!bot || bot == main || !bot->IsInWorld() || !TofuBots::IsOwnBot(bot))
                continue;
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            if (botAI && botAI->GetMaster() == main)
                bots.push_back(bot);
        }
        return bots;
    }
}

class TofuBotAutoBehaviors_CommandScript : public CommandScript
{
public:
    TofuBotAutoBehaviors_CommandScript() : CommandScript("TofuBotAutoBehaviors_CommandScript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable autoTable =
        {
            { "state", HandleState, SEC_PLAYER, Console::No },
            { "set", HandleSet, SEC_PLAYER, Console::No },
        };
        static ChatCommandTable commandTable =
        {
            { "tofuauto", autoTable },
        };
        return commandTable;
    }

    static bool HandleState(ChatHandler* handler, Optional<std::string> name)
    {
        std::string who = name.value_or("");
        if (Player* player = Asker(handler, who))
            SendState(player, who);
        return true;
    }

    static bool HandleSet(ChatHandler* handler, std::string key, std::string value, Optional<std::string> name)
    {
        std::string who = name.value_or("");
        Player* player = Asker(handler, who);
        if (!player)
            return true;
        for (Entry const& entry : BEHAVIORS)
        {
            if (key != entry.key)
                continue;
            std::vector<TofuBotReport::BotResult> results;
            for (Player* bot : Chosen(player, who))
            {
                TofuBotReport::BotResult result;
                result.bot = bot->GetName();
                if (TofuReception::Ignoring(bot))
                    result.result = "Reception is off";
                else if (!Set(bot, entry, value))
                    break;
                results.push_back(result);
            }
            if (results.empty())
                continue;
            bool const onOff = value == "on" || value == "off";
            for (std::string const& line : TofuBotReport::Format(onOff ? "Turned " + value : "Set", onOff ? std::string("automatic ") + entry.title : std::string(entry.title) + " to " + value, results))
                TofuBots::Channel::MasterLine(player, line);
        }
        SendState(player, who);
        return true;
    }
};

class TofuBotAutoBehaviors_WorldScript : public WorldScript
{
public:
    TofuBotAutoBehaviors_WorldScript() : WorldScript("TofuBotAutoBehaviors_WorldScript", { WORLDHOOK_ON_STARTUP }) {}

    void OnStartup() override
    {
        TofuAutonomousAlt::SetAutoBehaviorCheck(TofuBots::AutoBehaviors::IsOn);
        TofuGearRules::SetWearLookup(WearOf);
        TofuGearRules::SetTradedLookup(WasTraded);
        TofuGearRules::SetRollLookup(RollOf);
        LOG_INFO("module", "TofuBotsAdjustments: automatic behaviors can be set per bot ({} of them; riding starts off, gear on soulbound, rolls on upgrades).", std::size(BEHAVIORS));
    }
};

class TofuBotAutoBehaviors_ServerScript : public ServerScript
{
public:
    TofuBotAutoBehaviors_ServerScript() : ServerScript("TofuBotAutoBehaviors_ServerScript", { SERVERHOOK_CAN_PACKET_RECEIVE }) {}

    // On the world thread, just before the handler: the items are still the giver's.
    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() == CMSG_ACCEPT_TRADE)
            if (Player* player = session ? session->GetPlayer() : nullptr)
                NoteTrade(player);
        return true;
    }
};

class TofuBotAutoBehaviors_PlayerScript : public PlayerScript
{
public:
    TofuBotAutoBehaviors_PlayerScript() : PlayerScript("TofuBotAutoBehaviors_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(tradedLock);
        traded.erase(player->GetGUID());
    }
};

void AddSC_tofubots_auto_behaviors()
{
    new TofuBotAutoBehaviors_ServerScript();
    new TofuBotAutoBehaviors_PlayerScript();
    new TofuBotAutoBehaviors_CommandScript();
    new TofuBotAutoBehaviors_WorldScript();
}
