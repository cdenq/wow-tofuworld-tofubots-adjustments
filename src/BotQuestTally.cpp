/*
 * mod-tofubots-adjustments, quest tally (Tofu Worldview): bookkeeping of a real player's quests against his own bots (altbots, class bots, and autonomous alts grouped with him; never random bots or selfbots), posted in the Playerbots channel (BotChannel.cpp).
 *
 * Rounds: when the master accepts, turns in, or abandons a quest, a round starts for the bots mod-autonomous-altbots' multibox acts on for him (TofuAutonomousAlt::MultiboxAltsOf: his own bots in his party or raid, any map). The tally only reports: multibox does every accept (after shares), turn-in, and abandon. Each bot that does the same says so (its own line), and when the round closes one summary line with the count of bots that did it out of the bots that could, plus a "Failed:" line naming the rest.
 *   accept    done when the bot has the quest (a share such as Jamba's, or multibox's accept fallback after Multibox.AcceptFallbackSeconds); failed with the reason when it still lacks it WaitSeconds after the fallback time.
 *   turn in   done when the bot no longer has the quest in its log (multibox turns it in and says "Turned in ..."); a bot that had turned it in before (today for a daily) is left out of the count and named in the summary's "had already turned it in"; failed when it never had it ("I never had ...") or still has it after WaitSeconds (multibox's own line already says why, so the tally adds none). The summary waits at least 2 s after the turn-in, so it comes after the bots' own lines.
 *   abandon   counts only bots that had the quest; done when it is gone from the log (multibox abandons it).
 *   qnpc      the master's bots walk to the quest giver he targeted, turn in and accept there (BotQuesting.cpp); done when the bot reports, failed when it gives up or after GiverTimeoutMs.
 * Bots whose class or race can never take the quest are left out of the count and named in the summary as such, unless the quest has listed class and faction copies (TofuQuestVersions, mod-autonomous-altbots' Multibox.QuestVersions): then the bot's own copy counts in its place (accepted, turned in, or abandoned), and the summary says how many bots did it with their own copy.
 *
 * qnpc rounds and the quest check use every own bot of his (TofuBots::IsOwnBot), as the qnpc and qsync commands do.
 *
 * Quest check (qsync): compares each own bot's quest log with the master's; a bot matches his quest only with that quest or an equivalent (the same title in the same zone, an Alliance and Horde pair of player_factionchange_quests, or a listed copy), in its log or turned in (a daily, weekly, or monthly this period); a bot whose class or race cannot take his quest works toward an equivalent it can take, else the line "<quest> cannot be taken by A, B (class or race)." names it; a chain step it needs is named as its own copy. For each quest he has that a bot lacks, it walks the chain backwards, one line per step, bots that share a step on one line: "<quest> not available for A, B. Requires <earlier quest>." down to the first quest the bots can act on: "<quest> available for A: pick it up from <giver> (<zone>).", "<quest> complete for A: turn it in to <giver> (<zone>).", "<quest> in progress for A: finish it.", or a last "not available" line that requires a level, room in the quest log, or names why it cannot be taken. Quests a bot has that he does not are listed as extra, one line for each set of bots with the same extras ("All N bots have quests you do not: ...", "A, B (2/N) have ...", "A has ..."); a step every checked bot shares (more than one) names "all N bots" instead of the names. Then "Quest check: x/y bots match your quest log."
 *
 * Hooks run on the master's map thread and only queue; rounds and checks run on the world thread at the top of every world update, when no map is updating.
 */

#include "BotQuestTally.h"

#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "Timer.h"

#include "ChatHelper.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"

#include "TofuQuestVersions.h"

