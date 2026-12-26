/*
 * mod-tofubots-adjustments (Tofu Worldview): the server side of TofuBot's Manage Inventory window (Chris, 2026-12-24): one own bot's worn gear, bags, and bank, and what the player does with them there. No conf keys.
 *
 * What the player equips by hand is put on whether or not it is an upgrade (TofuBotItems::OrderedEquip lifts the rule that bots leave unbound bind on equip gear in their bags). Moving within and between bags and bank works anywhere: "move" to the first place that fits, "place" to one bag or one slot of it, where stacks merge and other items swap places as in the client (Player::SwapItem). A sell mark is kept per stack as toggle "sell <item GUID>" (BotToggles.h) with the item's entry as its value; mod-autonomous-altbots sells marked stacks at the next Sell and Restock and never deposits them. Marks of items that are gone are purged at startup (BotToggles.cpp).
 *
 * Requests on the core's addon command channel, as the other windows: ".tofubag open <bot>", ".tofubag close", and ".tofubag item <verb> <bot> <item GUID> [argument]" with the verbs equip [slot], takeoff, use, move <bags|bank>, place <where>, mark <on|off>, and destroy. Where: <b|k><container>, the first free slot of that bag, or <b|k><container>.<slot>, that slot (from 0); b bags, k bank; the containers are those of C below. Items are named by GUID, so nothing happens to another item when the bags changed meanwhile.
 * Answers are hidden addon whispers with the prefix TofuBag:
 *   B<bot>^<level>^<class>^<copper>^<bag slots>^<bank slots>   a new state begins
 *   C<container>~<container>...   container: <b|k><container>,<entry>,<slots>   in the order the items' index runs through them; container: the bag's own slot, or 255 for the backpack and the bank's own slots (entry 0); a bag slot with no bag in it has entry 0 and 0 slots (in the bank only slots that are bought)
 *   I<item>~<item>...   item: <g|b|k><index>,<GUID>,<entry>,<count>,<flags>[,<enchant>,<gem>,<gem>,<gem>,<random property>,<suffix factor>]   g worn (index: equipment slot), b bags, k bank (index: from 0 through all containers in order); flags: Flag below
 *   E   the state is complete
 *   S<text>   what the last request did, or why it did not
 *   X<text>   the bot is not the player's to manage any more
 * While a window is open the state is built once a second and sent when it differs from the last one sent. Everything here runs on the world thread, outside the map updates (chat is a thread-unsafe opcode).
 */

