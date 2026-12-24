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
bool GetActiveStrategiesSummary(Player* bot, std::string& outCombat, std::string& outNonCombat, std::string& outReact); // World thread.
bool HasNativeDungeonRun(Player* bot); // World thread, including a paused native run.
bool VerifyOwnedBot(Player* issuer, Player* bot, std::string& denyReason);
std::vector<OwnedBotSummary> ListOwnedBots(Player* issuer);
Player* FindOwnedBotByName(Player* issuer, std::string const& name, std::string& denyReason);
bool ExecuteBotAction(Player* issuer, Player* bot, std::string const& action, std::string const& arg, std::string& resultMessage);

} // namespace AzerothFriendBotAdapter
