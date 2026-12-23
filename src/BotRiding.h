/*
 * mod-tofubots-adjustments, riding (Tofu Worldview): the one owner of how a bot rides beside its master: mounts, Travel Form, Ghost Wolf, flight forms, take-off, landing, and flying over him. The rules are the table in BotRideTable.h; other features ask here and never mount, dismount, or set flight flags themselves.
 */

#ifndef TOFUBOTS_RIDING_H
#define TOFUBOTS_RIDING_H

#include "BotRideTable.h"
#include "Define.h"
#include "SharedDefines.h"

#include <vector>

class Player;
class PlayerbotAI;

namespace TofuBots::Riding
{
    // Swimming the way the core counts it for auras (Unit::ProcessTerrainStatusUpdate: deeper than three quarters of the character's height). Player::IsInWater is set only by client movement packets, so it is always false for a bot.
    bool Swims(Player const* player);

    // The master's row of the table.
    RideTable::MainRide MainRideOf(Player* master);

    // The master rides, in any way (every row but Foot and Water).
    bool MainRides(Player* master);

    // Whether the table decides for this bot: bot mount on, a master on its map and in its group who is a real player (any master for a druid with druid forms on), and not in a battleground or arena.
    bool Owns(Player* bot, PlayerbotAI* botAI);

    // The bot's mount setting: what "set mount" stored, Auto without one, and Auto while a profession job or another errand holds the bot.
    Model::Mount MountOf(Player* bot);

    // For gathering, which mounts on its own terms: while the master rides, or with a fixed mount setting, the spells the table wants the bot to cast now, best first (none: it stays as it is). False when he does not ride and the setting is Auto, or the table does not decide.
    bool WantedMounts(Player* bot, PlayerbotAI* botAI, std::vector<uint32>& spells);

    // False while the bot is held for an errand (GetOffFor), and for a few seconds after a Take failed, or got only a later choice.
    bool MayTry(Player* bot);

    // Off the bot's mount or form, then casts the first spell that works (instant); when none does, back on what it rode. Returns the spell it took, 0 for none; result, when given, gets the last cast's.
    uint32 Take(Player* bot, PlayerbotAI* botAI, std::vector<uint32> const& spells, SpellCastResult* result = nullptr);

    // Takes the bot off its mount and out of a travel or flight form: in the air it drops its flight flags and falls to the ground or the water's surface.
    void GetOff(Player* bot);

    // GetOff, and no mount or form from the table for ms: for an errand that needs the bot on foot.
    constexpr uint32 ERRAND_MS = 3000;
    void GetOffFor(Player* bot, uint32 ms);

    // Strategy "tofu follow fly" (take-off, landing, and flying over the master) into all ten class registries, once only; and, every world tick, into playerbots' four strategy lists.
    void RegisterFlight();
    void AppendFlight();
}

#endif
