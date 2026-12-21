/*
 * mod-tofubots-adjustments (Tofu Worldview): "mark" and "tag" for a player's own bots (altbots, class bots, autonomous alts while grouped with him). Chris, 2026-12-19.
 *
 * A group command (Unbot's Mark button sends it in party chat) on the master's current target: one bot does it, chosen by the first bot that hears the command (the pick is shared for PICK_WINDOW_MS, so the other bots do nothing).
 *  - Hunter's Mark is the only player spell that marks a mob without pulling it (Spell.dbc read 2026-12-19: every class spell on an enemy with "no initial aggro" or "no threat"; the rest are procs, attacks, crowd control, or Mark of Blood). So the pick looks only at the hunters among the master's own bots in the group, on his map: none gives "No hunter in your group can mark <target>."; none with Hunter's Mark gives "No hunter in your group knows Hunter's Mark.". The best mark wins: highest rank, then most Improved Hunter's Mark points, then the Glyph of Hunter's Mark, then a hunter already in range, then the nearest. A hunter on Full Stay ("stay") out of range, or without the mana, is skipped ("No hunter in your group can mark <target> right now (...)." when none is left). It always casts, also on a mob that is already marked, so a better mark replaces a weaker one.
 *  - "tag" (Unbot's Non-damaging Tag button) pulls the master's target with a spell that does no damage (Spell.dbc read 2026-12-19; left out: Hand of Reckoning and Faerie Fire (Feral) in Bear Form, whose tooltips say they deal damage, Chains of Ice (Frost Fever), Judgements, crowd control, interrupts, dispels, and melee-only spells). Nothing happens when a member of the master's group is already in combat with it. Order: a tank's own taunt (Taunt in Defensive Stance, Growl in bear form, Dark Command) when the group has one; then the debuffs (Faerie Fire, Faerie Fire (Feral) in Cat Form, Curse of Weakness, Curse of Tongues, Curse of the Elements, Curse of Exhaustion, Concussive Shot, Scorpid Sting, Slow); then other taunts (Distracting Shot, Taunt, Dark Command, Growl); Death Grip last. Within a step a bot already in range first, then the list order, then the nearest. Right after the cast the tagger stops attacking (auto attack and Auto Shot off, no target), and again on its next tick; then its stance decides (Aggressive attacks, Defensive fights once the mob hits anyone in the group, Pacifist and Passive stay out). Bots on Passive are never picked (Chris, 2026-12-20; Pacifist, Defensive, and Aggressive bots are); when only Passive bots could: "No one in your group can tag <target>: bots set to Passive don't tag.". When no one can: "No one in your group can tag <target> without damaging it." or "No one in your group can tag <target> right now (...).". "mark" picks hunters on any stance.
 *  - The chosen bot gets a job ("tofu mark tag job"): it walks into range (not on Full Stay), casts, and says "Hunter's Mark on <target>." or "Tagged <target> with <spell>."; after JOB_TIMEOUT_MS without a cast it gives up and says so.
 * No playerbots file is edited and there is no conf key: the strategy "tofu mark tag" is registered into the ten class registries on the first world tick and appended to playerbots' CombatStrategies and NonCombatStrategies every tick.
 */

#include "Group.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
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

