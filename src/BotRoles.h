/*
 * mod-tofubots-adjustments (Tofu Worldview): the role of a player's bot (claude/todo/bot-behavior-model.md in the project docs): Auto follows the talents, a fixed role loads another rotation. Talents and gear are never touched.
 */

#ifndef TOFUBOTS_ROLES_H
#define TOFUBOTS_ROLES_H

#include "BotRoleTable.h"
#include "TofuOffRoles.h"

class Player;
class PlayerbotAI;

namespace TofuBots::Roles
{
    // The role the talents give, as playerbots' own setup reads them. Never Auto. Any thread.
    Role FromTalents(Player* player);

    // The setting: Auto, or the role the player chose. Any thread.
    Role Setting(Player* bot);

    // The role the bot plays now: a chosen one it can play, else the talents'. Players and random bots: the talents'. Never Auto. Any thread.
    Role Of(Player* player);

    // What a DPS could also do (Chris, 2026-12-25): a melee DPS whose class can tank is an off-tank, on the job Dailies only an Unholy death knight, which takes over there; a ranged DPS whose class heals is an off-healer. A racial heal does not count. It changes names and places only. Any thread.
    TofuOffRoles::OffRole OffRoleOf(Player* player);

    // Its class and spells have a rotation for this role. Auto always. Any thread.
    bool Offers(Player* bot, Role role);

    // The job has a rotation of its own (a Frost or Unholy death knight on Dailies), so a chosen role waits. Any thread.
    bool JobDecides(Player* bot);

    // Saves the setting. Apply brings the strategies in line. Any thread.
    void Set(Player* bot, Role role);

    // Loads the rotation of the role when another role's is loaded. Bot's thread, or the world thread between map updates.
    void Apply(Player* bot, PlayerbotAI* botAI);

    char const* Name(Role role); // "Melee DPS"
    char const* Word(Role role); // "melee", as commands and the table of toggles have it
    std::optional<Role> Named(std::string const& word);
}

#endif