#include "BotChannel.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    constexpr uint32 TURNIN_SUMMARY_DELAY_MS = 2000; // the turn-in summary waits this long, so the bots' own lines (multibox, stock talk to quest giver) come first
    constexpr uint32 CHECK_REPEAT_MS = 3000;      // one qsync check per master in this time, however many bots heard the command
    constexpr uint32 GIVER_TIMEOUT_MS = 45000;
    constexpr int MAX_CHAIN_DEPTH = 8;

    struct Settings
    {
        bool enable = false;
        uint32 waitMs = 5000;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.QuestTally.Enable", false);
        s.waitMs = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.QuestTally.WaitSeconds", 5), 1, 60) * IN_MILLISECONDS;
        settings = s;
    }

    enum class Kind
    {
        Accept,
        TurnIn,
        Abandon,
        Giver
    };

    enum class BotResult
    {
        Pending,
        Done,
        Failed,
        Excluded // class or race can never take the quest; not counted
    };

    struct BotEntry
    {
        ObjectGuid guid;
        std::string name;
        bool hadKnown = false; // turn in and abandon: whether "had" was read when the master's hook ran
        bool had = false;
        bool hadAtHook = false; // read at the master's hook (his map), before multibox could act
        bool alreadyDone = false; // turn in: excluded because it had turned the quest in before his turn-in
        uint32 ownQuestId = 0; // turn in and abandon: the bot's own class or faction copy of the round's quest (TofuQuestVersions), read once; 0 = his copy
        bool ownCopy = false; // done with its own copy
        BotResult result = BotResult::Pending;
    };

    struct Round
    {
        Kind kind = Kind::Accept;
        ObjectGuid master;
        uint32 questId = 0;
        uint32 startMs = 0;
        bool rosterFilled = false;
        std::vector<BotEntry> bots;
        // qnpc
        ObjectGuid giver;
        std::string giverName;
    };

    std::mutex lock;
    std::vector<Round> rounds;
    // qnpc: the master's open giver round (giver, start) and his bots' reports, kept apart from the rounds so a report never waits on the world thread.
    std::unordered_map<ObjectGuid, std::pair<ObjectGuid, uint32>> activeGivers;
    std::unordered_map<ObjectGuid, std::unordered_map<ObjectGuid, bool>> giverReports;
    std::vector<ObjectGuid> checkRequests;
    std::unordered_map<ObjectGuid, uint32> lastCheckMs;

    // ---------------------------------------------------------------- helpers

    // Every own bot of the master in his party or raid, on any map (qnpc and the quest check).
    std::vector<Player*> OwnBotsOf(Player* master)
    {
        std::vector<Player*> bots;
        Group* group = master ? master->GetGroup() : nullptr;
        if (!group)
            return bots;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == master || !member->IsInWorld() || !TofuBots::IsOwnBot(member))
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            if (memberAI && memberAI->GetMaster() == master)
                bots.push_back(member);
        }
        return bots;
    }

    // The bots a quest round counts: exactly those multibox accepts, turns in, and abandons for (any map).
    std::vector<Player*> RoundBotsOf(Player* master, Kind kind)
    {
        if (kind == Kind::Giver)
            return OwnBotsOf(master);
        return TofuAutonomousAlt::MultiboxAltsOf(master);
    }

    bool InLog(Player* player, uint32 questId)
    {
        return player->FindQuestSlot(questId) < MAX_QUEST_LOG_SIZE;
    }

    bool ClassOrRaceBlocks(Player* bot, Quest const* quest)
    {
        return !bot->SatisfyQuestClass(quest, false) || !bot->SatisfyQuestRace(quest, false);
    }

    std::string QuestLink(Quest const* quest)
    {
        return ChatHelper::FormatQuest(quest);
    }

    std::string QuestLink(uint32 questId)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        return quest ? QuestLink(quest) : "quest " + std::to_string(questId);
    }

    std::string ZoneOf(Quest const* quest)
    {
        if (quest->GetZoneOrSort() <= 0)
            return "";
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(static_cast<uint32>(quest->GetZoneOrSort()));
        return (area && area->area_name[0] && *area->area_name[0]) ? std::string(area->area_name[0]) : "";
    }

    // Quest givers and enders by quest, built once on the world thread from the core's relation maps (creature first, then object).
    struct Givers
    {
        std::unordered_map<uint32, uint32> startCreature, endCreature, startObject, endObject, startItem;
    };

    Givers const& GiverIndex()
    {
        static Givers index;
        static bool built = false;
        if (built)
            return index;
        built = true;
        for (auto const& [entry, questId] : *sObjectMgr->GetCreatureQuestRelationMap())
            index.startCreature.emplace(questId, entry);
        for (auto const& [entry, questId] : *sObjectMgr->GetCreatureQuestInvolvedRelationMap())
            index.endCreature.emplace(questId, entry);
        for (auto const& [entry, questId] : *sObjectMgr->GetGOQuestRelationMap())
            index.startObject.emplace(questId, entry);
        for (auto const& [entry, questId] : *sObjectMgr->GetGOQuestInvolvedRelationMap())
            index.endObject.emplace(questId, entry);
        for (auto const& [itemId, proto] : *sObjectMgr->GetItemTemplateStore())
            if (proto.StartQuest)
                index.startItem.emplace(proto.StartQuest, itemId);
        return index;
    }

    // " from <giver> (<zone>)" or " to <giver> (<zone>)"; empty when the quest has no known giver.
    std::string GiverText(Quest const* quest, bool starter)
    {
        Givers const& index = GiverIndex();
        uint32 const questId = quest->GetQuestId();
        std::string who;
        auto const& creatures = starter ? index.startCreature : index.endCreature;
        auto const& objects = starter ? index.startObject : index.endObject;
        if (auto it = creatures.find(questId); it != creatures.end())
        {
            if (CreatureTemplate const* proto = sObjectMgr->GetCreatureTemplate(it->second))
                who = proto->Name;
        }
        else if (auto it2 = objects.find(questId); it2 != objects.end())
        {
            if (GameObjectTemplate const* proto = sObjectMgr->GetGameObjectTemplate(it2->second))
                who = proto->name;
        }
        else if (starter)
        {
            if (auto it3 = index.startItem.find(questId); it3 != index.startItem.end())
                if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(it3->second))
                    return " (starts from " + ChatHelper::FormatItem(proto) + ")";
        }
        if (who.empty())
            return "";
        std::string const zone = ZoneOf(quest);
        return std::string(starter ? " from " : " to ") + who + (zone.empty() ? "" : " (" + zone + ")");
    }

    // Why the bot cannot take the quest now, as a few words.
    std::string BlockReason(Player* bot, Quest const* quest)
    {
        if (ClassOrRaceBlocks(bot, quest))
            return "wrong class or race";
        if (!bot->SatisfyQuestStatus(quest, false))
            return "already has it";
        if (bot->GetQuestRewardStatus(quest->GetQuestId()) && !quest->IsRepeatable())
            return "already turned it in";
        if (!bot->SatisfyQuestLevel(quest, false))
            return "needs level " + std::to_string(quest->GetMinLevel());
        if (!bot->SatisfyQuestPreviousQuest(quest, false))
            return "needs an earlier quest of the chain (whisper qsync)";
        if (!bot->SatisfyQuestExclusiveGroup(quest, false))
            return "did another quest of its group";
        if (!bot->SatisfyQuestNextChain(quest, false) || !bot->SatisfyQuestPrevChain(quest, false) || !bot->SatisfyQuestBreadcrumb(quest, false))
            return "past this part of the chain";
        if (!bot->SatisfyQuestSkill(quest, false))
            return "lacks the profession skill";
        if (!bot->SatisfyQuestReputation(quest, false))
            return "lacks the reputation";
        if (!bot->SatisfyQuestConditions(quest, false))
            return "does not meet its conditions";
        if (!bot->SatisfyQuestDay(quest, false) || !bot->SatisfyQuestWeek(quest, false) || !bot->SatisfyQuestMonth(quest, false) || !bot->SatisfyQuestSeasonal(quest, false))
            return "done for today";
        if (!bot->SatisfyQuestLog(false))
            return "quest log full";
        if (!bot->CanAddQuest(quest, false))
            return "no bag room for its item";
        return "cannot take it";
    }

    // ---------------------------------------------------------------- rounds

    BotEntry EntryFor(Player* bot)
    {
        BotEntry entry;
        entry.guid = bot->GetGUID();
        entry.name = bot->GetName();
        return entry;
    }

    void FillRoster(Round& round, Player* master)
    {
        if (round.rosterFilled)
            return;
        round.rosterFilled = true;
        for (Player* bot : RoundBotsOf(master, round.kind))
            round.bots.push_back(EntryFor(bot));
    }

    void QueueRound(Round round)
    {
        std::lock_guard<std::mutex> guard(lock);
        rounds.push_back(std::move(round));
    }

    // The master's hook (his map thread): reads "had" now for bots on his map, so a turn-in or abandon that multibox runs first does not hide it.
    void StartRound(Kind kind, Player* master, uint32 questId)
    {
        Round round;
        round.kind = kind;
        round.master = master->GetGUID();
        round.questId = questId;
        round.startMs = getMSTime();
        if (kind == Kind::TurnIn || kind == Kind::Abandon)
        {
            round.rosterFilled = true;
            Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
            for (Player* bot : RoundBotsOf(master, kind))
            {
                BotEntry entry = EntryFor(bot);
                if (bot->IsInMap(master))
                {
                    entry.hadKnown = true;
                    entry.hadAtHook = true;
                    entry.had = InLog(bot, questId);
                    if (!entry.had && quest)
                        if (Quest const* mine = TofuQuestVersions::Held(bot, quest))
                        {
                            entry.ownQuestId = mine->GetQuestId();
                            entry.had = true;
                        }
                }
                round.bots.push_back(entry);
            }
            if (round.bots.empty())
                return;
        }
        QueueRound(std::move(round));
    }

    // Turned in already: for good (not repeatable), or today, this week, or this month for a repeatable quest.
    bool TurnedInAlready(Player* bot, Quest const* quest)
    {
        return bot->GetQuestRewardStatus(quest->GetQuestId()) || (quest->IsDaily() && !bot->SatisfyQuestDay(quest, false)) || (quest->IsWeekly() && !bot->SatisfyQuestWeek(quest, false)) || (quest->IsMonthly() && !bot->SatisfyQuestMonth(quest, false));
    }

    // Updates one bot of a quest round; returns its line to say, if any. World thread.
    std::string Evaluate(Round& round, BotEntry& entry, Player* bot, Quest const* masterQuest, bool timeUp)
    {
        // The bot's own listed copy (TofuQuestVersions) stands in for his quest when its class or race cannot have his. An accept reads it at every tick (the copy it takes may change); a turn-in or abandon keeps the one read first.
        Quest const* quest = masterQuest;
        if (entry.ownQuestId)
            quest = sObjectMgr->GetQuestTemplate(entry.ownQuestId);
        else if (Quest const* mine = TofuQuestVersions::Mine(bot, masterQuest))
        {
            quest = mine;
            if (round.kind != Kind::Accept)
                entry.ownQuestId = mine->GetQuestId();
        }
        if (!quest)
            quest = masterQuest;
        entry.ownCopy = quest != masterQuest;
        uint32 const questId = quest->GetQuestId();
        if (!entry.hadKnown)
        {
            entry.hadKnown = true;
            entry.had = InLog(bot, questId);
        }
        switch (round.kind)
        {
            case Kind::Accept:
            {
                if (InLog(bot, questId) || (bot->GetQuestRewardStatus(questId) && !quest->IsRepeatable()))
                {
                    entry.result = BotResult::Done;
                    return "";
                }
                if (ClassOrRaceBlocks(bot, quest))
                {
                    entry.result = BotResult::Excluded;
                    return "";
                }
                if (timeUp)
                {
                    entry.result = BotResult::Failed;
                    return "Could not accept " + QuestLink(quest) + ": " + BlockReason(bot, quest) + ".";
                }
                return "";
            }
            case Kind::TurnIn:
            {
                if (!entry.had)
                {
                    if (ClassOrRaceBlocks(bot, quest))
                    {
                        entry.result = BotResult::Excluded;
                        return "";
                    }
                    if (TurnedInAlready(bot, quest))
                    {
                        // Read at a later tick on another map: multibox may have turned it in already, which counts.
                        if (!entry.hadAtHook)
                        {
                            entry.result = BotResult::Done;
                            return "";
                        }
                        // It was out of the log before his reward: turned in earlier (or by another path, which is a bug).
                        entry.result = BotResult::Excluded;
                        entry.alreadyDone = true;
                        LOG_INFO("module", "TofuBotsAdjustments: quest tally: {} had already turned in quest {} before its master's turn-in ({}).", bot->GetName(), questId, round.master.ToString());
                        return "";
                    }
                    entry.result = BotResult::Failed;
                    return "I never had " + QuestLink(quest) + " in my quest log, so I could not turn it in.";
                }
                if (!InLog(bot, questId))
                {
                    entry.result = BotResult::Done;
                    return "";
                }
                // Multibox already said why it kept the quest (gold, bags, items, a repeat limit), so no second line.
                if (timeUp)
                    entry.result = BotResult::Failed;
                return "";
            }
            case Kind::Abandon:
            {
                if (!entry.had)
                {
                    entry.result = BotResult::Excluded;
                    return "";
                }
                if (!InLog(bot, questId))
                {
                    entry.result = BotResult::Done;
                    return "Abandoned " + QuestLink(quest) + ".";
                }
                if (timeUp)
                {
                    entry.result = BotResult::Failed;
                    return "I could not abandon " + QuestLink(quest) + ".";
                }
                return "";
            }
            default:
                return "";
        }
    }

    void PostSummary(Round const& round, Player* master)
    {
        uint32 done = 0, counted = 0, excluded = 0, already = 0, ownCopies = 0;
        std::vector<std::string> failed;
        for (BotEntry const& entry : round.bots)
        {
            if (entry.result == BotResult::Excluded)
            {
                ++(entry.alreadyDone ? already : excluded);
                continue;
            }
            ++counted;
            if (entry.result == BotResult::Done)
            {
                ++done;
                if (entry.ownCopy)
                    ++ownCopies;
            }
            else
                failed.push_back(entry.name);
        }

        std::string verb;
        std::string what;
        switch (round.kind)
        {
            case Kind::Accept: verb = "Accepted "; break;
            case Kind::TurnIn: verb = "Turned in "; break;
            case Kind::Abandon: verb = "Abandoned "; break;
            case Kind::Giver: verb = "Quest giver "; break;
        }
        what = round.kind == Kind::Giver ? round.giverName : QuestLink(round.questId);

        std::string line;
        if (round.kind == Kind::Abandon && counted == 0)
            line = verb + what + ": none of your bots had it.";
        else
        {
            line = verb + what + ": " + std::to_string(done) + "/" + std::to_string(counted) + (round.kind == Kind::Giver ? " bots done." : ".");
            if (excluded && round.kind != Kind::Abandon)
                line += " " + std::to_string(excluded) + " cannot take it (class or race).";
            if (already)
                line += " " + std::to_string(already) + " had already turned it in.";
            if (ownCopies)
                line += " " + std::to_string(ownCopies) + (ownCopies == 1 ? " did it with its own version." : " did it with their own version.");
        }
        TofuBots::Channel::MasterLine(master, line);
        if (!failed.empty())
            for (std::string const& text : TofuBots::Channel::ListLines("Failed:", failed))
                TofuBots::Channel::MasterLine(master, text);
    }

    // Returns true when the round is over. World thread.
    bool ProcessRound(Round& round, uint32 now)
    {
        Player* master = ObjectAccessor::FindPlayer(round.master);
        if (!master || !master->IsInWorld())
            return true;
        FillRoster(round, master);
        if (round.bots.empty())
            return true;

        uint32 const elapsed = getMSTimeDiff(round.startMs, now);

        if (round.kind == Kind::Giver)
        {
            bool const timeUp = elapsed >= GIVER_TIMEOUT_MS;
            std::unordered_map<ObjectGuid, bool> reports;
            {
                std::lock_guard<std::mutex> guard(lock);
                reports = giverReports[round.master];
            }
            bool open = false;
            for (BotEntry& entry : round.bots)
            {
                if (entry.result != BotResult::Pending)
                    continue;
                auto it = reports.find(entry.guid);
                if (it != reports.end())
                    entry.result = it->second ? BotResult::Done : BotResult::Failed;
                else if (timeUp)
                    entry.result = BotResult::Failed;
                else
                    open = true;
            }
            if (open)
                return false;
            PostSummary(round, master);
            return true;
        }

        Quest const* quest = sObjectMgr->GetQuestTemplate(round.questId);
        if (!quest)
            return true;

        // An accept waits for multibox's accept fallback too (0 when that is off).
        bool const timeUp = elapsed >= settings.waitMs + (round.kind == Kind::Accept ? TofuAutonomousAlt::MultiboxAcceptFallbackMs() : 0);
        bool open = false;
        for (BotEntry& entry : round.bots)
        {
            if (entry.result != BotResult::Pending)
                continue;
            Player* bot = ObjectAccessor::FindPlayer(entry.guid);
            if (!bot || !bot->IsInWorld())
            {
                entry.result = BotResult::Failed;
                continue;
            }
            std::string const line = Evaluate(round, entry, bot, quest, timeUp);
            if (!line.empty())
                TofuBots::Channel::BotLine(bot, master, line);
            if (entry.result == BotResult::Pending)
                open = true;
        }
        if (open)
            return false;
        if (round.kind == Kind::TurnIn && elapsed < TURNIN_SUMMARY_DELAY_MS)
            return false;
        PostSummary(round, master);
        return true;
    }

    // ---------------------------------------------------------------- quest check (qsync)

    // The earlier quest of the chain the bot should work on: one he turned in or holds first, else the first one listed.
    Quest const* PickPrevious(Player* bot, Player* master, Quest const* quest)
    {
        Quest const* fallback = nullptr;
        for (int32 id : quest->prevQuests)
        {
            uint32 const prevId = static_cast<uint32>(std::abs(id));
            Quest const* prev = sObjectMgr->GetQuestTemplate(prevId);
            if (!prev)
                continue;
            bool const mastersStep = master->GetQuestRewardStatus(prevId) || InLog(master, prevId);
            // A step the bot cannot have for class or race: its own listed copy (TofuQuestVersions), else skip it.
            if (ClassOrRaceBlocks(bot, prev))
            {
                prev = TofuQuestVersions::Mine(bot, prev);
                if (!prev)
                    continue;
            }
            uint32 const stepId = prev->GetQuestId();
            if (id > 0 && bot->IsQuestRewarded(stepId))
                continue;
            if (InLog(bot, stepId))
                return prev;
            if (mastersStep)
                return prev;
            if (!fallback)
                fallback = prev;
        }
        return fallback;
    }

    // One line of the quest check: a quest of a bot's chain and what it needs, or what the bot can do with it.
    enum class LinkKind
    {
        NotAvailable, // needs: "Requires <quest>." or "Requires level 20." and the like
        PickUp,       // the bot can take it now
        TurnIn,       // the bot holds it complete
        Finish,       // the bot holds it, not complete
        CannotTake    // the bot's class or race can never take it, and no equivalent fits the bot
    };

    struct Link
    {
        LinkKind kind = LinkKind::NotAvailable;
        uint32 questId = 0;
        std::string needs;
    };

    // The bot's chain from a quest of the master's log it lacks, backwards through the quests it requires, until a quest the bot holds or can act on (at most MAX_CHAIN_DEPTH steps back).
    std::vector<Link> ChainFor(Player* bot, Player* master, Quest const* quest)
    {
        std::vector<Link> links;
        Quest const* current = quest;
        for (int depth = 0; current && depth <= MAX_CHAIN_DEPTH; ++depth)
        {
            uint32 const questId = current->GetQuestId();
            if (depth > 0 && InLog(bot, questId))
            {
                links.push_back({ bot->GetQuestStatus(questId) == QUEST_STATUS_COMPLETE ? LinkKind::TurnIn : LinkKind::Finish, questId, "" });
                break;
            }
            if (!bot->SatisfyQuestPreviousQuest(current, false))
            {
                Quest const* prev = PickPrevious(bot, master, current);
                links.push_back({ LinkKind::NotAvailable, questId, prev ? "Requires " + QuestLink(prev) + "." : "Requires an earlier quest of its chain." });
                current = prev;
                continue;
            }
            if (!bot->SatisfyQuestLevel(current, false))
                links.push_back({ LinkKind::NotAvailable, questId, "Requires level " + std::to_string(current->GetMinLevel()) + "." });
            else if (!bot->SatisfyQuestLog(false))
                links.push_back({ LinkKind::NotAvailable, questId, "Requires room in the quest log." });
            else if (bot->CanTakeQuest(current, false))
                links.push_back({ LinkKind::PickUp, questId, "" });
            else
                links.push_back({ LinkKind::NotAvailable, questId, "Cannot take it: " + BlockReason(bot, current) + "." });
            break;
        }
        return links;
    }

    // "<quest> not available for A, B. Requires <quest>." and the like, the names split over lines that fit in one chat message; when every checked bot (more than one) shares the step, "all N bots" replaces the names.
    std::vector<std::string> LinkLines(Link const& link, std::vector<std::string> const& names, std::size_t botCount)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(link.questId);
        std::string const questText = quest ? QuestLink(quest) : QuestLink(link.questId);
        std::string head;
        std::string tail;
        switch (link.kind)
        {
            case LinkKind::NotAvailable:
                head = questText + " not available for ";
                tail = ". " + link.needs;
                break;
            case LinkKind::PickUp:
                head = questText + " available for ";
                tail = ": pick it up" + (quest ? GiverText(quest, true) : std::string()) + ".";
                break;
            case LinkKind::TurnIn:
                head = questText + " complete for ";
                tail = ": turn it in" + (quest ? GiverText(quest, false) : std::string()) + ".";
                break;
            case LinkKind::Finish:
                head = questText + " in progress for ";
                tail = ": finish it.";
                break;
            case LinkKind::CannotTake:
                head = questText + " cannot be taken by ";
                tail = " (class or race).";
                break;
        }
        std::vector<std::string> lines;
        if (botCount > 1 && names.size() == botCount)
        {
            lines.push_back(head + "all " + std::to_string(botCount) + " bots" + tail);
            return lines;
        }
        std::string list;
        for (std::string const& name : names)
        {
            std::string const piece = list.empty() ? name : ", " + name;
            if (!list.empty() && head.size() + list.size() + piece.size() + tail.size() > 240)
            {
                lines.push_back(head + list + tail);
                list = name;
                continue;
            }
            list += piece;
        }
        if (!list.empty())
            lines.push_back(head + list + tail);
        return lines;
    }

    // Equivalent quests for the quest check: the same title in the same zone or sort (LogTitle and QuestSortID; class, race, giver, and faction copies such as the Argent Tournament valiant and champion dailies), the Alliance and Horde pairs of player_factionchange_quests, and the listed copies of TofuQuestVersions. Built once on the world thread (qsync runs there).
    constexpr std::size_t MAX_SAME_TITLE_GROUP = 16; // larger same-title groups are generic or placeholder titles, not copies of one quest

    // One quest names the other as its previous, next, or follow-up quest: steps of one chain that share a title, not copies.
    bool ChainLinked(uint32 a, uint32 b)
    {
        auto links = [](Quest const* quest, uint32 otherId)
        {
            return quest && (uint32(std::abs(quest->GetPrevQuestId())) == otherId || quest->GetNextQuestId() == otherId || quest->GetNextQuestInChain() == otherId);
        };
        return links(sObjectMgr->GetQuestTemplate(a), b) || links(sObjectMgr->GetQuestTemplate(b), a);
    }

    std::unordered_map<uint32, std::vector<uint32>> const& SameTitleIndex()
    {
        static std::unordered_map<uint32, std::vector<uint32>> index;
        static std::once_flag built;
        std::call_once(built, []()
        {
            std::map<std::pair<std::string, int32>, std::vector<uint32>> groups;
            for (auto const& [questId, quest] : sObjectMgr->GetQuestTemplates())
            {
                std::string const& title = quest->GetTitle();
                if (title.empty() || title[0] == '<' || title.find("[PH]") != std::string::npos)
                    continue;
                groups[{ title, quest->GetZoneOrSort() }].push_back(questId);
            }
            for (auto const& [key, ids] : groups)
            {
                if (ids.size() < 2 || ids.size() > MAX_SAME_TITLE_GROUP)
                    continue;
                for (uint32 questId : ids)
                    for (uint32 otherId : ids)
                        if (otherId != questId && !ChainLinked(questId, otherId))
                            index[questId].push_back(otherId);
            }
            for (auto const& [allianceId, hordeId] : sObjectMgr->FactionChangeQuests)
            {
                index[allianceId].push_back(hordeId);
                index[hordeId].push_back(allianceId);
            }
            LOG_INFO("module", "TofuBotsAdjustments: quest check found {} quest(s) with an equivalent (same title and zone, or an Alliance and Horde pair).", index.size());
        });
        return index;
    }

    std::vector<uint32> EquivalentsOf(uint32 questId)
    {
        std::vector<uint32> result;
        auto add = [&result, questId](uint32 otherId)
        {
            if (otherId != questId && std::find(result.begin(), result.end(), otherId) == result.end())
                result.push_back(otherId);
        };
        for (uint32 otherId : TofuQuestVersions::Others(questId))
            add(otherId);
        auto const& index = SameTitleIndex();
        auto const found = index.find(questId);
        if (found != index.end())
            for (uint32 otherId : found->second)
                add(otherId);
        return result;
    }

    // The bot has the quest for the quest check: in its log, turned in (not repeatable), or a daily, weekly, or monthly it turned in this period.
    bool HasForCheck(Player* bot, Quest const* quest)
    {
        uint32 const questId = quest->GetQuestId();
        if (InLog(bot, questId) || (bot->GetQuestRewardStatus(questId) && !quest->IsRepeatable()))
            return true;
        return (quest->IsDaily() && !bot->SatisfyQuestDay(quest, false)) || (quest->IsWeekly() && !bot->SatisfyQuestWeek(quest, false)) || (quest->IsMonthly() && !bot->SatisfyQuestMonth(quest, false));
    }

    // The quest the bot should work toward in place of one its class or race can never take: its listed copy (TofuQuestVersions), else an equivalent whose class and race it meets, one it can take now first. nullptr when none fits.
    Quest const* EquivalentForBot(Player* bot, Quest const* quest)
    {
        if (Quest const* mine = TofuQuestVersions::Mine(bot, quest))
            return mine;
        Quest const* fallback = nullptr;
        for (uint32 otherId : EquivalentsOf(quest->GetQuestId()))
        {
            Quest const* other = sObjectMgr->GetQuestTemplate(otherId);
            if (!other || ClassOrRaceBlocks(bot, other))
                continue;
            if (bot->CanTakeQuest(other, false))
                return other;
            if (!fallback)
                fallback = other;
        }
        return fallback;
    }

    void RunCheck(Player* master)
    {
        std::vector<Player*> const bots = OwnBotsOf(master);
        if (bots.empty())
        {
            TofuBots::Channel::MasterLine(master, "Quest check: none of your bots is in your group.");
            return;
        }

        std::vector<Quest const*> mine;
        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
            if (uint32 const questId = master->GetQuestSlotQuestId(slot))
                if (Quest const* quest = sObjectMgr->GetQuestTemplate(questId))
                    mine.push_back(quest);

        // Each line of the chains (kind, quest, needs) -> bots, in the order found, so a link several bots or quests share is printed once.
        std::vector<std::pair<Link, std::vector<std::string>>> gaps;
        auto addLink = [&gaps](Link const& link, std::string const& botName)
        {
            for (auto& [key, names] : gaps)
                if (key.kind == link.kind && key.questId == link.questId && key.needs == link.needs)
                {
                    if (std::find(names.begin(), names.end(), botName) == names.end())
                        names.push_back(botName);
                    return;
                }
            gaps.push_back({ link, { botName } });
        };

        uint32 matching = 0;
        std::vector<std::pair<std::string, std::vector<std::string>>> extras;
        for (Player* bot : bots)
        {
            bool match = true;
            for (Quest const* quest : mine)
            {
                // A match is his exact quest or an equivalent (EquivalentsOf), held or turned in; nothing else, whatever the bot's class or race.
                if (HasForCheck(bot, quest))
                    continue;
                bool hasEquivalent = false;
                for (uint32 otherId : EquivalentsOf(quest->GetQuestId()))
                    if (Quest const* other = sObjectMgr->GetQuestTemplate(otherId))
                        if (HasForCheck(bot, other))
                        {
                            hasEquivalent = true;
                            break;
                        }
                if (hasEquivalent)
                    continue;
                match = false;
                Quest const* target = quest;
                if (ClassOrRaceBlocks(bot, quest))
                {
                    target = EquivalentForBot(bot, quest);
                    if (!target)
                    {
                        addLink({ LinkKind::CannotTake, quest->GetQuestId(), "" }, bot->GetName());
                        continue;
                    }
                }
                for (Link const& link : ChainFor(bot, master, target))
                    addLink(link, bot->GetName());
            }
            std::vector<std::string> extra;
            for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
            {
                uint32 const questId = bot->GetQuestSlotQuestId(slot);
                if (!questId || InLog(master, questId))
                    continue;
                Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
                if (!quest)
                    continue;
                // The bot's equivalent of a quest in his log is not an extra.
                bool mastersCopyInLog = false;
                bool mastersCopyTurnedIn = master->GetQuestRewardStatus(questId);
                for (uint32 otherId : EquivalentsOf(questId))
                {
                    mastersCopyInLog = mastersCopyInLog || InLog(master, otherId);
                    mastersCopyTurnedIn = mastersCopyTurnedIn || master->GetQuestRewardStatus(otherId);
                }
                if (mastersCopyInLog)
                    continue;
                std::string text = QuestLink(quest);
                if (mastersCopyTurnedIn)
                    text += bot->GetQuestStatus(questId) == QUEST_STATUS_COMPLETE ? " (you turned it in; turn in" + GiverText(quest, false) + ")" : " (you turned it in)";
                extra.push_back(text);
            }
            if (!extra.empty())
            {
                match = false;
                extras.push_back({ bot->GetName(), extra });
            }
            if (match)
                ++matching;
        }

        for (auto const& [link, names] : gaps)
            for (std::string const& text : LinkLines(link, names, bots.size()))
                TofuBots::Channel::MasterLine(master, text);

        // Bots with the same extra quests share one line: "All N bots have ...", "A, B (2/N) have ...", or "A has ...".
        std::vector<std::pair<std::vector<std::string>, std::vector<std::string>>> extraGroups; // sorted quest texts, bot names
        for (auto& entry : extras)
        {
            std::vector<std::string>& quests = entry.second;
            std::sort(quests.begin(), quests.end());
            auto group = std::find_if(extraGroups.begin(), extraGroups.end(), [&quests](auto const& known) { return known.first == quests; });
            if (group == extraGroups.end())
                extraGroups.push_back({ quests, { entry.first } });
            else
                group->second.push_back(entry.first);
        }
        for (auto const& [quests, names] : extraGroups)
        {
            std::string prefix;
            if (names.size() == 1)
                prefix = names.front() + " has quests you do not:";
            else if (names.size() == bots.size())
                prefix = "All " + std::to_string(names.size()) + " bots have quests you do not:";
            else
            {
                for (std::string const& name : names)
                    prefix += (prefix.empty() ? "" : ", ") + name;
                prefix += " (" + std::to_string(names.size()) + "/" + std::to_string(bots.size()) + ") have quests you do not:";
            }
            for (std::string const& text : TofuBots::Channel::ListLines(prefix, quests))
                TofuBots::Channel::MasterLine(master, text);
        }

        TofuBots::Channel::MasterLine(master, "Quest check: " + std::to_string(matching) + "/" + std::to_string(bots.size()) + " bots match your quest log.");
    }

    void ProcessChecks(uint32 now)
    {
        std::vector<ObjectGuid> requests;
        {
            std::lock_guard<std::mutex> guard(lock);
            requests.swap(checkRequests);
        }
        for (ObjectGuid guid : requests)
        {
            auto it = lastCheckMs.find(guid);
            if (it != lastCheckMs.end() && getMSTimeDiff(it->second, now) < CHECK_REPEAT_MS)
                continue;
            lastCheckMs[guid] = now;
            Player* master = ObjectAccessor::FindPlayer(guid);
            if (master && master->IsInWorld())
                RunCheck(master);
        }
        if (lastCheckMs.size() > 256)
            for (auto it = lastCheckMs.begin(); it != lastCheckMs.end();)
                it = getMSTimeDiff(it->second, now) >= CHECK_REPEAT_MS ? lastCheckMs.erase(it) : std::next(it);
    }

    // A real player playing through a client, in a group: his quest events start rounds.
    bool IsTalliedMaster(Player* player)
    {
        return settings.enable && TofuBots::IsClientPlayer(player) && player->GetGroup();
    }
}

