#ifndef MOD_AZEROTH_FRIEND_NATIVE_PROVIDER_H
#define MOD_AZEROTH_FRIEND_NATIVE_PROVIDER_H

#include "Common.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#if AZEROTH_FRIEND_HAS_COMPANION_BRAIN
#include "brain/DriveEngine.h"
#endif

class Player;

namespace AzerothFriend
{
    struct NativeProviderConfigSnapshot
    {
        bool enabled = false;
        std::string providerUrl;
        std::string model;
        std::string apiKey;
        std::string caCertFile;
        bool allowInsecureLocalHttp = true;
        std::string allowedHttpHosts;
        uint32 connectTimeoutSeconds = 10;
        uint32 requestTimeoutSeconds = 20;
        uint32 maxResponseBytes = 65536;
        uint32 planIntervalSeconds = 20;
        uint32 maxPlanSteps = 4;
        std::string thinkingBracket = "medium";
        uint32 maxTokens = 650;
        std::string reasoningEffort = "medium";
    };

    struct NativeStepCorrelation
    {
        uint64 seq = 0;
        uint64 actionId = 0;
        std::string planId;
        uint8 stepIndex = 0;
        uint8 totalSteps = 1;
        std::string actionType;
        std::string stage;
        std::string outcomeCode;
        std::string detail;
        bool verifiedStepOutcome = false;
        bool objectiveCompleted = false;
    };

    struct NativeHostileNpc
    {
        uint32 guid = 0;
        uint32 guidEntry = 0;
        std::string name;
        uint32 level = 0;
        int32 levelDiff = 0;
        float dist = 0.0f;
        bool inCombat = false;
        bool elite = false;
        bool isMasterTarget = false;
        bool viable = true;
        bool questTarget = false;
        uint32 questId = 0;
    };

    struct NativeCompanionHostile
    {
        uint32 guid = 0;
        uint32 entry = 0;
        uint32 spellId = 0;
        uint64 castDeadlineMs = 0;
    };

    struct NativeNearbyObject
    {
        uint32 guid = 0;
        uint32 entry = 0;
        std::string name;
        std::string kind;
        uint32 skillId = 0;
        uint32 reqSkill = 0;
        uint32 botSkill = 0;
        bool canGather = false;
        uint32 spellFocusId = 0;
        std::string spellFocusName;
        float dist = 0.0f;
    };

    struct NativeChatMessage
    {
        std::string channel;
        std::string speaker;
        std::string text;
        bool isCommand = false;
        time_t timestamp = 0;
    };

    struct NativeFriendlyNpc
    {
        uint32 guid = 0;
        std::string name;
        std::string role;
        float dist = 0.0f;
    };

    struct NativeBotSnapshot
    {
        uint32 botGuid = 0;
        std::string botName;
        uint32 masterGuid = 0;
        uint32 controlRevision = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint32 zoneId = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        uint8 healthPct = 100;
        uint8 powerPct = 100;
        bool inCombat = false;
        bool isAlive = true;
        bool autonomyEnabled = false;
        bool hasPendingOwnerCommand = false;
        uint64 ownerCommandSeq = 0;
        uint64 generation = 0;
        float masterDist = 0.0f;
        bool masterInCombat = false;
        bool masterHasHostileTarget = false;
        uint32 masterTargetGuid = 0;
        std::string actionMode = "travel";
        std::string effectiveMode = "travel";
        std::string modeReason = "explicit";
        std::string personality;
        std::string memorySummary;
        std::string standingDirective;
        std::string standingDirectiveKind;
        std::string scenario = "idle";
        std::vector<std::string> recentThoughts;
        std::vector<std::string> recentOutcomes;
        std::vector<std::string> pastCommands;
        std::vector<NativeStepCorrelation> correlatedOutcomes;
        std::vector<NativeChatMessage> recentChat;
        std::vector<NativeHostileNpc> hostileNpcs;
        std::vector<NativeFriendlyNpc> nearbyFriendlyNpcs;
        std::vector<NativeNearbyObject> nearbyObjects;
        std::string navJson = "{}";
        std::string activeQuestsJson = "[]";
        bool hasActiveStrategies = false;
        std::string activeStrategiesCombat;
        std::string activeStrategiesNonCombat;
        std::string activeStrategiesReact;
        std::vector<std::string> upgradeCandidates;
        uint16 freeBagSlots = 0;
        uint16 grayItemCount = 0;
        uint8 lowestDurabilityPct = 100;

