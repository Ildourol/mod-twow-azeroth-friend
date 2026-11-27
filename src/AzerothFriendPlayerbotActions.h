#ifndef MOD_AZEROTH_FRIEND_PLAYERBOT_ACTIONS_H
#define MOD_AZEROTH_FRIEND_PLAYERBOT_ACTIONS_H

#include "Common.h"
#include "Objects/Player.h"
#include <string>
#include <vector>

namespace AzerothFriendPlayerbotActions
{
    bool HasPlayerbotAi(Player* bot);
    inline bool IsPlayerbot(Player* bot) { return HasPlayerbotAi(bot); }

    bool DoAction(Player* bot, std::string const& actionName, std::string const& param = "", bool silent = true);
    bool DoCommand(Player* bot, std::string const& command, Player* senderOverride = nullptr);

    bool IsSupportedAction(Player* bot, std::string const& actionName);
    bool IsDeniedAction(std::string const& actionName);
    bool IsDeniedCommand(std::string const& command);

    std::vector<std::string> SupportedActions(Player* bot);
    std::vector<std::string> SupportedStrategies(Player* bot);

    bool MoveToCoords(Player* bot, float x, float y, float z, float range);

    bool FollowMaster(Player* bot);
    bool StopMovement(Player* bot);

    bool ChangeStrategies(Player* bot, std::string const& spec, bool combat);

    std::string Describe(Player* bot);
}

#endif // MOD_AZEROTH_FRIEND_PLAYERBOT_ACTIONS_H
