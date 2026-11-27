#pragma once

#include "ObjectGuid.h"
#include <string>
#include <vector>

class Player;

namespace AzerothFriendBotAdapter
{

struct OwnedBotSummary
{
    ObjectGuid guid;
    std::string name;
    bool alive = false;
    bool inCombat = false;
};

bool IsBotSupportCompiled();
bool VerifyOwnedBot(Player* issuer, Player* bot, std::string& denyReason);
std::vector<OwnedBotSummary> ListOwnedBots(Player* issuer);
Player* FindOwnedBotByName(Player* issuer, std::string const& name, std::string& denyReason);
bool ExecuteBotAction(Player* issuer, Player* bot, std::string const& action, std::string const& arg, std::string& resultMessage);

} // namespace AzerothFriendBotAdapter