#include "BotRiding.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    // ---------------------------------------------------------------- names and numbers

    char const* const STRATEGY_NAME = "tofu mark tag";
    char const* const STRATEGY_ENTRY = "+tofu mark tag";
    char const* const CMD_MARK = "mark";
    char const* const A_MARK = "tofu mark";
    char const* const CMD_TAG = "tag";
    char const* const A_TAG = "tofu tag";
    char const* const T_JOB = "tofu mark tag job";
    char const* const A_JOB = "tofu mark tag job";
    char const* const STAY = "stay"; // Full Stay

    constexpr uint32 PICK_WINDOW_MS = 3000; // one pick per master and command within this time
    constexpr uint32 JOB_TIMEOUT_MS = 15000;
    constexpr float APPROACH_MARGIN = 4.0f; // walks to this much inside the spell's range

    // Spell IDs read from Spell.dbc and SkillLineAbility.dbc, 2026-12-19.
    uint32 const HUNTERS_MARK[] = { 1130, 14323, 14324, 14325, 53338 };    // ranks 1 to 5
    uint32 const IMPROVED_HUNTERS_MARK[] = { 19421, 19422, 19423 };        // talent ranks 1 to 3
    constexpr uint32 GLYPH_OF_HUNTERS_MARK = 56829;

    // Non-damaging tag spells (Spell.dbc, 2026-12-19), in the order tried within a step.
    enum class TagForm
    {
        Any,
        Caster,   // no form, Moonkin Form, or Tree of Life (Faerie Fire)
        Cat,      // Faerie Fire (Feral): damages in bear form
        Bear,     // Growl
        Defensive // Taunt: Defensive Stance
    };

    enum class TagStep
    {
        Debuff = 1,
        Taunt = 2,     // step 0 when the bot is a tank
        DeathGrip = 3
    };

    struct TagSpell
    {
        uint8 cls;
        std::vector<uint32> ids; // ranks, lowest first
        TagStep step;
        TagForm form;
    };

    std::vector<TagSpell> const TAG_SPELLS = {
        { CLASS_DRUID, { 770 }, TagStep::Debuff, TagForm::Caster },                                                      // Faerie Fire
        { CLASS_DRUID, { 16857 }, TagStep::Debuff, TagForm::Cat },                                                       // Faerie Fire (Feral)
        { CLASS_WARLOCK, { 702, 1108, 6205, 7646, 11707, 11708, 27224, 30909, 50511 }, TagStep::Debuff, TagForm::Any }, // Curse of Weakness
        { CLASS_WARLOCK, { 1714, 11719 }, TagStep::Debuff, TagForm::Any },                                               // Curse of Tongues
        { CLASS_WARLOCK, { 1490, 11721, 11722, 27228, 47865 }, TagStep::Debuff, TagForm::Any },                          // Curse of the Elements
        { CLASS_WARLOCK, { 18223 }, TagStep::Debuff, TagForm::Any },                                                     // Curse of Exhaustion
        { CLASS_HUNTER, { 5116 }, TagStep::Debuff, TagForm::Any },                                                       // Concussive Shot
        { CLASS_HUNTER, { 3043 }, TagStep::Debuff, TagForm::Any },                                                       // Scorpid Sting
        { CLASS_MAGE, { 31589 }, TagStep::Debuff, TagForm::Any },                                                        // Slow
        { CLASS_HUNTER, { 20736 }, TagStep::Taunt, TagForm::Any },                                                       // Distracting Shot
        { CLASS_WARRIOR, { 355 }, TagStep::Taunt, TagForm::Defensive },                                                  // Taunt
        { CLASS_DEATH_KNIGHT, { 56222 }, TagStep::Taunt, TagForm::Any },                                                 // Dark Command
        { CLASS_DRUID, { 6795 }, TagStep::Taunt, TagForm::Bear },                                                        // Growl
        { CLASS_DEATH_KNIGHT, { 49576 }, TagStep::DeathGrip, TagForm::Any },                                             // Death Grip
    };

    enum class Kind
    {
        Mark,
        Tag
    };

    // ---------------------------------------------------------------- shared state

    struct Job
    {
        Kind kind = Kind::Mark;
        ObjectGuid target;
        uint32 spellId = 0;
        uint32 startMs = 0;
        bool stopPending = false; // tag: cast done, stop attacking once more on the next tick
    };

    std::mutex stateLock;
    struct Pick
    {
        ObjectGuid target;
        uint32 atMs = 0;
    };
    std::map<std::pair<ObjectGuid, int>, Pick> picks; // (master, kind) to the last pick
    std::unordered_map<ObjectGuid, Job> jobs;            // by bot

    // True for the first bot to hear this master's command on this target (empty: no target) within PICK_WINDOW_MS; it makes the pick for the group. Also drops jobs older than JOB_TIMEOUT_MS plus PICK_WINDOW_MS (a bot that logged out or lost the strategy).
    bool ClaimPick(Player* master, Kind kind, ObjectGuid target)
    {
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> guard(stateLock);
        for (auto it = jobs.begin(); it != jobs.end();)
            it = getMSTimeDiff(it->second.startMs, now) > JOB_TIMEOUT_MS + PICK_WINDOW_MS ? jobs.erase(it) : std::next(it);
        auto const key = std::make_pair(master->GetGUID(), static_cast<int>(kind));
        auto it = picks.find(key);
        if (it != picks.end() && it->second.target == target && getMSTimeDiff(it->second.atMs, now) < PICK_WINDOW_MS)
            return false;
        picks[key] = Pick{ target, now };
        return true;
    }

    void GiveJob(Player* bot, Job const& job)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        jobs[bot->GetGUID()] = job;
    }

    bool PeekJob(Player* bot, Job& out)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        auto it = jobs.find(bot->GetGUID());
        if (it == jobs.end())
            return false;
        out = it->second;
        return true;
    }

    void DropJob(Player* bot)
    {
        std::lock_guard<std::mutex> guard(stateLock);
        jobs.erase(bot->GetGUID());
    }

    // ---------------------------------------------------------------- helpers

    bool IsOwnBotOf(Player* bot, Player* master)
    {
        if (!bot || !master || bot == master || !TofuBots::IsClientPlayer(master))
            return false;
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        return botAI && botAI->GetMaster() == master && TofuBots::IsOwnBot(bot);
    }

    uint32 HighestKnown(Player* bot, uint32 const* ids, size_t count, size_t* rank = nullptr)
    {
        for (size_t i = count; i > 0; --i)
            if (bot->HasSpell(ids[i - 1]))
            {
                if (rank)
                    *rank = i;
                return ids[i - 1];
            }
        if (rank)
            *rank = 0;
        return 0;
    }

    float SpellRange(uint32 spellId, Player* caster)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        return info ? info->GetMaxRange(false, caster) : 0.0f;
    }

    std::string SpellName(uint32 spellId)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        return info ? info->SpellName[0] : "my spell";
    }

    // Enough mana, rage, energy, or runic power for the spell now (runes are not checked).
    bool EnoughPower(Player* bot, uint32 spellId)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || info->PowerType >= MAX_POWERS || info->PowerType == POWER_RUNE)
            return true;
        int32 const cost = info->CalcPowerCost(bot, info->GetSchoolMask());
        return cost <= 0 || static_cast<int32>(bot->GetPower(Powers(info->PowerType))) >= cost;
    }

    bool InRange(Player* bot, Unit* target, float range) { return bot->GetDistance(target) <= range && bot->IsWithinLOSInMap(target); }

    bool OnFullStay(Player* bot)
    {
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        return botAI && botAI->HasStrategy(STAY, BOT_STATE_NON_COMBAT);
    }

    // On the Passive stance (BotPassive.cpp; the stock name, so this also matches stock passive).
    bool OnPassive(Player* bot)
    {
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        return botAI && (botAI->HasStrategy("passive", BOT_STATE_NON_COMBAT) || botAI->HasStrategy("passive", BOT_STATE_COMBAT));
    }

    // The master's own bots in his group that are alive and on the target's map.
    std::vector<Player*> GroupBots(Player* master, Unit* target)
    {
        std::vector<Player*> bots;
        Group* group = master->GetGroup();
        if (!group)
            return bots;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || !member->IsInWorld() || !member->IsAlive() || member->GetMap() != target->GetMap())
                continue;
            if (IsOwnBotOf(member, master))
                bots.push_back(member);
        }
        return bots;
    }

    // ---------------------------------------------------------------- mark

    struct MarkCandidate
    {
        Player* bot = nullptr;
        uint32 spellId = 0;
        size_t rank = 0;
        size_t improved = 0;
        bool glyph = false;
        bool inRange = false;
        float distance = 0.0f;
    };

    // Picks the hunter for the master's "mark" and gives it the job, or tells the master why no one can.
    void PickMark(PlayerbotAI* tellerAI, Player* master, Unit* target)
    {
        std::vector<MarkCandidate> candidates;
        bool anyHunter = false;
        for (Player* bot : GroupBots(master, target))
        {
            if (bot->getClass() != CLASS_HUNTER)
                continue;
            anyHunter = true;
            MarkCandidate c;
            c.bot = bot;
            c.spellId = HighestKnown(bot, HUNTERS_MARK, std::size(HUNTERS_MARK), &c.rank);
            if (!c.spellId || !EnoughPower(bot, c.spellId))
                continue;
            HighestKnown(bot, IMPROVED_HUNTERS_MARK, std::size(IMPROVED_HUNTERS_MARK), &c.improved);
            c.glyph = bot->HasAura(GLYPH_OF_HUNTERS_MARK);
            c.inRange = InRange(bot, target, SpellRange(c.spellId, bot));
            c.distance = bot->GetDistance(target);
            if (!c.inRange && OnFullStay(bot))
                continue;
            candidates.push_back(c);
        }
        std::string const name = target->GetName();
        if (!anyHunter)
        {
            tellerAI->TellMaster("No hunter in your group can mark " + name + ".");
            return;
        }
        if (candidates.empty())
        {
            bool known = false;
            for (Player* bot : GroupBots(master, target))
                if (bot->getClass() == CLASS_HUNTER && HighestKnown(bot, HUNTERS_MARK, std::size(HUNTERS_MARK)))
                    known = true;
            tellerAI->TellMaster(known ? "No hunter in your group can mark " + name + " right now (out of range on Full Stay, or out of mana)." : "No hunter in your group knows Hunter's Mark.");
            return;
        }
        std::sort(candidates.begin(), candidates.end(), [](MarkCandidate const& a, MarkCandidate const& b)
        {
            if (a.rank != b.rank)
                return a.rank > b.rank;
            if (a.improved != b.improved)
                return a.improved > b.improved;
            if (a.glyph != b.glyph)
                return a.glyph;
            if (a.inRange != b.inRange)
                return a.inRange;
            return a.distance < b.distance;
        });
        Job job;
        job.kind = Kind::Mark;
        job.target = target->GetGUID();
        job.spellId = candidates.front().spellId;
        job.startMs = getMSTime();
        GiveJob(candidates.front().bot, job);
    }

    // ---------------------------------------------------------------- tag

    bool FormFits(Player* bot, TagForm form)
    {
        ShapeshiftForm const now = bot->GetShapeshiftForm();
        switch (form)
        {
            case TagForm::Caster:
                return now == FORM_NONE || now == FORM_MOONKIN || now == FORM_TREE;
            case TagForm::Cat:
                return now == FORM_CAT;
            case TagForm::Bear:
                return now == FORM_BEAR || now == FORM_DIREBEAR;
            case TagForm::Defensive:
                return now == FORM_DEFENSIVESTANCE;
            default:
                return true;
        }
    }

    struct TagCandidate
    {
        Player* bot = nullptr;
        uint32 spellId = 0;
        int step = 0;
        size_t order = 0;
        bool inRange = false;
        float distance = 0.0f;
    };

    // True when the master or anyone in his group is already fighting the target.
    bool GroupFights(Player* master, Unit* target)
    {
        if (master->IsInCombatWith(target))
            return true;
        Group* group = master->GetGroup();
        if (!group)
            return false;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (member && member->IsInWorld() && member->GetMap() == target->GetMap() && member->IsInCombatWith(target))
                return true;
        }
        return false;
    }

    // Picks the bot and spell for the master's "tag" and gives it the job, or tells the master why no one can.
    void PickTag(PlayerbotAI* tellerAI, Player* master, Unit* target)
    {
        if (GroupFights(master, target))
            return;
        std::vector<TagCandidate> candidates;
        bool anyKnown = false;
        bool anyPassive = false;
        for (Player* bot : GroupBots(master, target))
        {
            // Passive bots never tag (Chris, 2026-12-20); Pacifist, Defensive, and Aggressive bots do.
            if (OnPassive(bot))
            {
                anyPassive = true;
                continue;
            }
            bool const tank = PlayerbotAI::IsTank(bot);
            bool const stays = OnFullStay(bot);
            for (size_t i = 0; i < TAG_SPELLS.size(); ++i)
            {
                TagSpell const& entry = TAG_SPELLS[i];
                if (entry.cls != bot->getClass())
                    continue;
                uint32 const spellId = HighestKnown(bot, entry.ids.data(), entry.ids.size());
                if (!spellId)
                    continue;
                anyKnown = true;
                if (!FormFits(bot, entry.form) || bot->GetSpellHistory()->HasCooldown(spellId) || !EnoughPower(bot, spellId))
                    continue;
                TagCandidate c;
                c.bot = bot;
                c.spellId = spellId;
                c.step = entry.step == TagStep::Taunt && tank ? 0 : static_cast<int>(entry.step);
                c.order = i;
                c.inRange = InRange(bot, target, SpellRange(spellId, bot));
                c.distance = bot->GetDistance(target);
                if (!c.inRange && stays)
                    continue;
                candidates.push_back(c);
            }
        }
        std::string const name = target->GetName();
        if (candidates.empty() && !anyKnown && anyPassive)
        {
            tellerAI->TellMaster("No one in your group can tag " + name + ": bots set to Passive don't tag.");
            return;
        }
        if (candidates.empty())
        {
            tellerAI->TellMaster(anyKnown ? "No one in your group can tag " + name + " right now (out of range on Full Stay, wrong form or stance, on cooldown, or out of power)." : "No one in your group can tag " + name + " without damaging it.");
            return;
        }
        std::sort(candidates.begin(), candidates.end(), [](TagCandidate const& a, TagCandidate const& b)
        {
            if (a.step != b.step)
                return a.step < b.step;
            if (a.inRange != b.inRange)
                return a.inRange;
            if (a.order != b.order)
                return a.order < b.order;
            return a.distance < b.distance;
        });
        Job job;
        job.kind = Kind::Tag;
        job.target = target->GetGUID();
        job.spellId = candidates.front().spellId;
        job.startMs = getMSTime();
        GiveJob(candidates.front().bot, job);
    }

    // The tagger stops attacking: auto attack and Auto Shot off, no current target.
    void StopAttacking(Player* bot, PlayerbotAI* botAI)
    {
        bot->AttackStop();
        bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
        botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
        bot->SetSelection(ObjectGuid::Empty);
    }

    // ---------------------------------------------------------------- actions

    class TofuMarkAction : public Action
    {
    public:
        TofuMarkAction(PlayerbotAI* botAI) : Action(botAI, A_MARK) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!IsOwnBotOf(bot, master) || event.getOwner() != master || bot->GetMap() != master->GetMap())
                return false;
            Unit* target = ObjectAccessor::GetUnit(*master, master->GetTarget());
            bool const valid = target && target->IsAlive() && target->GetMap() == master->GetMap() && master->IsValidAttackTarget(target);
            if (!ClaimPick(master, Kind::Mark, valid ? target->GetGUID() : ObjectGuid::Empty))
                return true;
            if (!valid)
            {
                botAI->TellMaster("Target what you want marked first.");
                return true;
            }
            PickMark(botAI, master, target);
            return true;
        }
    };

    class TofuTagAction : public Action
    {
    public:
        TofuTagAction(PlayerbotAI* botAI) : Action(botAI, A_TAG) {}

        bool Execute(Event event) override
        {
            Player* master = botAI->GetMaster();
            if (!IsOwnBotOf(bot, master) || event.getOwner() != master || bot->GetMap() != master->GetMap())
                return false;
            Unit* target = ObjectAccessor::GetUnit(*master, master->GetTarget());
            bool const valid = target && target->IsAlive() && target->GetMap() == master->GetMap() && master->IsValidAttackTarget(target);
            if (!ClaimPick(master, Kind::Tag, valid ? target->GetGUID() : ObjectGuid::Empty))
                return true;
            if (!valid)
            {
                botAI->TellMaster("Target what you want tagged first.");
                return true;
            }
            PickTag(botAI, master, target);
            return true;
        }
    };

    class TofuJobTrigger : public Trigger
    {
    public:
        TofuJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, T_JOB) {}

        bool IsActive() override
        {
            Job job;
            return bot && PeekJob(bot, job);
        }
    };

    class TofuJobAction : public MovementAction
    {
    public:
        TofuJobAction(PlayerbotAI* botAI) : MovementAction(botAI, A_JOB) {}

        bool Execute(Event /*event*/) override
        {
            Job job;
            if (!bot || !PeekJob(bot, job))
                return false;
            if (job.stopPending)
            {
                StopAttacking(bot, botAI);
                DropJob(bot);
                return true;
            }
            Unit* target = ObjectAccessor::GetUnit(*bot, job.target);
            if (!target || !target->IsAlive() || !bot->IsAlive() || !bot->IsValidAttackTarget(target))
            {
                DropJob(bot);
                return false;
            }
            std::string const name = target->GetName();
            if (getMSTimeDiff(job.startMs, getMSTime()) > JOB_TIMEOUT_MS)
            {
                DropJob(bot);
                botAI->TellMaster("I could not use " + SpellName(job.spellId) + " on " + name + " in time.");
                return false;
            }
            float const range = SpellRange(job.spellId, bot);
            if (!InRange(bot, target, range))
            {
                if (OnFullStay(bot))
                {
                    DropJob(bot);
                    botAI->TellMaster("I can't reach " + name + " from here.");
                    return false;
                }
                return MoveNear(target, std::max(range - APPROACH_MARGIN, 1.0f));
            }
            if (bot->isMoving())
                bot->StopMoving();
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            if (!botAI->CastSpell(job.spellId, target))
                return false; // tried again on the next tick until the timeout
            if (job.kind == Kind::Mark)
            {
                DropJob(bot);
                botAI->TellMaster("Hunter's Mark on " + name + ".");
                return true;
            }
            StopAttacking(bot, botAI);
            {
                std::lock_guard<std::mutex> guard(stateLock);
                auto it = jobs.find(bot->GetGUID());
                if (it != jobs.end())
                    it->second.stopPending = true;
            }
            botAI->TellMaster("Tagged " + name + " with " + SpellName(job.spellId) + ".");
            return true;
        }
    };

    // ---------------------------------------------------------------- registration

    class TofuMarkTagStrategy : public Strategy
    {
    public:
        TofuMarkTagStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_MARK, { NextAction(A_MARK, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_TAG, { NextAction(A_TAG, ACTION_PASSTHROUGH) }));
            // above stock reach and attack actions, below emergencies and heals
            triggers.push_back(new TriggerNode(T_JOB, { NextAction(A_JOB, ACTION_INTERRUPT + 5.0f) }));
        }
    };

    class TofuMarkTagStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuMarkTagStrategyContext()
        {
            creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuMarkTagStrategy(botAI); };
        }
    };

    class TofuMarkTagTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuMarkTagTriggerContext()
        {
            creators[CMD_MARK] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_MARK); };
            creators[CMD_TAG] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_TAG); };
            creators[T_JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuJobTrigger(botAI); };
        }
    };

    class TofuMarkTagActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuMarkTagActionContext()
        {
            creators[A_MARK] = [](PlayerbotAI* botAI) -> Action* { return new TofuMarkAction(botAI); };
            creators[A_TAG] = [](PlayerbotAI* botAI) -> Action* { return new TofuTagAction(botAI); };
            creators[A_JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuJobAction(botAI); };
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
        Ctx::sharedStrategyContexts.Add(new TofuMarkTagStrategyContext());
        Ctx::sharedTriggerContexts.Add(new TofuMarkTagTriggerContext());
        Ctx::sharedActionContexts.Add(new TofuMarkTagActionContext());
    }
}

class TofuBotMarkTag_WorldScript : public WorldScript
{
public:
    TofuBotMarkTag_WorldScript() : WorldScript("TofuBotMarkTag_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 /*diff*/) override
    {
        if (!registered)
        {
            registered = true;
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
            LOG_INFO("module", "TofuBotsAdjustments: mark and tag commands enabled (the group's best Hunter's Mark, or one spell that pulls without damage, on the master's target).");
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

void AddSC_tofubots_mark_tag()
{
    new TofuBotMarkTag_WorldScript();
}
