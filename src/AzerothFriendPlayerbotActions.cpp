#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendPlayerbot.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <sstream>

#if HAVE_TORTOISEBOTS
    #include "Maps/Map.h"
    #include "ai/playerbot/strategy/actions/MovementActions.h"
#endif

namespace AzerothFriendPlayerbotActions
{
    namespace
    {
        std::string Trim(std::string const& input)
        {
            size_t begin = input.find_first_not_of(" \t\r\n");
            if (begin == std::string::npos)
                return "";

            size_t end = input.find_last_not_of(" \t\r\n");
            return input.substr(begin, end - begin + 1);
        }

        std::string ToLower(std::string input)
        {
            std::transform(input.begin(), input.end(), input.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::istringstream words(input);
            std::string normalized, word;
            while (words >> word)
                normalized += (normalized.empty() ? "" : " ") + word;
            return normalized;
        }

        bool MatchesList(std::string const& value, std::string const& csv)
        {
            if (value.empty() || csv.empty())
                return false;

            std::string needle = ToLower(Trim(value));
            std::stringstream ss(csv);
            std::string item;
            while (std::getline(ss, item, ','))
            {
                std::string candidate = ToLower(Trim(item));
                if (!candidate.empty() && (candidate == needle || needle.rfind(candidate + " ", 0) == 0))
                    return true;
            }
            return false;
        }

        PlayerbotAI* GetVerifiedAi(Player* bot, Player* issuerOverride = nullptr)
        {
#if HAVE_TORTOISEBOTS
            if (!bot)
                return nullptr;
            PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
            if (!ai)
                return nullptr;
            Player* issuer = issuerOverride ? issuerOverride : ai->GetLiveMaster();
            std::string denyReason;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, denyReason))
                return nullptr;
            return ai;
#else
            (void)bot;
            (void)issuerOverride;
            return nullptr;
#endif
        }

#if HAVE_TORTOISEBOTS
        class AfMoveAction : public ai::MovementAction
        {
        public:
            explicit AfMoveAction(PlayerbotAI* ai) : ai::MovementAction(ai, "af move") {}

            bool MoveToRange(uint32 mapId, float x, float y, float z, float range)
            {
                if (bot && bot->GetMap() && bot->GetMapId() == mapId && !bot->IsInWater())
                {
                    float const groundZ = bot->GetMap()->GetHeight(x, y, z + 5.0f, true);
                    if (groundZ > INVALID_HEIGHT)
                        z = groundZ;
                }

                if (range > 0.5f)
                    return MoveNear(mapId, x, y, z, range);

                return MoveTo(mapId, x, y, z, false, false, false, false);
            }
        };
#endif
    }

    bool HasPlayerbotAi(Player* bot)
    {
        return GetVerifiedAi(bot) != nullptr;
    }

    bool DoAction(Player* bot, std::string const& actionName, std::string const& param, bool silent)
    {
        if (!bot || !bot->IsInWorld() || actionName.empty())
            return false;

        if (IsDeniedAction(actionName))
        {
            AF_LOG_WARN("[AzerothFriend] Refusing denied playerbot action '{}' for {}",
                        actionName, bot->GetName());
            return false;
        }

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        ai::Event event("", param, ai->GetLiveMaster());
        bool result = ai->DoSpecificAction(actionName, event, silent);
        if (!result && sAzerothFriendConfig->debug)
        {
            AF_LOG_DEBUG("[AzerothFriend] playerbot action '{}' (param '{}') returned false for {}",
                         actionName, param, bot->GetName());
        }
        return result;
#else
        (void)param;
        (void)silent;
        return false;
#endif
    }

    bool DoCommand(Player* bot, std::string const& command, Player* senderOverride)
    {
        if (!bot || !bot->IsInWorld() || command.empty())
            return false;

        if (IsDeniedCommand(command))
        {
            AF_LOG_WARN("[AzerothFriend] Refusing denied playerbot command '{}' for {}",
                        command, bot->GetName());
            return false;
        }

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot, senderOverride);
        if (!ai)
            return false;

        Player* sender = senderOverride ? senderOverride : ai->GetLiveMaster();
        if (!sender || !sender->GetSession() || sender->GetSession()->IsHeadless() ||
            !sender->GetSession()->HasNetworkTransport())
            return false;

        std::vector<std::string> parts;
        std::string const separator = sPlayerbotAIConfig.commandSeparator;
        if (!separator.empty() && command.find(separator) != std::string::npos)
        {
            size_t start = 0;
            size_t end = 0;
            while ((end = command.find(separator, start)) != std::string::npos)
            {
                parts.push_back(command.substr(start, end - start));
                start = end + separator.size();
            }
            parts.push_back(command.substr(start));
        }
        else
        {
            parts.push_back(command);
        }

        bool dispatched = false;
        for (std::string const& rawPart : parts)
        {
            std::string part = Trim(rawPart);
            if (part.empty())
                continue;

            if (IsDeniedCommand(part))
                return false;

            std::string dispatchPart = part;
            std::string const& prefix = sPlayerbotAIConfig.commandPrefix;
            if (!prefix.empty() && dispatchPart.rfind(prefix, 0) != 0)
                dispatchPart = prefix + dispatchPart;

            ai->HandleCommand(CHAT_MSG_WHISPER, dispatchPart, *sender);
            dispatched = true;
        }

        return dispatched;
#else
        (void)senderOverride;
        return false;