#include "Bag.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Item.h"
#include "ItemPackets.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "BotAutoBehaviors.h"
#include "BotContainers.h"
#include "BotToggles.h"
#include "ChatHelper.h"
#include "Event.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "TofuBotItems.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    char const* const ADDON_PREFIX = "TofuBag";
    constexpr std::size_t ADDON_MAX = 240;
    constexpr uint32 CHECK_MS = 1000;
    constexpr uint32 MISSING_MS = 15000; // a bot in a loading screen is not in the world for a while

    enum Flag : uint32
    {
        FLAG_MARKED = 1,      // marked for sale
        FLAG_CANNOT_WEAR = 2, // gear the bot cannot wear
        FLAG_GEAR = 4,        // can be put on by someone (ammo and bags included)
        FLAG_OPENS = 8,       // a container it can open now
        FLAG_USE = 16,        // has a use
        FLAG_LOCKED = 32,     // a locked container
        FLAG_BINDS = 64,      // putting it on binds it
        FLAG_NO_SALE = 128    // cannot be marked for sale
    };

    struct Watch
    {
        ObjectGuid bot;
        std::string name;
        std::string sent;
        uint32 checkedMs = 0;
        uint32 seenMs = 0;
    };
    std::unordered_map<ObjectGuid, Watch> watches; // player -> the bot his window shows

    void Send(Player* player, std::string const& body)
    {
        if (!player->GetSession() || player->GetSession()->IsSocketClosed())
            return;
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, player, player, std::string(ADDON_PREFIX) + "\t" + body);
        player->GetSession()->SendPacket(&data);
    }

    // ---------------------------------------------------------------- sell marks

    std::string MarkToggle(Item* item) { return "sell " + std::to_string(item->GetGUID().GetCounter()); }

    bool IsMarked(Player* bot, Item* item)
    {
        return TofuBots::Toggles::GetValue(bot->GetGUID().GetCounter(), MarkToggle(item)) == std::to_string(item->GetEntry());
    }

    // Why it cannot be marked, or empty.
    // Why an item cannot be sold, as the end of a sentence, or empty.
    std::string NoSaleReason(Item* item)
    {
        ItemTemplate const* proto = item->GetTemplate();
        if (proto->Class == ITEM_CLASS_QUEST)
            return "quest items cannot be sold.";
        if (!proto->SellPrice)
            return "no vendor buys it.";
        if (TofuAutonomousAlt::IsKeptItem(proto->ItemId))
            return "bots always keep it.";
        return "";
    }

    // ---------------------------------------------------------------- the state

    bool IsWorn(Item* item) { return Player::IsEquipmentPos(item->GetPos()); }

    uint32 FlagsOf(Player* bot, Item* item)
    {
        ItemTemplate const* proto = item->GetTemplate();
        uint32 flags = 0;
        if (IsMarked(bot, item))
            flags |= FLAG_MARKED;
        if (proto->InventoryType != INVTYPE_NON_EQUIP)
        {
            flags |= FLAG_GEAR;
            if (bot->CanUseItem(proto) != EQUIP_ERR_OK)
                flags |= FLAG_CANNOT_WEAR;
            else if (proto->Bonding == BIND_WHEN_EQUIPPED && !item->IsSoulBound())
                flags |= FLAG_BINDS;
        }
        if (proto->HasFlag(ITEM_FLAG_HAS_LOOT) && proto->LockID && item->IsLocked())
            flags |= FLAG_LOCKED;
        else if (TofuBots::Containers::CanOpen(item) || TofuBots::Containers::OpensByUse(item))
            flags |= FLAG_OPENS;
        else if (proto->InventoryType == INVTYPE_NON_EQUIP && (TofuBots::Containers::UseSpell(item) || proto->StartQuest))
            flags |= FLAG_USE;
        if (!NoSaleReason(item).empty())
            flags |= FLAG_NO_SALE;
        return flags;
    }

    std::string ItemText(Player* bot, Item* item, char where, uint32 index)
    {
        std::string text = where + std::to_string(index) + "," + std::to_string(item->GetGUID().GetCounter()) + "," + std::to_string(item->GetEntry()) + "," + std::to_string(item->GetCount()) + "," + std::to_string(FlagsOf(bot, item));
        uint32 const enchant = item->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
        uint32 const gems[3] = { item->GetEnchantmentId(SOCK_ENCHANTMENT_SLOT), item->GetEnchantmentId(SOCK_ENCHANTMENT_SLOT_2), item->GetEnchantmentId(SOCK_ENCHANTMENT_SLOT_3) };
        int32 const random = item->GetItemRandomPropertyId();
        if (enchant || gems[0] || gems[1] || gems[2] || random)
            text += "," + std::to_string(enchant) + "," + std::to_string(gems[0]) + "," + std::to_string(gems[1]) + "," + std::to_string(gems[2]) + "," + std::to_string(random) + "," + std::to_string(item->GetItemSuffixFactor());
        return text;
    }

    // Where bags and bank have their slots. The bank's bag slots end with those that are bought.
    struct Side
    {
        char letter;
        uint8 slotStart;
        uint8 slotEnd;
        uint8 bagStart;
        uint8 bagEnd;
    };

    Side SideOf(Player* bot, bool bank)
    {
        if (!bank)
            return { 'b', INVENTORY_SLOT_ITEM_START, INVENTORY_SLOT_ITEM_END, INVENTORY_SLOT_BAG_START, INVENTORY_SLOT_BAG_END };
        uint32 const bought = std::min<uint32>(bot->GetBankBagSlotCount(), BANK_SLOT_BAG_END - BANK_SLOT_BAG_START);
        return { 'k', BANK_SLOT_ITEM_START, BANK_SLOT_ITEM_END, BANK_SLOT_BAG_START, static_cast<uint8>(BANK_SLOT_BAG_START + bought) };
    }

    // Adds the containers of a side and the items in them; returns how many slots there are.
    uint32 AddContainers(Player* bot, bool bank, std::vector<std::string>& containers, std::vector<std::string>& items)
    {
        auto const [where, slotStart, slotEnd, bagStart, bagEnd] = SideOf(bot, bank);
        auto container = [&containers, letter = where](uint32 position, uint32 entry, uint32 size) { containers.push_back(letter + std::to_string(position) + "," + std::to_string(entry) + "," + std::to_string(size)); };
        uint32 index = 0;
        container(INVENTORY_SLOT_BAG_0, 0, slotEnd - slotStart);
        for (uint8 slot = slotStart; slot < slotEnd; ++slot, ++index)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                items.push_back(ItemText(bot, item, where, index));
        for (uint8 slot = bagStart; slot < bagEnd; ++slot)
        {
            Bag* bag = bot->GetBagByPos(slot);
            container(slot, bag ? bag->GetEntry() : 0, bag ? bag->GetBagSize() : 0);
            if (!bag)
                continue;
            for (uint32 inner = 0; inner < bag->GetBagSize(); ++inner, ++index)
                if (Item* item = bag->GetItemByPos(static_cast<uint8>(inner)))
                    items.push_back(ItemText(bot, item, where, index));
        }
        return index;
    }

    // Adds the entries as messages of one kind, as many in each as fit.
    void AddMessages(std::vector<std::string>& messages, char const* kind, std::vector<std::string> const& entries)
    {
        std::string body;
        for (std::string const& entry : entries)
        {
            if (!body.empty() && body.size() + entry.size() + 1 > ADDON_MAX)
            {
                messages.push_back(body);
                body.clear();
            }
            body += (body.empty() ? kind : "~") + entry;
        }
        if (!body.empty())
            messages.push_back(body);
    }

    std::vector<std::string> StateOf(Player* bot)
    {
        std::vector<std::string> containers, items;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                items.push_back(ItemText(bot, item, 'g', slot));
        uint32 const bagSlots = AddContainers(bot, false, containers, items);
        uint32 const bankSlots = AddContainers(bot, true, containers, items);

        std::vector<std::string> messages;
        messages.push_back("B" + bot->GetName() + "^" + std::to_string(bot->GetLevel()) + "^" + std::to_string(bot->getClass()) + "^" + std::to_string(bot->GetMoney()) + "^" + std::to_string(bagSlots) + "^" + std::to_string(bankSlots));
        AddMessages(messages, "C", containers);
        AddMessages(messages, "I", items);
        messages.push_back("E");
        return messages;
    }

    void SendState(Player* player, Player* bot, Watch& watch)
    {
        std::vector<std::string> const messages = StateOf(bot);
        std::string all;
        for (std::string const& message : messages)
            all += message + "\n";
        watch.checkedMs = getMSTime();
        if (all == watch.sent)
            return;
        watch.sent = std::move(all);
        for (std::string const& message : messages)
            Send(player, message);
    }

    Player* FindOwnBot(Player* player, std::string const& name)
    {
        for (Player* bot : TofuBots::AutoBehaviors::OwnBots(player))
            if (bot->GetName() == name)
                return bot;
        return nullptr;
    }

    // ---------------------------------------------------------------- what the player does

    std::string ErrorText(InventoryResult result, Item* item)
    {
        ItemTemplate const* proto = item->GetTemplate();
        switch (result)
        {
            case EQUIP_ERR_CANT_EQUIP_LEVEL_I:
                return "Needs level " + std::to_string(proto->RequiredLevel) + ".";
            case EQUIP_ERR_CANT_EQUIP_SKILL:
            case EQUIP_ERR_NO_REQUIRED_PROFICIENCY:
                return "It does not have the skill for that.";
            case EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM:
            case EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM2:
                return "Its class or race can never use that.";
            case EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT:
                return "That does not go in this slot.";
            case EQUIP_ERR_NO_EQUIPMENT_SLOT_AVAILABLE:
            case EQUIP_ERR_NO_EQUIPMENT_SLOT_AVAILABLE2:
            case EQUIP_ERR_NO_EQUIPMENT_SLOT_AVAILABLE3:
                return "No free slot for that.";
            case EQUIP_ERR_CANT_EQUIP_WITH_TWOHANDED:
                return "Not together with a two-handed weapon.";
            case EQUIP_ERR_CANT_DUAL_WIELD:
                return "It cannot dual wield.";
            case EQUIP_ERR_BAG_FULL:
            case EQUIP_ERR_BAG_FULL3:
            case EQUIP_ERR_BAG_FULL4:
            case EQUIP_ERR_BAG_FULL6:
            case EQUIP_ERR_INVENTORY_FULL:
                return "Its bags are full.";
            case EQUIP_ERR_BANK_FULL:
                return "Its bank is full.";
            case EQUIP_ERR_CANT_CARRY_MORE_OF_THIS:
                return "It cannot carry more of these.";
            case EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS:
            case EQUIP_ERR_NONEMPTY_BAG_OVER_OTHER_BAG:
                return "Only empty bags can be moved.";
            case EQUIP_ERR_ITEM_LOCKED:
                return "It is locked.";
            case EQUIP_ERR_YOU_ARE_STUNNED:
                return "Not while stunned.";
            case EQUIP_ERR_YOU_ARE_DEAD:
                return "Not while dead.";
            case EQUIP_ERR_NOT_IN_COMBAT:
                return "Not in combat.";
            case EQUIP_ERR_NOT_WHILE_DISARMED:
                return "Not while disarmed.";
            case EQUIP_ERR_CANT_EQUIP_RANK:
                return "Needs a higher honor rank.";
            case EQUIP_ERR_CANT_EQUIP_REPUTATION:
                return "Needs more reputation.";
            case EQUIP_ERR_ITEM_UNIQUE_EQUIPABLE:
            case EQUIP_ERR_ITEM_MAX_COUNT_EQUIPPED_SOCKETED:
            case EQUIP_ERR_ITEM_UNIQUE_EQUIPPABLE_SOCKETED:
            case EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_EQUIPPED_EXCEEDED:
                return "Only one like that can be worn.";
            case EQUIP_ERR_CAN_EQUIP_ONLY1_QUIVER:
            case EQUIP_ERR_CAN_EQUIP_ONLY1_BOLT:
            case EQUIP_ERR_CAN_EQUIP_ONLY1_AMMOPOUCH:
                return "Only one quiver or ammo pouch can be worn.";
            case EQUIP_ERR_CANT_EQUIP_NEED_TALENT:
                return "Needs a talent it does not have.";
            case EQUIP_ERR_ITEM_CANT_BE_EQUIPPED:
                return "That cannot be equipped.";
            default:
                return "It cannot do that right now.";
        }
    }

    // Destroying an item and binding one is for characters of the player's own account and accounts linked with it: a guildmate's character can be his bot too, and a class bot is nobody's (Chris, 2026-12-24). Marking for sale works on every own bot (Chris, 2026-12-26).
    bool MayDecide(Player* player, Player* bot)
    {
        uint32 const account = player->GetSession()->GetAccountId();
        uint32 const owner = bot->GetSession()->GetAccountId();
        PlayerbotMgr* mgr = GET_PLAYERBOT_MGR(player);
        return account == owner || (mgr && sPlayerbotAIConfig.AllowTrustedAccountBots && mgr->IsAccountLinked(owner, account));
    }

    bool CannotBeUndone(Item* item, std::string const& verb)
    {
        return verb == "destroy" || (verb == "equip" && item->GetTemplate()->Bonding == BIND_WHEN_EQUIPPED && !item->IsSoulBound());
    }

    // Links do not fit the status line, so it names items by their plain name.
    std::string NameOf(Item* item) { return item->GetTemplate()->Name1; }

    std::string Equip(Player* bot, Item* item, std::optional<uint8> slot)
    {
        if (!bot->IsAlive())
            return "Not while dead.";
        ItemTemplate const* proto = item->GetTemplate();
        std::string const name = NameOf(item);
        if (proto->InventoryType == INVTYPE_AMMO)
        {
            if (Player::IsBankPos(item->GetPos()))
                return "Move it to the bags first.";
            InventoryResult const result = bot->CanUseAmmo(proto->ItemId);
            if (result != EQUIP_ERR_OK)
                return ErrorText(result, item);
            bot->SetAmmo(proto->ItemId);
            return "Now uses " + name + ".";
        }
        if (proto->InventoryType == INVTYPE_NON_EQUIP)
            return "That cannot be equipped.";
        if (slot && *slot >= EQUIPMENT_SLOT_END)
            return "That does not go in this slot.";

        TofuBotItems::OrderedEquip const ordered(bot);
        uint16 dest = 0;
        InventoryResult const result = bot->CanEquipItem(slot ? *slot : uint8(NULL_SLOT), dest, item, !item->IsBag());
        if (result != EQUIP_ERR_OK)
            return ErrorText(result, item);
        ObjectGuid const guid = item->GetGUID();
        if (slot)
        {
            WorldPacket packet(CMSG_AUTOEQUIP_ITEM_SLOT, 9);
            packet << guid << *slot;
            WorldPackets::Item::AutoEquipItemSlot read(std::move(packet));
            read.Read();
            bot->GetSession()->HandleAutoEquipItemSlotOpcode(read);
        }
        else
        {
            WorldPacket packet(CMSG_AUTOEQUIP_ITEM, 2);
            packet << item->GetBagSlot() << item->GetSlot();
            WorldPackets::Item::AutoEquipItem read(std::move(packet));
            read.Read();
            bot->GetSession()->HandleAutoEquipItemOpcode(read);
        }
        Item* after = bot->GetItemByGuid(guid);
        if (after && (IsWorn(after) || Player::IsBagPos(after->GetPos())))
            return "Equipped " + name + ".";
        return "There is no room to swap that.";
    }

    // To the first place that fits, or to one empty slot.
    std::string Move(Player* bot, Item* item, bool toBank, uint8 bag = NULL_BAG, uint8 slot = NULL_SLOT)
    {
        uint16 const from = item->GetPos();
        bool const fromBank = Player::IsBankPos(from);
        if (bag == NULL_BAG && fromBank == toBank && !IsWorn(item))
            return "";
        if (bot->GetLootGUID() == item->GetGUID() || !bot->IsAlive())
            return bot->IsAlive() ? "It is looting that." : "Not while dead.";
        if (item->IsNotEmptyBag())
            return ErrorText(EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS, item);
        bool const worn = IsWorn(item);
        if (worn)
        {
            InventoryResult const result = bot->CanUnequipItem(from, false);
            if (result != EQUIP_ERR_OK)
                return ErrorText(result, item);
        }
        std::string const name = NameOf(item);
        ItemPosCountVec dest;
        InventoryResult const result = toBank ? bot->CanBankItem(bag, slot, dest, item, false) : bot->CanStoreItem(bag, slot, dest, item, false);
        if (result != EQUIP_ERR_OK)
            return ErrorText(result, item);

        // As the core's bank and bag handlers do, without their banker check. A stack that merges into another ends here.
        uint32 const entry = item->GetEntry();
        uint32 const count = item->GetCount();
        bot->RemoveItem(item->GetBagSlot(), item->GetSlot(), true);
        if (toBank)
        {
            if (!fromBank)
                bot->ItemRemovedQuestCheck(entry, count);
            bot->BankItem(dest, item, true);
        }
        else
        {
            Item const* stored = bot->StoreItem(dest, item, true);
            if (stored && fromBank)
                bot->ItemAddedQuestCheck(entry, count);
        }
        bot->UpdateTitansGrip();
        if (worn && !toBank)
            return "Took off " + name + ".";
        if (fromBank == toBank)
            return "Moved " + name + ".";
        return "Moved " + name + (toBank ? " to the bank." : " to the bags.");
    }

    // Why an item cannot lie at a place in the bags or the bank, or empty. An item that lies there now does not count.
    std::string NoPlaceReason(Player* bot, Item* item, uint16 position)
    {
        uint8 const bag = position >> 8;
        uint8 const slot = position & 255;
        ItemPosCountVec dest;
        InventoryResult const result = Player::IsBankPos(position) ? bot->CanBankItem(bag, slot, dest, item, true) : bot->CanStoreItem(bag, slot, dest, item, true);
        if (result == EQUIP_ERR_OK)
            return "";
        if (result == EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG || result == EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT || result == EQUIP_ERR_ONLY_AMMO_CAN_GO_HERE)
            return NameOf(item) + " does not fit in that kind of bag.";
        return ErrorText(result, item);
    }

    // To one container, or one slot of it. text: "<b|k><container>[.<slot>]", as the window names them.
    std::string Place(Player* bot, Item* item, std::string const& text)
    {
        if (text.size() < 2 || (text[0] != 'b' && text[0] != 'k'))
            return "";
        bool const toBank = text[0] == 'k';
        char const* const end = text.data() + text.size();
        uint32 container = 0;
        auto const [afterContainer, containerError] = std::from_chars(text.data() + 1, end, container);
        if (containerError != std::errc())
            return "";
        std::optional<uint32> chosen;
        if (afterContainer != end)
        {
            uint32 number = 0;
            auto const [afterSlot, slotError] = std::from_chars(afterContainer + 1, end, number);
            if (*afterContainer != '.' || slotError != std::errc() || afterSlot != end)
                return "";
            chosen = number;
        }

        Side const side = SideOf(bot, toBank);
        uint32 first = 0;
        uint32 size = 0;
        if (container == INVENTORY_SLOT_BAG_0)
        {
            first = side.slotStart;
            size = side.slotEnd - side.slotStart;
        }
        else if (container >= side.bagStart && container < side.bagEnd)
        {
            if (Bag* bag = bot->GetBagByPos(static_cast<uint8>(container)))
                size = bag->GetBagSize();
        }
        if (!size || (chosen && *chosen >= size))
            return "That bag is gone.";
        uint8 const bag = static_cast<uint8>(container);
        if (!chosen)
        {
            if (!IsWorn(item) && item->GetBagSlot() == bag && Player::IsBankPos(item->GetPos()) == toBank)
                return ""; // it lies there already
            for (uint32 inner = 0; inner < size && !chosen; ++inner)
                if (!bot->GetItemByPos(bag, static_cast<uint8>(first + inner)))
                    chosen = inner;
            if (!chosen)
                return "That bag is full.";
        }
        uint8 const slot = static_cast<uint8>(first + *chosen);
        Item* target = bot->GetItemByPos(bag, slot);
        if (target == item)
            return "";
        // Worn gear never trades places here: the other item would be put on, and perhaps bound, without a question.
        if (target && IsWorn(item))
            return Move(bot, item, toBank);
        if (!target)
        {
            if (std::string const reason = NoPlaceReason(bot, item, static_cast<uint16>((bag << 8) | slot)); !reason.empty())
                return reason;
            return Move(bot, item, toBank, bag, slot);
        }

        if (!bot->IsAlive())
            return "Not while dead.";
        if (target->IsInTrade())
            return "It is trading that.";
        if (bot->GetLootGUID() == item->GetGUID() || bot->GetLootGUID() == target->GetGUID())
            return "It is looting that.";
        ObjectGuid const guid = item->GetGUID();
        uint16 const from = item->GetPos();
        uint16 const to = target->GetPos();
        bool const fromBank = Player::IsBankPos(from);
        uint32 const entry = item->GetEntry();
        uint32 const count = item->GetCount();
        std::string const name = NameOf(item);
        std::string const targetName = NameOf(target);
        bot->SwapItem(from, to); // says nothing; a stack that merges into the other whole ends here
        Item* after = bot->GetItemByGuid(guid);
        bool const swapped = after && after->GetPos() != from;
        if (after && !swapped && after->GetCount() == count)
        {
            std::string reason = NoPlaceReason(bot, item, to);
            if (reason.empty())
                reason = NoPlaceReason(bot, target, from);
            return reason.empty() ? "It cannot do that right now." : reason;
        }
        if (fromBank != toBank)
        {
            // The core counts quest items only when one moves to an empty slot.
            uint32 const moved = after && !swapped ? count - after->GetCount() : count;
            if (toBank)
            {
                bot->ItemRemovedQuestCheck(entry, moved);
                if (swapped)
                    bot->ItemAddedQuestCheck(target->GetEntry(), target->GetCount());
            }
            else
            {
                if (swapped)
                    bot->ItemRemovedQuestCheck(target->GetEntry(), target->GetCount());
                bot->ItemAddedQuestCheck(entry, moved);
            }
        }
        return swapped ? "Swapped " + name + " and " + targetName + "." : "Stacked " + name + ".";
    }

    std::string UseIt(Player* bot, Item* item)
    {
        if (Player::IsBankPos(item->GetPos()))
            return "Move it to the bags first.";
        if (!bot->IsAlive())
            return "Not while dead.";
        ItemTemplate const* proto = item->GetTemplate();
        std::string const name = NameOf(item);
        if (proto->HasFlag(ITEM_FLAG_HAS_LOOT) && proto->LockID && item->IsLocked())
            return "It is locked.";
        if (TofuBots::Containers::CanOpen(item))
        {
            if (!bot->GetLootGUID().IsEmpty())
                return "It is looting something else, try again.";
            ObjectGuid const guid = item->GetGUID();
            uint32 const count = item->GetCount();
            if (!TofuBots::Containers::Open(bot, item))
                return "Could not open " + name + ".";
            Item* left = bot->GetItemByGuid(guid);
            return left && left->GetCount() == count ? "Opened " + name + ", but not everything fits in the bags." : "Opened " + name + ".";
        }
        if (proto->StartQuest)
        {
            // The stock command accepts the quest it starts.
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            bool const done = botAI && botAI->DoSpecificAction("use", Event("use", ChatHelper::FormatItem(proto)), true);
            return done ? "Used " + name + "." : "It cannot take the quest of " + name + ".";
        }
        if (!TofuBots::Containers::UseSpell(item))
            return name + " has no use.";
        InventoryResult const result = bot->CanUseItem(item);
        if (result != EQUIP_ERR_OK)
            return ErrorText(result, item);
        if (bot->IsNonMeleeSpellCast(false))
            return "It is casting, try again.";
        if (bot->isMoving())
            bot->StopMoving();
        ObjectGuid const guid = item->GetGUID();
        uint32 const count = item->GetCount();
        TofuBots::Containers::Use(bot, item);
        Item* left = bot->GetItemByGuid(guid);
        if (!left || left->GetCount() < count)
            return "Used " + name + ".";
        if (bot->IsNonMeleeSpellCast(false))
            return "Using " + name + "...";
        return "Asked it to use " + name + ". If nothing happens, it cannot use it right now.";
    }

    std::string Mark(Player* bot, Item* item, bool on)
    {
        std::string const name = NameOf(item);
        if (on)
        {
            if (!Player::IsInventoryPos(item->GetPos()))
                return IsWorn(item) ? "Take it off first." : "Move it to the bags first.";
            if (std::string const reason = NoSaleReason(item); !reason.empty())
                return name + " cannot be marked for sale: " + reason;
            TofuBots::Toggles::SetValue(bot->GetGUID().GetCounter(), MarkToggle(item), std::to_string(item->GetEntry()));
            return name + " is marked. It sells at your next vendor visit or Sell and Restock.";
        }
        TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), MarkToggle(item), false);
        return name + " is not marked any more.";
    }

    std::string Destroy(Player* bot, Item* item)
    {
        if (IsWorn(item) || Player::IsBagPos(item->GetPos()))
            return "Take it off first.";
        if (item->GetTemplate()->HasFlag(ITEM_FLAG_NO_USER_DESTROY))
            return "That cannot be destroyed.";
        if (item->IsNotEmptyBag())
            return ErrorText(EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS, item);
        if (bot->GetLootGUID() == item->GetGUID())
            return "It is looting that.";
        std::string const name = NameOf(item);
        uint32 const count = item->GetCount();
        if (IsMarked(bot, item))
            TofuBots::Toggles::Set(bot->GetGUID().GetCounter(), MarkToggle(item), false);
        LOG_INFO("module", "TofuBotsAdjustments: inventory: {} destroyed {} ({}) x{} at its player's order.", bot->GetName(), item->GetEntry(), name, count);
        bot->DestroyItem(item->GetBagSlot(), item->GetSlot(), true);
        return "Destroyed " + name + (count > 1 ? " x" + std::to_string(count) : "") + ".";
    }

    std::string Do(Player* bot, Item* item, std::string const& verb, std::string const& argument)
    {
        if (item->IsInTrade())
            return "It is trading that.";
        if (verb == "equip")
        {
            if (argument.empty())
                return Equip(bot, item, std::nullopt);
            uint32 slot = 0;
            auto const [end, error] = std::from_chars(argument.data(), argument.data() + argument.size(), slot);
            if (error != std::errc() || end != argument.data() + argument.size() || slot >= EQUIPMENT_SLOT_END)
                return "That does not go in this slot.";
            return Equip(bot, item, static_cast<uint8>(slot));
        }
        if (verb == "takeoff")
            return IsWorn(item) ? Move(bot, item, false) : "";
        if (verb == "use")
            return UseIt(bot, item);
        if (verb == "move" && (argument == "bags" || argument == "bank"))
            return Move(bot, item, argument == "bank");
        if (verb == "place")
            return Place(bot, item, argument);
        if (verb == "mark" && (argument == "on" || argument == "off"))
            return Mark(bot, item, argument == "on");
        if (verb == "destroy")
            return Destroy(bot, item);
        return "";
    }

    Player* Asker(ChatHandler* handler)
    {
        Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        return TofuBots::IsClientPlayer(player) ? player : nullptr;
    }
}

