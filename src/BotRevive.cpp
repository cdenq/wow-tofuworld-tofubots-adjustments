/*
 * mod-tofubots-adjustments (Tofu Worldview): "revive party" (TofuBot's Revive via Spell or Item) for a player's own bots (altbots, class bots, autonomous alts while grouped with him). Chris, 2026-12-22.
 *
 * Whisper or party chat from the bot's master. Each bot revives the dead of its group within RANGE yards of itself, one after another, until nobody is left:
 *  - Who first: whoever can revive with a spell, then whoever can with an item, then everyone else; in each of the three, players before bots, then the nearest.
 *  - With what: its class spell (Resurrection, Redemption, Ancestral Spirit, Revive; Rebirth only for a druid without Revive). Short of mana it drinks until it can pay for one. An item (Goblin Jumper Cables, the XL ones, the Gnomish Army Knife: any item whose use resurrects) when it has no spell it can cast. Bots with only an item start at once, beside the casters.
 *  - One bot per body: a bot claims a body before it walks there (claims), and leaves alone a body anyone else is casting on. The claim lapses when the bot dies, fights, or stops.
 *  - It aims at the body it claimed, never at a selection or itself: an unreleased body as a unit, a released one at its corpse. (Stock item use aims at the master's target, else at the bot.)
 *  - A cast is broken off when its body is revived, gets another offer, or is gone.
 *  - The timer of a PvP death does not hold a caster back: a dead bot takes the offer at once (AcceptOffer, below), and a player's client shows him the offer and lets him accept when his timer is done.
 *  - A dead bot that heard the order with its group joins in when it is revived.
 * It ends when no body is left, or when the bot cannot go on (then with the reason). One report per command, once all of them are done.
 *
 * A resurrection offered to a dead bot, by anyone, is accepted at once and whatever its timer says (Chris, 2026-12-25): every bot grouped with a real player, random bots included, outside battlegrounds and arenas. Stock answers through WorldSession::HandleResurrectResponseOpcode, which throws the offer away while the timer runs. Reviving at the corpse is "reclaim" (BotOrders.cpp).
 *
 * It is a profession-style job (BotTools.h) and a Specialized task of the behavior model (Task::Reviving): one job at a time, any movement command, "stop action", or another job ends it, it waits while the bot fights, and a Stay or Guard bot walks back to its spot. Nothing here decides what interrupts it.
 *
 * Reviving without the order: with TofuBotsAdjustments.Revive.Automatic at 0 own bots no longer do it out of combat (stock trigger "party member dead" off). Druids' Rebirth in combat, soulstones, and Reincarnation are other triggers and stay. Random bots keep stock.
 */

#include "Bag.h"
#include "Config.h"
#include "Corpse.h"
#include "Group.h"
#include "InstanceScript.h"
#include "Item.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

#include "AcceptResurrectAction.h"
#include "ChatCommandTrigger.h"
#include "Event.h"
#include "HealthTriggers.h"
#include "MovementActions.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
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

