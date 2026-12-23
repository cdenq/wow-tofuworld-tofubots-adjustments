/*
 * mod-tofubots-adjustments (Tofu Worldview): the riding table (Chris, 2026-12-21): what a bot rides, by how its master moves and how it moves itself. Every rule about mounts, travel forms, and flight beside a master is here; BotRiding.cpp reads the world into these types and carries the answer out.
 *
 * No game headers, so the whole table can be printed and tested outside the server (tests/ride_table_test.cpp).
 */

#ifndef TOFUBOTS_RIDE_TABLE_H
#define TOFUBOTS_RIDE_TABLE_H

#include "BotModel.h"

#include <vector>

namespace TofuBots::RideTable
{
    // The bot's mount setting ("set mount"). Auto is the table below; the others are kept whatever the master does.
    using Model::Mount;

    // How the master moves.
    enum class MainRide
    {
        Foot,          // on foot, cat, bear, moonkin, and tree included, or in a vehicle
        Water,         // swimming, or in Aquatic Form
        Form,          // Travel Form or Ghost Wolf
        Ground,        // a ground mount, or a mount that does not fly here
        FlyerGrounded, // a flying mount standing on the ground
        Flying,        // a flying mount in the air, or a druid flight form
    };

    // How the bot moves.
    enum class BotRide
    {
        Foot,
        Form,          // Travel Form or Ghost Wolf
        Ground,
        FlyerGrounded, // a flying mount or a flight form, on the ground
        Flying,
    };

    // What the bot can take where it stands.
    struct Can
    {
        bool form = false;    // Travel Form or Ghost Wolf
        bool fly = false;     // a flying mount or a flight form that can take off here
        bool ground = false;  // a real ground mount
        bool walk = false;    // a flying mount as a ground mount, for a bot with no real one
        bool isFar = false;   // farther from its master than the catch-up distance (10 yards)
        bool catchUp = false; // a druid on foot, far enough from a master on foot to shift for the way to him
    };

    enum class Step
    {
        Keep,   // stay as it is
        Form,
        Fly,    // the flyer; Air says whether it takes off
        Ground,
        Walk,
        GetOff, // dismount, or leave the travel or flight form
    };

    // Where a bot on something that flies should be.
    enum class Air
    {
        Down,     // on the ground
        WithMain, // in the air with its flying master (stock follow)
        Over,     // in the air over a master who is on the ground
        ToMain,   // flying to a master on foot who is far away
    };

    inline bool OnFlyer(BotRide bot) { return bot == BotRide::FlyerGrounded || bot == BotRide::Flying; }

    // The steps to try, best first, only those the bot can take; the first that works ends it. Keep is always last. A step the bot already rides means it stays on it.
    inline std::vector<Step> Steps(MainRide main, BotRide bot, Can const& can)
    {
        std::vector<Step> wanted;
        bool const onFoot = bot == BotRide::Foot || bot == BotRide::Form;
        switch (main)
        {
            case MainRide::Foot:
            case MainRide::Water:
                if (bot == BotRide::Foot)
                {
                    if (can.catchUp)
                        wanted = { Step::Fly, Step::Form };
                }
                else if (!can.isFar)
                    wanted = { Step::GetOff };
                break;
            case MainRide::Form:
                if (onFoot)
                    wanted = { Step::Form, Step::Fly, Step::Ground, Step::Walk };
                else if (bot == BotRide::Ground)
                    wanted = { Step::Form, Step::Fly };
                else
                    wanted = { Step::Form, Step::Fly, Step::Ground };
                break;
            case MainRide::Ground:
                if (onFoot)
                    wanted = { Step::Ground, Step::Fly, Step::Walk, Step::Form };
                else if (OnFlyer(bot))
                    wanted = { Step::Ground, Step::Fly };
                break;
            case MainRide::FlyerGrounded:
            case MainRide::Flying:
                if (onFoot)
                    wanted = { Step::Fly, Step::Ground, Step::Walk, Step::Form };
                else if (bot == BotRide::Ground)
                    wanted = { Step::Fly };
                else if (main == MainRide::Flying && bot == BotRide::FlyerGrounded)
                    wanted = { Step::Fly, Step::Ground };
                break;
        }

        std::vector<Step> steps;
        for (Step const step : wanted)
            if ((step == Step::Form && can.form) || (step == Step::Fly && can.fly) || (step == Step::Ground && can.ground) || (step == Step::Walk && can.walk) || step == Step::GetOff)
                steps.push_back(step);
        steps.push_back(Step::Keep);
        return steps;
    }