        // World-thread tactical parity signals (hazards, interrupts, recovery, posture)
        bool isCasting = false;
        bool isMounted = false;
        bool isSeated = false;
        bool isEatingOrDrinking = false;
        bool inHazard = false;
        bool hasDispellableDebuff = false;
        bool targetOutOfLos = false;
        bool needsRecovery = false;
        uint16 threatCount = 0;
        uint16 harmfulDebuffCount = 0;
        uint16 nearbyHazardCount = 0;
        float nearestHazardDist = 0.0f;
        std::string nearestHazardSpell;
        uint16 interruptibleCastCount = 0;
        uint32 topInterruptTargetGuid = 0;
        std::string topInterruptSpell;
        uint32 topInterruptEndsInMs = 0;
        uint8 topInterruptPriority = 0;
        uint16 deadPartyMemberCount = 0;
        std::vector<std::string> recentTacticalFeedback;
        std::vector<std::string> activeHolds;
        std::string brainOwner;
        std::string brainOwnerReason;
        std::string brainLastDecision;
        bool brainNoMove = false;
        bool useCompanionActivities = false;
        bool canUseLocalCompanionPlanner = false;
        bool companionUsesMana = false;
        bool companionSameMapAsOwner = false;
        bool companionFreeRoam = false;
        bool companionTravelSearchPending = false;
        bool nativeTravelBusy = false;
        bool companionAtRepairStop = false;
        bool companionAtVendorStop = false;
        float companionActivityScore = 0.0f;
        std::string companionActivityHint;
        std::string tortoiseDriveHint;
        std::vector<std::string> companionActivities;
        std::vector<uint32> companionQuestIds;
        std::vector<NativeCompanionHostile> companionHostiles;
    };

    struct NativePlannedStep
    {
        std::string actionType;
        std::string paramsJson;
    };

    struct NativePlanResponse
    {
        uint32 botGuid = 0;
        uint32 controlRevision = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint32 masterGuid = 0;
        uint64 generation = 0;
        bool hasPendingOwnerCommand = false;
        uint64 ownerCommandSeq = 0;
        bool ok = false;
        bool companionDecision = false;
        bool localCompanionDecision = false;
        bool providerFallbackEligible = false;
        std::string posture;
        std::string thought;
        std::string tokenUsage;
        std::string error;
        uint32 repairedStepsCount = 0;
        std::string thinkingBracket;
        uint32 promptTokensEst = 0;
        std::string rawResponse;
        std::vector<NativePlannedStep> steps;
    };

    struct PromptTraceEntry
    {
        time_t timestamp = 0;
        std::string thinkingBracket;
        uint32 promptTokensEst = 0;
        std::string rawResponse;
        std::string acceptedSteps;
        std::string rejectedReason;
    };

    class NativeProviderService
    {
    public:
        struct Diagnostics
        {
            uint32 eligibleBots = 0;
            uint64 requestsScheduled = 0;
            uint64 validResponses = 0;
            uint64 failedResponses = 0;
            uint64 stepsRepaired = 0;
        };

        static NativeProviderService* instance();

        void Start();
        void Stop();
        void Reload();
        void Update(uint32 diffMs);

        bool IsRunning() const { return _running.load(); }
        Diagnostics GetDiagnostics() const { return _diagnostics; }