#include "BotChannel.h"
#include "BotController.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu revive";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const CMD_REVIVE = "revive party";
    std::string const ACT_REVIVE = "tofu revive";
    std::string const JOB = "tofu revive job";
    std::string const A_ACCEPT = "accept resurrect";       // stock action
    std::string const T_MEMBER_DEAD = "party member dead"; // stock trigger

    constexpr float RANGE = 30.0f;            // yards from the bot to a body (Chris, 2026-12-22)
    constexpr float RANGE_MARGIN = 2.0f;      // stands this much inside the spell's range
    constexpr uint32 WAIT_MS = 500;           // between two looks while there is nothing to do
    constexpr uint32 CLAIM_MS = 5000;         // a claim its bot no longer renews lapses
    constexpr float PROGRESS_YARDS = 2.0f;
    constexpr uint32 STUCK_MS = 8000;
    constexpr uint8 MAX_TRIES = 3;            // on one body, then this bot leaves it
    constexpr uint32 SIP_MS = 1000;           // looks at its mana this often while it drinks
    constexpr uint32 NO_DRINK_MS = 6000;      // cannot drink for this long: out of mana for good
    constexpr uint32 JOB_LIMIT_MS = 10 * MINUTE * IN_MILLISECONDS;
    constexpr uint32 GATHER_MS = 1500;        // a report waits this long after the command
    constexpr uint32 PENDING_MS = 30 * IN_MILLISECONDS; // and this long for a bot that has not read the command yet: it reads none while it drinks or casts
    constexpr uint32 SHORT_WAIT_MS = 15 * IN_MILLISECONDS; // a cooldown this short is waited out
    constexpr uint32 ACCEPT_MS = 2000;        // and this long after the last bot is done, for its last body to accept
    constexpr uint32 REPORT_CHECK_MS = 250;
    constexpr uint32 SHADOWFORM = 15473;

    // The first ranks, in order of choice: Rebirth has a long cooldown and costs a seed.
    constexpr uint32 REBIRTH = 20484;
    constexpr uint32 REVIVE_SPELLS[] = { 2006 /* Resurrection */, 7328 /* Redemption */, 2008 /* Ancestral Spirit */, 50769 /* Revive */, REBIRTH };

    std::atomic<bool> automatic{ true };

    bool IsReviveBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        return master && master != bot && TofuBots::IsClientPlayer(master) && TofuBots::IsOwnBot(bot);
    }

    // ---------------------------------------------------------------- taking an offer

    // A bot in the group of a real player, random bots included. Battlegrounds and arenas stay stock.
    bool AcceptsAtOnce(Player* bot)
    {
        TofuBots::BotType const type = TofuBots::GetBotType(bot);
        if (type == TofuBots::BotType::None || type == TofuBots::BotType::SelfBot || bot->InBattleground() || bot->InArena())
            return false;
        Group* group = bot->GetGroup();
        for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref; ref = ref->next())
            if (TofuBots::IsClientPlayer(ref->GetSource()))
                return true;
        return false;
    }

    // What the core does with an accepted offer, without its look at the timer.
    void AcceptOffer(Player* bot)
    {
        if (bot->IsAlive() || !bot->isResurrectRequested() || bot->IsBeingTeleported() || bot->HasPreventResurectionAura())
            return;
        bot->ResurectUsingRequestData();
    }

    // ---------------------------------------------------------------- jobs, claims, and rounds

    struct Job
    {
        ObjectGuid master;
        uint32 startMs = 0;
        ObjectGuid body;                      // claimed: walks there and casts
        ObjectGuid castBody;                  // a cast on it is under way
        uint32 castSpell = 0;
        bool castItem = false;
        std::map<ObjectGuid, uint8> tries;    // failed tries by body
        Position lastPosition;
        uint32 progressMs = 0;
        uint32 noDrinkMs = 0;                 // could not drink since then; 0 = it can
        uint32 mana = 0;                      // at the last look while it drank
    };

    struct Claim
    {
        ObjectGuid bot;
        uint32 ms = 0;
    };

    enum class State
    {
        Working,
        Done,
        Failed, // could not go on
        Unable, // nothing to revive with
    };

    struct Entry
    {
        ObjectGuid bot;
        std::string name;
        State state = State::Working;
        std::string result;
        std::string detail;
    };

    // One command of a master, until all his bots are done.
    struct Round
    {
        uint32 commandMs = 0;
        uint32 workMs = 0; // a bot was at it last
        bool sawBody = false;
        bool stopped = false;
        std::vector<Entry> entries;
        std::unordered_set<ObjectGuid> pending;                   // alive and has yet to read it
        std::unordered_set<ObjectGuid> offered;                   // got an offer from a bot: without one now they said no
        std::unordered_set<ObjectGuid> dead;                      // heard it dead with the group: join when revived
        std::vector<std::pair<std::string, std::string>> revived; // who, by whom
        std::map<std::string, std::string> left;                  // body, why it was left
    };

    std::mutex reviveLock;
    std::unordered_map<ObjectGuid, Job> jobs;     // by bot
    std::unordered_map<ObjectGuid, Claim> claims; // by body
    std::unordered_map<ObjectGuid, Round> rounds; // by master

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        return jobs.count(guid) != 0;
    }

    std::optional<Job> GetJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        auto it = jobs.find(guid);
        return it == jobs.end() ? std::nullopt : std::optional<Job>(it->second);
    }

    void SetJob(ObjectGuid guid, Job const& job)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        if (auto it = jobs.find(guid); it != jobs.end())
            it->second = job;
    }

    // Under the lock.
    void DropClaims(ObjectGuid bot) { std::erase_if(claims, [bot](auto const& claim) { return claim.second.bot == bot; }); }

    void ReleaseClaims(ObjectGuid bot)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        DropClaims(bot);
    }

    void RenewClaim(ObjectGuid bot, ObjectGuid body)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        auto it = claims.find(body);
        if (it != claims.end() && it->second.bot == bot)
            it->second.ms = getMSTime();
    }

    // The first of these no other bot holds. busy: another bot holds one of them.
    std::optional<ObjectGuid> ClaimFirst(ObjectGuid bot, std::vector<ObjectGuid> const& bodies, bool& busy)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(reviveLock);
        for (ObjectGuid const body : bodies)
        {
            auto it = claims.find(body);
            if (it != claims.end() && it->second.bot != bot && getMSTimeDiff(it->second.ms, now) < CLAIM_MS)
            {
                busy = true;
                continue;
            }
            DropClaims(bot);
            claims[body] = { bot, now };
            return body;
        }
        return std::nullopt;
    }

    // Under the lock.
    Entry* FindEntry(ObjectGuid master, ObjectGuid bot)
    {
        auto it = rounds.find(master);
        if (it == rounds.end())
            return nullptr;
        auto entry = std::find_if(it->second.entries.begin(), it->second.entries.end(), [bot](Entry const& other) { return other.bot == bot; });
        return entry == it->second.entries.end() ? nullptr : &*entry;
    }

    // Under the lock.
    void PutEntry(Round& round, Player* bot, State state, std::string const& result = "")
    {
        Entry entry;
        entry.bot = bot->GetGUID();
        entry.name = bot->GetName();
        entry.state = state;
        entry.result = result;
        auto it = std::find_if(round.entries.begin(), round.entries.end(), [&entry](Entry const& other) { return other.bot == entry.bot; });
        if (it == round.entries.end())
            round.entries.push_back(entry);
        else
            *it = entry;
    }

    // Under the lock. The report of the command before this one is out, or this joins it.
    Round& OpenRound(ObjectGuid master)
    {
        Round& round = rounds[master];
        round.commandMs = round.workMs = getMSTime();
        round.stopped = false;
        round.offered.clear();
        return round;
    }

    // Under the lock.
    void StartJob(Round& round, Player* bot, ObjectGuid master)
    {
        PutEntry(round, bot, State::Working);
        Job job;
        job.master = master;
        job.startMs = job.progressMs = getMSTime();
        job.lastPosition = bot->GetPosition();
        jobs[bot->GetGUID()] = job;
        round.dead.erase(bot->GetGUID());
    }

    void EndJob(Player* bot, State state, std::string const& result = "", std::string const& detail = "")
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        auto it = jobs.find(bot->GetGUID());
        if (it == jobs.end())
            return;
        if (Entry* entry = FindEntry(it->second.master, bot->GetGUID()))
        {
            entry->state = state;
            entry->result = result;
            entry->detail = detail;
            rounds[it->second.master].workMs = getMSTime();
        }
        jobs.erase(it);
        DropClaims(bot->GetGUID());
    }

    void SawBody(ObjectGuid master)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        if (auto it = rounds.find(master); it != rounds.end())
            it->second.sawBody = true;
    }

    void LeftBody(ObjectGuid master, Player* body, std::string const& why)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        if (auto it = rounds.find(master); it != rounds.end())
            it->second.left[body->GetName()] = why;
    }

    void NoteOffer(ObjectGuid master, ObjectGuid body)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        if (auto it = rounds.find(master); it != rounds.end())
            it->second.offered.insert(body);
    }

    bool WasOffered(ObjectGuid master, ObjectGuid body)
    {
        std::lock_guard<std::mutex> guard(reviveLock);
        auto it = rounds.find(master);
        return it != rounds.end() && it->second.offered.count(body);
    }

    // ---------------------------------------------------------------- what a bot revives with

    bool Resurrects(SpellInfo const* info) { return info && (info->HasEffect(SPELL_EFFECT_RESURRECT) || info->HasEffect(SPELL_EFFECT_RESURRECT_NEW)); }

    // The revive spell this character would use, its highest known rank.
    SpellInfo const* ReviveSpell(Player* player)
    {
        for (uint32 const first : REVIVE_SPELLS)
        {
            SpellInfo const* known = nullptr;
            for (SpellInfo const* rank = sSpellMgr->GetSpellInfo(first); rank; rank = rank->GetNextRankSpell())
                if (player->HasSpell(rank->Id))
                    known = rank;
            if (known)
                return known;
        }
        return nullptr;
    }

    bool HasReagents(Player* player, SpellInfo const* info)
    {
        if (player->CanNoReagentCast(info))
            return true;
        for (uint8 i = 0; i < MAX_SPELL_REAGENTS; ++i)
            if (info->Reagent[i] > 0 && !player->HasItemCount(info->Reagent[i], info->ReagentCount[i]))
                return false;
        return true;
    }

    bool SpellReady(Player* player, SpellInfo const* info) { return info && !player->GetSpellHistory()->HasCooldown(info) && HasReagents(player, info); }

    // Has the mana for it. Never is set when even a full mana bar is too small.
    bool HasMana(Player* player, SpellInfo const* info, bool* never = nullptr)
    {
        if (info->PowerType != POWER_MANA)
            return true;
        int32 const cost = info->CalcPowerCost(player, info->GetSchoolMask());
        if (never)
            *never = cost > int32(player->GetMaxPower(POWER_MANA));
        return int32(player->GetPower(POWER_MANA)) >= cost;
    }

    struct ReviveItem
    {
        Item* item = nullptr;
        SpellInfo const* spell = nullptr;
        uint32 waitMs = 0; // its cooldown; 0 = ready
    };

    // How often it works (spell_item_defibrillate, core 020e207), to use the better one first.
    uint32 ItemChance(uint32 entry)
    {
        switch (entry)
        {
            case 40772: return 67; // Gnomish Army Knife
            case 18587: return 50; // Goblin Jumper Cables XL
            default: return 33;    // Goblin Jumper Cables
        }
    }

    // The best item in the bags that revives another: a ready one first, else the one that is ready soonest.
    ReviveItem FindReviveItem(Player* player)
    {
        ReviveItem best;
        auto consider = [&](Item* item)
        {
            ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
            if (!proto)
                return;
            for (auto const& use : proto->Spells)
            {
                if (use.SpellId <= 0 || use.SpellTrigger != ITEM_SPELLTRIGGER_ON_USE)
                    continue;
                SpellInfo const* info = sSpellMgr->GetSpellInfo(use.SpellId);
                if (!Resurrects(info) || player->CanUseItem(item) != EQUIP_ERR_OK)
                    continue;
                uint32 const wait = player->GetSpellHistory()->HasCooldown(info, proto->ItemId) ? std::max<uint32>(player->GetSpellHistory()->GetRemainingCooldown(info, proto->ItemId), 1) : 0;
                if (!best.item || wait < best.waitMs || (wait == best.waitMs && ItemChance(proto->ItemId) > ItemChance(best.item->GetEntry())))
                    best = { item, info, wait };
            }
        };
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            consider(player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
        for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            if (Bag* container = player->GetBagByPos(bag))
                for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                    consider(container->GetItemByPos(static_cast<uint8>(slot)));
        return best;
    }

    // ---------------------------------------------------------------- the dead

    // Where a dead character can be revived on the bot's map: its body, or once released its corpse.
    struct Place
    {
        Player* unit = nullptr;
        Corpse* corpse = nullptr;
        WorldObject* Object() const { return corpse ? static_cast<WorldObject*>(corpse) : unit; }
    };

    std::optional<Place> PlaceOf(Player* bot, Player* member)
    {
        if (member->IsAlive() || member->IsBeingTeleported())
            return std::nullopt;
        Place place;
        if (!member->HasPlayerFlag(PLAYER_FLAGS_GHOST))
        {
            if (!member->IsInMap(bot))
                return std::nullopt;
            place.unit = member;
        }
        else
        {
            place.corpse = bot->GetMap()->GetCorpseByPlayer(member->GetGUID());
            if (!place.corpse || place.corpse->GetType() == CORPSE_BONES)
                return std::nullopt;
        }
        if (!bot->InSamePhase(place.Object()))
            return std::nullopt;
        return place;
    }

    // Someone else in the group is reviving it now: a player by hand, or a random bot by itself.
    bool OthersCastOn(Player* bot, Player* member, Place const& place)
    {
        Group* group = bot->GetGroup();
        for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref; ref = ref->next())
        {
            Player* other = ref->GetSource();
            if (!other || other == bot || !other->IsInWorld() || !other->IsInMap(bot))
                continue;
            Spell* spell = other->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!spell || !Resurrects(spell->GetSpellInfo()))
                continue;
            if (spell->m_targets.GetUnitTargetGUID() == member->GetGUID() || (place.corpse && spell->m_targets.GetCorpseTargetGUID() == place.corpse->GetGUID()))
                return true;
        }
        return false;
    }

    // The core lets this spell reach that body. A percentage resurrection (SPELL_EFFECT_RESURRECT) on a released body needs the ghost itself in sight; the others take the corpse alone (Spell::CheckEffectTarget).
    bool Reaches(Player* bot, SpellInfo const* info, Player* member, Place const& place)
    {
        if (!place.corpse || !info->HasEffect(SPELL_EFFECT_RESURRECT))
            return true;
        return member->IsInMap(bot) && bot->IsWithinLOSInMap(member);
    }

    enum class Can
    {
        Spell,
        Item,
        Nothing,
    };

    // What the dead could help with once alive. Only the class is read of someone on another map: his spells and bags belong to that map's thread.
    Can CanRevive(Player* bot, Player* member)
    {
        if (!member->IsInMap(bot))
        {
            uint8 const cls = member->getClass();
            return cls == CLASS_PRIEST || cls == CLASS_PALADIN || cls == CLASS_SHAMAN || cls == CLASS_DRUID ? Can::Spell : Can::Nothing;
        }
        if (SpellReady(member, ReviveSpell(member)))
            return Can::Spell;
        ReviveItem const item = FindReviveItem(member);
        return item.item && !item.waitMs ? Can::Item : Can::Nothing;
    }

    struct Bodies
    {
        std::vector<ObjectGuid> ready; // in the order to revive them
        bool later = false;            // one is not to be revived just now: someone casts on it, or its timer runs and it would lose the offer
    };

    Bodies FindBodies(Player* bot, Job const& job, SpellInfo const* with)
    {
        Bodies bodies;
        Group* group = bot->GetGroup();
        std::vector<std::tuple<Can, bool, float, ObjectGuid>> found;
        for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == bot || !member->IsInWorld())
                continue;
            std::optional<Place> const place = PlaceOf(bot, member);
            if (!place || !bot->IsWithinDistInMap(place->Object(), RANGE))
                continue;
            SawBody(job.master);
            if (member->isResurrectRequested())
                continue; // it has an offer: accepting it is up to them
            if (WasOffered(job.master, member->GetGUID()))
            {
                LeftBody(job.master, member, TofuBots::IsClientPlayer(member) ? "declined" : "did not take the revive");
                continue;
            }
            auto const tried = job.tries.find(member->GetGUID());
            if (tried != job.tries.end() && tried->second >= MAX_TRIES)
                continue;
            // The core drops an offer accepted while the timer runs (WorldSession::HandleResurrectResponseOpcode). A player's client waits with the answer, and AcceptOffer goes around it; that leaves the bots that answer as stock.
            bool const losesOffer = member->HasCorpseReclaimDelay() && !TofuBots::IsClientPlayer(member) && !AcceptsAtOnce(member);
            if (losesOffer || OthersCastOn(bot, member, *place))
            {
                bodies.later = true;
                continue;
            }
            if (!Reaches(bot, with, member, *place))
            {
                LeftBody(job.master, member, "its ghost is out of sight, summon it");
                continue;
            }
            found.emplace_back(CanRevive(bot, member), !TofuBots::IsClientPlayer(member), bot->GetExactDist(place->Object()), member->GetGUID());
        }
        std::sort(found.begin(), found.end());
        for (auto const& body : found)
            bodies.ready.push_back(std::get<3>(body));
        return bodies;
    }

    // The member of the bot's group with this GUID, wherever it is.
    Player* MemberOf(Player* bot, ObjectGuid guid)
    {
        Group* group = bot->GetGroup();
        for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref; ref = ref->next())
            if (Player* member = ref->GetSource())
                if (member->GetGUID() == guid)
                    return member->IsInWorld() ? member : nullptr;
        return nullptr;
    }

    std::string Minutes(uint32 ms)
    {
        uint32 const seconds = (ms + 999) / IN_MILLISECONDS;
        return seconds < 90 ? std::to_string(seconds) + " s" : std::to_string((seconds + 59) / 60) + " min";
    }

    // ---------------------------------------------------------------- watching a cast

    // On the bot's own update, because playerbots runs no action while a bot casts: breaks a needless cast off, and sees how one ended.
    void WatchCast(Player* bot)
    {
        ObjectGuid const guid = bot->GetGUID();
        std::optional<Job> found = GetJob(guid);
        if (!found)
            return;
        Job& job = *found;
        if (!bot->IsAlive())
        {
            // It joins in again when it is revived.
            EndJob(bot, State::Done);
            std::lock_guard<std::mutex> guard(reviveLock);
            if (auto it = rounds.find(job.master); it != rounds.end())
                it->second.dead.insert(guid);
            return;
        }
        // Checked here too: the job's own action does not run in a fight.
        if (job.castBody.IsEmpty() && getMSTimeDiff(job.startMs, getMSTime()) > JOB_LIMIT_MS)
        {
            EndJob(bot, State::Failed, "Gave up reviving after 10 minutes");
            return;
        }
        if (job.castBody.IsEmpty())
        {
            if (TofuBots::Tools::Fighting(bot) && !job.body.IsEmpty())
            {
                job.body.Clear();
                SetJob(guid, job);
                ReleaseClaims(guid);
            }
            return;
        }

        Player* member = MemberOf(bot, job.castBody);
        Spell* spell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (spell && spell->GetSpellInfo()->Id == job.castSpell && spell->getState() == SPELL_STATE_PREPARING)
        {
            if (member && PlaceOf(bot, member) && !member->isResurrectRequested())
            {
                RenewClaim(guid, job.castBody);
                return;
            }
            bot->InterruptNonMeleeSpells(false);
        }
        else if (member && !member->IsAlive() && member->isResurrectRequestedBy(guid))
            NoteOffer(job.master, job.castBody);
        else if (member && !member->IsAlive() && !member->isResurrectRequested())
        {
            // The item did not work (it is on cooldown now and the body is anyone's again), or the cast was broken off.
            if (!job.castItem || !bot->GetSpellHistory()->HasCooldown(job.castSpell))
                if (++job.tries[job.castBody] >= MAX_TRIES)
                    LeftBody(job.master, member, "the cast failed");
        }
        job.castBody.Clear();
        job.body.Clear();
        SetJob(guid, job);
        ReleaseClaims(guid);
    }

    // ---------------------------------------------------------------- the command and the job

    class TofuReviveAction : public Action
    {
    public:
        TofuReviveAction(PlayerbotAI* botAI) : Action(botAI, ACT_REVIVE) {}

        bool Execute(Event event) override
        {
            {
                std::lock_guard<std::mutex> guard(reviveLock);
                for (auto& [master, round] : rounds)
                    round.pending.erase(bot->GetGUID());
            }
            if (!IsReviveBot(bot, botAI) || event.getOwner() != botAI->GetMaster() || !bot->IsAlive())
                return false;
            ObjectGuid const master = botAI->GetMaster()->GetGUID();
            if (HasJob(bot->GetGUID()))
                return true; // at it already
            bool const able = ReviveSpell(bot) || FindReviveItem(bot).item;
            if (able)
                TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Revive);
            std::lock_guard<std::mutex> guard(reviveLock);
            Round& round = OpenRound(master);
            if (able)
                StartJob(round, bot, master);
            else
                PutEntry(round, bot, State::Unable);
            return true;
        }
    };

    // A dead bot does not keep the command for when it is up again: whether it joins in is the round's to say.
    class TofuReviveCommandTrigger : public ChatCommandTrigger
    {
    public:
        TofuReviveCommandTrigger(PlayerbotAI* botAI) : ChatCommandTrigger(botAI, CMD_REVIVE) {}

        using ChatCommandTrigger::ExternalEvent; // keep the WorldPacket& overload visible
        void ExternalEvent(std::string const param, Player* owner = nullptr) override
        {
            if (bot->IsAlive())
                ChatCommandTrigger::ExternalEvent(param, owner);
        }
    };

    class TofuReviveJobTrigger : public Trigger
    {
    public:
        TofuReviveJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override { return bot && bot->IsAlive() && !TofuBots::Tools::Fighting(bot) && HasJob(bot->GetGUID()); }
    };

    class TofuReviveJobAction : public MovementAction
    {
    public:
        TofuReviveJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        // True while the job goes on, so nothing below it calls the bot away between two steps.
        bool Execute(Event /*event*/) override
        {
            std::optional<Job> found = GetJob(bot->GetGUID());
            if (!found)
                return false;
            Job& job = *found;
            uint32 const now = getMSTime();
            if (!IsReviveBot(bot, botAI) || botAI->GetMaster()->GetGUID() != job.master || !bot->GetGroup())
            {
                EndJob(bot, State::Done);
                return false;
            }
            if (bot->IsNonMeleeSpellCast(false) || bot->IsBeingTeleported())
                return true;

            // What it would revive with. Mana it lacks is drunk before it takes a body, so another bot can have that one.
            SpellInfo const* const own = ReviveSpell(bot);
            ReviveItem const item = FindReviveItem(bot);
            bool never = false;
            bool const spellReady = SpellReady(bot, own);
            bool const hasMana = spellReady && HasMana(bot, own, &never);
            bool drink = spellReady && !hasMana && !never && !(job.noDrinkMs && getMSTimeDiff(job.noDrinkMs, now) >= NO_DRINK_MS);
            bool const useItem = !hasMana && !drink && item.item && !item.waitMs;
            SpellInfo const* const with = useItem ? item.spell : own ? own : item.spell;
            if (!with)
                return Fail("Cannot revive any more, no spell or item");

            Bodies const bodies = FindBodies(bot, job, with);
            if (bodies.ready.empty() && !bodies.later)
            {
                EndJob(bot, State::Done);
                return true;
            }
            if (!hasMana && !drink && !useItem)
                return CannotGoOn(own, spellReady, item);
            if (drink)
                return Drink(job, own, now);

            // Keeps the body it has while that one is still to be revived.
            if (job.body.IsEmpty() || std::find(bodies.ready.begin(), bodies.ready.end(), job.body) == bodies.ready.end())
            {
                bool busy = false;
                std::optional<ObjectGuid> const body = ClaimFirst(bot->GetGUID(), bodies.ready, busy);
                job.body = body.value_or(ObjectGuid::Empty);
                job.progressMs = now;
                job.lastPosition = bot->GetPosition();
                if (!body)
                {
                    // Others are at every one of them. It stays ready: an item can fail, a caster can die.
                    ReleaseClaims(bot->GetGUID());
                    SetJob(bot->GetGUID(), job);
                    botAI->SetNextCheckDelay(WAIT_MS);
                    return true;
                }
            }
            else
                RenewClaim(bot->GetGUID(), job.body);

            Player* member = MemberOf(bot, job.body);
            std::optional<Place> const place = member ? PlaceOf(bot, member) : std::nullopt;
            if (!place)
            {
                job.body.Clear();
                SetJob(bot->GetGUID(), job);
                return true;
            }
            if (!Approach(job, member, *place, with, now))
                return true;
            return Cast(job, member, *place, with, useItem ? item.item : nullptr);
        }

    private:
        bool Fail(std::string const& result, std::string const& detail = "")
        {
            EndJob(bot, State::Failed, result, detail);
            return true;
        }

        bool CannotGoOn(SpellInfo const* own, bool spellReady, ReviveItem const& item)
        {
            uint32 const spellWait = own && !spellReady ? bot->GetSpellHistory()->GetRemainingCooldown(own) : 0;
            // A spell school locked by an interrupt, for example.
            if ((spellWait && spellWait <= SHORT_WAIT_MS) || (item.item && item.waitMs <= SHORT_WAIT_MS))
            {
                botAI->SetNextCheckDelay(WAIT_MS);
                return true;
            }
            if (item.item)
                return Fail(own && spellReady ? "Cannot revive any more, out of mana and item on cooldown" : "Cannot revive any more, item on cooldown", Minutes(item.waitMs));
            if (spellReady)
                return Fail("Cannot revive any more, out of mana and cannot drink");
            if (spellWait)
                return Fail("Cannot revive any more, spell on cooldown", Minutes(spellWait));
            return Fail("Cannot revive any more, no reagent for its spell");
        }

        bool Drink(Job& job, SpellInfo const* own, uint32 now)
        {
            job.body.Clear();
            ReleaseClaims(bot->GetGUID());
            if (bot->isMoving())
                bot->StopMoving();
            botAI->TofuLeaveDruidFormFor(own);
            // Seated and filling up: only another look. Else (again) a drink.
            uint32 const mana = bot->GetPower(POWER_MANA);
            bool const drinking = (bot->IsSitState() && mana > job.mana) || botAI->DoSpecificAction("drink", Event(), true);
            job.mana = mana;
            if (drinking)
                job.noDrinkMs = 0;
            else if (!job.noDrinkMs)
                job.noDrinkMs = std::max<uint32>(now, 1);
            SetJob(bot->GetGUID(), job);
            // The meal asks for a wait until it is finished; the bot gets up as soon as it can pay for one revive.
            botAI->SetNextCheckDelay(SIP_MS);
            return true;
        }

        // True once the bot stands where it can cast.
        bool Approach(Job& job, Player* member, Place const& place, SpellInfo const* with, uint32 now)
        {
            WorldObject* const object = place.Object();
            float const reach = std::max(with->GetMaxRange(true, bot) - RANGE_MARGIN, 2.0f);
            bool const there = bot->IsWithinDistInMap(object, reach) && bot->IsWithinLOSInMap(object);
            if (there && !bot->isMoving())
                return true;
            if (bot->GetExactDist(&job.lastPosition) > PROGRESS_YARDS)
            {
                job.lastPosition = bot->GetPosition();
                job.progressMs = now;
            }
            if (getMSTimeDiff(job.progressMs, now) >= STUCK_MS)
            {
                job.tries[job.body] = MAX_TRIES;
                job.body.Clear();
                ReleaseClaims(bot->GetGUID());
                LeftBody(job.master, member, "could not reach it");
            }
            else if (there)
            {
                bot->GetMotionMaster()->Clear();
                bot->StopMoving();
            }
            else
            {
                if (!bot->IsStandState())
                    bot->SetStandState(UNIT_STAND_STATE_STAND);
                MoveTo(object->GetMapId(), object->GetPositionX(), object->GetPositionY(), object->GetPositionZ());
            }
            SetJob(bot->GetGUID(), job);
            return false;
        }

        bool Cast(Job& job, Player* member, Place const& place, SpellInfo const* with, Item* item)
        {
            // The core refuses it while a boss fight runs in the instance, and pulls the caster into that fight (Spell::CheckCast).
            if (InstanceScript* instance = bot->GetInstanceScript(); instance && instance->IsEncounterInProgress() && !with->CanBeUsedInCombat())
            {
                SetJob(bot->GetGUID(), job);
                botAI->SetNextCheckDelay(WAIT_MS);
                return true;
            }
            if (bot->GetSpellHistory()->HasGlobalCooldown(with))
            {
                SetJob(bot->GetGUID(), job);
                return true;
            }
            if (bot->IsMounted())
                bot->Dismount();
            if (!bot->IsStandState())
                bot->SetStandState(UNIT_STAND_STATE_STAND);
            botAI->TofuLeaveDruidFormFor(with);
            if (!item)
                bot->RemoveAurasDueToSpell(SHADOWFORM);
            bot->SetFacingToObject(place.Object());

            SpellCastTargets targets;
            if (place.corpse)
                targets.SetCorpseTarget(place.corpse);
            else
                targets.SetUnitTarget(member);

            // Noted first: the watch sees how the cast ends, however soon that is.
            job.castBody = job.body;
            job.castSpell = with->Id;
            job.castItem = item != nullptr;
            SetJob(bot->GetGUID(), job);

            SpellCastResult result = SPELL_CAST_OK;
            if (item)
            {
                uint32 const entry = item->GetEntry(); // the item is not touched after its use
                bot->CastItemUseSpell(item, targets, 0, 0);
                // It returns nothing; a refused use leaves no cast and no cooldown.
                if (!bot->GetCurrentSpell(CURRENT_GENERIC_SPELL) && !bot->GetSpellHistory()->HasCooldown(with, entry))
                    result = SPELL_FAILED_ERROR;
            }
            else
            {
                Spell* spell = new Spell(bot, with, TRIGGERED_NONE);
                result = spell->prepare(&targets);
            }
            if (result == SPELL_CAST_OK)
                return true;

            job.castBody.Clear();
            job.body.Clear();
            if (result == SPELL_FAILED_TARGET_CANNOT_BE_RESURRECTED)
            {
                job.tries[member->GetGUID()] = MAX_TRIES;
                LeftBody(job.master, member, "cannot be resurrected");
            }
            else if (++job.tries[member->GetGUID()] >= MAX_TRIES)
                LeftBody(job.master, member, "the cast failed");
            SetJob(bot->GetGUID(), job);
            ReleaseClaims(bot->GetGUID());
            botAI->SetNextCheckDelay(WAIT_MS);
            return true;
        }
    };

    // Stock answers through the core's handler, which would throw the offer away.
    class TofuAcceptResurrectAction : public AcceptResurrectAction
    {
    public:
        TofuAcceptResurrectAction(PlayerbotAI* botAI) : AcceptResurrectAction(botAI) {}

        bool Execute(Event event) override
        {
            if (!AcceptsAtOnce(bot))
                return AcceptResurrectAction::Execute(event);
            AcceptOffer(bot);
            return true;
        }
    };

    // Stock's "revive whoever is dead", out of combat.
    class TofuMemberDeadTrigger : public PartyMemberDeadTrigger
    {
    public:
        TofuMemberDeadTrigger(PlayerbotAI* botAI) : PartyMemberDeadTrigger(botAI) {}

        bool IsActive() override
        {
            if (!automatic && IsReviveBot(bot, botAI))
                return false;
            return PartyMemberDeadTrigger::IsActive();
        }
    };

    // ---------------------------------------------------------------- the report

    void Tell(Player* master, std::string const& label, std::vector<std::pair<std::string, std::string>> const& names, size_t all = 0)
    {
        for (std::string const& line : TofuBotReport::ResultLines(label, names, all))
            TofuBots::Channel::MasterLine(master, line);
    }

    void Report(Player* master, Round const& round)
    {
        bool told = false;
        if (!round.revived.empty())
        {
            Tell(master, "Revived", round.revived);
            told = true;
        }

        // Who is dead still: with an offer to accept, or left behind.
        std::vector<std::pair<std::string, std::string>> offered;
        std::vector<std::pair<std::string, std::string>> left;
        bool stillDead = false;
        Group* group = master->GetGroup();
        for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || !member->IsInWorld() || member->IsAlive())
                continue;
            auto const by = std::find_if(round.entries.begin(), round.entries.end(), [member](Entry const& entry) { return member->isResurrectRequestedBy(entry.bot); });
            if (by != round.entries.end())
            {
                offered.emplace_back(member->GetName(), "by " + by->name);
                continue;
            }
            stillDead = true;
            if (auto const why = round.left.find(member->GetName()); why != round.left.end())
                left.emplace_back(member->GetName(), why->second);
        }
        if (!offered.empty())
        {
            Tell(master, "Offered a revive, not accepted yet", offered);
            told = true;
        }
        if (!left.empty())
        {
            Tell(master, "Not revived", left);
            told = true;
        }

        std::map<std::string, std::vector<std::pair<std::string, std::string>>> failed;
        std::vector<std::pair<std::string, std::string>> unable;
        for (Entry const& entry : round.entries)
        {
            if (entry.state == State::Failed)
                failed[entry.result].emplace_back(entry.name, entry.detail);
            else if (entry.state == State::Unable)
                unable.emplace_back(entry.name, "");
        }
        // Why a bot stopped matters only while someone is dead.
        for (auto const& [result, names] : failed)
        {
            if (!stillDead)
                break;
            Tell(master, result, names);
            told = true;
        }
        // Who has nothing to revive with matters only when nobody else had.
        if (!unable.empty() && unable.size() == round.entries.size())
        {
            Tell(master, "No revive spell or item", unable, unable.size());
            told = true;
        }
        if (told || round.stopped)
            return;
        if (round.entries.empty())
            TofuBots::Channel::MasterLine(master, "No bot is alive to revive anyone.");
        else
            TofuBots::Channel::MasterLine(master, round.sawBody ? stillDead ? "Stopped reviving, somebody is still dead." : "Nobody left to revive." : "Nobody to revive within " + std::to_string(static_cast<uint32>(RANGE)) + " yards.");
    }

    // World thread: posts every round whose bots are all done.
    void UpdateRounds()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, Round>> ready;
        {
            std::lock_guard<std::mutex> guard(reviveLock);
            for (auto it = rounds.begin(); it != rounds.end();)
            {
                Round& round = it->second;
                bool const working = std::any_of(round.entries.begin(), round.entries.end(), [](Entry const& entry) { return entry.state == State::Working; });
                if (working)
                    round.workMs = now;
                std::erase_if(round.pending, [](ObjectGuid bot) { Player* player = ObjectAccessor::FindPlayer(bot); return !player || !player->IsAlive(); });
                bool const unread = !round.pending.empty() && getMSTimeDiff(round.commandMs, now) < PENDING_MS;
                if (working || unread || getMSTimeDiff(round.commandMs, now) < GATHER_MS || (round.sawBody && getMSTimeDiff(round.workMs, now) < ACCEPT_MS))
                {
                    ++it;
                    continue;
                }
                ready.emplace_back(it->first, std::move(round));
                it = rounds.erase(it);
            }
        }
        for (auto const& [guid, round] : ready)
            if (Player* master = ObjectAccessor::FindPlayer(guid))
                Report(master, round);
    }

    // ---------------------------------------------------------------- strategy and registration

    class TofuReviveStrategy : public Strategy
    {
    public:
        TofuReviveStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_REVIVE, { NextAction(ACT_REVIVE, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuReviveStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuReviveStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuReviveStrategy(botAI); }; }
    };

    class TofuReviveTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuReviveTriggerContext()
        {
            creators[CMD_REVIVE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuReviveCommandTrigger(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuReviveJobTrigger(botAI); };
            creators[T_MEMBER_DEAD] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuMemberDeadTrigger(botAI); };
        }
    };

    class TofuReviveActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuReviveActionContext()
        {
            creators[ACT_REVIVE] = [](PlayerbotAI* botAI) -> Action* { return new TofuReviveAction(botAI); };
            creators[A_ACCEPT] = [](PlayerbotAI* botAI) -> Action* { return new TofuAcceptResurrectAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuReviveJobAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuReviveStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuReviveTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuReviveActionContext());
    }

    // ---------------------------------------------------------------- the master's chat

    bool IsReviveLine(std::string const& msg)
    {
        size_t const from = msg.find_first_not_of(' ');
        if (from == std::string::npos)
            return false;
        std::string text = msg.substr(from, msg.find_last_not_of(' ') - from + 1);
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text == CMD_REVIVE;
    }

    // The living act on the command themselves (TofuReviveAction), once they read it: the report waits for them. The dead are noted: with their group they join in once revived.
    void NoteBot(Player* master, Player* bot, bool withGroup, bool read)
    {
        if (!bot || bot == master || !bot->IsInWorld())
            return;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (!botAI || botAI->GetMaster() != master || !IsReviveBot(bot, botAI) || TofuReception::Ignoring(bot))
            return;
        std::lock_guard<std::mutex> guard(reviveLock);
        Round& round = OpenRound(master->GetGUID());
        if (bot->IsAlive())
        {
            if (read)
                round.pending.insert(bot->GetGUID());
        }
        else if (withGroup)
            round.dead.insert(bot->GetGUID());
        else
            PutEntry(round, bot, State::Failed, "Dead, cannot revive anyone");
    }
}

