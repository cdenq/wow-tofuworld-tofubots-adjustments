/*
 * mod-tofubots-adjustments (Tofu Worldview): per-character bot toggles, kept in acore_characters.tofubots_bot_toggles (data/sql/db-characters/tofubots_adjustments_01_bot_toggles.sql) and mirrored in memory.
 *
 * Startup: orphan rows (characters that no longer exist, so a reused GUID never inherits a toggle) are purged, then every row is read into memory. Features read the memory copy on their bots' ticks; a change writes memory at once and the database asynchronously. Deleting a character deletes its rows in the delete transaction.
 */

#include "BotToggles.h"

#include "DatabaseEnv.h"
#include "Log.h"
#include "ScriptMgr.h"

#include <mutex>
#include <unordered_map>

namespace
{
    // Bots update on their maps' threads, so every access takes the lock.
    std::mutex toggleLock;
    std::unordered_map<uint32, std::unordered_map<std::string, std::string>> toggles; // character -> toggle -> value
}

namespace TofuBots::Toggles
{
    void Load()
    {
        CharacterDatabase.DirectExecute("DELETE t FROM `tofubots_bot_toggles` t LEFT JOIN `characters` c ON c.`guid` = t.`guid` WHERE c.`guid` IS NULL");
        // Sell marks (BotInventory.cpp, "sell <item GUID>") of items that are gone or changed hands, so a reused item GUID is never sold by an old mark.
        CharacterDatabase.DirectExecute("DELETE t FROM `tofubots_bot_toggles` t LEFT JOIN `item_instance` i ON i.`guid` = CAST(SUBSTRING(t.`toggle`, 6) AS UNSIGNED) AND i.`owner_guid` = t.`guid` WHERE t.`toggle` LIKE 'sell %' AND i.`guid` IS NULL");

        // Orders end at logout (BotFishing.cpp, BotProfessions.cpp); a crash skips that, so what it left goes here.
        CharacterDatabase.DirectExecute("DELETE FROM `tofubots_bot_toggles` WHERE `toggle` IN ('fishing training', 'profession training')");

        std::unordered_map<uint32, std::unordered_map<std::string, std::string>> loaded;
        uint32 count = 0;
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `toggle`, `value` FROM `tofubots_bot_toggles`"))
        {
            do
            {
                Field* fields = result->Fetch();
                loaded[fields[0].Get<uint32>()][fields[1].Get<std::string>()] = fields[2].Get<std::string>();
                ++count;
            } while (result->NextRow());
        }

        {
            std::lock_guard<std::mutex> guard(toggleLock);
            toggles = std::move(loaded);
        }
        LOG_INFO("module", "TofuBotsAdjustments: loaded {} bot toggle(s).", count);
    }

    bool IsOn(uint32 guidLow, std::string const& toggle)
    {
        std::lock_guard<std::mutex> guard(toggleLock);
        auto itr = toggles.find(guidLow);
        return itr != toggles.end() && itr->second.count(toggle) != 0;
    }

    std::string GetValue(uint32 guidLow, std::string const& toggle)
    {
        std::lock_guard<std::mutex> guard(toggleLock);
        auto itr = toggles.find(guidLow);
        if (itr == toggles.end())
            return "";
        auto value = itr->second.find(toggle);
        return value == itr->second.end() ? "" : value->second;
    }

    void SetValue(uint32 guidLow, std::string const& toggle, std::string const& value)
    {
        {
            std::lock_guard<std::mutex> guard(toggleLock);
            toggles[guidLow][toggle] = value;
        }
        // Toggle names and values are the module's own text, never player text.
        CharacterDatabase.Execute("REPLACE INTO `tofubots_bot_toggles` (`guid`, `toggle`, `value`) VALUES ({}, '{}', '{}')", guidLow, toggle, value);
    }

    void Set(uint32 guidLow, std::string const& toggle, bool on)
    {
        if (on)
        {
            SetValue(guidLow, toggle, "1");
            return;
        }
        {
            std::lock_guard<std::mutex> guard(toggleLock);
            if (auto itr = toggles.find(guidLow); itr != toggles.end())
            {
                itr->second.erase(toggle);
                if (itr->second.empty())
                    toggles.erase(itr);
            }
        }
        CharacterDatabase.Execute("DELETE FROM `tofubots_bot_toggles` WHERE `guid` = {} AND `toggle` = '{}'", guidLow, toggle);
    }

    void Forget(uint32 guidLow)
    {
        std::lock_guard<std::mutex> guard(toggleLock);
        toggles.erase(guidLow);
    }
}

class TofuBotToggles_PlayerScript : public PlayerScript
{
public:
    TofuBotToggles_PlayerScript() : PlayerScript("TofuBotToggles_PlayerScript", { PLAYERHOOK_ON_DELETE_FROM_DB }) {}

    void OnPlayerDeleteFromDB(CharacterDatabaseTransaction trans, uint32 guid) override
    {
        trans->Append("DELETE FROM `tofubots_bot_toggles` WHERE `guid` = {}", guid);
        TofuBots::Toggles::Forget(guid);
    }
};

void AddSC_tofubots_toggles()
{
    new TofuBotToggles_PlayerScript();
}
