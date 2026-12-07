#include "AzerothFriendBotQueue.h"
#include "AzerothFriendBotAdapter.h"
#include "Chat/Chat.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "WorldSession.h"
#include <algorithm>
#include <deque>
#include <mutex>

namespace AzerothFriendBotQueue
{
namespace
{
    constexpr std::size_t kMaxGlobalQueueSize = 1024;
    std::mutex gQueueMutex;
    std::deque<QueuedBotCommand> gQueue;
}

bool Enqueue(ObjectGuid botGuid, ObjectGuid issuerGuid, std::string const& action, std::string const& arg, std::size_t maxPerPlayer, std::string& errorOut)
{
    if (!botGuid || !issuerGuid)
    {
        errorOut = "Invalid bot or issuer identity.";
        return false;
    }

    std::lock_guard<std::mutex> lock(gQueueMutex);
    if (gQueue.size() >= kMaxGlobalQueueSize)
    {
        errorOut = "Azeroth Friend global bot command queue is full.";
        return false;
    }

    std::size_t count = 0;
    for (QueuedBotCommand const& item : gQueue)
    {
        if (item.issuerGuid == issuerGuid)
            ++count;
    }

    if (count >= maxPerPlayer)
    {
        errorOut = "Azeroth Friend bot command queue limit reached for this player.";
        return false;
    }

    gQueue.push_back({ botGuid, issuerGuid, action, arg });
    return true;
}

std::size_t CountPendingForBot(ObjectGuid botGuid, ObjectGuid issuerGuid)
{
    if (!botGuid || !issuerGuid)
        return 0;

    std::lock_guard<std::mutex> lock(gQueueMutex);
    std::size_t count = 0;
    for (QueuedBotCommand const& item : gQueue)
    {
        if (item.botGuid == botGuid && item.issuerGuid == issuerGuid)
            ++count;
    }
    return count;
}

std::size_t CancelForBot(ObjectGuid botGuid, ObjectGuid issuerGuid)
{
    if (!botGuid || !issuerGuid)
        return 0;

    std::lock_guard<std::mutex> lock(gQueueMutex);
    std::size_t const before = gQueue.size();
    gQueue.erase(
        std::remove_if(gQueue.begin(), gQueue.end(),
            [&botGuid, &issuerGuid](QueuedBotCommand const& item)
            {
                return item.botGuid == botGuid && item.issuerGuid == issuerGuid;
            }),
        gQueue.end());
    return before - gQueue.size();
}

void DrainOnWorldUpdate()
{
    std::deque<QueuedBotCommand> local;
    {
        std::lock_guard<std::mutex> lock(gQueueMutex);
        if (gQueue.empty())
            return;
        local.swap(gQueue);
    }

    for (QueuedBotCommand const& item : local)
    {
        Player* issuer = sObjectAccessor.FindPlayer(item.issuerGuid);
        if (!issuer)
            continue;

        Player* bot = sObjectAccessor.FindPlayer(item.botGuid);
        if (!bot)
        {
            if (WorldSession* session = issuer->GetSession())
            {
                if (!session->IsHeadless() && session->HasNetworkTransport())
                    ChatHandler(session).PSendSysMessage("Azeroth Friend [Denied]: Target bot is no longer online for action '%s'.", item.action.c_str());
            }
            continue;
        }

        std::string resultMessage;
        bool const ok = AzerothFriendBotAdapter::ExecuteBotAction(issuer, bot, item.action, item.arg, resultMessage);
        if (WorldSession* session = issuer->GetSession())
        {
            if (!session->IsHeadless() && session->HasNetworkTransport() && !resultMessage.empty())
                ChatHandler(session).PSendSysMessage("Azeroth Friend [%s]: %s", ok ? "OK" : "Denied", resultMessage.c_str());
        }
    }
}

void PurgeForGuid(ObjectGuid guid)
{
    if (!guid)
        return;

    std::lock_guard<std::mutex> lock(gQueueMutex);
    gQueue.erase(
        std::remove_if(gQueue.begin(), gQueue.end(),
            [&guid](QueuedBotCommand const& item)
            {
                return item.botGuid == guid || item.issuerGuid == guid;
            }),
        gQueue.end());
}

void ClearAll()
{
    std::lock_guard<std::mutex> lock(gQueueMutex);
    gQueue.clear();
}

} // namespace AzerothFriendBotQueue
