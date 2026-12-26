/*
 * mod-tofubots-adjustments (Tofu Worldview): Loot Nearby (Chris, 2026-12-24). The bot goes to everything it may loot within RANGE yards, nearest first, in every loot method, Free For All included, and takes all that the core lets it take.
 *
 * By order ("add all loot", TofuBot's Loot Nearby): corpses, chests, objects on the ground that hold an item its quests need, and objects that a quest wants clicked. By itself (the automatic behavior "loot", BotAutoBehaviors.cpp, begun by the controller in Default): corpses and the objects that hold a needed quest item, nothing else. Never herbs, ore, fishing pools, or skins: those are Gather and Fish. Never the bot's quest items: those are "qitem".
 *
 * Why not stock "loot": it refuses in a Free For All group (Playerbots.FreeMethodLoot 0), sees only LootDistance yards, and gathers and skins along the way. The controller turns the stock loot actions off for the bots it runs live; this task walks by itself and uses only stock "open loot", whose reply stock "store loot" handles.
 *
 * Every bot empties a corpse of what is its own (Chris, 2026-12-26): quest items, items for everyone, and conditional items lie in it once per player, and it cannot be skinned until each has taken his. So any number of bots go to the same corpse for those. For the rest two bots never go for the same thing: a target is claimed for CLAIM_MS. With nothing else left, a bot on an order waits for the claimed ones, which may hold something for it once the other bot is done (round robin, a full bag, a quest object).
 *
 * A target a bot is done with is left alone for a while by its automatic looting, so what it may not take does not draw it back.
 *
 * Flags (Chris, 2026-12-25): in Warsong Gulch, for bots the controller runs there, an order goes for a flag first: the enemy's in its base or on the ground, or ours on the ground. Every bot that heard the order runs for it at once, without claims, also in a fight, and the first to click it has it. By itself a bot never touches a flag. With it, it scores within 25 yards of its own flag (the playerbots fork's "check flag", let through by the controller).
 *
 * It is one of the jobs in BotTools.h: Follow, Stay, Guard, Stop, or another job ends it. On Stay it takes only what is in reach, on Guard only what is within the leash of its spot.
 */

#include "BotLoot.h"