namespace TofuBots::QuestTally
{
    bool Enabled()
    {
        return settings.enable;
    }

    void RequestCheck(Player* master)
    {
        if (!settings.enable || !master)
            return;
        std::lock_guard<std::mutex> guard(lock);
        checkRequests.push_back(master->GetGUID());
    }

    void StartGiverRound(Player* master, ObjectGuid giver, std::string const& giverName)
    {
        if (!settings.enable || !master)
            return;
        ObjectGuid const guid = master->GetGUID();
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(lock);
        auto it = activeGivers.find(guid);
        if (it != activeGivers.end() && it->second.first == giver && getMSTimeDiff(it->second.second, now) < GIVER_TIMEOUT_MS)
            return;
        activeGivers[guid] = { giver, now };
        giverReports[guid].clear();
        Round round;
        round.kind = Kind::Giver;
        round.master = guid;
        round.startMs = now;
        round.giver = giver;
        round.giverName = giverName;
        rounds.push_back(std::move(round));
    }

    void ReportGiver(Player* master, Player* bot, bool ok)
    {
        if (!settings.enable || !master || !bot)
            return;
        std::lock_guard<std::mutex> guard(lock);
        giverReports[master->GetGUID()].emplace(bot->GetGUID(), ok);
    }

    uint32 GiverTimeoutMs()
    {
        return GIVER_TIMEOUT_MS;
    }

