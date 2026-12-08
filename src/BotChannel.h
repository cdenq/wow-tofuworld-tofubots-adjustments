/*
 * mod-tofubots-adjustments (Tofu Worldview): the "Playerbots" chat channel, where a player's own bots report to him instead of whispering.
 */

#ifndef TOFUBOTS_CHANNEL_H
#define TOFUBOTS_CHANNEL_H

#include <string>
#include <vector>

class Player;

namespace TofuBots::Channel
{
    // Channel.Enable is 1.
    bool Enabled();

    // A line from one of the master's bots. Goes to the channel once the master is in it, else it is whispered by the bot as before. Any thread.
    void BotLine(Player* bot, Player* master, std::string const& text);

    // A line for the master that no bot says (summaries). Goes to the channel with the master as the sender once he is in it, else it is a system message. World thread.
    void MasterLine(Player* master, std::string const& text);

    // "<prefix> a, b, c" split into lines that fit in one chat message (the client cuts messages at 255 characters).
    std::vector<std::string> ListLines(std::string const& prefix, std::vector<std::string> const& items);
}

#endif
