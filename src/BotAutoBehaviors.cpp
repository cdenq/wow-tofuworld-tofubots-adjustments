/*
 * mod-tofubots-adjustments (Tofu Worldview): the automatic behaviors a player can turn off per bot (Chris, 2026-12-23): guild bank deposit, sell and restock, hearthstone sync, class spells, talent points, better gear, and Rest Up. All are on by default, for every bot. Off stops only what happens by itself; the bot's commands still do it. No conf keys.
 *
 * Only what is off is stored: a toggle "auto off <key>" per bot (BotToggles.h). The features ask TofuAutonomousAlt::IsAutoBehaviorOn (playerbots fork), whose check is set here: mod-autonomous-altbots for the guild bank, vendor, class trainer, and gear on receipt, the fork for level-up spells, talents, and gear, and BotHearthstone.cpp.
 *
 * Unbot's window talks to it like the invite windows (BotInvite.cpp): ".tofuauto state [name]" and ".tofuauto set <key> <on|off> [name]" on the core's addon command channel, for the named bot of the player's group or, without a name, all of his bots there. The answer to both is the state, as hidden addon whispers with the prefix TofuAuto: "B<name or empty>", "R<bot>^<one digit per behavior in the order of BEHAVIORS, 1 on>" entries joined with '~', and "E". A change is reported to him by the report standard.
 */

#include "BotAutoBehaviors.h"

#include "Chat.h"
#include "CommandScript.h"
#include "Group.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "BotChannel.h"
#include "BotToggles.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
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
        char const* title; // as in Unbot's window
    };

    // The order of the digits Unbot reads (AutoBehaviors.lua): AutoBehavior's first, then this module's own.
    constexpr Entry BEHAVIORS[] = {
        { AutoBehavior::GuildBank, "bank", "Deposit to Guild Bank" },
        { AutoBehavior::Vendor, "vendor", "Sell and Restock" },
        { AutoBehavior::Hearthstone, "hearth", "Sync Hearthstone" },
        { AutoBehavior::Spells, "spells", "Learn Class Spells" },
        { AutoBehavior::Talents, "talents", "Spend Talent Points" },
        { AutoBehavior::Equip, "equip", "Equip Better Items" },
        { std::nullopt, "rest", "Rest Up" },
    };
    static_assert(std::size(BEHAVIORS) == static_cast<std::size_t>(AutoBehavior::Count) + 1);

    std::string ToggleOf(Entry const& entry) { return std::string("auto off ") + entry.key; }

    bool EntryOn(Player* bot, Entry const& entry) { return !bot || !TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), ToggleOf(entry)); }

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
                entry += EntryOn(bot, behavior) ? '1' : '0';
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

    bool RestsByItself(Player* bot)
    {
        for (Entry const& entry : BEHAVIORS)
            if (std::string_view(entry.key) == "rest")
                return EntryOn(bot, entry);
        return false;
    }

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
        if (!player || (value != "on" && value != "off"))
            return true;
        for (Entry const& entry : BEHAVIORS)
        {
            if (key != entry.key)
                continue;
            std::vector<TofuBotReport::BotResult> results;
            for (Player* bot : Chosen(player, who))
            {
                TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), ToggleOf(entry), value == "off");
                TofuBotReport::BotResult result;
                result.bot = bot->GetName();
                results.push_back(result);
            }
            if (!results.empty())
                for (std::string const& line : TofuBotReport::Format("Turned " + value, std::string("automatic ") + entry.title, results))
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
        LOG_INFO("module", "TofuBotsAdjustments: automatic behaviors can be turned off per bot ({} of them, all on by default).", std::size(BEHAVIORS));
    }
};

void AddSC_tofubots_auto_behaviors()
{
    new TofuBotAutoBehaviors_CommandScript();
    new TofuBotAutoBehaviors_WorldScript();
}
