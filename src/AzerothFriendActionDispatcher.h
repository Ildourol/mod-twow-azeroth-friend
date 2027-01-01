#ifndef MOD_AZEROTH_FRIEND_ACTION_DISPATCHER_H
#define MOD_AZEROTH_FRIEND_ACTION_DISPATCHER_H

#include "Common.h"
#include "Objects/Player.h"
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class QueryResult;
class SqlQueryHolder;

enum class AFStepKind : uint8
{
    Immediate = 0,
    Move = 1,
    Approach = 2,
    TargetDead = 3,
    Wait = 4,
    AttackEngagement = 5,
    CompanionHealthRecovery,
    CompanionManaRecovery,
    CompanionPartyJoin
};

struct BotActiveAction
{
    uint64 actionId = 0;
    std::string planId;
    uint8 stepIndex = 0;
    uint8 totalSteps = 1;
    std::string actionType;
    std::string paramsJson;
    AFStepKind kind = AFStepKind::Immediate;
    std::string followUpAction;
    std::string followUpParam;
    uint32 targetGuid = 0;
    ObjectGuid engagementTarget;
    std::string targetName;
    float targetX = 0.0f;
    float targetY = 0.0f;
    float targetZ = 0.0f;
    float targetRange = 2.0f;
    time_t startTime = 0;
    time_t deadline = 0;
    time_t lastProgressCheck = 0;
    float lastCheckX = 0.0f;
    float lastCheckY = 0.0f;
    uint8 attempts = 0;
    bool handedOff = false;
    bool verified = false;
    std::string authority = "owner_command";
    std::string claimToken;
    uint32 controlRevision = 0;
    uint32 originSourceGuid = 0;
    uint64 generation = 0;
    uint32 mapId = 0;
    uint32 instanceId = 0;
    uint32 recoveryStart = 0;
    uint32 recoveryMaximum = 0;
    std::string companionParams;
    time_t expiresAt = 0;
    bool leased = false;
    std::string outcomeCode;
};

struct BotClaimedStep
{
    uint64 actionId = 0;
    uint32 botGuid = 0;
    std::string planId;
    uint8 stepIndex = 0;
    uint8 totalSteps = 1;
    std::string actionType;
    std::string paramsJson;
    std::string thought;
    uint32 controlRevision = 0;
    std::string authority = "owner_command";
    uint64 originEventId = 0;
    uint32 originSourceGuid = 0;
};

struct AFActionLifecycleEvent
{
    uint64 seq = 0;
    time_t timestamp = 0;
    uint32 botGuid = 0;
    uint64 actionId = 0;
    std::string planId;
    uint8 stepIndex = 0;
    uint8 totalSteps = 1;
    std::string actionType;
    std::string authority;
    uint32 controlRevision = 0;
    std::string kind;
    std::string outcomeCode;
    std::string detail;
};

struct AFActionEventPage
{
    uint32 botGuid = 0;
    uint64 nextSeq = 0;
    uint64 oldestSeq = 1;
    uint64 lastSeq = 0;
    bool dropped = false;
    bool more = false;
    std::vector<AFActionLifecycleEvent> events;
};

class AzerothFriendActionDispatcher
{
public:
    static AzerothFriendActionDispatcher* instance();
    static bool IsActionQueueEligible();

    void Initialize();
    void Shutdown();

    void Update(uint32 diff);
    void InterruptBotPlan(uint32 botGuid, std::string const& reason, bool emitEvent = true);
    bool HasActiveOrPendingPlan(uint32 botGuid) const;
    bool HasActivePlanStep(uint32 botGuid) const;
    bool CancelOwnerPlan(Player* issuer, Player* bot, std::string const& reason, std::string& outDetail);

    bool ExecuteManualAction(Player* bot, std::string const& actionType, std::string const& paramsJson,
                             std::string& outMessage, std::string const& nativePlanId = {});

    std::string ExportCatalog(Player* bot);

    bool IsCorpseUnreachable(uint32 corpseGuid) const;
    void MarkCorpseUnreachable(uint32 corpseGuid, uint32 cooldownSeconds = 60);

    AFActionEventPage GetBotEvents(uint32 botGuid, uint64 sinceSeq = 0, uint32 limit = 64) const;
    std::string GetBotEventsJson(uint32 botGuid, uint64 sinceSeq = 0, uint32 limit = 64) const;
    void RecordLifecycleEvent(uint32 botGuid, uint64 actionId, std::string const& planId,
                              uint8 stepIndex, uint8 totalSteps, std::string const& actionType,
                              std::string const& authority, uint32 controlRevision,
                              std::string const& kind, std::string const& outcomeCode,
                              std::string const& detail);

private:
    struct BotEventRing
    {
        uint64 nextSeq = 1;
        std::deque<AFActionLifecycleEvent> events;
    };

    struct PendingActionClaim
    {
        uint64 generation = 0;
        std::string claimToken;
        bool cancelled = false;
        std::string cancelReason;
    };

    void PollActionQueue(uint32 diff);
    void TickActiveActions();
    void InterruptAllActiveActions(std::string const& reason);
    static void OnActionClaimed(std::unique_ptr<QueryResult> result, SqlQueryHolder* rawHolder, uint32 botGuid);
    void HandleActionClaimed(SqlQueryHolder* rawHolder, uint32 botGuid);

    uint32 _updateTimer = 0;
    uint32 _pollTimer = 0;
    uint32 _lastPolledBotGuid = 0;
    bool _initialized = false;
    uint64 _generation = 0;
    uint64 _bootNonce = 0;
    uint64 _claimSeq = 0;
    std::unordered_map<uint32, PendingActionClaim> _pendingClaims;
    std::unordered_map<uint32, BotActiveAction> _activeActions;
    std::unordered_map<uint32, time_t> _unreachableCorpses;
    mutable std::mutex _eventsMutex;
    std::unordered_map<uint32, BotEventRing> _botEvents;
};

#define sAFDispatcher AzerothFriendActionDispatcher::instance()

#endif // MOD_AZEROTH_FRIEND_ACTION_DISPATCHER_H
