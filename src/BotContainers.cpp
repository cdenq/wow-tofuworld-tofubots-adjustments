/*
 * mod-tofubots-adjustments (Tofu Worldview): see BotContainers.h.
 */

#include "BotContainers.h"

#include "DatabaseEnv.h"
#include "Item.h"
#include "LootItemStorage.h"
#include "LootMgr.h"
#include "Player.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
    void TakeItems(Player* bot, Loot* loot)
    {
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
}

namespace TofuBots::Containers
{
    bool CanOpen(Item* item)
    {
        ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
        if (!proto || !proto->HasFlag(ITEM_FLAG_HAS_LOOT) || item->IsWrapped())
            return false;
        if (proto->LockID && item->IsLocked())
            return false;
        return !item->IsInTrade() && !item->IsEquipped();
    }

    uint32 UseSpell(Item* item)
    {
        ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
        if (!proto)
            return 0;
        for (auto const& spell : proto->Spells)
            if (spell.SpellId > 0 && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                return static_cast<uint32>(spell.SpellId);
        return 0;
    }

    bool OpensByUse(Item* item)
    {
        if (!item || item->GetTemplate()->StartQuest || item->IsInTrade())
            return false;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(UseSpell(item));
        return spell && spell->Effects[0].Effect == SPELL_EFFECT_CREATE_RANDOM_ITEM;
    }

    bool Open(Player* bot, Item* item)
    {
        ObjectGuid const itemGuid = item->GetGUID();
        WorldPacket packet(CMSG_OPEN_ITEM, 2);
        packet << item->GetBagSlot() << item->GetSlot();
        bot->GetSession()->HandleOpenItemOpcode(packet);
        if (bot->GetLootGUID() != itemGuid)
            return false;
        if (Item* open = bot->GetItemByGuid(itemGuid))
        {
            Loot* loot = &open->loot;
            TakeItems(bot, loot);
            if (loot->gold > 0)
            {
                bot->ModifyMoney(loot->gold);
                loot->gold = 0;
                // The core keeps the coins of an opened container in the database: without this they are there again after a relog (LootHandler.cpp, HandleLootMoneyOpcode).
                if (loot->containerGUID)
                {
                    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
                    sLootItemStorage->RemoveStoredLootMoney(loot->containerGUID, loot, trans);
                    if (trans->GetSize() > 0)
                    {
                        bot->SaveInventoryAndGoldToDB(trans);
                        CharacterDatabase.CommitTransaction(trans);
                    }
                }
            }
        }
        bot->GetSession()->DoLootRelease(itemGuid);
        return true;
    }

    void TakeOpenLoot(Player* bot)
    {
        ObjectGuid const lootGuid = bot->GetLootGUID();
        if (lootGuid.IsEmpty())
            return;
        if (lootGuid.IsItem())
            if (Item* item = bot->GetItemByGuid(lootGuid))
                TakeItems(bot, &item->loot);
        bot->GetSession()->DoLootRelease(lootGuid);
    }

    bool Use(Player* bot, Item* item)
    {
        uint32 const spellId = UseSpell(item);
        if (!spellId)
            return false;
        // As the client sends it: bag, slot, cast count, spell, item, glyph slot, cast flags, then the targets (none: the bot itself).
        WorldPacket packet(CMSG_USE_ITEM, 1 + 1 + 1 + 4 + 8 + 4 + 1 + 4);
        packet << item->GetBagSlot() << item->GetSlot() << uint8(1) << spellId << item->GetGUID() << uint32(0) << uint8(0) << uint32(TARGET_FLAG_NONE);
        bot->GetSession()->HandleUseItemOpcode(packet);
        return true;
    }
}