    // Whether the bot already rides what the step gives.
    inline bool Rides(BotRide bot, Step step)
    {
        switch (step)
        {
            case Step::Keep: return true;
            case Step::Form: return bot == BotRide::Form;
            case Step::Fly: return OnFlyer(bot);
            case Step::Ground: return bot == BotRide::Ground;
            default: return false;
        }
    }

    // A fixed mount setting: what it wants, best first.
    inline std::vector<Step> FixedOrder(Mount mount)
    {
        switch (mount)
        {
            case Mount::Ground: return { Step::Ground, Step::Walk, Step::Form };
            case Mount::Flying: return { Step::Fly, Step::Ground, Step::Walk, Step::Form };
            case Mount::Form: return { Step::Form };
            default: return {};
        }
    }

    // The steps for any mount setting, by the rules of the table: a better ride than the bot's own, else it keeps its own when the setting has it, else it gets off.
    inline std::vector<Step> Steps(Mount mount, MainRide main, BotRide bot, Can const& can)
    {
        if (mount == Mount::Auto)
            return Steps(main, bot, can);
        std::vector<Step> steps;
        for (Step const step : FixedOrder(mount))
        {
            // A flying mount on the ground is what Walk gives.
            if (Rides(bot, step) || (step == Step::Walk && OnFlyer(bot)))
            {
                steps.push_back(Step::Keep);
                return steps;
            }
            if ((step == Step::Form && can.form) || (step == Step::Fly && can.fly) || (step == Step::Ground && can.ground) || (step == Step::Walk && can.walk))
                steps.push_back(step);
        }
        if (steps.empty() && bot != BotRide::Foot)
            steps.push_back(Step::GetOff);
        steps.push_back(Step::Keep);
        return steps;
    }

    // Settings that keep the bot on the ground beside a flying master.
    inline bool StaysDown(Mount mount) { return mount == Mount::Ground || mount == Mount::Form || mount == Mount::Foot; }

    // Where a bot on a flyer should be, given its first step. mainInAir: a flight form can stand on the ground, and its bots are in the air anyway. canFlyTo: the way to a master on foot is open to a flyer (he is outdoors).
    inline Air WantedAir(MainRide main, BotRide bot, Step first, Can const& can, bool mainInAir, bool canFlyTo)
    {
        if (!OnFlyer(bot) || !can.fly)
            return Air::Down;
        switch (main)
        {
            case MainRide::Flying:
                return mainInAir ? Air::WithMain : Air::Over;
            case MainRide::Form:
            case MainRide::Ground:
                return first == Step::Fly ? Air::Over : Air::Down;
            case MainRide::Foot:
            case MainRide::Water:
                return can.isFar && canFlyTo ? Air::ToMain : Air::Down;
            default:
                return Air::Down;
        }
    }

    // The same for any mount setting: on Flying the bot is where a bot on a flyer is on Auto.
    inline Air WantedAir(Mount mount, MainRide main, BotRide bot, Step first, Can const& can, bool mainInAir, bool canFlyTo)
    {
        if (StaysDown(mount))
            return Air::Down;
        return WantedAir(main, bot, mount == Mount::Flying ? Step::Fly : first, can, mainInAir, canFlyTo);
    }
}

#endif
