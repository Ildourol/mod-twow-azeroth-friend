#ifndef MOD_AZEROTH_FRIEND_PLAN_STEPS_H
#define MOD_AZEROTH_FRIEND_PLAN_STEPS_H

#include <cstdint>
#include <string>

class Player;
struct BotActiveAction;

enum class AFQueuedStepResult : uint8_t
{
    Pending = 0,
    Succeeded = 1,
    Failed = 2
};

bool StartAzerothFriendPlanStep(Player* bot, BotActiveAction& step, std::string& outMessage);
AFQueuedStepResult ObserveAzerothFriendPlanStep(Player* bot, BotActiveAction const& step, std::string& outMessage);
void CancelAzerothFriendPlanStep(Player* bot, BotActiveAction const& step);

#endif // MOD_AZEROTH_FRIEND_PLAN_STEPS_H
