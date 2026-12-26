/*
 * mod-tofubots-adjustments, group flights (Tofu Worldview): a player's own bots learn the flight paths he learns, and fly with him when his instant flight is off.
 *
 * - Learning: PlayerScript::OnPlayerLearnTaxiNode for a client player, and his talk to a flight master (CMSG_GOSSIP_HELLO, CMSG_TAXIQUERYAVAILABLENODES), queue the node; the world thread teaches it to every own bot of his that is online, wherever it is (the bots can be on other maps, so never from his map thread). A bot of the side that has no flights from that node does not learn it.
 * - Group flight: ServerScript::CanPacketReceive for CMSG_ACTIVATETAXI and CMSG_ACTIVATETAXIEXPRESS runs in WorldSession::Update just before the handler, on the player's map thread (both opcodes are PROCESS_THREADSAFE). With instant flight off it checks every own bot (same map, close enough, alive, free, knows every stop) and the fares. When someone cannot board, or he cannot cover what the bots are short, the packet is dropped, so the core never starts the flight and no gold moves; he is told why and the flight master's menu is opened again for the instant flight option. Otherwise the core handles the packet as usual, and the world thread, once he is in the air, moves the missing gold and sends the bots after him one by one.
 * - With instant flight on, or when the core itself would refuse him (mounted, in combat, stop not learned), nothing here runs and the bots stay. The playerbots fork's stock "taxi" action leaves own bots alone while this is on (TofuAutonomousAlt::LeavesFlightsToTofuBots).
 * - A bot has its own instant flight switch, on by default, which would teleport it: it is turned off for the takeoff call and put back.
 * - Remembered switch: the core keeps the switch in memory only and turns it on at every login. It is saved per character in character_settings (source SETTING_SOURCE, index 0: 1 = off) and put back at login. Player has no getter for it, see ReadInstantFlight.
 */

