/*
 * mod-tofubots-adjustments (Tofu Worldview): the work a player's own bots do on what lies in guild bank tabs 1 and 2 (Chris, 2026-12-25), for one bot or a whole raid at once:
 *
 *  - "disenchant": green, blue, and epic weapons and armor within its skill, one at a time.
 *  - "prospect" and "mill": ore and herbs within its skill, in fives.
 *  - "combine leather": leather scraps into whole leather, never into heavier leather.
 *  - "combine motes": motes, crystallized elements, lesser essences, and small dream shards into their bigger form.
 *  - "pick locks": lockboxes within its skill, one at a time, looted at once.
 *  - "open containers": clams, crates, and unlocked boxes, one at a time. Never the Landro and Coinwhistle boxes.
 *
 * The bot stands at the nearest guild vault and repeats: take a share, work on it, put the results back, until nothing is left. A share is as many casts as fall to each bot doing the same work in this guild, at most MAX_CASTS; gear, lockboxes, and containers always come one at a time.
 *
 * The guild bank is used on the world thread only. The slots are read from the database, which lags a moment behind the bank in memory, so what the bots took in the last seconds is remembered (Bank::Slot::takenMs) and no two bots go for the same item. What a bot got is checked again in its bags before anything is destroyed.
 *
 * One job of BotTools.h (Job::GuildWork): over the stance and movement mode, ended by a movement command, a stop command, another job, or a fight. What the bot still holds goes back then. The tabs are those of profession training (TofuBotsAdjustments.Professions.GuildBankTabs); there are no keys of its own.
 */

