/*
 * mod-tofubots-adjustments (Tofu Worldview): a cast a player ordered one of his bots to make. No conf keys. See BotOrderedCast.h.
 *
 * While one runs, the controller's multiplier turns the bot's own movement, spells, and items off (BotController.cpp, Gate), the controller starts no fight, meal, or loot, and the quiet stances leave the cast alone (BotPassive.cpp, HostileCast). A fight does not end it (Chris, 2026-12-24): the bot finishes, then fights. Follow, Stay, Guard, Stop, an attack order, or another task calls it off (BotController.cpp, Hear).
 */

#include "BotOrderedCast.h"

#include "Item.h"
#include "MotionMaster.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Timer.h"

#include "LastMovementValue.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"

#include <array>
#include <atomic>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace
{
    using TofuBots::OrderedCast::Owner;
    using TofuBots::OrderedCast::Progress;

    constexpr uint32 LONGEST_MS = 60 * IN_MILLISECONDS; // a channel without an end does not hold the bot longer than this

    constexpr uint32 MAX_ORDER_AGE_MS = 10 * MINUTE * IN_MILLISECONDS; // longer than any order lives

    struct Cast
    {
        Owner owner = Owner::QuestItem;
        uint32 spell = 0;
        ObjectGuid item;
        uint32 startMs = 0;
        bool wentOff = false;
    };

    std::mutex castLock;
    std::unordered_map<ObjectGuid, Cast> casts; // by bot
    std::atomic<uint32> castCount{ 0 };         // its size: no lock while there is none
    std::array<bool (*)(Player*, uint32), static_cast<size_t>(Owner::Count)> callOffs{}; // written once at startup

    std::optional<Cast> Get(ObjectGuid guid)
    {
        if (!castCount)
            return std::nullopt;
        std::lock_guard<std::mutex> guard(castLock);
        auto it = casts.find(guid);
        return it == casts.end() ? std::nullopt : std::optional<Cast>(it->second);
    }

    // An item may cast another spell than the one it was used for, so its own GUID counts too.
    bool Matches(Cast const& cast, Spell* spell)
    {
        return spell && spell->GetSpellInfo() && (spell->GetSpellInfo()->Id == cast.spell || (cast.item && spell->m_castItemGUID == cast.item));
    }

    // Also a channel that the spell started, which has a spell ID of its own: the bot starts none itself meanwhile.
    bool Belongs(Cast const& cast, Spell* spell, CurrentSpellTypes type) { return Matches(cast, spell) || (spell && cast.wentOff && type == CURRENT_CHANNELED_SPELL); }
}

namespace TofuBots::OrderedCast
{
    void Halt(Player* bot, PlayerbotAI* botAI)
    {
        bot->GetMotionMaster()->Clear();
        bot->GetMotionMaster()->MoveIdle();
        bot->StopMoving();
        botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().Set(nullptr);
    }

    void Wait(Player* bot, Owner owner, uint32 spellId, ObjectGuid item) { Begin(bot, owner, spellId, item); }

    void Begin(Player* bot, Owner owner, uint32 spellId, ObjectGuid item)
    {
        Cast cast;
        cast.owner = owner;
        cast.spell = spellId;
        cast.item = item;
        cast.startMs = getMSTime();
        std::lock_guard<std::mutex> guard(castLock);
        casts[bot->GetGUID()] = cast;
        castCount = static_cast<uint32>(casts.size());
    }

    Progress Look(Player* bot, Owner owner)
    {
        std::optional<Cast> const cast = Get(bot->GetGUID());
        if (!cast || cast->owner != owner)
            return Progress::None;
        bool const tooLong = getMSTimeDiff(cast->startMs, getMSTime()) > LONGEST_MS;
        // A delayed spell is on its way to the target: the bot is done with it.
        for (CurrentSpellTypes const type : { CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL })
            if (Spell* spell = bot->GetCurrentSpell(type); Belongs(*cast, spell, type) && spell->getState() != SPELL_STATE_FINISHED && spell->getState() != SPELL_STATE_DELAYED && !tooLong)
                return Progress::Running;
        // A "next melee swing" spell waits for the swing, which is no cast to hold the bot for.
        return cast->wentOff || Matches(*cast, bot->GetCurrentSpell(CURRENT_MELEE_SPELL)) ? Progress::Done : Progress::Broken;
    }

