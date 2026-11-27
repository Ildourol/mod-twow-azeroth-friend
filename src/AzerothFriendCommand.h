#pragma once

#include "ScriptObjects.h"
#include <vector>

class ChatCommand;

namespace AzerothFriend
{
    void RegisterAzerothFriendCommand();
}

class AzerothFriendCommandScript final : public CommandScript
{
public:
    AzerothFriendCommandScript();
    std::vector<ChatCommand> GetCommands() const override;
};
