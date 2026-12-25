/*
 * mod-tofubots-adjustments (Tofu Worldview): the mail of a player's own bots (Chris, 2026-12-25).
 *
 *  - "check mail": what waits, from anywhere. One report for all bots: letters with an item or gold, then cash on delivery with what it costs, each as a total and then per bot, then the bots with nothing. Plain letters do not count, and nothing is taken.
 *  - "collect mail": the bot walks to the nearest mailbox and takes every item and all gold. It never pays cash on delivery. What does not fit stays in the mailbox.
 *
 * No letter is deleted, with one exception: from FULL letters on the server refuses new mail from players, so a bot that collects then loses its oldest letters without item, gold, or cash on delivery, only as many as it takes to get below that.
 *
 * Mail is read and taken on the world thread only, through the handlers a player's own mailbox uses. Collecting is one of the jobs in BotTools.h (Job::Mail): over the stance and movement mode, ended by a movement command, a stop command, another job, or a fight. No conf keys of its own.
 */

#include "GameObject.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "Action.h"
#include "ChatCommandTrigger.h"
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "Event.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "MovementActions.h"
#include "NamedObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "Strategy.h"
#include "Trigger.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BotChannel.h"
#include "BotController.h"
#include "BotRiding.h"
#include "BotSpots.h"
#include "BotTools.h"
#include "TofuBotReport.h"
#include "TofuBotsCommon.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    std::string const STRATEGY_NAME = "tofu mail";
    std::string const STRATEGY_ENTRY = "+" + STRATEGY_NAME;
    std::string const CMD_CHECK = "check mail";
    std::string const ACT_CHECK = "tofu check mail";
    std::string const CMD_COLLECT = "collect mail";
    std::string const ACT_COLLECT = "tofu collect mail";
    std::string const JOB = "tofu mail job"; // trigger and action

    constexpr float ARRIVE_DISTANCE = 30.0f;
    constexpr uint32 GATHER_MS = 1500; // bots act on a party message on their own ticks: wait this long after the last one joined
    constexpr uint32 ANSWER_MS = 10 * IN_MILLISECONDS;
    constexpr uint32 FULL = 100;       // MailHandler.cpp refuses a letter to a player who has more

    std::string Count(uint32 n, char const* what) { return std::to_string(n) + " " + what + (n == 1 ? "" : "s"); }

    std::string Money(uint32 copper)
    {
        std::string text;
        for (auto const& [amount, unit] : { std::pair<uint32, char const*>{ copper / GOLD, "g" }, { copper % GOLD / SILVER, "s" }, { copper % SILVER, "c" } })
            if (amount)
                text += (text.empty() ? "" : " ") + std::to_string(amount) + unit;
        return text.empty() ? "0c" : text;
    }

    // Delivered, and not on its way out.
    bool IsThere(Mail const* mail)
    {
        time_t const now = GameTime::GetGameTime().count();
        return mail->state != MAIL_STATE_DELETED && mail->deliver_time <= now && mail->expire_time > now;
    }

    // ---------------------------------------------------------------- check mail

    struct Round
    {
        uint32 lastJoinMs = 0;
        std::vector<ObjectGuid> bots;
    };

    struct MailJob
    {
        TofuBots::Spots::Spot mailbox;
        uint32 startMs = 0;
        uint32 walkMs = 0;
        uint32 askedMs = 0; // the world thread was asked to take the mail; 0: still walking
    };

    struct Taken
    {
        uint32 items = 0;
        uint32 money = 0;
        uint32 leftItems = 0; // did not fit
        uint32 deleted = 0;
        bool bagsFull = false;
        bool noMailbox = false;
    };

    std::mutex lock;
    std::unordered_map<ObjectGuid, Round> rounds; // by master
    std::unordered_map<ObjectGuid, MailJob> jobs;
    std::unordered_map<ObjectGuid, ObjectGuid> requests; // bot -> mailbox
    std::unordered_map<ObjectGuid, Taken> answers;

    void PostCheck(Player* master, std::vector<Player*> const& bots)
    {
        using Names = std::vector<std::pair<std::string, std::string>>;
        Names waiting;
        Names cod;
        Names nothing;
        uint32 letters = 0;
        uint32 codLetters = 0;
        uint64 codMoney = 0;
        for (Player* bot : bots)
        {
            uint32 own = 0;
            uint32 ownCod = 0;
            uint64 ownMoney = 0;
            for (Mail const* mail : bot->GetMails())
            {
                if (!IsThere(mail))
                    continue;
                if (mail->COD)
                {
                    ++ownCod;
                    ownMoney += mail->COD;
                }
                else if (mail->HasItems() || mail->money)
                    ++own;
            }
            if (own)
                waiting.emplace_back(bot->GetName(), std::to_string(own));
            if (ownCod)
                cod.emplace_back(bot->GetName(), std::to_string(ownCod) + ", " + Money(static_cast<uint32>(ownMoney)));
            if (!own && !ownCod)
                nothing.emplace_back(bot->GetName(), "");
            letters += own;
            codLetters += ownCod;
            codMoney += ownMoney;
        }
        auto tell = [master](std::vector<std::string> const& lines)
        {
            for (std::string const& line : lines)
                TofuBots::Channel::MasterLine(master, line);
        };
        if (!waiting.empty())
            tell(TofuBotReport::ResultLines("Mail to pick up: " + Count(letters, "letter"), waiting));
        if (!cod.empty())
            tell(TofuBotReport::ResultLines("Cash on delivery: " + Count(codLetters, "letter") + ", " + Money(static_cast<uint32>(codMoney)), cod));
        if (!nothing.empty())
            tell(TofuBotReport::ResultLines("Nothing to pick up", nothing, bots.size()));
    }

    void PostRounds()
    {
        uint32 const now = getMSTime();
        std::vector<std::pair<ObjectGuid, Round>> ready;
        {
            std::lock_guard<std::mutex> guard(lock);
            for (auto itr = rounds.begin(); itr != rounds.end();)
            {
                if (getMSTimeDiff(itr->second.lastJoinMs, now) < GATHER_MS)
                {
                    ++itr;
                    continue;
                }
                ready.emplace_back(itr->first, std::move(itr->second));
                itr = rounds.erase(itr);
            }
        }
        for (auto const& [masterGuid, round] : ready)
        {
            Player* master = ObjectAccessor::FindPlayer(masterGuid);
            if (!master)
                continue;
            std::vector<Player*> bots;
            for (ObjectGuid guid : round.bots)
                if (Player* bot = ObjectAccessor::FindPlayer(guid))
                    bots.push_back(bot);
            PostCheck(master, bots);
        }
    }

    // ---------------------------------------------------------------- collect mail

    bool HasJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(lock);
        return jobs.count(guid) != 0;
    }

    std::optional<MailJob> GetJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(lock);
        auto const itr = jobs.find(guid);
        return itr == jobs.end() ? std::nullopt : std::optional<MailJob>(itr->second);
    }

    void SetJob(ObjectGuid guid, MailJob const& job)
    {
        std::lock_guard<std::mutex> guard(lock);
        jobs[guid] = job;
    }

    void DropJob(ObjectGuid guid)
    {
        std::lock_guard<std::mutex> guard(lock);
        jobs.erase(guid);
        requests.erase(guid);
        answers.erase(guid);
    }

    bool HoldsItem(Mail const* mail, ObjectGuid::LowType item)
    {
        return std::any_of(mail->items.begin(), mail->items.end(), [item](MailItemInfo const& info) { return info.item_guid == item; });
    }

    // Makes room in a mailbox that takes no more letters.
    uint32 DeleteOldest(Player* bot, ObjectGuid mailbox)
    {
        std::vector<Mail const*> plain;
        uint32 size = 0;
        for (Mail const* mail : bot->GetMails())
        {
            if (mail->state == MAIL_STATE_DELETED)
                continue;
            ++size;
            if (IsThere(mail) && !mail->HasItems() && !mail->money && !mail->COD)
                plain.push_back(mail);
        }
        if (size < FULL)
            return 0;
        std::sort(plain.begin(), plain.end(), [](Mail const* a, Mail const* b) { return a->messageID < b->messageID; });
        uint32 deleted = 0;
        for (Mail const* mail : plain)
        {
            if (size < FULL)
                break;
            WorldPacket packet(CMSG_MAIL_DELETE, 8 + 4 + 4);
            packet << mailbox << uint32(mail->messageID) << uint32(mail->mailTemplateId);
            bot->GetSession()->HandleMailDelete(packet);
            if (mail->state != MAIL_STATE_DELETED)
                continue;
            --size;
            ++deleted;
        }
        if (deleted)
            bot->SaveToDB(false, false); // the letters count until the mail is saved
        return deleted;
    }

    Taken TakeAll(Player* bot, ObjectGuid mailbox)
    {
        Taken taken;
        if (!bot->GetGameObjectIfCanInteractWith(mailbox, GAMEOBJECT_TYPE_MAILBOX))
        {
            taken.noMailbox = true;
            return taken;
        }
        std::vector<uint32> ids;
        for (Mail const* mail : bot->GetMails())
            if (IsThere(mail) && !mail->COD && (mail->HasItems() || mail->money))
                ids.push_back(mail->messageID);
        for (uint32 id : ids)
        {
            Mail const* mail = bot->GetMail(id);
            if (!mail || mail->COD)
                continue;
            if (mail->money)
            {
                uint32 const before = bot->GetMoney();
                WorldPacket packet(CMSG_MAIL_TAKE_MONEY, 8 + 4);
                packet << mailbox << id;
                bot->GetSession()->HandleMailTakeMoney(packet);
                taken.money += bot->GetMoney() - std::min(before, bot->GetMoney());
            }
            std::vector<MailItemInfo> const items = mail->items;
            for (MailItemInfo const& info : items)
            {
                if (!bot->GetMItem(info.item_guid))
                    continue;
                WorldPacket packet(CMSG_MAIL_TAKE_ITEM, 8 + 4 + 4);
                packet << mailbox << id << uint32(info.item_guid);
                bot->GetSession()->HandleMailTakeItem(packet);
                if (HoldsItem(mail, info.item_guid))
                    ++taken.leftItems;
                else
                    ++taken.items;
            }
        }
        taken.bagsFull = taken.leftItems && !bot->GetFreeInventorySpace();
        taken.deleted = DeleteOldest(bot, mailbox);
        return taken;
    }

    void ProcessRequests()
    {
        std::unordered_map<ObjectGuid, ObjectGuid> work;
        {
            std::lock_guard<std::mutex> guard(lock);
            work.swap(requests);
        }
        for (auto const& [guid, mailbox] : work)
        {
            Player* bot = ObjectAccessor::FindPlayer(guid);
            if (!bot || !bot->IsAlive())
                continue;
            Taken const taken = TakeAll(bot, mailbox);
            if (taken.deleted)
                LOG_INFO("module", "TofuBotsAdjustments: mail: deleted the {} oldest plain letter(s) of {}, whose mailbox was full.", taken.deleted, bot->GetName());
            std::lock_guard<std::mutex> guard(lock);
            if (jobs.count(guid))
                answers[guid] = taken;
        }
    }

    // ---------------------------------------------------------------- the bot

    bool IsMailBot(Player* bot, PlayerbotAI* botAI)
    {
        Player* master = bot && botAI ? botAI->GetMaster() : nullptr;
        return master && master != bot && TofuBots::IsClientPlayer(master) && TofuBots::IsOwnBot(bot);
    }

    class TofuCheckMailAction : public Action
    {
    public:
        TofuCheckMailAction(PlayerbotAI* botAI) : Action(botAI, ACT_CHECK) {}

        bool Execute(Event event) override
        {
            if (!IsMailBot(bot, botAI) || event.getOwner() != botAI->GetMaster())
                return false;
            std::lock_guard<std::mutex> guard(lock);
            Round& round = rounds[botAI->GetMaster()->GetGUID()];
            round.lastJoinMs = getMSTime();
            if (std::find(round.bots.begin(), round.bots.end(), bot->GetGUID()) == round.bots.end())
                round.bots.push_back(bot->GetGUID());
            return true;
        }
    };

    class TofuCollectMailAction : public Action
    {
    public:
        TofuCollectMailAction(PlayerbotAI* botAI) : Action(botAI, ACT_COLLECT) {}

        bool Execute(Event event) override
        {
            if (!IsMailBot(bot, botAI) || event.getOwner() != botAI->GetMaster() || !bot->IsAlive())
                return false;
            if (bot->IsInCombat())
            {
                TofuBotReport::Say(bot, "Cannot collect mail, in combat");
                return true;
            }
            std::optional<TofuBots::Spots::Spot> const mailbox = TofuBots::Spots::Nearest(bot, TofuBots::Spots::Kind::Mailbox);
            if (!mailbox)
            {
                TofuBotReport::Say(bot, "No mailbox within " + TofuBots::Spots::RangeText());
                return true;
            }
            TofuBots::Tools::StopOthers(bot, botAI, TofuBots::Tools::Job::Mail);
            DropJob(bot->GetGUID());
            SetJob(bot->GetGUID(), { *mailbox, getMSTime(), TofuBots::Spots::WalkTime(bot, *mailbox), 0 });
            return true;
        }
    };

    class TofuMailJobTrigger : public Trigger
    {
    public:
        TofuMailJobTrigger(PlayerbotAI* botAI) : Trigger(botAI, JOB) {}

        bool IsActive() override { return bot && !TofuBots::Tools::Fighting(bot) && HasJob(bot->GetGUID()); }
    };

    class TofuMailJobAction : public MovementAction
    {
    public:
        TofuMailJobAction(PlayerbotAI* botAI) : MovementAction(botAI, JOB) {}

        bool Execute(Event /*event*/) override
        {
            std::optional<MailJob> job = GetJob(bot->GetGUID());
            if (!job)
                return false;
            if (!IsMailBot(bot, botAI) || !bot->IsAlive() || bot->GetMapId() != job->mailbox.mapId)
            {
                DropJob(bot->GetGUID());
                return false;
            }
            return job->askedMs ? Answered(*job) : Walk(*job);
        }

    private:
        bool Walk(MailJob& job)
        {
            if (getMSTimeDiff(job.startMs, getMSTime()) > job.walkMs)
                return Stop("could not reach the mailbox in time");
            if (bot->IsNonMeleeSpellCast(false))
                return true;
            TofuBots::Riding::GetOffFor(bot, TofuBots::Riding::ERRAND_MS);
            if (bot->GetExactDist(job.mailbox.x, job.mailbox.y, job.mailbox.z) > ARRIVE_DISTANCE)
            {
                if (!MoveTo(job.mailbox.mapId, job.mailbox.x, job.mailbox.y, job.mailbox.z) && !IsMovingAllowed())
                    return Stop("cannot move right now");
                return true;
            }
            GameObject* mailbox = TofuBots::Spots::Find(bot, job.mailbox);
            if (!mailbox)
                return Stop("the mailbox is not there");
            if (!bot->GetGameObjectIfCanInteractWith(mailbox->GetGUID(), GAMEOBJECT_TYPE_MAILBOX) || !bot->IsWithinDistInMap(mailbox, INTERACTION_DISTANCE - 1.0f))
            {
                MoveTo(mailbox, 2.0f);
                return true;
            }
            bot->StopMoving();
            job.askedMs = std::max<uint32>(getMSTime(), 1);
            std::lock_guard<std::mutex> guard(lock);
            jobs[bot->GetGUID()] = job;
            requests[bot->GetGUID()] = mailbox->GetGUID();
            return true;
        }

        bool Answered(MailJob const& job)
        {
            Taken taken;
            {
                std::lock_guard<std::mutex> guard(lock);
                auto const itr = answers.find(bot->GetGUID());
                if (itr == answers.end())
                {
                    if (getMSTimeDiff(job.askedMs, getMSTime()) <= ANSWER_MS)
                        return true;
                    taken.noMailbox = true;
                }
                else
                    taken = itr->second;
            }
            if (taken.noMailbox)
                return Stop("the mailbox did not answer");
            DropJob(bot->GetGUID());
            std::string what = taken.items ? Count(taken.items, "item") : "";
            if (taken.money)
                what += (what.empty() ? "" : ", ") + Money(taken.money);
            if (!what.empty())
                TofuBotReport::Say(bot, "Collected mail", what);
            if (taken.leftItems)
                TofuBotReport::Say(bot, taken.bagsFull ? "Bags full, left mail behind" : "Left mail it cannot carry", Count(taken.leftItems, "item"));
            if (what.empty() && !taken.leftItems)
                TofuBotReport::Say(bot, "No mail to collect");
            return true;
        }

        bool Stop(std::string const& why)
        {
            DropJob(bot->GetGUID());
            TofuBotReport::Say(bot, "Stopped collecting mail", why);
            return true;
        }
    };

    // ---------------------------------------------------------------- strategy and registration

    class TofuMailStrategy : public Strategy
    {
    public:
        TofuMailStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

        std::string const getName() override { return STRATEGY_NAME; }

        void InitTriggers(std::vector<TriggerNode*>& triggers) override
        {
            triggers.push_back(new TriggerNode(CMD_CHECK, { NextAction(ACT_CHECK, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(CMD_COLLECT, { NextAction(ACT_COLLECT, ACTION_PASSTHROUGH) }));
            triggers.push_back(new TriggerNode(JOB, { NextAction(JOB, ACTION_MOVE + 9.0f) }));
        }
    };

    class TofuMailStrategyContext : public NamedObjectContext<Strategy>
    {
    public:
        TofuMailStrategyContext() { creators[STRATEGY_NAME] = [](PlayerbotAI* botAI) -> Strategy* { return new TofuMailStrategy(botAI); }; }
    };

    class TofuMailTriggerContext : public NamedObjectContext<Trigger>
    {
    public:
        TofuMailTriggerContext()
        {
            creators[CMD_CHECK] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_CHECK); };
            creators[CMD_COLLECT] = [](PlayerbotAI* botAI) -> Trigger* { return new ChatCommandTrigger(botAI, CMD_COLLECT); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Trigger* { return new TofuMailJobTrigger(botAI); };
        }
    };

    class TofuMailActionContext : public NamedObjectContext<Action>
    {
    public:
        TofuMailActionContext()
        {
            creators[ACT_CHECK] = [](PlayerbotAI* botAI) -> Action* { return new TofuCheckMailAction(botAI); };
            creators[ACT_COLLECT] = [](PlayerbotAI* botAI) -> Action* { return new TofuCollectMailAction(botAI); };
            creators[JOB] = [](PlayerbotAI* botAI) -> Action* { return new TofuMailJobAction(botAI); };
        }
    };

    template <class... Ctx>
    void RegisterIn()
    {
        (Ctx::sharedStrategyContexts.Add(new TofuMailStrategyContext()), ...);
        (Ctx::sharedTriggerContexts.Add(new TofuMailTriggerContext()), ...);
        (Ctx::sharedActionContexts.Add(new TofuMailActionContext()), ...);
    }

    void AppendStrategy(std::string& list)
    {
        if (list.find(STRATEGY_ENTRY) != std::string::npos)
            return;
        if (!list.empty() && list.back() != ',')
            list += ",";
        list += STRATEGY_ENTRY;
    }
}

class TofuBotMail_WorldScript : public WorldScript
{
public:
    TofuBotMail_WorldScript() : WorldScript("TofuBotMail_WorldScript", { WORLDHOOK_ON_UPDATE }) {}

    void OnUpdate(uint32 /*diff*/) override
    {
        PostRounds();
        ProcessRequests();
        if (!registered)
        {
            registered = true;
            TofuBots::Tools::RegisterJob(TofuBots::Tools::Job::Mail, { [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* /*botAI*/, bool /*byCommand*/) -> std::optional<TofuBots::Tools::Stopped>
            {
                if (!HasJob(bot->GetGUID()))
                    return std::nullopt;
                DropJob(bot->GetGUID());
                return TofuBots::Tools::Stopped{ "collecting mail", "" };
            } });
            TofuBots::Controller::RegisterTask(TofuBots::Model::Task::Mail, [](Player* bot) { return HasJob(bot->GetGUID()); }, [](Player* bot, PlayerbotAI* botAI) { TofuBots::Tools::EndQuietly(bot, botAI, TofuBots::Tools::Job::Mail); }, true);
            RegisterIn<WarriorAiObjectContext, PaladinAiObjectContext, DruidAiObjectContext, DKAiObjectContext, HunterAiObjectContext, MageAiObjectContext, PriestAiObjectContext, RogueAiObjectContext, ShamanAiObjectContext, WarlockAiObjectContext>();
            LOG_INFO("module", "TofuBotsAdjustments: mail enabled (check mail, collect mail; cash on delivery is never paid).");
        }
        AppendStrategy(sPlayerbotAIConfig.CombatStrategies);
        AppendStrategy(sPlayerbotAIConfig.NonCombatStrategies);
    }

private:
    bool registered = false;
};

class TofuBotMail_PlayerScript : public PlayerScript
{
public:
    TofuBotMail_PlayerScript() : PlayerScript("TofuBotMail_PlayerScript", { PLAYERHOOK_ON_LOGOUT }) {}

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            DropJob(player->GetGUID());
    }
};

void AddSC_tofubots_mail()
{
    new TofuBotMail_WorldScript();
    new TofuBotMail_PlayerScript();
}