    void End(ObjectGuid bot, Owner owner)
    {
        std::lock_guard<std::mutex> guard(castLock);
        auto it = casts.find(bot);
        if (it == casts.end() || it->second.owner != owner)
            return;
        casts.erase(it);
        castCount = static_cast<uint32>(casts.size());
    }

    void Break(Player* bot, Owner owner)
    {
        std::optional<Cast> const cast = Get(bot->GetGUID());
        if (!cast || cast->owner != owner)
            return;
        End(bot->GetGUID(), owner);
        for (CurrentSpellTypes const type : { CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL })
            if (Belongs(*cast, bot->GetCurrentSpell(type), type))
                bot->InterruptSpell(type, false);
    }

    bool Holds(Player* bot)
    {
        std::optional<Cast> const cast = bot ? Get(bot->GetGUID()) : std::nullopt;
        return cast && getMSTimeDiff(cast->startMs, getMSTime()) <= LONGEST_MS;
    }

    bool Is(Player* bot, Spell* spell)
    {
        std::optional<Cast> const cast = bot && spell ? Get(bot->GetGUID()) : std::nullopt;
        return cast && Belongs(*cast, spell, spell == bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) ? CURRENT_CHANNELED_SPELL : CURRENT_GENERIC_SPELL);
    }

    void RegisterCallOff(Owner owner, bool (*callOff)(Player* bot, uint32 beforeMs)) { callOffs[static_cast<size_t>(owner)] = callOff; }

    bool GivenBefore(uint32 orderMs, uint32 lineMs)
    {
        uint32 const age = getMSTimeDiff(orderMs, lineMs); // wraps around when the order is the newer one
        return age && age < MAX_ORDER_AGE_MS;
    }

    bool CallOff(Player* bot, uint32 beforeMs)
    {
        bool any = false;
        for (auto const callOff : callOffs)
            if (callOff && callOff(bot, beforeMs))
                any = true;
        return any;
    }
}

class TofuBotOrderedCast_SpellScript : public AllSpellScript
{
public:
    TofuBotOrderedCast_SpellScript() : AllSpellScript("TofuBotOrderedCast_SpellScript", { ALLSPELLHOOK_ON_CAST }) {}

    // Runs once a spell has gone off, on the caster's map thread; a channel starts here.
    void OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* /*info*/, bool /*skipCheck*/) override
    {
        if (!castCount || !spell || !caster || !caster->IsPlayer())
            return;
        std::lock_guard<std::mutex> guard(castLock);
        auto it = casts.find(caster->GetGUID());
        if (it != casts.end() && Matches(it->second, spell))
            it->second.wentOff = true;
    }
};

class TofuBotOrderedCast_PlayerScript : public PlayerScript
{
public:
    TofuBotOrderedCast_PlayerScript() : PlayerScript("TofuBotOrderedCast_PlayerScript", { PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_PLAYER_JUST_DIED }) {}

    // The dead run neither the quest job nor the spellbook, so an order would be taken up again after the revival.
    void OnPlayerJustDied(Player* player) override { TofuBots::OrderedCast::CallOff(player, getMSTime() + 1); }

    void OnPlayerLogout(Player* player) override
    {
        if (!player)
            return;
        std::lock_guard<std::mutex> guard(castLock);
        casts.erase(player->GetGUID());
        castCount = static_cast<uint32>(casts.size());
    }
};

void AddSC_tofubots_ordered_cast()
{
    new TofuBotOrderedCast_SpellScript();
    new TofuBotOrderedCast_PlayerScript();
}
