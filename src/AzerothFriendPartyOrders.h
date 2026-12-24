#ifndef MOD_AZEROTH_FRIEND_PARTY_ORDERS_H
#define MOD_AZEROTH_FRIEND_PARTY_ORDERS_H

#include "Common.h"
#include "ObjectGuid.h"
#include <cstddef>
#include <string>
#include <vector>

class Player;

namespace AzerothFriendPartyOrders
{
    constexpr std::size_t kMaxPartyReportBots = 40;
    constexpr std::size_t kMaxRoleOrderTargets = 10;
    constexpr float kPartyReadinessMaxRangeYards = 100.0f;
    constexpr float kPartyReadinessMinHealthPct = 50.0f;
    constexpr float kPartyReadinessMinManaPct = 35.0f;

    enum class TargetSelector : uint8
    {
        All = 0,
        Tank = 1,
        Heal = 2,
        Dps = 3,
        Melee = 4,
        Ranged = 5
    };

    enum class CancelScope : uint8
    {
        All = 0,
        Queue = 1,
        Plan = 2,
        Fishing = 3,
        Errands = 4,
        Hunt = 5
    };

    struct BotReadinessEntry
    {
        ObjectGuid guid;
        std::string name;
        std::string roleSummary;
        uint8 healthPct = 0;
        uint8 manaPct = 100;
        bool usesMana = false;
        bool ready = false;
        std::vector<std::string> blockReasons;
        std::vector<std::string> activeWork;
        std::string suppliesSummary;
    };

    struct PartyReadinessReport
    {
        bool compiled = false;
        bool enabled = false;
        bool authorized = false;
        std::string denyReason;
        std::size_t readyCount = 0;
        std::size_t blockedCount = 0;
        std::vector<BotReadinessEntry> entries;
    };

    struct RoleOrderBotOutcome
    {
        ObjectGuid guid;
        std::string name;
        std::string roleSummary;
        bool queued = false;
        std::string status; // "queued", "denied", "skipped_bound"
        std::string detail;
    };

    struct RoleOrderResult
    {
        bool accepted = false;
        std::string denyReason;
        std::size_t matchedCount = 0;
        std::size_t queuedCount = 0;
        std::size_t failedCount = 0;
        std::vector<RoleOrderBotOutcome> outcomes;
    };

    struct CancelBotOutcome
    {
        ObjectGuid guid;
        std::string name;
        bool cancelledAnything = false;
        std::size_t queueCancelled = 0;
        bool planCancelled = false;
        bool fishingCancelled = false;
        bool errandsCancelled = false;
        bool huntCancelled = false;
        bool denied = false;
        std::string detail;
    };

    struct CancelOrderResult
    {
        bool accepted = false;
        std::string denyReason;
        std::size_t botsAffected = 0;
        std::vector<CancelBotOutcome> outcomes;
    };

    bool ParseTargetSelector(std::string const& raw, TargetSelector& outSelector);
    char const* TargetSelectorName(TargetSelector selector);
    bool ParseCancelScope(std::string const& raw, CancelScope& outScope);
    char const* CancelScopeName(CancelScope scope);

    bool IsFanoutAllowedAction(std::string const& canonicalAction, std::string& denyReason);

    PartyReadinessReport EvaluatePartyReadiness(Player* issuer, TargetSelector selector = TargetSelector::All,
                                               bool includeSupplies = false);
    RoleOrderResult DispatchRoleOrder(Player* issuer, TargetSelector selector,
                                      std::string const& canonicalAction,
                                      std::string const& queueArg,
                                      std::size_t maxPerPlayer);
    CancelOrderResult CancelOwnerOrders(Player* issuer, std::string const& targetSpec, CancelScope scope);
}

#endif // MOD_AZEROTH_FRIEND_PARTY_ORDERS_H
