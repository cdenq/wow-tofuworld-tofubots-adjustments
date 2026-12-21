/*
 * mod-tofubots-adjustments, druid forms (Tofu Worldview): what riding (BotRiding.cpp) needs from BotDruidForms.cpp.
 */

#ifndef TOFUBOTS_DRUID_FORMS_H
#define TOFUBOTS_DRUID_FORMS_H

namespace TofuBots::DruidForms
{
    // How far from a master on foot a druid shifts for the way to him (TofuBotsAdjustments.DruidForms.TravelDistance); 0 when druid forms are off.
    float CatchUpDistance();
}

#endif
