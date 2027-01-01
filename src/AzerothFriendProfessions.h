#ifndef MOD_AZEROTH_FRIEND_PROFESSIONS_H
#define MOD_AZEROTH_FRIEND_PROFESSIONS_H

#include "Common.h"
#include <cstdint>
#include <string>
#include <vector>

class Player;

namespace AzerothFriendProfessions
{
    constexpr uint32 kDefaultFishingDurationSeconds = 120;
    constexpr uint32 kMinFishingDurationSeconds = 15;
    constexpr uint32 kMaxFishingDurationSeconds = 300;
    constexpr uint32 kMaxFishingCasts = 20;
    constexpr uint32 kMaxCraftCount = 50;
    constexpr uint32 kErrandTravelTimeoutSeconds = 90;
    constexpr uint64 kJunkPreviewTtlMs = 60000;

    struct CraftableRecipe
    {
        uint32 spellId = 0;
        std::string spellName;
        uint32 outputItemId = 0;
        std::string outputItemName;
        uint32 maxCraftable = 0;
        uint32 requiresSpellFocus = 0;
        bool missingTools = false;
    };

    struct ActiveCraftSummary
    {
        bool active = false;
        uint32 spellId = 0;
        std::string spellName;
        uint32 outputItemId = 0;
        uint32 requestedCount = 0;
        uint32 completedCount = 0;
        bool waitingFocus = false;
    };

    // Owner-authorized bounded fishing lifecycle (world thread).
    bool StartFishing(Player* issuer, Player* bot, uint32 durationSeconds, std::string& outMessage);
    bool FishingStatus(Player* issuer, Player* bot, std::string& outMessage);
    bool CancelFishing(Player* issuer, Player* bot, std::string& outMessage);

    // Owner-authorized bounded gathering & corpse-processing lifecycle (world thread).
    bool StartGather(Player* issuer, Player* bot, std::string const& kind,
                     uint32 durationSeconds, float radius, std::string& outMessage);
    bool GatherStatus(Player* issuer, Player* bot, std::string& outMessage);
    bool CancelGather(Player* issuer, Player* bot, std::string& outMessage);
    bool LootSweep(Player* issuer, Player* bot, float radius, std::string& outMessage);

    // Owner-authorized crafting lifecycle (world thread).
    std::vector<CraftableRecipe> ScanCraftableRecipes(Player* bot, uint32 maxResults = 40);
    ActiveCraftSummary GetActiveCraftSummary(uint32 botGuid);
    std::string DescribeCraftable(Player* bot);
    bool StartCraft(Player* issuer, Player* bot, std::string const& recipeOrItem,
                    uint32 count, std::string& outMessage);
    bool CraftStatus(Player* issuer, Player* bot, std::string& outMessage);
    bool CancelCraft(Player* issuer, Player* bot, std::string& outMessage);
    bool HasActiveCraft(uint32 botGuid);

    // Owner-authorized repair errand with reachability, interaction, budget check, and observed outcome.
    bool StartRepairErrand(Player* issuer, Player* bot, uint32 budgetCopper, bool hasBudget, std::string& outMessage);

    // Owner-authorized bank, guild bank, mail, and auction errands.
    bool StartBankErrand(Player* issuer, Player* bot, std::string const& action,
                         std::string const& itemQuery, std::string& outMessage);
    bool StartGuildBankErrand(Player* issuer, Player* bot, std::string const& action,
                              std::string const& itemQuery, uint32 tab, std::string& outMessage);
    bool StartMailErrand(Player* issuer, Player* bot, std::string const& action,
                         std::string const& itemOrMoney, std::string const& recipient,
                         std::string& outMessage);
    bool StartAuctionErrand(Player* issuer, Player* bot, std::string const& action,
                            std::string const& itemQuery, std::string const& priceStr,
                            std::string& outMessage);

    // Owner-authorized junk-sale preview and explicit execution with fresh item revalidation.
    uint64 FindCompanionJunkToSell(Player* bot);
    bool PreviewSellJunk(Player* issuer, Player* bot, std::string& outMessage);
    bool StartSellJunk(Player* issuer, Player* bot, std::string const& token, std::string& outMessage);

    // Module-work inspection and scoped owner cancellation.
    bool HasActiveFishing(uint32 botGuid);
    bool HasActiveGather(uint32 botGuid);
    bool HasActiveErrand(uint32 botGuid);
    bool CancelErrands(Player* issuer, Player* bot, std::string& outMessage);

    // World-thread tick and cleanup hooks.
    void Update(uint32 diffMs);
    void ClearBot(uint32 botGuid);
    void ClearAll();
}

#endif // MOD_AZEROTH_FRIEND_PROFESSIONS_H