#include "Battleground.h"
#include "BattlegroundWS.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Log.h"
#include "LootMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "ChatCommandTrigger.h"
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "Event.h"
#include "HunterAiObjectContext.h"
#include "LootObjectStack.h"
#include "MageAiObjectContext.h"
#include "MovementActions.h"
#include "PaladinAiObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "TofuGearRules.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotController.h"
#include "BotOrders.h"
#include "BotRiding.h"
#include "BotStances.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu loot";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const CMD_LOOT = "add all loot"; // stock command and trigger
    std::string const ACT_ORDER = "tofu loot order";
    std::string const JOB = "tofu loot job"; // trigger and action

    constexpr float RANGE = 40.0f;             // yards from the bot, as Gather
    constexpr float MASTER_RANGE = 30.0f;      // by itself, on Follow: a bot farther from its master catches up first
    constexpr float MASTER_MARGIN = 5.0f;      // and what it goes for lies this much closer to him, so it does not turn back halfway
    constexpr float LOST_RANGE = 50.0f;        // a target this far away is given up: a summon took the bot away from it
    constexpr uint32 LOOK_MS = 2000;           // how often it looks by itself
    constexpr uint32 TARGET_MS = 20000;        // walking to one target and opening it takes no longer
    constexpr uint32 OPEN_MS = 6000;           // from opening to the loot being taken
    constexpr uint32 CLAIM_MS = 25000;
    constexpr uint32 CALLED_OFF_MS = 12000;    // it does not look by itself this long after a command ended its looting
    constexpr uint32 JOB_MS = 180000;
    constexpr uint32 CORPSE_REST_MS = 600000;  // left alone by itself after a visit: a corpse is gone by then
    constexpr uint32 OBJECT_REST_MS = 30000;   // an object may respawn under the same GUID
    constexpr uint32 FAILED_REST_MS = 300000;  // it could not reach or open it

    enum class Kind
    {
        Corpse,
        Chest, // any object with loot
        Click, // a quest wants it used; it gives no loot
        Flag,  // of a battleground
    };

    struct Job
    {
        bool silent = false;
        bool flag = false; // it runs for a flag, and for nothing else
        uint32 startMs = 0;
        ObjectGuid target;
        uint32 targetMs = 0;
        uint32 openMs = 0; // the target was opened
        bool click = false; // by a click that gives no loot
        uint32 done = 0;
        std::vector<ObjectGuid> tried;
    };

    struct Claim
    {
        ObjectGuid bot;
        uint32 ms = 0;
    };

    struct Visit
    {
        uint32 ms = 0;
        uint32 restMs = 0; // and how long the target is left alone
    };

    std::mutex lootLock; // everything below
    std::unordered_map<ObjectGuid, Job> jobs;                                    // by bot
    std::unordered_map<ObjectGuid, std::unordered_map<ObjectGuid, Visit>> visited; // by bot and target
    std::unordered_map<ObjectGuid, uint32> looks;                                // by bot: the last look by itself
    std::unordered_map<ObjectGuid, uint32> calledOff;                            // by bot: a command ended its looting then
    std::unordered_map<ObjectGuid, Claim> claims;                                // by target

    std::optional<Job> Get(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(lootLock);
        auto it = jobs.find(guid);
        return it == jobs.end() ? std::nullopt : std::optional<Job>(it->second);
    }

    void Put(ObjectGuid guid, Job const& job)
    {
        std::lock_guard<std::mutex> guard(lootLock);
        jobs[guid] = job;
    }

    bool Drop(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(lootLock);
        std::erase_if(claims, [guid](auto const& entry) { return entry.second.bot == guid; });
        return jobs.erase(guid) != 0;
    }

    bool ClaimedByOther(ObjectGuid target, ObjectGuid bot)
    {
        std::lock_guard<std::mutex> guard(lootLock);
        auto it = claims.find(target);
        return it != claims.end() && it->second.bot != bot && getMSTimeDiff(it->second.ms, getMSTime()) < CLAIM_MS;
    }

    // False when another bot was faster.
    bool TakeClaim(ObjectGuid target, ObjectGuid bot)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(lootLock);
        std::erase_if(claims, [now](auto const& entry) { return getMSTimeDiff(entry.second.ms, now) >= CLAIM_MS; });
        auto const [it, added] = claims.try_emplace(target, Claim{ bot, now });
        if (!added && it->second.bot != bot)
            return false;
        it->second.ms = now;
        return true;
    }

    void Leave(ObjectGuid target, ObjectGuid bot, bool failed)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(lootLock);
        auto it = claims.find(target);
        if (it != claims.end() && it->second.bot == bot)
            claims.erase(it);
        std::unordered_map<ObjectGuid, Visit>& mine = visited[bot];
        std::erase_if(mine, [now](auto const& entry) { return getMSTimeDiff(entry.second.ms, now) >= entry.second.restMs; });
        mine[target] = Visit{ now, !target.IsGameObject() ? CORPSE_REST_MS : failed ? FAILED_REST_MS : OBJECT_REST_MS };
    }

    bool VisitedLately(ObjectGuid target, ObjectGuid bot)
    {
        std::lock_guard<std::mutex> guard(lootLock);
        auto it = visited.find(bot);
        if (it == visited.end())
            return false;
        auto seen = it->second.find(target);
        return seen != it->second.end() && getMSTimeDiff(seen->second.ms, getMSTime()) < seen->second.restMs;
    }

    bool IsLootBot(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = bot && botAI ? botAI->GetMaster() : nullptr;
        return master && master != bot && TofuBots::IsClientPlayer(master) && TofuBots::IsOwnBot(bot);
    }

    bool MayMove(Player* bot)
    {
        return bot->IsAlive() && !bot->IsInFlight() && !bot->GetVehicle() && !bot->GetTransport() && !bot->IsBeingTeleported() && !bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING) && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL);
    }

    bool MayLoot(Player* bot) { return MayMove(bot) && !bot->IsInCombat(); }

    // The running Warsong Gulch match of a bot that obeys its player there, else nullptr.
    BattlegroundWS* WarsongOf(Player* bot)
    {
        Battleground* bg = bot->GetBattleground();
        if (!bg || bg->GetBgTypeID(true) != BATTLEGROUND_WS || bg->GetStatus() != STATUS_IN_PROGRESS || !TofuBots::Controller::Live(bot))
            return nullptr;
        return static_cast<BattlegroundWS*>(bg);
    }

    // A flag this bot can take or return now, by the rules of BattlegroundWS::EventPlayerClickedOnFlag.
    bool IsFlagFor(Player* bot, BattlegroundWS* bg, GameObject* go)
    {
        TeamId const team = bot->GetTeamId();
        TeamId const enemy = bg->GetOtherTeamId(team);
        if (!go || !go->isSpawned() || go->GetGoState() != GO_STATE_READY || !bot->CanUseBattlegroundObject(go))
            return false;
        if (bg->GetFlagState(enemy) == BG_WS_FLAG_STATE_ON_BASE && go == bg->GetBGObject(enemy == TEAM_ALLIANCE ? BG_WS_OBJECT_A_FLAG : BG_WS_OBJECT_H_FLAG))
            return true;
        for (TeamId const side : { team, enemy })
            if (bg->GetFlagState(side) == BG_WS_FLAG_STATE_ON_GROUND && go->GetGUID() == bg->GetDroppedFlagGUID(side))
                return true;
        return false;
    }

    // The nearest flag within RANGE that its anchor lets it go to.
    GameObject* NextFlag(Player* bot, PlayerbotAI* botAI, Job const& job)
    {
        BattlegroundWS* bg = WarsongOf(bot);
        if (!bg)
            return nullptr;
        GameObject* best = nullptr;
        float bestDistance = RANGE;
        TeamId const enemy = bg->GetOtherTeamId(bot->GetTeamId());
        Map* map = bot->GetMap();
        for (GameObject* go : { bg->GetBGObject(enemy == TEAM_ALLIANCE ? BG_WS_OBJECT_A_FLAG : BG_WS_OBJECT_H_FLAG), map->GetGameObject(bg->GetDroppedFlagGUID(enemy)), map->GetGameObject(bg->GetDroppedFlagGUID(bot->GetTeamId())) })
        {
            if (!IsFlagFor(bot, bg, go) || std::find(job.tried.begin(), job.tried.end(), go->GetGUID()) != job.tried.end())
                continue;
            float const distance = bot->GetExactDist(go);
            if (distance > bestDistance || (!TofuBots::Stances::MayWalkTo(bot, botAI, go, INTERACTION_DISTANCE) && !go->IsAtInteractDistance(bot)))
                continue;
            best = go;
            bestDistance = distance;
        }
        return best;
    }

    // What the bot can do with this object or corpse, if anything. byItself: only corpses and needed quest items.
    std::optional<Kind> KindOf(Player* bot, WorldObject* object, bool byItself)
    {
        if (Creature* creature = object->ToCreature())
        {
            // The flag is for everyone, so isAllowedToLoot asks whether something is left for this bot. A corpse that can only be skinned has no such flag.
            if (creature->getDeathState() != DeathState::Corpse || !creature->HasDynamicFlag(UNIT_DYNFLAG_LOOTABLE) || !bot->isAllowedToLoot(creature))
                return std::nullopt;
            return Kind::Corpse;
        }
        GameObject* go = object->ToGameObject();
        if (BattlegroundWS* bg = byItself ? nullptr : WarsongOf(bot); bg && IsFlagFor(bot, bg, go))
            return Kind::Flag;
        if (!go || !go->isSpawned() || go->GetGoState() != GO_STATE_READY || go->HasGameObjectFlag(GO_FLAG_NOT_SELECTABLE) || go->HasGameObjectFlag(GO_FLAG_IN_USE) || go->IsHostileTo(bot))
            return std::nullopt;
        if (sPlayerbotAIConfig.DisallowedGameObjects.contains(go->GetEntry()) || TofuBots::Loot::IsGatheringNode(go))
            return std::nullopt;
        if (go->GetGoType() == GAMEOBJECT_TYPE_CHEST)
        {
            bool const needed = go->ActivateToQuest(bot);
            if (byItself && !needed)
                return std::nullopt;
            // A quest object the bot has no use for, which a client would not let it open.
            if (!needed && go->HasGameObjectFlag(GO_FLAG_INTERACT_COND))
                return std::nullopt;
            return LootObject(bot, go->GetGUID()).IsEmpty() ? std::nullopt : std::optional<Kind>(Kind::Chest);
        }
        if (!byItself && go->GetGoType() == GAMEOBJECT_TYPE_GOOBER)
        {
            uint32 const questId = go->GetGOInfo()->goober.questId;
            if (bot->HasQuestForGO(go->GetEntry()) || (questId && bot->GetQuestStatus(questId) == QUEST_STATUS_INCOMPLETE))
                return Kind::Click;
        }
        return std::nullopt;
    }

    // Something lies in this corpse that only this bot can take: its copy of a quest item, an item for everyone, or a conditional item. No other bot can take it, so no claim keeps the bot away.
    bool HoldsItsOwn(Player* bot, WorldObject* object)
    {
        Creature* creature = object->ToCreature();
        return creature && creature->loot.hasItemFor(bot);
    }

    // A claimed target that an ordered bot waits for: one it may loot now, or a corpse of its group, whose shared loot may become free for it.
    bool WorthWaitingFor(Player* bot, WorldObject* object)
    {
        if (KindOf(bot, object, false))
            return true;
        Creature* creature = object->ToCreature();
        return creature && creature->getDeathState() == DeathState::Corpse && creature->HasDynamicFlag(UNIT_DYNFLAG_LOOTABLE) && !creature->loot.isLooted() && bot->GetGroup() && creature->GetLootRecipientGroup() == bot->GetGroup();
    }

    // The nearest thing to loot that no other bot is on its way to, or that holds something of its own. waits is set when it is worth waiting for a target of another bot.
    WorldObject* Next(Player* bot, PlayerbotAI* botAI, Job const& job, bool& waits)
    {
        waits = false;
        if (job.flag)
            return NextFlag(bot, botAI, job);
        WorldObject* best = nullptr;
        float bestDistance = RANGE;
        bool const nearMaster = job.silent && botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT);
        auto consider = [&](ObjectGuid guid)
        {
            WorldObject* object = botAI->GetWorldObject(guid);
            if (!object || !object->IsInMap(bot) || !object->InSamePhase(bot))
                return;
            float const distance = bot->GetExactDist(object);
            if (distance > bestDistance || std::find(job.tried.begin(), job.tried.end(), guid) != job.tried.end())
                return;
            if (nearMaster && botAI->GetMaster()->GetExactDist(object) > MASTER_RANGE - MASTER_MARGIN)
                return;
            if (job.silent && VisitedLately(guid, bot->GetGUID()))
                return;
            if (!TofuBots::Stances::MayWalkTo(bot, botAI, object, INTERACTION_DISTANCE) && distance > INTERACTION_DISTANCE)
                return;
            if (ClaimedByOther(guid, bot->GetGUID()) && !HoldsItsOwn(bot, object))
            {
                waits = waits || (!job.silent && WorthWaitingFor(bot, object));
                return;
            }
            if (!KindOf(bot, object, job.silent))
                return;
            best = object;
            bestDistance = distance;
        };
        AiObjectContext* context = botAI->GetAiObjectContext();
        for (ObjectGuid guid : AI_VALUE(GuidVector, "nearest corpses"))
            consider(guid);
        for (ObjectGuid guid : AI_VALUE(GuidVector, "nearest game objects"))
            consider(guid);
        return best;
    }

    bool InReach(Player* bot, WorldObject* object)
    {
        if (GameObject* go = object->ToGameObject())
            return go->IsAtInteractDistance(bot);
        return bot->IsWithinDistInMap(object, INTERACTION_DISTANCE);
    }

    bool TooFarFromMaster(Player* bot, PlayerbotAI* botAI)
    {
        return botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT) && !bot->IsWithinDistInMap(botAI->GetMaster(), MASTER_RANGE);
    }

    void Begin(Player* bot, bool silent, bool flag = false)
    {
        Job job;
        job.silent = silent;
        job.flag = flag;
        job.startMs = getMSTime();
        Put(bot->GetGUID(), job);
    }

    class TofuLootOrderAction : public Action
    {
    public:
        TofuLootOrderAction(PlayerbotAI* botAI) : Action(botAI, ACT_ORDER) {}

        bool Execute(Event event) override
        {
            if (!IsLootBot(bot, botAI) || event.getOwner() != botAI->GetMaster() || !bot->IsAlive())
                return false;
            if (TofuBots::Loot::FlagNear(bot, botAI))
            {
                TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Loot);
                TofuBots::Orders::CallOffAttack(bot);
                Begin(bot, false, true);
                return true;
            }
            if (!MayLoot(bot))
            {
                TofuBotReport::Say(bot, bot->IsInCombat() ? "Cannot loot, in combat" : "Cannot loot from here");
                return true;
            }
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Loot);
            bool waits = false;
            if (!Next(bot, botAI, Job(), waits) && !waits)
            {
                Drop(bot->GetGUID());
                TofuBotReport::Say(bot, "Nothing to loot nearby");
                return true;
            }
            Begin(bot, false);
            return true;
        }
    };

    class TofuLootJobTrigger : public Trigger
    {
    public:
        TofuLootJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override { return bot && TofuBots::Loot::Looting(bot) && (TofuBots::Loot::RunsForFlag(bot) || !TofuBots::Tools::Fighting(bot)); }
    };

    class TofuLootJobAction : public MovementAction
    {
    public:
        TofuLootJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<Job> found = Get(bot->GetGUID());
            if (!found)
                return false;
            Job job = *found;
            uint32 const now = getMSTime();
            if (!IsLootBot(bot, botAI) || !(job.flag ? MayMove(bot) : MayLoot(bot)))
            {
                Drop(bot->GetGUID());
                return false;
            }
            if (getMSTimeDiff(job.startMs, now) > JOB_MS || (job.silent && TooFarFromMaster(bot, botAI)))
                return End(job);

            LootObjectStack* stack = AI_VALUE(LootObjectStack*, "available loot");
            if (job.target && job.openMs)
            {
                bool const busy = bot->IsNonMeleeSpellCast(false) || bot->GetLootGUID() || stack->IsLootPending();
                if (busy && getMSTimeDiff(job.openMs, now) < OPEN_MS)
                    return true;
                // Done when nothing is left in it for this bot.
                WorldObject* opened = botAI->GetWorldObject(job.target);
                bool const took = !busy && (job.click || !opened || !KindOf(bot, opened, job.silent));
                if (took)
                    ++job.done;
                Finish(job, stack, !took);
            }
            else if (job.target && getMSTimeDiff(job.targetMs, now) > TARGET_MS)
                Finish(job, stack, true);

            WorldObject* object = job.target ? botAI->GetWorldObject(job.target) : nullptr;
            if (object && bot->GetExactDist(object) > LOST_RANGE)
                object = nullptr;
            std::optional<Kind> kind = object ? KindOf(bot, object, job.silent) : std::nullopt;
            if (!kind)
            {
                if (job.target)
                    Finish(job, stack);
                bool waits = false;
                object = Next(bot, botAI, job, waits);
                if (!object && waits)
                {
                    Put(bot->GetGUID(), job);
                    return true;
                }
                if (!object)
                    return End(job);
                if (!job.flag && !HoldsItsOwn(bot, object) && !TakeClaim(object->GetGUID(), bot->GetGUID()))
                {
                    Put(bot->GetGUID(), job);
                    return true;
                }
                job.target = object->GetGUID();
                job.targetMs = std::max<uint32>(now, 1);
                kind = KindOf(bot, object, job.silent);
                if (!kind)
                {
                    Finish(job, stack);
                    Put(bot->GetGUID(), job);
                    return true;
                }
            }

            if (!InReach(bot, object))
            {
                TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
                // On Stay nothing out of reach is picked, but the bot may have been pushed.
                if (!TofuBots::Stances::MayWalkTo(bot, botAI, object, INTERACTION_DISTANCE) || (!MoveNear(object, 1.0f) && !IsMovingAllowed()))
                    Finish(job, stack, true);
                Put(bot->GetGUID(), job);
                return true;
            }
            if (bot->isMoving())
            {
                bot->StopMoving();
                Put(bot->GetGUID(), job);
                return true;
            }
            if (bot->IsMounted())
                bot->RemoveAurasByType(SPELL_AURA_MOUNTED);

            if (*kind == Kind::Flag)
                return ClickFlag(job, object->ToGameObject(), stack);
            if (*kind == Kind::Click)
                Use(object->GetGUID());
            else
            {
                // IsLootPossible fills in the key or skill its lock wants, which stock "open loot" reads.
                LootObject loot(bot, job.target);
                if (loot.IsEmpty() || !loot.IsLootPossible(bot))
                {
                    Finish(job, stack, true);
                    Put(bot->GetGUID(), job);
                    return true;
                }
                context->GetValue<LootObject>("loot target")->Set(loot);
                if (!botAI->DoSpecificAction("open loot", Event(), true))
                {
                    Finish(job, stack, true);
                    Put(bot->GetGUID(), job);
                    return true;
                }
            }
            job.openMs = std::max<uint32>(now, 1);
            job.click = *kind == Kind::Click;
            Put(bot->GetGUID(), job);
            return true;
        }

    private:
        // The click of a game client.
        void Use(ObjectGuid guid)
        {
            WorldPacket* packet = new WorldPacket(CMSG_GAMEOBJ_USE, 8);
            *packet << guid;
            bot->GetSession()->QueuePacket(packet);
        }

        // The core answers at once: the bot has the flag, or ours is back at the base, or somebody was faster.
        bool ClickFlag(Job& job, GameObject* go, LootObjectStack* stack)
        {
            BattlegroundWS* bg = WarsongOf(bot);
            if (!bg || !go)
                return End(job);
            TeamId const team = bot->GetTeamId();
            bool const ours = bg->GetFlagState(team) == BG_WS_FLAG_STATE_ON_GROUND && go->GetGUID() == bg->GetDroppedFlagGUID(team);
            if (bot->IsInDisallowedMountForm())
                bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            WorldPacket packet(CMSG_GAMEOBJ_USE, 8);
            packet << go->GetGUID();
            bot->GetSession()->HandleGameObjectUseOpcode(packet);
            // go may be gone from here on.
            if (ours ? bg->GetFlagState(team) == BG_WS_FLAG_STATE_ON_BASE : bg->GetFlagPickerGUID(bg->GetOtherTeamId(team)) == bot->GetGUID())
            {
                Drop(bot->GetGUID());
                TofuBotReport::Say(bot, ours ? "Returned our flag" : "Took the enemy flag");
                return true;
            }
            Finish(job, stack, true);
            Put(bot->GetGUID(), job);
            return true;
        }

        void Finish(Job& job, LootObjectStack* stack, bool failed = false)
        {
            stack->Remove(job.target);
            stack->CancelLoot(job.target);
            if (AI_VALUE(LootObject, "loot target").guid == job.target)
                context->GetValue<LootObject>("loot target")->Set(LootObject());
            Leave(job.target, bot->GetGUID(), failed);
            // A corpse or chest it emptied has nothing for it now, and may get something once another bot is done.
            if (failed || job.click || job.flag)
                job.tried.push_back(job.target);
            job.target.Clear();
            job.openMs = 0;
        }

        bool End(Job const& job)
        {
            Drop(bot->GetGUID());
            if (job.target)
                Leave(job.target, bot->GetGUID(), true);
            if (job.flag)
            {
                // Silent when somebody was faster.
                if (NextFlag(bot, botAI, Job()))
                    TofuBotReport::Say(bot, "Did not get the flag");
            }
            else if (!job.silent)
                TofuBotReport::Say(bot, job.done ? "Looted" : job.tried.empty() ? "Nothing to loot nearby" : "Could not loot anything", job.done ? std::to_string(job.done) : "");
            return true;
        }
    };

    class TofuLootStrategy : public Strategy
    {
    public:
        TofuLootStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_LOOT, { NextAction(ACT_ORDER, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuLootStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuLootStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuLootStrategy(botAI); }; }
    };

    class TofuLootTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuLootTriggerContext() { creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuLootJobTrigger(botAI); }; }
    };

    class TofuLootActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuLootActionContext()
        {
            creators[ACT_ORDER] = [](PlayerbotAI* botAI) -> Action* { return new TofuLootOrderAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuLootJobAction(botAI); };
        }
    };

    void AppendStrategy(std::string& list)
    {
        if (list.find(STRATEGY_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += STRATEGY_ENTRY;
    }

    template <class Ctx>
    void RegisterIn()
    {
        Ctx::sharedStrategyContexts.Add(new TofuLootStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuLootTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuLootActionContext());
    }

    std::optional<TofuBots::Tools::Stopped> StopLoot(Player* bot, PlayerbotAI* botAI, bool /*byCommand*/)
    {
        std::optional<Job> const job = Get(bot->GetGUID());
        if (!job)
            return std::nullopt;
        // Not for a fight, or a master it only catches up with. Otherwise it was told something else, and going back to the same corpse at once would undo that.
        if (!bot->IsInCombat() && !TooFarFromMaster(bot, botAI))
        {
            if (job->target)
                Leave(job->target, bot->GetGUID(), false);
            std::lock_guard<std::mutex> guard(lootLock);
            calledOff[bot->GetGUID()] = getMSTime();
        }
        Drop(bot->GetGUID());
        if (job->silent)
            return std::nullopt;
        return TofuBots::Tools::Stopped{ "looting", "" };
    }
}

namespace TofuBots::Loot
{
    bool Looting(Player* bot) { return bot && Get(bot->GetGUID()).has_value(); }

    bool RunsForFlag(Player* bot)
    {
        std::optional<Job> const job = bot ? Get(bot->GetGUID()) : std::nullopt;
        return job && job->flag;
    }

    bool FlagNear(Player* bot, PlayerbotAI* botAI) { return MayMove(bot) && NextFlag(bot, botAI, Job()); }

    bool Silent(Player* bot)
    {
        std::optional<Job> const job = bot ? Get(bot->GetGUID()) : std::nullopt;
        return job && job->silent;
    }

    bool IsGatheringNode(GameObject const* go)
    {
        if (go->GetGoType() == GAMEOBJECT_TYPE_FISHINGHOLE)
            return true;
        LockEntry const* lock = sLockStore.LookupEntry(go->GetGOInfo()->GetLockId());
        if (!lock)
            return false;
        for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
            if (lock->Type[i] == LOCK_KEY_SKILL && (lock->Index[i] == LOCKTYPE_HERBALISM || lock->Index[i] == LOCKTYPE_MINING || lock->Index[i] == LOCKTYPE_FISHING))
                return true;
        return false;
    }

    bool StartSilently(Player* bot, PlayerbotAI* botAI)
    {
        uint32 const now = getMSTime();
        {
            std::lock_guard<std::mutex> guard(lootLock);
            if (auto it = calledOff.find(bot->GetGUID()); it != calledOff.end())
            {
                if (getMSTimeDiff(it->second, now) < CALLED_OFF_MS)
                    return false;
                calledOff.erase(it);
            }
            uint32& last = looks[bot->GetGUID()];
            if (last && getMSTimeDiff(last, now) < LOOK_MS)
                return false;
            last = std::max<uint32>(now, 1);
        }
        if (!IsLootBot(bot, botAI) || !MayLoot(bot) || !bot->GetFreeInventorySpace() || TooFarFromMaster(bot, botAI))
            return false;
        Job job;
        job.silent = true;
        bool waits = false;
        if (!Next(bot, botAI, job, waits))
            return false;
        Begin(bot, true);
        return true;
    }
}

class TofuBotLoot_WorldScript : public WorldScript
{
public:
    TofuBotLoot_WorldScript() : WorldScript("TofuBotLoot_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
            TofuGearRules::SetTakesAllLookup([](Player* bot) { return TofuBots::Loot::Looting(bot); });
            TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::Loot, { [](Player* bot) { return TofuBots::Loot::Looting(bot); }, StopLoot });
            TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Looting, [](Player* bot) { return TofuBots::Loot::Looting(bot); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Loot); }, true);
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
            LOG_INFO("module", "TofuBotsAdjustments: loot nearby enabled (within {:.0f} yards, every loot method; by itself corpses and needed quest objects, for bots the controller runs live).", RANGE);
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotLoot_PlayerScript : public PlayerScript
{
public:
    TofuBotLoot_PlayerScript() : PlayerScript("TofuBotLoot_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        Drop(player->GetGUID());
        std::lock_guard<std::mutex> guard(lootLock);
        visited.erase(player->GetGUID());
        looks.erase(player->GetGUID());
        calledOff.erase(player->GetGUID());
    }
};

void AddSC_tofubots_loot()
{
    new TofuBotLoot_WorldScript();
    new TofuBotLoot_PlayerScript();
}
