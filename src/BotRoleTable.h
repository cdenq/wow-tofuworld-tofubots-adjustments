/*
 * mod-tofubots-adjustments (Tofu Worldview): which playerbots strategies make up a role, per class. The rows follow AiFactory::AddDefaultCombatStrategies and AddDefaultNonCombatStrategies (playerbots fork), so a role that fits the talents is the stock setup.
 *
 * A row's rotation is the strategy playerbots itself reads the role from (IsTank, IsHeal, and the like look at the loaded strategies). Names are the strategies' own, never an alias: Engine keeps them by getName().
 *
 * No game headers (tests/role_table_test.cpp).
 */

#ifndef TOFUBOTS_ROLE_TABLE_H
#define TOFUBOTS_ROLE_TABLE_H

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace TofuBots::Roles
{
    enum class Role : std::uint8_t
    {
        Auto, // follows the talents
        Tank,
        Healer,
        Melee,
        Ranged
    };

    inline constexpr Role FIXED[] = { Role::Tank, Role::Healer, Role::Melee, Role::Ranged };

    inline constexpr int ANY_TREE = -1;

    struct Rotation
    {
        std::uint8_t cls; // class ID
        Role role;
        int tree; // the talent tree it is for; ANY_TREE: every bot that has no row of its own tree in this role
        std::string_view rotation;
        std::string_view combat;    // every strategy of the role in combat, the rotation included
        std::string_view nonCombat; // and out of combat
        std::uint32_t spell = 0;    // the bot needs this spell for it
    };

    // The tree's own rows stand before the ANY_TREE row of the same role.
    inline constexpr Rotation ROTATIONS[] = {
        // Warrior
        { 1, Role::Tank, ANY_TREE, "prot", "prot,tank assist,pull,pull back,aoe,tank face", "tank assist,pull" },
        { 1, Role::Melee, 1, "fury", "fury,aoe,dps assist,behind", "dps assist", 1680 }, // Whirlwind
        { 1, Role::Melee, ANY_TREE, "arms", "arms,aoe,dps assist,behind", "dps assist" },
        // Paladin
        { 2, Role::Tank, ANY_TREE, "prot", "prot,tank assist,pull,pull back,bthreat,barmor,cure,tank face", "bthreat,tank assist,pull,barmor,cure" },
        { 2, Role::Healer, ANY_TREE, "holy", "holy,dps assist,cure,bcast", "dps assist,bcast,cure" },
        { 2, Role::Melee, ANY_TREE, "ret", "ret,dps assist,cure,baoe,behind", "dps assist,baoe,cure" },
        // Priest
        { 5, Role::Healer, 0, "disc", "disc,dps assist,cure", "dps assist,cure" },
        { 5, Role::Healer, ANY_TREE, "holy heal", "holy heal,dps assist,cure", "dps assist,cure" },
        { 5, Role::Ranged, 2, "shadow", "shadow,shadow debuff,shadow aoe,dps assist,cure", "dps assist,cure" },
        { 5, Role::Ranged, ANY_TREE, "holy dps", "holy dps,shadow debuff,shadow aoe,dps assist,cure", "dps assist,cure" },
        // Death Knight
        { 6, Role::Tank, ANY_TREE, "blood", "blood,tank assist,pull,pull back,tank face", "tank assist,pull" },
        { 6, Role::Melee, 1, "frost", "frost,frost aoe,dps assist,behind", "dps assist" },
        { 6, Role::Melee, ANY_TREE, "unholy", "unholy,unholy aoe,dps assist,behind", "dps assist" },
        // Shaman
        { 7, Role::Healer, ANY_TREE, "resto", "resto,stoneskin,flametongue,mana spring,wrath of air,dps assist,cure,aoe", "dps assist,cure" },
        { 7, Role::Melee, ANY_TREE, "enh", "enh,strength of earth,magma,healing stream,windfury,dps assist,cure,aoe,behind", "dps assist,cure" },
        { 7, Role::Ranged, 0, "ele", "ele,stoneskin,wrath,mana spring,wrath of air,dps assist,cure,aoe", "dps assist,cure", 30706 }, // Totem of Wrath
        { 7, Role::Ranged, ANY_TREE, "ele", "ele,stoneskin,flametongue,mana spring,wrath of air,dps assist,cure,aoe", "dps assist,cure" },
        // Warlock: "tank" is an add-on to the spec's rotation, and playerbots does not count it as a tank
        { 9, Role::Tank, ANY_TREE, "tank", "tank", "" },
        { 9, Role::Ranged, ANY_TREE, "", "", "" },
        // Druid
        { 11, Role::Tank, ANY_TREE, "bear", "bear,tank assist,pull,pull back,feral charge,tank face", "tank assist,pull", 5487 }, // Bear Form
        { 11, Role::Healer, ANY_TREE, "resto", "resto,cure,dps assist,tranquility", "dps assist,cure" },
        { 11, Role::Melee, ANY_TREE, "cat", "cat,aoe,cc,dps assist,feral charge,behind", "dps assist", 768 }, // Cat Form
        { 11, Role::Ranged, ANY_TREE, "balance", "balance,cure,aoe,cc,dps assist", "dps assist,cure" },
        // One role each: nothing to change
        { 3, Role::Ranged, ANY_TREE, "", "", "" },
        { 4, Role::Melee, ANY_TREE, "", "", "" },
        { 8, Role::Ranged, ANY_TREE, "", "", "" },
    };

    // What a healer has beside its rotation, by conf; every other role does without.
    inline constexpr std::string_view HEALER_SAVES_MANA = "save mana";
    inline constexpr std::string_view HEALER_DPS = "healer dps";

    inline std::vector<std::string> SplitNames(std::string_view list)
    {
        std::vector<std::string> names;
        while (!list.empty())
        {
            std::size_t const comma = list.find(',');
            names.emplace_back(list.substr(0, comma));
            if (comma == std::string_view::npos)
                break;
            list.remove_prefix(comma + 1);
        }
        return names;
    }

    // The row this bot plays the role with; nullptr when its class (or what it knows) has none.
    template <class HasSpell>
    Rotation const* FindRotation(std::uint8_t cls, Role role, int tree, HasSpell const& hasSpell)
    {
        for (Rotation const& row : ROTATIONS)
            if (row.cls == cls && row.role == role && (row.tree == ANY_TREE || row.tree == tree) && (!row.spell || hasSpell(row.spell)))
                return &row;
        return nullptr;
    }

    // The role of the rotation that is loaded; nullopt when none of the table's is (raid setups, or strategies set by hand).
    template <class HasStrategy>
    std::optional<Role> LoadedRole(std::uint8_t cls, HasStrategy const& hasStrategy)
    {
        std::optional<Role> without;
        for (Rotation const& row : ROTATIONS)
        {
            if (row.cls != cls)
                continue;
            if (row.rotation.empty())
                without = row.role;
            else if (hasStrategy(std::string(row.rotation)))
                return row.role;
        }
        return without;
    }

    // Every name the class's rows of this engine hold: what a change of role may take away.
    inline std::set<std::string> Governed(std::uint8_t cls, bool combat)
    {
        std::set<std::string> names;
        for (Rotation const& row : ROTATIONS)
            if (row.cls == cls)
                for (std::string const& name : SplitNames(combat ? row.combat : row.nonCombat))
                    names.insert(name);
        return names;
    }

    // The "-a,+b" line that turns what is loaded into wanted; empty when nothing differs. Removals first, because names of one kind replace each other.
    template <class HasStrategy>
    std::string ChangeLine(std::set<std::string> const& governed, std::vector<std::string> const& wanted, HasStrategy const& hasStrategy)
    {
        std::set<std::string> const keep(wanted.begin(), wanted.end());
        std::string line;
        auto add = [&line](char sign, std::string const& name) { line += (line.empty() ? "" : ",") + std::string(1, sign) + name; };
        for (std::string const& name : governed)
            if (!keep.count(name) && hasStrategy(name))
                add('-', name);
        for (std::string const& name : wanted)
            if (!hasStrategy(name))
                add('+', name);
        return line;
    }
}

#endif
