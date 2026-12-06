#ifndef MOD_AZEROTH_FRIEND_HUNT_H
#define MOD_AZEROTH_FRIEND_HUNT_H

#include "Common.h"
#include <cstdint>
#include <string>

class Player;

namespace AzerothFriendHunt
{
    constexpr uint32 kDefaultHuntDurationSeconds = 180;
    constexpr uint32 kMinHuntDurationSeconds = 15;
    constexpr uint32 kMaxHuntDurationSeconds = 600;
    constexpr uint32 kDefaultHuntMaxKills = 10;
    constexpr uint32 kMinHuntMaxKills = 1;
    constexpr uint32 kMaxHuntMaxKills = 50;
    constexpr float kMinHuntRadiusYards = 10.0f;
    constexpr float kMaxHuntRadiusYards = 100.0f;
    constexpr float kMinHuntLeashYards = 20.0f;
    constexpr float kMaxHuntLeashYards = 150.0f;

    // Owner-authorized bounded explicit grind/hunt lifecycle (world thread).
    bool StartHunt(Player* issuer, Player* bot,
                   uint32 durationSeconds, bool hasDuration,
                   float radiusYards, bool hasRadius,
                   uint32 maxKills, bool hasMaxKills,
                   std::string& outMessage,
                   std::string const& targetName = "");
    bool HuntStatus(Player* issuer, Player* bot, std::string& outMessage);
    bool CancelHunt(Player* issuer, Player* bot, std::string& outMessage);

    // Cleanly abort an active hunt when superseded by stop/stay/follow/mode/plan orders.
    bool CancelHuntForOrder(Player* bot, std::string const& reason, bool restoreFollow);

    // Active-state query and world-thread tick/cleanup hooks.
    bool HasActiveHunt(uint32 botGuid);
    void Update(uint32 diffMs);
    void ClearBot(uint32 botGuid);
    void ClearAll();
}

#endif // MOD_AZEROTH_FRIEND_HUNT_H
