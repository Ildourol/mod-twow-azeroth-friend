#ifndef MOD_AZEROTH_FRIEND_PROFESSIONS_H
#define MOD_AZEROTH_FRIEND_PROFESSIONS_H

#include "Common.h"
#include <cstdint>
#include <string>

class Player;

namespace AzerothFriendProfessions
{
    constexpr uint32 kDefaultFishingDurationSeconds = 120;
    constexpr uint32 kMinFishingDurationSeconds = 15;
    constexpr uint32 kMaxFishingDurationSeconds = 300;
    constexpr uint32 kMaxFishingCasts = 20;
    constexpr uint32 kErrandTravelTimeoutSeconds = 90;
    constexpr uint64 kJunkPreviewTtlMs = 60000;

    // Owner-authorized bounded fishing lifecycle (world thread).
    bool StartFishing(Player* issuer, Player* bot, uint32 durationSeconds, std::string& outMessage);
    bool FishingStatus(Player* issuer, Player* bot, std::string& outMessage);
    bool CancelFishing(Player* issuer, Player* bot, std::string& outMessage);

    // Owner-authorized repair errand with reachability, interaction, budget check, and observed outcome.
    bool StartRepairErrand(Player* issuer, Player* bot, uint32 budgetCopper, bool hasBudget, std::string& outMessage);

    // Owner-authorized junk-sale preview and explicit execution with fresh item revalidation.
    bool PreviewSellJunk(Player* issuer, Player* bot, std::string& outMessage);
    bool StartSellJunk(Player* issuer, Player* bot, std::string const& token, std::string& outMessage);

    // Module-work inspection and scoped owner cancellation.
    bool HasActiveFishing(uint32 botGuid);
    bool HasActiveErrand(uint32 botGuid);
    bool CancelErrands(Player* issuer, Player* bot, std::string& outMessage);

    // World-thread tick and cleanup hooks.
    void Update(uint32 diffMs);
    void ClearBot(uint32 botGuid);
    void ClearAll();
}

#endif // MOD_AZEROTH_FRIEND_PROFESSIONS_H
