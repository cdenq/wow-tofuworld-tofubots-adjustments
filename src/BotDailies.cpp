/*
 * mod-tofubots-adjustments, dailies (Tofu Worldview): daily-quest strategies for a player's bots of every class: a death knight variant per talent tree for Frost and Unholy, and "dailies assist" (the stock spec strategies plus grind-mode quest pulls) for everyone else; and the "passive follow" toggle.
 *
 * Toggle: the master whispers "dailies" to his bot. What the bot then runs depends on its class and the talent tree with the most points (AiFactory::GetPlayerSpecTab, the same pick that gives stock bots their spec strategies): a death knight with a variant for its tree ("dailies frost", "dailies unholy") runs it in place of its stock spec strategies, plus "dailies nc" out of combat; every other bot (healer specs and Blood death knights included) keeps its stock spec strategies (assist, attack, heal the group at the stock thresholds, mount and dismount with its master as stock and bot mount do) and gets "dailies assist" in both engines: in grind mode (the stock "grind" non-combat strategy, set by the master) out of combat it attacks the nearest quest target, and in combat it opens on a quest target out of melee range with a class ranged opener once; it also takes off and lands with its master (TofuBots::PassiveFollow::FLY). The master's whisper "passive follow" is a second toggle, exclusive with dailies and gathering, that runs "passive follow" on any class (BotPassiveFollow.cpp: stays on its fastest mount, follows, never starts a fight, fights back only when on foot in combat). The toggles are stored per character (BotToggles.h, table tofubots_bot_toggles) and re-applied every 2 seconds, because playerbots resets a bot's strategies to its talent defaults on login, talent changes, and group changes.
 *
 * Big boss: an elite, rare elite, boss, or rare of at least BigBossLevel with more than BigBossMinHealth maximum health; a big boss also counts as elite for every elite rule.
 * Every variant (TofuDailiesBaseStrategy): unholy presence always; Mind Freeze on interruptible casts; at DefensiveHealthPct or below Anti-Magic Shell under magic pressure, else Icebound Fortitude; at DeathPactHealthPct or below Raise Dead (when no ghoul is up) and Death Pact; Horn of Winter on cooldown in combat; no Bone Shield (stock "nc" keeps trying it); a rune spell that cannot be cast for lack of its rune casts Blood Tap first when that covers the shortfall (combat only); in grind mode (the stock "grind" non-combat strategy, set by the master) Death Grip, Dark Command, or Icy Touch on a quest target out of melee range.
 * dailies frost: big boss Army of the Dead first, then (once it is on cooldown) trinkets, the bot's own racial (Blood Fury or Berserking, whichever it knows), Unbreakable Armor, then the boss rules; elite pack (an elite target with 3+ elites within 8 yards of it, the target included) Death and Decay, then Howling Blast; boss (elite, BigBossLevel or below) Rune Strike, Icy Touch and Plague Strike when a disease is missing or has 3 s or less left (with Glyph of Disease and both up, Pestilence refreshes them instead), Pestilence in place of Blood Strike while 2+ adds in combat are next to the boss and one lacks the diseases or has one about to expire (radius from the spell, Glyph of Pestilence included), Blood Strike, Death Strike, Frost Strike; aoe (no elite target, 3+ enemies within 8 yards of it) Howling Blast, then Death and Decay, then the single-target rules; single target Plague Strike, Blood Strike, Icy Touch, Frost Strike in melee range, and Death Coil or Icy Touch while running in.
 * dailies frost also casts Deathchill right before Howling Blast (only there).
 * dailies unholy: the frost rules with Anti-Magic Zone in place of Unbreakable Armor (cast once in melee range of a big boss after Army of the Dead, with Empower Rune Weapon first when no Unholy or Death rune is ready), Death Coil in place of Frost Strike, and no Deathchill or Howling Blast; aoe picks the enemy with the most health in the pack (the group kills the others first), puts Icy Touch and Plague Strike on it without changing the bot's target, spreads them with Pestilence, then Death and Decay, then the single-target rules on the group's target.
 * dailies unholy on a boss or big boss: with 2+ adds in combat within the Pestilence radius of it, Icy Touch and Plague Strike on the boss while a disease is missing, then Pestilence while an add lacks one, ahead of the rest of the boss rotation; a disease on the boss with 3 s or less left is recast, or refreshed with Pestilence when the bot has Glyph of Disease and both are up. Its Pestilence radius comes from the spell (Glyph of Pestilence included).
 * Offtank (dailies unholy only): while the bot's master is dead, one Unholy dailies bot of the group (the first in group order) swaps to the stock "tank" and "tank assist" strategies in Frost Presence, says so in party chat, and goes back to dailies unholy when the master is alive again. "dailies offtank" adds Stoneform at the takeover, Horn of Winter on cooldown, Icy Touch and Plague Strike kept up (recast at 3 s or less), Pestilence onto adds lacking them, and Death Strike as the main strike while both diseases are up and the runes are ready.
 * Buffs (Commanding Shout, Mark or Gift of the Wild, Thorns, Horn of Winter) only in combat; BotBuffs.cpp also caps the group buffs at one cast per target per fight.
 * dailies assist class rules: warriors keep Commanding Shout up (never Battle Shout) and Sunder Armor at 5 stacks on a big boss; Balance druids keep Mark or Gift of the Wild on the group and Thorns on tanks (playerbots tanks and Unholy dailies death knights); Feral druids (whom stock never gives "cure") remove poisons and curses from the group out of combat only, shifting to caster form first, but never in Prowl, mounted, or in Travel, Aquatic, or a flight form; rogues never stealth.
 * Group lock: Mind Freeze, Death Grip, and Dark Command on a target are skipped by a dailies bot when another dailies bot of the same group used one of them on that target moments before.
 *
 * No playerbots file is edited. The death knight strategies, triggers, and actions are registered into the death knight registry, and the toggles, "dailies assist" (with the quest target, engage, and opener triggers and actions), and "passive follow" into all ten class registries, on the first world tick, as bot spells and bot questing do, and "+tofu dailies toggle" is appended to CombatStrategies and NonCombatStrategies every tick.
 */

#include "Config.h"
#include "CellImpl.h"
#include "Creature.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "LootMgr.h"
#include "MoveSpline.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "DBCStores.h"

#include "Action.h"
#include "AiFactory.h"
#include "AttackAction.h"
#include "MovementActions.h"
#include "Multiplier.h"
#include "ChatCommandTrigger.h"
#include "Event.h"
#include "GenericSpellActions.h"
#include "MeleeCombatStrategy.h"
#include "NamedObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Strategy.h"
#include "TargetValue.h"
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

