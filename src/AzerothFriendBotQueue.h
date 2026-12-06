#pragma once

#include "ObjectGuid.h"
#include <cstddef>
#include <string>

class Player;

namespace AzerothFriendBotQueue
{
    struct QueuedBotCommand
    {
        ObjectGuid botGuid;
        ObjectGuid issuerGuid;
        std::string action;
        std::string arg;
    };

    bool Enqueue(ObjectGuid botGuid, ObjectGuid issuerGuid, std::string const& action, std::string const& arg, std::size_t maxPerPlayer, std::string& errorOut);
    std::size_t CountPendingForBot(ObjectGuid botGuid, ObjectGuid issuerGuid);
    std::size_t CancelForBot(ObjectGuid botGuid, ObjectGuid issuerGuid);
    void DrainOnWorldUpdate();
    void PurgeForGuid(ObjectGuid guid);
    void ClearAll();
}
