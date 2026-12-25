/*
 * mod-tofubots-adjustments (Tofu Worldview): "train <profession>" for a player's own bots (altbots, class bots, autonomous alts while grouped with him).
 *
 * At the GM Island guild hub (the hub point and radius of mod-autonomous-altbots' AutonomousAltBots.Hub.* keys), the bot levels one crafting profession from its skill to that profession's target (TARGETS: the skill its profession bonus needs, and the Cooking and Jewelcrafting dailies), as a player would, in a hands-off loop that keeps going until the target:
 *  0. It gets the tools of the profession first (TofuBots::Tools, BotTools.h: bags, own bank, guild bank, then a vendor) and stops when it cannot.
 *  1. It reads its bags and the guild bank tabs in Professions.GuildBankTabs (1 and 2) and plans the cheapest path: at each skill it picks the recipe with the lowest gold cost per expected skill point, counting reagents in its bags or those tabs as free (ties go to fewer casts, then to the recipe whose scarcest reagent is most plentiful there), vendor reagents at the hub vendors' price, intermediates as recipes of their own, and dust, essences, shards, gems, and pigments from disenchanting, prospecting, or milling items in those tabs (expected yields from the loot tables). It trains only the ranks and recipes the path uses, plus the profession's bonus recipes (BONUS). It learns recipes from hub trainers; only when no trainer or known recipe can raise the skill at all does it learn one from a recipe item (pattern, plan, manual, formula, design) in its bags or those tabs, the one that stays useful longest. It never buys recipes from vendors. Skill gain: the live SkillGain.Crafting points per skill-up, and the SkillChance bands as the four-band core patch 0002 uses them (Orange and Yellow below the yellow-gray midpoint, Green from it to gray, Grey at gray).
 *  2. It walks to a guild vault and takes exactly the planned items and the gold the plan costs beyond what it carries, then to the vendors, trainers, and crafting stations of the hub (forge, anvil, and the other spell focus objects), and crafts. Enchanting enchants its own equipped gear (overwriting enchants). After each plan it deposits back into those tabs everything it crafted, what is left of what it withdrew, and the unused part of the gold it withdrew (it keeps its own gold and its tools), then plans again.
 *  3. On a snag it walks to the nearest guild vault of the hub, waits there, and says once what it needs: when nothing can be made, what to bring for the next stretch (Planner::ShoppingList: the recipe needing the fewest missing items per skill point) or a recipe it could learn; when the gold is short (its own plus the guild bank's), the shortfall. The wait ends when its bags or gold change (a trade) or every MATERIAL_RECHECK_MS (the tabs).
 *  4. It stops by itself, saying why, only for a tool it cannot get, a rank its level cannot train, no hub trainer for the next rank, MAX_STUCK plans in a row that raised nothing, or the target. "train stop", "stop profession", any movement command of its master, or another profession job ends it too (BotTools.cpp; it leaves guild bank items in its bags then). Leaving the hub pauses it (it follows its master again meanwhile); its logout or a server restart ends it (toggle TOGGLE, value the profession).
 * It is an override of the bot's stance and movement mode (BotTools.h): while it runs the bot does not follow or fight on its own, and afterwards it follows, or walks back to its Stay or Guard spot.
 * Every line it says and each step goes to Server.log as "TofuBotsAdjustments: train <bot>: <text>".
 *
 * Guild bank reads and moves run on the world thread (the queue below), as mod-autonomous-altbots' multibox does. No playerbots file is edited: the strategy "tofu professions" is registered into the ten class registries on the first world tick (only when TofuBotsAdjustments.Professions.Enable is 1 at startup) and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "Bag.h"
#include "Config.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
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
#include "Trainer.h"
#include "World.h"
#include "WorldSession.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "ChatHelper.h"
#include "Event.h"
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

#include "BotToggles.h"
#include "BotTools.h"
#include "BotRiding.h"
#include "MoveSpline.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu professions";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;

    std::string const CMD_TRAIN = "train";
    std::string const ACT_TRAIN = "tofu train";
    std::string const JOB = "tofu train job";
    std::string const TOGGLE = "profession training"; // value: the profession's name, while training is on

    constexpr uint32 SPELL_DISENCHANT = 13262;
    constexpr uint32 SPELL_PROSPECTING = 31252;
    constexpr uint32 SPELL_MILLING = 51005;

    constexpr float ARRIVE_DISTANCE = 3.5f;     // from a vault, trainer, vendor, or station spawn point
    constexpr float NPC_FIND_RANGE = 30.0f;      // around a spawn point (NPCs may wander)
    constexpr uint32 MAX_PLAN_STEPS = 600;       // skill steps simulated per plan
    constexpr uint32 MAX_RESOLVE_DEPTH = 2;      // intermediate crafts resolved this deep
    constexpr uint32 LOOP_CHECK_MS = 5 * IN_MILLISECONDS;          // waiting or away from the hub: how often it looks again
    constexpr uint32 MATERIAL_RECHECK_MS = 30 * IN_MILLISECONDS;   // waiting: how often it reads the tabs again
    constexpr uint32 BANK_REFUSED_MS = 5 * MINUTE * IN_MILLISECONDS; // after the guild bank refused gold, its gold does not count this long
    constexpr uint32 MAX_STUCK = 3;                                // plans in a row that raised nothing before it stops
    constexpr uint32 BANK_WAIT_MS = 10 * IN_MILLISECONDS;
    constexpr uint32 VAULT_WALK_MS = 60 * IN_MILLISECONDS;         // waiting: at most this long on the way to the vault
    constexpr uint32 IDLE_CAST_MS = 400;         // after a cast ends, before the next (loot arrives)
    constexpr uint32 CAST_RETRY_MS = 1500;       // extra wait per cast in a row that would not start
    constexpr uint32 MAX_CAST_FAILS = 3;         // casts in a row that would not start before it gives up on that step
    constexpr double INF = std::numeric_limits<double>::infinity();

    // ---------------------------------------------------------------- professions, targets, bonuses

    struct Profession
    {
        std::string name; // lowercase, as TofuBot sends it
        uint32 skill;
        uint32 target;
        std::vector<uint32> bonus; // trainer spells taught once the target is reached (stock trainer_spell at core 020e207)
    };

    // Targets (Chris, 2026-12-17): the minimum the profession bonus needs, the dailies for Cooking (350) and Jewelcrafting (375), Alchemy 435 for the Northrend flasks Mixology boosts, First Aid 400 (past 350 only Frostweave Bandage 45545 comes from a trainer; Heavy Frostweave Bandage needs Manual 39152, which bots never use, so the bot stops where Frostweave turns gray if that is below 400).
    std::vector<Profession> const PROFESSIONS = {
        { "alchemy", SKILL_ALCHEMY, 435, { 53042, 53901, 53902, 53903, 54213 } },
        { "blacksmithing", SKILL_BLACKSMITHING, 400, { 55628, 55641 } },
        { "enchanting", SKILL_ENCHANTING, 400, { 44645, 44636, 59636 } },
        { "engineering", SKILL_ENGINEERING, 410, { 55002, 63765, 54793, 54736, 54999, 54998, 63770, 55016, 67839 } },
        { "inscription", SKILL_INSCRIPTION, 400, { 61117, 61118, 61119, 61120 } },
        { "jewelcrafting", SKILL_JEWELCRAFTING, 375, {} },
        { "leatherworking", SKILL_LEATHERWORKING, 400, { 57683, 57690, 57691 } },
        { "tailoring", SKILL_TAILORING, 420, { 55642, 55769, 55777 } },
        { "cooking", SKILL_COOKING, 350, {} },
        { "first aid", SKILL_FIRST_AID, 400, {} },
    };

    Profession const* FindProfession(std::string name)
    {
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        while (!name.empty() && name.back() == ' ')
            name.pop_back();
        while (!name.empty() && name.front() == ' ')
            name.erase(name.begin());
        if (name == "firstaid")
            name = "first aid";
        for (Profession const& profession : PROFESSIONS)
            if (profession.name == name)
                return &profession;
        return nullptr;
    }

    std::string SkillName(uint32 skill)
    {
        for (Profession const& profession : PROFESSIONS)
            if (profession.skill == skill)
            {
                std::string name = profession.name;
                name[0] = static_cast<char>(std::toupper(name[0]));
                return name;
            }
        return "that profession";
    }

    // ---------------------------------------------------------------- settings

    struct Settings
    {
        bool enable = false;
        std::vector<uint8> tabs = { 0, 1 }; // 0-based tab ids
        uint32 hubMap = 1;
        float hubX = 16228.407f;
        float hubY = 16306.691f;
        float hubZ = 29.263594f;
        float hubRadius = 120.0f;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Professions.Enable", false);
        s.tabs.clear();
        std::stringstream list(sConfigMgr->GetOption<std::string>("TofuBotsAdjustments.Professions.GuildBankTabs", "1,2"));
        std::string token;
        while (std::getline(list, token, ','))
        {
            try
            {
                int const tab = std::stoi(token);
                if (tab >= 1 && tab <= 6)
                    s.tabs.push_back(static_cast<uint8>(tab - 1));
            }
            catch (...)
            {
            }
        }
        if (s.tabs.empty())
            s.tabs = { 0, 1 };
        // The hub of mod-autonomous-altbots (its keys are the one home of the hub point).
        s.hubMap = sConfigMgr->GetOption<uint32>("AutonomousAltBots.Hub.Map", 1, false);
        s.hubX = sConfigMgr->GetOption<float>("AutonomousAltBots.Hub.X", 16228.407f, false);
        s.hubY = sConfigMgr->GetOption<float>("AutonomousAltBots.Hub.Y", 16306.691f, false);
        s.hubZ = sConfigMgr->GetOption<float>("AutonomousAltBots.Hub.Z", 29.263594f, false);
        s.hubRadius = std::max(20.0f, sConfigMgr->GetOption<float>("AutonomousAltBots.Hub.Radius", 120.0f, false));
        settings = s;
    }

    // The tabs as players number them: "1 and 2" (with `last` " or ": "1 or 2").
    std::string TabsText(std::string const& last = " and ")
    {
        std::string text;
        for (size_t i = 0; i < settings.tabs.size(); ++i)
        {
            if (i)
                text += i + 1 == settings.tabs.size() ? last : ", ";
            text += std::to_string(settings.tabs[i] + 1);
        }
        return text;
    }

    bool AtHub(Player* bot)
    {
        return bot->GetMapId() == settings.hubMap && bot->GetExactDist(settings.hubX, settings.hubY, settings.hubZ) <= settings.hubRadius;
    }

    // ---------------------------------------------------------------- hub and data index (built once on the world thread)

    struct Spot
    {
        uint32 entry;
        float x;
        float y;
        float z;
    };

    struct VendorOffer
    {
        uint32 entry;    // vendor creature entry
        uint32 slot;     // index in its vendor list
        uint32 price;    // per BuyCount bundle
        uint32 buyCount; // items per bundle
    };

    struct TrainerOffer
    {
        uint32 trainerEntry;
        uint32 trainerSpell; // what the trainer teaches (cast or learned)
        uint32 learned;      // the spell the character ends up with
        uint32 cost;
        uint32 reqSkill;
        uint32 reqLevel;
        std::array<uint32, 3> reqAbility;
    };

    struct RankOffer
    {
        TrainerOffer offer;
        uint32 maxSkill; // step * 75
    };

    struct Recipe
    {
        uint32 spell = 0;
        uint32 skill = 0;
        uint32 yellow = 0;
        uint32 gray = 0;
        uint32 minSkill = 0;
        uint32 createItem = 0;
        uint32 createCount = 1;
        bool enchant = false;
        std::vector<std::pair<uint32, uint32>> reagents;
        std::vector<uint32> totems;
        std::vector<uint32> totemCategories;
        uint32 focus = 0;
        std::optional<TrainerOffer> trainer; // cheapest hub trainer that teaches it
        std::vector<uint32> books;           // recipe items that teach it (patterns, plans, manuals, formulas, designs)
    };

    struct Yield
    {
        uint32 spell;       // disenchant, prospecting, or milling
        uint32 skill;       // enchanting, jewelcrafting, or inscription
        uint32 perCast;     // source items per cast (1 or 5)
        double expected;    // result items per cast
    };

    struct Index
    {
        std::vector<Spot> vaults;
        std::unordered_map<uint32, std::vector<Spot>> foci;   // spell focus id -> spawns
        std::unordered_map<uint32, Spot> trainerSpots;       // trainer creature entry -> spawn
        std::unordered_map<uint32, Spot> vendorSpots;        // vendor creature entry -> spawn
        std::unordered_map<uint32, VendorOffer> vendorItems; // item -> cheapest hub offer
        std::unordered_map<uint32, std::vector<RankOffer>> ranks;          // skill -> rank spells at the hub
        std::unordered_map<uint32, std::vector<uint32>> recipesBySkill;    // skill -> recipe spells
        std::unordered_map<uint32, Recipe> recipes;                        // recipe spell -> recipe
        std::unordered_map<uint32, std::vector<uint32>> producers;         // item -> recipe spells creating it
        std::unordered_map<uint32, std::vector<std::pair<uint32, Yield>>> sources; // result item -> (source item, yield)
        std::unordered_map<uint32, uint32> bookSpell;                      // recipe item -> recipe spell it teaches
    };

    std::once_flag indexOnce;
    Index idx;

    uint32 ProfessionSkillOf(uint32 spellId, uint32* yellow = nullptr, uint32* gray = nullptr, uint32* minSkill = nullptr)
    {
        SkillLineAbilityMapBounds const bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        for (auto itr = bounds.first; itr != bounds.second; ++itr)
        {
            SkillLineAbilityEntry const* ability = itr->second;
            SkillLineEntry const* line = sSkillLineStore.LookupEntry(ability->SkillLine);
            if (!line || (line->categoryId != SKILL_CATEGORY_PROFESSION && line->categoryId != SKILL_CATEGORY_SECONDARY))
                continue;
            if (yellow)
                *yellow = ability->TrivialSkillLineRankLow;
            if (gray)
                *gray = ability->TrivialSkillLineRankHigh;
            if (minSkill)
                *minSkill = ability->MinSkillLineRank;
            return ability->SkillLine;
        }
        return 0;
    }

    uint32 LearnedSpellOf(uint32 trainerSpell)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(trainerSpell);
        if (!info)
            return 0;
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.IsEffect(SPELL_EFFECT_LEARN_SPELL) && effect.TriggerSpell)
                return effect.TriggerSpell;
        return trainerSpell;
    }

    // A profession rank spell: SPELL_EFFECT_SKILL on the skill; the core sets the maximum to step * 75.
    uint32 RankMaxOf(uint32 spellId, uint32 skill)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info)
            return 0;
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.IsEffect(SPELL_EFFECT_SKILL) && static_cast<uint32>(effect.MiscValue) == skill)
                return static_cast<uint32>(std::max(1, effect.CalcValue())) * 75;
        return 0;
    }

    bool BuildRecipe(uint32 spellId, Recipe& recipe)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info)
            return false;
        uint32 yellow = 0, gray = 0, minSkill = 0;
        uint32 const skill = ProfessionSkillOf(spellId, &yellow, &gray, &minSkill);
        if (!skill || !gray)
            return false;
        recipe.spell = spellId;
        recipe.skill = skill;
        recipe.yellow = yellow;
        recipe.gray = gray;
        recipe.minSkill = minSkill;
        bool useful = false;
        for (SpellEffectInfo const& effect : info->GetEffects())
        {
            if (effect.IsEffect(SPELL_EFFECT_CREATE_ITEM) && effect.ItemType)
            {
                recipe.createItem = effect.ItemType;
                recipe.createCount = static_cast<uint32>(std::max(1, effect.CalcValue()));
                useful = true;
            }
            else if (effect.IsEffect(SPELL_EFFECT_ENCHANT_ITEM))
            {
                recipe.enchant = true;
                useful = true;
            }
        }
        if (!useful)
            return false;
        for (uint32 i = 0; i < MAX_SPELL_REAGENTS; ++i)
            if (info->Reagent[i] > 0 && info->ReagentCount[i] > 0)
                recipe.reagents.emplace_back(static_cast<uint32>(info->Reagent[i]), info->ReagentCount[i]);
        for (uint32 i = 0; i < 2; ++i)
        {
            if (info->Totem[i])
                recipe.totems.push_back(info->Totem[i]);
            if (info->TotemCategory[i])
                recipe.totemCategories.push_back(info->TotemCategory[i]);
        }
        recipe.focus = info->RequiresSpellFocus;
        return true;
    }

    Recipe* RecipeFor(uint32 spellId)
    {
        auto itr = idx.recipes.find(spellId);
        if (itr != idx.recipes.end())
            return &itr->second;
        Recipe recipe;
        if (!BuildRecipe(spellId, recipe))
            return nullptr;
        Recipe& stored = idx.recipes[spellId] = recipe;
        idx.recipesBySkill[stored.skill].push_back(spellId);
        if (stored.createItem)
            idx.producers[stored.createItem].push_back(spellId);
        return &stored;
    }

    // Expected result items per cast of a loot table entry (groups share their rest chance, references expand once).
    using LootRows = std::vector<std::array<double, 6>>; // item, reference, chance, group, min, max
    std::unordered_map<uint32, LootRows> LoadLoot(char const* table)
    {
        std::unordered_map<uint32, LootRows> rows;
        if (QueryResult result = WorldDatabase.Query("SELECT Entry, Item, Reference, Chance, GroupId, MinCount, MaxCount FROM {}", table))
        {
            do
            {
                Field* f = result->Fetch();
                rows[f[0].Get<uint32>()].push_back({ double(f[1].Get<uint32>()), double(f[2].Get<int32>()), double(f[3].Get<float>()), double(f[4].Get<uint8>()), double(f[5].Get<uint8>()), double(f[6].Get<uint8>()) });
            } while (result->NextRow());
        }
        return rows;
    }

    void Expected(LootRows const& rows, std::unordered_map<uint32, LootRows> const& references, double factor, uint32 depth, std::unordered_map<uint32, double>& out)
    {
        std::map<uint32, std::pair<double, uint32>> groupRest; // group -> (explicit chance sum, zero-chance rows)
        for (auto const& row : rows)
            if (row[3] > 0)
            {
                auto& rest = groupRest[static_cast<uint32>(row[3])];
                if (row[2] > 0)
                    rest.first += row[2];
                else
                    ++rest.second;
            }
        for (auto const& row : rows)
        {
            double chance = row[2];
            if (row[3] > 0 && chance <= 0)
            {
                auto const& rest = groupRest[static_cast<uint32>(row[3])];
                chance = rest.second ? std::max(0.0, 100.0 - rest.first) / rest.second : 0.0;
            }
            double const p = factor * std::min(100.0, chance) / 100.0;
            double const avg = (row[4] + std::max(row[4], row[5])) / 2.0;
            if (row[1] > 0)
            {
                if (depth >= 2)
                    continue;
                auto ref = references.find(static_cast<uint32>(row[1]));
                if (ref != references.end())
                    Expected(ref->second, references, p * std::max(1.0, avg), depth + 1, out);
            }
            else if (row[0] > 0)
                out[static_cast<uint32>(row[0])] += p * std::max(1.0, avg);
        }
    }

    void BuildIndex()
    {
        float const radiusSq = settings.hubRadius * settings.hubRadius;
        auto atHub = [&](uint32 map, float x, float y, float z)
        {
            float const dx = x - settings.hubX, dy = y - settings.hubY, dz = z - settings.hubZ;
            return map == settings.hubMap && dx * dx + dy * dy + dz * dz <= radiusSq;
        };

        // Hub creatures: tradeskill trainers and vendors.
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            if (!atHub(data.mapid, data.posX, data.posY, data.posZ))
                continue;
            CreatureTemplate const* creatureTemplate = sObjectMgr->GetCreatureTemplate(data.id);
            if (!creatureTemplate)
                continue;
            Spot const spot{ data.id, data.posX, data.posY, data.posZ };
            if (Trainer::Trainer* trainer = sObjectMgr->GetTrainer(data.id))
            {
                if (trainer->GetTrainerType() == Trainer::Type::Tradeskill && !idx.trainerSpots.count(data.id))
                {
                    idx.trainerSpots[data.id] = spot;
                    for (Trainer::Spell const& spell : trainer->GetSpells())
                    {
                        uint32 const learned = LearnedSpellOf(spell.SpellId);
                        TrainerOffer const offer{ data.id, spell.SpellId, learned, spell.MoneyCost, spell.ReqSkillRank, spell.ReqLevel, spell.ReqAbility };
                        if (spell.ReqSkillLine)
                            if (uint32 const maxSkill = RankMaxOf(learned, spell.ReqSkillLine))
                            {
                                idx.ranks[spell.ReqSkillLine].push_back({ offer, maxSkill });
                                continue;
                            }
                        // Rank spells of a profession the character does not have yet carry no ReqSkillLine.
                        bool rank = false;
                        for (Profession const& profession : PROFESSIONS)
                            if (uint32 const maxSkill = RankMaxOf(learned, profession.skill))
                            {
                                idx.ranks[profession.skill].push_back({ offer, maxSkill });
                                rank = true;
                            }
                        if (rank)
                            continue;
                        if (Recipe* recipe = RecipeFor(learned))
                            if (!recipe->trainer || recipe->trainer->cost > offer.cost)
                                recipe->trainer = offer;
                    }
                }
            }
            if ((creatureTemplate->npcflag & UNIT_NPC_FLAG_VENDOR) && !idx.vendorSpots.count(data.id))
            {
                if (VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(data.id))
                {
                    idx.vendorSpots[data.id] = spot;
                    for (uint32 i = 0; i < items->GetItemCount(); ++i)
                    {
                        VendorItem const* vendorItem = items->GetItem(i);
                        if (!vendorItem || vendorItem->maxcount || vendorItem->ExtendedCost)
                            continue;
                        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(vendorItem->item);
                        if (!proto)
                            continue;
                        VendorOffer const offer{ data.id, i, static_cast<uint32>(std::max<int32>(0, proto->BuyPrice)), std::max<uint32>(1, proto->BuyCount) };
                        auto known = idx.vendorItems.find(vendorItem->item);
                        if (known == idx.vendorItems.end() || double(known->second.price) / known->second.buyCount > double(offer.price) / offer.buyCount)
                            idx.vendorItems[vendorItem->item] = offer;
                    }
                }
            }
        }

        // Recipes no trainer teaches because the character gets them with the profession or at a skill value (SkillLineAbility AcquireMethod 1 or 2: Delicate Copper Wire, Rough Stone Statue, Smelt Copper, and the like). They have no trainer offer, so the planner uses them only when the bot knows them (LearnCost 0).
        for (uint32 i = 0; i < sSkillLineAbilityStore.GetNumRows(); ++i)
        {
            SkillLineAbilityEntry const* ability = sSkillLineAbilityStore.LookupEntry(i);
            if (!ability || (ability->AcquireMethod != SKILL_LINE_ABILITY_LEARNED_ON_SKILL_LEARN && ability->AcquireMethod != SKILL_LINE_ABILITY_LEARNED_ON_SKILL_VALUE))
                continue;
            SkillLineEntry const* line = sSkillLineStore.LookupEntry(ability->SkillLine);
            if (!line || (line->categoryId != SKILL_CATEGORY_PROFESSION && line->categoryId != SKILL_CATEGORY_SECONDARY))
                continue;
            RecipeFor(ability->Spell);
        }

        // Hub objects: guild vaults and spell focus objects (forge, anvil, and the rest).
        for (auto const& [spawnId, data] : sObjectMgr->GetAllGOData())
        {
            if (!atHub(data.mapid, data.posX, data.posY, data.posZ))
                continue;
            GameObjectTemplate const* goInfo = sObjectMgr->GetGameObjectTemplate(data.id);
            if (!goInfo)
                continue;
            Spot const spot{ data.id, data.posX, data.posY, data.posZ };
            if (goInfo->type == GAMEOBJECT_TYPE_GUILD_BANK)
                idx.vaults.push_back(spot);
            else if (goInfo->type == GAMEOBJECT_TYPE_SPELL_FOCUS && goInfo->spellFocus.focusId)
                idx.foci[goInfo->spellFocus.focusId].push_back(spot);
        }

        // Every recipe item: the recipe it teaches (a recipe class item's spell other than the learning spells 483 and 55884). Used only when no trainer recipe can raise the skill (Planner::Run, second pass).
        for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
        {
            if (proto.Class != ITEM_CLASS_RECIPE)
                continue;
            for (auto const& spell : proto.Spells)
                if (spell.SpellId > 0 && spell.SpellId != 483 && spell.SpellId != 55884)
                    if (Recipe* recipe = RecipeFor(static_cast<uint32>(spell.SpellId)))
                    {
                        recipe->books.push_back(entry);
                        idx.bookSpell[entry] = recipe->spell;
                    }
        }

        // Disenchanting, prospecting, and milling: expected results per cast.
        std::unordered_map<uint32, LootRows> const references = LoadLoot("reference_loot_template");
        std::unordered_map<uint32, LootRows> const disenchant = LoadLoot("disenchant_loot_template");
        std::unordered_map<uint32, LootRows> const prospecting = LoadLoot("prospecting_loot_template");
        std::unordered_map<uint32, LootRows> const milling = LoadLoot("milling_loot_template");
        for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
        {
            auto add = [&](LootRows const& rows, Yield yield)
            {
                std::unordered_map<uint32, double> out;
                Expected(rows, references, 1.0, 0, out);
                for (auto const& [result, expected] : out)
                    if (expected > 0.01)
                    {
                        yield.expected = expected;
                        idx.sources[result].emplace_back(entry, yield);
                    }
            };
            if (proto.DisenchantID)
                if (auto itr = disenchant.find(proto.DisenchantID); itr != disenchant.end())
                    add(itr->second, { SPELL_DISENCHANT, SKILL_ENCHANTING, 1, 0.0 });
            if (proto.Flags & ITEM_FLAG_IS_PROSPECTABLE)
                if (auto itr = prospecting.find(entry); itr != prospecting.end())
                    add(itr->second, { SPELL_PROSPECTING, SKILL_JEWELCRAFTING, 5, 0.0 });
            if (proto.Flags & ITEM_FLAG_IS_MILLABLE)
                if (auto itr = milling.find(entry); itr != milling.end())
                    add(itr->second, { SPELL_MILLING, SKILL_INSCRIPTION, 5, 0.0 });
        }

        uint32 recipeCount = 0;
        for (Profession const& profession : PROFESSIONS)
            if (auto itr = idx.recipesBySkill.find(profession.skill); itr != idx.recipesBySkill.end())
                recipeCount += itr->second.size();
        LOG_INFO("module", "TofuBotsAdjustments: profession training found {} trainer(s), {} vendor(s), {} guild vault(s), and {} kind(s) of crafting station at the hub; {} recipe(s) of the trainable professions.",
                 idx.trainerSpots.size(), idx.vendorSpots.size(), idx.vaults.size(), idx.foci.size(), recipeCount);
    }

    // ---------------------------------------------------------------- skill-up model

    struct SkillModel
    {
        uint32 step = 1;
        double orange = 1.0, yellow = 1.0, green = 0.5, grey = 0.0;
    };

    SkillModel Model()
    {
        SkillModel model;
        model.step = std::max<uint32>(1, sWorld->getIntConfig(CONFIG_SKILL_GAIN_CRAFTING));
        model.orange = sWorld->getIntConfig(CONFIG_SKILL_CHANCE_ORANGE) / 100.0;
        model.yellow = sWorld->getIntConfig(CONFIG_SKILL_CHANCE_YELLOW) / 100.0;
        model.green = sWorld->getIntConfig(CONFIG_SKILL_CHANCE_GREEN) / 100.0;
        model.grey = sWorld->getIntConfig(CONFIG_SKILL_CHANCE_GREY) / 100.0;
        return model;
    }

    // The four bands of core patch 0002 (SkillGainChance with green from the yellow-gray midpoint).
    double Chance(SkillModel const& model, Recipe const& recipe, uint32 skill)
    {
        uint32 const mid = (recipe.gray + recipe.yellow) / 2;
        if (skill >= recipe.gray)
            return model.grey;
        if (skill >= mid)
            return model.green;
        if (skill >= recipe.yellow)
            return model.yellow;
        return model.orange;
    }

    // ---------------------------------------------------------------- planning

    enum class StepKind : uint8
    {
        Rank,    // train a rank at a trainer
        Learn,   // train a recipe at a trainer
        Bonus,   // train a bonus recipe at a trainer
        UseBook, // learn a recipe from a recipe item (bags or guild bank)
        Process, // disenchant, prospect, or mill
        Craft,   // craft (or enchant) a recipe
    };

    struct Step
    {
        StepKind kind;
        uint32 spell = 0;      // recipe, rank, or processing spell
        uint32 item = 0;       // Process: source item; UseBook: recipe item
        uint32 times = 0;      // casts
        uint32 untilSkill = 0; // Craft: stop once the skill reaches this (0: intermediate, cast `times`)
        TrainerOffer offer{};  // Rank, Learn, Bonus
    };

    struct Plan
    {
        std::vector<Step> steps;
        std::map<uint32, uint32> withdraw; // item -> count from the guild bank tabs
        std::map<uint32, uint32> buy;      // item -> count from hub vendors
        uint64 gold = 0;                   // training and vendor cost
        uint32 endSkill = 0;
        uint32 crafts = 0;
        std::string stopReason;            // why the plan ends below the target (empty: it reaches it)
        bool outOfMaterials = false;       // it ends because no recipe can be made from the bags, tabs, and hub vendors (the loop asks for materials and waits)
    };

    struct Inventory
    {
        std::unordered_map<uint32, uint32> bags;
        std::unordered_map<uint32, uint32> bank;
    };

    struct Planner
    {
        Player* bot;
        Profession const& profession;
        SkillModel model;
        Inventory inv;
        std::unordered_set<uint32> known;
        std::unordered_set<uint32> toolCategories; // totem categories the bot already has
        std::set<uint32> skipBooks;                // recipe items that failed to teach this job
        uint32 skill;
        uint32 maxSkill;
        Plan plan;

        Planner(Player* b, Profession const& p, Inventory const& i) : bot(b), profession(p), model(Model()), inv(i)
        {
            // Pure values: the core's skill-up chance (Player::UpdateCraftSkill) and rank caps use the skill without racial or item bonuses.
            skill = bot->HasSkill(p.skill) ? bot->GetPureSkillValue(p.skill) : 0;
            maxSkill = bot->HasSkill(p.skill) ? bot->GetPureMaxSkillValue(p.skill) : 0;
        }

        bool Knows(uint32 spell) const { return known.count(spell) || bot->HasSpell(spell); }

        uint32 Take(std::unordered_map<uint32, uint32>& from, uint32 item, uint32 count)
        {
            auto itr = from.find(item);
            if (itr == from.end())
                return 0;
            uint32 const taken = std::min(itr->second, count);
            itr->second -= taken;
            return taken;
        }

        bool HasTotem(uint32 item) const
        {
            auto in = [&](std::unordered_map<uint32, uint32> const& from) { auto itr = from.find(item); return itr != from.end() && itr->second > 0; };
            return bot->HasItemCount(item, 1, false) || in(inv.bags);
        }

        bool HasCategory(uint32 category) const
        {
            if (toolCategories.count(category) || bot->HasItemTotemCategory(category))
                return true;
            for (auto const& [item, count] : inv.bags)
                if (count)
                    if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item); proto && proto->TotemCategory == category)
                        return true;
            return false;
        }

        // A tool the recipe needs: in hand, else from the bank, else bought, else crafted (enchanting rods). Gold cost, INF when it cannot be had.
        double ResolveTool(uint32 item, uint32 category, uint32 depth, std::vector<Step>& steps, std::map<uint32, uint32>& withdraw, std::map<uint32, uint32>& buy)
        {
            if (item ? HasTotem(item) : HasCategory(category))
                return 0.0;
            // Find a candidate item: the item itself, or any item of the category in the bank or at a vendor.
            std::vector<uint32> candidates;
            if (item)
                candidates.push_back(item);
            else
            {
                for (auto const& [bankItem, count] : inv.bank)
                    if (count)
                        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(bankItem); proto && proto->TotemCategory == category)
                            candidates.push_back(bankItem);
                for (auto const& [vendorItem, offer] : idx.vendorItems)
                    if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(vendorItem); proto && proto->TotemCategory == category)
                        candidates.push_back(vendorItem);
                for (auto const& [made, recipes] : idx.producers)
                    if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(made); proto && proto->TotemCategory == category)
                        candidates.push_back(made);
            }
            for (uint32 candidate : candidates)
            {
                std::vector<Step> trialSteps = steps;
                auto trialWithdraw = withdraw;
                auto trialBuy = buy;
                Inventory const saved = inv;
                double const cost = Resolve(candidate, 1, depth, trialSteps, trialWithdraw, trialBuy);
                if (cost < INF)
                {
                    steps = trialSteps;
                    withdraw = trialWithdraw;
                    buy = trialBuy;
                    inv.bags[candidate] += 1; // it stays in the bags (a tool is not used up)
                    if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(candidate))
                        if (proto->TotemCategory)
                            toolCategories.insert(proto->TotemCategory);
                    return cost;
                }
                inv = saved;
            }
            return INF;
        }

        // Gets `count` of `item` into the bags: bags, then the bank tabs (free), then a hub vendor, then an intermediate craft, then processing items from the bank tabs. Records the steps; returns the gold cost, INF when it cannot be had.
        double Resolve(uint32 item, uint32 count, uint32 depth, std::vector<Step>& steps, std::map<uint32, uint32>& withdraw, std::map<uint32, uint32>& buy)
        {
            uint32 left = count - Take(inv.bags, item, count);
            if (!left)
                return 0.0;
            if (uint32 const fromBank = Take(inv.bank, item, left))
            {
                withdraw[item] += fromBank;
                left -= fromBank;
            }
            if (!left)
                return 0.0;

            double best = INF;
            std::function<void()> apply;

            if (auto offer = idx.vendorItems.find(item); offer != idx.vendorItems.end())
            {
                uint32 const bundles = (left + offer->second.buyCount - 1) / offer->second.buyCount;
                best = double(bundles) * offer->second.price;
                uint32 const bought = bundles * offer->second.buyCount;
                apply = [&, bought, item, left]()
                {
                    buy[item] += bought;
                    inv.bags[item] += bought - left; // the extra of the last bundle stays in the bags
                };
            }

            if (depth < MAX_RESOLVE_DEPTH)
            {
                if (auto producers = idx.producers.find(item); producers != idx.producers.end())
                {
                    for (uint32 spell : producers->second)
                    {
                        Recipe const* recipe = &idx.recipes.at(spell);
                        if (!Usable(*recipe, true))
                            continue;
                        uint32 const casts = (left + recipe->createCount - 1) / recipe->createCount;
                        Inventory const saved = inv;
                        std::unordered_set<uint32> const savedKnown = known;
                        std::unordered_set<uint32> const savedTools = toolCategories;
                        std::vector<Step> trialSteps = steps;
                        auto trialWithdraw = withdraw;
                        auto trialBuy = buy;
                        double cost = LearnCost(*recipe, trialSteps);
                        for (auto const& [reagent, perCast] : recipe->reagents)
                            if (cost < INF)
                                cost += Resolve(reagent, perCast * casts, depth + 1, trialSteps, trialWithdraw, trialBuy);
                        if (cost < INF)
                            cost += Tools(*recipe, depth + 1, trialSteps, trialWithdraw, trialBuy);
                        Inventory const after = inv;
                        std::unordered_set<uint32> const afterKnown = known;
                        std::unordered_set<uint32> const afterTools = toolCategories;
                        inv = saved;
                        known = savedKnown;
                        toolCategories = savedTools;
                        if (cost < best)
                        {
                            best = cost;
                            apply = [&, trialSteps, trialWithdraw, trialBuy, after, afterKnown, afterTools, casts, spell, recipe, left, item]() mutable
                            {
                                steps = trialSteps;
                                withdraw = trialWithdraw;
                                buy = trialBuy;
                                inv = after;
                                known = afterKnown;
                                toolCategories = afterTools;
                                Step craft{ StepKind::Craft, spell, 0, casts, 0, {} };
                                steps.push_back(craft);
                                inv.bags[item] += casts * recipe->createCount - left;
                            };
                        }
                    }
                }

                // Processing items from the bank tabs: free, so it wins over any gold cost.
                if (auto sources = idx.sources.find(item); sources != idx.sources.end())
                {
                    for (auto const& [source, yield] : sources->second)
                    {
                        if (!bot->HasSkill(yield.skill) || !bot->HasSpell(yield.spell))
                            continue;
                        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(source);
                        if (!proto)
                            continue;
                        if (yield.spell == SPELL_DISENCHANT && bot->GetSkillValue(SKILL_ENCHANTING) < proto->RequiredDisenchantSkill)
                            continue;
                        if (yield.spell != SPELL_DISENCHANT && proto->RequiredSkillRank > bot->GetSkillValue(yield.skill))
                            continue;
                        auto inBank = inv.bank.find(source);
                        if (inBank == inv.bank.end())
                            continue;
                        uint32 const castsNeeded = static_cast<uint32>(std::ceil(left / yield.expected));
                        uint32 const sourcesNeeded = castsNeeded * yield.perCast;
                        if (inBank->second < sourcesNeeded)
                            continue;
                        best = 0.0;
                        Yield const y = yield;
                        uint32 const src = source;
                        apply = [&, y, src, castsNeeded, sourcesNeeded, item, left]()
                        {
                            inv.bank[src] -= sourcesNeeded;
                            withdraw[src] += sourcesNeeded;
                            Step process{ StepKind::Process, y.spell, src, castsNeeded, 0, {} };
                            steps.push_back(process);
                            uint32 const expected = static_cast<uint32>(std::floor(castsNeeded * y.expected));
                            if (expected > left)
                                inv.bags[item] += expected - left;
                        };
                        break;
                    }
                }
            }

            if (best == INF || !apply)
                return INF;
            apply();
            return best;
        }

        double Tools(Recipe const& recipe, uint32 depth, std::vector<Step>& steps, std::map<uint32, uint32>& withdraw, std::map<uint32, uint32>& buy)
        {
            double cost = 0.0;
            for (uint32 totem : recipe.totems)
                if (cost < INF)
                    cost += ResolveTool(totem, 0, depth, steps, withdraw, buy);
            for (uint32 category : recipe.totemCategories)
                if (cost < INF)
                    cost += ResolveTool(0, category, depth, steps, withdraw, buy);
            return cost;
        }

        // A recipe item of this recipe the bot can use now (its skill and level requirements), bags first, then the tabs; 0 for none.
        uint32 BookFor(Recipe const& recipe, bool& fromBank) const
        {
            for (int pass = 0; pass < 2; ++pass)
                for (uint32 book : recipe.books)
                {
                    if (skipBooks.count(book))
                        continue;
                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(book);
                    if (!proto || (proto->RequiredSkill && proto->RequiredSkill != profession.skill) || proto->RequiredSkillRank > skill || proto->RequiredLevel > bot->GetLevel())
                        continue;
                    if (proto->RequiredSpell && !bot->HasSpell(proto->RequiredSpell))
                        continue; // a specialization recipe
                    std::unordered_map<uint32, uint32> const& from = pass ? inv.bank : inv.bags;
                    auto itr = from.find(book);
                    if (itr != from.end() && itr->second)
                    {
                        fromBank = pass == 1;
                        return book;
                    }
                }
            return 0;
        }

        // Gold to learn the recipe now (0 when known), INF when it cannot be learned at this skill and level. With books (the second pass): a recipe no hub trainer teaches now may come from a recipe item in the bags or tabs, added to withdraw when it is in the tabs.
        double LearnCost(Recipe const& recipe, std::vector<Step>& steps, std::map<uint32, uint32>* books = nullptr)
        {
            if (Knows(recipe.spell))
                return 0.0;
            if (recipe.trainer && recipe.trainer->reqSkill <= skill && recipe.trainer->reqLevel <= bot->GetLevel())
            {
                bool abilities = true;
                for (uint32 ability : recipe.trainer->reqAbility)
                    if (ability && !Knows(ability))
                        abilities = false;
                if (abilities)
                {
                    known.insert(recipe.spell);
                    steps.push_back({ StepKind::Learn, recipe.spell, 0, 1, 0, *recipe.trainer });
                    return recipe.trainer->cost;
                }
            }
            if (books && recipe.skill == profession.skill)
            {
                bool fromBank = false;
                if (uint32 const book = BookFor(recipe, fromBank))
                {
                    Take(fromBank ? inv.bank : inv.bags, book, 1);
                    if (fromBank)
                        (*books)[book] += 1;
                    known.insert(recipe.spell);
                    steps.push_back({ StepKind::UseBook, recipe.spell, book, 1, 0, {} });
                    return 0.0;
                }
            }
            return INF;
        }

        // Could this recipe be cast at the hub now (skill, station, enchant target)?
        bool Usable(Recipe const& recipe, bool intermediate, bool viaBook = false) const
        {
            if (recipe.skill != profession.skill && !bot->HasSpell(recipe.spell))
                return false; // other professions only for recipes it already knows (smelting)
            uint32 const ownSkill = recipe.skill == profession.skill ? skill : bot->GetSkillValue(recipe.skill);
            uint32 const needed = std::max(recipe.minSkill, !viaBook && recipe.trainer && !Knows(recipe.spell) ? recipe.trainer->reqSkill : 0u);
            if (ownSkill < needed)
                return false;
            if (!intermediate && ownSkill >= recipe.gray)
                return false;
            if (recipe.focus && !idx.foci.count(recipe.focus))
                return false;
            if (recipe.enchant && !EnchantTarget(bot, recipe.spell))
                return false;
            return true;
        }

        static Item* EnchantTarget(Player* bot, uint32 spellId)
        {
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info)
                return nullptr;
            for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
                if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                    if (item->IsFitToSpellRequirements(info))
                        return item;
            return nullptr;
        }

        RankOffer const* NextRank() const
        {
            auto itr = idx.ranks.find(profession.skill);
            if (itr == idx.ranks.end())
                return nullptr;
            RankOffer const* best = nullptr;
            for (RankOffer const& rank : itr->second)
                if (rank.maxSkill > maxSkill && (!best || rank.maxSkill < best->maxSkill))
                    best = &rank;
            return best;
        }

        uint32 Have(uint32 item) const
        {
            auto bagItr = inv.bags.find(item);
            auto bankItr = inv.bank.find(item);
            return (bagItr == inv.bags.end() ? 0 : bagItr->second) + (bankItr == inv.bank.end() ? 0 : bankItr->second);
        }

        // An item of a tool category, for naming a missing tool: the lowest-level one (the core accepts any item of the category).
        static uint32 ItemOfCategory(uint32 category)
        {
            uint32 best = 0;
            uint32 bestLevel = 0;
            for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
                if (proto.TotemCategory == category && (!best || proto.ItemLevel < bestLevel))
                {
                    best = entry;
                    bestLevel = proto.ItemLevel;
                }
            return best;
        }

        // When no recipe can be made (Run set outOfMaterials): what to bring for the next stretch. Among the recipes the bot can learn or knows at the hub, castable here and not gray, the one that needs the fewest missing items per skill point from the current skill until it turns gray (or the rank cap or the target); reagents a hub vendor sells are bought, not asked for. Returns "" when no recipe fits. Call on a fresh Planner (Run changes the state).
        std::string ShoppingList()
        {
            struct Need
            {
                uint32 item = 0;
                uint32 count = 0;
                uint32 altItem = 0;  // a known one-reagent recipe makes it (smelting)
                uint32 altCount = 0;
            };
            struct Pick
            {
                double perPoint = INF;
                uint32 yellow = 0;
                uint32 spell = 0;
                uint32 reach = 0;
                std::vector<Need> needs;
            };
            Pick best;
            uint32 const cap = std::min(maxSkill, profession.target);
            auto skillRecipes = idx.recipesBySkill.find(profession.skill);
            if (skillRecipes == idx.recipesBySkill.end() || skill >= cap)
                return "";
            // Trainer recipes (and known ones) first; recipe items from the bags and tabs only when no trainer or known recipe fits at all (as Run).
            bool trainerPossible = false;
            for (bool const books : { false, true })
            {
                if (best.spell || (books && trainerPossible))
                    break;
                for (uint32 spell : skillRecipes->second)
                {
                    Recipe const& recipe = idx.recipes.at(spell);
                    if (!Usable(recipe, false, books))
                        continue;
                    std::vector<Step> scratch;
                    std::map<uint32, uint32> bookScratch;
                    std::unordered_set<uint32> const savedKnown = known;
                    Inventory const savedInv = inv;
                    double const learn = LearnCost(recipe, scratch, books ? &bookScratch : nullptr);
                    known = savedKnown;
                    inv = savedInv;
                    if (learn == INF)
                        continue;
                    if (!books)
                        trainerPossible = true;
                    uint32 const stop = std::min(recipe.gray, cap);
                    uint32 casts = 0;
                    uint32 reach = skill;
                    while (reach < stop)
                    {
                        double const chance = Chance(model, recipe, reach);
                        if (chance <= 0.0)
                            break;
                        casts += static_cast<uint32>(std::ceil(1.0 / chance));
                        reach = std::min(stop, reach + model.step);
                    }
                    if (!casts || reach <= skill)
                        continue;
                    // Missing reagents: what the bags and tabs hold counts once (a local copy), vendor items are bought, and an intermediate the bot makes itself in this profession (a recipe it knows, or can learn now at the hub, with one reagent: Delicate Copper Wire from Copper Bar) is asked for as that reagent, two levels deep. A reagent made by a known recipe of another profession (smelting) gets the "(or <n> <source>)" alternative.
                    std::vector<Need> needs;
                    uint32 missing = 0;
                    std::unordered_map<uint32, uint32> stock;
                    std::function<void(uint32, uint32, uint32)> addNeed = [&](uint32 item, uint32 wanted, uint32 depth)
                    {
                        if (idx.vendorItems.count(item))
                            return;
                        auto stockItr = stock.find(item);
                        if (stockItr == stock.end())
                            stockItr = stock.emplace(item, Have(item)).first;
                        uint32 const used = std::min(stockItr->second, wanted);
                        stockItr->second -= used;
                        uint32 const left = wanted - used;
                        if (!left)
                            return;
                        Recipe const* own = nullptr;
                        Recipe const* other = nullptr;
                        if (auto producers = idx.producers.find(item); producers != idx.producers.end())
                            for (uint32 producer : producers->second)
                            {
                                Recipe const& made = idx.recipes.at(producer);
                                if (made.reagents.size() != 1 || !made.createCount)
                                    continue;
                                if (made.skill == profession.skill && depth < MAX_RESOLVE_DEPTH && skill >= made.minSkill)
                                {
                                    std::vector<Step> learnScratch;
                                    std::unordered_set<uint32> const keepKnown = known;
                                    bool const canMake = LearnCost(made, learnScratch) < INF;
                                    known = keepKnown;
                                    if (canMake && !own)
                                        own = &made;
                                }
                                else if (made.skill != profession.skill && bot->HasSpell(producer) && !other)
                                    other = &made;
                            }
                        if (own)
                        {
                            uint32 const casts = (left + own->createCount - 1) / own->createCount;
                            addNeed(own->reagents[0].first, casts * own->reagents[0].second, depth + 1);
                            return;
                        }
                        auto entry = std::find_if(needs.begin(), needs.end(), [item](Need const& n) { return n.item == item; });
                        if (entry == needs.end())
                            entry = needs.insert(needs.end(), Need{ item, 0, 0, 0 });
                        entry->count += left;
                        if (other)
                        {
                            entry->altItem = other->reagents[0].first;
                            entry->altCount = (entry->count + other->createCount - 1) / other->createCount * other->reagents[0].second;
                        }
                        missing += left;
                    };
                    for (auto const& [reagent, perCast] : recipe.reagents)
                        addNeed(reagent, perCast * casts, 0);
                    for (uint32 totem : recipe.totems)
                        if (!HasTotem(totem) && !Have(totem) && !idx.vendorItems.count(totem))
                        {
                            needs.push_back({ totem, 1, 0, 0 });
                            ++missing;
                        }
                    for (uint32 category : recipe.totemCategories)
                    {
                        if (HasCategory(category))
                            continue;
                        bool atHand = false;
                        for (auto const& [item, offer] : idx.vendorItems)
                            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item); proto && proto->TotemCategory == category)
                                atHand = true;
                        for (auto const& [item, count] : inv.bank)
                            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item); count && proto && proto->TotemCategory == category)
                                atHand = true;
                        if (atHand)
                            continue;
                        if (uint32 const tool = ItemOfCategory(category))
                        {
                            needs.push_back({ tool, 1, 0, 0 });
                            ++missing;
                        }
                    }
                    if (needs.empty())
                        continue; // nothing is missing for it (another check, such as gold, keeps it out)
                    double const perPoint = double(missing) / double(reach - skill);
                    if (perPoint < best.perPoint - 1e-9 || (std::abs(perPoint - best.perPoint) <= 1e-9 && recipe.yellow < best.yellow))
                    {
                        best.perPoint = perPoint;
                        best.yellow = recipe.yellow;
                        best.spell = spell;
                        best.reach = reach;
                        best.needs = needs;
                    }
                }
            }
            if (!best.spell)
                return "";
            std::string list;
            for (size_t i = 0; i < best.needs.size(); ++i)
            {
                Need const& need = best.needs[i];
                if (i)
                    list += i + 1 == best.needs.size() ? (best.needs.size() > 2 ? ", and " : " and ") : ", ";
                std::string const name = ChatHelper::FormatItem(sObjectMgr->GetItemTemplate(need.item));
                list += std::to_string(need.count) + " " + name;
                if (need.altItem)
                    list += " (or " + std::to_string(need.altCount) + " " + ChatHelper::FormatItem(sObjectMgr->GetItemTemplate(need.altItem)) + ")";
            }
            SpellInfo const* info = sSpellMgr->GetSpellInfo(best.spell);
            return "I need " + list + " to go on with " + SkillName(profession.skill) + " from " + std::to_string(skill) + " to " + std::to_string(best.reach) + (info ? " (" + ChatHelper::FormatSpell(info) + ")" : "") + ".";
        }

        // When nothing can raise the skill (no trainer recipe, no usable recipe item, no materials list): which recipe item to bring. Names the recipe item in the bags or tabs that its skill requirement blocks (the lowest requirement), and up to two recipe items of this profession the bot could learn now and use at the hub (latest gray first). Returns "" when no recipe item could help. Call on a fresh Planner.
        std::string RecipeHint() const
        {
            uint32 blocked = 0;
            uint32 blockedRank = 0;
            auto scan = [&](std::unordered_map<uint32, uint32> const& from)
            {
                for (auto const& [item, count] : from)
                {
                    auto book = idx.bookSpell.find(item);
                    if (!count || book == idx.bookSpell.end())
                        continue;
                    Recipe const& recipe = idx.recipes.at(book->second);
                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
                    if (!proto || recipe.skill != profession.skill || Knows(recipe.spell) || proto->RequiredSkillRank <= skill)
                        continue;
                    if (!blocked || proto->RequiredSkillRank < blockedRank)
                    {
                        blocked = item;
                        blockedRank = proto->RequiredSkillRank;
                    }
                }
            };
            scan(inv.bags);
            scan(inv.bank);

            std::vector<std::pair<uint32, uint32>> examples; // (gray, recipe item)
            std::unordered_set<uint32> spells;
            for (auto const& [item, spell] : idx.bookSpell)
            {
                Recipe const& recipe = idx.recipes.at(spell);
                if (recipe.skill != profession.skill || Knows(recipe.spell) || skill >= recipe.gray || !Usable(recipe, false, true))
                    continue;
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
                if (!proto || (proto->RequiredSkill && proto->RequiredSkill != profession.skill) || proto->RequiredSkillRank > skill || proto->RequiredLevel > bot->GetLevel())
                    continue;
                if (proto->RequiredSpell && !bot->HasSpell(proto->RequiredSpell))
                    continue;
                examples.emplace_back(recipe.gray, item);
            }
            std::sort(examples.begin(), examples.end(), [](auto const& a, auto const& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
            std::string names;
            uint32 shown = 0;
            for (auto const& [gray, item] : examples)
            {
                if (shown == 2 || !spells.insert(idx.bookSpell.at(item)).second)
                    continue;
                names += (shown ? " or " : "") + ChatHelper::FormatItem(sObjectMgr->GetItemTemplate(item));
                ++shown;
            }
            if (!shown)
                return "";
            std::string const name = SkillName(profession.skill);
            std::string const at = std::to_string(skill);
            if (blocked)
                return ChatHelper::FormatItem(sObjectMgr->GetItemTemplate(blocked)) + " needs " + name + " " + std::to_string(blockedRank) + " and I am at " + at + ", and no trainer recipe raises " + name + " past " + at + ". I need a recipe for " + at + " to " + std::to_string(blockedRank) + ", for example " + names + ".";
            return "No trainer recipe raises " + name + " past " + at + ". I need a " + name + " recipe I can learn at " + at + ", for example " + names + ".";
        }

        void Run()
        {
            uint32 const target = profession.target;
            uint32 guard = 0;
            while (skill < target && ++guard < MAX_PLAN_STEPS)
            {
                if (skill >= maxSkill)
                {
                    RankOffer const* rank = NextRank();
                    if (!rank)
                    {
                        plan.stopReason = "no trainer at the hub teaches the next " + SkillName(profession.skill) + " rank";
                        break;
                    }
                    if (rank->offer.reqLevel > bot->GetLevel())
                    {
                        plan.stopReason = "I need level " + std::to_string(rank->offer.reqLevel) + " to train the next " + SkillName(profession.skill) + " rank";
                        break;
                    }
                    if (rank->offer.reqSkill > skill)
                    {
                        plan.stopReason = "the next rank needs " + std::to_string(rank->offer.reqSkill) + " skill";
                        break;
                    }
                    plan.steps.push_back({ StepKind::Rank, rank->offer.learned, 0, 1, 0, rank->offer });
                    plan.gold += rank->offer.cost;
                    maxSkill = rank->maxSkill;
                    if (!skill)
                        skill = 1;
                    continue;
                }

                // The cheapest recipe per expected skill point; ties to fewer casts, then to the most plentiful scarcest reagent in the bags and tabs.
                struct Choice
                {
                    double perPoint = INF;
                    double gold = 0.0;
                    uint32 free = 0;
                    double abundance = 0.0;
                    uint32 spell = 0;
                    uint32 gray = 0;
                    uint32 casts = 0;
                    uint32 gain = 0;
                    std::vector<Step> steps;
                    std::map<uint32, uint32> withdraw, buy;
                    Inventory after;
                };
                Choice best;
                auto skillRecipes = idx.recipesBySkill.find(profession.skill);
                if (skillRecipes != idx.recipesBySkill.end())
                {
                    // Trainer recipes (and known ones) first; recipe items from the bags and tabs only when no trainer or known recipe could raise the skill at all, materials aside (Chris, 2026-12-18).
                    bool trainerPossible = false;
                    for (bool const books : { false, true })
                    {
                        if (best.spell || (books && trainerPossible))
                            break;
                        for (uint32 spell : skillRecipes->second)
                        {
                            Recipe const& recipe = idx.recipes.at(spell);
                            if (!Usable(recipe, false, books))
                                continue;
                            double const chance = Chance(model, recipe, skill);
                            if (chance <= 0.0)
                                continue;
                            uint32 const gain = std::min(model.step, maxSkill - skill);
                            uint32 const casts = static_cast<uint32>(std::ceil(1.0 / chance));
                            // Abundance: how many times over the bags and tabs hold this recipe's reagents (the scarcest one counts).
                            double abundance = recipe.reagents.empty() ? 0.0 : INF;
                            for (auto const& [reagent, perCast] : recipe.reagents)
                            {
                                auto bagItr = inv.bags.find(reagent);
                                auto bankItr = inv.bank.find(reagent);
                                uint32 const have = (bagItr == inv.bags.end() ? 0 : bagItr->second) + (bankItr == inv.bank.end() ? 0 : bankItr->second);
                                abundance = std::min(abundance, double(have) / double(perCast * casts));
                            }
                            Inventory const saved = inv;
                            std::unordered_set<uint32> const savedKnown = known;
                            std::unordered_set<uint32> const savedTools = toolCategories;
                            std::vector<Step> steps;
                            std::map<uint32, uint32> withdraw, buy;
                            double gold = LearnCost(recipe, steps, books ? &withdraw : nullptr);
                            if (!books && gold < INF)
                                trainerPossible = true;
                            uint32 free = 0;
                            for (auto const& [reagent, perCast] : recipe.reagents)
                            {
                                if (gold == INF)
                                    break;
                                uint32 const before = withdraw[reagent];
                                auto bagItr = inv.bags.find(reagent);
                                uint32 const inBags = bagItr == inv.bags.end() ? 0 : bagItr->second;
                                gold += Resolve(reagent, perCast * casts, 0, steps, withdraw, buy);
                                free += std::min(inBags, perCast * casts) + (withdraw[reagent] - before);
                            }
                            if (gold < INF)
                                gold += Tools(recipe, 0, steps, withdraw, buy);
                            Inventory const after = inv;
                            inv = saved;
                            known = savedKnown;
                            toolCategories = savedTools;
                            if (gold == INF)
                                continue;
                            double const perPoint = gold / gain;
                            // Cheapest per point; then fewer casts; then the reagents the bags and tabs hold most of. Recipe items (second pass): the recipe that stays useful longest (latest gray) first, then the same order.
                            bool better = false;
                            if (books && recipe.gray != best.gray)
                                better = !best.spell || recipe.gray > best.gray;
                            else
                            {
                                better = perPoint < best.perPoint - 1e-9;
                                if (!better && std::abs(perPoint - best.perPoint) <= 1e-9)
                                    better = casts < best.casts || (casts == best.casts && abundance > best.abundance);
                            }
                            if (better)
                            {
                                best.perPoint = perPoint;
                                best.gold = gold;
                                best.free = free;
                                best.abundance = abundance;
                                best.spell = spell;
                                best.gray = recipe.gray;
                                best.casts = casts;
                                best.gain = gain;
                                best.steps = steps;
                                best.withdraw = withdraw;
                                best.buy = buy;
                                best.after = after;
                            }
                        }
                    }
                }
                if (!best.spell)
                {
                    plan.stopReason = "no recipe I can get at the hub raises " + SkillName(profession.skill) + " past " + std::to_string(skill);
                    plan.outOfMaterials = true;
                    break;
                }

                // Commit the choice.
                inv = best.after;
                for (Step const& step : best.steps)
                {
                    if (step.kind == StepKind::Learn || step.kind == StepKind::UseBook)
                        known.insert(step.spell);
                    plan.steps.push_back(step);
                }
                for (auto const& [item, count] : best.withdraw)
                    plan.withdraw[item] += count;
                for (auto const& [item, count] : best.buy)
                {
                    plan.buy[item] += count;
                    auto offer = idx.vendorItems.find(item);
                    if (offer != idx.vendorItems.end())
                        plan.gold += uint64(count / offer->second.buyCount) * offer->second.price;
                }
                for (Step const& step : best.steps)
                    if (step.kind == StepKind::Learn)
                        plan.gold += step.offer.cost;
                uint32 const until = std::min(skill + best.gain, maxSkill);
                if (!plan.steps.empty() && plan.steps.back().kind == StepKind::Craft && plan.steps.back().spell == best.spell && plan.steps.back().untilSkill)
                {
                    plan.steps.back().times += best.casts;
                    plan.steps.back().untilSkill = until;
                }
                else
                    plan.steps.push_back({ StepKind::Craft, best.spell, 0, best.casts, until, {} });
                plan.crafts += best.casts;
                skill = until;
            }

            plan.endSkill = skill;
            if (skill >= target)
            {
                // Bonus recipes at or below the target.
                for (uint32 bonusSpell : profession.bonus)
                {
                    uint32 const learned = LearnedSpellOf(bonusSpell);
                    if (Knows(learned) || Knows(bonusSpell))
                        continue;
                    for (auto const& [entry, spot] : idx.trainerSpots)
                    {
                        Trainer::Trainer* trainer = sObjectMgr->GetTrainer(entry);
                        Trainer::Spell const* spell = trainer ? trainer->GetSpell(bonusSpell) : nullptr;
                        if (!spell || spell->ReqSkillRank > target || spell->ReqLevel > bot->GetLevel())
                            continue;
                        TrainerOffer const offer{ entry, spell->SpellId, learned, spell->MoneyCost, spell->ReqSkillRank, spell->ReqLevel, spell->ReqAbility };
                        plan.steps.push_back({ StepKind::Bonus, learned, 0, 1, 0, offer });
                        plan.gold += offer.cost;
                        known.insert(learned);
                        break;
                    }
                }
            }
        }
    };

    // ---------------------------------------------------------------- guild bank (world thread)

    struct BankSlot
    {
        uint8 tab;
        uint8 slot;
        uint32 item;
        uint32 count;
    };

    enum class BankOp : uint8
    {
        Snapshot,
        Withdraw,
        Deposit,
    };

    struct BankRequest
    {
        BankOp op;
        std::map<uint32, uint32> items; // Withdraw: item -> count; Deposit: item -> count
        uint32 gold = 0;                // Withdraw: copper to take; Deposit: copper to put back
    };

    struct BankResult
    {
        bool done = false;
        bool ok = false;
        std::string error;
        std::unordered_map<uint32, uint32> bank; // Snapshot: item -> count in the tabs
        uint64 bankGold = 0;
        std::map<uint32, uint32> moved;          // Withdraw, Deposit: item -> count moved
        uint32 goldMoved = 0;
    };

    std::mutex bankLock;
    std::unordered_map<ObjectGuid, BankRequest> bankQueue;
    std::unordered_map<ObjectGuid, BankResult> bankResults;

    void QueueBank(ObjectGuid guid, BankRequest const& request)
    {
        std::lock_guard<std::mutex> guard(bankLock);
        bankResults.erase(guid);
        bankQueue[guid] = request;
    }

    std::optional<BankResult> TakeBankResult(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(bankLock);
        auto itr = bankResults.find(guid);
        if (itr == bankResults.end())
            return std::nullopt;
        BankResult result = itr->second;
        bankResults.erase(itr);
        return result;
    }

    std::vector<BankSlot> ReadTabs(uint32 guildId)
    {
        std::vector<BankSlot> slots;
        std::string tabList;
        for (uint8 tab : settings.tabs)
            tabList += (tabList.empty() ? "" : ",") + std::to_string(tab);
        if (QueryResult result = CharacterDatabase.Query("SELECT gbi.TabId, gbi.SlotId, ii.itemEntry, ii.count FROM guild_bank_item gbi JOIN item_instance ii ON ii.guid = gbi.item_guid WHERE gbi.guildid = {} AND gbi.TabId IN ({})", guildId, tabList))
        {
            do
            {
                Field* f = result->Fetch();
                slots.push_back({ f[0].Get<uint8>(), f[1].Get<uint8>(), f[2].Get<uint32>(), f[3].Get<uint32>() });
            } while (result->NextRow());
        }
        return slots;
    }

    std::vector<Item*> BagItems(Player* bot)
    {
        std::vector<Item*> items;
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                items.push_back(item);
        for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            if (Bag* container = bot->GetBagByPos(bag))
                for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                    if (Item* item = container->GetItemByPos(static_cast<uint8>(slot)))
                        items.push_back(item);
        return items;
    }

    BankResult RunBank(Player* bot, BankRequest const& request)
    {
        BankResult result;
        result.done = true;
        Guild* guild = bot->GetGuildId() ? sGuildMgr->GetGuildById(bot->GetGuildId()) : nullptr;
        if (!guild)
        {
            result.error = "I am not in a guild";
            return result;
        }

        if (request.op == BankOp::Snapshot)
        {
            for (BankSlot const& slot : ReadTabs(guild->GetId()))
                result.bank[slot.item] += slot.count;
            result.bankGold = guild->GetTotalBankMoney();
            result.ok = true;
            return result;
        }

        if (request.op == BankOp::Withdraw)
        {
            std::vector<BankSlot> const slots = ReadTabs(guild->GetId());
            for (auto const& [item, wanted] : request.items)
            {
                uint32 left = wanted;
                for (BankSlot const& slot : slots)
                {
                    if (!left)
                        break;
                    if (slot.item != item)
                        continue;
                    uint32 const before = bot->GetItemCount(item, false);
                    uint32 const take = std::min(left, slot.count);
                    guild->SwapItemsWithInventory(bot, true, slot.tab, slot.slot, NULL_BAG, NULL_SLOT, take < slot.count ? take : 0);
                    uint32 const after = bot->GetItemCount(item, false);
                    uint32 const got = after > before ? after - before : 0;
                    result.moved[item] += got;
                    left -= std::min(left, got);
                }
            }
            if (request.gold)
            {
                if (guild->HandleMemberWithdrawMoney(bot->GetSession(), request.gold))
                    result.goldMoved = request.gold;
                else
                    result.error = "the guild bank refused " + ChatHelper::formatMoney(request.gold) + " (it has less, or my rank's daily gold limit is too low)";
            }
            result.ok = true;
            for (auto const& [item, wanted] : request.items)
                if (result.moved[item] < wanted)
                {
                    result.ok = false;
                    if (result.error.empty())
                        result.error = "the guild bank gave me only part of what I planned (my rank's withdraw rights or daily item limit, or someone took it first)";
                }
            if (request.gold && !result.goldMoved)
                result.ok = false;
            return result;
        }

        // Deposit: each item kind up to its count, into the tabs in order.
        for (auto const& [item, wanted] : request.items)
        {
            uint32 left = wanted;
            for (Item* bagItem : BagItems(bot))
            {
                if (!left)
                    break;
                if (bagItem->GetEntry() != item)
                    continue;
                ObjectGuid const itemGuid = bagItem->GetGUID();
                uint32 const count = bagItem->GetCount();
                uint32 const split = count > left ? left : 0;
                for (uint8 tab : settings.tabs)
                {
                    uint32 const before = bot->GetItemCount(item, false);
                    guild->SwapItemsWithInventory(bot, false, tab, NULL_SLOT, bagItem->GetBagSlot(), bagItem->GetSlot(), split);
                    uint32 const after = bot->GetItemCount(item, false);
                    if (after < before)
                    {
                        result.moved[item] += before - after;
                        left -= std::min(left, before - after);
                        break;
                    }
                    if (!bot->GetItemByGuid(itemGuid))
                        break;
                }
            }
        }
        if (request.gold && bot->GetMoney() >= request.gold)
        {
            guild->HandleMemberDepositMoney(bot->GetSession(), request.gold);
            result.goldMoved = request.gold;
        }
        result.ok = true;
        return result;
    }

    void ProcessBankQueue()
    {
        std::unordered_map<ObjectGuid, BankRequest> work;
        {
            std::lock_guard<std::mutex> guard(bankLock);
            work.swap(bankQueue);
        }
        for (auto const& [guid, request] : work)
        {
            BankResult result;
            if (Player* bot = ObjectAccessor::FindPlayer(guid); bot && bot->IsInWorld())
                result = RunBank(bot, request);
            else
            {
                result.done = true;
                result.error = "I left the world";
            }
            std::lock_guard<std::mutex> guard(bankLock);
            bankResults[guid] = result;
        }
    }

    // ---------------------------------------------------------------- jobs

    // The loop: Snapshot (ask the world thread for the tabs) -> WaitSnapshot -> plan -> ToVaultTake/WaitTake (planned items and gold) -> Buying -> Steps (ranks, recipes, processing, crafts) -> ToVaultGive/WaitGive (made items, leftovers, unused gold) -> Snapshot again. When nothing can be made, or the gold is short, it says what it needs once and goes to Waiting: it walks to the vault, stands there, and plans again when its bags or gold change or every MATERIAL_RECHECK_MS (the tabs).
    enum class Phase : uint8
    {
        Snapshot,
        WaitSnapshot,
        ToVaultTake,
        WaitTake,
        Buying,
        Steps,
        ToVaultGive,
        WaitGive,
        Waiting,
    };

    struct TrainJob
    {
        Profession const* profession = nullptr;
        Phase phase = Phase::Snapshot;
        uint32 startMs = 0;
        uint32 phaseMs = 0;
        uint32 lastCastEndMs = 0;
        uint32 checkMs = 0;                  // Waiting and paused: when the trigger last let the action run
        uint32 plans = 0;
        uint32 startSkill = 0;
        uint32 planSkill = 0;                // the skill when the current plan was made
        uint32 stuck = 0;                    // plans in a row that raised nothing
        uint32 bankRefusedMs = 0;            // the guild bank refused gold at this time (its gold does not count for BANK_REFUSED_MS)
        bool announced = false;              // the "Training ... from ... to ..." line was said
        bool fromWait = false;               // the plan being made follows a wait (say the plan line again)
        bool paused = false;                 // away from the hub
        bool toolsReady = false;             // its tools were checked since the job began
        bool atVault = false;                // Waiting: it reached the vault (or gave up walking there)
        bool ending = false;                 // the deposit under way is the last one (then Done)
        Plan plan;
        size_t step = 0;
        uint32 stepCasts = 0;
        std::map<uint32, uint32> withdrawn;  // item -> count taken from the bank since the last deposit
        uint32 goldWithdrawn = 0;
        uint64 moneyBase = 0;                // the bot's gold just before its first gold withdrawal since the last deposit (only gold above it goes back)
        uint32 castFails = 0;                // casts in a row that would not start (a retry follows; MAX_CAST_FAILS of them stop training)
        std::set<uint32> crafted;            // items made since the last deposit
        std::set<uint32> badBooks;           // recipe items that failed to teach (left out of later plans)
        std::string finalMessage;            // why it ends (empty: at the target)
        std::string waitText;                // Waiting: what it asked for (said again only when it changes)
        std::string pendingWait;             // after the deposit under way, wait with this text
        uint64 bagSig = 0;                   // Waiting: bags and gold when the wait began
        uint64 moneyAt = 0;
    };

    std::mutex jobLock;
    std::unordered_map<ObjectGuid, TrainJob> jobs;

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        return jobs.count(guid) != 0;
    }

    std::optional<TrainJob> GetJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        auto itr = jobs.find(guid);
        if (itr == jobs.end())
            return std::nullopt;
        return itr->second;
    }

    void SetJob(ObjectGuid guid, TrainJob const& job)
    {
        std::lock_guard<std::mutex> guard(jobLock);
        jobs[guid] = job;
    }

    void DropJob(ObjectGuid guid)
    {
        {
            std::lock_guard<std::mutex> guard(jobLock);
            jobs.erase(guid);
        }
        std::lock_guard<std::mutex> guard(bankLock);
        bankQueue.erase(guid);
        bankResults.erase(guid);
    }

    bool TrainingOn(Player* bot)
    {
        return bot && TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), TOGGLE);
    }

    bool IsTrainBot(Player* bot, PlayerbotAI* botAI)
    {
        if (!settings.enable || !bot || !botAI)
            return false;
        Player* master = botAI->GetMaster();
        if (!master || master == bot || !TofuBots::IsClientPlayer(master))
            return false;
        return TofuBots::IsOwnBot(bot);
    }

    std::string ItemText(uint32 item)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        return proto ? ChatHelper::FormatItem(proto) : std::to_string(item);
    }

    std::string SpellText(uint32 spell)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spell);
        return info ? ChatHelper::FormatSpell(info) : std::to_string(spell);
    }

    bool IsTool(uint32 item)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        if (!proto)
            return false;
        if (proto->TotemCategory)
            return true;
        for (auto const& [spell, recipe] : idx.recipes)
            if (std::find(recipe.totems.begin(), recipe.totems.end(), item) != recipe.totems.end())
                return true;
        return false;
    }

    Spot const* NearestOf(Player* bot, std::vector<Spot> const& spots)
    {
        Spot const* best = nullptr;
        float bestDist = 0.0f;
        for (Spot const& spot : spots)
        {
            float const dist = bot->GetExactDist(spot.x, spot.y, spot.z);
            if (!best || dist < bestDist)
            {
                best = &spot;
                bestDist = dist;
            }
        }
        return best;
    }

    // What the bags hold (entries and counts): a trade or loot changes it.
    uint64 BagSignature(Player* bot)
    {
        uint64 sig = 1469598103934665603ULL;
        for (Item* item : BagItems(bot))
        {
            sig ^= (uint64(item->GetEntry()) << 16) ^ item->GetCount();
            sig *= 1099511628211ULL;
        }
        return sig;
    }

    // Every train line goes to Server.log (category module).
    void TrainLog(Player* bot, std::string const& text)
    {
        LOG_INFO("module", "TofuBotsAdjustments: train {}: {}", bot->GetName(), text);
    }

    // Sentence pieces without the closing period or spaces around them.
    std::string Trimmed(std::string text)
    {
        while (!text.empty() && (text.back() == '.' || text.back() == ' '))
            text.pop_back();
        std::size_t start = 0;
        while (start < text.size() && text[start] == ' ')
            ++start;
        return text.substr(start);
    }

    // A line every bot doing the same thing says alike: the channel folds it by its text.
    void TrainSay(Player* bot, PlayerbotAI* botAI, std::string const& text)
    {
        TrainLog(bot, text);
        botAI->TellMaster(text);
    }

    // Report standard (TofuBotReport::Say): a result shared by bots on one line, the per-bot part in parentheses.
    void TrainSay(Player* bot, PlayerbotAI* /*botAI*/, std::string const& result, std::string const& detail)
    {
        TrainLog(bot, TofuBotReport::Text(result, Trimmed(detail)));
        TofuBotReport::Say(bot, result, Trimmed(detail));
    }

    TrainJob NewJob(Player* bot, Profession const* profession)
    {
        TrainJob job;
        job.profession = profession;
        job.startMs = getMSTime();
        job.checkMs = job.startMs;
        job.startSkill = bot->HasSkill(profession->skill) ? bot->GetPureSkillValue(profession->skill) : 0;
        return job;
    }

    // TofuBots::Tools: ends training at once (no walk to the vault); nothing when it is not training.
    std::optional<TofuBots::Tools::Stopped> StopTraining(Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/)
    {
        uint32 const low = bot->GetGUID().GetCounter();
        std::optional<TrainJob> const job = GetJob(bot->GetGUID());
        if (!job && !TrainingOn(bot))
            return std::nullopt;
        Profession const* profession = job ? job->profession : FindProfession(TofuBots::Toggles::GetValue(low, TOGGLE));
        TofuBots::Toggles::Set(low, TOGGLE, false);
        DropJob(bot->GetGUID());
        TofuBots::Tools::Stopped const stopped{ "training" + (profession ? " " + SkillName(profession->skill) : std::string()), job && (!job->withdrawn.empty() || job->goldWithdrawn) ? "guild bank items still in its bags" : "" };
        TrainLog(bot, TofuBotReport::Text("Stopped " + stopped.what, stopped.detail));
        return stopped;
    }

    // ---------------------------------------------------------------- trigger and actions

    class TofuTrainJobTrigger : public Trigger
    {
    public:
        TofuTrainJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        // Out of combat, alive: every tick while it works or walks to the vault; every LOOP_CHECK_MS while it waits there or is away from the hub; and to pick training up again when it is back with its master (the toggle is on, no job in memory).
        bool IsActive() override
        {
            if (!bot || !bot->IsAlive() || TofuBots::Tools::Fighting(bot))
                return false;
            std::optional<TrainJob> job = GetJob(bot->GetGUID());
            if (!job)
                return TrainingOn(bot) && IsTrainBot(bot, botAI);
            if ((job->phase == Phase::Waiting && job->atVault) || job->paused)
                return getMSTimeDiff(job->checkMs, getMSTime()) >= LOOP_CHECK_MS;
            return true;
        }
    };

    class TofuTrainAction : public Action
    {
    public:
        TofuTrainAction(PlayerbotAI* botAI) : Action(botAI, ACT_TRAIN) {}

        bool Execute(Event event) override
        {
            if (!IsTrainBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            std::call_once(indexOnce, BuildIndex);
            std::string const param = event.getParam();
            uint32 const low = bot->GetGUID().GetCounter();
            if (param == "stop")
            {
                if (std::optional<TofuBots::Tools::Stopped> const stopped = StopTraining(bot, botAI, true))
                {
                    TofuBots::Tools::DropTrip(bot);
                    TofuBotReport::Say(bot, "Stopped " + stopped->what, stopped->detail);
                }
                else
                    botAI->TellMaster("Not training.");
                return true;
            }
            Profession const* profession = FindProfession(param);
            if (!profession)
            {
                botAI->TellMaster("Use: train alchemy, blacksmithing, enchanting, engineering, inscription, jewelcrafting, leatherworking, tailoring, cooking, or first aid (train stop to stop).");
                return true;
            }
            if (!bot->IsAlive())
                return false;
            if (HasJob(bot->GetGUID()) || TrainingOn(bot))
            {
                Profession const* current = FindProfession(TofuBots::Toggles::GetValue(low, TOGGLE));
                TofuBotReport::Say(bot, "Already training, whisper 'train stop' first", current ? SkillName(current->skill) : std::string());
                return true;
            }
            if (!AtHub(bot))
            {
                TofuBotReport::Say(bot, "Not at the guild hub on GM Island, cannot train " + SkillName(profession->skill));
                return true;
            }
            if (!bot->GetGuildId())
            {
                botAI->TellMaster("I need to be in the guild to use the guild bank.");
                return true;
            }
            if (bot->HasSkill(profession->skill) && bot->GetPureSkillValue(profession->skill) >= profession->target)
            {
                TofuBotReport::Say(bot, SkillName(profession->skill) + " already at its target", std::to_string(bot->GetPureSkillValue(profession->skill)) + " of " + std::to_string(profession->target));
                return true;
            }
            if (idx.vaults.empty())
            {
                botAI->TellMaster("I found no guild vault at the hub.");
                return true;
            }

            if (bot->IsInCombat())
            {
                TofuBotReport::Say(bot, "Cannot train, in combat");
                return true;
            }
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Training);
            TofuBots::Toggles::SetValue(low, TOGGLE, profession->name);
            SetJob(bot->GetGUID(), NewJob(bot, profession));
            TrainSay(bot, botAI, "Training " + SkillName(profession->skill) + " to " + std::to_string(profession->target) + ": I will use what is in my bags and guild bank tabs " + TabsText() + ", ask you for what is missing and wait for it, and tell you if anything stops me.");
            return true;
        }
    };

    class TofuTrainJobAction : public MovementAction
    {
    public:
        TofuTrainJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            ObjectGuid const guid = bot->GetGUID();
            uint32 const low = guid.GetCounter();
            if (!IsTrainBot(bot, botAI) || !bot->IsAlive())
            {
                DropJob(guid); // the toggle stays: training picks up again with its master
                return false;
            }
            std::optional<TrainJob> found = GetJob(guid);
            if (!found)
            {
                // After a group change or a death: pick training up again.
                Profession const* profession = TrainingOn(bot) ? FindProfession(TofuBots::Toggles::GetValue(low, TOGGLE)) : nullptr;
                if (!profession)
                {
                    TofuBots::Toggles::Set(low, TOGGLE, false);
                    return false;
                }
                TrainJob job = NewJob(bot, profession);
                job.paused = !AtHub(bot);
                SetJob(guid, job);
                TrainSay(bot, botAI, job.paused ? "I am still training " + SkillName(profession->skill) + "; I will go on when I am back at the guild hub. Whisper 'train stop' to end it." : "Going on with " + SkillName(profession->skill) + " training.");
                return true;
            }
            TrainJob job = *found;

            // A trip for its tools runs (BotTools.cpp).
            if (TofuBots::Tools::Fetching(bot))
                return false;
            if (!job.toolsReady && AtHub(bot))
            {
                std::string why;
                TofuBots::Tools::ToolState const state = TofuBots::Tools::Need(bot, job.profession->skill, why);
                if (state == TofuBots::Tools::ToolState::Fetching)
                    return true;
                if (state == TofuBots::Tools::ToolState::Missing)
                    return End(job, "missing " + why);
                job.toolsReady = true;
                SetJob(guid, job);
            }

            uint32 const now = getMSTime();
            if (!AtHub(bot))
            {
                job.checkMs = now;
                if (!job.paused)
                {
                    job.paused = true;
                    TrainSay(bot, botAI, "Paused " + SkillName(job.profession->skill) + " training: I left the guild hub. I will go on when I am back there.");
                }
                SetJob(guid, job);
                return false;
            }
            if (job.paused)
            {
                job.paused = false;
                job.phase = Phase::Snapshot;
                job.fromWait = true;
                job.waitText.clear();
                TrainSay(bot, botAI, "Back at the guild hub: going on with " + SkillName(job.profession->skill) + ".");
            }
            if (bot->IsNonMeleeSpellCast(false))
            {
                job.lastCastEndMs = now;
                SetJob(guid, job);
                return true;
            }

            bool const result = Run(job);
            if (HasJob(guid))
                SetJob(guid, job);
            return result;
        }

    private:
        uint32 Skill(TrainJob const& job) const
        {
            return bot->HasSkill(job.profession->skill) ? bot->GetPureSkillValue(job.profession->skill) : 0;
        }

        std::string Name(TrainJob const& job) const
        {
            return SkillName(job.profession->skill);
        }

        bool WalkTo(float x, float y, float z, float within)
        {
            if (bot->GetExactDist(x, y, z) <= within)
            {
                if (bot->isMoving())
                    bot->StopMoving();
                return true;
            }
            MoveTo(bot->GetMapId(), x, y, z);
            return false;
        }

        Creature* FindNpc(Spot const& spot)
        {
            std::list<Creature*> found;
            bot->GetCreatureListWithEntryInGrid(found, spot.entry, NPC_FIND_RANGE + 40.0f);
            Creature* best = nullptr;
            float bestDist = NPC_FIND_RANGE;
            for (Creature* creature : found)
            {
                if (!creature->IsAlive())
                    continue;
                float const dist = creature->GetExactDist(spot.x, spot.y, spot.z);
                if (dist <= bestDist)
                {
                    best = creature;
                    bestDist = dist;
                }
            }
            return best;
        }

        // Walks next to the NPC of `spot`; true and `npc` set once in interaction range.
        bool ReachNpc(Spot const& spot, Creature*& npc)
        {
            npc = nullptr;
            if (bot->GetExactDist(spot.x, spot.y, spot.z) > NPC_FIND_RANGE)
            {
                WalkTo(spot.x, spot.y, spot.z, NPC_FIND_RANGE);
                return false;
            }
            Creature* creature = FindNpc(spot);
            if (!creature)
                return true; // npc stays null: not there
            if (!bot->IsWithinDistInMap(creature, INTERACTION_DISTANCE - 1.0f))
            {
                MoveTo(creature, INTERACTION_DISTANCE - 2.0f);
                return false;
            }
            if (bot->isMoving())
                bot->StopMoving();
            npc = creature;
            return true;
        }

        Inventory BagInventory()
        {
            Inventory inv;
            for (Item* item : BagItems(bot))
                inv.bags[item->GetEntry()] += item->GetCount();
            return inv;
        }

        // Crafting and processing need the bot on foot, out of any shapeshift form (a warrior stance is none: every craft works in it), standing, and still (PlayerbotAI::CastSpell refuses a cast with a cast time while moving or sitting).
        void ReadyToCast()
        {
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            if (bot->GetShapeshiftForm() != FORM_NONE && bot->getClass() != CLASS_WARRIOR)
                bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            if (!bot->IsStandState())
                bot->SetStandState(UNIT_STAND_STATE_STAND);
            // Off a flyer it falls first; the cast is tried again.
            if (bot->isMoving() && (bot->movespline->Finalized() || !bot->movespline->isFalling()))
                bot->StopMoving();
        }

        // A loot window left open on an item in its bags (prospecting, milling, disenchanting put their results there): take everything it may, then release it, as fish train opens junk boxes. Stock "store loot" skips items its loot strategy does not want, and an open window blocks the next cast.
        void TakeOpenLoot()
        {
            ObjectGuid const lootGuid = bot->GetLootGUID();
            if (lootGuid.IsEmpty())
                return;
            if (lootGuid.IsItem())
                if (Item* item = bot->GetItemByGuid(lootGuid))
                {
                    Loot* loot = &item->loot;
                    uint32 slots = uint32(loot->items.size());
                    QuestItemMap const& questItems = loot->GetPlayerQuestItems();
                    auto questItr = questItems.find(bot->GetGUID());
                    if (questItr != questItems.end())
                        slots += uint32(questItr->second->size());
                    for (uint32 slot = 0; slot < slots && slot <= 0xFF; ++slot)
                    {
                        QuestItem* questItem = nullptr;
                        QuestItem* ffaItem = nullptr;
                        QuestItem* condItem = nullptr;
                        LootItem* lootItem = loot->LootItemInSlot(slot, bot, &questItem, &ffaItem, &condItem);
                        if (!lootItem)
                            continue;
                        bool const looted = questItem ? questItem->is_looted : (ffaItem ? ffaItem->is_looted : (condItem ? condItem->is_looted : lootItem->is_looted));
                        if (looted || !lootItem->AllowedForPlayer(bot, loot->sourceWorldObjectGUID))
                            continue;
                        InventoryResult msg = EQUIP_ERR_OK;
                        bot->StoreLootItem(uint8(slot), loot, msg);
                    }
                }
            bot->GetSession()->DoLootRelease(lootGuid);
        }

        bool HasThingsToGive(TrainJob const& job) const
        {
            return !job.withdrawn.empty() || !job.crafted.empty() || job.goldWithdrawn;
        }

        bool Run(TrainJob& job)
        {
            switch (job.phase)
            {
                case Phase::Snapshot:
                {
                    QueueBank(bot->GetGUID(), { BankOp::Snapshot, {}, 0 });
                    job.phase = Phase::WaitSnapshot;
                    job.phaseMs = getMSTime();
                    return true;
                }
                case Phase::WaitSnapshot:
                {
                    std::optional<BankResult> result = TakeBankResult(bot->GetGUID());
                    if (!result)
                    {
                        if (getMSTimeDiff(job.phaseMs, getMSTime()) > BANK_WAIT_MS)
                            return Wait(job, "The guild bank did not answer; I will look again in a moment.");
                        return true;
                    }
                    if (!result->ok)
                        return Stop(job, result->error);
                    return MakePlan(job, *result);
                }
                case Phase::ToVaultTake:
                {
                    Spot const* vault = NearestOf(bot, idx.vaults);
                    if (!WalkTo(vault->x, vault->y, vault->z, ARRIVE_DISTANCE))
                        return true;
                    BankRequest request{ BankOp::Withdraw, job.plan.withdraw, 0 };
                    uint64 const money = bot->GetMoney();
                    if (job.plan.gold > money)
                    {
                        request.gold = static_cast<uint32>(std::min<uint64>(job.plan.gold - money, std::numeric_limits<uint32>::max()));
                        if (!job.goldWithdrawn)
                            job.moneyBase = money;
                    }
                    QueueBank(bot->GetGUID(), request);
                    job.phase = Phase::WaitTake;
                    job.phaseMs = getMSTime();
                    return true;
                }
                case Phase::WaitTake:
                {
                    std::optional<BankResult> result = TakeBankResult(bot->GetGUID());
                    if (!result)
                    {
                        if (getMSTimeDiff(job.phaseMs, getMSTime()) > BANK_WAIT_MS)
                            return Replan(job, "the guild bank did not answer");
                        return true;
                    }
                    uint32 items = 0;
                    for (auto const& [item, count] : result->moved)
                    {
                        job.withdrawn[item] += count;
                        items += count;
                    }
                    job.goldWithdrawn += result->goldMoved;
                    TrainLog(bot, "took " + std::to_string(items) + " item(s) and " + std::to_string(result->goldMoved) + " copper from the guild bank");
                    if (!result->ok)
                    {
                        TrainLog(bot, "the guild bank: " + result->error);
                        if (job.plan.gold > bot->GetMoney())
                            job.bankRefusedMs = getMSTime(); // its gold does not count for a while; the next plan asks the master
                        return Replan(job, result->error);
                    }
                    job.phase = Phase::Buying;
                    return true;
                }
                case Phase::Buying:
                    return Buy(job);
                case Phase::Steps:
                    return RunStep(job);
                case Phase::ToVaultGive:
                {
                    Spot const* vault = NearestOf(bot, idx.vaults);
                    if (!WalkTo(vault->x, vault->y, vault->z, ARRIVE_DISTANCE))
                        return true;
                    BankRequest request{ BankOp::Deposit, {}, 0 };
                    for (uint32 item : job.crafted)
                        if (!IsTool(item))
                            if (uint32 const count = bot->GetItemCount(item, false))
                                request.items[item] += count;
                    for (auto const& [item, count] : job.withdrawn)
                        if (!IsTool(item))
                            if (uint32 const have = bot->GetItemCount(item, false))
                                request.items[item] = std::max(request.items[item], std::min(have, count));
                    // Only the withdrawn gold it did not spend: what it has above its own gold from before the withdrawal, at most what it withdrew.
                    uint64 const money = bot->GetMoney();
                    request.gold = static_cast<uint32>(std::min<uint64>(job.goldWithdrawn, money > job.moneyBase ? money - job.moneyBase : 0));
                    QueueBank(bot->GetGUID(), request);
                    job.phase = Phase::WaitGive;
                    job.phaseMs = getMSTime();
                    return true;
                }
                case Phase::WaitGive:
                {
                    std::optional<BankResult> result = TakeBankResult(bot->GetGUID());
                    std::string tail;
                    if (!result)
                    {
                        if (getMSTimeDiff(job.phaseMs, getMSTime()) <= BANK_WAIT_MS)
                            return true;
                        tail = " I could not put things back into the guild bank (it did not answer).";
                    }
                    else
                    {
                        uint32 items = 0;
                        for (auto const& [item, count] : result->moved)
                            items += count;
                        if (items || result->goldMoved)
                            tail = " Put " + std::to_string(items) + " item(s)" + (result->goldMoved ? " and " + ChatHelper::formatMoney(result->goldMoved) : "") + " back into the guild bank.";
                        if (!result->ok && !result->error.empty())
                            tail += " The guild bank: " + result->error + ".";
                    }
                    job.withdrawn.clear();
                    job.crafted.clear();
                    job.goldWithdrawn = 0;
                    job.moneyBase = 0;
                    if (job.ending)
                        return Done(job, tail);
                    if (!tail.empty())
                        TrainSay(bot, botAI, "Guild bank", tail);
                    if (!job.pendingWait.empty())
                    {
                        std::string const text = job.pendingWait;
                        job.pendingWait.clear();
                        return Wait(job, text);
                    }
                    job.phase = Phase::Snapshot;
                    return true;
                }
                case Phase::Waiting:
                {
                    if (!job.atVault)
                    {
                        Spot const* vault = NearestOf(bot, idx.vaults);
                        job.atVault = !vault || WalkTo(vault->x, vault->y, vault->z, ARRIVE_DISTANCE) || getMSTimeDiff(job.phaseMs, getMSTime()) > VAULT_WALK_MS;
                        return true;
                    }
                    // Plan again when the bags or the gold changed (a trade, loot) or every MATERIAL_RECHECK_MS (the tabs).
                    job.checkMs = getMSTime();
                    if (BagSignature(bot) != job.bagSig || bot->GetMoney() != job.moneyAt || getMSTimeDiff(job.phaseMs, job.checkMs) >= MATERIAL_RECHECK_MS)
                    {
                        job.phase = Phase::Snapshot;
                        job.fromWait = true;
                    }
                    return false;
                }
            }
            return true;
        }

        bool MakePlan(TrainJob& job, BankResult const& snapshot)
        {
            ++job.plans;
            Inventory inv = BagInventory();
            inv.bank = snapshot.bank;
            Planner planner(bot, *job.profession, inv);
            planner.skipBooks = job.badBooks;
            planner.Run();
            Plan& plan = planner.plan;

            uint32 const skill = Skill(job);
            if (plan.steps.empty())
            {
                if (skill >= job.profession->target)
                    return Finish(job);
                if (plan.outOfMaterials)
                {
                    Planner lister(bot, *job.profession, inv);
                    lister.skipBooks = job.badBooks;
                    std::string list = lister.ShoppingList();
                    if (list.empty())
                    {
                        // No materials would help: a recipe item might (Chris, 2026-12-18). Ask for one and wait; the 30 s recheck reads the tabs again.
                        Planner hinter(bot, *job.profession, inv);
                        hinter.skipBooks = job.badBooks;
                        std::string const hint = hinter.RecipeHint();
                        if (hint.empty())
                            return Stop(job, plan.stopReason);
                        return Wait(job, hint + " Put one in guild bank tab " + TabsText(" or ") + " or trade it to me, and I will go on.");
                    }
                    return Wait(job, list + " Put them in guild bank tab " + TabsText(" or ") + " or trade them to me, and I will go on.");
                }
                return Stop(job, plan.stopReason.empty() ? "I found no way to raise " + Name(job) : plan.stopReason);
            }

            uint64 const money = bot->GetMoney();
            uint64 const bankGold = job.bankRefusedMs && getMSTimeDiff(job.bankRefusedMs, getMSTime()) < BANK_REFUSED_MS ? 0 : snapshot.bankGold;
            if (plan.gold > money + bankGold)
            {
                uint64 const short_ = plan.gold - money - bankGold;
                return Wait(job, "I need " + ChatHelper::formatMoney(static_cast<uint32>(std::min<uint64>(short_, std::numeric_limits<uint32>::max()))) + " more for " + Name(job) + " training and supplies" + (bankGold ? " than the guild bank can give me" : (job.bankRefusedMs ? " (the guild bank will not give me gold)" : "")) + ". Trade it to me and I will go on.");
            }

            if (!job.announced || job.fromWait)
            {
                uint32 const kinds = static_cast<uint32>(plan.withdraw.size());
                std::string text = "Training " + Name(job) + " from " + std::to_string(skill) + " to " + std::to_string(plan.endSkill) + ": about " + std::to_string(plan.crafts) + " crafts, " + ChatHelper::formatMoney(static_cast<uint32>(std::min<uint64>(plan.gold, std::numeric_limits<uint32>::max()))) + " for training and supplies";
                if (plan.gold > money)
                    text += " (" + ChatHelper::formatMoney(static_cast<uint32>(plan.gold - money)) + " from the guild bank)";
                if (kinds)
                    text += ", " + std::to_string(kinds) + " kind(s) of item from the guild bank";
                text += ".";
                if (plan.outOfMaterials)
                    text += " That is as far as my bags and the guild bank go; then I will tell you what I need.";
                else if (!plan.stopReason.empty())
                    text += " I will stop there: " + plan.stopReason + ".";
                std::string const result = "Training " + Name(job);
                TrainSay(bot, botAI, result, text.substr(result.size()));
                job.announced = true;
            }
            job.fromWait = false;
            job.waitText.clear();
            job.plan = plan;
            job.planSkill = skill;
            job.step = 0;
            job.stepCasts = 0;
            job.phase = (plan.withdraw.empty() && plan.gold <= money) ? Phase::Buying : Phase::ToVaultTake;
            return true;
        }

        bool Buy(TrainJob& job)
        {
            // The next item still to buy, at its hub vendor.
            for (auto itr = job.plan.buy.begin(); itr != job.plan.buy.end();)
            {
                auto offer = idx.vendorItems.find(itr->first);
                if (offer == idx.vendorItems.end() || !itr->second)
                {
                    itr = job.plan.buy.erase(itr);
                    continue;
                }
                auto spotItr = idx.vendorSpots.find(offer->second.entry);
                if (spotItr == idx.vendorSpots.end())
                    return Stop(job, "the vendor for " + ItemText(itr->first) + " is not there");
                Spot const& spot = spotItr->second;
                Creature* vendor = nullptr;
                if (!ReachNpc(spot, vendor))
                    return true;
                if (!vendor)
                    return Stop(job, "the vendor for " + ItemText(itr->first) + " is not there");
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itr->first);
                uint32 const perBundle = offer->second.buyCount;
                uint32 const maxBundles = std::max<uint32>(1, std::min<uint32>(255, proto ? proto->GetMaxStackSize() / perBundle : 1));
                bot->GetSession()->SetCurrentVendor(0);
                while (itr->second)
                {
                    uint32 const bundles = std::min(maxBundles, (itr->second + perBundle - 1) / perBundle);
                    uint32 const before = bot->GetItemCount(itr->first, false);
                    bot->BuyItemFromVendorSlot(vendor->GetGUID(), offer->second.slot, itr->first, static_cast<uint8>(bundles), NULL_BAG, NULL_SLOT);
                    uint32 const got = bot->GetItemCount(itr->first, false) - before;
                    if (!got)
                    {
                        if (bot->GetMoney() < uint64(bundles) * offer->second.price)
                            return Replan(job, "I ran short of gold at the vendor");
                        return Stop(job, "I could not buy " + ItemText(itr->first) + " (my bags are full)");
                    }
                    itr->second -= std::min(itr->second, got);
                }
                TrainLog(bot, "bought " + ItemText(itr->first));
                itr = job.plan.buy.erase(itr);
                return true;
            }
            job.phase = Phase::Steps;
            return true;
        }

        bool RunStep(TrainJob& job)
        {
            if (job.step >= job.plan.steps.size())
                return EndBatch(job);
            Step& step = job.plan.steps[job.step];
            switch (step.kind)
            {
                case StepKind::Rank:
                case StepKind::Learn:
                case StepKind::Bonus:
                {
                    if (bot->HasSpell(step.offer.learned))
                        return Next(job);
                    auto spotItr = idx.trainerSpots.find(step.offer.trainerEntry);
                    if (spotItr == idx.trainerSpots.end())
                        return Next(job);
                    Creature* npc = nullptr;
                    if (!ReachNpc(spotItr->second, npc))
                        return true;
                    Trainer::Trainer* trainer = npc ? sObjectMgr->GetTrainer(npc->GetEntry()) : nullptr;
                    Trainer::Spell const* spell = trainer ? trainer->GetSpell(step.offer.trainerSpell) : nullptr;
                    if (!spell || !trainer->CanTeachSpell(bot, spell))
                    {
                        if (step.kind == StepKind::Bonus)
                            return Next(job);
                        return Stop(job, "the trainer would not teach me " + SpellText(step.offer.learned));
                    }
                    if (bot->GetMoney() < spell->MoneyCost)
                        return Replan(job, "short of gold at the trainer"); // the next plan asks for the gold
                    trainer->TeachSpell(npc, bot, spell->SpellId);
                    if (!bot->HasSpell(step.offer.learned) && !bot->HasSpell(spell->SpellId))
                        return Stop(job, "I could not train " + SpellText(step.offer.learned));
                    TrainLog(bot, "learned " + SpellText(step.offer.learned) + " for " + ChatHelper::formatMoney(spell->MoneyCost));
                    return Next(job);
                }
                case StepKind::UseBook:
                {
                    // Learned with the core's item checks (Player::CanUseItem: skill, level, required spell, reputation), as the recipe item's learning spell would.
                    if (bot->HasSpell(step.spell))
                        return Next(job);
                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(step.item);
                    if (!proto || !bot->HasItemCount(step.item, 1, false))
                    {
                        job.badBooks.insert(step.item);
                        return Replan(job, "I do not have " + ItemText(step.item));
                    }
                    InventoryResult const result = bot->CanUseItem(proto);
                    if (result != EQUIP_ERR_OK)
                    {
                        job.badBooks.insert(step.item);
                        return Replan(job, "I cannot use " + ItemText(step.item) + " (error " + std::to_string(static_cast<uint32>(result)) + ")");
                    }
                    bot->learnSpell(step.spell);
                    if (!bot->HasSpell(step.spell))
                    {
                        job.badBooks.insert(step.item);
                        return Replan(job, "I could not learn " + SpellText(step.spell) + " from " + ItemText(step.item));
                    }
                    bot->DestroyItemCount(step.item, 1, true);
                    if (auto taken = job.withdrawn.find(step.item); taken != job.withdrawn.end() && taken->second && --taken->second == 0)
                        job.withdrawn.erase(taken); // used up, nothing to put back
                    TrainSay(bot, botAI, "Learned " + SpellText(step.spell) + " from " + ItemText(step.item) + " (no trainer recipe raises " + Name(job) + " past " + std::to_string(Skill(job)) + ").");
                    return Next(job);
                }
                case StepKind::Process:
                {
                    TakeOpenLoot();
                    if (job.stepCasts >= step.times)
                        return Next(job);
                    if (getMSTimeDiff(job.lastCastEndMs, getMSTime()) < IDLE_CAST_MS + job.castFails * CAST_RETRY_MS)
                        return true;
                    uint32 const needed = step.spell == SPELL_DISENCHANT ? 1 : 5;
                    Item* source = nullptr;
                    for (Item* item : BagItems(bot))
                        if (item->GetEntry() == step.item && item->GetCount() >= needed)
                        {
                            source = item;
                            break;
                        }
                    if (!source)
                        return Next(job); // fewer than planned; the craft step that needs the results re-plans if short
                    ReadyToCast();
                    job.lastCastEndMs = getMSTime();
                    if (!botAI->CastSpell(step.spell, bot, source))
                    {
                        TrainLog(bot, "could not start " + SpellText(step.spell) + " (try " + std::to_string(job.castFails + 1) + ")");
                        if (++job.castFails >= MAX_CAST_FAILS)
                        {
                            job.castFails = 0;
                            return Next(job); // the craft step that needs the results plans again if short
                        }
                        return true;
                    }
                    job.castFails = 0;
                    ++job.stepCasts;
                    return true;
                }
                case StepKind::Craft:
                    return Craft(job, step);
            }
            return Next(job);
        }

        bool Craft(TrainJob& job, Step const& step)
        {
            auto recipeItr = idx.recipes.find(step.spell);
            Recipe const* recipe = recipeItr == idx.recipes.end() ? nullptr : &recipeItr->second;
            if (!recipe || !bot->HasSpell(step.spell))
                return Next(job);
            uint32 const skill = recipe->skill == job.profession->skill ? Skill(job) : bot->GetSkillValue(recipe->skill);
            if (step.untilSkill && (skill >= step.untilSkill || skill >= recipe->gray))
                return Next(job);
            if (!step.untilSkill && job.stepCasts >= step.times)
                return Next(job);
            for (auto const& [reagent, count] : recipe->reagents)
                if (!bot->HasItemCount(reagent, count, false))
                {
                    if (step.untilSkill)
                        return EndBatch(job); // short of reagents (green crafts gave less than planned): put things back and plan again
                    return Next(job);
                }
            if (recipe->focus)
            {
                auto foci = idx.foci.find(recipe->focus);
                if (foci == idx.foci.end())
                    return Next(job);
                Spot const* station = NearestOf(bot, foci->second);
                if (!WalkTo(station->x, station->y, station->z, ARRIVE_DISTANCE))
                    return true;
            }
            TakeOpenLoot();
            if (getMSTimeDiff(job.lastCastEndMs, getMSTime()) < IDLE_CAST_MS + job.castFails * CAST_RETRY_MS)
                return true;
            ReadyToCast();
            bool cast = false;
            if (recipe->enchant)
            {
                Item* target = Planner::EnchantTarget(bot, step.spell);
                if (!target)
                    return Next(job);
                cast = botAI->CastSpell(step.spell, bot, target);
            }
            else
                cast = botAI->CastSpell(step.spell, bot);
            job.lastCastEndMs = getMSTime();
            if (!cast)
            {
                // A cast can be refused for a moment (just stood up, a mount the master's bot mount put on it, the last cast's loot not yet gone): try again after a pause.
                TrainLog(bot, "could not start " + SpellText(step.spell) + " (try " + std::to_string(job.castFails + 1) + ")");
                if (++job.castFails < MAX_CAST_FAILS)
                    return true;
                job.castFails = 0;
                if (step.untilSkill)
                    return Stop(job, "I could not craft " + SpellText(step.spell) + " (" + std::to_string(MAX_CAST_FAILS) + " tries)");
                return Next(job);
            }
            job.castFails = 0;
            if (recipe->createItem)
                job.crafted.insert(recipe->createItem);
            ++job.stepCasts;
            return true;
        }

        bool Next(TrainJob& job)
        {
            ++job.step;
            job.stepCasts = 0;
            return true;
        }

        // A plan that could not be carried out: plan again; MAX_STUCK of them in a row without a skill point stop training.
        bool Replan(TrainJob& job, std::string const& why)
        {
            TrainLog(bot, "planning again: " + why);
            if (Skill(job) <= job.planSkill)
            {
                if (++job.stuck >= MAX_STUCK)
                    return Stop(job, why);
            }
            else
                job.stuck = 0;
            job.phase = Phase::Snapshot;
            return true;
        }

        // The plan is done (or ran short): put back what it made and what is left of what it took, then plan again.
        bool EndBatch(TrainJob& job)
        {
            if (Skill(job) >= job.profession->target)
                return Finish(job);
            if (Skill(job) <= job.planSkill && job.crafted.empty())
            {
                if (++job.stuck >= MAX_STUCK)
                    return Stop(job, job.plan.stopReason.empty() ? "I could not raise " + Name(job) + " past " + std::to_string(Skill(job)) : job.plan.stopReason);
            }
            else
                job.stuck = 0;
            if (HasThingsToGive(job))
            {
                job.phase = Phase::ToVaultGive;
                return true;
            }
            job.phase = Phase::Snapshot;
            return true;
        }

        // Says what it needs (once per text), puts back what it holds from the bank first, then waits.
        bool Wait(TrainJob& job, std::string const& text)
        {
            if (HasThingsToGive(job))
            {
                job.pendingWait = text;
                job.phase = Phase::ToVaultGive;
                return true;
            }
            if (text != job.waitText)
            {
                TrainSay(bot, botAI, Name(job) + " training is waiting", text);
                job.waitText = text;
            }
            job.stuck = 0;
            job.phase = Phase::Waiting;
            job.atVault = false;
            job.phaseMs = getMSTime();
            job.checkMs = job.phaseMs;
            job.bagSig = BagSignature(bot);
            job.moneyAt = bot->GetMoney();
            return true;
        }

        bool Finish(TrainJob& job)
        {
            return End(job, "");
        }

        bool Stop(TrainJob& job, std::string const& reason)
        {
            if (job.phase == Phase::ToVaultGive || job.phase == Phase::WaitGive)
            {
                job.finalMessage = reason;
                return Done(job, " I could not put things back.");
            }
            return End(job, reason);
        }

        // Training ends: the toggle goes off, what it holds from the bank goes back, then Done.
        bool End(TrainJob& job, std::string const& reason)
        {
            TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), TOGGLE, false);
            job.finalMessage = reason;
            job.ending = true;
            job.pendingWait.clear();
            if (!HasThingsToGive(job))
                return Done(job, "");
            job.phase = Phase::ToVaultGive;
            return true;
        }

        bool Done(TrainJob const& job, std::string const& tail)
        {
            uint32 const skill = Skill(job);
            std::string detail = std::to_string(job.startSkill) + " to " + std::to_string(skill);
            if (skill < job.profession->target && !job.finalMessage.empty())
                detail += "; " + job.finalMessage;
            if (!tail.empty())
                detail += ";" + Trimmed(tail);
            TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), TOGGLE, false);
            DropJob(bot->GetGUID());
            TrainSay(bot, botAI, (skill >= job.profession->target ? "Done training " : "Stopped training ") + Name(job), detail);
            return true;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuProfessionsStrategy : public Strategy
    {
    public:
        TofuProfessionsStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_TRAIN, { NextAction(ACT_TRAIN, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuProfessionsStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuProfessionsStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuProfessionsStrategy(botAI); };
        }
    };

    class TofuProfessionsTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuProfessionsTriggerContext()
        {
            creators[CMD_TRAIN] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_TRAIN); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuTrainJobTrigger(botAI); };
        }
    };

    class TofuProfessionsActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuProfessionsActionContext()
        {
            creators[ACT_TRAIN] = [](PlayerbotAI* botAI) -> Action* { return new TofuTrainAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuTrainJobAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuProfessionsStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuProfessionsTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuProfessionsActionContext());
    }
}

