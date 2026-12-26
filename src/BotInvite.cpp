/*
 * mod-tofubots-adjustments (Tofu Worldview): the server side of TofuBot's two invite windows, Invite Altbots and Invite ClassBots.
 *
 * The 3.3.5a client cannot see the item level, talents, or zone of an offline character, so the server sends the list. TofuBot asks with ".tofuinvite ..." on the core's addon command channel, and the answers are hidden addon whispers (prefix TofuInvite).
 * - "list": every character of every player account, whether or not it shares his account or guild, without random and class bots (accounts named RND...), dead Hardcore characters, characters whose challenge state differs from his (mod-challenge-modes lets only equal ones group), and GM accounts unless he is a GM. Read with asynchronous queries, so opening the window never holds up the world.
 *   The characters of the accounts in TofuBotsAdjustments.Invite.StorageAccounts hold items and play no part in a group: their role is Other, whatever their talents.
 * - "state": who of that list is his own bot, in use by someone else, or on its way in, and the class bots in his group.
 * - "add <name>" logs a character of his last list in, with a permit for the ones playerbots' own rule refuses (TofuBotPermit.h in the fork), and brings it into his group; "remove <name>" takes it out and logs it out.
 * - "class <a|h> <class ID> <t|h|m|r>": logs in a free class bot of that faction and class, and once it is in his group sets it to his level, gives it a premade spec of that role, and gears it at a random gear tier with the odds of the random bots (playerbots fork, TofuGearTiers).
 * Results go to the Playerbots channel, one line per result with its bots (TofuBotReport).
 *
 * Threads: chat commands and WorldScript::OnUpdate both run on the world thread while no map updates, so the state here needs no lock.
 */

#include "CharacterCache.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Group.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerSettings.h"
#include "QueryCallback.h"
#include "AsyncCallbackProcessor.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "SocialMgr.h"
#include "Timer.h"
#include "Tokenize.h"
#include "StringConvert.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotGuildMgr.h"
#include "PlayerbotMgr.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "TofuAutonomousAlt.h"
#include "TofuBotItems.h"
#include "TofuBotPermit.h"
#include "TofuBotReport.h"
#include "TofuGearTiers.h"

