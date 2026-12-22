/*
 * mod-tofubots-adjustments (Tofu Worldview): what the movement modes (BotStances.cpp) allow an errand.
 */

#ifndef TOFUBOTS_STANCES_H
#define TOFUBOTS_STANCES_H

class Player;
class PlayerbotAI;
class WorldObject;

namespace TofuBots::Stances
{
    // An errand never breaks Full Stay or Hold Ground (Chris, 2026-12-22). True when the bot may walk to a target it can use from reach yards away: always while it follows, never on Full Stay, and on Hold Ground only when the target is within the leash of its spot plus reach.
    bool MayWalkTo(Player* bot, PlayerbotAI* botAI, WorldObject const* target, float reach);

    // The bot was moved by something other than its own teleport (the vehicle it sits in): its spot is where it stands at the next check.
    void SpotMoved(Player* bot);
}

#endif
