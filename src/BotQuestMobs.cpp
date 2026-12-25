/*
 * mod-tofubots-adjustments (Tofu Worldview): which creatures a character still needs for its quests (BotQuestMobs.h).
 *
 * The core marks every quest with a creature objective as kill, spell, and talk credit alike when it loads them (ObjectMgr::LoadQuests), so whether the objective is a spell is read from quest_template_addon.SpecialFlags (32) here.
 */

#include "BotQuestMobs.h"

#include "Creature.h"
#include "DatabaseEnv.h"
#include "LootMgr.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"

#include <unordered_set>

namespace
{
    std::unordered_set<uint32> spellCredit; // quests whose creature objective is no kill
}

void TofuBots::QuestMobs::Load()
{
    spellCredit.clear();
    if (QueryResult result = WorldDatabase.Query("SELECT ID FROM quest_template_addon WHERE (SpecialFlags & {}) <> 0", uint32(QUEST_SPECIAL_FLAGS_CAST)))
        do
            spellCredit.insert(result->Fetch()[0].Get<uint32>());
        while (result->NextRow());
}

bool TofuBots::QuestMobs::Needed(Player* player, Creature* creature)
{
    if (!player || !creature || !creature->GetCreatureTemplate())
        return false;
    CreatureTemplate const* tmpl = creature->GetCreatureTemplate();

    for (auto const& entry : player->getQuestStatusMap())
    {
        // A quest on the quest shelf (mod-tofu-quest-shelf) keeps its status with no log slot and gets no credit.
        if (entry.second.Status != QUEST_STATUS_INCOMPLETE || spellCredit.count(entry.first) || player->FindQuestSlot(entry.first) >= MAX_QUEST_LOG_SIZE)
            continue;
        Quest const* quest = sObjectMgr->GetQuestTemplate(entry.first);
        if (!quest)
            continue;
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        {
            int32 const required = quest->RequiredNpcOrGo[i];
            if (required <= 0 || entry.second.CreatureOrGOCount[i] >= quest->RequiredNpcOrGoCount[i])
                continue;
            uint32 const needed = uint32(required);
            if (needed == tmpl->Entry)
                return true;
            for (uint8 k = 0; k < MAX_KILL_CREDIT; ++k)
                if (tmpl->KillCredit[k] && tmpl->KillCredit[k] == needed)
                    return true;
        }
    }

    return tmpl->lootid && LootTemplates_Creature.HaveQuestLootForPlayer(tmpl->lootid, player);
}
