/*
 * mod-tofubots-adjustments (Tofu Worldview): movement modes for a player's own bots (altbots, class bots, autonomous alts while grouped with him). Chris, 2026-12-19. Key TofuBotsAdjustments.Stances.Enable (read at startup).
 *
 * TofuBot's movement buttons pick one mode; the stance (BotModel.h) is separate.
 *  - Follow (stock "follow") plus a reach check: strategy "tofu follow reach" (non-combat engine, on every bot through playerbots' NonCombatStrategies; acts only on own bots that follow). Every 2 s, while the bot is out of combat, follows, and is more than 15 yards from its master, it asks the path finder for a walkable path to him; master on another map, or no path (twice in a row), makes it unreachable: the bot stops, whispers once "I can't reach you from here, so I'm staying put. Summon me or come back.", and stock "follow" is 0 until a later check finds a path again (then it follows on its own and may whisper again the next time). Not checked while either is on a taxi, a transport, or a vehicle, while the master flies, or while the bot can fly.
 *  - Guard (new strategy "hold ground", both engines; off while the bot also has "follow", which the stock "follow" whisper adds): it holds its spot (The spot, below). Within LEASH yards of the spot it moves as stock lets it (steps up to melee, backs off to cast or shoot, dodges, walks to heal). Trigger "tofu hold ground return" walks it back: out of combat once it has stood still for HOME_WAIT_MS more than 2 yards off its spot (so a harvest or shopping job is not called back between two steps), in combat when it is more than LEASH + LEASH_SLACK yards off. Multiplier "tofu hold ground": no fleeing and no stock follow; no reach (melee, spell, heal, pull) or movement spell toward a target farther than LEASH plus that reach from the spot; past LEASH + LEASH_SLACK none of the bot's own movement (AI_MOVES), only the return. Attacks, loot, commands, and job actions are not touched.
 *  - Stay (the stock name "stay", so TofuBot's "co +stay" and "nc +stay" and the fishing loop keep working): the stock strategy plus multiplier "tofu full stay": for an own bot, the bot's own movement (AI_MOVES: fleeing, dodging, backing off, going behind, formation and random moves, walking to loot, stock follow, the dailies spread walk and the gathering pull), every reach (ReachTargetAction), and the movement spells (Charge, Intercept, Intervene, Feral Charge, Shadowstep, Blink, Disengage) are 0. Attacks still run, so it fights what is in reach or range, and it turns to face its target ("set facing"). Stock "move to position" (the walk back to the stay spot, which the fishing loop uses after its vendor trip) still runs, so a bot knocked off its spot returns to it (out of combat after the same HOME_WAIT_MS). Summon, commands, and the Tofu job actions still move it.
 *  - The spot (Guard and Stay, one per bot, in memory; Chris, 2026-12-21): where the bot stood when its master gave the command ("stay", or "nc" or "co" with "+stay" or "+hold ground", in a whisper, party, or raid chat; giving it again takes the spot again). It is also taken where the bot stands when a mode comes on without a heard command (a login, a feature), after a teleport while alive (a summon), after a map change, while on a boat or zeppelin, and when the bot stands still farther than playerbots' ReactDistance from it and is not on a profession job (BotTools.h). Stay keeps the stock "stay" position equal to it, because stock overwrites that position when a fight starts and clears it when the fight ends; a "stay" position someone else sets (summon, the fishing loop) becomes the spot.
 *  - Leftover movement: taking "follow" away does not end the core follow (MoveFollow) that the single formation started, and stock "stay" only stops the current step, so while a mode is on every core follow is cleared (every SPOT_CHECK_MS), and the command itself clears any movement.
 *  - The ready pose (Chris, 2026-12-24; looks only): a Guard bot that stands idle on its spot out of combat holds its weapon in the ready stance (UNIT_NPC_EMOTESTATE), and stops when it moves, fights, sits, casts, mounts, or works.
 *  - Report (Chris, 2026-12-23): after a stance or movement command each bot says what it is on now ("Stay."), folded into one line for all bots, or "Did not switch to Stay." when it is not on it within PRESS_LIMIT_MS. A line with an "@..." prefix gets no report.
 * Random bots and selfbots keep stock stay and follow. No playerbots file is edited: the strategy contexts are added to the ten class registries on the first world tick ("stay" replaces the stock creator).
 */

#include "BotStances.h"
#include "Config.h"
#include "Log.h"
#include "Map.h"
#include "Group.h"
#include "MotionMaster.h"
#include "PathGenerator.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"

#include "Action.h"
#include "Event.h"
#include "LastMovementValue.h"
#include "GenericSpellActions.h"
#include "MovementActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PositionAction.h"
#include "PositionValue.h"
#include "ReachTargetActions.h"
#include "StayStrategy.h"
#include "Strategy.h"
#include "Trigger.h"

