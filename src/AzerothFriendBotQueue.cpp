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
        Player* bot = sObjectAccessor.FindPlayer(item.botGuid);
        if (!issuer || !bot)
            continue;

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
