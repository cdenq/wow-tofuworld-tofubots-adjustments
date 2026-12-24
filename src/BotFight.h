/*
 * mod-tofubots-adjustments (Tofu Worldview): what starts and ends a fight of a player's bot, shared by the stances (BotPassive.cpp) and the controller (BotController.cpp).
 */

#ifndef TOFUBOTS_FIGHT_H
#define TOFUBOTS_FIGHT_H

class Action;
class Player;
class PlayerbotAI;

namespace TofuBots::Fight
{
    // The bot drops a fight it is in: a hostile cast or channel interrupted, auto attack and Auto Shot off, no target. Bot's thread.
    void StopFighting(Player* bot, PlayerbotAI* botAI);

    // This action would pick a target, walk to one, or hurt an enemy. Heals, cures, buffs, movement, and commands do not. Bot's thread.
    bool StartsFight(Player* bot, PlayerbotAI* botAI, Action* action);

    // The action only picks one of the group's attackers, or a target of its own ("dps assist", "attack anything").
    bool PicksTarget(Action* action);

    // A master's command that fights or marks whatever the stance: attack, pull, summon, mark, and tag.
    bool IsCommand(Action* action);

    // Follow called the bot out of a fight and it is on its way back to its master. Any thread.
    bool Recalling(Player* bot);
}

#endif
