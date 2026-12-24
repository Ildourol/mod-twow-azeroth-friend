#include "AzerothFriendErrands.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendProfessions.h"
#include "Objects/Player.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace
{
    uint32_t g_errandTimeoutSeconds = 240;

    std::string Trim(std::string const& input)
    {
        size_t const b = input.find_first_not_of(" \t\r\n");
        if (b == std::string::npos)
            return "";
        size_t const e = input.find_last_not_of(" \t\r\n");
        return input.substr(b, e - b + 1);
    }

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }
}

namespace AzerothFriendErrands
{
    void LoadConfig()
    {
        g_errandTimeoutSeconds = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Autopilot.Errand.TimeoutSeconds", 240);
    }

    std::string const& Reference()
    {
        static std::string const ref =
            "Errands: follow, stay, grind, loot, repair, sell, mount, dismount, train, craft, bank, guildbank, mail, auction.";
        return ref;
    }

    std::string Normalize(std::string const& raw)
    {
        return Lower(Trim(raw));
    }

    bool IsDenied(std::string const& command)
    {
        return AzerothFriendPlayerbotActions::IsDeniedCommand(command);
    }

    bool IsStrategyChange(std::string const& command)
    {
        std::string const norm = Normalize(command);
        return norm.rfind("+", 0) == 0 || norm.rfind("-", 0) == 0 || norm.rfind("strategy ", 0) == 0;
    }

    bool IsErrand(std::string const& command)
    {
        std::string const norm = Normalize(command);
        if (norm == "follow" || norm == "stay" || norm == "grind" ||
            norm == "loot" || norm == "repair" || norm == "sell" ||
            norm == "mount" || norm == "dismount" ||
            norm == "train" || norm == "trainer" ||
            norm == "craft" || norm == "bank" || norm == "guildbank" ||
            norm == "mail" || norm == "auction" || norm == "ah")
        {
            return true;
        }
        return norm.rfind("craft ", 0) == 0 ||
               norm.rfind("bank ", 0) == 0 ||
               norm.rfind("guildbank ", 0) == 0 ||
               norm.rfind("mail ", 0) == 0 ||
               norm.rfind("auction ", 0) == 0 ||
               norm.rfind("ah ", 0) == 0;
    }

    std::string Run(Player* bot, PlayerbotAI* ai, std::string const& command,
                    AutopilotErrand& errand, uint32_t now)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)ai;
        (void)command;
        (void)errand;
        (void)now;
        return "TortoiseBots support not compiled.";