class TofuBotRevive_WorldScript : public WorldScript
{
public:
    TofuBotRevive_WorldScript() : WorldScript("TofuBotRevive_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override { automatic = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Revive.Automatic", true); }

    void OnUpdate(uint32 diff) override
    {
        if (!registered)
        {
            registered = true;
            TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::Revive, { [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/) -> std::optional<TofuBots::Tools::Stopped>
            {
                std::optional<Job> const job = GetJob(bot->GetGUID());
                if (!job)
                    return std::nullopt;
                if (!job->castBody.IsEmpty())
                    bot->InterruptNonMeleeSpells(false);
                EndJob(bot, State::Done);
                std::lock_guard<std::mutex> guard(reviveLock);
                if (auto it = rounds.find(job->master); it != rounds.end())
                {
                    // Called off: the dead do not start again either. While others go on this was for this bot alone.
                    Round& round = it->second;
                    if (std::none_of(round.entries.begin(), round.entries.end(), [](Entry const& entry) { return entry.state == State::Working; }))
                    {
                        round.stopped = true;
                        round.dead.clear();
                        round.pending.clear();
                    }
                }
                return TofuBots::Tools::Stopped{ "reviving", "" };
            } });
            TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Reviving, [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Revive); }, true);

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
            LOG_INFO("module", "TofuBotsAdjustments: revive party enabled (own bots revive the dead of their group within {:.0f} yards by spell, then by item; reviving by themselves out of combat {}).", RANGE, automatic ? "on" : "off");
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);

        timer += diff;
        if (timer < REPORT_CHECK_MS)
            return;
        timer = 0;
        UpdateRounds();
    }