#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotToggles.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    // ---------------------------------------------------------------- names and numbers

    std::string const STAY_NAME = "stay"; // stock name
    std::string const HOLD_NAME = "hold ground";
    std::string const REACH_NAME = "tofu follow reach";
    std::string const REACH_ENTRY = "+tofu follow reach";

    std::string const M_FULL_STAY = "tofu full stay";
    std::string const M_HOLD = "tofu hold ground";
    std::string const M_REACH = "tofu follow reach";

    std::string const T_HOLD_RETURN = "tofu hold ground return";
    std::string const A_HOLD_RETURN = "tofu hold ground return";
    std::string const T_REACH = "tofu follow reach";
    std::string const A_REACH_STOP = "tofu follow reach stop";

    std::string const SUMMON = "summon";       // stock Summon (a MovementAction)
    std::string const FOLLOW_ACTION = "follow"; // stock: walks the bot to its formation spot

    std::set<std::string> const MOVEMENT_SPELLS = { "charge", "intercept", "intervene", "feral charge - bear", "feral charge - cat", "shadowstep", "blink", "disengage" };
    std::set<std::string> const FLEE = { "flee", "flee with pet", "runaway" };
    // Stock and Tofu movement the bot starts on its own (action names read in playerbots fork tofu 7a13c78 and this module). Many other stock actions are MovementActions too (attacks, loot, area triggers, corpse runs), so only these are stopped.
    std::set<std::string> const AI_MOVES = { "flee", "flee with pet", "runaway", "avoid aoe", "combat formation move", "rear flank", "set behind", "move out of enemy contact", "move out of collision", "move random", "move to loot", "move to rpg target", "move to travel target", "travel", "wait for attack keep safe distance", "move from group", "return to pull position", "follow", "tofu dailies reach spread", "tofu gathering pull" };

    std::string const UNREACHABLE_TEXT = "I can't reach you from here, so I'm staying put. Summon me or come back.";

    constexpr float LEASH = 10.0f;              // Guard: yards from the spot (Chris, 2026-12-19)
    constexpr float LEASH_SLACK = 3.0f;         // Guard: in combat it walks back, and stops its own moves, only past LEASH + this (no back and forth at the line)
    constexpr float HOME_MARGIN = 2.0f;         // Guard: out of combat it walks back when farther than this
    constexpr uint32 SPOT_CHECK_MS = 200;       // both modes: how often the spot and leftover movement are checked
    constexpr uint32 HOME_WAIT_MS = 1500;       // both modes, out of combat: it walks back after standing still this long
    constexpr uint32 HEARD_REPEAT_MS = 1000;    // the "nc" and "co" halves of one button are one command
    constexpr uint32 HEARD_KEEP_MS = 10000;     // a heard command waits this long for its strategy to come on
    constexpr uint32 PRESS_LIMIT_MS = 10000;    // a stance or movement command that is not on by then failed
    constexpr uint32 HOLD_CHECK_MS = 500;
    constexpr uint32 REACH_CHECK_MS = 2000;
    constexpr float REACH_MIN_DISTANCE = 15.0f; // closer than this the master counts as reachable
    constexpr float PATH_END_MARGIN = 10.0f;    // an incomplete path ending farther than this from the master,
    constexpr float PATH_PROGRESS = 5.0f;       // and not at least this much closer to him than the bot is, is no path
    constexpr uint32 REACH_FAILS_NEEDED = 2;

    std::string const FISHING_TOGGLE = "fishing training"; // BotFishing.cpp: the loop runs and sets the stay position itself

    bool enable = false;

    void LoadSettings()
    {
        enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Stances.Enable", false);
    }

    bool IsOwnMovementBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!enable || !bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    float ReachFor(PlayerbotAI* botAI, std::string const& name)
    {
        if (name == "reach melee")
            return sPlayerbotAIConfig.MeleeDistance;
        if (name == "reach party member to heal")
            return botAI->GetRange("heal");
        return botAI->GetRange("spell");
    }

    // ---------------------------------------------------------------- the spot

    struct Spot
    {
        uint32 mapId = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    Spot SpotOf(WorldObject const* unit) { return { unit->GetMapId(), unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ() }; }

    float DistanceFromSpot(WorldObject const* unit, Spot const& spot) { return unit->GetExactDist(spot.x, spot.y, spot.z); }

    enum class Mode
    {
        None,
        FullStay,
        HoldGround
    };

    struct SpotState
    {
        Mode mode = Mode::None;
        Spot spot;                          // valid while mode is not None
        uint32 lastCheckMs = 0;
        uint32 stillSinceMs = 0;
        BotState engine = BOT_STATE_NON_COMBAT; // at the last check
        bool teleported = false;
        uint32 pose = 0;                    // the ready pose this file put on it (an EMOTE_STATE_...), 0 for none
        // the master's last command, until the mode takes it
        bool heard = false;
        bool heardFiltered = false;         // "@tank stay" and the like: may not be meant for this bot
        uint32 heardMs = 0;
        Spot heardSpot;
    };

    std::mutex spotLock;
    std::unordered_map<ObjectGuid, SpotState> spots; // by bot

    // Guard applies: an own bot with the strategy and without "follow" (the stock "follow" whisper adds follow and leaves hold ground on).
    bool HoldsGround(Player* bot, PlayerbotAI* botAI) { return IsOwnMovementBot(bot, botAI) && !botAI->HasStrategy(FOLLOW_ACTION, BOT_STATE_NON_COMBAT); }

    // The mode of an own bot, from its non-combat engine (TofuBot and the stock shortcuts set both).
    Mode ModeOf(PlayerbotAI* botAI)
    {
        if (botAI->HasStrategy(STAY_NAME, BOT_STATE_NON_COMBAT))
            return Mode::FullStay;
        if (botAI->HasStrategy(HOLD_NAME, BOT_STATE_NON_COMBAT) && !botAI->HasStrategy(FOLLOW_ACTION, BOT_STATE_NON_COMBAT))
            return Mode::HoldGround;
        return Mode::None;
    }

    // The bot's spot; false before the first check after its mode came on.
    bool GetSpot(Player* bot, Spot& spot)
    {
        std::lock_guard<std::mutex> guard(spotLock);
        auto it = spots.find(bot->GetGUID());
        if (it == spots.end() || it->second.mode == Mode::None)
            return false;
        spot = it->second.spot;
        return true;
    }

    // Out of combat the bot goes home only after standing still for a while; in combat at once.
    bool MayGoHome(Player* bot)
    {
        if (bot->IsInCombat())
            return true;
        std::lock_guard<std::mutex> guard(spotLock);
        auto it = spots.find(bot->GetGUID());
        return it != spots.end() && it->second.stillSinceMs && getMSTimeDiff(it->second.stillSinceMs, getMSTime()) >= HOME_WAIT_MS;
    }

    bool CanWalkNow(Player* bot)
    {
        return bot->IsAlive() && bot->IsInWorld() && !bot->IsInFlight() && !bot->GetVehicle() && !bot->GetTransport() && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL) && !bot->HasUnitState(UNIT_STATE_ROOT);
    }

    // Ends the bot's movement for good: the core's movement order, not only its current step.
    void Halt(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot->IsAlive() || bot->IsInFlight() || bot->GetVehicle() || bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
            return;
        bot->GetMotionMaster()->Clear();
        bot->GetMotionMaster()->MoveIdle();
        bot->StopMoving();
        botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().Set(nullptr);
    }

    // Keeps the stock "stay" position and the spot equal on Stay. taken: the spot was taken at this check. engineChanged: a fight started or ended since the last one, when stock writes over the position. Returns true when someone else's position became the spot.
    bool SyncStayPosition(Player* bot, PlayerbotAI* botAI, Spot& spot, bool taken, bool engineChanged)
    {
        PositionMap& positions = botAI->GetAiObjectContext()->GetValue<PositionMap&>("position")->Get();
        PositionInfo stay = positions[STAY_NAME];
        bool const fishing = TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), FISHING_TOGGLE);
        if (stay.isSet() && stay.mapId == bot->GetMapId() && (fishing || (!taken && !engineChanged)))
        {
            if (stay.x == spot.x && stay.y == spot.y && stay.z == spot.z)
                return false;
            spot = { stay.mapId, stay.x, stay.y, stay.z };
            return true;
        }
        if (fishing)
            return false;
        stay.Set(spot.x, spot.y, spot.z, spot.mapId);
        positions[STAY_NAME] = stay;
        return false;
    }

    void CheckPress(Player* bot, PlayerbotAI* botAI); // below

    // ---------------------------------------------------------------- the guard's ready pose (Chris, 2026-12-24)

    // The combat stance animation for what the bot carries, and how the weapon is drawn for it.
    std::pair<uint32, SheathState> PoseOf(Player* bot)
    {
        if (bot->getClass() == CLASS_HUNTER)
            if (Item* ranged = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED))
            {
                uint32 const type = ranged->GetTemplate()->SubClass;
                if (type == ITEM_SUBCLASS_WEAPON_BOW)
                    return { EMOTE_STATE_READY_BOW, SHEATH_STATE_RANGED };
                if (type == ITEM_SUBCLASS_WEAPON_GUN || type == ITEM_SUBCLASS_WEAPON_CROSSBOW)
                    return { EMOTE_STATE_READY_RIFLE, SHEATH_STATE_RANGED };
            }
        Item* main = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (!main)
            return { EMOTE_STATE_READY_UNARMED, SHEATH_STATE_UNARMED };
        ItemTemplate const* proto = main->GetTemplate();
        if (proto->InventoryType != INVTYPE_2HWEAPON)
            return { EMOTE_STATE_READY1H, SHEATH_STATE_MELEE };
        bool const pole = proto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM || proto->SubClass == ITEM_SUBCLASS_WEAPON_STAFF;
        return { pole ? EMOTE_STATE_READY2HL : EMOTE_STATE_READY2H, SHEATH_STATE_MELEE };
    }

    // It has a body that can hold a weapon: animal, tree, and moonkin forms have not.
    bool HasHands(Player* bot)
    {
        switch (bot->GetShapeshiftForm())
        {
            case FORM_NONE:
            case FORM_BATTLESTANCE:
            case FORM_DEFENSIVESTANCE:
            case FORM_BERSERKERSTANCE:
            case FORM_SHADOW:
                return true;
            default:
                return false;
        }
    }

    // On Guard, out of combat, standing still on its spot with nothing to do: weapon drawn, in the ready pose. Anything else ends it; in a fight the client animates by itself.
    void CheckPose(Player* bot, PlayerbotAI* botAI)
    {
        uint32 pose = 0;
        Spot spot;
        bool still = false;
        {
            std::lock_guard<std::mutex> guard(spotLock);
            auto it = spots.find(bot->GetGUID());
            if (it == spots.end())
                return;
            pose = it->second.pose;
            still = it->second.mode == Mode::HoldGround && it->second.stillSinceMs && getMSTimeDiff(it->second.stillSinceMs, getMSTime()) >= HOME_WAIT_MS;
            spot = it->second.spot;
        }
        bool const guards = still && bot->IsAlive() && !bot->IsInCombat() && botAI->GetState() == BOT_STATE_NON_COMBAT && spot.mapId == bot->GetMapId() && DistanceFromSpot(bot, spot) <= HOME_MARGIN && bot->getStandState() == UNIT_STAND_STATE_STAND && !bot->IsMounted() && !bot->GetVehicle() && !bot->GetTransport() && !bot->IsInFlight() && !bot->IsInWater() && !bot->HasStealthAura() && !bot->IsNonMeleeSpellCast(false) && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL) && HasHands(bot) && !TofuBots::Tools::Working(bot);
        if (!guards && !pose)
            return;
        std::pair<uint32, SheathState> const wanted = guards ? PoseOf(bot) : std::pair<uint32, SheathState>(0, SHEATH_STATE_UNARMED);
        uint32 const now = bot->GetUInt32Value(UNIT_NPC_EMOTESTATE);
        if (wanted.first == pose && now == pose)
            return;
        // An emote someone else set (a dance) is left alone.
        if (now && now != pose)
        {
            if (!pose)
                return;
        }
        else
        {
            bot->SetUInt32Value(UNIT_NPC_EMOTESTATE, wanted.first);
            if (!bot->IsInCombat())
                bot->SetSheath(wanted.second);
        }
        std::lock_guard<std::mutex> guard(spotLock);
        spots[bot->GetGUID()].pose = now && now != pose ? 0 : wanted.first;
    }

    // A bot that lost its master keeps no pose.
    void DropPose(Player* bot)
    {
        uint32 pose = 0;
        {
            std::lock_guard<std::mutex> guard(spotLock);
            auto it = spots.find(bot->GetGUID());
            if (it == spots.end() || !it->second.pose)
                return;
            pose = it->second.pose;
            it->second.pose = 0;
        }
        if (bot->GetUInt32Value(UNIT_NPC_EMOTESTATE) == pose)
            bot->SetUInt32Value(UNIT_NPC_EMOTESTATE, 0);
    }

    // Every SPOT_CHECK_MS on the bot's own update: takes, keeps, or drops its spot, and ends leftover movement.
    void CheckSpot(Player* bot, PlayerbotAI* botAI)
    {
        uint32 const now = getMSTime();
        {
            std::lock_guard<std::mutex> guard(spotLock);
            auto it = spots.find(bot->GetGUID());
            if (it != spots.end() && it->second.lastCheckMs && getMSTimeDiff(it->second.lastCheckMs, now) < SPOT_CHECK_MS)
                return;
        }
        if (bot->IsBeingTeleported())
            return;
        CheckPress(bot, botAI);
        Mode const mode = IsOwnMovementBot(bot, botAI) ? ModeOf(botAI) : Mode::None;
        BotState const engine = botAI->GetState();
        Spot const here = SpotOf(bot);
        bool const busy = bot->isMoving() || !bot->movespline->Finalized() || bot->IsNonMeleeSpellCast(false) || bot->GetLootGUID();

        Spot spot;
        bool taken = false;
        bool commanded = false;
        bool engineChanged = false;
        {
            std::lock_guard<std::mutex> guard(spotLock);
            SpotState& state = spots[bot->GetGUID()];
            state.lastCheckMs = now;
            if (state.heard && getMSTimeDiff(state.heardMs, now) > HEARD_KEEP_MS)
                state.heard = false;
            if (mode == Mode::None)
            {
                state.mode = Mode::None;
                state.teleported = false;
                state.stillSinceMs = 0;
                return;
            }
            // Dead: the spot waits (a released bot is teleported to its graveyard, and comes back to life at its corpse).
            if (!bot->IsAlive())
            {
                state.mode = mode;
                state.teleported = false;
                state.engine = engine;
                return;
            }
            bool const begins = state.mode == Mode::None;
            engineChanged = state.engine != engine;
            state.mode = mode;
            state.engine = engine;
            if (busy || begins)
                state.stillSinceMs = now;
            bool const still = getMSTimeDiff(state.stillSinceMs, now) >= HOME_WAIT_MS;
            if (state.heard && (begins || !state.heardFiltered) && state.heardSpot.mapId == here.mapId)
            {
                state.spot = state.heardSpot;
                taken = commanded = true;
            }
            else if (begins || state.teleported || bot->GetTransport() || state.spot.mapId != here.mapId || (still && !TofuBots::Tools::Working(bot) && DistanceFromSpot(bot, state.spot) > sPlayerbotAIConfig.ReactDistance))
            {
                state.spot = here;
                taken = true;
            }
            state.heard = false;
            state.teleported = false;
            spot = state.spot;
        }

        if (mode == Mode::FullStay && SyncStayPosition(bot, botAI, spot, taken, engineChanged))
        {
            std::lock_guard<std::mutex> guard(spotLock);
            spots[bot->GetGUID()].spot = spot;
        }
        if (commanded || bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
            Halt(bot, botAI);
    }

    // The master's Stay or Guard command: stock "stay", or a strategy change that adds one of the modes (TofuBot sends "nc +stay,-follow,-hold ground" and "co ..."). filtered: a "@..." prefix picks the bots.
    bool IsSpotCommand(std::string msg, bool& filtered)
    {
        filtered = false;
        std::transform(msg.begin(), msg.end(), msg.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        size_t start = msg.find_first_not_of(' ');
        while (start != std::string::npos && msg[start] == '@')
        {
            filtered = true;
            start = msg.find(' ', start);
            if (start != std::string::npos)
                start = msg.find_first_not_of(' ', start);
        }
        if (start == std::string::npos)
            return false;
        msg = msg.substr(start, msg.find_last_not_of(' ') - start + 1);
        if (msg == STAY_NAME)
            return true;
        if (msg.rfind("nc ", 0) == 0 || msg.rfind("co ", 0) == 0)
            return msg.find("+" + STAY_NAME) != std::string::npos || msg.find("+" + HOLD_NAME) != std::string::npos;
        return false;
    }

    // Notes where the bot stands as its master gives the command; the bot's own update takes it.
    void NoteCommand(Player* master, Player* bot, bool filtered)
    {
        if (!bot || bot == master || !bot->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI || botAI->GetMaster() != master || !IsOwnMovementBot(bot, botAI) || TofuReception::Ignoring(bot))
            return;
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(spotLock);
        SpotState& state = spots[bot->GetGUID()];
        if (state.heardMs && getMSTimeDiff(state.heardMs, now) < HEARD_REPEAT_MS)
            return;
        state.heard = true;
        state.heardFiltered = filtered;
        state.heardMs = now;
        state.heardSpot = SpotOf(bot);
    }

    // ---------------------------------------------------------------- the report after a stance or movement command

    std::string const FOLLOW_TEXT = "Follow";
    std::string const STAY_TEXT = "Stay";
    std::string const HOLD_TEXT = "Guard";
    std::string const DEFENSIVE_TEXT = "Defensive";
    std::string const AGGRESSIVE_TEXT = "Aggressive";
    std::string const PACIFIST_TEXT = "Pacifist";
    std::string const PASSIVE_TEXT = "Passive";

    // What the master asked for and the bot has not confirmed yet; "" = nothing.
    struct Press
    {
        std::string movement;
        uint32 movementMs = 0;
        std::string stance;
        uint32 stanceMs = 0;
    };

    std::mutex pressLock;
    std::unordered_map<ObjectGuid, Press> presses; // by bot

    // The movement mode or stance a line asks for. Only the "nc" half of a button counts: it always carries the setting.
    void ReadPress(std::string msg, std::string& movement, std::string& stance)
    {
        std::transform(msg.begin(), msg.end(), msg.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        size_t const start = msg.find_first_not_of(' ');
        if (start == std::string::npos)
            return;
        msg = msg.substr(start, msg.find_last_not_of(' ') - start + 1);
        if (msg == FOLLOW_ACTION)
            movement = FOLLOW_TEXT;
        else if (msg == STAY_NAME)
            movement = STAY_TEXT;
        if (msg.rfind("nc ", 0) != 0)
            return;
        auto has = [&msg](char const* part) { return msg.find(part) != std::string::npos; };
        if (has("+hold ground"))
            movement = HOLD_TEXT;
        else if (has("+stay"))
            movement = STAY_TEXT;
        else if (has("+follow"))
            movement = FOLLOW_TEXT;
        if (has("+passive"))
            stance = PASSIVE_TEXT;
        else if (has("+pacifist"))
            stance = PACIFIST_TEXT;
        else if (has("+grind"))
            stance = AGGRESSIVE_TEXT;
        else if (has("-grind"))
            stance = DEFENSIVE_TEXT;
    }

    void NotePress(Player* master, Player* bot, std::string const& movement, std::string const& stance)
    {
        if (!bot || bot == master || !bot->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI || botAI->GetMaster() != master || !IsOwnMovementBot(bot, botAI) || TofuReception::Ignoring(bot))
            return;
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(pressLock);
        Press& press = presses[bot->GetGUID()];
        if (!movement.empty())
        {
            press.movement = movement;
            press.movementMs = now;
        }
        if (!stance.empty())
        {
            press.stance = stance;
            press.stanceMs = now;
        }
    }

    // Read from both engines, so a half-applied change does not count as done.
    std::string MovementText(PlayerbotAI* botAI)
    {
        auto either = [botAI](std::string const& name) { return botAI->HasStrategy(name, BOT_STATE_NON_COMBAT) || botAI->HasStrategy(name, BOT_STATE_COMBAT); };
        switch (ModeOf(botAI))
        {
            case Mode::FullStay:
                return STAY_TEXT;
            case Mode::HoldGround:
                return HOLD_TEXT;
            default:
                return botAI->HasStrategy(FOLLOW_ACTION, BOT_STATE_NON_COMBAT) && !either(STAY_NAME) ? FOLLOW_TEXT : "";
        }
    }

    std::string StanceText(PlayerbotAI* botAI)
    {
        auto either = [botAI](char const* name) { return botAI->HasStrategy(name, BOT_STATE_NON_COMBAT) || botAI->HasStrategy(name, BOT_STATE_COMBAT); };
        if (either("passive"))
            return PASSIVE_TEXT;
        if (either("pacifist"))
            return PACIFIST_TEXT;
        return botAI->HasStrategy("grind", BOT_STATE_NON_COMBAT) ? AGGRESSIVE_TEXT : DEFENSIVE_TEXT;
    }

    // On the bot's own update, with every spot check.
    void CheckPress(Player* bot, PlayerbotAI* botAI)
    {
        uint32 const now = getMSTime();
        std::vector<std::string> lines;
        {
            std::lock_guard<std::mutex> guard(pressLock);
            auto it = presses.find(bot->GetGUID());
            if (it == presses.end())
                return;
            auto settle = [now, &lines](std::string& wanted, uint32 sinceMs, std::string const& current)
            {
                if (wanted.empty())
                    return;
                if (wanted == current)
                    lines.push_back(wanted);
                else if (getMSTimeDiff(sinceMs, now) >= PRESS_LIMIT_MS)
                    lines.push_back("Did not switch to " + wanted);
                else
                    return;
                wanted.clear();
            };
            settle(it->second.movement, it->second.movementMs, MovementText(botAI));
            settle(it->second.stance, it->second.stanceMs, StanceText(botAI));
            if (it->second.movement.empty() && it->second.stance.empty())
                presses.erase(it);
        }
        for (std::string const& line : lines)
            TofuBotReport::Say(bot, line);
    }

    // ---------------------------------------------------------------- Guard

    class TofuHoldReturnTrigger : public Trigger
    {
    public:
        TofuHoldReturnTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_HOLD_RETURN, HOLD_CHECK_MS) {}

        bool IsActive() override
        {
            if (!HoldsGround(bot, botAI) || !CanWalkNow(bot))
                return false;
            Spot spot;
            if (!GetSpot(bot, spot) || spot.mapId != bot->GetMapId() || !MayGoHome(bot))
                return false;
            float const away = DistanceFromSpot(bot, spot);
            return bot->IsInCombat() ? away > LEASH + LEASH_SLACK : away > HOME_MARGIN;
        }
    };

    class TofuHoldReturnAction : public MovementAction
    {
    public:
        TofuHoldReturnAction(PlayerbotAI* botAI) : MovementAction(botAI, A_HOLD_RETURN) {}

        bool Execute(Event /*event*/) override
        {
            if (!HoldsGround(bot, botAI) || !CanWalkNow(bot))
                return false;
            Spot spot;
            if (!GetSpot(bot, spot) || spot.mapId != bot->GetMapId())
                return false;
            return MoveTo(spot.mapId, spot.x, spot.y, spot.z);
        }
    };

    class TofuHoldMultiplier : public Multiplier
    {
    public:
        TofuHoldMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_HOLD) {}

        float GetValue(Action* action) override
        {
            if (!action || !HoldsGround(bot, botAI))
                return 1.0f;
            std::string const name = action->getName();
            if (FLEE.count(name) || name == FOLLOW_ACTION)
                return 0.0f;
            if (name == SUMMON || name == A_HOLD_RETURN)
                return 1.0f;

            Spot spot;
            if (!GetSpot(bot, spot))
                return 1.0f;
            if (ReachTargetAction* reach = dynamic_cast<ReachTargetAction*>(action))
            {
                Unit* target = reach->GetTarget();
                if (target && (target->GetMapId() != spot.mapId || DistanceFromSpot(target, spot) > LEASH + ReachFor(botAI, name)))
                    return 0.0f;
                return 1.0f;
            }
            if (MOVEMENT_SPELLS.count(name))
            {
                Unit* target = action->GetTarget();
                if (target && (target->GetMapId() != spot.mapId || DistanceFromSpot(target, spot) > LEASH))
                    return 0.0f;
                return 1.0f;
            }
            if (AI_MOVES.count(name) && DistanceFromSpot(bot, spot) > LEASH + LEASH_SLACK)
                return 0.0f;
            return 1.0f;
        }
    };

    class TofuHoldGroundStrategy : public Strategy
    {
    public:
        TofuHoldGroundStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return HOLD_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // above stock reach melee and reach spell (ACTION_HIGH + 1), loot, and follow
            triggers.push_back(new TriggerNode(T_HOLD_RETURN, { NextAction(A_HOLD_RETURN, ACTION_MOVE + 8.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuHoldMultiplier(botAI)); }
    };

    // ---------------------------------------------------------------- Stay

    class TofuFullStayMultiplier : public Multiplier
    {
    public:
        TofuFullStayMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_FULL_STAY) {}

        float GetValue(Action* action) override
        {
            if (!action || !IsOwnMovementBot(bot, botAI))
                return 1.0f;
            std::string const name = action->getName();
            if (AI_MOVES.count(name) || MOVEMENT_SPELLS.count(name) || name == A_HOLD_RETURN)
                return 0.0f;
            if (dynamic_cast<ReachTargetAction*>(action))
                return 0.0f;
            if (dynamic_cast<ReturnToStayPositionAction*>(action) && (!CanWalkNow(bot) || !MayGoHome(bot)))
                return 0.0f;
            return 1.0f;
        }
    };

    class TofuFullStayStrategy : public StayStrategy
    {
    public:
        TofuFullStayStrategy(PlayerbotAI* botAI) : StayStrategy(botAI) {}

        std::string const getName() override { return STAY_NAME; }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            StayStrategy::InitMultipliers(multipliers);
            multipliers.push_back(new TofuFullStayMultiplier(botAI));
        }
    };

    // ---------------------------------------------------------------- Follow reach check

    struct ReachState
    {
        uint32 fails = 0;
        bool unreachable = false;
        bool told = false;
    };

    std::mutex reachLock;
    std::unordered_map<ObjectGuid, ReachState> reachStates; // by bot

    bool Unreachable(Player* bot)
    {
        std::lock_guard<std::mutex> guard(reachLock);
        auto it = reachStates.find(bot->GetGUID());
        return it != reachStates.end() && it->second.unreachable;
    }

    // Whether the check applies now; when it does not, the state is cleared.
    bool ReachCheckApplies(Player* bot, PlayerbotAI* botAI, Player* master)
    {
        return IsOwnMovementBot(bot, botAI) && master && bot->IsAlive() && bot->IsInWorld() && !bot->IsInCombat() && botAI->HasStrategy(FOLLOW_ACTION, BOT_STATE_NON_COMBAT) && !botAI->HasStrategy(STAY_NAME, BOT_STATE_NON_COMBAT) && !bot->IsInFlight() && !bot->GetTransport() && !bot->GetVehicle();
    }

    // True when there is no way to walk to the master now; false when he is reachable or the check cannot tell.
    bool NoWayTo(Player* bot, Player* master)
    {
        if (!master->IsInWorld() || master->IsBeingTeleported() || bot->IsBeingTeleported())
            return false;
        if (master->GetMapId() != bot->GetMapId() || master->GetInstanceId() != bot->GetInstanceId())
            return true;
        if (master->IsInFlight() || master->GetTransport() || master->GetVehicle() || master->IsFlying() || bot->CanFly())
            return false;
        if (bot->GetExactDist(master) <= REACH_MIN_DISTANCE)
            return false;
        PathGenerator path(bot);
        path.CalculatePath(master->GetPositionX(), master->GetPositionY(), master->GetPositionZ(), false);
        PathType const type = path.GetPathType();
        if (type & PATHFIND_NOPATH)
            return true;
        if (type & PATHFIND_INCOMPLETE)
        {
            // A long path is cut at the path finder's length cap and still ends much closer to him; a blocked one ends where the bot can get no closer.
            G3D::Vector3 const& end = path.GetActualEndPosition();
            float const endToMaster = master->GetExactDist(end.x, end.y, end.z);
            return endToMaster > PATH_END_MARGIN && endToMaster > bot->GetExactDist(master) - PATH_PROGRESS;
        }
        return false;
    }

    class TofuFollowReachTrigger : public Trigger
    {
    public:
        TofuFollowReachTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_REACH, REACH_CHECK_MS) {}

        // Updates the state; active once, when the bot has just become unreachable.
        bool IsActive() override
        {
            if (!bot)
                return false;
            Player* master = botAI->GetMaster();
            bool const applies = ReachCheckApplies(bot, botAI, master);
            bool const noWay = applies && NoWayTo(bot, master);
            std::lock_guard<std::mutex> guard(reachLock);
            ReachState& state = reachStates[bot->GetGUID()];
            if (!noWay)
            {
                state.fails = 0;
                state.unreachable = false;
                if (applies)
                    state.told = false;
                return false;
            }
            if (state.unreachable)
                return false;
            if (++state.fails < REACH_FAILS_NEEDED)
                return false;
            state.unreachable = true;
            return true;
        }
    };

    class TofuFollowReachStopAction : public Action
    {
    public:
        TofuFollowReachStopAction(PlayerbotAI* botAI) : Action(botAI, A_REACH_STOP) {}

        bool Execute(Event /*event*/) override
        {
            if (!bot)
                return false;
            bot->StopMoving();
            bot->GetMotionMaster()->Clear();
            bot->GetMotionMaster()->MoveIdle();
            bool tell = false;
            {
                std::lock_guard<std::mutex> guard(reachLock);
                ReachState& state = reachStates[bot->GetGUID()];
                tell = !state.told;
                state.told = true;
            }
            if (tell)
                botAI->TellMaster(UNREACHABLE_TEXT);
            return true;
        }
    };

    class TofuFollowReachMultiplier : public Multiplier
    {
    public:
        TofuFollowReachMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_REACH) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot || action->getName() != FOLLOW_ACTION)
                return 1.0f;
            return Unreachable(bot) ? 0.0f : 1.0f;
        }
    };

    class TofuFollowReachStrategy : public Strategy
    {
    public:
        TofuFollowReachStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return REACH_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // above stock follow (ACTION_IDLE + 1 to ACTION_MOVE)
            triggers.push_back(new TriggerNode(T_REACH, { NextAction(A_REACH_STOP, ACTION_MOVE + 9.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override { multipliers.push_back(new TofuFollowReachMultiplier(botAI)); }
    };

    // ---------------------------------------------------------------- registration

    class TofuMovementStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuMovementStrategyContext()
        {
            creators[STAY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuFullStayStrategy(botAI); };
            creators[HOLD_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuHoldGroundStrategy(botAI); };
            creators[REACH_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuFollowReachStrategy(botAI); };
        }
    };

    class TofuMovementTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuMovementTriggerContext()
        {
            creators[T_HOLD_RETURN] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuHoldReturnTrigger(botAI); };
            creators[T_REACH] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuFollowReachTrigger(botAI); };
        }
    };

    class TofuMovementActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuMovementActionContext()
        {
            creators[A_HOLD_RETURN] = [](PlayerbotAI* botAI) -> Action* { return new TofuHoldReturnAction(botAI); };
            creators[A_REACH_STOP] = [](PlayerbotAI* botAI) -> Action* { return new TofuFollowReachStopAction(botAI); };
        }
    };

    void AppendStrategy(std::string& list)
    {
        if (list.find(REACH_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += REACH_ENTRY;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuMovementStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuMovementTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuMovementActionContext());
    }
}

