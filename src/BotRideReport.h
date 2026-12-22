/*
 * mod-tofubots-adjustments (Tofu Worldview): one report per "ride" command and per "vcast ?", however many of the master's bots hear it (report standard: claude/reference/bot-reports.md in the project docs).
 */

#ifndef TOFUBOTS_RIDE_REPORT_H
#define TOFUBOTS_RIDE_REPORT_H

#include <string>
#include <vector>

class Creature;
class Player;

namespace TofuBots::RideReport
{
    // The bot got the ride command: it joins its master's open report, or opens one. Does nothing for a command whispered to this bot, which it answers itself. Bot's thread.
    void Begin(Player* master, Player* bot);

    // The bot's result, when it is in an open report: true = the report has it, so the bot says nothing itself. Any thread.
    bool Failed(Player* bot, std::string const& result, std::string const& detail = "");
    bool AlreadyRiding(Player* bot);
    bool LanceEquipped(Player* bot);

    // The bot clicked the vehicle or NPC. A click that summons a vehicle seats it a moment later. Any thread.
    void Clicked(Player* bot);

    // The report lists this bot's vehicle spells, so the bot must not. Any thread.
    bool ListsSpellsOf(Player* bot);

    // The bot's vehicle spells go into its master's open spell report (one block per kind of vehicle and seat). asked: it heard "vcast ?"; false when that was whispered to this bot, which then answers itself. Bot's thread.
    bool ListSpells(Player* master, Player* bot, bool asked);

    // "1 <link>", "2 <link>", ... for the bar slots of the vehicle that hold a castable spell.
    std::vector<std::string> SpellPieces(Creature* vehicle);
}

#endif
