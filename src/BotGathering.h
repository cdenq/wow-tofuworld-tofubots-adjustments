/*
 * mod-tofubots-adjustments, gathering (Tofu Worldview): the Gathering job of paladin bots, which ride along with their master on gathering trips, and Round Up, a task any bot can be sent on: it pulls every mob it can keep inside their leash, then fights them all at once (BotGathering.cpp).
 */

#ifndef TOFUBOTS_GATHERING_H
#define TOFUBOTS_GATHERING_H

#include <string>

namespace TofuBots::Gathering
{
    // Strategy names, in both engines: the job, and the task while it runs (it takes the job's place).
    std::string const JOB = "tofu gathering";
    std::string const ROUND_UP = "tofu round up";
}

#endif
