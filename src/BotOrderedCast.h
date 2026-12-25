/*
 * mod-tofubots-adjustments (Tofu Worldview): a cast a player ordered one of his bots to make ("qitem", "selfcast"): nothing the bot does by itself may break it, Follow included, until it is over. The rules hold for bots the controller runs live; elsewhere (battlegrounds, arenas, Controller.* below 2) only the retries and the reports do.
 */

#ifndef TOFUBOTS_ORDERED_CAST_H
#define TOFUBOTS_ORDERED_CAST_H

#include "Define.h"
#include "ObjectGuid.h"

class Player;
class PlayerbotAI;
class Spell;

namespace TofuBots::OrderedCast
{
    enum class Owner : uint8
    {
        QuestItem, // BotQuesting.cpp
        SelfCast,  // BotSpellbook.cpp
        Count
    };

    enum class Progress : uint8
    {
        None,    // no cast of this owner: it was called off, or another one took its place
        Running, // casting or channeling
        Done,    // it went off (a channel that ended early counts)
        Broken   // refused, or interrupted before it went off
    };

    // The action that watches a quest item in use: the controller lets it run while everything else waits.
    inline constexpr char const* QUEST_JOB_ACTION = "tofu quest job";

    // How often a broken cast is tried in all.
    constexpr uint8 MAX_TRIES = 3;

    // Ends the bot's movement for good. The core's follow otherwise moves a casting bot as soon as its master moves: it waits for casting creatures only, not for players. Bot's thread.
    void Halt(Player* bot, PlayerbotAI* botAI);

    // The cast begins: call it right before the cast, because an instant one is over when the cast call returns. item: the item it comes from, empty for none. Bot's thread.
    void Begin(Player* bot, Owner owner, uint32 spellId, ObjectGuid item = ObjectGuid::Empty);

    // The order stands, and its next try comes in a moment: the bot is held as during the cast. Bot's thread.
    void Wait(Player* bot, Owner owner, uint32 spellId, ObjectGuid item = ObjectGuid::Empty);

    // Where the cast stands. Bot's thread.
    Progress Look(Player* bot, Owner owner);

    // Forgets the cast, without touching a spell in progress. Any thread.
    void End(ObjectGuid bot, Owner owner);

    // Breaks the cast off and forgets it. Bot's thread, or the world thread between map updates.
    void Break(Player* bot, Owner owner);

    // The bot is on an ordered cast now, or between two tries of one (never longer than a minute). Any thread.
    bool Holds(Player* bot);

    // This spell in progress is the ordered one. Any thread.
    bool Is(Player* bot, Spell* spell);

    // The owner's way to call its order off, the walk to the target included, when it was given before this time (getMSTime). True when there was one. Once per owner, at startup.
    void RegisterCallOff(Owner owner, bool (*callOff)(Player* bot, uint32 beforeMs));

    // The order came before the line. Any thread.
    bool GivenBefore(uint32 orderMs, uint32 lineMs);

    // A command of the master ends every ordered cast given before it. True when there was one. Bot's thread, or the world thread between map updates.
    bool CallOff(Player* bot, uint32 beforeMs);
}

#endif
