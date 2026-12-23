/*
 * Prints where the riding table (src/BotRideTable.h) takes a bot from every cell, for each kind of bot, and checks it against the table Chris settled (2026-12-21), written out again below. No server needed:
 *   g++ -std=c++20 -Wall -Wextra -Isrc tests/ride_table_test.cpp -o /tmp/ride_table_test && /tmp/ride_table_test
 */

#include "BotRideTable.h"

#include <cstdio>
#include <string>

using namespace TofuBots::RideTable;

namespace
{
    enum class End { Foot, Form, Ground, FlyerDown, FlyerUp, Loop };

    char const* const ENDS[] = { "foot", "form", "ground mount", "flyer, landed", "flyer, in the air", "LOOP" };
    char const* const MAINS[] = { "On foot", "In water", "Form", "Ground mount", "Flyer, grounded", "Flying" };
    char const* const BOTS[] = { "On foot", "Form", "Ground mount", "Flyer, grounded", "Flyer in air" };

    // Follows the table until the bot stays as it is, the way BotRiding.cpp carries it out: air first, a landing before any change on the ground, then the first step. Every cast works.
    End Settle(MainRide main, BotRide bot, Can can, Mount mount = Mount::Auto)
    {
        for (int i = 0; i < 12; ++i)
        {
            Step const first = Steps(mount, main, bot, can).front();
            Air const air = WantedAir(mount, main, bot, first, can, main == MainRide::Flying, true);
            BotRide next = bot;
            if (OnFlyer(bot))
                next = air == Air::Down ? BotRide::FlyerGrounded : BotRide::Flying;
            bool const arrives = can.isFar && (main == MainRide::Foot || main == MainRide::Water);
            if (next == bot && !Rides(bot, first))
            {
                switch (first)
                {
                    case Step::Form: next = BotRide::Form; break;
                    case Step::Fly: next = BotRide::FlyerGrounded; break;
                    case Step::Walk: next = BotRide::FlyerGrounded; break;
                    case Step::Ground: next = BotRide::Ground; break;
                    default: next = BotRide::Foot; break;
                }
            }
            if (next == bot && arrives && bot != BotRide::Foot)
            {
                can.isFar = can.catchUp = false;
                continue;
            }
            if (next == bot)
            {
                switch (bot)
                {
                    case BotRide::Foot: return End::Foot;
                    case BotRide::Form: return End::Form;
                    case BotRide::Ground: return End::Ground;
                    case BotRide::FlyerGrounded: return End::FlyerDown;
                    default: return End::FlyerUp;
                }
            }
            bot = next;
        }
        return End::Loop;
    }

    // Chris's cells. F form, U flyer in the air, D flyer landed, G ground mount, W a flying mount walking (a bot with no real ground mount), 0 on foot, = stays as it came. Left to right, the first the bot can take.
    char const* const SPEC[6][5] = {
        { "0", "0", "0", "0", "0" },
        { "0", "0", "0", "0", "0" },
        { "FUGW0", "FUGW0", "FU=", "FUG=", "FUG=" },
        { "GUWF0", "GUWF0", "=", "GU=", "GU=" },
        { "DGWF0", "DGWF0", "D=", "=", "D=" },
        { "UGWF0", "UGWF0", "U=", "UG=", "=" },
    };

    End Expected(int main, int bot, Can const& can)
    {
        for (char const* c = SPEC[main][bot]; *c; ++c)
            switch (*c)
            {
                case 'F': if (can.form) return End::Form; break;
                case 'U': if (can.fly) return End::FlyerUp; break;
                case 'D': if (can.fly) return End::FlyerDown; break;
                case 'G': if (can.ground) return End::Ground; break;
                case 'W': if (can.walk) return End::FlyerDown; break;
                case '0': return End::Foot;
                default:
                    // A flyer that cannot fly here stands on the ground.
                    return bot == 2 ? End::Ground : bot == 1 ? End::Form : bot == 4 && can.fly ? End::FlyerUp : End::FlyerDown;
            }
        return End::Loop;
    }

