/*
 * mod-tofubots-adjustments (Tofu Worldview): the server side of TofuBot's Strategy Editor: a bot's job (BotJobs.h) and role (BotRoles.h), for one bot or for every own bot of a class. No conf keys.
 *
 * TofuBot asks with commands on the core's addon command channel, as the invite windows do (BotInvite.cpp):
 *   ".tofuedit state"
 *   ".tofuedit set <job|role> <word> <scope>": words as the chat commands "job" and "role" have them
 *   ".tofuedit reset <scope>": job Normal, role Auto, stance Defensive, Follow, and playerbots' saved strategy changes gone (what "reset botAI" does, and the stance)
 * scope: a bot's name, or "class<class ID>" for his bots of that class.
 * All three are answered with the state of every own bot in his group, as hidden addon whispers with the prefix TofuEdit: "B", "R<name>^<class ID>^<job>^<setting>^<talents' role>^<jobs it can have>^<roles it can play>^<1 when the job decides the role>" entries joined with '~', and "E". Jobs are n, d, and g; roles a (Auto), t, h, m, and r. A change is reported to him by the report standard.
 *
 * Commands run on the world thread between map updates, so a bot's strategies may be changed here.
 */

#include "Chat.h"
#include "CommandScript.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "PlayerbotAI.h"
#include "PlayerbotRepository.h"
#include "Playerbots.h"

#include "BotAutoBehaviors.h"
#include "BotChannel.h"
#include "BotController.h"
#include "BotJobs.h"
#include "BotRoles.h"
#include "TofuBotReport.h"
#include "TofuReception.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    using TofuBots::Jobs::Job;
    using TofuBots::Roles::Role;

    char const* const ADDON_PREFIX = "TofuEdit";
    constexpr std::size_t ADDON_MAX = 240;
    std::string const CLASS_SCOPE = "class";

    void SendAddon(Player* player, std::string const& body)
    {
        if (!player->GetSession() || player->GetSession()->IsSocketClosed())
            return;
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, player, player, std::string(ADDON_PREFIX) + "\t" + body);
        player->GetSession()->SendPacket(&data);
    }

    bool OffersJob(Player* bot, Job job)
    {
        TofuBots::Jobs::Hooks const& hooks = TofuBots::Jobs::HooksOf(job);
        return job == Job::Normal || (hooks.fits && hooks.fits(bot));
    }

    // The first letter of the word tells jobs and roles apart.
    char Letter(Job job) { return TofuBots::Jobs::Name(job)[0]; }
    char Letter(Role role) { return TofuBots::Roles::Word(role)[0]; }

    std::vector<Player*> OwnBots(Player* main)
    {
        std::vector<Player*> bots = TofuBots::AutoBehaviors::OwnBots(main);
        std::sort(bots.begin(), bots.end(), [](Player* a, Player* b) { return a->GetName() < b->GetName(); });
        return bots;
    }

    std::vector<Player*> Chosen(Player* main, std::string const& scope)
    {
        std::vector<Player*> bots = OwnBots(main);
        std::erase_if(bots, [&scope](Player* bot) { return bot->GetName() != scope && CLASS_SCOPE + std::to_string(bot->getClass()) != scope; });
        return bots;
    }

    std::string EntryOf(Player* bot)
    {
        std::string jobs, roles;
        for (Job const job : { Job::Normal, Job::Dailies, Job::Gathering })
            if (OffersJob(bot, job))
                jobs += Letter(job);
        roles += Letter(Role::Auto);
        for (Role const role : TofuBots::Roles::FIXED)
            if (TofuBots::Roles::Offers(bot, role))
                roles += Letter(role);
        return bot->GetName() + "^" + std::to_string(bot->getClass()) + "^" + Letter(TofuBots::Jobs::Of(bot)) + "^" + Letter(TofuBots::Roles::Setting(bot)) + "^" + Letter(TofuBots::Roles::FromTalents(bot)) + "^" + jobs + "^" + roles + "^" + (TofuBots::Roles::JobDecides(bot) ? "1" : "0");
    }

    void SendState(Player* main)
    {
        SendAddon(main, "B");
        std::string body;
        for (Player* bot : OwnBots(main))
        {
            std::string const entry = EntryOf(bot);
            if (!body.empty() && body.size() + entry.size() + 1 > ADDON_MAX)
            {
                SendAddon(main, body);
                body.clear();
            }
            body += (body.empty() ? "R" : "~") + entry;
        }
        if (!body.empty())
            SendAddon(main, body);
        SendAddon(main, "E");
    }

    // Runs change on every chosen bot; it returns the reason why a bot could not, or nothing.
    void Change(Player* main, std::string const& scope, std::string const& action, std::string const& subject, std::function<std::string(Player*, PlayerbotAI*)> const& change)
    {
        std::vector<TofuBotReport::BotResult> results;
        for (Player* bot : Chosen(main, scope))
        {
            PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
            if (!botAI)
                continue;
            TofuBotReport::BotResult result;
            result.bot = bot->GetName();
            result.result = TofuReception::Ignoring(bot) ? "Reception is off" : change(bot, botAI);
            results.push_back(result);
        }
        if (!results.empty())
            for (std::string const& line : TofuBotReport::Format(action, subject, results))
                TofuBots::Channel::MasterLine(main, line);
    }

    void ResetBot(Player* bot, PlayerbotAI* botAI)
    {
        TofuBots::Controller::StopEverything(bot, botAI, getMSTime());
        TofuBots::Roles::Set(bot, Role::Auto);
        TofuBots::Jobs::Set(bot, botAI, Job::Normal);
        PlayerbotRepository::instance().Reset(botAI);
        botAI->ResetStrategies(false); // the talents' rotation, and Follow
        TofuBots::Controller::SetStance(bot, botAI, TofuBots::Model::Stance::Defensive);
    }

    Player* Asker(ChatHandler* handler)
    {
        Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        return TofuBots::IsClientPlayer(player) ? player : nullptr;
    }
}