private:
    bool registered = false;
    uint32 timer = 0;
};

class TofuBotRevive_PlayerScript : public PlayerScript
{
public:
    TofuBotRevive_PlayerScript() : PlayerScript("TofuBotRevive_PlayerScript", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_AFTER_UPDATE, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_PLAYER_RESURRECT, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT }) {}

    using PlayerScript::OnPlayerCanUseChat; // keep the base overloads visible

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!player || !player->IsInWorld() || !HasJob(player->GetGUID()))
            return;
        WatchCast(player);
    }

    // The same place playerbots runs a bot's AI from, but without the wait between two of its looks. Last in the core's update, because the resurrection teleports the bot to the caster.
    void OnPlayerAfterUpdate(Player* player, uint32 /*diff*/) override
    {
        if (player && player->IsInWorld() && player->isResurrectRequested() && !player->IsAlive() && AcceptsAtOnce(player))
            AcceptOffer(player);
    }

    // Counts whoever took a bot's offer, and lets a revived bot help.
    void OnPlayerResurrect(Player* player, float /*restore_percent*/, bool& /*applySickness*/) override
    {
        if (!player)
            return;
        ObjectGuid const guid = player->GetGUID();
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        bool const helps = botAI && IsReviveBot(player, botAI) && (ReviveSpell(player) || FindReviveItem(player).item);
        std::lock_guard<std::mutex> guard(reviveLock);
        for (auto& [master, round] : rounds)
        {
            for (Entry const& entry : round.entries)
                if (player->isResurrectRequestedBy(entry.bot))
                {
                    round.revived.emplace_back(player->GetName(), "by " + entry.name);
                    round.workMs = getMSTime();
                    break;
                }
            round.offered.erase(guid);
            if (round.dead.erase(guid) && helps && botAI->GetMaster()->GetGUID() == master)
                StartJob(round, player, master);
        }
    }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        EndJob(player, State::Done);
        std::lock_guard<std::mutex> guard(reviveLock);
        for (auto& [master, round] : rounds)
        {
            round.dead.erase(player->GetGUID());
            round.pending.erase(player->GetGUID());
        }
        rounds.erase(player->GetGUID());
    }

    // The lines are only noted, never blocked.
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Player* receiver) override
    {
        if (player && receiver && IsReviveLine(msg))
            NoteBot(player, receiver, false, msg == CMD_REVIVE);
        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& msg, Group* group) override
    {
        if (player && group && IsReviveLine(msg))
            for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
                NoteBot(player, itr->GetSource(), true, msg == CMD_REVIVE);
        return true;
    }
};

void AddSC_tofubots_revive()
{
    new TofuBotRevive_WorldScript();
    new TofuBotRevive_PlayerScript();
}