bool TofuBots::Stances::MayWalkTo(Player* bot, PlayerbotAI* botAI, WorldObject const* target, float reach)
{
    if (botAI->HasStrategy(STAY_NAME, BOT_STATE_NON_COMBAT))
        return false;
    Spot spot;
    if (!enable || ModeOf(botAI) != Mode::HoldGround || !GetSpot(bot, spot))
        return true;
    return target->GetMapId() == spot.mapId && DistanceFromSpot(target, spot) <= LEASH + reach;
}

void TofuBots::Stances::SpotMoved(Player* bot)
{
    std::lock_guard<std::mutex> guard(spotLock);
    auto it = spots.find(bot->GetGUID());
    if (it != spots.end())
        it->second.teleported = true;
}

class TofuBotStances_WorldScript : public WorldScript
{
public:
    TofuBotStances_WorldScript() : WorldScript("TofuBotStances_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool reload) override
    {
        if (!reload)
            LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
            if (!enable)
                return;
            RegisterIn<WarriorAiObjectContext>();
            RegisterIn<PaladinAiObjectContext>();
            RegisterIn<DruidAiObjectContext>();
            RegisterIn<DKAiObjectContext>();
            RegisterIn<HunterAiObjectContext>();
            RegisterIn<MageAiObjectContext>();
            RegisterIn<PriestAiObjectContext>();
            RegisterIn<RogueAiObjectContext>();
            RegisterIn<ShamanAiObjectContext>();
            RegisterIn<WarlockAiObjectContext>();
            LOG_INFO("module", "TofuBotsAdjustments: movement modes for own bots enabled (Follow with a reach check every {} s, Guard with a {:.0f}-yard leash, Stay; the spot is where the bot stood at the command; random bots keep stock stay).", REACH_CHECK_MS / IN_MILLISECONDS, LEASH);
        }
        if (enable)
            AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotStances_PlayerScript : public PlayerScript
{
public:
    TofuBotStances_PlayerScript() : PlayerScript("TofuBotStances_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_BEFORE_TELEPORT, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) {}

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!enable || !player || !player->IsInWorld())
            return;
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
        {
            if (botAI->GetMaster() && botAI->GetMaster() != player)
            {
                CheckSpot(player, botAI);
                CheckPose(player, botAI);
            }
            else
                DropPose(player);
        }
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        {
            std::lock_guard<std::mutex> guard(spotLock);
            spots.erase(player->GetGUID());
        }
        std::lock_guard<std::mutex> guard(pressLock);
        presses.erase(player->GetGUID());
    }

    // A teleport (a summon) moves the spot along; one by a spell of the bot (Blink) does not. Never blocks it.
    bool OnPlayerBeforeTeleport(Player* player, uint32 /*mapid*/, float /*x*/, float /*y*/, float /*z*/, float /*orientation*/, uint32 options, Unit* /*target*/) override
    {
        if (!enable || !player || (options & TELE_TO_SPELL))
            return true;
        std::lock_guard<std::mutex> guard(spotLock);
        auto it = spots.find(player->GetGUID());
        if (it != spots.end())
            it->second.teleported = true;
        return true;
    }

    // The commands are only noted, never blocked.
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Player* receiver) override
    {
        bool filtered = false;
        if (enable && player && receiver && IsSpotCommand(msg, filtered))
            NoteCommand(player, receiver, filtered);
        std::string movement, stance;
        if (enable && player && receiver)
            ReadPress(msg, movement, stance);
        if (!movement.empty() || !stance.empty())
            NotePress(player, receiver, movement, stance);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Group* group) override
    {
        if (!enable || !player || !group)
            return true;
        bool filtered = false;
        bool const spot = IsSpotCommand(msg, filtered);
        std::string movement, stance;
        ReadPress(msg, movement, stance);
        bool const press = !movement.empty() || !stance.empty();
        if (!spot && !press)
            return true;
        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
        {
            if (spot)
                NoteCommand(player, itr->GetSource(), filtered);
            if (press)
                NotePress(player, itr->GetSource(), movement, stance);
        }
        return true;
    }
};

void AddSC_tofubots_stances()
{
    new TofuBotStances_PlayerScript();
    new TofuBotStances_WorldScript();
}
