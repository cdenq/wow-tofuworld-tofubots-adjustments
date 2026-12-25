/*
 * mod-tofubots-adjustments (Tofu Worldview): where the guild vaults and mailboxes stand. Read once from the loaded spawn data, non-instanced maps only.
 */

#ifndef TOFUBOTS_SPOTS_H
#define TOFUBOTS_SPOTS_H

#include "Define.h"

#include <optional>
#include <string>

class GameObject;
class Player;

namespace TofuBots::Spots
{
    enum class Kind : uint8
    {
        GuildVault,
        Mailbox,
        Count
    };

    struct Spot
    {
        uint32 entry = 0;
        uint32 mapId = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    // The nearest one on the bot's map within TofuBotsAdjustments.Tools.SearchRange, never in a town of the other faction. Bot's thread, after startup.
    std::optional<Spot> Nearest(Player* bot, Kind kind);

    // The object at the spot, for a bot near it; nullptr when it is not there. Bot's thread.
    GameObject* Find(Player* bot, Spot const& spot);

    // How far Nearest looks: "1500 yards".
    std::string RangeText();

    // How long the walk to the spot may take, in milliseconds.
    uint32 WalkTime(Player* bot, Spot const& spot);
}

#endif
