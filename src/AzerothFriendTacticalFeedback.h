#ifndef MOD_AZEROTH_FRIEND_TACTICAL_FEEDBACK_H
#define MOD_AZEROTH_FRIEND_TACTICAL_FEEDBACK_H

#include "Common.h"
#include <cstdint>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class Player;

namespace AzerothFriend
{
    struct TacticalSignals
    {
        uint32 botGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        time_t updatedAt = 0;

        // Ground & cast hazard awareness (world-thread surveyed)
        bool inHazard = false;
        uint16 nearbyHazardCount = 0;
        float nearestHazardDist = 0.0f;
        float nearestHazardRadius = 0.0f;
        float nearestHazardX = 0.0f;
        float nearestHazardY = 0.0f;
        float nearestHazardZ = 0.0f;
        uint32 nearestHazardSpellId = 0;
        uint32 nearestHazardDurationMs = 0;
        std::string nearestHazardSpellName;

        // Enemy cast / interruptible threat awareness
        uint16 interruptibleCastCount = 0;
        uint32 topInterruptTargetGuid = 0;
        uint32 topInterruptSpellId = 0;
        std::string topInterruptSpellName;
        uint32 topInterruptEndsInMs = 0;
        uint8 topInterruptPriority = 0; // 4=tactic/boss, 3=heal/cc, 2=harmful_on_party

        // Posture, recovery & debuff awareness
        bool isMounted = false;
        bool isSeated = false;
        bool isEatingOrDrinking = false;
        bool isCasting = false;
        bool targetOutOfLos = false;
        bool needsRecovery = false;
        uint16 threatCount = 0;
        uint16 harmfulDebuffCount = 0;
        bool hasDispellableDebuff = false;
        uint16 deadPartyMemberCount = 0;
    };

    struct TacticalFeedbackEntry
    {
        time_t timestamp = 0;
        std::string category;
        bool ok = true;
        std::string detail;
    };

    enum class AFBrainOwner : uint8
    {
        None = 0,
        ManualClaim,
        DungeonRun,
        ActiveOrder,
        LLMPlan,
        FastBrain
    };

    enum class AFRelevanceBand : uint8
    {
        Idle = 0,
        Default = 5,
        Normal = 10,
        High = 20,
        Movement = 30,
        Interrupt = 40,
        Dispel = 50,
        Critical = 60
    };

    struct AFActionHoldEntry
    {
        std::string action;
        uint32 targetGuid = 0;
        std::string reason;
        time_t expiresAt = 0;
        uint32 remainingSeconds = 0;
    };

    struct AFBrainStatusSnapshot
    {
        AFBrainOwner owner = AFBrainOwner::None;
        std::string ownerName;
        std::string ownerReason;
        uint64 ticks = 0;
        uint64 actionsTriggered = 0;
        bool noMove = false;
        AFRelevanceBand lastBand = AFRelevanceBand::Idle;
        std::string lastBandName;
        std::string lastAction;
        std::string lastOutcome;
        std::string lastReason;
        time_t lastDecisionAt = 0;
        std::vector<AFActionHoldEntry> activeHolds;
    };

    class TacticalFeedbackService
    {
    public:
        static TacticalFeedbackService* instance();

        // World-thread only: surveys nearby hostile casts, ground hazards, debuffs,
        // stand/meal state, and optionally feeds native TortoiseBots hazard values.
        void UpdateBotTacticalSignals(Player* bot, Player* verifiedOwner = nullptr);

        // World-thread only: 200ms deterministic fast brain tick with relevance bands
        // and strict brain ownership arbitration.
        void UpdateFastBrain(uint32 diffMs);

        // World-thread lookup; the result contains values only and can be copied to workers.
        bool GetSignalsSnapshot(Player const* bot, TacticalSignals& outSignals) const;

        // Thread-safe outcome recording & backoff tracking (e.g. interrupt, eat_drink, flee, dispel, revive).
        void RecordActionFeedback(uint32 botGuid, std::string const& category, bool ok, std::string const& detail);
        std::vector<TacticalFeedbackEntry> GetRecentFeedback(uint32 botGuid, size_t maxCount = 6) const;

        // Thread-safe per-action/per-target failure hold timers and brain telemetry.
        void RecordActionFailureHold(uint32 botGuid, std::string const& action, uint32 targetGuid, std::string const& reason);
        void ClearActionHold(uint32 botGuid, std::string const& action, uint32 targetGuid = 0);
        bool IsActionOnHold(uint32 botGuid, std::string const& action, uint32 targetGuid = 0) const;
        std::vector<AFActionHoldEntry> GetActiveHolds(uint32 botGuid) const;
        AFBrainStatusSnapshot GetBrainStatusSnapshot(uint32 botGuid) const;
        std::string FormatBrainTelemetry(uint32 botGuid) const;

        // Thread-safe JSON summary for Environment surroundings/telemetry.
        std::string BuildTacticalJson(Player const* bot) const;

        void ClearBot(uint32 botGuid);

    private:
        TacticalFeedbackService() = default;

        struct BotTacticalState
        {
            TacticalSignals signals;
            std::deque<TacticalFeedbackEntry> feedback;
            uint64 nextHazardAssistMs = 0;
            uint64 nextFastDispatchMs = 0;
            AFBrainStatusSnapshot brain;
            std::vector<AFActionHoldEntry> holds;
        };

        void TryApplyNativeTacticalAssist(Player* bot, Player* verifiedOwner, TacticalSignals const& signals, uint64 nowMs);

        uint32 _fastBrainElapsedMs = 0;
        mutable std::mutex _mutex;
        mutable std::unordered_map<uint32, BotTacticalState> _states;
    };
}

#define sAFTacticalFeedback AzerothFriend::TacticalFeedbackService::instance()

#endif // MOD_AZEROTH_FRIEND_TACTICAL_FEEDBACK_H