class TofuBotEditor_CommandScript : public CommandScript
{
public:
    TofuBotEditor_CommandScript() : CommandScript("TofuBotEditor_CommandScript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable editTable =
        {
            { "state", HandleState, SEC_PLAYER, Console::No },
            { "set", HandleSet, SEC_PLAYER, Console::No },
            { "reset", HandleReset, SEC_PLAYER, Console::No },
        };
        static ChatCommandTable commandTable =
        {
            { "tofuedit", editTable },
        };
        return commandTable;
    }

    static bool HandleState(ChatHandler* handler)
    {
        if (Player* player = Asker(handler))
            SendState(player);
        return true;
    }

    static bool HandleSet(ChatHandler* handler, std::string key, std::string word, std::string scope)
    {
        Player* player = Asker(handler);
        if (!player)
            return true;
        if (key == "job")
        {
            if (std::optional<Job> const job = TofuBots::Jobs::Named(word))
            {
                std::string title = word;
                title[0] = static_cast<char>(title[0] - 'a' + 'A');
                Change(player, scope, "Set", "the job to " + title, [job](Player* bot, PlayerbotAI* botAI) -> std::string
                {
                    if (!OffersJob(bot, *job))
                        return "Cannot take this job";
                    TofuBots::Jobs::Set(bot, botAI, *job);
                    return "";
                });
            }
        }
        else if (key == "role")
        {
            if (std::optional<Role> const role = TofuBots::Roles::Named(word))
                Change(player, scope, "Set", std::string("the role to ") + TofuBots::Roles::Name(*role), [role](Player* bot, PlayerbotAI* botAI) -> std::string
                {
                    if (!TofuBots::Roles::Offers(bot, *role))
                        return "Cannot play this role";
                    TofuBots::Roles::Set(bot, *role);
                    TofuBots::Roles::Apply(bot, botAI);
                    return "";
                });
        }
        SendState(player);
        return true;
    }

    static bool HandleReset(ChatHandler* handler, std::string scope)
    {
        Player* player = Asker(handler);
        if (!player)
            return true;
        Change(player, scope, "Reset", "to defaults", [](Player* bot, PlayerbotAI* botAI) -> std::string
        {
            ResetBot(bot, botAI);
            return "";
        });
        SendState(player);
        return true;
    }
};

class TofuBotEditor_WorldScript : public WorldScript
{
public:
    TofuBotEditor_WorldScript() : WorldScript("TofuBotEditor_WorldScript", { WORLDHOOK_ON_STARTUP }) {}

    void OnStartup() override { LOG_INFO("module", "TofuBotsAdjustments: strategy editor enabled (.tofuedit: job and role, for one bot or for every own bot of a class)."); }
};

void AddSC_tofubots_editor()
{
    new TofuBotEditor_CommandScript();
    new TofuBotEditor_WorldScript();
}