class TofuBotProfessions_WorldScript : public WorldScript
{
public:
    TofuBotProfessions_WorldScript() : WorldScript("TofuBotProfessions_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadSettings();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (registered)
        {
            if (appended)
            {
                AppendAll();
                ProcessBankQueue();
            }
            return;
        }
        registered = true;
        if (!settings.enable)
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
        AppendAll();
        appended = true;
        std::call_once(indexOnce, BuildIndex);
        // Away from the hub it is paused and follows its master.
        TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::Training, { [](Player* bot)
        {
            if (!TrainingOn(bot))
                return HasJob(bot->GetGUID()); // ending: it puts its things back
            std::optional<TrainJob> const job = GetJob(bot->GetGUID());
            return job && !job->paused;
        }, StopTraining, [](Player* /*bot*/) { return true; } });
        std::string tabs;
        for (uint8 tab : settings.tabs)
            tabs += (tabs.empty() ? "" : ",") + std::to_string(tab + 1);
        LOG_INFO("module", "TofuBotsAdjustments: profession training enabled (train <profession> at the hub as a hands-off loop: guild bank tabs {}, waits at a guild vault and asks for missing materials and gold; any movement command ends it).", tabs);
    }

private:
    static void AppendAll()
    {
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

    bool registered = false;
    bool appended = false;
};

class TofuBotProfessions_PlayerScript : public PlayerScript
{
public:
    TofuBotProfessions_PlayerScript() : PlayerScript("TofuBotProfessions_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    // Training ends with the session (Chris, 2026-12-24).
    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        DropJob(player->GetGUID());
        if (TrainingOn(player))
            TofuBots::Toggles::Set(player->GetGUID().GetCounter(), TOGGLE, false);
    }
};

void AddSC_tofubots_professions()
{
    new TofuBotProfessions_WorldScript();
    new TofuBotProfessions_PlayerScript();
}