#include "BotChannel.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "Group.h"
#include "Log.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WaypointMovementGenerator.h"
#include "World.h"
#include "WorldPacket.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace
{
    std::string const SETTING_SOURCE = "mod-tofubots-flights";
    constexpr uint32 SETTING_INSTANT_OFF = 0;                       // 1 = the player turned instant flight off
    constexpr uint32 MAIN_TAKEOFF_MS = 3 * IN_MILLISECONDS;         // the core took the packet but the player is still on the ground: drop the group flight
    constexpr uint32 BOT_TAKEOFF_MS = 6 * IN_MILLISECONDS;          // a bot that cannot take off (a fight, a stun) is tried again this long
    constexpr uint32 BOT_RETRY_MS = 500;
    constexpr uint32 MAX_NODES = 64;

    struct Settings
    {
        bool enable = false;
        bool rememberToggle = false;
        float range = 60.0f;
        uint32 delayMinMs = 500;
        uint32 delayMaxMs = 1500;
        bool log = false;
    };

    Settings settings;

    // Player::m_isInstantFlightOn is private and has no getter. An explicit template instantiation may name a private member, which gives read access without a core patch.
    template <bool Player::*Member>
    struct InstantFlightReader
    {
        friend bool ReadInstantFlight(Player const& player) { return player.*Member; }
    };
    bool ReadInstantFlight(Player const& player);
    template struct InstantFlightReader<&Player::m_isInstantFlightOn>;

    struct Passenger
    {
        ObjectGuid guid;
        std::string name;
        uint32 fare = 0;
        uint32 launchMs = 0;    // getMSTime() of its takeoff
    };

    struct GroupFlight
    {
        ObjectGuid main;
        ObjectGuid flightMaster;
        std::vector<uint32> nodes;
        std::vector<Passenger> passengers;
        uint32 mainLaterFare = 0;   // what the core still charges him for the legs after the first
        uint32 startMs = 0;
        bool airborne = false;      // he took off and the gold is settled
    };

    struct LearnRequest
    {
        ObjectGuid main;
        uint32 node = 0;

        bool operator==(LearnRequest const& other) const { return main == other.main && node == other.node; }
    };

    // Filled by hooks on map threads, taken by the world thread.
    std::mutex lock;
    std::vector<LearnRequest> learnQueue;
    std::vector<GroupFlight> newFlights;
    std::unordered_set<ObjectGuid> toggleChecks;

    // World thread only.
    std::vector<GroupFlight> flights;
    std::unordered_set<ObjectGuid> flyingBots;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Flights.Enable", false);
        s.rememberToggle = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Flights.RememberToggle", false);
        s.range = std::clamp(sConfigMgr->GetOption<float>("TofuBotsAdjustments.Flights.Range", 60.0f), 10.0f, 200.0f);
        s.delayMinMs = std::min<uint32>(sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Flights.DelayMinMs", 500), 10000);
        s.delayMaxMs = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Flights.DelayMaxMs", 1500), s.delayMinMs, 10000);
        s.log = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Flights.Log", false);
        settings = s;
        TofuAutonomousAlt::SetGroupFlights(s.enable);
    }

    std::string Money(uint64 copper)
    {
        std::string text;
        if (uint64 const gold = copper / GOLD)
            text += std::to_string(gold) + "g ";
        if (uint64 const silver = (copper % GOLD) / SILVER)
            text += std::to_string(silver) + "s ";
        if (uint64 const rest = copper % SILVER; rest || text.empty())
            text += std::to_string(rest) + "c ";
        text.pop_back();
        return text;
    }

    std::string NodeName(uint32 node)
    {
        TaxiNodesEntry const* entry = sTaxiNodesStore.LookupEntry(node);
        return entry && entry->name[0] ? entry->name[0] : "stop " + std::to_string(node);
    }

    bool Knows(Player* player, uint32 node)
    {
        return player->isTaxiCheater() || player->m_taxi.IsTaximaskNodeKnown(node);
    }

    // The player's side has flights from this node (the test of ObjectMgr::GetNearestTaxiNode, with its exception for the Death Knights' flight in Acherus).
    bool SideHasNode(Player* player, uint32 node)
    {
        TaxiNodesEntry const* entry = sTaxiNodesStore.LookupEntry(node);
        return entry && (entry->MountCreatureID[player->GetTeamId(true) == TEAM_ALLIANCE ? 1 : 0] || entry->MountCreatureID[0] == 32981);
    }

    // Every own bot of this player that is online: the bots he brought online, and his bots in his group (an autonomous alt he invited).
    std::vector<Player*> OwnBotsOf(Player* main)
    {
        std::vector<Player*> bots;
        auto add = [&](Player* bot)
        {
            if (!bot || bot == main || std::find(bots.begin(), bots.end(), bot) != bots.end() || !TofuBots::IsOwnBot(bot))
                return;
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            if (botAI && botAI->GetMaster() == main && !TofuReception::Ignoring(bot)) // an ignoring bot stays where it is and keeps nobody on the ground
                bots.push_back(bot);
        };
        if (PlayerbotMgr* mgr = GET_PLAYERBOT_MGR(main))
            for (auto it = mgr->GetPlayerBotsBegin(); it != mgr->GetPlayerBotsEnd(); ++it)
                add(it->second);
        if (Group* group = main->GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                add(ref->GetSource());
        return bots;
    }

    // What the core charges for this flight, leg by leg (Player::ActivateTaxiPathTo and FlightPathMovementGenerator::LoadPath round each leg up). Nothing when two stops have no path between them.
    std::optional<std::vector<uint32>> LegFares(Player* player, std::vector<uint32> const& nodes, Creature* flightMaster)
    {
        float const discount = player->GetReputationPriceDiscount(flightMaster);
        std::vector<uint32> fares;
        for (size_t i = 1; i < nodes.size(); ++i)
        {
            uint32 path = 0;
            uint32 cost = 0;
            sObjectMgr->GetTaxiPath(nodes[i - 1], nodes[i], path, cost);
            if (!path)
                return std::nullopt;
            fares.push_back(static_cast<uint32>(std::ceil(cost * discount)));
        }
        return fares;
    }

    uint32 Sum(std::vector<uint32> const& values)
    {
        uint32 total = 0;
        for (uint32 value : values)
            total += value;
        return total;
    }

    // Why this bot cannot board, or an empty text. Main's map thread: a bot on another map is not read any further.
    std::string WhyNotAboard(Player* main, Player* bot, std::vector<uint32> const& nodes)
    {
        if (!bot->IsInWorld() || bot->IsBeingTeleported())
            return "is still loading";
        if (bot->FindMap() != main->FindMap())
            return "is on another map";
        if (!bot->IsAlive())
            return "is dead";
        if (bot->IsInFlight())
            return "is already on a flight";
        if (bot->IsInCombat())
            return "is in combat";
        if (bot->GetVehicle())
            return "is in a vehicle";
        if (bot->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_ROOT))
            return "cannot move";
        float const distance = bot->GetDistance(main);
        if (distance > settings.range)
            return Acore::StringFormat("is {} yards away", static_cast<uint32>(distance));
        if (!SideHasNode(bot, nodes.front()))
            return "cannot use the other faction's flight master";
        for (uint32 node : nodes)
            if (!Knows(bot, node))
                return "has not learned " + NodeName(node);
        return "";
    }

    bool InstantFlight(Player* player)
    {
        uint32 const mode = sWorld->getIntConfig(CONFIG_INSTANT_TAXI);
        return mode == 1 || (mode == 2 && ReadInstantFlight(*player));
    }

    // Drops the flight: tells the client, says why, and opens the flight master's menu again, which has the core's instant flight option.
    bool Refuse(Player* main, Creature* flightMaster, ActivateTaxiReply reply, std::vector<std::string> const& lines, uint32 ownFare)
    {
        main->GetSession()->SendActivateTaxiReply(reply);
        ChatHandler handler(main->GetSession());
        for (std::string const& line : lines)
            handler.SendSysMessage(line);
        if (sWorld->getIntConfig(CONFIG_INSTANT_TAXI) == 2)
        {
            handler.SendSysMessage(Acore::StringFormat("To go alone for {}, turn instant flight on at the flight master, then summon your bots.", Money(ownFare)));
            main->PrepareGossipMenu(flightMaster, flightMaster->GetGossipMenuId(), true);
            main->SendPreparedGossip(flightMaster);
        }
        if (settings.log)
            for (std::string const& line : lines)
                LOG_INFO("module", "TofuBotsAdjustments: flight of {}: {}", main->GetName(), line);
        return false;
    }

    // The player asked for a flight. False = drop the packet.
    bool OnFlightRequest(Player* main, ObjectGuid flightMasterGuid, std::vector<uint32> const& nodes)
    {
        if (nodes.size() < 2 || InstantFlight(main))
            return true;
        Creature* flightMaster = main->GetNPCIfCanInteractWith(flightMasterGuid, UNIT_NPC_FLAG_FLIGHTMASTER);
        // The core refuses these itself, with its own error.
        if (!flightMaster || main->IsMounted() || main->IsInDisallowedMountForm() || main->IsInCombat() || main->IsInFlight() || main->IsNonMeleeSpellCast(false) || main->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_ROOT) || main->GetSession()->IsLoggingOut())
            return true;
        for (uint32 node : nodes)
            if (!Knows(main, node))
                return true;
        std::optional<std::vector<uint32>> const mainLegs = LegFares(main, nodes, flightMaster);
        if (!mainLegs)
            return true;
        std::vector<Player*> const bots = OwnBotsOf(main);
        if (bots.empty())
            return true;

        uint32 const mainFare = Sum(*mainLegs);
        // Report standard: one line for the count, then one per reason with its bots ("Is in combat: a, b."; a distance per bot in parentheses).
        std::vector<TofuBotReport::BotResult> cannot;
        for (Player* bot : bots)
        {
            std::string const why = WhyNotAboard(main, bot, nodes);
            if (why.empty())
                continue;
            TofuBotReport::BotResult r;
            r.bot = bot->GetName();
            if (why.compare(0, 3, "is ") == 0 && why.find(" yards away") != std::string::npos)
            {
                r.result = "Too far away";
                r.detail = why.substr(3, why.find(" away") - 3);
            }
            else
                r.result = why;
            cannot.push_back(r);
        }
        if (!cannot.empty())
        {
            std::vector<std::string> lines = { "Flight failed, " + std::to_string(cannot.size()) + "/" + std::to_string(bots.size()) + (bots.size() == 1 ? " bot cannot board." : " bots cannot board.") };
            std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> byReason;
            for (TofuBotReport::BotResult const& r : cannot)
            {
                auto it = std::find_if(byReason.begin(), byReason.end(), [&r](auto const& g) { return g.first == r.result; });
                if (it == byReason.end())
                    byReason.push_back({ r.result, { { r.bot, r.detail } } });
                else
                    it->second.push_back({ r.bot, r.detail });
            }
            for (auto const& [reason, names] : byReason)
                for (std::string const& line : TofuBotReport::ResultLines(reason, names))
                    lines.push_back(line);
            return Refuse(main, flightMaster, ERR_TAXIPLAYERBUSY, lines, mainFare);
        }

        GroupFlight flight;
        flight.main = main->GetGUID();
        flight.flightMaster = flightMasterGuid;
        flight.nodes = nodes;
        flight.mainLaterFare = mainFare - mainLegs->front();
        flight.startMs = getMSTime();
        uint64 fares = mainFare;
        uint64 missing = 0; // what the bots cannot pay themselves
        for (Player* bot : bots)
        {
            std::optional<std::vector<uint32>> const legs = LegFares(bot, nodes, flightMaster);
            if (!legs)
                return true;
            Passenger passenger;
            passenger.guid = bot->GetGUID();
            passenger.name = bot->GetName();
            passenger.fare = Sum(*legs);
            fares += passenger.fare;
            if (passenger.fare > bot->GetMoney())
                missing += passenger.fare - bot->GetMoney();
            flight.passengers.push_back(passenger);
        }

        uint64 const needed = mainFare + missing;
        if (needed > main->GetMoney())
            return Refuse(main, flightMaster, ERR_TAXINOTENOUGHMONEY,
                { Acore::StringFormat("Flight failed: you are {} short.", Money(needed - main->GetMoney())),
                  Acore::StringFormat("The whole group costs {}. Your share is {}: {} for you and {} your bots cannot pay. You have {}.", Money(fares), Money(needed), Money(mainFare), Money(missing), Money(main->GetMoney())) },
                mainFare);

        std::lock_guard<std::mutex> guard(lock);
        newFlights.push_back(std::move(flight));
        return true;
    }

    void QueueLearn(ObjectGuid main, uint32 node)
    {
        LearnRequest const request{ main, node };
        std::lock_guard<std::mutex> guard(lock);
        if (std::find(learnQueue.begin(), learnQueue.end(), request) == learnQueue.end())
            learnQueue.push_back(request);
    }

    // World thread.
    void Teach(LearnRequest const& request)
    {
        Player* main = ObjectAccessor::FindConnectedPlayer(request.main);
        if (!main)
            return;
        std::vector<std::string> names;
        for (Player* bot : OwnBotsOf(main))
        {
            if (Knows(bot, request.node) || !SideHasNode(bot, request.node))
                continue;
            bot->GetSession()->SendDiscoverNewTaxiNode(request.node);
            names.push_back(bot->GetName());
        }
        if (names.empty())
            return;
        std::vector<std::pair<std::string, std::string>> named;
        for (std::string const& name : names)
            named.push_back({ name, "" });
        for (std::string const& line : TofuBotReport::ResultLines("Learned the flight path " + NodeName(request.node), named, OwnBotsOf(main).size()))
        {
            TofuBots::Channel::MasterLine(main, line);
            if (settings.log)
                LOG_INFO("module", "TofuBotsAdjustments: bots of {}: {}", main->GetName(), line);
        }
    }

    // World thread, once the player is in the air: he pays what his bots are short, and each bot gets its takeoff time.
    void SettleAndSchedule(GroupFlight& flight, Player* main, uint32 now)
    {
        std::vector<std::pair<std::string, std::string>> paid, stayed;
        uint32 launch = now;
        for (auto it = flight.passengers.begin(); it != flight.passengers.end();)
        {
            Player* bot = ObjectAccessor::FindPlayer(it->guid);
            PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
            if (!botAI || botAI->GetMaster() != main)
            {
                it = flight.passengers.erase(it);
                continue;
            }
            if (it->fare > bot->GetMoney())
            {
                uint32 const share = it->fare - bot->GetMoney();
                // His later legs stay covered: the check before takeoff counted them, so this only fails when his gold changed in between.
                if (uint64(share) + flight.mainLaterFare > main->GetMoney())
                {
                    stayed.push_back({ it->name, "" });
                    it = flight.passengers.erase(it);
                    continue;
                }
                main->ModifyMoney(-static_cast<int32>(share));
                bot->ModifyMoney(static_cast<int32>(share));
                paid.push_back({ it->name, Money(share) });
                LOG_INFO("module", "TofuBotsAdjustments: {} paid {} copper toward the flight of {} to {}.", main->GetName(), share, bot->GetName(), NodeName(flight.nodes.back()));
            }
            launch += urand(settings.delayMinMs, settings.delayMaxMs);
            it->launchMs = launch;
            // Holds the bot at the flight master, or it would run after him.
            botAI->SetNextCheckDelay(launch - now + BOT_RETRY_MS);
            ++it;
        }
        // Report standard: one line per result with its bots.
        if (!stayed.empty())
            for (std::string const& line : TofuBotReport::ResultLines("Stayed behind, you no longer have the gold for their fares", stayed))
                TofuBots::Channel::MasterLine(main, line);
        if (!paid.empty())
            for (std::string const& line : TofuBotReport::ResultLines("You paid the fare", paid))
                TofuBots::Channel::MasterLine(main, line);
        flight.airborne = true;
    }

    // World thread. True when the bot took off.
    bool TakeOff(GroupFlight const& flight, Player* bot)
    {
        if (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported() || bot->IsInFlight())
            return false;
        Creature* flightMaster = ObjectAccessor::GetCreature(*bot, flight.flightMaster);
        if (!flightMaster)
            return false;

        bot->InterruptNonMeleeSpells(false);
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        if (bot->IsInDisallowedMountForm())
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        if (!bot->IsStandState())
            bot->SetStandState(UNIT_STAND_STATE_STAND);
        bot->SetCanTeleport(true);

        bool const instant = ReadInstantFlight(*bot);
        if (instant)
            bot->ToggleInstantFlight();
        bool const flying = bot->ActivateTaxiPathTo(flight.nodes, flightMaster, 0);
        if (instant)
            bot->ToggleInstantFlight();
        return flying;
    }

    // World thread. True when nothing is left to do for this flight.
    bool UpdateFlight(GroupFlight& flight, uint32 now)
    {
        Player* main = ObjectAccessor::FindConnectedPlayer(flight.main);
        if (!flight.airborne)
        {
            if (!main)
                return true;
            if (!main->IsInFlight())
                return getMSTimeDiff(flight.startMs, now) > MAIN_TAKEOFF_MS;
            SettleAndSchedule(flight, main, now);
        }

        std::vector<std::pair<std::string, std::string>> grounded;
        for (auto it = flight.passengers.begin(); it != flight.passengers.end();)
        {
            // Signed difference, so a takeoff time that is still ahead is not taken for one long past.
            int32 const late = static_cast<int32>(now - it->launchMs);
            if (late < 0)
            {
                ++it;
                continue;
            }
            Player* bot = ObjectAccessor::FindPlayer(it->guid);
            if (bot && TakeOff(flight, bot))
            {
                flyingBots.insert(it->guid);
                if (settings.log)
                    LOG_INFO("module", "TofuBotsAdjustments: {} took off for {}.", it->name, NodeName(flight.nodes.back()));
                it = flight.passengers.erase(it);
                continue;
            }
            if (bot && static_cast<uint32>(late) < BOT_TAKEOFF_MS)
            {
                if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
                    if (!bot->IsInCombat())
                        botAI->SetNextCheckDelay(BOT_RETRY_MS);
                ++it;
                continue;
            }
            grounded.push_back({ it->name, "" });
            it = flight.passengers.erase(it);
        }
        if (main && !grounded.empty())
            for (std::string const& line : TofuBotReport::ResultLines("Could not take off, summon them when you land", grounded))
                TofuBots::Channel::MasterLine(main, line);
        return flight.passengers.empty();
    }

    // World thread: a flight that crosses to another map waits for the client's answer at the border (HandleMoveSplineDoneOpcode), which a bot never sends. The same steps as playerbots' NewRpgTravelFlightAction::ContinueCrossMapTaxi, which runs only for bots on a flight of their own.
    void ContinueAcrossMaps(Player* bot)
    {
        if (bot->IsBeingTeleported() || !bot->movespline->Finalized())
            return;
        MotionMaster* motion = bot->GetMotionMaster();
        if (motion->GetCurrentMovementGeneratorType() != FLIGHT_MOTION_TYPE)
            return;
        uint32 const next = bot->m_taxi.GetTaxiDestination();
        TaxiNodesEntry const* nextNode = next ? sTaxiNodesStore.LookupEntry(next) : nullptr;
        if (!nextNode || nextNode->map_id == bot->GetMapId())
            return;
        FlightPathMovementGenerator* path = dynamic_cast<FlightPathMovementGenerator*>(motion->top());
        if (!path)
            return;
        path->SetCurrentNodeAfterTeleport();
        if (path->HasArrived())
            return;
        TaxiPathNodeEntry const* node = path->GetPath()[path->GetCurrentNode()];
        path->SkipCurrentNode();
        bot->TeleportTo(nextNode->map_id, node->x, node->y, node->z, bot->GetOrientation(), TELE_TO_NOT_LEAVE_TAXI);
    }

    void UpdateFlyingBots()
    {
        for (auto it = flyingBots.begin(); it != flyingBots.end();)
        {
            Player* bot = ObjectAccessor::FindConnectedPlayer(*it);
            if (!bot || (!bot->IsInFlight() && !bot->IsBeingTeleported()))
            {
                it = flyingBots.erase(it);
                continue;
            }
            if (bot->IsInWorld())
                ContinueAcrossMaps(bot);
            ++it;
        }
    }

    // World thread: the player used a flight master's menu; save the switch when it changed.
    void SaveToggle(ObjectGuid guid)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (!player)
            return;
        uint32 const off = ReadInstantFlight(*player) ? 0 : 1;
        if (player->GetPlayerSetting(SETTING_SOURCE, SETTING_INSTANT_OFF).value != off)
            player->UpdatePlayerSetting(SETTING_SOURCE, SETTING_INSTANT_OFF, off);
    }
}

