#pragma once

#include "ScriptObjects.h"
#include <string>
#include <vector>

class ChatCommand;
class Player;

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