#include "BotChannel.h"
#include "BotRoles.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    char const* const ADDON_PREFIX = "TofuInvite";
    constexpr std::size_t ADDON_MAX = 240;
    constexpr uint32 LIST_REPEAT_MS = 2 * IN_MILLISECONDS;
    constexpr uint32 CHECK_MS = 250;
    constexpr uint32 REINVITE_MS = IN_MILLISECONDS;
    constexpr uint32 LOGIN_WAIT_MS = 45 * IN_MILLISECONDS;
    constexpr uint32 REPORT_QUIET_MS = 1500;
    constexpr uint32 REPORT_MAX_MS = 8 * IN_MILLISECONDS;
    constexpr uint32 THICK_HIDE = 16931; // playerbots' own test for a bear druid (PlayerbotAI::IsTank)

    enum FromBits : uint32
    {
        FROM_ACCOUNT = 1,
        FROM_FRIEND = 2,
        FROM_GUILD = 4
    };

    // A premade playerbots spec (Playerbots.PremadeSpecName) that fills a role, and how it is called in a report.
    struct RoleSpec
    {
        uint8 classId;
        char role; // t tank, h healer, m melee DPS, r ranged DPS
        char const* premade;
        char const* name;
    };

    std::array<RoleSpec, 31> const ROLE_SPECS = { {
        { CLASS_WARRIOR, 't', "prot pve", "Protection Warrior" },
        { CLASS_WARRIOR, 'm', "arms pve", "Arms Warrior" },
        { CLASS_WARRIOR, 'm', "fury pve", "Fury Warrior" },
        { CLASS_PALADIN, 't', "prot pve", "Protection Paladin" },
        { CLASS_PALADIN, 'h', "holy pve", "Holy Paladin" },
        { CLASS_PALADIN, 'm', "ret pve", "Retribution Paladin" },
        { CLASS_HUNTER, 'r', "bm pve", "Beast Mastery Hunter" },
        { CLASS_HUNTER, 'r', "mm pve", "Marksmanship Hunter" },
        { CLASS_HUNTER, 'r', "surv pve", "Survival Hunter" },
        { CLASS_ROGUE, 'm', "as pve", "Assassination Rogue" },
        { CLASS_ROGUE, 'm', "combat pve", "Combat Rogue" },
        { CLASS_ROGUE, 'm', "subtlety pve", "Subtlety Rogue" },
        { CLASS_PRIEST, 'h', "disc pve", "Discipline Priest" },
        { CLASS_PRIEST, 'h', "holy pve", "Holy Priest" },
        { CLASS_PRIEST, 'r', "shadow pve", "Shadow Priest" },
        { CLASS_DEATH_KNIGHT, 't', "blood pve", "Blood Death Knight" },
        { CLASS_DEATH_KNIGHT, 'm', "frost pve", "Frost Death Knight" },
        { CLASS_DEATH_KNIGHT, 'm', "unholy pve", "Unholy Death Knight" },
        { CLASS_SHAMAN, 'h', "resto pve", "Restoration Shaman" },
        { CLASS_SHAMAN, 'm', "enh pve", "Enhancement Shaman" },
        { CLASS_SHAMAN, 'r', "ele pve", "Elemental Shaman" },
        { CLASS_MAGE, 'r', "arcane pve", "Arcane Mage" },
        { CLASS_MAGE, 'r', "fire pve", "Fire Mage" },
        { CLASS_MAGE, 'r', "frost pve", "Frost Mage" },
        { CLASS_WARLOCK, 'r', "affli pve", "Affliction Warlock" },
        { CLASS_WARLOCK, 'r', "demo pve", "Demonology Warlock" },
        { CLASS_WARLOCK, 'r', "destro pve", "Destruction Warlock" },
        { CLASS_DRUID, 't', "bear pve", "Bear Druid" },
        { CLASS_DRUID, 'h', "resto pve", "Restoration Druid" },
        { CLASS_DRUID, 'm', "cat pve", "Cat Druid" },
        { CLASS_DRUID, 'r', "balance pve", "Balance Druid" },
    } };

    struct Candidate
    {
        ObjectGuid guid;
        std::string name;
        uint32 account = 0;
        uint8 race = 0;
        uint8 classId = 0;
        uint8 gender = 0;
        uint8 level = 0;
        uint32 zone = 0;
        uint32 from = 0;
        float itemLevels = 0.0f;
        std::array<std::array<uint32, 3>, 2> points{}; // talent points by spec and tab
        std::array<bool, 2> bear{};
        bool challenge = false;
        bool dead = false;
        bool storage = false; // on a storage account
    };

    // One "list": filled by its queries, sent when the last one is in.
    struct ListRequest
    {
        ObjectGuid master;
        std::map<ObjectGuid::LowType, Candidate> candidates;
        std::vector<std::pair<ObjectGuid::LowType, std::string>> settings;
        std::unordered_set<uint32> storageAccounts;
    };

    // The characters of a player's last list: "add" and "remove" take only these.
    using Roster = std::unordered_map<std::string, ObjectGuid>;

    struct Pending
    {
        ObjectGuid master;
        std::string name;
        uint32 startMs = 0;
        uint32 onlineMs = 0;    // when it was first seen online as his bot
        bool reinvited = false;
        bool cancelled = false; // removed while it was still logging in
        RoleSpec const* spec = nullptr; // set for a class bot
    };

    struct Report
    {
        uint32 firstMs = 0;
        uint32 lastMs = 0;
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> results;
    };

    std::unordered_map<ObjectGuid, Roster> rosters;
    std::unordered_map<ObjectGuid, uint32> lastListMs;
    std::unordered_map<ObjectGuid, Pending> pendings;
    std::unordered_map<ObjectGuid, Report> reports;
    QueryCallbackProcessor queries;

    // ---- Answers to TofuBot

    void SendAddon(Player* player, std::string const& body)
    {
        if (!player || !player->GetSession() || player->GetSession()->IsSocketClosed())
            return;
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, player, player, std::string(ADDON_PREFIX) + "\t" + body);
        player->GetSession()->SendPacket(&data);
    }

    // Several entries per message, joined with '~', so a list of hundreds stays a few dozen messages.
    void SendPacked(Player* player, std::string const& kind, std::vector<std::string> const& entries)
    {
        std::string body;
        for (std::string const& entry : entries)
        {
            if (!body.empty() && body.size() + entry.size() + 1 > ADDON_MAX)
            {
                SendAddon(player, body);
                body.clear();
            }
            body += (body.empty() ? kind : std::string("~")) + entry;
        }
        if (!body.empty())
            SendAddon(player, body);
    }

    void AddResult(ObjectGuid master, std::string const& result, std::string const& name, std::string const& detail = "")
    {
        Report& report = reports[master];
        uint32 const now = getMSTime();
        if (report.results.empty())
            report.firstMs = now;
        report.lastMs = now;
        report.results[result].push_back({ name, detail });
    }

    void FlushReports()
    {
        uint32 const now = getMSTime();
        for (auto it = reports.begin(); it != reports.end();)
        {
            if (getMSTimeDiff(it->second.lastMs, now) < REPORT_QUIET_MS && getMSTimeDiff(it->second.firstMs, now) < REPORT_MAX_MS)
            {
                ++it;
                continue;
            }
            if (Player* master = ObjectAccessor::FindConnectedPlayer(it->first))
                for (auto const& [result, names] : it->second.results)
                    for (std::string const& line : TofuBotReport::ResultLines(result, names))
                        TofuBots::Channel::MasterLine(master, line);
            it = reports.erase(it);
        }
    }

    // ---- What a character is

    bool IsAlliance(uint8 race)
    {
        return Player::TeamIdForRace(race) == TEAM_ALLIANCE;
    }

    char RoleOfTab(uint8 classId, std::size_t tab, bool bear)
    {
        switch (classId)
        {
            case CLASS_WARRIOR:
                return tab == 2 ? 't' : 'm';
            case CLASS_PALADIN:
                return tab == 0 ? 'h' : tab == 1 ? 't' : 'm';
            case CLASS_ROGUE:
                return 'm';
            case CLASS_PRIEST:
                return tab == 2 ? 'r' : 'h';
            case CLASS_DEATH_KNIGHT:
                return tab == 0 ? 't' : 'm';
            case CLASS_SHAMAN:
                return tab == 2 ? 'h' : tab == 1 ? 'm' : 'r';
            case CLASS_DRUID:
                return tab == 2 ? 'h' : tab == 0 ? 'r' : bear ? 't' : 'm';
            default:
                return 'r';
        }
    }

    // The names of the storage accounts, in the upper case the database keeps. Read for each list, so .reload config is enough.
    std::unordered_set<std::string> StorageAccountNames()
    {
        std::string list = sConfigMgr->GetOption<std::string>("TofuBotsAdjustments.Invite.StorageAccounts", "", false);
        std::erase_if(list, [](unsigned char c) { return c == ' ' || c == '\t' || c == '"'; });
        std::transform(list.begin(), list.end(), list.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        std::unordered_set<std::string> names;
        for (std::string_view part : Acore::Tokenize(list, ',', false))
            names.emplace(part);
        return names;
    }

    // As PlayerbotAI::IsTank, IsHeal, and IsRanged by spec, from saved talents: t, h, m, r, o when the leading trees are tied and differ in role, or n without talents.
    char RoleOfPoints(uint8 classId, std::array<uint32, 3> const& points, bool bear)
    {
        uint32 const most = *std::max_element(points.begin(), points.end());
        if (!most)
            return 'n';
        char role = 0;
        for (std::size_t tab = 0; tab < points.size(); ++tab)
        {
            if (points[tab] != most)
                continue;
            char const of = RoleOfTab(classId, tab, bear);
            if (role && role != of)
                return 'o';
            role = of;
        }
        return role;
    }

    char RoleOfPlayer(Player* player)
    {
        if (PlayerbotAI::IsTank(player, true))
            return 't';
        if (PlayerbotAI::IsHeal(player, true))
            return 'h';
        return PlayerbotAI::IsRanged(player, true) ? 'r' : 'm';
    }

    std::string ZoneName(uint32 zone, Player* reader)
    {
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(zone);
        if (!area)
            return "";
        char const* name = area->area_name[reader->GetSession()->GetSessionDbcLocale()];
        if (!name || !*name)
            name = area->area_name[LOCALE_enUS];
        std::string text = name ? name : "";
        for (char& letter : text)
            if (letter == '^' || letter == '~' || letter == '\t')
                letter = ' ';
        return text;
    }

    // mod-challenge-modes' settings, read with mod-autonomous-altbots' keys for them.
    struct ChallengeKeys
    {
        std::string source;
        std::vector<uint32> restricting;
        uint32 dead;
    };

    ChallengeKeys ReadChallengeKeys()
    {
        ChallengeKeys keys;
        keys.source = sConfigMgr->GetOption<std::string>("AutonomousAltBots.Challenge.SettingSource", "mod-challenge-modes");
        keys.dead = sConfigMgr->GetOption<uint32>("AutonomousAltBots.Challenge.HardcoreDeadIndex", 8);
        std::string const list = sConfigMgr->GetOption<std::string>("AutonomousAltBots.Challenge.RestrictingIndexes", "0,2,3,6,9,14");
        for (std::string_view part : Acore::Tokenize(list, ',', false))
            if (Optional<uint32> const index = Acore::StringTo<uint32>(part))
                keys.restricting.push_back(*index);
        return keys;
    }

    bool OnChallenge(Player* player, ChallengeKeys const& keys)
    {
        return std::any_of(keys.restricting.begin(), keys.restricting.end(), [&](uint32 index) { return player->GetPlayerSetting(keys.source, index).value != 0; });
    }

    // ---- The list

    // "m": online as his own bot; "u": in use by someone else; "": free to invite (an autonomous alt playing on its own included).
    std::string StateOf(ObjectGuid guid, Player* master)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
        if (!bot)
            return "";
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI)
            return "u";
        if (botAI->GetMaster() == master)
            return "m";
        return TofuAutonomousAlt::IsActive(bot) && !TofuAutonomousAlt::IsAltWithRealPlayer(bot) ? "" : "u";
    }

    void SendState(Player* master)
    {
        std::vector<std::string> mine, used;
        for (auto const& [name, guid] : rosters[master->GetGUID()])
        {
            if (pendings.contains(guid))
                continue;
            std::string const state = StateOf(guid, master);
            if (state == "m")
                mine.push_back(name);
            else if (state == "u")
                used.push_back(name);
        }
        std::map<std::string, uint32> classBots;
        if (Group* group = master->GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->GetSource(); member && GET_PLAYERBOT_AI(member) && member->GetSession() && sRandomPlayerbotMgr.IsAddClassAccount(member->GetSession()->GetAccountId()))
                    ++classBots[std::string(IsAlliance(member->getRace()) ? "a" : "h") + "^" + std::to_string(member->getClass()) + "^" + RoleOfPlayer(member)];
        std::vector<std::string> counts;
        for (auto const& [kind, count] : classBots)
            counts.push_back(kind + "^" + std::to_string(count));
        std::vector<std::string> joining;
        for (auto const& [guid, pending] : pendings)
            if (pending.master == master->GetGUID() && !pending.spec && !pending.cancelled)
                joining.push_back(pending.name);
        SendAddon(master, "SB");
        SendPacked(master, "SM", mine);
        SendPacked(master, "SU", used);
        SendPacked(master, "SP", joining);
        SendPacked(master, "SC", counts);
        SendAddon(master, "SE");
    }

    void FinishList(std::shared_ptr<ListRequest> const& request)
    {
        Player* master = ObjectAccessor::FindConnectedPlayer(request->master);
        if (!master)
            return;
        ChallengeKeys const keys = ReadChallengeKeys();
        for (auto const& [low, data] : request->settings)
        {
            auto const it = request->candidates.find(low);
            if (it == request->candidates.end())
                continue;
            PlayerSettingVector const settings = PlayerSettingsStore::ParseSettingsData(data);
            auto const isOn = [&](uint32 index) { return index < settings.size() && settings[index].value != 0; };
            it->second.dead = isOn(keys.dead);
            it->second.challenge = std::any_of(keys.restricting.begin(), keys.restricting.end(), isOn);
        }

        bool const masterChallenge = OnChallenge(master, keys);
        Roster& roster = rosters[master->GetGUID()];
        roster.clear();
        std::vector<std::string> rows;
        for (auto& [low, c] : request->candidates)
        {
            Player* const online = ObjectAccessor::FindPlayer(c.guid);
            if (online)
                c.challenge = OnChallenge(online, keys); // the saved one can be older
            if (c.dead || c.challenge != masterChallenge)
                continue;
            if (master->GetSocial() && master->GetSocial()->HasFriend(c.guid))
                c.from |= FROM_FRIEND;
            uint32 level = c.level, zone = c.zone;
            // Player::GetAverageItemLevel: 15 slots, no shirt, tabard, off hand, or ranged.
            float itemLevel = c.itemLevels / 15.0f;
            if (online)
            {
                level = online->GetLevel();
                zone = online->GetZoneId();
                itemLevel = online->GetAverageItemLevel();
            }
            char const main = c.storage ? 'o' : RoleOfPoints(c.classId, c.points[0], c.bear[0]);
            char const off = c.storage ? 'n' : RoleOfPoints(c.classId, c.points[1], c.bear[1]);
            roster[c.name] = c.guid;
            rows.push_back(c.name + "^" + std::to_string(c.race) + "^" + std::to_string(c.gender) + "^" + std::to_string(c.classId) + "^" + std::to_string(level) + "^" + std::to_string(static_cast<uint32>(std::max(0.0f, itemLevel) + 0.5f)) + "^" + main + "^" + off + "^" + std::to_string(c.from) + "^" + ZoneName(zone, master));
        }
        SendAddon(master, "LB");
        SendPacked(master, "LR", rows);
        SendAddon(master, "LE");
        SendState(master);
    }

    std::string Join(std::vector<std::string> const& parts)
    {
        std::string text;
        for (std::string const& part : parts)
            text += (text.empty() ? "" : ",") + part;
        return text;
    }

    void ReadCharacters(std::shared_ptr<ListRequest> const& request, QueryResult result, std::unordered_set<uint32> const& accounts)
    {
        if (!result)
            return;
        do
        {
            Field* fields = result->Fetch();
            Candidate c;
            c.guid = ObjectGuid::Create<HighGuid::Player>(fields[0].Get<uint32>());
            c.account = fields[2].Get<uint32>();
            if (c.guid == request->master || sPlayerbotAIConfig.IsInRandomAccountList(c.account) || sRandomPlayerbotMgr.IsAddClassAccount(c.account))
                continue;
            c.storage = request->storageAccounts.contains(c.account);
            c.name = fields[1].Get<std::string>();
            c.race = fields[3].Get<uint8>();
            c.classId = fields[4].Get<uint8>();
            c.gender = fields[5].Get<uint8>();
            c.level = fields[6].Get<uint8>();
            c.zone = fields[7].Get<uint16>();
            c.from = (accounts.contains(c.account) ? uint32(FROM_ACCOUNT) : 0u) | (fields[8].Get<uint8>() ? uint32(FROM_GUILD) : 0u);
            request->candidates.emplace(c.guid.GetCounter(), std::move(c));
        } while (result->NextRow());
    }

    void ReadGear(std::shared_ptr<ListRequest> const& request, QueryResult result)
    {
        if (!result)
            return;
        do
        {
            Field* fields = result->Fetch();
            auto const it = request->candidates.find(fields[0].Get<uint32>());
            if (it == request->candidates.end())
                continue;
            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(fields[1].Get<uint32>()))
                it->second.itemLevels += proto->GetItemLevelIncludingQuality(it->second.level);
        } while (result->NextRow());
    }

    void ReadTalents(std::shared_ptr<ListRequest> const& request, QueryResult result)
    {
        if (!result)
            return;
        do
        {
            Field* fields = result->Fetch();
            auto const it = request->candidates.find(fields[0].Get<uint32>());
            if (it == request->candidates.end())
                continue;
            uint32 const spell = fields[1].Get<uint32>();
            uint8 const mask = fields[2].Get<uint8>();
            TalentSpellPos const* pos = GetTalentSpellPos(spell);
            TalentEntry const* talent = pos ? sTalentStore.LookupEntry(pos->talent_id) : nullptr;
            uint32 const* tabs = GetTalentTabPages(it->second.classId);
            if (!talent || !tabs)
                continue;
            for (uint8 spec = 0; spec < 2; ++spec)
            {
                if (!(mask & (1 << spec)))
                    continue;
                if (spell == THICK_HIDE)
                    it->second.bear[spec] = true;
                for (uint8 tab = 0; tab < 3; ++tab)
                    if (talent->TalentTab == tabs[tab])
                        it->second.points[spec][tab] += pos->rank + 1;
            }
        } while (result->NextRow());
    }

    void ReadRest(std::shared_ptr<ListRequest> const& request, std::string const& who)
    {
        queries.AddCallback(CharacterDatabase.AsyncQuery("SELECT ci.guid, ii.itemEntry FROM character_inventory ci JOIN item_instance ii ON ii.guid = ci.item JOIN characters c ON c.guid = ci.guid WHERE ci.bag = 0 AND ci.slot < 19 AND ci.slot NOT IN (3, 16, 17, 18) AND " + who)
            .WithChainingCallback([request, who](QueryCallback& next, QueryResult result)
            {
                ReadGear(request, std::move(result));
                next.SetNextQuery(CharacterDatabase.AsyncQuery("SELECT t.guid, t.spell, t.specMask FROM character_talent t JOIN characters c ON c.guid = t.guid WHERE " + who));
            })
            .WithChainingCallback([request, who](QueryCallback& next, QueryResult result)
            {
                ReadTalents(request, std::move(result));
                std::string source = ReadChallengeKeys().source;
                CharacterDatabase.EscapeString(source);
                next.SetNextQuery(CharacterDatabase.AsyncQuery("SELECT s.guid, s.data FROM character_settings s JOIN characters c ON c.guid = s.guid WHERE s.source = '" + source + "' AND " + who));
            })
            .WithCallback([request](QueryResult result)
            {
                if (result)
                    do
                        request->settings.push_back({ result->Fetch()[0].Get<uint32>(), result->Fetch()[1].Get<std::string>() });
                    while (result->NextRow());
                FinishList(request);
            }));
    }

    void StartList(Player* master)
    {
        auto request = std::make_shared<ListRequest>();
        request->master = master->GetGUID();
        // Only for the From column: his own account and the linked ones.
        std::unordered_set<uint32> own{ master->GetSession()->GetAccountId() };
        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_ACCOUNT_LINKS_BY_ACCOUNT);
        stmt->SetData(0, master->GetSession()->GetAccountId());
        if (PreparedQueryResult links = PlayerbotsDatabase.Query(stmt))
            do
                own.insert(links->Fetch()[0].Get<uint32>());
            while (links->NextRow());
        std::string const inGuild = "c.guid IN (SELECT gm.guid FROM guild_member gm WHERE gm.guildid = " + std::to_string(master->GetGuildId()) + ")";
        std::string const noGm = master->GetSession()->GetSecurity() > SEC_PLAYER ? "" : " AND NOT EXISTS (SELECT 1 FROM account_access aa WHERE aa.id = a.id AND aa.gmlevel > 0)";

        queries.AddCallback(LoginDatabase.AsyncQuery("SELECT a.id, a.username FROM account a WHERE a.username NOT LIKE 'RND%'" + noGm)
            .WithCallback([request, own, inGuild](QueryResult result)
            {
                std::vector<std::string> ids;
                std::unordered_set<std::string> const storage = StorageAccountNames();
                if (result)
                    do
                    {
                        uint32 const account = result->Fetch()[0].Get<uint32>();
                        if (!sPlayerbotAIConfig.IsInRandomAccountList(account) && !sRandomPlayerbotMgr.IsAddClassAccount(account))
                        {
                            ids.push_back(std::to_string(account));
                            if (storage.contains(result->Fetch()[1].Get<std::string>()))
                                request->storageAccounts.insert(account);
                        }
                    } while (result->NextRow());
                if (ids.empty())
                    return FinishList(request);
                // Shared by every query of this list; "c" is the characters table in each of them.
                std::string const who = "c.deleteDate IS NULL AND c.account IN (" + Join(ids) + ")";
                queries.AddCallback(CharacterDatabase.AsyncQuery("SELECT c.guid, c.name, c.account, c.race, c.class, c.gender, c.level, c.zone, CASE WHEN " + inGuild + " THEN 1 ELSE 0 END FROM characters c WHERE " + who)
                    .WithCallback([request, own, who](QueryResult characters)
                    {
                        ReadCharacters(request, std::move(characters), own);
                        ReadRest(request, who);
                    }));
            }));
    }

    // ---- Inviting

    // Why his group can take nobody, or nullptr.
    char const* GroupRefuses(Player* master)
    {
        Group* group = master->GetGroup();
        if (!group)
            return nullptr;
        if (group->isBGGroup() || group->isBFGroup())
            return "not in a battleground";
        if (group->isLFGGroup())
            return "not in a Dungeon Finder group";
        if (group->isRaidGroup() && group->IsFull())
            return "raid full";
        return nullptr;
    }

    void QueueInvite(ObjectGuid master, ObjectGuid bot)
    {
        PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<GroupInviteOperation>(master, bot));
    }

    // False, and said so, when his bot count is at Playerbots.MaxAddedBots.
    bool RoomForBot(Player* master, PlayerbotMgr* mgr, std::string const& result, std::string const& name)
    {
        uint32 loading = 0;
        for (auto const& [guid, pending] : pendings)
            if (pending.master == master->GetGUID() && !mgr->GetPlayerBot(guid))
                ++loading;
        if (mgr->GetPlayerbotsCount() + loading < static_cast<uint32>(sPlayerbotAIConfig.MaxAddedBots))
            return true;
        AddResult(master->GetGUID(), result + ", " + std::to_string(sPlayerbotAIConfig.MaxAddedBots) + " bots is the most", name);
        return false;
    }

    bool FindOnRoster(Player* master, std::string& name, ObjectGuid& guid)
    {
        if (!normalizePlayerName(name))
            return false;
        Roster const& roster = rosters[master->GetGUID()];
        auto const it = roster.find(name);
        if (it == roster.end())
            return false;
        guid = it->second;
        return true;
    }

    void Add(Player* master, std::string name)
    {
        ObjectGuid guid;
        if (!FindOnRoster(master, name, guid))
            return;
        if (auto const it = pendings.find(guid); it != pendings.end())
        {
            if (it->second.master == master->GetGUID())
                it->second.cancelled = false;
            return;
        }
        PlayerbotMgr* mgr = GET_PLAYERBOT_MGR(master);
        if (!mgr)
            return;
        ObjectGuid const key = master->GetGUID();
        if (char const* why = GroupRefuses(master))
            return AddResult(key, std::string("Could not invite, ") + why, name);
        Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
        if (bot && master->GetGroup() && bot->GetGroup() == master->GetGroup())
            return AddResult(key, "Already in your group", name);
        std::string const state = StateOf(guid, master);
        if (state == "u")
            return AddResult(key, "In use by another player", name);
        if (bot && state.empty())
        {
            if (Group* group = master->GetGroup(); group && !group->IsLeader(key) && !group->IsAssistant(key))
                return AddResult(key, "Could not invite, you are not the leader or an assistant", name);
            // An autonomous alt playing on its own: a normal invite, which it accepts and follows. A full party turns into a raid first, as it does for the other bots.
            if (Group* group = master->GetGroup(); group && !group->isRaidGroup() && group->IsFull() && group->IsLeader(key))
                group->ConvertToRaid();
            WorldPacket packet(CMSG_GROUP_INVITE, name.size() + 1 + 4);
            packet << name << uint32(0);
            master->GetSession()->HandleGroupInviteOpcode(packet);
        }
        else if (bot)
            QueueInvite(key, guid);
        else
        {
            if (!RoomForBot(master, mgr, "Could not log in", name))
                return;
            // The list has decided that he may have it.
            TofuBotPermit::ScopedLogin const permit(master->GetSession()->GetAccountId(), guid);
            mgr->AddPlayerBot(guid, master->GetSession()->GetAccountId());
        }
        Pending pending;
        pending.master = key;
        pending.name = name;
        pending.startMs = getMSTime();
        pendings[guid] = pending;
    }

    void Remove(Player* master, std::string name)
    {
        ObjectGuid guid;
        if (!FindOnRoster(master, name, guid))
            return;
        PlayerbotMgr* mgr = GET_PLAYERBOT_MGR(master);
        if (!mgr)
            return;
        ObjectGuid const key = master->GetGUID();
        Group* group = master->GetGroup();
        bool const grouped = group && group->IsMember(guid);
        Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
        if (auto const it = pendings.find(guid); it != pendings.end() && it->second.master == key)
        {
            // A login that is under way cannot be called back: Settle logs the character out once it is in.
            if (!bot || !GET_PLAYERBOT_AI(bot))
            {
                it->second.cancelled = true;
                return;
            }
            pendings.erase(it);
        }
        if (!bot)
        {
            if (!grouped)
                return;
            if (!group->IsLeader(key) && !group->IsAssistant(key))
                return AddResult(key, "Could not uninvite, you are not the leader or an assistant", name);
            Player::RemoveFromGroup(group, guid);
            return AddResult(key, "Uninvited", name);
        }
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI || botAI->GetMaster() != master)
            return AddResult(key, "In use by another player", name);
        if (grouped)
            bot->RemoveFromGroup();
        if (mgr->GetPlayerBot(guid))
        {
            mgr->LogoutPlayerBot(guid);
            AddResult(key, "Uninvited and logged out", name);
        }
        else
            AddResult(key, "Uninvited, plays on its own again", name);
    }

    void AddClassBot(Player* master, bool alliance, uint8 classId, char role)
    {
        std::vector<RoleSpec const*> specs;
        std::vector<double> weights;
        double total = 0.0;
        for (RoleSpec const& spec : ROLE_SPECS)
        {
            if (spec.classId != classId || spec.role != role)
                continue;
            for (uint32 i = 0; i < MAX_SPECNO; ++i)
                if (sPlayerbotAIConfig.PremadeSpecName[classId][i] == spec.premade)
                {
                    specs.push_back(&spec);
                    weights.push_back(sPlayerbotAIConfig.RandomClassSpecProb[classId][i]);
                    total += weights.back();
                    break;
                }
        }
        PlayerbotMgr* mgr = GET_PLAYERBOT_MGR(master);
        if (!mgr)
            return;
        if (specs.empty())
        {
            LOG_ERROR("module", "TofuBotsAdjustments: no premade spec (Playerbots.PremadeSpecName.{}.*) for role {}.", classId, role);
            return AddResult(master->GetGUID(), "Could not invite a class bot, the server has no spec for that role", "class " + std::to_string(classId));
        }
        if (total <= 0.0)
            std::fill(weights.begin(), weights.end(), 1.0);
        RoleSpec const* spec = specs[urandweighted(weights.size(), weights.data())];

        ObjectGuid const key = master->GetGUID();
        if (sPlayerbotAIConfig.AddClassCommand == 0 && !master->CanBeGameMaster())
            return AddResult(key, "Could not invite a class bot, they are off on this server", spec->name);
        if (char const* why = GroupRefuses(master))
            return AddResult(key, std::string("Could not invite a class bot, ") + why, spec->name);
        if (OnChallenge(master, ReadChallengeKeys()))
            return AddResult(key, "Could not invite a class bot, you are on a challenge", spec->name);
        if (classId == CLASS_DEATH_KNIGHT && master->GetLevel() < sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL))
            return AddResult(key, "Could not invite a class bot, your level is too low for a Death Knight", spec->name);
        if (!RoomForBot(master, mgr, "Could not invite a class bot", spec->name))
            return;

        std::vector<ObjectGuid> free;
        for (ObjectGuid guid : sRandomPlayerbotMgr.addclassCache[RandomPlayerbotMgr::GetTeamClassIdx(alliance, classId)])
        {
            if (pendings.contains(guid) || ObjectAccessor::FindConnectedPlayer(guid))
                continue;
            uint32 const guild = sCharacterCache->GetCharacterGuildIdByGuid(guid);
            if (!guild || !PlayerbotGuildMgr::instance().IsRealGuild(guild))
                free.push_back(guid);
        }
        if (free.empty())
            return AddResult(key, "Could not invite a class bot, none is free", spec->name);
        ObjectGuid const guid = free[urand(0, free.size() - 1)];
        std::string name;
        sCharacterCache->GetCharacterNameByGuid(guid, name);
        mgr->AddPlayerBot(guid, master->GetSession()->GetAccountId());
        Pending pending;
        pending.master = key;
        pending.name = name;
        pending.startMs = getMSTime();
        pending.spec = spec;
        pendings[guid] = pending;
    }

    // Level, spec, and gear for a class bot, in the order mod-dungeon-clear uses for its fill bots: strip it, the full roll at the level, then the role's spec and gear for that spec, then enchants, pet, and ammo for what it wears in the end. Returns the gear tier.
    uint32 Outfit(Player* bot, uint32 level, RoleSpec const& spec)
    {
        std::vector<double> odds;
        for (uint32 weight : TofuGearTiers::Weights())
            odds.push_back(weight);
        double total = 0.0;
        for (double weight : odds)
            total += weight;
        uint32 const tier = total > 0.0 ? urandweighted(odds.size(), odds.data()) + 1 : 3;

        TofuGearTiers::ScopedTier const scoped(bot, tier);
        TofuBotItems::OrderedEquip const ordered(bot); // else its unbound bind on equip gear stays in the bags
        PlayerbotFactory factory(bot, level); // the default quality, so the factory reads the tier
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                bot->DestroyItem(INVENTORY_SLOT_BAG_0, slot, true);
        factory.Randomize(false);
        for (uint32 i = 0; i < MAX_SPECNO; ++i)
            if (sPlayerbotAIConfig.PremadeSpecName[spec.classId][i] == spec.premade)
            {
                PlayerbotFactory::InitTalentsBySpecNo(bot, i, true);
                break;
            }
        factory.InitEquipment(false, true);
        factory.InitGlyphs(false);
        if (bot->GetLevel() >= sPlayerbotAIConfig.MinEnchantingBotLevel && TofuGearTiers::AllowsEnchants(tier))
            factory.ApplyEnchantAndGemsNew();
        if (bot->getClass() == CLASS_HUNTER)
            factory.InitPet();
        factory.InitAmmo();
        bot->SetFullHealth();
        if (bot->getPowerType() == POWER_MANA)
            bot->SetPower(POWER_MANA, bot->GetMaxPower(POWER_MANA));
        TofuBots::Roles::Set(bot, TofuBots::Roles::Role::Auto); // a role chosen when it was last used does not outlive the new talents
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
            botAI->ResetStrategies();
        return tier;
    }

    bool HasOtherPlayer(Group* group, Player* master)
    {
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource(); member && member != master && TofuBots::IsClientPlayer(member))
                return true;
        return false;
    }

    // True when the invite is over, one way or the other.
    bool Settle(ObjectGuid guid, Pending& pending)
    {
        Player* master = ObjectAccessor::FindConnectedPlayer(pending.master);
        if (!master)
            return true;
        uint32 const waited = getMSTimeDiff(pending.startMs, getMSTime());
        Player* bot = ObjectAccessor::FindPlayer(guid);
        Group* group = master->GetGroup();
        PlayerbotMgr* mgr = GET_PLAYERBOT_MGR(master);
        PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
        bool const own = botAI && botAI->GetMaster() == master;
        bool const held = own && mgr && mgr->GetPlayerBot(guid);
        if (pending.cancelled)
        {
            if (!held)
                return waited >= LOGIN_WAIT_MS;
            if (group && bot->GetGroup() == group)
                bot->RemoveFromGroup();
            mgr->LogoutPlayerBot(guid);
            AddResult(pending.master, "Uninvited and logged out", pending.name);
            return true;
        }
        bool const joined = bot && group && bot->GetGroup() == group && GET_PLAYERBOT_AI(bot);
        if (joined && !bot->IsBeingTeleported())
        {
            if (!pending.spec)
                AddResult(pending.master, "Joined", pending.name);
            // Outfitting makes no sense mid-fight and the core refuses parts of it, so a fight is waited out.
            else if (bot->IsInCombat() && waited < LOGIN_WAIT_MS)
                return false;
            else
            {
                uint32 const tier = Outfit(bot, master->GetLevel(), *pending.spec);
                LOG_INFO("module", "TofuBotsAdjustments: class bot {} for {}: level {}, {}, gear tier {}.", bot->GetName(), master->GetName(), bot->GetLevel(), pending.spec->name, tier);
                AddResult(pending.master, "Class bots joined", pending.name, std::string(pending.spec->name) + ", gear tier " + std::to_string(tier) + " of 5");
            }
            return true;
        }
        if (own && !pending.onlineMs)
            pending.onlineMs = getMSTime();
        if (own && !pending.reinvited && getMSTimeDiff(pending.onlineMs, getMSTime()) > REINVITE_MS)
        {
            // Playerbots' own login invite skips a character whose old group is still there (his last main logged out of it), and the party exit then logs it out, so it leaves that group and is invited here.
            pending.reinvited = true;
            if (Group* old = bot->GetGroup(); old && old != group && !HasOtherPlayer(old, master))
                bot->RemoveFromGroup();
            if (!bot->GetGroup() && !GroupRefuses(master))
                QueueInvite(pending.master, guid);
        }
        if (waited < LOGIN_WAIT_MS)
            return false;
        // A class bot is of no use outside the group and nothing else would log it out.
        if (pending.spec && held)
            mgr->LogoutPlayerBot(guid);
        AddResult(pending.master, bot ? "Could not join your group" : "Could not log in", pending.name);
        return true;
    }

    // ---- Commands

    Player* Asker(ChatHandler* handler)
    {
        Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        return player && TofuBots::IsClientPlayer(player) ? player : nullptr;
    }
}