#endif
    }

    bool IsSupportedAction(Player* bot, std::string const& actionName)
    {
#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai || !ai->GetAiObjectContext() || actionName.empty())
            return false;

        std::set<std::string> supported;
        ai->GetAiObjectContext()->GetSupportedActions(supported);
        return supported.count(actionName) > 0;
#else
        (void)bot;
        (void)actionName;
        return false;
#endif
    }

    bool IsDeniedAction(std::string const& actionName)
    {
        if (actionName.find('\n') != std::string::npos || actionName.find('\r') != std::string::npos ||
            actionName.find('\0') != std::string::npos)
            return true;
        return MatchesList(actionName, sAzerothFriendConfig->deniedActions);
    }

    bool IsDeniedCommand(std::string const& command)
    {
        if (command.find('\n') != std::string::npos || command.find('\r') != std::string::npos ||
            command.find('\0') != std::string::npos)
            return true;
        std::string probe = ToLower(Trim(command));
        if (probe.empty())
            return false;

#if HAVE_TORTOISEBOTS
        std::string const separator = sPlayerbotAIConfig.commandSeparator;
        if (!separator.empty() && probe.find(separator) != std::string::npos)
        {
            size_t start = 0, end;
            while ((end = probe.find(separator, start)) != std::string::npos)
            {
                if (IsDeniedCommand(probe.substr(start, end - start)))
                    return true;
                start = end + separator.size();
            }
            return IsDeniedCommand(probe.substr(start));
        }
        std::string const prefixLower = ToLower(sPlayerbotAIConfig.commandPrefix);
        if (!prefixLower.empty() && probe.rfind(prefixLower, 0) == 0)
            probe = Trim(probe.substr(prefixLower.size()));
#endif
        if (probe.rfind("bot\t", 0) == 0)
            probe = Trim(probe.substr(4));

        static char const* const kChatPrefixes[] = { "#w ", "#p ", "#r ", "#a ", "#g " };
        for (char const* chatPrefix : kChatPrefixes)
        {
            if (probe.rfind(chatPrefix, 0) == 0)
            {
                probe = Trim(probe.substr(3));
                break;
            }
        }
        if (probe.empty())
            return false;

        if (probe.rfind("do ", 0) == 0)
            return IsDeniedAction(probe.substr(3)) || IsDeniedCommand(probe.substr(3));
        if (probe.rfind("d ", 0) == 0)
            return IsDeniedAction(probe.substr(2)) || IsDeniedCommand(probe.substr(2));

        if (MatchesList(probe, sAzerothFriendConfig->deniedCommands))
            return true;

        size_t space = probe.find(' ');
        if (space != std::string::npos && MatchesList(probe.substr(0, space), sAzerothFriendConfig->deniedCommands))
            return true;

        return false;
    }

    std::vector<std::string> SupportedActions(Player* bot)
    {
        std::vector<std::string> result;
#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai || !ai->GetAiObjectContext())
            return result;

        std::set<std::string> supported;
        ai->GetAiObjectContext()->GetSupportedActions(supported);
        result.assign(supported.begin(), supported.end());
#else
        (void)bot;
#endif
        return result;
    }

    std::vector<std::string> SupportedStrategies(Player* bot)
    {
        std::vector<std::string> result;
#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai || !ai->GetAiObjectContext())
            return result;

        std::set<std::string> supported;
        ai->GetAiObjectContext()->GetSupportedStrategies(supported);
        result.assign(supported.begin(), supported.end());
#else
        (void)bot;
#endif
        return result;
    }

    bool MoveToCoords(Player* bot, float x, float y, float z, float range)
    {
        if (!bot || !bot->IsInWorld())
            return false;

        if (std::isnan(x) || std::isnan(y) || std::isnan(z) ||
            std::isinf(x) || std::isinf(y) || std::isinf(z))
        {
            return false;
        }

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (ai)
        {
            AfMoveAction mover(ai);
            if (mover.MoveToRange(bot->GetMapId(), x, y, z, range))
                return true;
        }
#else
        (void)range;
#endif
        return false;
    }

    bool FollowMaster(Player* bot)
    {
        if (!bot)
            return false;

#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = GetVerifiedAi(bot))
        {
            ai->SetMovementStrategy("follow");
            DoAction(bot, "follow");
            return true;
        }
#endif
        return false;
    }

    bool StopMovement(Player* bot)
    {
        if (!bot)
            return false;

#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = GetVerifiedAi(bot))
        {
            ai->SetMovementStrategy("stay");
            DoAction(bot, "stay");
            return true;
        }
#endif
        return false;
    }

    bool ChangeStrategies(Player* bot, std::string const& spec, bool combat)
    {
        if (!bot || spec.empty())
            return false;

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        ai->ChangeStrategy(spec, combat ? BotState::BOT_STATE_COMBAT : BotState::BOT_STATE_NON_COMBAT);
        return true;
#else
        (void)combat;
        return false;
#endif
    }

    std::string Describe(Player* bot)
    {
        std::ostringstream ss;
#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
        {
            ss << "no owned playerbot AI";
            return ss.str();
        }

        ss << "supported_actions=" << SupportedActions(bot).size()
           << " supported_strategies=" << SupportedStrategies(bot).size()
           << " command_separator='" << sPlayerbotAIConfig.commandSeparator << "'";
#else
        (void)bot;
        ss << "TortoiseBots not compiled in";
#endif
        return ss.str();
    }
}
