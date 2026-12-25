/*
 * mod-tofubots-adjustments (Tofu Worldview): the master's one-off commands (attack, summon, revive at body) as overrides of a bot's stance and movement mode.
 */

#ifndef TOFUBOTS_ORDERS_H
#define TOFUBOTS_ORDERS_H

#include <string>

class Player;
class PlayerbotAI;

namespace TofuBots::Orders
{
    // A master's chat line that moves his bots: "follow", "stay", or a strategy change that adds follow, stay, or hold ground (TofuBot's movement buttons send "nc ..." and "co ..."). It ends every errand and job of the bots that hear it.
    bool IsMoveCommand(std::string const& msg);

    // The bot is on the master's attack command: its Pacifist or Passive stance rests until the target is dead, the master is too far away, or he calls it off. Any thread.
    bool Attacking(Player* bot);

    // Ends that order; the bot lets go of the target on its next update. Any thread.
    void CallOffAttack(Player* bot);
}

#endif