class TofuBotInventory_CommandScript : public CommandScript
{
public:
    TofuBotInventory_CommandScript() : CommandScript("TofuBotInventory_CommandScript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable bagTable =
        {
            { "open", HandleOpen, SEC_PLAYER, Console::No },
            { "close", HandleClose, SEC_PLAYER, Console::No },
            { "item", HandleItem, SEC_PLAYER, Console::No },
        };
        static ChatCommandTable commandTable =
        {
            { "tofubag", bagTable },
        };
        return commandTable;
    }

    static bool HandleOpen(ChatHandler* handler, std::string name)
    {
        Player* player = Asker(handler);
        if (!player || !normalizePlayerName(name))
            return true;
        watches.erase(player->GetGUID());
        Player* bot = FindOwnBot(player, name);
        if (!bot)
        {
            Send(player, "X" + name + " is not one of your bots.");
            return true;
        }
        Watch& watch = watches[player->GetGUID()];
        watch.bot = bot->GetGUID();
        watch.name = name;
        watch.seenMs = getMSTime();
        SendState(player, bot, watch);
        return true;
    }

    static bool HandleClose(ChatHandler* handler)
    {
        if (Player* player = Asker(handler))
            watches.erase(player->GetGUID());
        return true;
    }

    static bool HandleItem(ChatHandler* handler, std::string verb, std::string name, uint32 guidLow, Optional<std::string> argument)
    {
        Player* player = Asker(handler);
        if (!player || !normalizePlayerName(name))
            return true;
        Player* bot = FindOwnBot(player, name);
        if (!bot)
        {
            Send(player, "S" + name + " is not here right now.");
            return true;
        }
        Item* item = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(guidLow));
        std::string text = "That item is gone.";
        if (TofuReception::Ignoring(bot))
            text = name + "'s Reception is off.";
        else if (item && CannotBeUndone(item, verb) && !MayDecide(player, bot))
            text = "Only on characters of your own or a linked account.";
        else if (item)
            text = Do(bot, item, verb, argument.value_or(""));
        if (!text.empty())
            Send(player, "S" + text);
        auto watch = watches.find(player->GetGUID());
        if (watch != watches.end() && watch->second.bot == bot->GetGUID())
            SendState(player, bot, watch->second);
        return true;
    }
};

