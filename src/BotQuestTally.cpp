/*
 * mod-tofubots-adjustments, quest tally (Tofu Worldview): bookkeeping of a real player's quests against his own bots (altbots, class bots, and autonomous alts grouped with him; never random bots or selfbots), posted in the Playerbots channel (BotChannel.cpp).
 *
 * Rounds: when the master shares, accepts, turns in, or abandons a quest, a round starts for his bots (a share: every own bot in his group, TofuBots::IsOwnBot; the rest: the bots mod-autonomous-altbots' multibox acts on for him, TofuAutonomousAlt::MultiboxAltsOf, his own bots in his party or raid, any map). The tally only reports: multibox does every accept (after shares), turn-in, and abandon. Reports follow the report standard (playerbots fork TofuBotReport.h; claude/reference/bot-reports.md): while a round is open its quest is an open event (TofuBotReport::Open), so every line a bot says about it is held back by the channel and written to Server.log; when the round closes one summary posts: "<Action> <quest>: <done>/<eligible> bots: <names>." ("all <n> bots" when all did it), then one line per other result with its bots, results other modules left (multibox: why a turn-in failed, its equipped upgrades) included.
 *   share     done when the bot accepted the quest while the round was open (its own accept hook); a bot that already held it is outside the count ("Already had it"); failed with the reason after WaitSeconds. Started from the master's CMSG_PUSHQUESTTOPARTY (the channel's packet watch), skipped while an accept or share round for that quest is open (multibox and Jamba share right after an accept).
 *   accept    done when the bot has the quest (a share such as Jamba's, or multibox's accept fallback after Multibox.AcceptFallbackSeconds); failed with the reason when it still lacks it WaitSeconds after the fallback time.
 *   turn in   done when the bot no longer has the quest in its log (multibox turns it in); a bot that had turned it in before (today for a daily) is outside the count ("Already turned it in earlier"); failed when it never had it ("Never had it") or still has it after WaitSeconds (with multibox's reason, else "Not turned in").
 *   abandon   counts only bots that had the quest ("Did not have it" for the others, outside the count); done when it is gone from the log (multibox abandons it).
 *   qnpc      the master's bots walk to the quest giver he targeted, turn in and accept there (BotQuesting.cpp); done when the bot reports, with what it did as lines of the summary ("Turned in <quest>: a, b."), failed with its reason when it gives up or after GiverTimeoutMs.
 * Bots whose class or race can never take the quest are left out of the count and named in the summary as such, unless the quest has listed class and faction copies (TofuQuestVersions, mod-autonomous-altbots' Multibox.QuestVersions): then the bot's own copy counts in its place (accepted, turned in, or abandoned), and the summary says how many bots did it with their own copy.
 *
 * qnpc rounds and the quest check use every own bot of his (TofuBots::IsOwnBot), as the qnpc and qsync commands do.
 *
 * Quest check (qsync): compares each own bot's quest log with the master's; a bot matches his quest only with that quest or an equivalent (the same title in the same zone, an Alliance and Horde pair of player_factionchange_quests, or a listed copy), in its log or turned in (a daily, weekly, or monthly this period); a bot whose class or race cannot take his quest works toward an equivalent it can take, else it is named under "<quest> cannot be taken (class or race)"; a chain step it needs is named as its own copy. The report follows the report standard: first "Checked quests: x/y bots match your quest log: A, B." ("all N bots match ..." when all do), then for each quest he has that bots lack, the chain walked backwards, one line per step with its bots: "<quest> not available, requires <earlier quest>: A, B." down to the first quest they can act on: "<quest> available, pick it up from <giver> (<zone>): A.", "<quest> complete, turn it in to <giver> (<zone>): A.", "<quest> in progress, finish it: A.", or a last "not available" line that requires a level, room in the quest log, or names why it cannot be taken; then one line per quest bots have that he does not: "<quest> not in your log: A, B." ("all N bots" when every checked bot, more than one, shares a line).
 *
 * Hard sync (qhard): each bot drops every quest in its log and on its hidden quest shelf, then takes every quest of the master's log and shelf it can (CanTakeQuest; its own class or race copy where his is not for it), with his kill, object, and player-kill counts and the quest items he holds (made up for it). Whispered "qhard" syncs that bot, "qhard all" every own bot in his group; requests within HARD_SYNC_GATHER_MS make one run with one report: "Hard synced, took all <n> of your quests: x/y bots: A, B." ("all N bots."), one line per quest not taken with why and its bots ("<quest> not taken, <why>: A."), most bots first, then "Quests dropped: A (n), B (n)."
 *
 * Shelf mirror (mod-tofu-quest-shelf's listener, while QuestTally.Enable is 1): when the master shelves a quest, his multibox alts shelve their copy (with its progress) instead of abandoning it; when he takes one back, they take theirs back; when he drops one from his shelf, they drop theirs. "Shelved <quest>: x/y bots: A, B." counts the alts that had it, with a line per reason for the rest.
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

#include "TofuBotReport.h"
#include "TofuQuestShelf.h"
#include "TofuQuestVersions.h"

#include "BotChannel.h"
#include "TofuBotsCommon.h"

#include <unordered_set>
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
    constexpr uint32 HARD_SYNC_GATHER_MS = 2000;  // qhard: bots that hear one party command within this time sync in one run
    constexpr uint32 HARD_SYNC_REPEAT_MS = 5000;  // qhard: requests this soon after a run are dropped (late hearers of the same command)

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
        Giver,
        Share // the master shared a quest he holds (his CMSG_PUSHQUESTTOPARTY, seen by the channel's packet watch)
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
        std::string reason; // why it failed, a short result phrase (TofuBotReport)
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
    struct GiverReport
    {
        bool ok = false;
        std::vector<std::string> labels; // done: what it did there (notes); failed: why (first label)
    };
    std::unordered_map<ObjectGuid, std::unordered_map<ObjectGuid, GiverReport>> giverReports;

    // Quest rounds not yet posted (master, quest, kind), for the share check from the network thread, and the bots that accepted a shared quest while its share round was open.
    struct OpenRound
    {
        ObjectGuid master;
        uint32 questId = 0;
        Kind kind = Kind::Accept;
    };
    std::vector<OpenRound> openRounds;
    std::map<std::pair<ObjectGuid, uint32>, std::unordered_set<ObjectGuid>> shareAccepts;
    std::vector<ObjectGuid> checkRequests;
    std::unordered_map<ObjectGuid, uint32> lastCheckMs;

    // qhard: per master, the bots that asked (or all of his bots) and when the first asked; and when his last run was.
    struct HardSyncRequest
    {
        uint32 firstMs = 0;
        bool all = false;
        std::vector<ObjectGuid> bots;
    };
    std::unordered_map<ObjectGuid, HardSyncRequest> hardSyncRequests;
    std::unordered_map<ObjectGuid, uint32> lastHardSyncMs;

    // Shelf mirror: the master's shelf changes, queued on his map thread for the world thread.
    struct ShelfEvent
    {
        ObjectGuid master;
        uint32 questId = 0;
        TofuQuestShelf::Event event = TofuQuestShelf::Event::Shelved;
    };
    std::vector<ShelfEvent> shelfEvents;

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
        if (kind == Kind::Giver || kind == Kind::Share)
            return OwnBotsOf(master);
        return TofuAutonomousAlt::MultiboxAltsOf(master);
    }

    bool InLog(Player* player, uint32 questId)
    {
        return player->FindQuestSlot(questId) < MAX_QUEST_LOG_SIZE;
    }

    // In the log or on the quest shelf (mod-tofu-quest-shelf): a shelved quest keeps its status and has no log slot.
    bool Holds(Player* player, uint32 questId)
    {
        QuestStatus const status = player->GetQuestStatus(questId);
        return status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_COMPLETE || status == QUEST_STATUS_FAILED;
    }

    // A turn-in takes shelved quests too (multibox); an abandon only the ones in the log.
    bool HadFor(Kind kind, Player* bot, uint32 questId)
    {
        return kind == Kind::TurnIn ? Holds(bot, questId) : InLog(bot, questId);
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
            return bot->FindQuestSlot(quest->GetQuestId()) < MAX_QUEST_LOG_SIZE ? "already has it" : "on its quest shelf";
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

    // How long an open quest round holds back its bots' own lines: past the round's longest wait, and a little after it posts.
    constexpr uint32 HOLD_AFTER_POST_MS = 3000;

    uint32 HoldMs()
    {
        return settings.waitMs + TofuAutonomousAlt::MultiboxAcceptFallbackMs() + 10000;
    }

    void QueueRound(Round round)
    {
        if (round.kind != Kind::Giver)
            TofuBotReport::Open(round.master, TofuBotReport::QuestKey(round.questId), HoldMs());
        std::lock_guard<std::mutex> guard(lock);
        if (round.kind != Kind::Giver)
            openRounds.push_back({ round.master, round.questId, round.kind });
        rounds.push_back(std::move(round));
    }

    // The round posted: its bots' late lines are held a little longer, then pass again. World thread.
    void EndRound(Round const& round)
    {
        if (round.kind == Kind::Giver)
            return;
        TofuBotReport::Open(round.master, TofuBotReport::QuestKey(round.questId), HOLD_AFTER_POST_MS);
        std::lock_guard<std::mutex> guard(lock);
        auto it = std::find_if(openRounds.begin(), openRounds.end(), [&round](OpenRound const& open) { return open.master == round.master && open.questId == round.questId && open.kind == round.kind; });
        if (it != openRounds.end())
            openRounds.erase(it);
        if (round.kind == Kind::Share)
            shareAccepts.erase({ round.master, round.questId });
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
                    entry.had = HadFor(kind, bot, questId);
                    if (!entry.had && quest)
                        if (Quest const* mine = TofuQuestVersions::Held(bot, quest); mine && HadFor(kind, bot, mine->GetQuestId()))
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

    // Updates one bot of a quest round. Its result goes into the summary (no line of its own); returns "" always. World thread.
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
            entry.had = HadFor(round.kind, bot, questId);
        }
        switch (round.kind)
        {
            case Kind::Share:
            {
                bool accepted;
                {
                    std::lock_guard<std::mutex> guard(lock);
                    auto it = shareAccepts.find({ round.master, round.questId });
                    accepted = it != shareAccepts.end() && it->second.count(entry.guid);
                }
                if (accepted)
                {
                    entry.result = BotResult::Done;
                    return "";
                }
                if (ClassOrRaceBlocks(bot, quest))
                {
                    entry.result = BotResult::Excluded;
                    return "";
                }
                if (!timeUp)
                    return "";
                if (InLog(bot, questId))
                {
                    entry.result = BotResult::Excluded;
                    entry.reason = "Already had it";
                    return "";
                }
                entry.result = BotResult::Failed;
                entry.reason = BlockReason(bot, quest);
                return "";
            }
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
                    entry.reason = BlockReason(bot, quest);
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
                    entry.reason = "Never had it";
                    return "";
                }
                if (!Holds(bot, questId))
                {
                    entry.result = BotResult::Done;
                    return "";
                }
                // Multibox leaves why it kept the quest (gold, bags, items, a repeat limit) in the report; else this one.
                if (timeUp)
                {
                    entry.result = BotResult::Failed;
                    entry.reason = "Not turned in";
                }
                return "";
            }
            case Kind::Abandon:
            {
                if (!entry.had)
                {
                    entry.result = BotResult::Excluded;
                    entry.reason = "Did not have it";
                    return "";
                }
                if (!InLog(bot, questId))
                {
                    entry.result = BotResult::Done;
                    return "";
                }
                if (timeUp)
                {
                    entry.result = BotResult::Failed;
                    entry.reason = "Could not abandon it";
                }
                return "";
            }
            default:
                return "";
        }
    }

    // The round's summary in the report standard (TofuBotReport::Format): results left by other modules (multibox's reasons and upgrade notes) win over the tally's own reading for a bot that did not get it done.
    void PostSummary(Round const& round, Player* master)
    {
        std::vector<TofuBotReport::BotResult> left;
        std::vector<TofuBotReport::Note> notes;
        if (round.kind != Kind::Giver)
            TofuBotReport::Take(round.master, TofuBotReport::QuestKey(round.questId), left, notes);

        std::vector<TofuBotReport::BotResult> results;
        uint32 counted = 0;
        for (BotEntry const& entry : round.bots)
        {
            TofuBotReport::BotResult r;
            r.bot = entry.name;
            if (entry.result == BotResult::Excluded)
            {
                r.counted = false;
                r.result = entry.alreadyDone ? "Already turned it in earlier" : (entry.reason.empty() ? "Not eligible (class or race)" : entry.reason);
            }
            else if (entry.result == BotResult::Done)
            {
                ++counted;
                if (entry.ownCopy)
                    notes.push_back({ "Did it with their own version", entry.name, "" });
            }
            else
            {
                ++counted;
                r.result = entry.reason.empty() ? "No answer" : entry.reason;
                auto other = std::find_if(left.begin(), left.end(), [&entry](TofuBotReport::BotResult const& l) { return l.bot == entry.name && !l.result.empty(); });
                if (other != left.end())
                {
                    r.result = other->result;
                    r.detail = other->detail;
                }
            }
            results.push_back(r);
        }

        std::string action;
        std::string subject = QuestLink(round.questId);
        switch (round.kind)
        {
            case Kind::Accept: action = "Accepted"; break;
            case Kind::Share: action = "Shared"; break;
            case Kind::TurnIn: action = "Turned in"; break;
            case Kind::Abandon: action = "Abandoned"; break;
            case Kind::Giver: action = "Quest giver"; subject = round.giverName; break;
        }

        if (round.kind == Kind::Giver)
        {
            std::unordered_map<ObjectGuid, GiverReport> reports;
            {
                std::lock_guard<std::mutex> guard(lock);
                reports = giverReports[round.master];
            }
            for (std::size_t i = 0; i < round.bots.size(); ++i)
            {
                auto it = reports.find(round.bots[i].guid);
                if (it == reports.end())
                    continue;
                if (it->second.ok)
                    for (std::string const& label : it->second.labels)
                        notes.push_back({ label, round.bots[i].name, "" });
                else if (!it->second.labels.empty())
                    results[i].result = it->second.labels.front();
            }
        }

        if (round.kind == Kind::Abandon && counted == 0)
        {
            TofuBots::Channel::MasterLine(master, "Abandoned " + subject + ": none of your bots had it.");
            return;
        }
        for (std::string const& line : TofuBotReport::Format(action, subject, results, notes))
            TofuBots::Channel::MasterLine(master, line);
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
            std::unordered_map<ObjectGuid, GiverReport> reports;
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
                    entry.result = it->second.ok ? BotResult::Done : BotResult::Failed;
                else if (timeUp)
                {
                    entry.result = BotResult::Failed;
                    entry.reason = "Did not get there in time";
                }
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

        // An accept waits for multibox's accept fallback too (0 when that is off); a share waits waitMs for the bots to answer.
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
                entry.reason = "Offline";
                continue;
            }
            Evaluate(round, entry, bot, quest, timeUp);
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

    // One quest check line in the report standard: "<quest> <state>, <what to do>: <bots>." ("all <n> bots" when every checked bot shares the step).
    std::vector<std::string> LinkLines(Link const& link, std::vector<std::string> const& names, std::size_t botCount)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(link.questId);
        std::string const questText = quest ? QuestLink(quest) : QuestLink(link.questId);
        std::string needs = link.needs;
        while (!needs.empty() && (needs.back() == '.' || needs.back() == ' '))
            needs.pop_back();
        if (!needs.empty())
            needs[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(needs[0])));
        std::string label;
        switch (link.kind)
        {
            case LinkKind::NotAvailable: label = questText + " not available, " + needs; break;
            case LinkKind::PickUp: label = questText + " available, pick it up" + (quest ? GiverText(quest, true) : std::string()); break;
            case LinkKind::TurnIn: label = questText + " complete, turn it in" + (quest ? GiverText(quest, false) : std::string()); break;
            case LinkKind::Finish: label = questText + " in progress, finish it"; break;
            case LinkKind::CannotTake: label = questText + " cannot be taken (class or race)"; break;
        }
        std::vector<std::pair<std::string, std::string>> named;
        for (std::string const& name : names)
            named.push_back({ name, "" });
        return TofuBotReport::ResultLines(label, named, botCount);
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
            TofuBots::Channel::MasterLine(master, "Checked quests: none of your bots is in your group.");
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

        std::vector<std::pair<std::string, std::string>> matchingNames;
        std::vector<std::pair<std::string, std::vector<std::string>>> extras; // quest text -> bots that hold it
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
                for (std::string const& text : extra)
                {
                    auto it = std::find_if(extras.begin(), extras.end(), [&text](auto const& e) { return e.first == text; });
                    if (it == extras.end())
                        extras.push_back({ text, { bot->GetName() } });
                    else
                        it->second.push_back(bot->GetName());
                }
            }
            if (match)
                matchingNames.push_back({ bot->GetName(), "" });
        }

        // First the count, then one line per step or extra quest with its bots (TofuBotReport standard).
        std::string const head = "Checked quests: " + std::to_string(matchingNames.size()) + "/" + std::to_string(bots.size()) + (bots.size() == 1 ? " bot matches" : " bots match") + " your quest log";
        if (matchingNames.empty())
            TofuBots::Channel::MasterLine(master, head + ".");
        else if (matchingNames.size() == bots.size() && bots.size() > 1)
            TofuBots::Channel::MasterLine(master, "Checked quests: all " + std::to_string(bots.size()) + " bots match your quest log.");
        else
            for (std::string const& text : TofuBotReport::ResultLines(head, matchingNames))
                TofuBots::Channel::MasterLine(master, text);

        for (auto const& [link, names] : gaps)
            for (std::string const& text : LinkLines(link, names, bots.size()))
                TofuBots::Channel::MasterLine(master, text);
        for (auto const& [text, names] : extras)
        {
            std::vector<std::pair<std::string, std::string>> named;
            for (std::string const& name : names)
                named.push_back({ name, "" });
            for (std::string const& line : TofuBotReport::ResultLines(text + " not in your log", named, bots.size()))
                TofuBots::Channel::MasterLine(master, line);
        }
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

    // ---------------------------------------------------------------- hard sync (qhard)

    // Bot names for a line: "all N bots" when the set is every bot of the run (more than one), else the names.
    std::string NamesText(std::vector<std::string> const& names, std::size_t botCount)
    {
        if (botCount > 1 && names.size() == botCount)
            return "all " + std::to_string(botCount) + " bots";
        std::string out;
        for (std::string const& name : names)
            out += (out.empty() ? "" : ", ") + name;
        return out;
    }

    // As WorldSession::HandleQuestLogRemoveQuest, without the script hook (no multibox or tally reaction to a bot) and the quest tracker row. False when its source item cannot be taken back (equipped): the quest stays.
    bool DropFromLog(Player* bot, uint16 slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
            return false;
        if (!bot->TakeQuestSourceItem(questId, false))
            return false;
        if (Quest const* quest = sObjectMgr->GetQuestTemplate(questId))
        {
            if (quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_TIMED))
                bot->RemoveTimedQuest(questId);
            if (quest->HasFlag(QUEST_FLAGS_FLAGS_PVP))
            {
                bot->pvpInfo.IsHostile = bot->pvpInfo.IsInHostileArea || bot->HasPvPForcingQuest();
                bot->UpdatePvPState();
            }
        }
        bot->AbandonQuest(questId);
        bot->RemoveActiveQuest(questId);
        bot->RemoveTimedAchievement(ACHIEVEMENT_TIMED_TYPE_QUEST, questId);
        bot->SetQuestSlot(slot, 0);
        return true;
    }

    // The quest items of the bot's quest that the master holds for his: up to his count (bags and bank) and the quest's need, made up for the bot.
    void GiveQuestItems(Player* master, Player* bot, Quest const* his, Quest const* target)
    {
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            uint32 const itemId = target->RequiredItemId[i];
            if (!itemId || !target->RequiredItemCount[i])
                continue;
            bool hisToo = false;
            for (uint8 j = 0; j < QUEST_ITEM_OBJECTIVES_COUNT; ++j)
                hisToo = hisToo || his->RequiredItemId[j] == itemId;
            if (!hisToo)
                continue;
            uint32 const want = std::min<uint32>(master->GetItemCount(itemId, true), target->RequiredItemCount[i]);
            uint32 const have = bot->GetItemCount(itemId, true);
            if (want > have)
                bot->AddItem(itemId, want - have);
        }
    }

    // The master's kill, object, and player-kill counts and explored flag onto the bot's quest in its log (only objectives his quest shares), then the completion check.
    void CopyProgress(Player* master, Player* bot, Quest const* his, Quest const* target)
    {
        uint32 const hisId = his->GetQuestId();
        uint32 const targetId = target->GetQuestId();
        QuestStatusMap const& masterMap = master->getQuestStatusMap();
        auto const mine = masterMap.find(hisId);
        QuestStatusMap& botMap = bot->getQuestStatusMap();
        auto theirs = botMap.find(targetId);
        uint16 const slot = bot->FindQuestSlot(targetId);
        if (mine == masterMap.end() || theirs == botMap.end() || slot >= MAX_QUEST_LOG_SIZE)
            return;
        QuestStatusData const& from = mine->second;
        QuestStatusData& to = theirs->second;
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        {
            if (!target->RequiredNpcOrGo[i] || target->RequiredNpcOrGo[i] != his->RequiredNpcOrGo[i])
                continue;
            uint16 const count = std::min<uint16>(from.CreatureOrGOCount[i], uint16(target->RequiredNpcOrGoCount[i]));
            if (count > to.CreatureOrGOCount[i])
            {
                to.CreatureOrGOCount[i] = count;
                bot->SetQuestSlotCounter(slot, i, count);
            }
        }
        if (target->GetPlayersSlain() && target->GetPlayersSlain() == his->GetPlayersSlain() && from.PlayerCount > to.PlayerCount)
        {
            to.PlayerCount = std::min<uint16>(from.PlayerCount, uint16(target->GetPlayersSlain()));
            bot->SetQuestSlotCounter(slot, QUEST_PVP_KILL_SLOT, to.PlayerCount);
        }
        // A quest a script completes by event has no explored flag to copy: his completion stands for it.
        if (from.Explored || (target == his && from.Status == QUEST_STATUS_COMPLETE && his->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT)))
            to.Explored = true;
        bot->GetQuestStatusSaveMap()[targetId] = true;
        GiveQuestItems(master, bot, his, target);
        if (bot->GetQuestStatus(targetId) != QUEST_STATUS_COMPLETE && bot->CanCompleteQuest(targetId))
            bot->CompleteQuest(targetId);
    }

    // The quest the bot takes for one of the master's: his, else its own class or race copy. Sets why when none.
    Quest const* TargetFor(Player* bot, Quest const* his, std::string& why)
    {
        if (!ClassOrRaceBlocks(bot, his))
            return his;
        if (Quest const* other = EquivalentForBot(bot, his))
            return other;
        why = "wrong class or race";
        return nullptr;
    }

    struct HardSyncResult
    {
        std::string name;
        uint32 dropped = 0;
        uint32 took = 0;
        std::vector<std::pair<std::string, std::string>> missing; // quest link, why
    };

    HardSyncResult HardSyncBot(Player* master, Player* bot, std::vector<Quest const*> const& log, std::vector<TofuQuestShelf::Entry> const& shelf)
    {
        HardSyncResult result;
        result.name = bot->GetName();

        // Drop everything: its hidden shelf, then its log.
        result.dropped += TofuQuestShelf::Clear(bot);
        for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
            if (DropFromLog(bot, slot))
                ++result.dropped;

        for (Quest const* his : log)
        {
            std::string why;
            Quest const* target = TargetFor(bot, his, why);
            if (target && !InLog(bot, target->GetQuestId()))
            {
                if (!bot->CanTakeQuest(target, false) || !bot->SatisfyQuestLog(false) || !bot->CanAddQuest(target, false))
                    why = BlockReason(bot, target);
                else
                {
                    bot->AddQuestAndCheckCompletion(target, nullptr);
                    if (!InLog(bot, target->GetQuestId()))
                        why = "the server did not add it";
                    else
                        CopyProgress(master, bot, his, target);
                }
            }
            if (why.empty())
                ++result.took;
            else
                result.missing.push_back({ QuestLink(his), why });
        }

        for (TofuQuestShelf::Entry const& entry : shelf)
        {
            Quest const* his = sObjectMgr->GetQuestTemplate(entry.quest);
            if (!his)
                continue;
            std::string why;
            Quest const* target = TargetFor(bot, his, why);
            if (target && !bot->CanTakeQuest(target, false))
                why = BlockReason(bot, target);
            if (!why.empty())
            {
                result.missing.push_back({ QuestLink(his), why });
                continue;
            }
            // His progress when it is the same quest; its own copy starts at zero.
            TofuQuestShelf::Entry copy;
            copy.quest = target->GetQuestId();
            if (target == his)
                copy = entry;
            GiveQuestItems(master, bot, his, target);
            TofuQuestShelf::Put(bot, copy);
            ++result.took;
        }
        return result;
    }

    void RunHardSync(Player* master, std::vector<Player*> const& bots)
    {
        if (bots.empty())
        {
            TofuBots::Channel::MasterLine(master, "Hard synced: none of your bots is in your group.");
            return;
        }

        std::vector<Quest const*> log;
        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
            if (uint32 const questId = master->GetQuestSlotQuestId(slot))
                if (Quest const* quest = sObjectMgr->GetQuestTemplate(questId))
                    log.push_back(quest);
        std::vector<TofuQuestShelf::Entry> const shelf = TofuQuestShelf::Enabled() ? TofuQuestShelf::Get(master) : std::vector<TofuQuestShelf::Entry>();
        std::size_t const total = log.size() + shelf.size();

        // Report standard: who took all of his quests, then one line per quest not taken and why, then how many each dropped.
        std::vector<std::pair<std::string, std::string>> tookAll;
        std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> notTaken; // "<quest> not taken, <why>" -> bots
        std::vector<std::pair<std::string, std::string>> dropped;
        for (Player* bot : bots)
        {
            HardSyncResult result = HardSyncBot(master, bot, log, shelf);
            LOG_INFO("module", "TofuBotsAdjustments: hard sync of {} for {}: dropped {}, took {}/{}.", result.name, master->GetName(), result.dropped, result.took, total);
            dropped.push_back({ result.name, std::to_string(result.dropped) });
            if (result.missing.empty())
                tookAll.push_back({ result.name, "" });
            for (auto const& [quest, why] : result.missing)
            {
                std::string const label = quest + " not taken, " + why;
                auto it = std::find_if(notTaken.begin(), notTaken.end(), [&label](auto const& g) { return g.first == label; });
                if (it == notTaken.end())
                    notTaken.push_back({ label, { { result.name, "" } } });
                else
                    it->second.push_back({ result.name, "" });
            }
        }
        std::string const head = "Hard synced, took all " + std::to_string(total) + " of your quests: " + std::to_string(tookAll.size()) + "/" + std::to_string(bots.size()) + (bots.size() == 1 ? " bot" : " bots");
        if (tookAll.empty())
            TofuBots::Channel::MasterLine(master, head + ".");
        else if (tookAll.size() == bots.size() && bots.size() > 1)
            TofuBots::Channel::MasterLine(master, "Hard synced, took all " + std::to_string(total) + " of your quests: all " + std::to_string(bots.size()) + " bots.");
        else
            for (std::string const& line : TofuBotReport::ResultLines(head, tookAll))
                TofuBots::Channel::MasterLine(master, line);
        std::stable_sort(notTaken.begin(), notTaken.end(), [](auto const& a, auto const& b) { return a.second.size() > b.second.size(); });
        for (auto const& [label, names] : notTaken)
            for (std::string const& line : TofuBotReport::ResultLines(label, names, bots.size()))
                TofuBots::Channel::MasterLine(master, line);
        for (std::string const& line : TofuBotReport::ResultLines("Quests dropped", dropped))
            TofuBots::Channel::MasterLine(master, line);
    }

    void ProcessHardSyncs(uint32 now)
    {
        std::vector<std::pair<ObjectGuid, HardSyncRequest>> ready;
        {
            std::lock_guard<std::mutex> guard(lock);
            for (auto it = hardSyncRequests.begin(); it != hardSyncRequests.end();)
            {
                if (getMSTimeDiff(it->second.firstMs, now) < HARD_SYNC_GATHER_MS)
                {
                    ++it;
                    continue;
                }
                lastHardSyncMs[it->first] = now;
                ready.emplace_back(it->first, std::move(it->second));
                it = hardSyncRequests.erase(it);
            }
            if (lastHardSyncMs.size() > 256)
                for (auto it = lastHardSyncMs.begin(); it != lastHardSyncMs.end();)
                    it = getMSTimeDiff(it->second, now) >= HARD_SYNC_REPEAT_MS ? lastHardSyncMs.erase(it) : std::next(it);
        }
        for (auto& [masterGuid, request] : ready)
        {
            Player* master = ObjectAccessor::FindPlayer(masterGuid);
            if (!master || !master->IsInWorld())
                continue;
            std::vector<Player*> bots;
            for (Player* bot : OwnBotsOf(master))
                if (request.all || std::find(request.bots.begin(), request.bots.end(), bot->GetGUID()) != request.bots.end())
                    bots.push_back(bot);
            RunHardSync(master, bots);
        }
    }

    // ---------------------------------------------------------------- shelf mirror

    // The bot's copy of the master's quest: his, else an equivalent (its class or faction copy) that passes the test.
    template <typename Test>
    uint32 CopyOf(uint32 questId, Test test)
    {
        if (test(questId))
            return questId;
        for (uint32 otherId : EquivalentsOf(questId))
            if (test(otherId))
                return otherId;
        return 0;
    }

    void ProcessShelfEvents()
    {
        std::vector<ShelfEvent> events;
        {
            std::lock_guard<std::mutex> guard(lock);
            events.swap(shelfEvents);
        }
        for (ShelfEvent const& shelfEvent : events)
        {
            Player* master = ObjectAccessor::FindPlayer(shelfEvent.master);
            if (!master || !master->IsInWorld())
                continue;
            uint32 had = 0;
            std::vector<TofuBotReport::BotResult> results;
            for (Player* bot : TofuAutonomousAlt::MultiboxAltsOf(master))
            {
                switch (shelfEvent.event)
                {
                    case TofuQuestShelf::Event::Shelved:
                    {
                        uint32 const copy = CopyOf(shelfEvent.questId, [bot](uint32 id) { return InLog(bot, id); });
                        if (!copy)
                            break;
                        ++had;
                        std::string const why = TofuQuestShelf::Shelve(bot, copy);
                        results.push_back({ bot->GetName(), why, "", true });
                        break;
                    }
                    case TofuQuestShelf::Event::TakenBack:
                    case TofuQuestShelf::Event::Dropped:
                    {
                        std::vector<TofuQuestShelf::Entry> const botShelf = TofuQuestShelf::Get(bot);
                        uint32 const copy = CopyOf(shelfEvent.questId, [&botShelf](uint32 id)
                        {
                            return std::any_of(botShelf.begin(), botShelf.end(), [id](TofuQuestShelf::Entry const& e) { return e.quest == id; });
                        });
                        if (!copy)
                            break;
                        ++had;
                        if (shelfEvent.event == TofuQuestShelf::Event::Dropped)
                            results.push_back({ bot->GetName(), TofuQuestShelf::Drop(bot, copy) ? "" : "Not on its shelf", "", true });
                        else
                            TofuQuestShelf::TakeBack(bot, copy);
                        // A bot that cannot take it back yet (full log) keeps it on its shelf; the accept tally names it.
                        break;
                    }
                }
            }
            // Taking back is an accept: the accept tally already counts it.
            if (shelfEvent.event == TofuQuestShelf::Event::TakenBack || !had)
                continue;
            std::string const action = shelfEvent.event == TofuQuestShelf::Event::Shelved ? "Shelved" : "Dropped from the shelf";
            for (std::string const& line : TofuBotReport::Format(action, QuestLink(shelfEvent.questId), results))
                TofuBots::Channel::MasterLine(master, line);
        }
    }

    // The quest shelf's listener: the master's map thread, so it only queues. Declining lets the shelf fire the abandon hook (multibox drops the quest from the alts), as before.
    bool OnShelfChange(Player* player, uint32 questId, TofuQuestShelf::Event event)
    {
        if (!settings.enable || !player || !TofuBots::IsClientPlayer(player))
            return false;
        std::lock_guard<std::mutex> guard(lock);
        shelfEvents.push_back({ player->GetGUID(), questId, event });
        return true;
    }

    // A real player playing through a client, in a group: his quest events start rounds.
    // A bot whose master has an open share round for the quest accepted it: the share reached it. Bot's map thread.
    void NoteShareAccept(Player* bot, uint32 questId)
    {
        if (!settings.enable || !bot || !TofuBots::IsOwnBot(bot))
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        Player* master = botAI ? botAI->GetMaster() : nullptr;
        if (!master)
            return;
        std::lock_guard<std::mutex> guard(lock);
        auto it = shareAccepts.find({ master->GetGUID(), questId });
        if (it != shareAccepts.end())
            it->second.insert(bot->GetGUID());
    }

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

    void RequestHardSync(Player* master, Player* bot, bool all)
    {
        if (!settings.enable || !master || !bot)
            return;
        uint32 const now = getMSTime();
        ObjectGuid const guid = master->GetGUID();
        std::lock_guard<std::mutex> guard(lock);
        auto last = lastHardSyncMs.find(guid);
        if (last != lastHardSyncMs.end() && getMSTimeDiff(last->second, now) < HARD_SYNC_REPEAT_MS)
            return;
        auto found = hardSyncRequests.find(guid);
        if (found == hardSyncRequests.end())
            found = hardSyncRequests.emplace(guid, HardSyncRequest{ now, false, {} }).first;
        found->second.all = found->second.all || all;
        found->second.bots.push_back(bot->GetGUID());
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

    void ReportGiver(Player* master, Player* bot, bool ok, std::vector<std::string> const& labels)
    {
        if (!settings.enable || !master || !bot)
            return;
        std::lock_guard<std::mutex> guard(lock);
        giverReports[master->GetGUID()].emplace(bot->GetGUID(), GiverReport{ ok, labels });
    }

    void RequestShare(ObjectGuid master, uint32 questId)
    {
        if (!settings.enable || master.IsEmpty() || !questId)
            return;
        {
            std::lock_guard<std::mutex> guard(lock);
            // An accept (multibox and Jamba share right after it) or an earlier share of the same quest is still open: it reports this.
            for (OpenRound const& open : openRounds)
                if (open.master == master && open.questId == questId && (open.kind == Kind::Accept || open.kind == Kind::Share))
                    return;
            shareAccepts[{ master, questId }];
        }
        Round round;
        round.kind = Kind::Share;
        round.master = master;
        round.questId = questId;
        round.startMs = getMSTime();
        QueueRound(std::move(round));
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
        TofuQuestShelf::SetListener(&OnShelfChange);
        LOG_INFO("module", "TofuBotsAdjustments: hard sync (qhard) and quest shelf mirror {} (multibox alts shelve, take back, and drop with their master).", settings.enable ? "enabled" : "disabled");
    }

    // World thread, no map updating: rounds may read and change bots on any map.
    void OnUpdate(uint32 /*diff*/) override
    {
        uint32 const now = getMSTime();
        ProcessChecks(now);
        ProcessHardSyncs(now);
        ProcessShelfEvents();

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
            else
            {
                EndRound(round);
                if (round.kind == Kind::Giver)
                    closedGivers.push_back(round.master);
            }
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
        if (!quest)
            return;
        if (IsTalliedMaster(player))
        {
            StartRound(Kind::Accept, player, quest->GetQuestId());
            return;
        }
        NoteShareAccept(player, quest->GetQuestId());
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
