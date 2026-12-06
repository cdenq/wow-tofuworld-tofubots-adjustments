/*
 * mod-tofubots-adjustments (Tofu Worldview): helpers shared by dailies follow and gathering. See BotFollowCommon.h.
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

namespace TofuBots::FollowCommon
{
    using TofuBots::MountPick::CastMount;
    using TofuBots::MountPick::ChooseMounts;
    using TofuBots::MountPick::MountChoice;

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
        ShapeshiftForm const form = bot->GetShapeshiftForm();
        if (form == FORM_TRAVEL || form == FORM_FLIGHT || form == FORM_FLIGHT_EPIC)
            return false;
        if (botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return false;
        return !waitForLoot || !HasLootWaiting(botAI);
    }

    uint32 MountToCast(Player* bot, PlayerbotAI* botAI, bool waitForLoot, uint32* fallback)
    {
        if (fallback)
            *fallback = 0;
        if (!CanMountNow(bot, botAI, waitForLoot))
            return 0;

        MountChoice flyer;
        MountChoice ground;
        ChooseMounts(bot, flyer, ground);

        if (!bot->IsMounted())
        {
            if (flyer.spellId)
            {
                if (fallback && ground.spellId != flyer.spellId)
                    *fallback = ground.spellId;
                return flyer.spellId;
            }
            return ground.spellId;
        }

        // Mounted on the ground where it could fly: swap, unless it already wears that flyer (a scaling mount whose script gave the ground variant here).
        if (flyer.spellId && !bot->HasIncreaseMountedFlightSpeedAura() && !bot->HasAura(flyer.spellId))
        {
            if (fallback)
                *fallback = ground.spellId;
            return flyer.spellId;
        }
        return 0;
    }

    bool MountNow(Player* bot, PlayerbotAI* botAI, bool waitForLoot)
    {
        uint32 fallback = 0;
        uint32 const spellId = MountToCast(bot, botAI, waitForLoot, &fallback);
        if (!spellId)
            return false;

        if (bot->GetShapeshiftForm() != FORM_NONE)
            botAI->RemoveShapeshift();

        if (bot->IsMounted())
            bot->RemoveAurasByType(SPELL_AURA_MOUNTED);

        if (CastMount(bot, spellId) == SPELL_CAST_OK)
            return true;
        // The flyer failed: ride the ground mount (when swapping, back on the ground mount).
        return fallback && CastMount(bot, fallback) == SPELL_CAST_OK;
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
