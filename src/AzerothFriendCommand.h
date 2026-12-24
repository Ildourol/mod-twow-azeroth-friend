#pragma once

#include "ScriptObjects.h"
#include <string>
#include <vector>

class ChatCommand;
class ObjectGuid;
class Player;

namespace AzerothFriend
{
    void RegisterAzerothFriendCommand();
    void DrainFieldCommands();
    void ClearFieldCommands();
    void PurgeFieldCommands(ObjectGuid const& owner);
    bool EnsureNativeCompanion(Player* owner, Player* bot);
}

class AzerothFriendCommandScript final : public CommandScript
{
public:
    AzerothFriendCommandScript();
    std::vector<ChatCommand> GetCommands() const override;
};