class TofuBotInventory_WorldScript : public WorldScript
{
public:
    TofuBotInventory_WorldScript() : WorldScript("TofuBotInventory_WorldScript", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) {}

    void OnStartup() override
    {
        TofuBotItems::SetSellMarkCheck(IsMarked);
        LOG_INFO("module", "TofuBotsAdjustments: bot inventory window enabled (gear, bags, bank, and sell marks).");
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        uint32 const now = getMSTime();
        for (auto itr = watches.begin(); itr != watches.end();)
        {
            Watch& watch = itr->second;
            if (getMSTimeDiff(watch.checkedMs, now) < CHECK_MS)
            {
                ++itr;
                continue;
            }
            watch.checkedMs = now;
            Player* player = ObjectAccessor::FindConnectedPlayer(itr->first);
            if (!player || !player->GetSession() || player->GetSession()->IsSocketClosed())
            {
                itr = watches.erase(itr);
                continue;
            }
            if (Player* bot = FindOwnBot(player, watch.name))
            {
                watch.seenMs = now;
                SendState(player, bot, watch);
            }
            else if (getMSTimeDiff(watch.seenMs, now) > MISSING_MS)
            {
                Send(player, "X" + watch.name + " is not in your group any more.");
                itr = watches.erase(itr);
                continue;
            }
            ++itr;
        }
    }
};

void AddSC_tofubots_inventory()
{
    new TofuBotInventory_CommandScript();
    new TofuBotInventory_WorldScript();
}
