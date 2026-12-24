/*
 * The role table (src/BotRoleTable.h): every class and role, and the change from any role to any other.
 * g++ -std=c++20 -Wall -Wextra -Isrc tests/role_table_test.cpp -o /tmp/role_table_test && /tmp/role_table_test
 */

#include "BotRoleTable.h"

#include <iostream>
#include <map>

using namespace TofuBots::Roles;

namespace
{
    int wrong = 0;
    int checks = 0;

    void Expect(bool right, std::string const& what)
    {
        ++checks;
        if (right)
            return;
        ++wrong;
        std::cout << "WRONG: " << what << "\n";
    }

    // Applies a "-a,+b" line as Engine::ChangeStrategy does, without the replacing of siblings.
    void Run(std::set<std::string>& engine, std::string const& line)
    {
        for (std::string const& part : SplitNames(line))
            if (part[0] == '+')
                engine.insert(part.substr(1));
            else
                engine.erase(part.substr(1));
    }
}

int main()
{
    std::map<int, std::string> const offered = { { 1, "tm" }, { 2, "thm" }, { 3, "r" }, { 4, "m" }, { 5, "hr" }, { 6, "tm" }, { 7, "hmr" }, { 8, "r" }, { 9, "tr" }, { 11, "thmr" } };
    auto const knowsAll = [](std::uint32_t) { return true; };
    auto const knowsNothing = [](std::uint32_t) { return false; };
    for (auto const& [cls, letters] : offered)
        for (int tree = 0; tree < 3; ++tree)
        {
            std::string found;
            for (Role const role : FIXED)
                if (Rotation const* row = FindRotation(static_cast<std::uint8_t>(cls), role, tree, knowsAll))
                {
                    found += "?thmr"[static_cast<int>(role)];
                    Expect(row->tree == ANY_TREE || row->tree == tree, "a row of its own tree");
                }
            Expect(found == letters, "class " + std::to_string(cls) + " offers " + letters + ", got " + found);

            for (Role const from : FIXED)
                for (Role const to : FIXED)
                {
                    std::uint8_t const id = static_cast<std::uint8_t>(cls);
                    Rotation const* a = FindRotation(id, from, tree, knowsAll);
                    Rotation const* b = FindRotation(id, to, tree, knowsAll);
                    if (!a || !b)
                        continue;
                    for (bool const combat : { true, false })
                    {
                        std::vector<std::string> const start = SplitNames(combat ? a->combat : a->nonCombat);
                        std::vector<std::string> const end = SplitNames(combat ? b->combat : b->nonCombat);
                        std::set<std::string> engine(start.begin(), start.end());
                        engine.insert({ "tofu roles", "follow", "potions" });
                        auto const has = [&engine](std::string const& name) { return engine.count(name) != 0; };
                        if (combat)
                            Expect(LoadedRole(id, has) == from, "the loaded role is read");
                        Run(engine, ChangeLine(Governed(id, combat), end, has));
                        std::set<std::string> want(end.begin(), end.end());
                        want.insert({ "tofu roles", "follow", "potions" });
                        Expect(engine == want, "class " + std::to_string(cls) + " changes to exactly the other role, and leaves other strategies alone");
                        Expect(ChangeLine(Governed(id, combat), end, has).empty(), "a second change writes nothing");
                    }
                }
        }
    Expect(!FindRotation(11, Role::Tank, 1, knowsNothing) && !FindRotation(11, Role::Melee, 1, knowsNothing) && FindRotation(11, Role::Healer, 1, knowsNothing), "a druid without forms");
    Expect(FindRotation(1, Role::Melee, 1, knowsNothing)->rotation == "arms", "Fury without Whirlwind fights as Arms");
    Expect(FindRotation(5, Role::Ranged, 1, knowsAll)->rotation == "holy dps" && FindRotation(5, Role::Ranged, 2, knowsAll)->rotation == "shadow", "a priest's damage follows its tree");
    Expect(FindRotation(6, Role::Melee, 0, knowsAll)->rotation == "unholy", "a Blood death knight without the tank role");
    Expect(!LoadedRole(2, [](std::string const&) { return false; }), "nothing loaded is no role");
    std::cout << checks << " checks, " << wrong << " wrong\n";
    return wrong != 0;
}