        std::string DescribeCompanion(Player* bot, Player* owner);
        bool HasCommittedPlan(uint32 botGuid, time_t now) const;
        bool IsCurrentCompanionPlan(uint32 botGuid, std::string const& planId, std::string const& paramsJson) const;
        std::string GetLatestPromptTraceTelemetry(uint32 botGuid) const;
        std::vector<std::string> FormatPromptTraceLines(uint32 botGuid) const;
        void NotifyChatHeard(uint32 botGuid, std::string const& channel, std::string const& speaker,
                             std::string const& text, bool isCommand);

    private:
        NativeProviderService() = default;
        ~NativeProviderService();

        NativeProviderService(NativeProviderService const&) = delete;
        NativeProviderService& operator=(NativeProviderService const&) = delete;

        struct NativePlanRequest
        {
            NativeProviderConfigSnapshot config;
            NativeBotSnapshot snapshot;
        };

        struct BotNativeState
        {
            bool activeInNative = false;
            uint32 lastControlRevision = 0;
            uint64 lastObservedSeq = 0;
            bool planInProgress = false;
            bool hasPendingOwnerCommand = false;
            uint64 ownerCommandSeq = 0;
            time_t planInProgressUntil = 0;
            time_t nextAllowedPlanAt = 0;
            uint32 consecutiveFailures = 0;
            std::string activePlanId;
            std::string activeCompanionActivity;
            std::string activeCompanionParams;
            uint64 activeCompanionModeGeneration = 0;
            uint64 activeCompanionAmbitionId = 0;
            uint64 travelCancelledForOwnerCommand = 0;
#if AZEROTH_FRIEND_HAS_COMPANION_BRAIN
            TortoiseBots::Brain::CompanionProgress companionProgress;
#endif
            std::string lastSkipReason;
            std::vector<std::string> recentThoughts;
            std::vector<std::string> recentOutcomes;
            std::vector<NativeStepCorrelation> correlatedOutcomes;
            std::vector<NativeChatMessage> recentChat;
            std::deque<PromptTraceEntry> promptTraces;
        };

        Diagnostics _diagnostics;

        void WorkerLoop();
        void EvaluateFallbackPostures(uint32 diffMs);
        void EvaluateProactiveLeader(uint32 diffMs);
        void ScheduleNextPlans(uint32 diffMs);
        void DrainResponses();
        void UpdateCompanionReceipts(uint32 diffMs);
        void ClearCompanionActivity(uint32 botGuid, BotNativeState& state, std::string const& reason);
        void ObserveBotOutcomes(uint32 botGuid, BotNativeState& state);
        void CancelAndHandoffBot(uint32 botGuid, Player* bot, BotNativeState& state, std::string const& reason);
        void HandoffAllTrackedBots(std::string const& reason);
        static NativePlanResponse ExecuteRequest(NativeProviderConfigSnapshot const& cfg,
                                                 NativeBotSnapshot const& snap);
        static NativePlanResponse ExecuteRequest(NativeProviderConfigSnapshot const& cfg,
                                                 NativeBotSnapshot const& snap,
                                                 std::atomic<bool> const* stopping,
                                                 std::atomic<uint64> const* currentGeneration);
        static void CancelAllHttp();

        std::atomic<bool> _running{false};
        std::atomic<bool> _stopping{false};
        std::atomic<uint64> _generation{0};
        uint32 _scheduleTimerMs = 0;
        uint32 _companionReceiptTimerMs = 0;
        uint32 _postureFallbackTimerMs = 0;
        uint32 _proactiveLeaderTimerMs = 0;
        uint32 _nextScheduleCursorGuid = 0;

        mutable std::mutex _mutex;
        mutable std::recursive_mutex _botStatesMutex;
        std::condition_variable _cv;
        std::deque<NativePlanRequest> _requests;
        std::deque<NativePlanResponse> _responses;
        std::unordered_map<uint32, uint64> _inFlightBots;
        std::unordered_map<uint32, BotNativeState> _botStates;
        std::vector<std::thread> _workers;
    };
}

#define sAFNativeProvider AzerothFriend::NativeProviderService::instance()

#endif // MOD_AZEROTH_FRIEND_NATIVE_PROVIDER_H