#include "Bag.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "GameObject.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "Log.h"
#include "LootMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Tokenize.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "ChatHelper.h"
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "Event.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "MovementActions.h"
#include "NamedObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "Strategy.h"
#include "Trigger.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotContainers.h"
#include "BotController.h"
#include "BotRiding.h"
#include "BotSpots.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu guild work";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const JOB = "tofu guild work job"; // trigger and action

    constexpr uint32 SPELL_DISENCHANT = 13262;
    constexpr uint32 SPELL_PROSPECTING = 31252;
    constexpr uint32 SPELL_MILLING = 51005;
    constexpr uint32 SPELL_PICK_LOCK = 1804;

    constexpr float ARRIVE_DISTANCE = 30.0f;
    constexpr uint32 MAX_CASTS = 10;
    constexpr uint32 ORE_PER_CAST = 5;             // herbs too
    constexpr uint32 MIN_FREE_SLOTS = 4;           // for what one share gives
    constexpr uint32 PAUSE_MS = 400;               // between two casts
    constexpr uint32 RETRY_MS = 1500;              // more for each cast that was refused in a row
    constexpr uint8 MAX_FAILS = 4;
    constexpr uint32 STUCK_MS = 30 * IN_MILLISECONDS;
    constexpr uint32 BANK_WAIT_MS = 10 * IN_MILLISECONDS;
    constexpr uint32 BANK_FRESH_MS = 1 * IN_MILLISECONDS; // the tabs are read again after this long
    constexpr uint32 BANK_LAG_MS = 5 * IN_MILLISECONDS;   // the database has caught up after this long

    // Boxes a player opens himself: Landro's Pet Box and Gift Box, and the Coinwhistle boxes.
    constexpr uint32 KEPT_BOXES[] = { 50301, 54218 };
    constexpr uint32 COINWHISTLE_FIRST = 900082;
    constexpr uint32 COINWHISTLE_LAST = 900091;

    enum class Work : uint8
    {
        Disenchant,
        Prospect,
        Mill,
        CombineLeather,
        CombineMotes,
        PickLocks,
        OpenContainers,
        Count
    };

    struct WorkText
    {
        char const* command;
        char const* doing;   // "Stopped <doing>", "Could not go on <doing>"
        char const* done;    // "<done>: Cents (12)."
        char const* nothing; // "Nothing to <nothing> in guild bank tabs 1 and 2"
        char const* cannot;  // the bot lacks the skill
        uint32 spell;        // it needs to know this one; 0: anyone can
        uint32 skill;        // what the item's requirement is measured by
    };

    constexpr WorkText WORKS[] = {
        { "disenchant", "disenchanting", "Disenchanted", "disenchant", "Has no Enchanting", SPELL_DISENCHANT, SKILL_ENCHANTING },
        { "prospect", "prospecting", "Prospected ore", "prospect", "Has no Jewelcrafting that can prospect", SPELL_PROSPECTING, SKILL_JEWELCRAFTING },
        { "mill", "milling", "Milled herbs", "mill", "Has no Inscription", SPELL_MILLING, SKILL_INSCRIPTION },
        { "combine leather", "combining leather", "Combined leather scraps", "combine", "", 0, 0 },
        { "combine motes", "combining motes and essences", "Combined motes and essences", "combine", "", 0, 0 },
        { "pick locks", "picking locks", "Picked lockboxes", "pick", "Cannot pick locks", SPELL_PICK_LOCK, SKILL_LOCKPICKING },
        { "open containers", "opening containers", "Opened containers", "open", "", 0, 0 },
    };
    static_assert(std::size(WORKS) == static_cast<std::size_t>(Work::Count));

    WorkText const& TextOf(Work work) { return WORKS[static_cast<std::size_t>(work)]; }

    std::vector<uint8> tabs = { 0, 1 }; // written on config load, on the world thread between map updates

    std::string TabsText()
    {
        std::string text;
        for (std::size_t i = 0; i < tabs.size(); ++i)
            text += (i ? (i + 1 == tabs.size() ? " and " : ", ") : "") + std::to_string(tabs[i] + 1);
        return (tabs.size() > 1 ? "guild bank tabs " : "guild bank tab ") + text;
    }

    // ---------------------------------------------------------------- what combines into what

    struct Combine
    {
        uint32 item = 0;
        uint32 count = 0;  // taken by one combine
        uint32 recipe = 0; // the leatherworking spell; 0: a right click, which anyone can do
    };

    // Leather scraps only: the recipes that turn light leather into medium leather and so on are crafting.
    constexpr uint32 RUINED_LEATHER_SCRAPS = 2934;
    constexpr uint32 KNOTHIDE_LEATHER_SCRAPS = 25649;
    constexpr uint32 BOREAN_LEATHER_SCRAPS = 33567;
    constexpr uint32 SPELL_LIGHT_LEATHER = 2881;
    constexpr uint32 SPELL_KNOTHIDE_LEATHER = 32454;

    constexpr uint32 MOTES[] = {
        22572, 22573, 22574, 22575, 22576, 22577, 22578,       // motes
        37700, 37701, 37702, 37703, 37704, 37705,              // crystallized elements
        10938, 10998, 11134, 11174, 16202, 22447, 34056,       // lesser essences
        34053                                                  // Small Dream Shard
    };

    std::vector<Combine> leather; // written once at startup
    std::vector<Combine> motes;

    // How many of the item one right click uses up: the spell's reagents and the clicked item itself. 0: not a combine.
    uint32 RightClickCount(uint32 itemId)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
        if (!proto || proto->Spells[0].SpellId <= 0)
            return 0;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(proto->Spells[0].SpellId);
        if (!spell || spell->Effects[0].Effect != SPELL_EFFECT_CREATE_ITEM || spell->Reagent[0] != static_cast<int32>(itemId))
            return 0;
        return spell->ReagentCount[0] + (proto->Spells[0].SpellCharges < 0 ? 1 : 0);
    }

    uint32 RecipeCount(uint32 spellId, uint32 itemId)
    {
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
        return spell && spell->Reagent[0] == static_cast<int32>(itemId) ? spell->ReagentCount[0] : 0;
    }

    void BuildCombines()
    {
        auto add = [](std::vector<Combine>& list, uint32 item, uint32 count, uint32 recipe)
        {
            if (count)
                list.push_back({ item, count, recipe });
            else
                LOG_ERROR("module", "TofuBotsAdjustments: guild work: item {} has no combine in the spell data; left out.", item);
        };
        add(leather, RUINED_LEATHER_SCRAPS, RecipeCount(SPELL_LIGHT_LEATHER, RUINED_LEATHER_SCRAPS), SPELL_LIGHT_LEATHER);
        add(leather, KNOTHIDE_LEATHER_SCRAPS, RecipeCount(SPELL_KNOTHIDE_LEATHER, KNOTHIDE_LEATHER_SCRAPS), SPELL_KNOTHIDE_LEATHER);
        add(leather, BOREAN_LEATHER_SCRAPS, RightClickCount(BOREAN_LEATHER_SCRAPS), 0);
        for (uint32 item : MOTES)
            add(motes, item, RightClickCount(item), 0);
    }

    Combine const* CombineOf(Work work, uint32 item)
    {
        for (Combine const& combine : work == Work::CombineLeather ? leather : motes)
            if (combine.item == item)
                return &combine;
        return nullptr;
    }

    // ---------------------------------------------------------------- what a work takes

    enum class Fit : uint8
    {
        No,
        Yes,
        TooHard // the bot's skill is too low, or it does not know the recipe
    };

    Fit BySkill(Player* bot, Work work, uint32 needed) { return bot->GetSkillValue(TextOf(work).skill) >= needed ? Fit::Yes : Fit::TooHard; }

    bool IsKeptBox(uint32 item)
    {
        return std::find(std::begin(KEPT_BOXES), std::end(KEPT_BOXES), item) != std::end(KEPT_BOXES) || (item >= COINWHISTLE_FIRST && item <= COINWHISTLE_LAST);
    }

    bool IsClam(ItemTemplate const& proto)
    {
        if (proto.StartQuest || proto.Spells[0].SpellId <= 0 || proto.Spells[0].SpellTrigger != ITEM_SPELLTRIGGER_ON_USE)
            return false;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(proto.Spells[0].SpellId);
        return spell && spell->Effects[0].Effect == SPELL_EFFECT_CREATE_RANDOM_ITEM;
    }

    // The lockpicking skill a lockbox asks for; 0 when lockpicking does not open it.
    uint32 LockSkill(ItemTemplate const& proto)
    {
        LockEntry const* lock = proto.LockID ? sLockStore.LookupEntry(proto.LockID) : nullptr;
        if (!lock)
            return 0;
        for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
            if (lock->Type[i] == LOCK_KEY_SKILL && lock->Index[i] == LOCKTYPE_PICKLOCK)
                return std::max<uint32>(lock->Skill[i], 1);
        return 0;
    }

    // Whether the bot can do this work on the item. flags: ITEM_FIELD_FLAGS. Read again on the item in its bags before the cast.
    Fit FitOf(Player* bot, Work work, uint32 entry, uint32 flags)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        if (!proto)
            return Fit::No;
        switch (work)
        {
            case Work::Disenchant:
                if (proto->Quality < ITEM_QUALITY_UNCOMMON || proto->Quality > ITEM_QUALITY_EPIC || (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR) || !proto->DisenchantID || proto->RequiredDisenchantSkill == uint32(-1) || !LootTemplates_Disenchant.HaveLootFor(proto->DisenchantID))
                    return Fit::No;
                return BySkill(bot, work, proto->RequiredDisenchantSkill);
            case Work::Prospect:
                if (!proto->HasFlag(ITEM_FLAG_IS_PROSPECTABLE) || !LootTemplates_Prospecting.HaveLootFor(entry))
                    return Fit::No;
                return BySkill(bot, work, proto->RequiredSkillRank);
            case Work::Mill:
                if (!proto->HasFlag(ITEM_FLAG_IS_MILLABLE) || !LootTemplates_Milling.HaveLootFor(entry))
                    return Fit::No;
                return BySkill(bot, work, proto->RequiredSkillRank);
            case Work::CombineLeather:
            case Work::CombineMotes:
            {
                Combine const* combine = CombineOf(work, entry);
                if (!combine)
                    return Fit::No;
                return !combine->recipe || bot->HasSpell(combine->recipe) ? Fit::Yes : Fit::TooHard;
            }
            case Work::PickLocks:
            {
                uint32 const needed = LockSkill(*proto);
                if (!needed || (flags & ITEM_FIELD_FLAG_UNLOCKED) || !proto->HasFlag(ITEM_FLAG_HAS_LOOT))
                    return Fit::No;
                return BySkill(bot, work, needed);
            }
            case Work::OpenContainers:
                if (IsKeptBox(entry) || (flags & ITEM_FIELD_FLAG_WRAPPED) || (proto->LockID && !(flags & ITEM_FIELD_FLAG_UNLOCKED)))
                    return Fit::No;
                if (!IsClam(*proto) && !(proto->HasFlag(ITEM_FLAG_HAS_LOOT) && LootTemplates_Item.HaveLootFor(entry)))
                    return Fit::No;
                return bot->GetLevel() >= proto->RequiredLevel ? Fit::Yes : Fit::TooHard;
            default:
                return Fit::No;
        }
    }

    // How many of the item one cast uses.
    uint32 PerCast(Work work, uint32 entry)
    {
        switch (work)
        {
            case Work::Prospect:
            case Work::Mill:
                return ORE_PER_CAST;
            case Work::CombineLeather:
            case Work::CombineMotes:
                if (Combine const* combine = CombineOf(work, entry))
                    return combine->count;
                return 1;
            default:
                return 1;
        }
    }

    bool OneAtATime(Work work) { return work == Work::Disenchant || work == Work::PickLocks || work == Work::OpenContainers; }

    // The casts that fall to one bot.
    constexpr uint32 Share(uint32 casts, uint32 workers) { return std::clamp<uint32>(casts / std::max<uint32>(workers, 1), 1, MAX_CASTS); }
    static_assert(Share(66, 1) == 10 && Share(66, 40) == 1 && Share(66, 20) == 3 && Share(1, 40) == 1);

    // ---------------------------------------------------------------- jobs

    using Counts = std::map<uint32, uint32>; // item -> count

    enum class Phase : uint8
    {
        Walk,
        Taking,  // the world thread takes a share
        Working,
        Giving,  // the world thread puts everything back
    };

    struct GuildJob
    {
        Work work = Work::Disenchant;
        Phase phase = Phase::Walk;
        TofuBots::Spots::Spot vault;
        uint32 startMs = 0;
        uint32 walkMs = 0;
        uint32 askedMs = 0;
        Counts base;             // its bags before the share came: only what is above this goes back
        uint32 entry = 0;        // the share
        ObjectGuid item;         // the one piece, when it comes one at a time
        uint32 left = 0;         // of the share, at the last look
        uint32 doneCount = 0;
        uint32 earned = 0;       // coins out of the containers
        uint32 castMs = 0;
        uint32 progressMs = 0;
        uint8 fails = 0;
        std::unordered_set<uint32> skip; // items that did not work
        bool ending = false;     // give back, then stop
        std::string why;
    };

    struct TakeResult
    {
        uint32 entry = 0; // 0: nothing taken
        uint32 count = 0;
        ObjectGuid item;
        bool refused = false; // there was something, but the bank did not give it
        bool tooHard = false; // what is left is above its skill
        bool noGuild = false;
    };

    struct GiveResult
    {
        bool full = false;
        std::vector<uint32> bound; // could not go into the bank
    };

    struct Request
    {
        bool take = false;
        Work work = Work::Disenchant;
        Counts base;
        uint32 gold = 0;
        std::unordered_set<uint32> skip;
    };

    std::mutex jobLock;
    std::unordered_map<ObjectGuid, GuildJob> jobs;
    std::unordered_map<ObjectGuid, Request> requests;
    std::unordered_map<ObjectGuid, TakeResult> takeResults;
    std::unordered_map<ObjectGuid, GiveResult> giveResults;

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        return jobs.count(guid) != 0;
    }

    std::optional<GuildJob> GetJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto const itr = jobs.find(guid);
        return itr == jobs.end() ? std::nullopt : std::optional<GuildJob>(itr->second);
    }

    void SetJob(ObjectGuid guid, GuildJob const& job)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs[guid] = job;
    }

    // giveBack: what is left of the share, and what came out of it, goes back into the bank in a moment.
    void DropJob(ObjectGuid guid, bool giveBack)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto const itr = jobs.find(guid);
        if (itr == jobs.end())
            return;
        if (giveBack && itr->second.phase != Phase::Walk)
            requests[guid] = { false, itr->second.work, itr->second.base, itr->second.earned, {} };
        else
            requests.erase(guid);
        jobs.erase(itr);
        takeResults.erase(guid);
        giveResults.erase(guid);
    }

    void Ask(ObjectGuid guid, GuildJob& job, bool take)
    {
        job.phase = take ? Phase::Taking : Phase::Giving;
        job.askedMs = getMSTime();
        std::lock_guard<std::mutex> guard(jobLock);
        jobs[guid] = job;
        takeResults.erase(guid);
        giveResults.erase(guid);
        requests[guid] = { take, job.work, job.base, take ? 0 : job.earned, job.skip };
    }

    template <class Result>
    std::optional<Result> Answer(std::unordered_map<ObjectGuid, Result>& results, ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto const itr = results.find(guid);
        if (itr == results.end())
            return std::nullopt;
        Result result = std::move(itr->second);
        results.erase(itr);
        return result;
    }

    // ---------------------------------------------------------------- the bags

    template <class Visit>
    void ForEachBagItem(Player* bot, Visit const& visit)
    {
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                visit(item);
        for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            if (Bag* container = bot->GetBagByPos(bag))
                for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                    if (Item* item = container->GetItemByPos(static_cast<uint8>(slot)))
                        visit(item);
    }

    Counts BagCounts(Player* bot)
    {
        Counts counts;
        ForEachBagItem(bot, [&counts](Item* item) { counts[item->GetEntry()] += item->GetCount(); });
        return counts;
    }

    uint32 CountIn(Counts const& counts, uint32 entry)
    {
        auto const itr = counts.find(entry);
        return itr == counts.end() ? 0 : itr->second;
    }

    // ---------------------------------------------------------------- the guild bank (world thread)

    struct Slot
    {
        uint8 tab = 0;
        uint8 slot = 0;
        ObjectGuid::LowType item = 0;
        uint32 entry = 0;
        uint32 count = 0;
        uint32 flags = 0;
        uint32 takenMs = 0; // a bot took from it, and the database may not know yet
    };

    struct Bank
    {
        std::vector<Slot> slots;
        uint32 readMs = 0;
    };

    std::unordered_map<uint32, Bank> banks; // by guild; world thread only

    Bank& ReadBank(uint32 guildId)
    {
        Bank& bank = banks[guildId];
        uint32 const now = getMSTime();
        if (bank.readMs && getMSTimeDiff(bank.readMs, now) < BANK_FRESH_MS)
            return bank;
        bank.readMs = std::max<uint32>(now, 1);

        std::vector<Slot> const old = std::move(bank.slots);
        bank.slots.clear();
        std::string tabList;
        for (uint8 tab : tabs)
            tabList += (tabList.empty() ? "" : ",") + std::to_string(tab);
        if (QueryResult result = CharacterDatabase.Query("SELECT gbi.TabId, gbi.SlotId, ii.guid, ii.itemEntry, ii.count, ii.flags FROM guild_bank_item gbi JOIN item_instance ii ON ii.guid = gbi.item_guid WHERE gbi.guildid = {} AND gbi.TabId IN ({}) ORDER BY gbi.TabId, gbi.SlotId", guildId, tabList))
        {
            do
            {
                Field* f = result->Fetch();
                bank.slots.push_back({ f[0].Get<uint8>(), f[1].Get<uint8>(), f[2].Get<uint32>(), f[3].Get<uint32>(), f[4].Get<uint32>(), f[5].Get<uint32>(), 0 });
            } while (result->NextRow());
        }
        for (Slot const& before : old)
            if (before.takenMs && getMSTimeDiff(before.takenMs, now) < BANK_LAG_MS)
                for (Slot& slot : bank.slots)
                    if (slot.item == before.item)
                    {
                        slot.count = std::min(slot.count, before.count);
                        slot.takenMs = before.takenMs;
                    }
        return bank;
    }

    TakeResult Take(Player* bot, Guild* guild, Request const& request, uint32 workers)
    {
        TakeResult result;
        Bank& bank = ReadBank(guild->GetId());

        // What the bot can do something with, by item, in the order of the slots.
        std::vector<std::pair<uint32, uint32>> choices;
        for (Slot const& slot : bank.slots)
        {
            if (!slot.count || request.skip.count(slot.entry))
                continue;
            Fit const fit = FitOf(bot, request.work, slot.entry, slot.flags);
            if (fit == Fit::TooHard)
                result.tooHard = true;
            if (fit != Fit::Yes)
                continue;
            auto itr = std::find_if(choices.begin(), choices.end(), [&slot](auto const& choice) { return choice.first == slot.entry; });
            if (itr == choices.end())
                choices.emplace_back(slot.entry, slot.count);
            else
                itr->second += slot.count;
        }
        std::erase_if(choices, [&request](auto const& choice) { return choice.second < PerCast(request.work, choice.first); });

        for (auto const& [entry, available] : choices)
        {
            uint32 const perCast = PerCast(request.work, entry);
            uint32 const wanted = OneAtATime(request.work) ? 1 : perCast * Share(available / perCast, workers);
            uint32 const before = bot->GetItemCount(entry, false);
            uint32 got = 0;
            for (Slot& slot : bank.slots)
            {
                if (got >= wanted)
                    break;
                if (slot.entry != entry || !slot.count || FitOf(bot, request.work, slot.entry, slot.flags) != Fit::Yes)
                    continue;
                uint32 const take = std::min(wanted - got, slot.count);
                guild->SwapItemsWithInventory(bot, true, slot.tab, slot.slot, NULL_BAG, NULL_SLOT, take < slot.count ? take : 0);
                uint32 const now = bot->GetItemCount(entry, false) - before;
                slot.takenMs = std::max<uint32>(getMSTime(), 1);
                if (now <= got)
                {
                    slot.count = 0; // someone else was faster, or the bank refused: leave it alone for a moment
                    result.refused = true;
                    continue;
                }
                slot.count -= std::min(slot.count, now - got);
                got = now;
                if (wanted == 1)
                    result.item = ObjectGuid::Create<HighGuid::Item>(slot.item);
            }
            if (got)
            {
                result.entry = entry;
                result.count = got;
                result.refused = false;
                return result;
            }
        }
        return result;
    }

    GiveResult Give(Player* bot, Guild* guild, Request const& request)
    {
        GiveResult result;
        Counts const now = BagCounts(bot);
        for (auto const& [entry, count] : now)
        {
            uint32 left = count - std::min(count, CountIn(request.base, entry));
            if (!left)
                continue;
            std::vector<Item*> stacks;
            ForEachBagItem(bot, [&stacks, entry = entry](Item* item) { if (item->GetEntry() == entry) stacks.push_back(item); });
            for (Item* item : stacks)
            {
                if (!left)
                    break;
                if (!item->CanBeTraded())
                {
                    result.bound.push_back(entry);
                    break;
                }
                uint32 const stack = item->GetCount();
                uint32 const split = stack > left ? left : 0;
                uint8 const bag = item->GetBagSlot();
                uint8 const slot = item->GetSlot();
                for (uint8 tab : tabs)
                {
                    uint32 const before = bot->GetItemCount(entry, false);
                    guild->SwapItemsWithInventory(bot, false, tab, NULL_SLOT, bag, slot, split);
                    uint32 const moved = before - std::min(before, bot->GetItemCount(entry, false));
                    left -= std::min(left, moved);
                    // A full tab can take a part of the stack; the rest is still in the same place.
                    if (moved >= (split ? split : stack))
                        break;
                }
            }
            if (left && (result.bound.empty() || result.bound.back() != entry))
                result.full = true;
        }
        if (uint32 const gold = std::min(request.gold, bot->GetMoney()))
            guild->HandleMemberDepositMoney(bot->GetSession(), gold);
        return result;
    }

    void ProcessRequests()
    {
        std::unordered_map<ObjectGuid, Request> work;
        std::map<std::pair<uint32, Work>, uint32> workers; // bots per guild and work
        {
            std::lock_guard<std::mutex> guard(jobLock);
            if (requests.empty())
                return;
            work.swap(requests);
            for (auto const& [guid, job] : jobs)
                if (Player* bot = ObjectAccessor::FindPlayer(guid))
                    ++workers[{ bot->GetGuildId(), job.work }];
        }
        for (auto const& [guid, request] : work)
        {
            Player* bot = ObjectAccessor::FindPlayer(guid);
            Guild* guild = bot && bot->IsInWorld() && bot->GetGuildId() ? sGuildMgr->GetGuildById(bot->GetGuildId()) : nullptr;
            TakeResult taken;
            GiveResult given;
            if (!guild)
                taken.noGuild = true;
            else if (request.take)
            {
                taken = Take(bot, guild, request, workers[{ guild->GetId(), request.work }]);
                // The slot held something else by now, and that came along: back with it.
                if (!taken.entry && taken.refused)
                    Give(bot, guild, { false, request.work, request.base, 0, {} });
            }
            else
                given = Give(bot, guild, request);

            std::lock_guard<std::mutex> guard(jobLock);
            if (!jobs.count(guid))
            {
                // Stopped while the share was on its way: straight back with it.
                if (request.take && taken.entry)
                    requests[guid] = { false, request.work, request.base, 0, {} };
                continue;
            }
            if (request.take)
                takeResults[guid] = taken;
            else
                giveResults[guid] = given;
        }
    }

    // ---------------------------------------------------------------- the bot

    bool IsWorkBot(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = bot && botAI ? botAI->GetMaster() : nullptr;
        return master && master != bot && TofuBots::IsClientPlayer(master) && TofuBots::IsOwnBot(bot);
    }

    std::string ActionName(Work work) { return std::string("tofu work ") + TextOf(work).command; }

    class TofuGuildWorkAction : public Action
    {
    public:
        TofuGuildWorkAction(PlayerbotAI* botAI, Work work) : Action(botAI, ActionName(work)), _work(work) {}

        bool Execute(Event event) override
        {
            if (!IsWorkBot(bot, botAI) || event.getOwner() != botAI->GetMaster() || !bot->IsAlive())
                return false;
            WorkText const& text = TextOf(_work);
            if (bot->IsInCombat())
                return Refuse(std::string("Cannot start ") + text.doing + ", in combat");
            if (text.spell && !bot->HasSpell(text.spell))
                return Refuse(text.cannot);
            if (!bot->GetGuildId())
                return Refuse("Not in a guild, so it has no guild bank");
            std::optional<TofuBots::Spots::Spot> const vault = TofuBots::Spots::Nearest(bot, TofuBots::Spots::Kind::GuildVault);
            if (!vault)
                return Refuse("No guild vault within " + TofuBots::Spots::RangeText());
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::GuildWork);
            DropJob(bot->GetGUID(), true);
            GuildJob job;
            job.work = _work;
            job.vault = *vault;
            job.startMs = getMSTime();
            job.walkMs = TofuBots::Spots::WalkTime(bot, *vault);
            SetJob(bot->GetGUID(), job);
            return true;
        }

    private:
        bool Refuse(std::string const& why)
        {
            TofuBotReport::Say(bot, why);
            return true;
        }

        Work _work;
    };

    class TofuGuildWorkTrigger : public Trigger
    {
    public:
        TofuGuildWorkTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override { return bot && !TofuBots::Tools::Fighting(bot) && HasJob(bot->GetGUID()); }
    };

    class TofuGuildWorkJobAction : public MovementAction
    {
    public:
        TofuGuildWorkJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<GuildJob> job = GetJob(bot->GetGUID());
            if (!job)
                return false;
            if (!IsWorkBot(bot, botAI) || !bot->IsAlive() || bot->GetMapId() != job->vault.mapId)
            {
                DropJob(bot->GetGUID(), true);
                return false;
            }
            switch (job->phase)
            {
                case Phase::Walk:
                    return Walk(*job);
                case Phase::Taking:
                    return Taken(*job);
                case Phase::Working:
                    return DoWork(*job);
                case Phase::Giving:
                    return Given(*job);
            }
            return false;
        }

    private:
        bool Walk(GuildJob& job)
        {
            if (getMSTimeDiff(job.startMs, getMSTime()) > job.walkMs)
                return Stop(job, "could not reach the guild vault in time");
            if (bot->IsNonMeleeSpellCast(false))
                return true;
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            if (bot->GetExactDist(job.vault.x, job.vault.y, job.vault.z) > ARRIVE_DISTANCE)
            {
                if (!MoveTo(job.vault.mapId, job.vault.x, job.vault.y, job.vault.z) && !IsMovingAllowed())
                    return Stop(job, "cannot move right now");
                return true;
            }
            GameObject* vault = TofuBots::Spots::Find(bot, job.vault);
            if (!vault)
                return Stop(job, "the guild vault is not there");
            if (!bot->IsWithinDistInMap(vault, INTERACTION_DISTANCE - 1.0f))
            {
                MoveTo(vault, 2.0f);
                return true;
            }
            bot->StopMoving();
            return Next(job);
        }

        // Another share.
        bool Next(GuildJob& job)
        {
            if (bot->GetFreeInventorySpace() < MIN_FREE_SLOTS)
                return Stop(job, "bags full");
            job.base = BagCounts(bot);
            job.entry = 0;
            job.item.Clear();
            job.left = 0;
            job.earned = 0;
            job.fails = 0;
            Ask(bot->GetGUID(), job, true);
            return true;
        }

        bool Taken(GuildJob& job)
        {
            std::optional<TakeResult> const result = Answer(takeResults, bot->GetGUID());
            if (!result)
            {
                if (getMSTimeDiff(job.askedMs, getMSTime()) <= BANK_WAIT_MS)
                    return true;
                return Stop(job, "the guild bank did not answer");
            }
            if (result->noGuild)
                return Stop(job, "it left the guild");
            if (!result->entry)
            {
                if (result->refused)
                    return Stop(job, "the guild bank gives it nothing more (its rank's rights or daily limit)");
                return Finish(job, result->tooHard);
            }
            job.entry = result->entry;
            job.item = result->item;
            job.left = result->count;
            job.progressMs = getMSTime();
            job.phase = Phase::Working;
            SetJob(bot->GetGUID(), job);
            return true;
        }

        // Off its mount and out of a form, standing, and still: PlayerbotAI::CastSpell refuses a cast otherwise.
        void ReadyToCast()
        {
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            if (bot->GetShapeshiftForm() != FORM_NONE && bot->getClass() != CLASS_WARRIOR)
                bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            if (!bot->IsStandState())
                bot->SetStandState(UNIT_STAND_STATE_STAND);
            if (bot->isMoving())
                bot->StopMoving();
        }

        uint32 LeftOf(GuildJob const& job) const
        {
            uint32 const have = bot->GetItemCount(job.entry, false);
            return have - std::min(have, CountIn(job.base, job.entry));
        }

        // The piece to work on: the very one it took where that is known, never one of its own while that is there.
        Item* Piece(GuildJob const& job) const
        {
            if (Item* item = job.item ? bot->GetItemByGuid(job.item) : nullptr)
                return item->IsEquipped() ? nullptr : item;
            if (job.work == Work::Disenchant)
                return nullptr;
            Item* found = nullptr;
            uint32 const needed = job.work == Work::Prospect || job.work == Work::Mill ? ORE_PER_CAST : 1;
            ForEachBagItem(bot, [&found, &job, needed](Item* item) { if (!found && item->GetEntry() == job.entry && item->GetCount() >= needed) found = item; });
            return found;
        }

        bool DoWork(GuildJob& job)
        {
            if (bot->IsNonMeleeSpellCast(false))
                return true;
            TofuBots::Containers::TakeOpenLoot(bot);
            uint32 const now = getMSTime();
            uint32 const left = LeftOf(job);
            if (left < job.left)
            {
                job.doneCount += job.left - left;
                job.left = left;
                job.progressMs = now;
                job.fails = 0;
                SetJob(bot->GetGUID(), job);
            }
            if (left < PerCast(job.work, job.entry))
                return Back(job);
            if (getMSTimeDiff(job.castMs, now) < PAUSE_MS + job.fails * RETRY_MS)
                return true;
            Item* piece = Piece(job);
            if (!piece || job.fails >= MAX_FAILS || getMSTimeDiff(job.progressMs, now) > STUCK_MS)
            {
                LOG_INFO("module", "TofuBotsAdjustments: guild work: {} could not work on item {} ({}); it goes back.", bot->GetName(), job.entry, TextOf(job.work).command);
                job.skip.insert(job.entry);
                return Back(job);
            }
            ReadyToCast();
            job.castMs = now;
            // A cast that began counts as a fail until the item is gone, so one that never works ends too.
            ++job.fails;
            Try(job, piece);
            SetJob(bot->GetGUID(), job);
            return true;
        }

        void Try(GuildJob& job, Item* piece)
        {
            // What it holds is not what it asked for: leave it alone.
            bool const picked = job.work == Work::PickLocks && !piece->IsLocked();
            if (!picked && FitOf(bot, job.work, piece->GetEntry(), piece->GetUInt32Value(ITEM_FIELD_FLAGS)) != Fit::Yes)
            {
                job.fails = MAX_FAILS;
                return;
            }
            switch (job.work)
            {
                case Work::Disenchant:
                case Work::Prospect:
                case Work::Mill:
                    botAI->CastSpell(TextOf(job.work).spell, bot, piece);
                    break;
                case Work::CombineLeather:
                case Work::CombineMotes:
                    if (Combine const* combine = CombineOf(job.work, job.entry); combine && combine->recipe)
                        botAI->CastSpell(combine->recipe, bot);
                    else
                        TofuBots::Containers::Use(bot, piece);
                    break;
                case Work::PickLocks:
                    if (picked)
                        Open(job, piece);
                    else
                        botAI->CastSpell(SPELL_PICK_LOCK, bot, piece);
                    break;
                case Work::OpenContainers:
                    Open(job, piece);
                    break;
                default:
                    break;
            }
        }

        void Open(GuildJob& job, Item* piece)
        {
            uint32 const before = bot->GetMoney();
            if (TofuBots::Containers::CanOpen(piece))
                TofuBots::Containers::Open(bot, piece);
            else if (TofuBots::Containers::OpensByUse(piece))
                TofuBots::Containers::Use(bot, piece);
            job.earned += bot->GetMoney() - std::min(before, bot->GetMoney());
        }

        bool Back(GuildJob& job)
        {
            Ask(bot->GetGUID(), job, false);
            return true;
        }

        bool Given(GuildJob& job)
        {
            std::optional<GiveResult> const result = Answer(giveResults, bot->GetGUID());
            if (!result)
            {
                if (getMSTimeDiff(job.askedMs, getMSTime()) <= BANK_WAIT_MS)
                    return true;
                return Stop(job, "the guild bank did not answer");
            }
            for (uint32 entry : result->bound)
                if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry))
                    TofuBotReport::Say(bot, "Keeps what binds on pickup", ChatHelper::FormatItem(proto));
            if (result->full)
                return Stop(job, TabsText() + (tabs.size() > 1 ? " take" : " takes") + " nothing more: full, or its rank may not deposit there");
            return Next(job);
        }

        void SayDone(GuildJob const& job)
        {
            if (!job.doneCount)
                return;
            TofuBotReport::Say(bot, TextOf(job.work).done, std::to_string(job.doneCount));
        }

        bool Finish(GuildJob const& job, bool tooHard)
        {
            DropJob(bot->GetGUID(), false);
            SayDone(job);
            if (tooHard)
                TofuBotReport::Say(bot, job.work == Work::CombineLeather ? "Left scraps it has no recipe for" : "Left what is above its skill");
            else if (!job.doneCount)
                TofuBotReport::Say(bot, std::string("Nothing to ") + TextOf(job.work).nothing + " in " + TabsText());
            return true;
        }

        bool Stop(GuildJob const& job, std::string const& why)
        {
            DropJob(bot->GetGUID(), true);
            SayDone(job);
            TofuBotReport::Say(bot, std::string("Stopped ") + TextOf(job.work).doing, why);
            return true;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuGuildWorkStrategy : public Strategy
    {
    public:
        TofuGuildWorkStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            for (uint8 i = 0; i < static_cast<uint8>(Work::Count); ++i)
                triggers.push_back(new TriggerNode(WORKS[i].command, { NextAction(ActionName(static_cast<Work>(i)), ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuGuildWorkStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuGuildWorkStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuGuildWorkStrategy(botAI); }; }
    };

    class TofuGuildWorkTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuGuildWorkTriggerContext()
        {
            Add<Work::Disenchant>();
            Add<Work::Prospect>();
            Add<Work::Mill>();
            Add<Work::CombineLeather>();
            Add<Work::CombineMotes>();
            Add<Work::PickLocks>();
            Add<Work::OpenContainers>();
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuGuildWorkTrigger(botAI); };
        }

    private:
        template <Work W>
        void Add()
        {
            creators[TextOf(W).command] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, TextOf(W).command); };
        }
    };

    class TofuGuildWorkActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuGuildWorkActionContext()
        {
            Add<Work::Disenchant>();
            Add<Work::Prospect>();
            Add<Work::Mill>();
            Add<Work::CombineLeather>();
            Add<Work::CombineMotes>();
            Add<Work::PickLocks>();
            Add<Work::OpenContainers>();
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuGuildWorkJobAction(botAI); };
        }

    private:
        template <Work W>
        void Add()
        {
            creators[ActionName(W)] = [](PlayerbotAI* botAI) -> Action* { return new TofuGuildWorkAction(botAI, W); };
        }
    };

    template <class... Ctx>
    void RegisterIn()
    {
        (Ctx::sharedStrategyContexts.Add(new TofuGuildWorkStrategyContext()), ...);
        (Ctx::sharedTriggerContexts.Add(new TofuGuildWorkTriggerContext()), ...);
        (Ctx::sharedActionContexts.Add(new TofuGuildWorkActionContext()), ...);
    }

    void AppendStrategy(std::string& list)
    {
        if (list.find(STRATEGY_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += STRATEGY_ENTRY;
    }

    void LoadTabs()
    {
        std::vector<uint8> read;
        std::string const list = sConfigMgr->GetOption<std::string>("TofuBotsAdjustments.Professions.GuildBankTabs", "1,2");
        for (std::string_view part : Acore::Tokenize(list, ',', false))
            if (int const tab = std::atoi(std::string(part).c_str()); tab >= 1 && tab <= static_cast<int>(GUILD_BANK_MAX_TABS) && std::find(read.begin(), read.end(), tab - 1) == read.end())
                read.push_back(static_cast<uint8>(tab - 1));
        tabs = read.empty() ? std::vector<uint8>{ 0, 1 } : read;
    }
}

class TofuBotGuildWork_WorldScript : public WorldScript
{
public:
    TofuBotGuildWork_WorldScript() : WorldScript("TofuBotGuildWork_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override { LoadTabs(); }

    void OnUpdate(uint32 /*diff*/) override
    {
        ProcessRequests();
        if (!registered)
        {
            registered = true;
            BuildCombines();
            TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::GuildWork, { [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/) -> std::optional<TofuBots::Tools::Stopped>
            {
                std::optional<GuildJob> const job = GetJob(bot->GetGUID());
                if (!job)
                    return std::nullopt;
                DropJob(bot->GetGUID(), true);
                return TofuBots::Tools::Stopped{ TextOf(job->work).doing, job->doneCount ? std::to_string(job->doneCount) + " done" : "" };
            } });
            TofuBots::Controller::RegisterTask(TofuBots::Model::Task::GuildWork, [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::GuildWork); }, true);
            RegisterIn<WarriorAiObjectContext, PaladinAiObjectContext, DruidAiObjectContext, DKAiObjectContext, HunterAiObjectContext, MageAiObjectContext, PriestAiObjectContext, RogueAiObjectContext, ShamanAiObjectContext, WarlockAiObjectContext>();
            LOG_INFO("module", "TofuBotsAdjustments: guild bank work enabled (disenchant, prospect, mill, combine {} kinds of scraps and {} of motes and essences, pick locks, open containers; {}).", leather.size(), motes.size(), TabsText());
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotGuildWork_PlayerScript : public PlayerScript
{
public:
    TofuBotGuildWork_PlayerScript() : PlayerScript("TofuBotGuildWork_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            DropJob(player->GetGUID(), false);
    }
};

void AddSC_tofubots_guild_work()
{
    new TofuBotGuildWork_WorldScript();
    new TofuBotGuildWork_PlayerScript();
}