class TofuBotFlights_ServerScript : public ServerScript
{
public:
    TofuBotFlights_ServerScript() : ServerScript("TofuBotFlights_ServerScript", { SERVERHOOK_CAN_PACKET_RECEIVE }) {}

    // WorldSession::Update, just before the handler, on the player's map thread or the world thread.
    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        uint16 const opcode = packet.GetOpcode();
        if (opcode != CMSG_ACTIVATETAXI && opcode != CMSG_ACTIVATETAXIEXPRESS && opcode != CMSG_GOSSIP_HELLO && opcode != CMSG_TAXIQUERYAVAILABLENODES && opcode != CMSG_GOSSIP_SELECT_OPTION)
            return true;
        if (!settings.enable && !settings.rememberToggle)
            return true;
        Player* player = session ? session->GetPlayer() : nullptr;
        if (!player || !player->IsInWorld() || packet.size() < sizeof(uint64) || !TofuBots::IsClientPlayer(player))
            return true;
        ObjectGuid const guid(packet.read<uint64>(0));

        if (opcode == CMSG_GOSSIP_SELECT_OPTION)
        {
            if (settings.rememberToggle && player->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_FLIGHTMASTER))
            {
                std::lock_guard<std::mutex> guard(lock);
                toggleChecks.insert(player->GetGUID());
            }
            return true;
        }
        if (!settings.enable)
            return true;

        if (opcode == CMSG_GOSSIP_HELLO || opcode == CMSG_TAXIQUERYAVAILABLENODES)
        {
            if (Creature* flightMaster = player->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_FLIGHTMASTER))
                if (uint32 const node = sObjectMgr->GetNearestTaxiNode(*flightMaster, player->GetTeamId(true)))
                    QueueLearn(player->GetGUID(), node);
            return true;
        }

        std::vector<uint32> nodes;
        size_t offset = sizeof(uint64);
        uint32 count = 2;
        if (opcode == CMSG_ACTIVATETAXIEXPRESS)
        {
            if (packet.size() < offset + sizeof(uint32))
                return true;
            count = packet.read<uint32>(offset);
            offset += sizeof(uint32);
        }
        if (count > MAX_NODES || packet.size() < offset + count * sizeof(uint32))
            return true;
        for (uint32 i = 0; i < count; ++i)
            nodes.push_back(packet.read<uint32>(offset + i * sizeof(uint32)));
        return OnFlightRequest(player, guid, nodes);
    }
};

