/*
 * mod-tofubots-adjustments (Tofu Worldview): the quest tally. Shared by bot questing (qsync, qnpc) and BotQuestTally.cpp.
 */

#ifndef TOFUBOTS_QUEST_TALLY_H
#define TOFUBOTS_QUEST_TALLY_H

#include "ObjectGuid.h"

#include <string>
#include <vector>

class Player;
class Quest;

namespace TofuBots::QuestTally
{
    // QuestTally.Enable is 1.
    bool Enabled();

    // qsync: a bot of the master heard the command. Every bot that hears it within 2 s gets the quests of his log it lacks and can take, and one report says what each got and still lacks. Any thread; runs on the world thread.
    void RequestSync(Player* master, Player* bot);

    // qhard: the bot abandons every quest in its log and on its quest shelf and gets nothing back. all: every own bot of his in his group. Requests within 2 s make one run and one report. Any thread.
    void RequestWipe(Player* master, Player* bot, bool all);

    // qnpc: a bot of the master starts or joins the round for this quest giver (the first bot to get the command starts it). Any thread.
    void StartGiverRound(Player* master, ObjectGuid giver, std::string const& giverName);

    // qnpc: a bot is done at the giver (ok) or gave up (not ok). labels: what it did there, each a line of the summary ("Turned in <quest>", "Accepted <quest>", "Nothing to do"), or, not ok, why ("Could not reach it in time"). Any thread.
    void ReportGiver(Player* master, Player* bot, bool ok, std::vector<std::string> const& labels);

    // The master shared a quest from his log (his client's CMSG_PUSHQUESTTOPARTY): a share round reports which of his bots took it. Skipped while an accept or share round for that quest is open. Any thread (the network thread).
    void RequestShare(ObjectGuid master, uint32 questId);

    // Seconds a qnpc bot may take to reach the giver before it counts as failed.
    uint32 GiverTimeoutMs();

    // Quests the master wants his bots to have from a giver: in his log or turned in by him, or another class or faction copy of it is (TofuQuestVersions). Read on the bot's map thread when the master is on that map.
    bool MasterWants(Player* master, uint32 questId);
}

#endif