#else
        if (!bot || !ai)
            return "Bot or AI unavailable.";

        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
            return denyReason;

        std::string const norm = Normalize(command);
        if (norm.empty() || IsDenied(norm))
            return "Command denied or empty.";

        errand.active = true;
        errand.label = norm;
        errand.startedAt = now;

        if (norm == "follow")
        {
            ai->ChangeStrategy("+follow,-stay", BotState::BOT_STATE_NON_COMBAT);
            errand.active = false;
            return "Following master.";
        }
        if (norm == "stay")
        {
            ai->ChangeStrategy("+stay,-follow", BotState::BOT_STATE_NON_COMBAT);
            errand.active = false;
            return "Holding position.";
        }
        if (norm == "loot" || norm == "repair" || norm == "sell" || norm == "mount")
        {
            bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, norm);
            errand.active = false;
            return ok ? (norm + " executed.") : (norm + " could not execute.");
        }
        if (norm == "dismount")
        {
            bool const ok = AzerothFriendBotController::Dismount(bot);
            errand.active = false;
            return ok ? "dismount executed." : "dismount could not execute.";
        }
        if (norm == "train" || norm == "trainer")
        {
            bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "trainer", "learn");
            errand.active = false;
            return ok ? "Trainer learning executed." : "Trainer learning could not execute.";
        }
        if (norm == "grind")
        {
            ai->ChangeStrategy("+grind,-stay", BotState::BOT_STATE_NON_COMBAT);
            errand.active = false;
            return "Grind strategy enabled.";
        }

        auto splitFirstWord = [](std::string const& s, std::string& head, std::string& tail)
        {
            size_t const sp = s.find(' ');
            if (sp == std::string::npos)
            {
                head = s;
                tail.clear();
            }
            else
            {
                head = s.substr(0, sp);
                tail = Trim(s.substr(sp + 1));
            }
        };

        std::string head;
        std::string rest;
        splitFirstWord(norm, head, rest);
        Player* issuer = ai->GetLiveMaster();

        if (head == "craft")
        {
            if (rest.empty())
            {
                errand.active = false;
                std::string const desc = DescribeCraftable(bot);
                return desc.empty() ? "No craftable recipes with current reagents." : desc;
            }
            uint32 count = 1;
            std::string recipe = rest;
            size_t const lastSp = rest.rfind(' ');
            if (lastSp != std::string::npos)
            {
                std::string const maybeNum = rest.substr(lastSp + 1);
                if (!maybeNum.empty() && std::all_of(maybeNum.begin(), maybeNum.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                {
                    try { count = static_cast<uint32>(std::stoul(maybeNum)); } catch (...) { count = 1; }
                    recipe = Trim(rest.substr(0, lastSp));
                }
            }
            std::string msg;
            bool const ok = AzerothFriendProfessions::StartCraft(issuer, bot, recipe, count, msg);
            errand.kind = AutopilotErrandKind::Craft;
            errand.active = ok && AzerothFriendProfessions::HasActiveCraft(bot->GetObjectGuid().GetCounter());
            return msg;
        }

        if (head == "bank")
        {
            std::string action;
            std::string item;
            splitFirstWord(rest, action, item);
            std::string msg;
            bool const ok = AzerothFriendProfessions::StartBankErrand(issuer, bot, action, item, msg);
            errand.kind = AutopilotErrandKind::Service;
            errand.active = ok && AzerothFriendProfessions::HasActiveErrand(bot->GetObjectGuid().GetCounter());
            return msg;
        }

        if (head == "guildbank")
        {
            std::string action;
            std::string afterAction;
            splitFirstWord(rest, action, afterAction);
            uint32 tab = 1;
            std::string item = afterAction;
            std::string firstTok;
            std::string remTok;
            splitFirstWord(afterAction, firstTok, remTok);
            if (!firstTok.empty() && std::all_of(firstTok.begin(), firstTok.end(), [](unsigned char c) { return std::isdigit(c) != 0; }) && !remTok.empty())
            {
                try { tab = static_cast<uint32>(std::stoul(firstTok)); } catch (...) { tab = 1; }
                item = remTok;
            }
            std::string msg;
            bool const ok = AzerothFriendProfessions::StartGuildBankErrand(issuer, bot, action, item, tab, msg);
            errand.kind = AutopilotErrandKind::Service;
            errand.active = ok && AzerothFriendProfessions::HasActiveErrand(bot->GetObjectGuid().GetCounter());
            return msg;
        }

        if (head == "mail")
        {
            std::string action;
            std::string afterAction;
            splitFirstWord(rest, action, afterAction);
            std::string itemOrMoney = afterAction;
            std::string recipient;
            if (action == "send")
            {
                size_t const lastSp = afterAction.rfind(' ');
                if (lastSp != std::string::npos)
                {
                    itemOrMoney = Trim(afterAction.substr(0, lastSp));
                    recipient = Trim(afterAction.substr(lastSp + 1));
                }
            }
            std::string msg;
            bool const ok = AzerothFriendProfessions::StartMailErrand(issuer, bot, action, itemOrMoney, recipient, msg);
            errand.kind = AutopilotErrandKind::Mailbox;
            errand.active = ok && AzerothFriendProfessions::HasActiveErrand(bot->GetObjectGuid().GetCounter());
            return msg;
        }

        if (head == "auction" || head == "ah")
        {
            std::string action;
            std::string afterAction;
            splitFirstWord(rest, action, afterAction);
            std::string itemQuery = afterAction;
            std::string priceStr;
            size_t const lastSp = afterAction.rfind(' ');
            if (lastSp != std::string::npos)
            {
                itemQuery = Trim(afterAction.substr(0, lastSp));
                priceStr = Trim(afterAction.substr(lastSp + 1));
            }
            std::string msg;
            bool const ok = AzerothFriendProfessions::StartAuctionErrand(issuer, bot, action, itemQuery, priceStr, msg);
            errand.kind = AutopilotErrandKind::Service;
            errand.active = ok && AzerothFriendProfessions::HasActiveErrand(bot->GetObjectGuid().GetCounter());
            return msg;
        }

        errand.active = false;
        return "Unsupported errand command.";
#endif
    }

    AutopilotErrandUpdate UpdateErrand(Player* bot, PlayerbotAI* ai, AutopilotErrand& errand,
                                       uint32_t now)
    {
        AutopilotErrandUpdate out;
        if (!errand.active || !bot || !ai)
        {
            out.finished = true;
            return out;
        }

#if !HAVE_TORTOISEBOTS
        (void)now;
        errand.active = false;
        out.finished = true;
        out.note = "TortoiseBots support not compiled.";
        return out;
#else
        // Caller (Autopilot_Update) already verified ownership on this world tick.
        if (errand.trip.active)
        {
            std::string note;
            AutopilotTripState const st = AzerothFriendTravel::Update(bot, ai, errand.trip, now, note);
            out.note = note;
            if (st != AutopilotTripState::Going)
            {
                errand.active = false;
                out.finished = true;
            }
            return out;
        }

        if (errand.kind == AutopilotErrandKind::Craft)
        {
            if (!AzerothFriendProfessions::HasActiveCraft(bot->GetObjectGuid().GetCounter()))
            {
                errand.active = false;
                out.finished = true;
                out.note = "Crafting errand completed.";
            }
            return out;
        }

        if ((errand.kind == AutopilotErrandKind::Service || errand.kind == AutopilotErrandKind::Mailbox) &&
            !errand.trip.active)
        {
            if (!AzerothFriendProfessions::HasActiveErrand(bot->GetObjectGuid().GetCounter()))
            {
                errand.active = false;
                out.finished = true;
                out.note = "Economy errand completed.";
                return out;
            }
        }

        if (errand.startedAt && (now - errand.startedAt) > g_errandTimeoutSeconds)
        {
            StopErrand(ai, errand);
            out.finished = true;
            out.note = "Errand timed out.";
        }
        return out;
#endif
    }

    std::string DescribeCraftable(Player* bot)
    {
        return AzerothFriendProfessions::DescribeCraftable(bot);
    }

    std::string DescribeSurroundings(Player* bot, bool /*forChat*/)
    {
        if (!bot || !bot->IsInWorld())
            return "";
        return AzerothFriendCompat::FormatMessage("map={} zone={} pos=({:.1f},{:.1f},{:.1f})",
                           bot->GetMapId(), bot->GetZoneId(),
                           bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    }

    void HuntUnderAttack(Player* /*bot*/, PlayerbotAI* /*ai*/, AutopilotErrand& /*errand*/)
    {
    }

    void StopErrand(PlayerbotAI* ai, AutopilotErrand& errand)
    {
        errand.active = false;
        if (errand.trip.active)
            AzerothFriendTravel::Stop(ai, errand.trip);
    }
}