class TofuBotInvite_CommandScript : public CommandScript
{
public:
    TofuBotInvite_CommandScript() : CommandScript("TofuBotInvite_CommandScript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable inviteTable =
        {
            { "list", HandleList, SEC_PLAYER, Console::No },
            { "state", HandleState, SEC_PLAYER, Console::No },
            { "add", HandleAdd, SEC_PLAYER, Console::No },
            { "remove", HandleRemove, SEC_PLAYER, Console::No },
            { "class", HandleClass, SEC_PLAYER, Console::No },
        };
        static ChatCommandTable commandTable =
        {
            { "tofuinvite", inviteTable },
        };
        return commandTable;
    }

    static bool HandleList(ChatHandler* handler)
    {
        Player* player = Asker(handler);
        if (!player)
            return true;
        uint32 const now = getMSTime();
        auto const it = lastListMs.find(player->GetGUID());
        if (it != lastListMs.end() && getMSTimeDiff(it->second, now) < LIST_REPEAT_MS)
            return true;
        lastListMs[player->GetGUID()] = now;
        StartList(player);
        return true;
    }

    static bool HandleState(ChatHandler* handler)
    {
        if (Player* player = Asker(handler))
            SendState(player);
        return true;
    }

    static bool HandleAdd(ChatHandler* handler, std::string name)
    {
        if (Player* player = Asker(handler))
        {
            Add(player, std::move(name));
            SendState(player);
        }
        return true;
    }