    bool MasterWants(Player* master, uint32 questId)
    {
        return TofuQuestVersions::MasterHasAny(master, questId);
    }
}

class TofuBotQuestTally_WorldScript : public WorldScript
{
public:
    TofuBotQuestTally_WorldScript() : WorldScript("TofuBotQuestTally_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnStartup() override
    {
        LOG_INFO("module", "TofuBotsAdjustments: quest tally {} (wait {} s; accepts, turn-ins, and abandons by mod-autonomous-altbots multibox).", settings.enable ? "enabled" : "disabled", settings.waitMs / IN_MILLISECONDS);
    }

    // World thread, no map updating: rounds may read and change bots on any map.
    void OnUpdate(uint32 /*diff*/) override
    {
        uint32 const now = getMSTime();
        ProcessChecks(now);

        std::vector<Round> work;
        {
            std::lock_guard<std::mutex> guard(lock);
            if (rounds.empty())
                return;
            work.swap(rounds);
        }
        std::vector<Round> keep;
        std::vector<ObjectGuid> closedGivers;
        for (Round& round : work)
        {
            if (!ProcessRound(round, now))
                keep.push_back(std::move(round));
            else if (round.kind == Kind::Giver)
                closedGivers.push_back(round.master);
        }
        std::lock_guard<std::mutex> guard(lock);
        for (ObjectGuid master : closedGivers)
        {
            // A newer round for the same master (another giver) keeps its entry.
            auto it = activeGivers.find(master);
            bool newer = false;
            for (Round const& queued : rounds)
                if (queued.kind == Kind::Giver && queued.master == master)
                    newer = true;
            if (!newer && it != activeGivers.end())
            {
                activeGivers.erase(it);
                giverReports.erase(master);
            }
        }
        // Rounds queued while this tick ran come after the ones still open.
        for (Round& round : rounds)
            keep.push_back(std::move(round));
        rounds.swap(keep);
    }
};

class TofuBotQuestTally_PlayerScript : public PlayerScript
{
public:
    TofuBotQuestTally_PlayerScript() : PlayerScript("TofuBotQuestTally_PlayerScript", { PLAYERHOOK_ON_PLAYER_QUEST_ACCEPT, PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST, PLAYERHOOK_ON_QUEST_ABANDON }) {}

    // Map thread of the master. Also fires for bots (shares, the multibox accept fallback); those are not tallied masters.
    void OnPlayerQuestAccept(Player* player, Quest const* quest) override
    {
        if (quest && IsTalliedMaster(player))
            StartRound(Kind::Accept, player, quest->GetQuestId());
    }

    void OnPlayerCompleteQuest(Player* player, Quest const* quest) override
    {
        if (quest && IsTalliedMaster(player))
            StartRound(Kind::TurnIn, player, quest->GetQuestId());
    }

    void OnPlayerQuestAbandon(Player* player, uint32 questId) override
    {
        if (IsTalliedMaster(player))
            StartRound(Kind::Abandon, player, questId);
    }
};

void AddSC_tofubots_quest_tally()
{
    new TofuBotQuestTally_WorldScript();
    new TofuBotQuestTally_PlayerScript();
}