    // The fixed mount settings (Chris, 2026-12-23): the best the bot can take in the setting's order; one it rides already counts as one it can take. On Flying a flyer is where Auto has a flyer: up with a flying master and over one who rides on the ground, else landed.
    End ExpectedFixed(Mount mount, MainRide main, BotRide bot, Can const& can)
    {
        bool const flyer = OnFlyer(bot);
        bool const up = can.fly && (main == MainRide::Flying || main == MainRide::Ground || main == MainRide::Form);
        if (mount == Mount::Flying && (can.fly || flyer))
            return up ? End::FlyerUp : End::FlyerDown;
        if (mount == Mount::Ground || mount == Mount::Flying)
        {
            if (can.ground || bot == BotRide::Ground)
                return End::Ground;
            if (can.walk || flyer)
                return End::FlyerDown;
        }
        if (mount != Mount::Foot && (can.form || bot == BotRide::Form))
            return End::Form;
        return End::Foot;
    }

    void Print(char const* kind, Can const& can)
    {
        std::printf("\n%s\n| Main / Bot |", kind);
        for (char const* bot : BOTS)
            std::printf(" %s |", bot);
        std::printf("\n|---|---|---|---|---|---|\n");
        for (int main = 0; main < 6; ++main)
        {
            std::printf("| %s |", MAINS[main]);
            for (int bot = 0; bot < 5; ++bot)
                std::printf(" %s |", (bot == 1 && !can.form) || (bot == 2 && !can.ground) || (bot > 2 && !can.fly && !can.walk) ? "-" : ENDS[int(Settle(MainRide(main), BotRide(bot), can))]);
            std::printf("\n");
        }
    }
}

int main()
{
    int cells = 0;
    int wrong = 0;
    for (int kind = 0; kind < 32; ++kind)
    {
        Can can;
        can.form = kind & 1;
        can.fly = kind & 2;
        can.ground = kind & 4;
        can.walk = kind & 8;
        can.isFar = kind & 16;
        for (int main = 0; main < 6; ++main)
            for (int bot = 0; bot < 5; ++bot)
                for (int catchUp = 0; catchUp < (can.isFar && can.form ? 2 : 1); ++catchUp)
                {
                    can.catchUp = catchUp;
                    // A bot that cannot be in that column.
                    if ((bot == 1 && !can.form) || (bot == 2 && !can.ground) || (bot == 3 && !can.fly && !can.walk) || (bot == 4 && !can.fly))
                        continue;
                    for (Mount const mount : { Mount::Ground, Mount::Flying, Mount::Form, Mount::Foot })
                    {
                        ++cells;
                        End const got = Settle(MainRide(main), BotRide(bot), can, mount);
                        End const want = ExpectedFixed(mount, MainRide(main), BotRide(bot), can);
                        if (got == want)
                            continue;
                        ++wrong;
                        std::printf("WRONG setting %d, main %s, bot %s, form %d fly %d ground %d walk %d far %d: %s, not %s\n", int(mount), MAINS[main], BOTS[bot], can.form, can.fly, can.ground, can.walk, can.isFar, ENDS[int(got)], ENDS[int(want)]);
                    }
                    ++cells;
                    End const got = Settle(MainRide(main), BotRide(bot), can);
                    End const want = Expected(main, bot, can);
                    if (got == want)
                        continue;
                    ++wrong;
                    std::printf("WRONG main %s, bot %s, form %d fly %d ground %d walk %d far %d: %s, not %s\n", MAINS[main], BOTS[bot], can.form, can.fly, can.ground, can.walk, can.isFar, ENDS[int(got)], ENDS[int(want)]);
                }
    }

    Print("Druid, can fly here (a shaman with a flying mount is the same)", { .form = true, .fly = true, .ground = true, .walk = true });
    Print("Druid or shaman, cannot fly here", { .form = true, .ground = true });
    Print("Druid or shaman with no mount, cannot fly here", { .form = true });
    Print("Other class, can fly here", { .fly = true, .ground = true, .walk = true });
    Print("Other class, can fly here, no ground mount", { .fly = true, .walk = true });
    Print("Other class, cannot fly here", { .ground = true });
    Print("Other class, no mount", {});
    std::printf("\n%d cells checked, %d wrong\n", cells, wrong);
    return wrong != 0;
}