class TofuBotFlights_PlayerScript : public PlayerScript
{
public:
    TofuBotFlights_PlayerScript() : PlayerScript("TofuBotFlights_PlayerScript", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LEARN_TAXI_NODE }) {}

    void OnPlayerLogin(Player* player) override
    {
        if (!settings.rememberToggle || !player->GetSession() || player->GetSession()->IsHeadless())
            return;
        bool const off = player->GetPlayerSetting(SETTING_SOURCE, SETTING_INSTANT_OFF).value != 0;
        if (off == ReadInstantFlight(*player))
            player->ToggleInstantFlight();
    }

    void OnPlayerLearnTaxiNode(Player const* player, uint32 node) override
    {
        if (settings.enable && TofuBots::IsClientPlayer(const_cast<Player*>(player)))
            QueueLearn(player->GetGUID(), node);
    }
};

class TofuBotFlights_WorldScript : public WorldScript
{
public:
    TofuBotFlights_WorldScript() : WorldScript("TofuBotFlights_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnStartup() override
    {
        LOG_INFO("module", "TofuBotsAdjustments: group flights {} (range {} yd, takeoff gap {} to {} ms), instant flight switch {}.", settings.enable ? "enabled" : "disabled", settings.range, settings.delayMinMs, settings.delayMaxMs, settings.rememberToggle ? "remembered per character" : "reset at login");
    }

    // World thread, before the maps update, so players and bots of every map may be changed here.
    void OnUpdate(uint32 /*diff*/) override
    {
        std::vector<LearnRequest> learn;
        std::unordered_set<ObjectGuid> toggles;
        {
            std::lock_guard<std::mutex> guard(lock);
            learn.swap(learnQueue);
            toggles.swap(toggleChecks);
            for (GroupFlight& flight : newFlights)
                flights.push_back(std::move(flight));
            newFlights.clear();
        }
        for (LearnRequest const& request : learn)
            Teach(request);
        for (ObjectGuid guid : toggles)
            SaveToggle(guid);
        uint32 const now = getMSTime();
        for (auto it = flights.begin(); it != flights.end();)
        {
            if (UpdateFlight(*it, now))
                it = flights.erase(it);
            else
                ++it;
        }
        UpdateFlyingBots();
    }
};

void AddSC_tofubots_flights()
{
    new TofuBotFlights_ServerScript();
    new TofuBotFlights_PlayerScript();
    new TofuBotFlights_WorldScript();
}
