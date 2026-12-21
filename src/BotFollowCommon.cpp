/*
 * mod-tofubots-adjustments (Tofu Worldview): helpers shared by passive follow and gathering. See BotFollowCommon.h.
 *
 * Stock playerbots facts this relies on (read at mod-playerbots tofu e71f7f9): LootAction::Execute removes the bot's mount aura before it loots; CheckMountStateAction::isUseful refuses in combat, on a taxi or vehicle, in arenas and battlegrounds, indoors, while casting, below Playerbots.UseGroundMountAtMinLevel, and in a disallowed transform.
 */

#include "BotFollowCommon.h"

#include "Player.h"
#include "SharedDefines.h"
#include "Unit.h"

#include "AiObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"

#include "BotMountPick.h"
#include "BotRiding.h"

namespace TofuBots::FollowCommon
{
    using TofuBots::MountPick::ChooseMounts;
    using TofuBots::MountPick::Mounts;
    using TofuBots::MountPick::OnFlyer;
    using TofuBots::MountPick::TravelFormOf;

    bool HasLootWaiting(PlayerbotAI* botAI)
    {
        return botAI->GetAiObjectContext()->GetValue<bool>("has available loot")->Get();
    }

    bool CanMountNow(Player* bot, PlayerbotAI* botAI, bool waitForLoot)
    {
        if (!bot->IsAlive() || bot->IsInCombat() || botAI->GetState() == BOT_STATE_COMBAT)
            return false;
        if (bot->IsInFlight() || bot->GetVehicle() || bot->InArena() || bot->InBattleground() || !bot->IsOutdoors())
            return false;
        if (bot->IsNonMeleeSpellCast(false))
            return false;
        if (bot->GetLevel() < sPlayerbotAIConfig.UseGroundMountAtMinLevel)
            return false;
        if (bot->HasAuraType(SPELL_AURA_TRANSFORM) && bot->IsInDisallowedMountForm())
            return false;
        if (botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return false;
        if (!TofuBots::Riding::MayTry(bot))
            return false;
        return !waitForLoot || !HasLootWaiting(botAI);
    }

    std::vector<uint32> MountsToCast(Player* bot, PlayerbotAI* botAI, bool waitForLoot)
    {
        std::vector<uint32> spells;
        if (!CanMountNow(bot, botAI, waitForLoot) || TofuBots::Riding::WantedMounts(bot, botAI, spells))
            return spells;
        // The master is on foot. A mount or form would be lost in water; on a flyer there is nothing better.
        if (TofuBots::Riding::Swims(bot) || OnFlyer(bot))
            return spells;

        Mounts const mounts = ChooseMounts(bot);
        // Not a flyer it already wears (a scaling mount whose script gave the ground variant here).
        if (mounts.flyer.spellId && !bot->HasAura(mounts.flyer.spellId))
            spells.push_back(mounts.flyer.spellId);
        ShapeshiftForm const form = bot->GetShapeshiftForm();
        if (bot->IsMounted() || form == FORM_TRAVEL || form == FORM_GHOSTWOLF)
            return spells;
        for (uint32 const spell : { mounts.ground.spellId, mounts.walker.spellId, bot->getClass() == CLASS_DRUID ? TravelFormOf(bot) : 0 })
            if (spell)
                spells.push_back(spell);
        return spells;
    }

    uint32 MountNow(Player* bot, PlayerbotAI* botAI, bool waitForLoot)
    {
        std::vector<uint32> const spells = MountsToCast(bot, botAI, waitForLoot);
        return spells.empty() ? 0 : TofuBots::Riding::Take(bot, botAI, spells);
    }

    Unit* NearestAttacker(Player* bot)
    {
        Unit* best = nullptr;
        float bestDist = 0.0f;
        for (Unit* attacker : bot->getAttackers())
        {
            if (!attacker || !attacker->IsAlive() || !attacker->IsInMap(bot) || !bot->IsValidAttackTarget(attacker) || !bot->IsWithinLOSInMap(attacker))
                continue;
            float const dist = bot->GetExactDist(attacker);
            if (!best || dist < bestDist)
            {
                best = attacker;
                bestDist = dist;
            }
        }
        return best;
    }
}