#include "BotDailiesCommon.h"
#include "BotPassiveFollow.h"
#include "BotGathering.h"
#include "BotToggles.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    // ---------------------------------------------------------------- names

    std::string const TOGGLE = "dailies";                       // stored toggle and whisper command
    std::string const PASSIVE_TOGGLE = "passive follow";        // stored toggle and whisper command of passive follow (BotPassiveFollow.cpp)
    std::string const TOGGLE_STRATEGY = "tofu dailies toggle";  // always present: the command and the re-apply check
    std::string const TOGGLE_ENTRY = "+" + TOGGLE_STRATEGY;
    std::string const NC_STRATEGY = "dailies nc";
    std::string const ASSIST_STRATEGY = "dailies assist";      // every dailies bot without a death knight variant, both engines
    std::string const OFFTANK_STRATEGY = "dailies offtank";      // combat, while the bot tanks for its dead master

    std::string const ACT_TOGGLE = "tofu dailies toggle";
    std::string const ACT_PASSIVE_TOGGLE = "tofu passive follow toggle";
    std::string const SYNC = "tofu dailies sync";
    std::string const OFFTANK_CHECK = "tofu dailies offtank check";

    // Triggers
    std::string const T_PRESENCE = "tofu dailies presence";
    std::string const T_DEATH_PACT = "tofu dailies death pact";
    std::string const T_DEFENSIVE = "tofu dailies defensive";
    std::string const T_GRIND_PULL = "tofu dailies grind pull";
    std::string const T_QUEST_TARGET = "tofu dailies quest target";
    std::string const T_OPENER = "tofu dailies opener";
    std::string const T_RUNNING = "tofu dailies running in";
    std::string const T_SINGLE = "tofu dailies single";
    std::string const T_AOE = "tofu dailies aoe";
    std::string const T_ELITE = "tofu dailies elite";
    std::string const T_ELITE_FEVER = "tofu dailies elite no frost fever";
    std::string const T_ELITE_PLAGUE = "tofu dailies elite no blood plague";
    std::string const T_RUNE_STRIKE = "tofu dailies elite rune strike";
    std::string const T_PEST_SPREAD = "tofu dailies pestilence spread";
    std::string const T_PEST_REFRESH = "tofu dailies pestilence refresh";
    std::string const T_FROST_PEST_SPREAD = "tofu dailies frost pestilence spread";
    std::string const T_FROST_PEST_REFRESH = "tofu dailies frost pestilence refresh";
    std::string const T_ELITE_FEVER_EXPIRING = "tofu dailies elite fever expiring";
    std::string const T_ELITE_PLAGUE_EXPIRING = "tofu dailies elite plague expiring";
    std::string const T_ELITE_GLYPH_REFRESH = "tofu dailies elite glyph refresh";
    std::string const T_PACK_FEVER = "tofu dailies boss pack no frost fever";
    std::string const T_PACK_PLAGUE = "tofu dailies boss pack no blood plague";
    std::string const T_PACK_PEST = "tofu dailies boss pack pestilence";
    std::string const T_BIG_BOSS = "tofu dailies big boss";
    std::string const T_TANK_PRESENCE = "tofu dailies tank presence";
    std::string const T_SPREAD_FEVER = "tofu dailies spread no frost fever";
    std::string const T_SPREAD_PLAGUE = "tofu dailies spread no blood plague";
    std::string const T_SPREAD_PEST = "tofu dailies spread pestilence";
    std::string const T_BIG_BOSS_COOLDOWNS = "tofu dailies big boss cooldowns";
    std::string const T_AMZ = "tofu dailies anti-magic zone";
    std::string const T_ELITE_AOE = "tofu dailies elite aoe";
    std::string const T_HORN = "tofu dailies horn of winter";
    std::string const T_OT_STONEFORM = "tofu dailies offtank stoneform";
    std::string const T_OT_FEVER = "tofu dailies offtank frost fever";
    std::string const T_OT_PLAGUE = "tofu dailies offtank blood plague";
    std::string const T_OT_PEST = "tofu dailies offtank pestilence";
    std::string const T_OT_DEATH_STRIKE = "tofu dailies offtank death strike";
    std::string const T_COMMANDING = "tofu dailies commanding shout";
    std::string const T_SUNDER = "tofu dailies big boss sunder";
    std::string const T_THORNS = "tofu dailies thorns on tank";
    std::string const T_STEALTHED = "tofu dailies stealthed";
    std::string const T_FERAL_POISON = "tofu dailies feral cure poison";
    std::string const T_FERAL_CURSE = "tofu dailies feral remove curse";

    // Actions of this module (stock actions are used by their stock names)
    std::string const A_MIND_FREEZE = "tofu mind freeze";
    std::string const A_DEATH_GRIP = "tofu death grip";
    std::string const A_DARK_COMMAND = "tofu dark command";
    std::string const A_DEATHCHILL = "tofu deathchill";
    std::string const A_RAISE_DEAD = "tofu raise dead";
    std::string const A_DEATH_PACT = "tofu death pact";
    std::string const A_AMS = "tofu anti magic shell";
    std::string const A_IBF = "tofu icebound fortitude";
    std::string const A_ENGAGE = "tofu dailies engage";
    std::string const A_OPENER = "tofu dailies opener";
    std::string const A_BLOOD_TAP_PREFIX = "tofu blood tap:";
    std::string const A_AMZ = "tofu anti magic zone";
    std::string const A_SPREAD_PREFIX = "tofu spread:";          // a disease spell cast on the spread target, not the current target
    std::string const A_REACH_SPREAD = "tofu dailies reach spread";
    std::string const A_ERW_FOR_AMZ = "tofu empower rune weapon for amz";
    std::string const A_THORNS = "tofu dailies thorns";
    std::string const A_UNSTEALTH = "tofu dailies unstealth";
    std::string const A_FERAL_ABOLISH = "tofu dailies abolish poison on party";
    std::string const A_FERAL_CURE_POISON = "tofu dailies cure poison on party";
    std::string const A_FERAL_CURSE = "tofu dailies remove curse on party";

    // Multipliers
    std::string const M_DEATH_KNIGHT = "tofu dailies death knight";
    std::string const M_ASSIST = "tofu dailies assist";

    // Spells the unholy aoe casts on the spread target.
    std::vector<std::string> const SPREAD_SPELLS = { "icy touch", "plague strike", "pestilence" };

    // Rune spells that fall back to Blood Tap.
    std::vector<std::string> const RUNE_SPELLS = { "icy touch", "plague strike", "blood strike", "death strike", "pestilence", "howling blast", "death and decay" };

    // Stock death knight spec strategies a variant replaces.
    std::vector<std::string> const STOCK_SPEC_STRATEGIES = { "blood", "tank", "frost", "frost aoe", "unholy", "unholy aoe" };

    struct Variant
    {
        uint8 tab;
        char const* strategy;
    };

    // One row per built variant. A new variant is a strategy class plus a row here.
    std::vector<Variant> const VARIANTS = { { DEATH_KNIGHT_TAB_FROST, "dailies frost" }, { DEATH_KNIGHT_TAB_UNHOLY, "dailies unholy" } };

    // The stock strategies a tree gets back when dailies goes off.
    char const* StockRestore(uint8 tab)
    {
        switch (tab)
        {
            case DEATH_KNIGHT_TAB_BLOOD: return "+blood";
            case DEATH_KNIGHT_TAB_FROST: return "+frost,+frost aoe";
            default: return "+unholy,+unholy aoe";
        }
    }

    constexpr uint32 SYNC_INTERVAL_MS = 2000;
    constexpr uint32 QUEST_TARGET_INTERVAL_MS = 1000;
    constexpr uint32 INTERRUPT_LOCK_MS = 1500;
    constexpr uint32 PULL_LOCK_MS = 3000;
    constexpr float AOE_RANGE = 8.0f;
    constexpr uint32 AOE_COUNT = 3;
    constexpr float PESTILENCE_RADIUS = 10.0f;
    constexpr int32 DISEASE_EXPIRING_MS = 3000;
    constexpr uint32 SPELL_GLYPH_OF_DISEASE = 63334;   // Pestilence refreshes the caster's diseases on its primary target (core spell_dk_pestilence)
    constexpr uint32 BOSS_PESTILENCE_MIN_ADDS = 2;     // frost boss modes spread only with this many adds in combat next to the boss
    constexpr float RUNNING_IN_MAX_RANGE = 30.0f;
    constexpr uint32 STONEFORM_WINDOW_MS = 10000;       // Stoneform only this long after an offtank takeover
    constexpr float THORNS_RANGE = 30.0f;
    constexpr uint32 COMMANDING_SHOUT_RAGE = 100;      // 10 rage (power units of 0.1)
    constexpr uint32 SUNDER_RAGE = 150;                // 15 rage
    constexpr uint8 SUNDER_MAX_STACKS = 5;
    constexpr int32 SUNDER_REFRESH_MS = 6000;

    // ---------------------------------------------------------------- settings

    struct Settings
    {
        bool enable = false;
        uint32 bigBossLevel = 78;
        uint32 bigBossMinHealth = 300000;
        float questTargetRange = 40.0f;
        float defensiveHealthPct = 50.0f;
        float deathPactHealthPct = 20.0f;
    };

    Settings settings;

    void LoadSettings()
    {
        Settings s;
        s.enable = sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Dailies.Enable", false);
        s.bigBossLevel = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Dailies.BigBossLevel", 78);
        s.bigBossMinHealth = sConfigMgr->GetOption<uint32>("TofuBotsAdjustments.Dailies.BigBossMinHealth", 300000);
        s.questTargetRange = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Dailies.QuestTargetRange", 40.0f);
        s.defensiveHealthPct = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Dailies.DefensiveHealthPct", 50.0f);
        s.deathPactHealthPct = sConfigMgr->GetOption<float>("TofuBotsAdjustments.Dailies.DeathPactHealthPct", 20.0f);
        settings = s;
        TofuBots::PassiveFollow::Configure(sConfigMgr->GetOption<bool>("TofuBotsAdjustments.Mount.Log", false, false));
    }

    // ---------------------------------------------------------------- helpers

    // A player's own bot: an altbot or class bot, or an autonomous alt while grouped with its player. Random bots and selfbots never run dailies.
    bool IsEligibleBot(Player* bot)
    {
        return TofuBots::IsOwnBot(bot);
    }

    Unit* CurrentTarget(PlayerbotAI* botAI)
    {
        return botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    }

    uint32 SpellIdOf(PlayerbotAI* botAI, std::string const& name)
    {
        return botAI->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
    }

    uint32 RankOf(Unit* unit)
    {
        Creature* creature = unit ? unit->ToCreature() : nullptr;
        if (!creature || !creature->GetCreatureTemplate())
            return CREATURE_ELITE_NORMAL;
        return creature->GetCreatureTemplate()->rank;
    }

    // An elite, rare elite, boss, or rare of at least BigBossLevel with more than BigBossMinHealth maximum health (after any scaling, as the server reports it).
    bool IsBigBoss(Unit* unit)
    {
        if (!unit || !unit->ToCreature())
            return false;
        uint32 const rank = RankOf(unit);
        if (rank == CREATURE_ELITE_NORMAL)
            return false;
        return unit->GetLevel() >= settings.bigBossLevel && unit->GetMaxHealth() > settings.bigBossMinHealth;
    }

    // Elite, rare elite, or boss rank, or a big boss (a big rare counts). A plain rare is not elite.
    bool IsElite(Unit* unit)
    {
        uint32 const rank = RankOf(unit);
        if (rank == CREATURE_ELITE_ELITE || rank == CREATURE_ELITE_RAREELITE || rank == CREATURE_ELITE_WORLDBOSS)
            return true;
        return IsBigBoss(unit);
    }

    // The spell is known and off cooldown.
    bool SpellReady(PlayerbotAI* botAI, Player* bot, std::string const& name)
    {
        uint32 const spellId = SpellIdOf(botAI, name);
        return spellId && !bot->GetSpellHistory()->HasCooldown(spellId);
    }

    // Army of the Dead has been cast (on cooldown) or the bot does not know it.
    bool ArmyDone(PlayerbotAI* botAI, Player* bot)
    {
        uint32 const spellId = SpellIdOf(botAI, "army of the dead");
        return !spellId || bot->GetSpellHistory()->HasCooldown(spellId);
    }

    // A ready Unholy or Death rune.
    bool UnholyRuneReady(Player* bot)
    {
        for (uint8 i = 0; i < MAX_RUNES; ++i)
        {
            RuneType const rune = bot->GetCurrentRune(i);
            if ((rune == RUNE_UNHOLY || rune == RUNE_DEATH) && bot->GetRuneCooldown(i) == 0)
                return true;
        }
        return false;
    }

    // ---------------------------------------------------------------- offtank takeover times

    std::mutex takeoverLock;
    std::unordered_map<uint64, uint32> takeovers;   // raw bot GUID to getMSTime of its last offtank takeover

    void NoteTakeover(Player* bot)
    {
        std::lock_guard<std::mutex> guard(takeoverLock);
        uint32 const now = getMSTime();
        if (takeovers.size() > 256)
            for (auto it = takeovers.begin(); it != takeovers.end();)
                it = getMSTimeDiff(it->second, now) >= STONEFORM_WINDOW_MS ? takeovers.erase(it) : std::next(it);
        takeovers[bot->GetGUID().GetRawValue()] = now;
    }

    bool TookOverRecently(Player* bot)
    {
        std::lock_guard<std::mutex> guard(takeoverLock);
        auto it = takeovers.find(bot->GetGUID().GetRawValue());
        return it != takeovers.end() && getMSTimeDiff(it->second, getMSTime()) < STONEFORM_WINDOW_MS;
    }

    // Big boss mode for passive follow (TofuBots::Dailies::InBigBossFight).
    constexpr float BIG_BOSS_RANGE = 100.0f;
    constexpr uint32 BIG_BOSS_CACHE_MS = 500;

    std::mutex bigBossLock;
    std::unordered_map<uint64, std::pair<uint32, bool>> bigBossCache;   // raw bot GUID to (getMSTime of the check, result)

    bool FightsBigBoss(Unit* unit)
    {
        Unit* victim = unit->GetVictim();
        if (victim && victim->IsAlive() && IsBigBoss(victim))
            return true;
        for (Unit* attacker : unit->getAttackers())
            if (attacker && attacker->IsAlive() && IsBigBoss(attacker))
                return true;
        return false;
    }

    bool CheckBigBossFight(Player* bot)
    {
        if (FightsBigBoss(bot))
            return true;
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
            if (Player* master = botAI->GetMaster())
                if (master != bot && master->IsInWorld() && master->IsInMap(bot) && bot->IsWithinDistInMap(master, BIG_BOSS_RANGE) && FightsBigBoss(master))
                    return true;
        Group* group = bot->GetGroup();
        if (!group)
            return false;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == bot || !member->IsInWorld() || !member->IsInMap(bot) || !bot->IsWithinDistInMap(member, BIG_BOSS_RANGE))
                continue;
            if (FightsBigBoss(member))
                return true;
        }
        return false;
    }

    // Unholy aoe: the enemy with the most current health within the aoe range of a non-elite current target (the target included), while the pack is big enough for aoe. The group kills the current target first, so diseases spread from the last one to die.
    Unit* FindSpreadTarget(Player* bot, PlayerbotAI* botAI)
    {
        Unit* target = CurrentTarget(botAI);
        if (!target || !target->IsAlive() || IsElite(target) || !HasEnoughAoeTargets(botAI, target->GetPosition(), AOE_RANGE, AOE_COUNT))
            return nullptr;

        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(target, bot, AOE_RANGE);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(target, units, check);
        Cell::VisitObjects(target, searcher, AOE_RANGE);

        Unit* best = target;
        for (Unit* unit : units)
            if (unit->IsAlive() && unit->IsInCombat() && bot->IsValidAttackTarget(unit) && bot->IsWithinLOSInMap(unit) && unit->GetHealth() > best->GetHealth())
                best = unit;
        return best;
    }

    // Within the spell's range and in line of sight. Stock CanCastSpell treats out of range as castable, so range is checked here.
    bool InSpellRange(Player* bot, PlayerbotAI* botAI, std::string const& spell, Unit* target)
    {
        if (!target || !target->IsInWorld() || target->GetMapId() != bot->GetMapId())
            return false;
        uint32 const spellId = SpellIdOf(botAI, spell);
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info)
            return false;
        float const range = info->GetMaxRange(false, bot);
        if (range <= NOMINAL_MELEE_RANGE)
            return bot->IsWithinMeleeRange(target);
        return bot->GetDistance(target) <= range && bot->IsWithinLOSInMap(target);
    }

    bool IsMovingNow(Player* bot)
    {
        return bot->isMoving() || !bot->movespline->Finalized();
    }

    bool GrindOn(PlayerbotAI* botAI)
    {
        return botAI->HasStrategy("grind", BOT_STATE_NON_COMBAT);
    }

    bool HasOwnDisease(PlayerbotAI* botAI, std::string const& disease, Unit* unit)
    {
        return botAI->GetAura(disease, unit, true) != nullptr;
    }

    // Kill credit still short of the required count, or quest loot for the bot, in any incomplete quest of the bot's log.
    bool NeededForQuest(Player* bot, Unit* unit)
    {
        Creature* creature = unit ? unit->ToCreature() : nullptr;
        if (!creature || !creature->GetCreatureTemplate())
            return false;
        CreatureTemplate const* tmpl = creature->GetCreatureTemplate();

        for (auto const& entry : bot->getQuestStatusMap())
        {
            if (entry.second.Status != QUEST_STATUS_INCOMPLETE)
                continue;
            Quest const* quest = sObjectMgr->GetQuestTemplate(entry.first);
            if (!quest)
                continue;
            for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
            {
                int32 const required = quest->RequiredNpcOrGo[i];
                if (required <= 0 || entry.second.CreatureOrGOCount[i] >= quest->RequiredNpcOrGoCount[i])
                    continue;
                uint32 const needed = uint32(required);
                if (needed == tmpl->Entry)
                    return true;
                for (uint8 k = 0; k < MAX_KILL_CREDIT; ++k)
                    if (tmpl->KillCredit[k] && tmpl->KillCredit[k] == needed)
                        return true;
            }
        }

        return tmpl->lootid && LootTemplates_Creature.HaveQuestLootForPlayer(tmpl->lootid, bot);
    }

    // The nearest living, attackable, quest-related creature within QuestTargetRange of the master (of the bot when it has no master on its map), in the bot's line of sight and not tapped by someone outside its group. Elites count.
    Unit* FindQuestTarget(Player* bot, PlayerbotAI* botAI)
    {
        WorldObject* center = bot;
        if (Player* master = botAI->GetMaster())
            if (master != bot && master->IsInWorld() && master->IsInMap(bot))
                center = master;

        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(center, bot, settings.questTargetRange);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(center, units, check);
        Cell::VisitObjects(center, searcher, settings.questTargetRange);

        Unit* best = nullptr;
        float bestDistance = 0.0f;
        for (Unit* unit : units)
        {
            Creature* creature = unit->ToCreature();
            if (!creature || !creature->IsAlive() || creature->IsInEvadeMode() || !bot->IsValidAttackTarget(creature))
                continue;
            if (creature->hasLootRecipient() && !creature->isTappedBy(bot))
                continue;
            if (!bot->IsWithinLOSInMap(creature) || !NeededForQuest(bot, creature))
                continue;
            float const distance = bot->GetDistance(creature);
            if (!best || distance < bestDistance)
            {
                best = creature;
                bestDistance = distance;
            }
        }
        return best;
    }

    // An enemy casting a non-physical spell at the bot, or a non-physical damage-over-time effect on the bot from an enemy.
    bool HasMagicPressure(Player* bot)
    {
        for (Unit* attacker : bot->getAttackers())
        {
            if (!attacker)
                continue;
            for (CurrentSpellTypes type : { CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL })
            {
                Spell* spell = attacker->GetCurrentSpell(type);
                if (!spell || !spell->GetSpellInfo())
                    continue;
                if (spell->m_targets.GetUnitTarget() == bot && (spell->GetSpellInfo()->GetSchoolMask() & ~SPELL_SCHOOL_MASK_NORMAL))
                    return true;
            }
        }
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE))
        {
            Unit* caster = effect->GetCaster();
            if (caster && caster->IsHostileTo(bot) && (effect->GetSpellInfo()->GetSchoolMask() & ~SPELL_SCHOOL_MASK_NORMAL))
                return true;
        }
        return false;
    }

    // True when the spell cannot be paid with the ready runes, Blood Tap would cover it (one rune short, and a blood rune is recharging), and Blood Tap is ready. Mirrors Spell::CheckRuneCost without spell mods.
    bool BloodTapCovers(Player* bot, PlayerbotAI* botAI, std::string const& spell)
    {
        uint32 const spellId = SpellIdOf(botAI, spell);
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info || info->PowerType != POWER_RUNE || !info->RuneCostID)
            return false;
        SpellRuneCostEntry const* cost = sSpellRuneCostStore.LookupEntry(info->RuneCostID);
        if (!cost || cost->NoRuneCost())
            return false;

        int32 need[NUM_RUNE_TYPES] = { int32(cost->RuneCost[0]), int32(cost->RuneCost[1]), int32(cost->RuneCost[2]), 0 };
        int32 readyDeath = 0;
        bool bloodRecharging = false;
        for (uint8 i = 0; i < MAX_RUNES; ++i)
        {
            RuneType const rune = bot->GetCurrentRune(i);
            bool const ready = bot->GetRuneCooldown(i) == 0;
            if (rune == RUNE_DEATH)
            {
                if (ready)
                    ++readyDeath;
                continue;
            }
            if (ready && need[rune] > 0)
                --need[rune];
            if (!ready && rune == RUNE_BLOOD)
                bloodRecharging = true;
        }
        int32 const shortfall = need[RUNE_BLOOD] + need[RUNE_UNHOLY] + need[RUNE_FROST];
        return bloodRecharging && shortfall == readyDeath + 1;
    }

    // The spell's rune cost is covered by the ready runes (ready Death runes fill any type). Mirrors Spell::CheckRuneCost without spell mods.
    bool RunesCover(Player* bot, PlayerbotAI* botAI, std::string const& spell)
    {
        uint32 const spellId = SpellIdOf(botAI, spell);
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info || info->PowerType != POWER_RUNE || !info->RuneCostID)
            return info != nullptr;
        SpellRuneCostEntry const* cost = sSpellRuneCostStore.LookupEntry(info->RuneCostID);
        if (!cost || cost->NoRuneCost())
            return true;

        int32 need[NUM_RUNE_TYPES] = { int32(cost->RuneCost[0]), int32(cost->RuneCost[1]), int32(cost->RuneCost[2]), 0 };
        int32 readyDeath = 0;
        for (uint8 i = 0; i < MAX_RUNES; ++i)
        {
            if (bot->GetRuneCooldown(i) != 0)
                continue;
            RuneType const rune = bot->GetCurrentRune(i);
            if (rune == RUNE_DEATH)
                ++readyDeath;
            else if (need[rune] > 0)
                --need[rune];
        }
        return need[RUNE_BLOOD] + need[RUNE_UNHOLY] + need[RUNE_FROST] <= readyDeath;
    }

    // ---------------------------------------------------------------- group lock

    enum class LockKind : uint8
    {
        Interrupt = 0,
        Pull = 1
    };

    std::mutex lockMutex;
    std::map<std::tuple<uint64, uint64, uint8>, uint32> locks;   // (group or bot, target, kind) -> expiry (getMSTime)

    uint64 LockOwner(Player* bot)
    {
        if (Group* group = bot->GetGroup())
            return group->GetGUID().GetRawValue();
        return bot->GetGUID().GetRawValue();
    }

    bool IsLocked(Player* bot, Unit* target, LockKind kind)
    {
        if (!target)
            return false;
        std::lock_guard<std::mutex> guard(lockMutex);
        auto itr = locks.find({ LockOwner(bot), target->GetGUID().GetRawValue(), uint8(kind) });
        return itr != locks.end() && int32(itr->second - getMSTime()) > 0;
    }

    void Lock(Player* bot, Unit* target, LockKind kind, uint32 durationMs)
    {
        if (!target)
            return;
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(lockMutex);
        if (locks.size() > 256)
            for (auto itr = locks.begin(); itr != locks.end();)
                itr = int32(itr->second - now) <= 0 ? locks.erase(itr) : std::next(itr);
        locks[{ LockOwner(bot), target->GetGUID().GetRawValue(), uint8(kind) }] = now + durationMs;
    }

    // ---------------------------------------------------------------- strategy membership

    Variant const* VariantFor(Player* bot)
    {
        uint8 const tab = AiFactory::GetPlayerSpecTab(bot);
        for (Variant const& variant : VARIANTS)
            if (variant.tab == tab)
                return &variant;
        return nullptr;
    }

    bool HasAnyVariant(PlayerbotAI* botAI)
    {
        for (Variant const& variant : VARIANTS)
            if (botAI->HasStrategy(variant.strategy, BOT_STATE_COMBAT))
                return true;
        return false;
    }

    bool IsUnholyDailies(Player* bot)
    {
        Variant const* variant = VariantFor(bot);
        return variant && variant->tab == DEATH_KNIGHT_TAB_UNHOLY;
    }

    bool InOfftankMode(PlayerbotAI* botAI)
    {
        return botAI->HasStrategy(OFFTANK_STRATEGY, BOT_STATE_COMBAT);
    }

    // The bot's master is dead (or a ghost), in the bot's group and on its map, and the bot is the first living Unholy dailies bot of that master in group order. Only that one bot tanks.
    bool WantsOfftank(Player* bot, PlayerbotAI* botAI)
    {
        if (!settings.enable || !bot->IsAlive())
            return false;
        Player* master = botAI->GetMaster();
        Group* group = bot->GetGroup();
        if (!master || master == bot || !group || master->GetGroup() != group || !master->IsInMap(bot) || master->IsAlive())
            return false;

        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || !member->IsInWorld() || !member->IsInMap(bot) || !member->IsAlive() || member->getClass() != CLASS_DEATH_KNIGHT)
                continue;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            if (!memberAI || memberAI->GetMaster() != master || !IsEligibleBot(member))
                continue;
            if (!TofuBots::Toggles::IsOn(member->GetGUID().GetCounter(), TOGGLE) || !IsUnholyDailies(member))
                continue;
            return member == bot;
        }
        return false;
    }

    std::string StockSpecRemovals(bool keepTank)
    {
        std::string change;
        for (std::string const& name : STOCK_SPEC_STRATEGIES)
            if (!keepTank || name != "tank")
                change += "-" + name + ",";
        return change;
    }

    // What the dailies toggle runs on this bot.
    enum class DailiesMode
    {
        DeathKnightVariant, // a death knight whose tree has a variant
        Assist              // everyone else: stock spec strategies plus "dailies assist"
    };

    DailiesMode ModeFor(Player* bot)
    {
        if (bot->getClass() == CLASS_DEATH_KNIGHT && VariantFor(bot))
            return DailiesMode::DeathKnightVariant;
        return DailiesMode::Assist;
    }

    bool DailiesActive(Player* bot)
    {
        return settings.enable && IsEligibleBot(bot) && TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), TOGGLE);
    }

    // Passive follow: its own toggle, exclusive with dailies (dailies wins if both are somehow on).
    bool PassiveActive(Player* bot)
    {
        return settings.enable && IsEligibleBot(bot) && !DailiesActive(bot) && TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), PASSIVE_TOGGLE);
    }

    // The death knight part: the variant of its tree in place of the stock spec strategies while on (the stock tank strategies while an Unholy bot tanks for its dead master), the stock strategies back while off. With dryRun nothing changes. Returns true when something does (or would).
    bool ApplyDeathKnight(Player* bot, PlayerbotAI* botAI, bool dryRun)
    {
        bool const on = bot->getClass() == CLASS_DEATH_KNIGHT && DailiesActive(bot);
        Variant const* variant = on ? VariantFor(bot) : nullptr;
        bool const wasTank = InOfftankMode(botAI);

        if (variant)
        {
            bool const tank = variant->tab == DEATH_KNIGHT_TAB_UNHOLY && WantsOfftank(bot, botAI);
            bool needCombat = false;
            bool needNonCombat = !botAI->HasStrategy(NC_STRATEGY, BOT_STATE_NON_COMBAT);

            if (tank)
            {
                needCombat = !wasTank || !botAI->HasStrategy("tank", BOT_STATE_COMBAT) || !botAI->HasStrategy("tank assist", BOT_STATE_COMBAT) || botAI->HasStrategy("dps assist", BOT_STATE_COMBAT) || HasAnyVariant(botAI);
                for (std::string const& name : STOCK_SPEC_STRATEGIES)
                    if (name != "tank" && botAI->HasStrategy(name, BOT_STATE_COMBAT))
                        needCombat = true;
                needNonCombat = needNonCombat || !botAI->HasStrategy("tank assist", BOT_STATE_NON_COMBAT) || botAI->HasStrategy("dps assist", BOT_STATE_NON_COMBAT);
            }
            else
            {
                needCombat = wasTank || !botAI->HasStrategy(variant->strategy, BOT_STATE_COMBAT);
                for (std::string const& name : STOCK_SPEC_STRATEGIES)
                    if (botAI->HasStrategy(name, BOT_STATE_COMBAT))
                        needCombat = true;
                for (Variant const& other : VARIANTS)
                    if (&other != variant && botAI->HasStrategy(other.strategy, BOT_STATE_COMBAT))
                        needCombat = true;
                needNonCombat = needNonCombat || botAI->HasStrategy("tank assist", BOT_STATE_NON_COMBAT);
            }
            if (dryRun || (!needCombat && !needNonCombat))
                return needCombat || needNonCombat;

            if (needCombat)
            {
                std::string change;
                for (Variant const& other : VARIANTS)
                    if (tank || &other != variant)
                        change += "-" + std::string(other.strategy) + ",";
                if (tank)
                    change += StockSpecRemovals(true) + "-dps assist,+tank,+tank assist,+" + OFFTANK_STRATEGY;
                else
                    change += StockSpecRemovals(false) + (wasTank ? "-tank assist,-" + OFFTANK_STRATEGY + ",+dps assist," : std::string()) + "+" + std::string(variant->strategy);
                botAI->ChangeStrategy(change, BOT_STATE_COMBAT);
            }
            if (needNonCombat)
                botAI->ChangeStrategy("+" + NC_STRATEGY + (tank ? ",-dps assist,+tank assist" : ",-tank assist,+dps assist"), BOT_STATE_NON_COMBAT);

            if (tank && !wasTank)
            {
                NoteTakeover(bot);
                botAI->SayToParty("I'm tanking until " + botAI->GetMaster()->GetName() + " is back up.");
            }
            else if (!tank && wasTank && bot->IsAlive())
                botAI->SayToParty("Back to DPS.");
            return true;
        }

        bool const hasCombat = HasAnyVariant(botAI) || wasTank;
        bool const hasNonCombat = botAI->HasStrategy(NC_STRATEGY, BOT_STATE_NON_COMBAT);
        if (dryRun || (!hasCombat && !hasNonCombat))
            return hasCombat || hasNonCombat;

        if (hasCombat)
        {
            std::string change;
            for (Variant const& other : VARIANTS)
                change += "-" + std::string(other.strategy) + ",";
            if (wasTank)
                change += "-" + OFFTANK_STRATEGY + ",-tank,-tank assist,+dps assist,";
            change += StockRestore(AiFactory::GetPlayerSpecTab(bot));
            botAI->ChangeStrategy(change, BOT_STATE_COMBAT);
        }
        if (hasNonCombat)
            botAI->ChangeStrategy("-" + NC_STRATEGY, BOT_STATE_NON_COMBAT);
        if (wasTank)
            botAI->ChangeStrategy("-tank assist,+dps assist", BOT_STATE_NON_COMBAT);
        return true;
    }

    // Adds a strategy to both engines when want, removes it from both otherwise. With dryRun nothing changes. Returns true when something does (or would).
    bool ApplyBothEngines(PlayerbotAI* botAI, std::string const& name, bool want, bool dryRun)
    {
        bool const changeCombat = botAI->HasStrategy(name, BOT_STATE_COMBAT) != want;
        bool const changeNonCombat = botAI->HasStrategy(name, BOT_STATE_NON_COMBAT) != want;
        if (dryRun || (!changeCombat && !changeNonCombat))
            return changeCombat || changeNonCombat;

        std::string const change = (want ? "+" : "-") + name;
        if (changeCombat)
            botAI->ChangeStrategy(change, BOT_STATE_COMBAT);
        if (changeNonCombat)
            botAI->ChangeStrategy(change, BOT_STATE_NON_COMBAT);
        return true;
    }

    // The assist part: "dailies assist" in both engines while dailies is on and the mode is Assist, gone otherwise (also after a respec into a variant tree).
    bool ApplyAssist(Player* bot, PlayerbotAI* botAI, bool dryRun)
    {
        bool const want = DailiesActive(bot) && ModeFor(bot) == DailiesMode::Assist;
        return ApplyBothEngines(botAI, ASSIST_STRATEGY, want, dryRun);
    }

    // The passive follow part: "passive follow" in both engines while its toggle is on (and dailies is off), gone otherwise.
    bool ApplyPassive(Player* bot, PlayerbotAI* botAI, bool dryRun)
    {
        return ApplyBothEngines(botAI, TofuBots::PassiveFollow::STRATEGY, PassiveActive(bot), dryRun);
    }

    // Brings the bot's strategies in line with its toggle (see the top of the file). With dryRun nothing changes. Returns true when something does (or would).
    bool ApplyDailies(Player* bot, PlayerbotAI* botAI, bool dryRun)
    {
        bool const deathKnight = ApplyDeathKnight(bot, botAI, dryRun);
        if (dryRun && deathKnight)
            return true;
        bool const assist = ApplyAssist(bot, botAI, dryRun);
        if (dryRun && assist)
            return true;
        bool const passive = ApplyPassive(bot, botAI, dryRun);
        return deathKnight || assist || passive;
    }

    // ---------------------------------------------------------------- triggers

    using Predicate = std::function<bool(PlayerbotAI*, Player*)>;

    class TofuDailiesTrigger : public Trigger
    {
    public:
        TofuDailiesTrigger(PlayerbotAI* botAI, std::string const& name, Predicate predicate, int32 interval = 1)
            : Trigger(botAI, name, interval), predicate(std::move(predicate)) {}

        bool IsActive() override { return bot && predicate(botAI, bot); }

    private:
        Predicate predicate;
    };

    bool PresenceMissing(PlayerbotAI* botAI, Player* bot)
    {
        return !InOfftankMode(botAI) && botAI->HasSpell("unholy presence") && !botAI->HasAura("unholy presence", bot);
    }

    bool TankPresenceMissing(PlayerbotAI* botAI, Player* bot)
    {
        return InOfftankMode(botAI) && botAI->HasSpell("frost presence") && !botAI->HasAura("frost presence", bot);
    }

    // Checked every tick so that the takeover follows the master's death at once: an Unholy dailies bot whose tank mode differs from what WantsOfftank says.
    bool OfftankChangeNeeded(PlayerbotAI* botAI, Player* bot)
    {
        if (!settings.enable || bot->getClass() != CLASS_DEATH_KNIGHT)
            return false;
        bool const tanking = InOfftankMode(botAI);
        if (!tanking)
        {
            Player* master = botAI->GetMaster();
            if (!master || master == bot || master->IsAlive())
                return false;
        }
        if (!TofuBots::Toggles::IsOn(bot->GetGUID().GetCounter(), TOGGLE) || !IsUnholyDailies(bot))
            return tanking;
        return WantsOfftank(bot, botAI) != tanking;
    }

    bool DeathPactTime(PlayerbotAI* botAI, Player* bot)
    {
        if (bot->GetHealthPct() > settings.deathPactHealthPct)
            return false;
        uint32 const spellId = SpellIdOf(botAI, "death pact");
        return spellId && !bot->GetSpellHistory()->HasCooldown(spellId);
    }

    bool DefensiveTime(PlayerbotAI* /*botAI*/, Player* bot)
    {
        return bot->GetHealthPct() <= settings.defensiveHealthPct;
    }

    bool GrindPull(PlayerbotAI* botAI, Player* bot)
    {
        if (!GrindOn(botAI))
            return false;
        Unit* target = CurrentTarget(botAI);
        if (!target || !target->IsAlive() || !target->ToCreature() || bot->IsWithinMeleeRange(target))
            return false;
        if (bot->GetDistance(target) > RUNNING_IN_MAX_RANGE || !bot->IsWithinLOSInMap(target))
            return false;
        return NeededForQuest(bot, target);
    }

    bool QuestTargetWaiting(PlayerbotAI* botAI, Player* bot)
    {
        if (!GrindOn(botAI) || bot->IsInCombat() || CurrentTarget(botAI))
            return false;
        return FindQuestTarget(bot, botAI) != nullptr;
    }

    // ---------------------------------------------------------------- dailies assist opener

    // One ranged opener per quest target and bot, in grind mode: the first spell of the class list the bot knows, can cast on the target, and has it in range for. Taunts and grips honor the group pull lock.
    struct OpenerSpell
    {
        char const* name;   // stock English name in lowercase; "shoot" means the bot's ranged weapon shot
        bool pull;          // a taunt or grip: group pull lock
    };

    std::vector<OpenerSpell> const& OpenersFor(uint8 cls)
    {
        static std::vector<OpenerSpell> const none;
        static std::map<uint8, std::vector<OpenerSpell>> const lists = {
            { CLASS_WARRIOR, { { "heroic throw", false }, { "shoot", false } } },
            { CLASS_PALADIN, { { "avenger's shield", false }, { "exorcism", false }, { "holy shock", false }, { "hand of reckoning", true }, { "judgement of light", false }, { "judgement of wisdom", false }, { "judgement of justice", false } } },
            { CLASS_HUNTER, { { "arcane shot", false }, { "serpent sting", false } } },
            { CLASS_ROGUE, { { "shoot", false } } },
            { CLASS_PRIEST, { { "shadow word: pain", false }, { "mind blast", false }, { "smite", false } } },
            { CLASS_DEATH_KNIGHT, { { "death grip", true }, { "dark command", true }, { "icy touch", false } } },
            { CLASS_SHAMAN, { { "flame shock", false }, { "earth shock", false }, { "lightning bolt", false } } },
            { CLASS_MAGE, { { "frostbolt", false }, { "fireball", false }, { "fire blast", false } } },
            { CLASS_WARLOCK, { { "shadow bolt", false }, { "corruption", false }, { "immolate", false } } },
            { CLASS_DRUID, { { "faerie fire (feral)", false }, { "moonfire", false }, { "wrath", false }, { "faerie fire", false } } },
        };
        auto itr = lists.find(cls);
        return itr != lists.end() ? itr->second : none;
    }

    // "shoot" as the bot's ranged weapon spell (as stock PullStrategy::GetSpellName picks it); empty with no bow, gun, crossbow, or thrown weapon.
    std::string OpenerSpellName(Player* bot, std::string const& name)
    {
        if (name != "shoot")
            return name;
        Item* ranged = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
        ItemTemplate const* proto = ranged ? ranged->GetTemplate() : nullptr;
        if (!proto)
            return std::string();
        switch (proto->SubClass)
        {
            case ITEM_SUBCLASS_WEAPON_THROWN: return "throw";
            case ITEM_SUBCLASS_WEAPON_GUN: return "shoot gun";
            case ITEM_SUBCLASS_WEAPON_BOW: return "shoot bow";
            case ITEM_SUBCLASS_WEAPON_CROSSBOW: return "shoot crossbow";
            default: return std::string();
        }
    }

    std::mutex openedMutex;
    std::unordered_map<uint64, uint64> opened;   // bot raw GUID -> raw GUID of the last target it opened on

    bool AlreadyOpened(Player* bot, Unit* target)
    {
        std::lock_guard<std::mutex> guard(openedMutex);
        auto itr = opened.find(bot->GetGUID().GetRawValue());
        return itr != opened.end() && itr->second == target->GetGUID().GetRawValue();
    }

    void NoteOpened(Player* bot, Unit* target)
    {
        std::lock_guard<std::mutex> guard(openedMutex);
        // Entries of bots that logged out are dropped in bulk; losing one only allows one more opener.
        if (opened.size() > 512)
            opened.clear();
        opened[bot->GetGUID().GetRawValue()] = target->GetGUID().GetRawValue();
    }

    // The current target, when an opener applies to it: grind mode, a living quest-related creature out of melee range within RUNNING_IN_MAX_RANGE and in line of sight, not opened on yet by this bot.
    Unit* OpenerTarget(PlayerbotAI* botAI, Player* bot)
    {
        if (!GrindOn(botAI) || !bot->IsAlive() || bot->IsMounted() || bot->GetVehicle())
            return nullptr;
        Unit* target = CurrentTarget(botAI);
        if (!target || !target->IsAlive() || !target->ToCreature() || bot->IsWithinMeleeRange(target))
            return nullptr;
        if (bot->GetDistance(target) > RUNNING_IN_MAX_RANGE || !bot->IsWithinLOSInMap(target))
            return nullptr;
        if (AlreadyOpened(bot, target) || !NeededForQuest(bot, target))
            return nullptr;
        return target;
    }

    // The opener spell to cast on the target now (its name, and whether it takes the pull lock), or an empty name.
    std::pair<std::string, bool> PickOpener(PlayerbotAI* botAI, Player* bot, Unit* target)
    {
        for (OpenerSpell const& entry : OpenersFor(bot->getClass()))
        {
            std::string const name = OpenerSpellName(bot, entry.name);
            if (name.empty())
                continue;
            uint32 const spellId = SpellIdOf(botAI, name);
            if (!spellId || bot->GetSpellHistory()->HasCooldown(spellId))
                continue;
            if (entry.pull && IsLocked(bot, target, LockKind::Pull))
                continue;
            if (!InSpellRange(bot, botAI, name, target) || !botAI->CanCastSpell(name, target))
                continue;
            return { name, entry.pull };
        }
        return { std::string(), false };
    }

    bool OpenerWanted(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = OpenerTarget(botAI, bot);
        return target && !PickOpener(botAI, bot, target).first.empty();
    }

    bool RunningIn(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!target || IsElite(target) || bot->IsWithinMeleeRange(target) || !IsMovingNow(bot))
            return false;
        return bot->GetDistance(target) <= RUNNING_IN_MAX_RANGE;
    }

    bool SingleInMelee(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        return target && !IsElite(target) && bot->IsWithinMeleeRange(target);
    }

    bool AoeMode(PlayerbotAI* botAI, Player* /*bot*/)
    {
        Unit* target = CurrentTarget(botAI);
        return target && !IsElite(target) && HasEnoughAoeTargets(botAI, target->GetPosition(), AOE_RANGE, AOE_COUNT);
    }

    bool EliteMode(PlayerbotAI* botAI, Player* /*bot*/)
    {
        return IsElite(CurrentTarget(botAI));
    }

    bool EliteNoFever(PlayerbotAI* botAI, Player* /*bot*/)
    {
        Unit* target = CurrentTarget(botAI);
        return IsElite(target) && !HasOwnDisease(botAI, "frost fever", target);
    }

    bool EliteNoPlague(PlayerbotAI* botAI, Player* /*bot*/)
    {
        Unit* target = CurrentTarget(botAI);
        return IsElite(target) && !HasOwnDisease(botAI, "blood plague", target);
    }

    bool EliteRuneStrike(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        return IsElite(target) && bot->IsWithinMeleeRange(target) && botAI->CanCastSpell("rune strike", target);
    }

    // Enemies in combat within the Pestilence radius of the target (the target itself excluded) that match the test.
    float PestilenceRadius(Player* bot, PlayerbotAI* botAI);

    // Used by the unholy rules; the radius is the bot's Pestilence radius (PestilenceRadius).
    bool AnyAddNear(Player* bot, Unit* target, std::function<bool(Unit*)> const& test)
    {
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        float const radius = botAI ? PestilenceRadius(bot, botAI) : PESTILENCE_RADIUS;
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(target, bot, radius);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(target, units, check);
        Cell::VisitObjects(target, searcher, radius);
        for (Unit* unit : units)
            if (unit != target && unit->IsInCombat() && bot->IsValidAttackTarget(unit) && test(unit))
                return true;
        return false;
    }

    bool TargetHasBothDiseases(PlayerbotAI* botAI, Unit* target)
    {
        return HasOwnDisease(botAI, "frost fever", target) && HasOwnDisease(botAI, "blood plague", target);
    }

    bool PestilenceSpread(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!IsElite(target) || !TargetHasBothDiseases(botAI, target))
            return false;
        return AnyAddNear(bot, target, [botAI](Unit* add) { return !HasOwnDisease(botAI, "frost fever", add) || !HasOwnDisease(botAI, "blood plague", add); });
    }

    bool PestilenceRefresh(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!IsBigBoss(target) || !TargetHasBothDiseases(botAI, target))
            return false;
        return AnyAddNear(bot, target, [botAI](Unit* add)
        {
            for (char const* disease : { "frost fever", "blood plague" })
                if (Aura* aura = botAI->GetAura(disease, add, true))
                    if (aura->GetDuration() <= DISEASE_EXPIRING_MS)
                        return true;
            return false;
        });
    }

    // Frost boss modes. Pestilence's radius as the bot casts it: the spell's own effect radius through the caster's spell mods, so Glyph of Pestilence (+5 yards) counts. PESTILENCE_RADIUS when the bot does not know the spell.
    float PestilenceRadius(Player* bot, PlayerbotAI* botAI)
    {
        uint32 const spellId = SpellIdOf(botAI, "pestilence");
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info)
            return PESTILENCE_RADIUS;
        float radius = 0.0f;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (info->Effects[i].HasRadius())
                radius = std::max(radius, info->Effects[i].CalcRadius(bot));
        return radius > 0.0f ? radius : PESTILENCE_RADIUS;
    }

    // In-combat, attackable enemies within the bot's Pestilence radius of the target, the target excluded.
    std::vector<Unit*> AddsNear(Player* bot, PlayerbotAI* botAI, Unit* target)
    {
        float const radius = PestilenceRadius(bot, botAI);
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(target, bot, radius);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(target, units, check);
        Cell::VisitObjects(target, searcher, radius);
        std::vector<Unit*> adds;
        for (Unit* unit : units)
            if (unit != target && unit->IsInCombat() && bot->IsValidAttackTarget(unit))
                adds.push_back(unit);
        return adds;
    }

    bool OwnDiseaseExpiring(PlayerbotAI* botAI, std::string const& disease, Unit* unit)
    {
        Aura* aura = botAI->GetAura(disease, unit, true);
        return aura && aura->GetDuration() <= DISEASE_EXPIRING_MS;
    }

    // Pestilence refreshes the boss's diseases instead of Icy Touch and Plague Strike: Glyph of Disease and both diseases still up.
    bool GlyphRefreshes(PlayerbotAI* botAI, Player* bot, Unit* target)
    {
        return bot->HasAura(SPELL_GLYPH_OF_DISEASE) && TargetHasBothDiseases(botAI, target);
    }

    // Boss or big boss with both diseases and 2+ adds in combat next to it, one of them lacking either disease.
    bool FrostPestilenceSpread(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!IsElite(target) || !TargetHasBothDiseases(botAI, target))
            return false;
        std::vector<Unit*> const adds = AddsNear(bot, botAI, target);
        if (adds.size() < BOSS_PESTILENCE_MIN_ADDS)
            return false;
        for (Unit* add : adds)
            if (!HasOwnDisease(botAI, "frost fever", add) || !HasOwnDisease(botAI, "blood plague", add))
                return true;
        return false;
    }

    // Boss or big boss with both diseases and an add in combat next to it whose disease from the bot has 3 s or less left.
    bool FrostPestilenceRefresh(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!IsElite(target) || !TargetHasBothDiseases(botAI, target))
            return false;
        for (Unit* add : AddsNear(bot, botAI, target))
            if (OwnDiseaseExpiring(botAI, "frost fever", add) || OwnDiseaseExpiring(botAI, "blood plague", add))
                return true;
        return false;
    }

    // The boss's Frost Fever from the bot has 3 s or less left and Pestilence will not refresh it.
    bool EliteFeverExpiring(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        return IsElite(target) && OwnDiseaseExpiring(botAI, "frost fever", target) && !GlyphRefreshes(botAI, bot, target);
    }

    bool ElitePlagueExpiring(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        return IsElite(target) && OwnDiseaseExpiring(botAI, "blood plague", target) && !GlyphRefreshes(botAI, bot, target);
    }

    // Glyph of Disease: either disease on the boss has 3 s or less left while both are up, so Pestilence refreshes both.
    bool EliteGlyphRefresh(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!IsElite(target) || !GlyphRefreshes(botAI, bot, target))
            return false;
        return OwnDiseaseExpiring(botAI, "frost fever", target) || OwnDiseaseExpiring(botAI, "blood plague", target);
    }

    bool BigBossMode(PlayerbotAI* botAI, Player* /*bot*/)
    {
        return IsBigBoss(CurrentTarget(botAI));
    }

    // Unholy boss pack: an elite target with BOSS_PESTILENCE_MIN_ADDS or more adds in combat within the bot's Pestilence radius.
    Unit* BossPackTarget(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!IsElite(target) || AddsNear(bot, botAI, target).size() < BOSS_PESTILENCE_MIN_ADDS)
            return nullptr;
        return target;
    }

    bool PackNoFever(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = BossPackTarget(botAI, bot);
        return target && !HasOwnDisease(botAI, "frost fever", target);
    }

    bool PackNoPlague(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = BossPackTarget(botAI, bot);
        return target && !HasOwnDisease(botAI, "blood plague", target);
    }

    // Both diseases on the boss pack's boss and an add lacking either.
    bool PackPestilence(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = BossPackTarget(botAI, bot);
        if (!target || !TargetHasBothDiseases(botAI, target))
            return false;
        for (Unit* add : AddsNear(bot, botAI, target))
            if (!HasOwnDisease(botAI, "frost fever", add) || !HasOwnDisease(botAI, "blood plague", add))
                return true;
        return false;
    }

    bool SpreadNoFever(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = FindSpreadTarget(bot, botAI);
        return target && !HasOwnDisease(botAI, "frost fever", target);
    }

    bool SpreadNoPlague(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = FindSpreadTarget(bot, botAI);
        return target && !HasOwnDisease(botAI, "blood plague", target);
    }

    // The spread target carries both diseases and an enemy in combat within the Pestilence radius of it lacks either.
    bool SpreadPestilence(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = FindSpreadTarget(bot, botAI);
        if (!target || !TargetHasBothDiseases(botAI, target))
            return false;
        return AnyAddNear(bot, target, [botAI](Unit* add) { return !HasOwnDisease(botAI, "frost fever", add) || !HasOwnDisease(botAI, "blood plague", add); });
    }

    bool SyncNeeded(PlayerbotAI* botAI, Player* bot)
    {
        return ApplyDailies(bot, botAI, true);
    }

    // Big boss, and Army of the Dead already cast (or unknown): the other cooldowns wait for it.
    bool BigBossCooldowns(PlayerbotAI* botAI, Player* bot)
    {
        return BigBossMode(botAI, bot) && ArmyDone(botAI, bot);
    }

    // Anti-Magic Zone once the bot is in melee range of a big boss, after Army of the Dead.
    bool AntiMagicZoneTime(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!IsBigBoss(target) || !target->IsAlive() || !bot->IsWithinMeleeRange(target))
            return false;
        return ArmyDone(botAI, bot) && SpellReady(botAI, bot, "anti-magic zone");
    }

    // An elite target with AOE_COUNT or more living, in-combat, attackable elites within AOE_RANGE of it, the target included.
    bool EliteAoe(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = CurrentTarget(botAI);
        if (!target || !target->IsAlive() || !IsElite(target))
            return false;
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(target, bot, AOE_RANGE);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(target, units, check);
        Cell::VisitObjects(target, searcher, AOE_RANGE);
        uint32 count = 1;
        for (Unit* unit : units)
            if (unit != target && unit->IsAlive() && unit->IsInCombat() && bot->IsValidAttackTarget(unit) && IsElite(unit))
                ++count;
        return count >= AOE_COUNT;
    }

    // Horn of Winter on cooldown in combat, for its runic power (the buff is kept up by the same casts).
    bool HornReady(PlayerbotAI* botAI, Player* bot)
    {
        return bot->IsInCombat() && SpellReady(botAI, bot, "horn of winter");
    }

    // ---------------------------------------------------------------- offtank rules

    Unit* OfftankTarget(PlayerbotAI* botAI, Player* bot)
    {
        if (!InOfftankMode(botAI))
            return nullptr;
        Unit* target = CurrentTarget(botAI);
        if (!target || !target->IsAlive() || !bot->IsValidAttackTarget(target))
            return nullptr;
        return target;
    }

    bool OfftankStoneform(PlayerbotAI* botAI, Player* bot)
    {
        return InOfftankMode(botAI) && TookOverRecently(bot) && SpellReady(botAI, bot, "stoneform") && !botAI->HasAura("stoneform", bot);
    }

    bool OfftankFever(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = OfftankTarget(botAI, bot);
        return target && (!HasOwnDisease(botAI, "frost fever", target) || OwnDiseaseExpiring(botAI, "frost fever", target));
    }

    bool OfftankPlague(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = OfftankTarget(botAI, bot);
        return target && (!HasOwnDisease(botAI, "blood plague", target) || OwnDiseaseExpiring(botAI, "blood plague", target));
    }

    bool OfftankPestilence(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = OfftankTarget(botAI, bot);
        if (!target || !TargetHasBothDiseases(botAI, target))
            return false;
        return AnyAddNear(bot, target, [botAI](Unit* add) { return !HasOwnDisease(botAI, "frost fever", add) || !HasOwnDisease(botAI, "blood plague", add); });
    }

    // Death Strike as the offtank's main strike: in melee range, both diseases up, and the runes for it ready.
    bool OfftankDeathStrike(PlayerbotAI* botAI, Player* bot)
    {
        Unit* target = OfftankTarget(botAI, bot);
        return target && bot->IsWithinMeleeRange(target) && TargetHasBothDiseases(botAI, target) && RunesCover(bot, botAI, "death strike");
    }

    // ---------------------------------------------------------------- dailies assist class rules

    bool WarriorCommandingShout(PlayerbotAI* botAI, Player* bot)
    {
        return bot->IsInCombat() && bot->getClass() == CLASS_WARRIOR && botAI->HasSpell("commanding shout") && bot->GetPower(POWER_RAGE) >= COMMANDING_SHOUT_RAGE && !botAI->HasAura("commanding shout", bot);
    }

    bool WarriorBigBossSunder(PlayerbotAI* botAI, Player* bot)
    {
        if (bot->getClass() != CLASS_WARRIOR || !botAI->HasSpell("sunder armor") || bot->GetPower(POWER_RAGE) < SUNDER_RAGE)
            return false;
        Unit* target = CurrentTarget(botAI);
        if (!IsBigBoss(target) || !target->IsAlive() || !bot->IsWithinMeleeRange(target))
            return false;
        Aura* aura = botAI->GetAura("sunder armor", target, false, true);
        return !aura || aura->GetStackAmount() < SUNDER_MAX_STACKS || aura->GetDuration() <= SUNDER_REFRESH_MS;
    }

    // A tank for Thorns: anyone playerbots counts as a tank, and a death knight bot on dailies unholy or tanking for its dead master.
    bool IsThornsTank(Player* member)
    {
        if (PlayerbotAI::IsTank(member))
            return true;
        PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
        return memberAI && (memberAI->HasStrategy("dailies unholy", BOT_STATE_COMBAT) || memberAI->HasStrategy(OFFTANK_STRATEGY, BOT_STATE_COMBAT));
    }

    // The nearest tank of the bot's group (the bot included) within Thorns range and in line of sight that lacks Thorns.
    Unit* FindThornsTarget(PlayerbotAI* botAI, Player* bot)
    {
        if (bot->getClass() != CLASS_DRUID || !botAI->HasSpell("thorns"))
            return nullptr;
        Group* group = bot->GetGroup();
        if (!group)
            return nullptr;
        Player* best = nullptr;
        float bestDistance = 0.0f;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || !member->IsInWorld() || !member->IsAlive() || !member->IsInMap(bot))
                continue;
            float const distance = bot->GetDistance(member);
            if (distance > THORNS_RANGE || (member != bot && !bot->IsWithinLOSInMap(member)))
                continue;
            if (!IsThornsTank(member) || botAI->HasAura("thorns", member))
                continue;
            if (!best || distance < bestDistance)
            {
                best = member;
                bestDistance = distance;
            }
        }
        return best;
    }

    bool ThornsWanted(PlayerbotAI* botAI, Player* bot)
    {
        return bot->IsInCombat() && FindThornsTarget(botAI, bot) != nullptr;
    }

    bool RogueStealthed(PlayerbotAI* botAI, Player* bot)
    {
        return bot->getClass() == CLASS_ROGUE && botAI->HasAura("stealth", bot);
    }

    // Feral cleansing (Chris, 2026-12-19): out of combat only, never in Prowl, mounted, on a taxi, or in a form that carries it (Travel, Aquatic, Flight, Swift Flight), so that it never drops a form mid-travel or mid-air; then the stock druid trigger decides (a group member in range with that dispel type, as stock "cure").
    bool FeralCureAllowed(PlayerbotAI* botAI, Player* bot)
    {
        if (bot->getClass() != CLASS_DRUID || !bot->IsAlive() || bot->IsInCombat() || botAI->GetState() == BOT_STATE_COMBAT)
            return false;
        if (bot->IsMounted() || bot->IsInFlight() || botAI->HasAura("prowl", bot))
            return false;
        switch (bot->GetShapeshiftForm())
        {
            case FORM_TRAVEL:
            case FORM_AQUA:
            case FORM_FLIGHT:
            case FORM_FLIGHT_EPIC:
                return false;
            default:
                return true;
        }
    }

    bool StockTriggerActive(PlayerbotAI* botAI, std::string const& name)
    {
        Trigger* trigger = botAI->GetAiObjectContext()->GetTrigger(name);
        return trigger && trigger->IsActive();
    }

    bool FeralPoisonWanted(PlayerbotAI* botAI, Player* bot)
    {
        return FeralCureAllowed(botAI, bot) && StockTriggerActive(botAI, "party member cure poison");
    }

    bool FeralCurseWanted(PlayerbotAI* botAI, Player* bot)
    {
        return FeralCureAllowed(botAI, bot) && StockTriggerActive(botAI, "party member remove curse");
    }

    // ---------------------------------------------------------------- actions

    // A spell action that honors the group lock: skipped while another dailies bot of the group holds it for this target, and takes it when cast.
    class TofuLockedSpellAction : public CastSpellAction
    {
    public:
        TofuLockedSpellAction(PlayerbotAI* botAI, std::string const& spell, LockKind kind, uint32 durationMs, bool melee)
            : CastSpellAction(botAI, spell), kind(kind), durationMs(durationMs), melee(melee) {}

        bool isUseful() override
        {
            Unit* target = GetTarget();
            if (!target || (melee && !bot->IsWithinMeleeRange(target)) || IsLocked(bot, target, kind))
                return false;
            return CastSpellAction::isUseful();
        }

        bool Execute(Event event) override
        {
            Unit* target = GetTarget();
            if (!CastSpellAction::Execute(event))
                return false;
            Lock(bot, target, kind, durationMs);
            return true;
        }

    private:
        LockKind kind;
        uint32 durationMs;
        bool melee;
    };

    // Deathchill without the stock action's Frost Presence prerequisite.
    class TofuDeathchillAction : public CastBuffSpellAction
    {
    public:
        TofuDeathchillAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "deathchill") {}
    };

    class TofuSelfSpellAction : public CastSpellAction
    {
    public:
        TofuSelfSpellAction(PlayerbotAI* botAI, std::string const& spell) : CastSpellAction(botAI, spell) {}
        std::string const GetTargetName() override { return "self target"; }
    };

    // A disease spell on the unholy aoe's spread target. The bot's current target stays as it is, so stock dps assist does not pull it back.
    class TofuSpreadSpellAction : public CastSpellAction
    {
    public:
        TofuSpreadSpellAction(PlayerbotAI* botAI, std::string const& spell) : CastSpellAction(botAI, spell) {}

        Unit* GetTarget() override { return FindSpreadTarget(bot, botAI); }

        bool isUseful() override
        {
            Unit* target = GetTarget();
            if (!target)
                return false;
            // Icy Touch is ranged and is skipped out of range; the melee spells walk in first (prerequisite tofu dailies reach spread).
            if (spell == "icy touch" && !InSpellRange(bot, botAI, spell, target))
                return false;
            return CastSpellAction::isUseful();
        }
    };

    // Walks into melee range of the spread target.
    class TofuReachSpreadAction : public MovementAction
    {
    public:
        TofuReachSpreadAction(PlayerbotAI* botAI) : MovementAction(botAI, A_REACH_SPREAD) {}

        bool isUseful() override
        {
            Unit* target = FindSpreadTarget(bot, botAI);
            return target && !bot->IsWithinMeleeRange(target);
        }

        bool Execute(Event /*event*/) override
        {
            Unit* target = FindSpreadTarget(bot, botAI);
            return target && ReachCombatTo(target);
        }
    };

    class TofuAntiMagicShellAction : public CastBuffSpellAction
    {
    public:
        TofuAntiMagicShellAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "anti-magic shell") {}
        bool isUseful() override { return HasMagicPressure(bot) && CastBuffSpellAction::isUseful(); }
    };

    // Icebound Fortitude when Anti-Magic Shell is not the answer: no magic pressure, or Anti-Magic Shell unknown or cooling down, and no shell up. At the Death Pact threshold it is the last resort and always allowed.
    class TofuIceboundFortitudeAction : public CastBuffSpellAction
    {
    public:
        TofuIceboundFortitudeAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "icebound fortitude") {}

        bool isUseful() override
        {
            if (!CastBuffSpellAction::isUseful())
                return false;
            if (bot->GetHealthPct() <= settings.deathPactHealthPct)
                return true;
            if (botAI->HasAura("anti-magic shell", bot))
                return false;
            if (!HasMagicPressure(bot))
                return true;
            uint32 const shell = SpellIdOf(botAI, "anti-magic shell");
            return !shell || bot->GetSpellHistory()->HasCooldown(shell);
        }
    };

    // Empower Rune Weapon right before Anti-Magic Zone when no Unholy or Death rune is ready (node prerequisite of the Anti-Magic Zone action).
    class TofuErwForAmzAction : public CastBuffSpellAction
    {
    public:
        TofuErwForAmzAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "empower rune weapon") {}
        bool isUseful() override { return !UnholyRuneReady(bot) && CastBuffSpellAction::isUseful(); }
    };

    // Thorns on the nearest tank of the group that lacks it (FindThornsTarget).
    class TofuThornsOnTankAction : public CastSpellAction
    {
    public:
        TofuThornsOnTankAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "thorns") {}

        Unit* GetTarget() override { return FindThornsTarget(botAI, bot); }

        bool isUseful() override { return GetTarget() && CastSpellAction::isUseful(); }
    };

    // Drops a rogue's Stealth: dailies rogues never sneak.
    class TofuUnstealthAction : public Action
    {
    public:
        TofuUnstealthAction(PlayerbotAI* botAI) : Action(botAI, A_UNSTEALTH) {}

        bool isUseful() override { return bot && botAI->HasAura("stealth", bot); }

        bool Execute(Event /*event*/) override
        {
            botAI->RemoveAura("stealth");
            return true;
        }
    };

    // The stock druid party cures (the group member to dispel from stock "party member to dispel") under this module's own names, so that the caster-form prerequisite in TofuFeralCureNodeFactory applies to these alone and never to a Balance druid's stock cures (which work in Moonkin Form).
    class TofuFeralCureAction : public CurePartyMemberAction
    {
    public:
        TofuFeralCureAction(PlayerbotAI* botAI, std::string const& name, std::string const& spell, uint32 dispelType)
            : CurePartyMemberAction(botAI, spell, dispelType), actionName(name) {}

        std::string const getName() override { return actionName; }

    private:
        std::string actionName;
    };

    // Caster form first (stock "caster form" removes the shapeshift; a cure in cat or bear form fails with SPELL_FAILED_NOT_SHAPESHIFT, which CanCastSpell still counts as possible, so the prerequisite runs). Abolish Poison falls back to Cure Poison below level 26, as stock.
    class TofuFeralCureNodeFactory : public NamedObjectFactory<ActionNode>
    {
    public:
        TofuFeralCureNodeFactory()
        {
            creators[A_FERAL_ABOLISH] = [](PlayerbotAI* /*botAI*/) -> ActionNode* { return new ActionNode(A_FERAL_ABOLISH, { NextAction("caster form") }, { NextAction(A_FERAL_CURE_POISON) }, {}); };
            creators[A_FERAL_CURE_POISON] = [](PlayerbotAI* /*botAI*/) -> ActionNode* { return new ActionNode(A_FERAL_CURE_POISON, { NextAction("caster form") }, {}, {}); };
            creators[A_FERAL_CURSE] = [](PlayerbotAI* /*botAI*/) -> ActionNode* { return new ActionNode(A_FERAL_CURSE, { NextAction("caster form") }, {}, {}); };
        }
    };

    // ---------------------------------------------------------------- multipliers

    // Death knight variants, the offtank, and dailies nc: no Bone Shield (stock "nc" keeps trying it).
    class TofuDeathKnightMultiplier : public Multiplier
    {
    public:
        TofuDeathKnightMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_DEATH_KNIGHT) {}

        float GetValue(Action* action) override
        {
            return action && action->getName() == "bone shield" ? 0.0f : 1.0f;
        }
    };

    // dailies assist: warriors never Battle Shout (Commanding Shout instead), rogues never Stealth.
    class TofuAssistMultiplier : public Multiplier
    {
    public:
        TofuAssistMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, M_ASSIST) {}

        float GetValue(Action* action) override
        {
            if (!action || !bot)
                return 1.0f;
            std::string const name = action->getName();
            if (bot->getClass() == CLASS_WARRIOR && (name == "battle shout" || name == "battle shout taunt"))
                return 0.0f;
            if (bot->getClass() == CLASS_ROGUE && name == "stealth")
                return 0.0f;
            return 1.0f;
        }
    };

    // Blood Tap so that the named rune spell can be cast next: only in combat, when the spell's target is in its range, and when Blood Tap covers the missing rune.
    class TofuBloodTapForAction : public CastSpellAction
    {
    public:
        TofuBloodTapForAction(PlayerbotAI* botAI, std::string const& forSpell) : CastSpellAction(botAI, "blood tap"), forSpell(forSpell) {}

        std::string const GetTargetName() override { return "self target"; }

        bool isUseful() override
        {
            if (!bot->IsInCombat() || !CastSpellAction::isUseful())
                return false;
            Unit* target = CurrentTarget(botAI);
            if (!target || !InSpellRange(bot, botAI, forSpell, target))
                return false;
            return BloodTapCovers(bot, botAI, forSpell);
        }

    private:
        std::string forSpell;
    };

    // dailies assist, grind mode: one ranged opener on a quest target out of melee range (OpenerTarget, PickOpener). The bot stops for a spell with a cast time; a cast that fails leaves the target open for the next try.
    class TofuDailiesOpenerAction : public Action
    {
    public:
        TofuDailiesOpenerAction(PlayerbotAI* botAI) : Action(botAI, A_OPENER) {}

        bool isUseful() override { return bot && OpenerWanted(botAI, bot); }

        bool Execute(Event /*event*/) override
        {
            Unit* target = OpenerTarget(botAI, bot);
            if (!target)
                return false;
            auto const [name, pull] = PickOpener(botAI, bot, target);
            if (name.empty())
                return false;
            uint32 const spellId = SpellIdOf(botAI, name);
            SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
            if (info && info->CalcCastTime() > 0 && IsMovingNow(bot))
                bot->StopMoving();
            if (!botAI->CastSpell(name, target))
                return false;
            NoteOpened(bot, target);
            if (pull)
                Lock(bot, target, LockKind::Pull, PULL_LOCK_MS);
            return true;
        }
    };

    // Grind mode: attack the nearest quest-related target. Pulls from range are the combat strategy's.
    class TofuDailiesEngageAction : public AttackAction
    {
    public:
        TofuDailiesEngageAction(PlayerbotAI* botAI) : AttackAction(botAI, A_ENGAGE) {}

        bool Execute(Event /*event*/) override
        {
            Unit* target = FindQuestTarget(bot, botAI);
            return target && Attack(target);
        }
    };

    class TofuDailiesToggleAction : public Action
    {
    public:
        TofuDailiesToggleAction(PlayerbotAI* botAI) : Action(botAI, ACT_TOGGLE) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!master || master == bot || event.getOwner() != master || !TofuBots::IsClientPlayer(master))
                return false;
            if (!IsEligibleBot(bot))
            {
                botAI->TellMaster("I cannot run dailies.");
                return true;
            }

            uint32 const guid = bot->GetGUID().GetCounter();
            bool const on = !TofuBots::Toggles::IsOn(guid, TOGGLE);
            TofuBots::Toggles::Set(guid, TOGGLE, on);
            // Dailies and gathering are exclusive: turning dailies on turns gathering off (its 2-second sync removes the strategies).
            if (on)
            {
                TofuBots::Gathering::TurnOff(guid);
                TofuBots::Toggles::Set(guid, PASSIVE_TOGGLE, false);
            }
            ApplyDailies(bot, botAI, false);

            if (!on)
            {
                botAI->TellMaster("Dailies off.");
                return true;
            }
            switch (ModeFor(bot))
            {
                case DailiesMode::DeathKnightVariant:
                    botAI->TellMaster("Dailies on (" + std::string(VariantFor(bot)->strategy) + ").");
                    break;
                case DailiesMode::Assist:
                    botAI->TellMaster("Dailies on (" + ASSIST_STRATEGY + ").");
                    break;
            }
            return true;
        }
    };

    // The "passive follow" whisper: flips the toggle; turning it on turns dailies and gathering off.
    class TofuPassiveFollowToggleAction : public Action
    {
    public:
        TofuPassiveFollowToggleAction(PlayerbotAI* botAI) : Action(botAI, ACT_PASSIVE_TOGGLE) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!master || master == bot || event.getOwner() != master || !TofuBots::IsClientPlayer(master))
                return false;
            if (!IsEligibleBot(bot))
            {
                botAI->TellMaster("I cannot run passive follow.");
                return true;
            }

            uint32 const guid = bot->GetGUID().GetCounter();
            bool const on = !TofuBots::Toggles::IsOn(guid, PASSIVE_TOGGLE);
            TofuBots::Toggles::Set(guid, PASSIVE_TOGGLE, on);
            if (on)
            {
                TofuBots::Toggles::Set(guid, TOGGLE, false);
                TofuBots::Gathering::TurnOff(guid);
            }
            ApplyDailies(bot, botAI, false);
            botAI->TellMaster(on ? "Passive follow on." : "Passive follow off.");
            return true;
        }
    };

    class TofuDailiesSyncAction : public Action
    {
    public:
        TofuDailiesSyncAction(PlayerbotAI* botAI) : Action(botAI, SYNC) {}

        bool Execute(Event /*event*/) override { return ApplyDailies(bot, botAI, false); }
    };

    // ---------------------------------------------------------------- action nodes

    class TofuDailiesNodeFactory : public NamedObjectFactory<ActionNode>
    {
    public:
        // deathchill: Deathchill as a prerequisite of Howling Blast only (dailies frost).
        explicit TofuDailiesNodeFactory(bool deathchill)
        {
            for (std::string const& spell : RUNE_SPELLS)
            {
                bool const chills = deathchill && spell == "howling blast";
                creators[spell] = [spell, chills](PlayerbotAI* /*botAI*/) -> ActionNode*
                {
                    std::vector<NextAction> prerequisites;
                    if (chills)
                        prerequisites.push_back(NextAction(A_DEATHCHILL));
                    return new ActionNode(spell, prerequisites, { NextAction(A_BLOOD_TAP_PREFIX + spell) }, {});
                };
            }
            creators[A_AMZ] = [](PlayerbotAI* /*botAI*/) -> ActionNode* { return new ActionNode(A_AMZ, { NextAction(A_ERW_FOR_AMZ) }, {}, {}); };
            for (std::string const& spell : SPREAD_SPELLS)
            {
                bool const walks = spell != "icy touch";
                creators[A_SPREAD_PREFIX + spell] = [spell, walks](PlayerbotAI* /*botAI*/) -> ActionNode*
                {
                    std::vector<NextAction> prerequisites;
                    if (walks)
                        prerequisites.push_back(NextAction(A_REACH_SPREAD));
                    return new ActionNode(A_SPREAD_PREFIX + spell, prerequisites, { NextAction(A_BLOOD_TAP_PREFIX + spell) }, {});
                };
            }
            creators[A_DEATH_PACT] = [](PlayerbotAI* /*botAI*/) -> ActionNode* { return new ActionNode(A_DEATH_PACT, {}, { NextAction(A_RAISE_DEAD) }, {}); };
            creators[A_RAISE_DEAD] = [](PlayerbotAI* /*botAI*/) -> ActionNode* { return new ActionNode(A_RAISE_DEAD, {}, { NextAction(A_IBF) }, {}); };
        }
    };

    // ---------------------------------------------------------------- strategies

    // Rules every dailies variant shares.
    class TofuDailiesBaseStrategy : public MeleeCombatStrategy
    {
    public:
        TofuDailiesBaseStrategy(PlayerbotAI* botAI, bool deathchill) : MeleeCombatStrategy(botAI)
        {
            actionNodeFactories.Add(new TofuDailiesNodeFactory(deathchill));
        }

        uint32 GetType() const override { return STRATEGY_TYPE_COMBAT | STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE; }

        std::vector<NextAction> getDefaultActions() override { return { NextAction("melee", ACTION_DEFAULT) }; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            MeleeCombatStrategy::InitTriggers(triggers);

            triggers.push_back(new TriggerNode(T_PRESENCE, { NextAction("unholy presence", ACTION_EMERGENCY + 8.0f) }));
            triggers.push_back(new TriggerNode(T_DEATH_PACT, { NextAction(A_DEATH_PACT, ACTION_EMERGENCY + 5.0f) }));
            triggers.push_back(new TriggerNode(T_DEFENSIVE, { NextAction(A_AMS, ACTION_EMERGENCY + 3.0f), NextAction(A_IBF, ACTION_EMERGENCY + 2.0f) }));
            triggers.push_back(new TriggerNode("mind freeze", { NextAction(A_MIND_FREEZE, ACTION_INTERRUPT + 1.0f) }));
            triggers.push_back(new TriggerNode(T_HORN, { NextAction("horn of winter", ACTION_HIGH) }));
            triggers.push_back(new TriggerNode(T_GRIND_PULL, { NextAction(A_DEATH_GRIP, ACTION_HIGH + 6.0f), NextAction(A_DARK_COMMAND, ACTION_HIGH + 5.5f), NextAction("icy touch", ACTION_HIGH + 5.0f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            MeleeCombatStrategy::InitMultipliers(multipliers);
            multipliers.push_back(new TofuDeathKnightMultiplier(botAI));
        }

    protected:
        // Big boss cooldowns after Army of the Dead: trinkets, then the racial the bot knows (Blood Fury or Berserking), then the variant's own.
        std::vector<NextAction> CooldownActions(std::string const& own)
        {
            std::vector<NextAction> actions = { NextAction("use trinket", ACTION_HIGH + 8.0f) };
            if (botAI->HasSpell("blood fury"))
                actions.push_back(NextAction("blood fury", ACTION_HIGH + 7.6f));
            if (botAI->HasSpell("berserking"))
                actions.push_back(NextAction("berserking", ACTION_HIGH + 7.5f));
            if (!own.empty())
                actions.push_back(NextAction(own, ACTION_HIGH + 7.0f));
            return actions;
        }
    };

    class TofuDailiesFrostStrategy : public TofuDailiesBaseStrategy
    {
    public:
        TofuDailiesFrostStrategy(PlayerbotAI* botAI) : TofuDailiesBaseStrategy(botAI, true) {}

        std::string const getName() override { return "dailies frost"; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            TofuDailiesBaseStrategy::InitTriggers(triggers);

            // big boss: Army of the Dead first, then the other cooldowns, then the boss rules below
            triggers.push_back(new TriggerNode(T_BIG_BOSS, { NextAction("army of the dead", ACTION_HIGH + 9.0f) }));
            triggers.push_back(new TriggerNode(T_BIG_BOSS_COOLDOWNS, CooldownActions("unbreakable armor")));

            // single target while running in
            triggers.push_back(new TriggerNode(T_RUNNING, { NextAction("death coil", ACTION_HIGH + 2.0f), NextAction("icy touch", ACTION_HIGH + 1.5f) }));

            // aoe (no elite target): Howling Blast first, Death and Decay while it cools down
            triggers.push_back(new TriggerNode(T_AOE, { NextAction("howling blast", ACTION_NORMAL + 9.0f), NextAction("death and decay", ACTION_NORMAL + 8.5f) }));

            // elite pack (3+ elites): Death and Decay, then Howling Blast, ahead of the boss rules
            triggers.push_back(new TriggerNode(T_ELITE_AOE, { NextAction("death and decay", ACTION_NORMAL + 9.6f), NextAction("howling blast", ACTION_NORMAL + 9.5f) }));

            // boss and big boss
            triggers.push_back(new TriggerNode(T_RUNE_STRIKE, { NextAction("rune strike", ACTION_NORMAL + 8.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE_FEVER, { NextAction("icy touch", ACTION_NORMAL + 7.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE_PLAGUE, { NextAction("plague strike", ACTION_NORMAL + 6.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE_FEVER_EXPIRING, { NextAction("icy touch", ACTION_NORMAL + 7.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE_PLAGUE_EXPIRING, { NextAction("plague strike", ACTION_NORMAL + 6.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE_GLYPH_REFRESH, { NextAction("pestilence", ACTION_NORMAL + 6.5f) }));
            triggers.push_back(new TriggerNode(T_FROST_PEST_SPREAD, { NextAction("pestilence", ACTION_NORMAL + 5.0f) }));
            triggers.push_back(new TriggerNode(T_FROST_PEST_REFRESH, { NextAction("pestilence", ACTION_NORMAL + 5.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE, {
                NextAction("blood strike", ACTION_NORMAL + 4.0f),
                NextAction("death strike", ACTION_NORMAL + 3.0f),
                NextAction("frost strike", ACTION_NORMAL + 2.0f) }));

            // single target in melee range (also the rest of aoe mode)
            triggers.push_back(new TriggerNode(T_SINGLE, {
                NextAction("plague strike", ACTION_NORMAL + 4.0f),
                NextAction("blood strike", ACTION_NORMAL + 3.0f),
                NextAction("icy touch", ACTION_NORMAL + 2.0f),
                NextAction("frost strike", ACTION_NORMAL + 1.0f) }));
        }
    };

    // The frost rules with Anti-Magic Zone (in melee range of a big boss) for Unbreakable Armor, Death Coil for Frost Strike, no Deathchill, and a disease-spreading aoe.
    class TofuDailiesUnholyStrategy : public TofuDailiesBaseStrategy
    {
    public:
        TofuDailiesUnholyStrategy(PlayerbotAI* botAI) : TofuDailiesBaseStrategy(botAI, false) {}

        std::string const getName() override { return "dailies unholy"; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            TofuDailiesBaseStrategy::InitTriggers(triggers);

            // big boss: Army of the Dead first, then the other cooldowns; Anti-Magic Zone once in melee range of it
            triggers.push_back(new TriggerNode(T_BIG_BOSS, { NextAction("army of the dead", ACTION_HIGH + 9.0f) }));
            triggers.push_back(new TriggerNode(T_BIG_BOSS_COOLDOWNS, CooldownActions(std::string())));
            triggers.push_back(new TriggerNode(T_AMZ, { NextAction(A_AMZ, ACTION_HIGH + 8.5f) }));

            // single target while running in
            triggers.push_back(new TriggerNode(T_RUNNING, { NextAction("death coil", ACTION_HIGH + 2.0f), NextAction("icy touch", ACTION_HIGH + 1.5f) }));

            // aoe (no elite target): diseases on the enemy with the most health, above reach melee so the walk to it is not undone, then Pestilence from it, then Death and Decay, then the single-target rules
            triggers.push_back(new TriggerNode(T_SPREAD_FEVER, { NextAction(A_SPREAD_PREFIX + "icy touch", ACTION_HIGH + 1.8f) }));
            triggers.push_back(new TriggerNode(T_SPREAD_PLAGUE, { NextAction(A_SPREAD_PREFIX + "plague strike", ACTION_HIGH + 1.7f) }));
            triggers.push_back(new TriggerNode(T_SPREAD_PEST, { NextAction(A_SPREAD_PREFIX + "pestilence", ACTION_HIGH + 1.6f) }));
            triggers.push_back(new TriggerNode(T_AOE, { NextAction("death and decay", ACTION_NORMAL + 9.0f) }));

            // boss and big boss with 2+ adds near it: diseases on the boss, then Pestilence, before the rest of the boss rotation
            triggers.push_back(new TriggerNode(T_PACK_FEVER, { NextAction("icy touch", ACTION_NORMAL + 8.6f) }));
            triggers.push_back(new TriggerNode(T_PACK_PLAGUE, { NextAction("plague strike", ACTION_NORMAL + 8.5f) }));
            triggers.push_back(new TriggerNode(T_PACK_PEST, { NextAction("pestilence", ACTION_NORMAL + 8.4f) }));

            // boss and big boss: a disease with 3 s or less left is recast, or refreshed by Pestilence with Glyph of Disease
            triggers.push_back(new TriggerNode(T_ELITE_GLYPH_REFRESH, { NextAction("pestilence", ACTION_NORMAL + 8.3f) }));
            triggers.push_back(new TriggerNode(T_ELITE_FEVER_EXPIRING, { NextAction("icy touch", ACTION_NORMAL + 8.3f) }));
            triggers.push_back(new TriggerNode(T_ELITE_PLAGUE_EXPIRING, { NextAction("plague strike", ACTION_NORMAL + 8.2f) }));

            // boss and big boss
            triggers.push_back(new TriggerNode(T_RUNE_STRIKE, { NextAction("rune strike", ACTION_NORMAL + 8.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE_FEVER, { NextAction("icy touch", ACTION_NORMAL + 7.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE_PLAGUE, { NextAction("plague strike", ACTION_NORMAL + 6.0f) }));
            triggers.push_back(new TriggerNode(T_PEST_SPREAD, { NextAction("pestilence", ACTION_NORMAL + 5.0f) }));
            triggers.push_back(new TriggerNode(T_PEST_REFRESH, { NextAction("pestilence", ACTION_NORMAL + 5.0f) }));
            triggers.push_back(new TriggerNode(T_ELITE, {
                NextAction("blood strike", ACTION_NORMAL + 4.0f),
                NextAction("death strike", ACTION_NORMAL + 3.0f),
                NextAction("death coil", ACTION_NORMAL + 2.0f) }));

            // single target in melee range (also the rest of aoe mode)
            triggers.push_back(new TriggerNode(T_SINGLE, {
                NextAction("plague strike", ACTION_NORMAL + 4.0f),
                NextAction("blood strike", ACTION_NORMAL + 3.0f),
                NextAction("icy touch", ACTION_NORMAL + 2.0f),
                NextAction("death coil", ACTION_NORMAL + 1.0f) }));
        }
    };

    // Next to the stock "tank" and "tank assist" strategies while an Unholy dailies bot tanks for its dead master: keeps Frost Presence.
    class TofuDailiesOfftankStrategy : public Strategy
    {
    public:
        TofuDailiesOfftankStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return OFFTANK_STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(T_OT_STONEFORM, { NextAction("stoneform", ACTION_EMERGENCY + 9.0f) }));
            triggers.push_back(new TriggerNode(T_TANK_PRESENCE, { NextAction("frost presence", ACTION_EMERGENCY + 8.0f) }));
            triggers.push_back(new TriggerNode(T_HORN, { NextAction("horn of winter", ACTION_HIGH) }));
            // above the stock tank's own disease triggers (ACTION_HIGH + 2) and its Death Strike on high unholy runes (ACTION_HIGH + 1)
            triggers.push_back(new TriggerNode(T_OT_FEVER, { NextAction("icy touch", ACTION_HIGH + 2.6f) }));
            triggers.push_back(new TriggerNode(T_OT_PLAGUE, { NextAction("plague strike", ACTION_HIGH + 2.5f) }));
            triggers.push_back(new TriggerNode(T_OT_PEST, { NextAction("pestilence", ACTION_HIGH + 2.4f) }));
            triggers.push_back(new TriggerNode(T_OT_DEATH_STRIKE, { NextAction("death strike", ACTION_HIGH + 1.5f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuDeathKnightMultiplier(botAI));
        }
    };

    class TofuDailiesNonCombatStrategy : public Strategy
    {
    public:
        TofuDailiesNonCombatStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return NC_STRATEGY; }
        uint32 GetType() const override { return STRATEGY_TYPE_NONCOMBAT; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(T_PRESENCE, { NextAction("unholy presence", 22.0f) }));
            triggers.push_back(new TriggerNode(T_TANK_PRESENCE, { NextAction("frost presence", 22.0f) }));
            // above stock grind's "attack anything" (4.0)
            triggers.push_back(new TriggerNode(T_QUEST_TARGET, { NextAction(A_ENGAGE, 4.5f) }));
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuDeathKnightMultiplier(botAI));
        }
    };

    // Every dailies bot without a death knight variant, in both engines, on top of its stock spec strategies: grind-mode quest target and opener, and take-off and landing with its master.
    class TofuDailiesAssistStrategy : public Strategy
    {
    public:
        TofuDailiesAssistStrategy(PlayerbotAI* botAI) : Strategy(botAI)
        {
            actionNodeFactories.Add(new TofuFeralCureNodeFactory());
        }

        std::string const getName() override { return ASSIST_STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            // Out of combat (the trigger checks it): above stock grind's "attack anything" (4.0).
            triggers.push_back(new TriggerNode(T_QUEST_TARGET, { NextAction(A_ENGAGE, 4.5f) }));
            // In combat: above stock reach melee and reach spell, as the death knight grind pull.
            triggers.push_back(new TriggerNode(T_OPENER, { NextAction(A_OPENER, ACTION_HIGH + 6.0f) }));
            // BotPassiveFollow.cpp's take-off and landing step, as in passive follow.
            triggers.push_back(new TriggerNode(TofuBots::PassiveFollow::FLY, { NextAction(TofuBots::PassiveFollow::FLY, ACTION_MOVE + 6.0f) }));

            // Class rules (the class is fixed; the spec is read when the strategies are built, which a talent change redoes).
            Player* bot = botAI->GetBot();
            switch (bot ? bot->getClass() : 0)
            {
                case CLASS_WARRIOR:
                    triggers.push_back(new TriggerNode(T_COMMANDING, { NextAction("commanding shout", ACTION_HIGH + 8.0f) }));
                    triggers.push_back(new TriggerNode(T_SUNDER, { NextAction("sunder armor", ACTION_HIGH + 7.0f) }));
                    break;
                case CLASS_DRUID:
                    if (AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_BALANCE)
                    {
                        triggers.push_back(new TriggerNode("mark of the wild on party", { NextAction("mark of the wild on party", ACTION_HIGH + 4.0f) }));
                        triggers.push_back(new TriggerNode("mark of the wild", { NextAction("mark of the wild", ACTION_HIGH + 4.0f) }));
                        triggers.push_back(new TriggerNode(T_THORNS, { NextAction(A_THORNS, ACTION_HIGH + 3.0f) }));
                    }
                    else if (AiFactory::GetPlayerSpecTab(bot) == DRUID_TAB_FERAL)
                    {
                        // Stock "cure" relevances (DruidCureStrategy); the triggers hold them to out of combat.
                        triggers.push_back(new TriggerNode(T_FERAL_CURSE, { NextAction(A_FERAL_CURSE, 57.0f) }));
                        triggers.push_back(new TriggerNode(T_FERAL_POISON, { NextAction(A_FERAL_ABOLISH, 51.0f) }));
                    }
                    break;
                case CLASS_ROGUE:
                    triggers.push_back(new TriggerNode(T_STEALTHED, { NextAction(A_UNSTEALTH, ACTION_HIGH + 9.0f) }));
                    break;
                default:
                    break;
            }
        }

        void InitMultipliers(std::vector<Multiplier*>& multipliers) override
        {
            multipliers.push_back(new TofuAssistMultiplier(botAI));
        }
    };

    // On every player-owned bot of every class, in both engines: the whisper command and the 2-second re-apply.
    class TofuDailiesToggleStrategy : public Strategy
    {
    public:
        TofuDailiesToggleStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return TOGGLE_STRATEGY; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(TOGGLE, { NextAction(ACT_TOGGLE, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(PASSIVE_TOGGLE, { NextAction(ACT_PASSIVE_TOGGLE, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(SYNC, { NextAction(SYNC, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(OFFTANK_CHECK, { NextAction(SYNC, ACTION_PASSTHROUGH) }));
        }
    };

    // ---------------------------------------------------------------- registration

    class ToggleStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        ToggleStrategyContext()
        {
            creators[TOGGLE_STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDailiesToggleStrategy(botAI); };
        }
    };

    class ToggleTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        ToggleTriggerContext()
        {
            creators[TOGGLE] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, TOGGLE); };
            creators[PASSIVE_TOGGLE] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, PASSIVE_TOGGLE); };
            creators[SYNC] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, SYNC, SyncNeeded, SYNC_INTERVAL_MS); };
            creators[OFFTANK_CHECK] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, OFFTANK_CHECK, OfftankChangeNeeded); };
        }
    };

    class ToggleActionContext : public NamedObjectContext<Action>
    {
    public:
        ToggleActionContext()
        {
            creators[ACT_TOGGLE] = [](PlayerbotAI* botAI) -> Action* { return new TofuDailiesToggleAction(botAI); };
            creators[ACT_PASSIVE_TOGGLE] = [](PlayerbotAI* botAI) -> Action* { return new TofuPassiveFollowToggleAction(botAI); };
            creators[SYNC] = [](PlayerbotAI* botAI) -> Action* { return new TofuDailiesSyncAction(botAI); };
        }
    };

    // dailies assist and the quest target, engage, and opener it shares with the death knight "dailies nc": all ten registries.
    class AssistStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        AssistStrategyContext()
        {
            creators[ASSIST_STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDailiesAssistStrategy(botAI); };
        }
    };

    class AssistTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        AssistTriggerContext()
        {
            creators[T_QUEST_TARGET] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, T_QUEST_TARGET, QuestTargetWaiting, QUEST_TARGET_INTERVAL_MS); };
            creators[T_OPENER] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, T_OPENER, OpenerWanted); };
            creators[T_COMMANDING] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, T_COMMANDING, WarriorCommandingShout); };
            creators[T_SUNDER] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, T_SUNDER, WarriorBigBossSunder); };
            creators[T_THORNS] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, T_THORNS, ThornsWanted, 2000); };
            creators[T_STEALTHED] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, T_STEALTHED, RogueStealthed); };
            creators[T_FERAL_POISON] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, T_FERAL_POISON, FeralPoisonWanted, 2000); };
            creators[T_FERAL_CURSE] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, T_FERAL_CURSE, FeralCurseWanted, 2000); };
        }
    };

    class AssistActionContext : public NamedObjectContext<Action>
    {
    public:
        AssistActionContext()
        {
            creators[A_ENGAGE] = [](PlayerbotAI* botAI) -> Action* { return new TofuDailiesEngageAction(botAI); };
            creators[A_OPENER] = [](PlayerbotAI* botAI) -> Action* { return new TofuDailiesOpenerAction(botAI); };
            creators[A_THORNS] = [](PlayerbotAI* botAI) -> Action* { return new TofuThornsOnTankAction(botAI); };
            creators[A_UNSTEALTH] = [](PlayerbotAI* botAI) -> Action* { return new TofuUnstealthAction(botAI); };
            creators[A_FERAL_ABOLISH] = [](PlayerbotAI* botAI) -> Action* { return new TofuFeralCureAction(botAI, A_FERAL_ABOLISH, "abolish poison", DISPEL_POISON); };
            creators[A_FERAL_CURE_POISON] = [](PlayerbotAI* botAI) -> Action* { return new TofuFeralCureAction(botAI, A_FERAL_CURE_POISON, "cure poison", DISPEL_POISON); };
            creators[A_FERAL_CURSE] = [](PlayerbotAI* botAI) -> Action* { return new TofuFeralCureAction(botAI, A_FERAL_CURSE, "remove curse", DISPEL_CURSE); };
        }
    };

    class DailiesStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        DailiesStrategyContext()
        {
            creators["dailies frost"] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDailiesFrostStrategy(botAI); };
            creators["dailies unholy"] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDailiesUnholyStrategy(botAI); };
            creators[OFFTANK_STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDailiesOfftankStrategy(botAI); };
            creators[NC_STRATEGY] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuDailiesNonCombatStrategy(botAI); };
        }
    };

    class DailiesTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        DailiesTriggerContext()
        {
            Add(T_PRESENCE, PresenceMissing);
            Add(T_DEATH_PACT, DeathPactTime);
            Add(T_DEFENSIVE, DefensiveTime);
            Add(T_GRIND_PULL, GrindPull);
            Add(T_RUNNING, RunningIn);
            Add(T_SINGLE, SingleInMelee);
            Add(T_AOE, AoeMode);
            Add(T_ELITE, EliteMode);
            Add(T_ELITE_FEVER, EliteNoFever);
            Add(T_ELITE_PLAGUE, EliteNoPlague);
            Add(T_RUNE_STRIKE, EliteRuneStrike);
            Add(T_PEST_SPREAD, PestilenceSpread);
            Add(T_PEST_REFRESH, PestilenceRefresh);
            Add(T_FROST_PEST_SPREAD, FrostPestilenceSpread);
            Add(T_FROST_PEST_REFRESH, FrostPestilenceRefresh);
            Add(T_ELITE_FEVER_EXPIRING, EliteFeverExpiring);
            Add(T_ELITE_PLAGUE_EXPIRING, ElitePlagueExpiring);
            Add(T_ELITE_GLYPH_REFRESH, EliteGlyphRefresh);
            Add(T_PACK_FEVER, PackNoFever);
            Add(T_PACK_PLAGUE, PackNoPlague);
            Add(T_PACK_PEST, PackPestilence);
            Add(T_BIG_BOSS, BigBossMode);
            Add(T_TANK_PRESENCE, TankPresenceMissing);
            Add(T_SPREAD_FEVER, SpreadNoFever);
            Add(T_SPREAD_PLAGUE, SpreadNoPlague);
            Add(T_SPREAD_PEST, SpreadPestilence);
            Add(T_BIG_BOSS_COOLDOWNS, BigBossCooldowns);
            Add(T_AMZ, AntiMagicZoneTime);
            Add(T_ELITE_AOE, EliteAoe);
            Add(T_HORN, HornReady);
            Add(T_OT_STONEFORM, OfftankStoneform);
            Add(T_OT_FEVER, OfftankFever);
            Add(T_OT_PLAGUE, OfftankPlague);
            Add(T_OT_PEST, OfftankPestilence);
            Add(T_OT_DEATH_STRIKE, OfftankDeathStrike);
        }

    private:
        void Add(std::string const& name, bool (*predicate)(PlayerbotAI*, Player*), int32 interval = 1)
        {
            creators[name] = [name, predicate, interval](PlayerbotAI* botAI) -> Trigger* { return new TofuDailiesTrigger(botAI, name, predicate, interval); };
        }
    };

    class DailiesActionContext : public NamedObjectContext<Action>
    {
    public:
        DailiesActionContext()
        {
            creators[A_MIND_FREEZE] = [](PlayerbotAI* botAI) -> Action* { return new TofuLockedSpellAction(botAI, "mind freeze", LockKind::Interrupt, INTERRUPT_LOCK_MS, true); };
            creators[A_DEATH_GRIP] = [](PlayerbotAI* botAI) -> Action* { return new TofuLockedSpellAction(botAI, "death grip", LockKind::Pull, PULL_LOCK_MS, false); };
            creators[A_DARK_COMMAND] = [](PlayerbotAI* botAI) -> Action* { return new TofuLockedSpellAction(botAI, "dark command", LockKind::Pull, PULL_LOCK_MS, false); };
            creators[A_DEATHCHILL] = [](PlayerbotAI* botAI) -> Action* { return new TofuDeathchillAction(botAI); };
            creators[A_RAISE_DEAD] = [](PlayerbotAI* botAI) -> Action* { return new TofuSelfSpellAction(botAI, "raise dead"); };
            creators[A_DEATH_PACT] = [](PlayerbotAI* botAI) -> Action* { return new TofuSelfSpellAction(botAI, "death pact"); };
            creators[A_AMS] = [](PlayerbotAI* botAI) -> Action* { return new TofuAntiMagicShellAction(botAI); };
            creators[A_IBF] = [](PlayerbotAI* botAI) -> Action* { return new TofuIceboundFortitudeAction(botAI); };
            creators[A_AMZ] = [](PlayerbotAI* botAI) -> Action* { return new TofuSelfSpellAction(botAI, "anti-magic zone"); };
            creators[A_REACH_SPREAD] = [](PlayerbotAI* botAI) -> Action* { return new TofuReachSpreadAction(botAI); };
            creators[A_ERW_FOR_AMZ] = [](PlayerbotAI* botAI) -> Action* { return new TofuErwForAmzAction(botAI); };
            for (std::string const& spell : SPREAD_SPELLS)
                creators[A_SPREAD_PREFIX + spell] = [spell](PlayerbotAI* botAI) -> Action* { return new TofuSpreadSpellAction(botAI, spell); };
            for (std::string const& spell : RUNE_SPELLS)
                creators[A_BLOOD_TAP_PREFIX + spell] = [spell](PlayerbotAI* botAI) -> Action* { return new TofuBloodTapForAction(botAI, spell); };
        }
    };

    void AppendToggleStrategy(std::string& list)
    {
        if (list.find(TOGGLE_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += TOGGLE_ENTRY;
    }

    template <class Ctx>
    void RegisterToggleIn()
    {
        Ctx::sharedStrategyContexts.Add(new ToggleStrategyContext());
        Ctx::sharedTriggerContexts.Add(new ToggleTriggerContext());
        Ctx::sharedActionContexts.Add(new ToggleActionContext());
        Ctx::sharedStrategyContexts.Add(new AssistStrategyContext());
        Ctx::sharedTriggerContexts.Add(new AssistTriggerContext());
        Ctx::sharedActionContexts.Add(new AssistActionContext());
    }
}

class TofuBotDailies_WorldScript : public WorldScript
{
public:
    TofuBotDailies_WorldScript() : WorldScript("TofuBotDailies_WorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        bool const enabled = registered ? settings.enable : false;
        LoadSettings();
        // Registration happens once at startup; .reload config cannot turn the feature on after that.
        if (registered && !enabled)
            settings.enable = false;
    }

    void OnStartup() override
    {
        TofuBots::Toggles::Load();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        if (registered)
        {
            if (appended)
                AppendAll();
            return;
        }
        registered = true;
        if (!settings.enable)
            return;

        RegisterToggleIn<WarriorAiObjectContext>();
        RegisterToggleIn<PaladinAiObjectContext>();
        RegisterToggleIn<DruidAiObjectContext>();
        RegisterToggleIn<DKAiObjectContext>();
        RegisterToggleIn<HunterAiObjectContext>();
        RegisterToggleIn<MageAiObjectContext>();
        RegisterToggleIn<PriestAiObjectContext>();
        RegisterToggleIn<RogueAiObjectContext>();
        RegisterToggleIn<ShamanAiObjectContext>();
        RegisterToggleIn<WarlockAiObjectContext>();

        TofuBots::PassiveFollow::Register();

        DKAiObjectContext::sharedStrategyContexts.Add(new DailiesStrategyContext());
        DKAiObjectContext::sharedTriggerContexts.Add(new DailiesTriggerContext());
        DKAiObjectContext::sharedActionContexts.Add(new DailiesActionContext());

        AppendAll();
        appended = true;
        LOG_INFO("module", "TofuBotsAdjustments: dailies enabled (variants: dailies frost, dailies unholy, dailies assist; passive follow toggle; big boss level {} or higher with more than {} health).", settings.bigBossLevel, settings.bigBossMinHealth);
    }

private:
    static void AppendAll()
    {
        AppendToggleStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendToggleStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

    bool registered = false;
    bool appended = false;
};

namespace TofuBots::Dailies
{
    bool IsBigBoss(Unit* unit)
    {
        return ::IsBigBoss(unit);
    }

    bool InBigBossFight(Player* bot)
    {
        if (!bot)
            return false;
        uint64 const key = bot->GetGUID().GetRawValue();
        uint32 const now = getMSTime();
        {
            std::lock_guard<std::mutex> guard(bigBossLock);
            auto it = bigBossCache.find(key);
            if (it != bigBossCache.end() && getMSTimeDiff(it->second.first, now) < BIG_BOSS_CACHE_MS)
                return it->second.second;
        }
        bool const result = CheckBigBossFight(bot);
        std::lock_guard<std::mutex> guard(bigBossLock);
        bigBossCache[key] = { now, result };
        // Entries of bots that logged out are dropped once stale.
        if (bigBossCache.size() > 256)
            for (auto it = bigBossCache.begin(); it != bigBossCache.end();)
                it = getMSTimeDiff(it->second.first, now) >= BIG_BOSS_CACHE_MS ? bigBossCache.erase(it) : std::next(it);
        return result;
    }
}

void AddSC_tofubots_dailies()
{
    new TofuBotDailies_WorldScript();
}
