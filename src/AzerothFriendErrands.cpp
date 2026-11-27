#include "AzerothFriendErrands.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendPlayerbotActions.h"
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
            "Errands: follow, stay, grind, loot, repair, sell, mount, dismount.";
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
        return norm == "follow" || norm == "stay" || norm == "grind" ||
               norm == "loot" || norm == "repair" || norm == "sell" ||
               norm == "mount" || norm == "dismount";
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
        if (norm == "loot" || norm == "repair" || norm == "sell" || norm == "mount" || norm == "dismount")
        {
            bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, norm);
            errand.active = false;
            return ok ? (norm + " executed.") : (norm + " could not execute.");
        }
        if (norm == "grind")
        {
            ai->ChangeStrategy("+grind,-stay", BotState::BOT_STATE_NON_COMBAT);
            errand.active = false;
            return "Grind strategy enabled.";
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
        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
        {
            StopErrand(ai, errand);
            out.finished = true;
            out.note = denyReason;
            return out;
        }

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

        if (errand.startedAt && (now - errand.startedAt) > g_errandTimeoutSeconds)
        {
            StopErrand(ai, errand);
            out.finished = true;
            out.note = "Errand timed out.";
        }
        return out;
#endif
    }

    std::string DescribeCraftable(Player* /*bot*/)
    {
        return "";
    }

    std::string DescribeSurroundings(Player* bot, bool /*forChat*/)
    {
        if (!bot || !bot->IsInWorld())
            return "";
        return fmt::format("map={} zone={} pos=({:.1f},{:.1f},{:.1f})",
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
