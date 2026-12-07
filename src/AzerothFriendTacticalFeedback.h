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

    class TacticalFeedbackService
    {
    public:
        static TacticalFeedbackService* instance();

        // World-thread only: surveys nearby hostile casts, ground hazards, debuffs,
        // stand/meal state, and optionally feeds native TortoiseBots hazard values.
        void UpdateBotTacticalSignals(Player* bot, Player* verifiedOwner = nullptr);

        // Thread-safe pure-value snapshot for planner workers & telemetry.
        bool GetSignalsSnapshot(uint32 botGuid, TacticalSignals& outSignals) const;

        // Thread-safe outcome recording & backoff tracking (e.g. interrupt, eat_drink, flee, dispel, revive).
        void RecordActionFeedback(uint32 botGuid, std::string const& category, bool ok, std::string const& detail);
        bool IsInBackoff(uint32 botGuid, std::string const& category) const;
        std::vector<TacticalFeedbackEntry> GetRecentFeedback(uint32 botGuid, size_t maxCount = 6) const;

        // Thread-safe JSON summary for Environment surroundings/telemetry.
        std::string BuildTacticalJson(uint32 botGuid) const;

        void ClearBot(uint32 botGuid);

    private:
        TacticalFeedbackService() = default;

        struct BotTacticalState
        {
            TacticalSignals signals;
            std::deque<TacticalFeedbackEntry> feedback;
            std::unordered_map<std::string, uint64> backoffUntilMs;
        };

        void TryApplyNativeTacticalAssist(Player* bot, Player* verifiedOwner, TacticalSignals const& signals, uint64 nowMs);

        mutable std::mutex _mutex;
        std::unordered_map<uint32, BotTacticalState> _states;
    };
}

#define sAFTacticalFeedback AzerothFriend::TacticalFeedbackService::instance()

#endif // MOD_AZEROTH_FRIEND_TACTICAL_FEEDBACK_H