    static bool HandleRemove(ChatHandler* handler, std::string name)
    {
        if (Player* player = Asker(handler))
        {
            Remove(player, std::move(name));
            SendState(player);
        }
        return true;
    }

    static bool HandleClass(ChatHandler* handler, std::string side, uint8 classId, std::string role)
    {
        Player* player = Asker(handler);
        if (player && (side == "a" || side == "h") && role.size() == 1 && classId < MAX_CLASSES)
            AddClassBot(player, side == "a", classId, role[0]);
        return true;
    }
};

class TofuBotInvite_WorldScript : public WorldScript
{
public:
    TofuBotInvite_WorldScript() : WorldScript("TofuBotInvite_WorldScript", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnStartup() override
    {
        LOG_INFO("module", "TofuBotsAdjustments: invite windows enabled (altbots of every player account; class bots by faction, class, and role with a random gear tier).");
    }

    void OnUpdate(uint32 diff) override
    {
        queries.ProcessReadyCallbacks();
        elapsed += diff;
        if (elapsed < CHECK_MS)
            return;
        elapsed = 0;
        std::unordered_set<ObjectGuid> settled;
        for (auto it = pendings.begin(); it != pendings.end();)
        {
            if (!Settle(it->first, it->second))
            {
                ++it;
                continue;
            }
            settled.insert(it->second.master);
            it = pendings.erase(it);
        }
        for (ObjectGuid guid : settled)
            if (Player* master = ObjectAccessor::FindConnectedPlayer(guid))
                SendState(master);
        FlushReports();
    }

private:
    uint32 elapsed = 0;
};

class TofuBotInvite_PlayerScript : public PlayerScript
{
public:
    TofuBotInvite_PlayerScript() : PlayerScript("TofuBotInvite_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (!TofuBots::IsClientPlayer(player))
            return;
        rosters.erase(player->GetGUID());
        lastListMs.erase(player->GetGUID());
        reports.erase(player->GetGUID());
    }
};

void AddSC_tofubots_invite()
{
    new TofuBotInvite_CommandScript();
    new TofuBotInvite_WorldScript();
    new TofuBotInvite_PlayerScript();
}
