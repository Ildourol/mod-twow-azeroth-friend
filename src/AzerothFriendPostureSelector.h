#ifndef MOD_AZEROTH_FRIEND_POSTURE_SELECTOR_H
#define MOD_AZEROTH_FRIEND_POSTURE_SELECTOR_H

#include "Common.h"
#include <cstdint>
#include <ctime>
#include <mutex>
#include <string>
#include <unordered_map>

class Player;

namespace AzerothFriend
{
    struct BotControlRecord;

    struct PostureContext
    {
        uint32 botGuid = 0;
        uint32 controlRevision = 0;
        std::string configuredMode = "travel";
        bool botOnline = false;
        bool ownerOnline = false;
        bool owned = false;
        bool alive = false;
        bool claimed = false;
        bool leased = false;
        std::string leasedMode;
        bool botInCombat = false;
        bool ownerInCombat = false;
        uint8 healthPct = 100;
        uint8 powerPct = 100;
        bool usesMana = false;
        bool sameMap = true;
        float ownerDistance = 0.0f;
        bool isResting = false;
        bool isOutdoors = true;
        bool actionInProgress = false;
        time_t now = 0;
    };

    struct PostureDecision
    {
        std::string configuredMode = "travel";
        std::string effectiveMode = "travel";
        std::string modeReason = "explicit";
        bool shouldApplyToAi = false;
    };

    class PostureSelector
    {
    public:
        static PostureSelector* instance();

        static bool IsValidConcretePosture(std::string const& mode);
        static bool IsAutomaticMode(std::string const& mode);
        static std::string NormalizeConfiguredMode(std::string const& mode);

        PostureDecision EvaluateContext(PostureContext const& ctx);
        void EvaluateAndApplyWorldTick(Player* bot, Player* owner, BotControlRecord const& control, time_t now);

        void SubmitPlannerRecommendation(uint32 botGuid, uint32 controlRevision, std::string const& posture, time_t now);
        void ClearPlannerRecommendation(uint32 botGuid);
        void ClearBot(uint32 botGuid);
        void ClearAll();

        PostureDecision GetCurrentDisplayState(uint32 botGuid, std::string const& configuredMode) const;

    private:
        PostureSelector() = default;

        struct BotPostureState
        {
            uint32 lastControlRevision = 0;
            bool hasAppliedForRevision = false;
            std::string lastAppliedMode;
            std::string lastEffectiveMode = "travel";
            std::string lastModeReason = "explicit";
            time_t lastSwitchAt = 0;
            time_t combatHoldUntil = 0;
            bool catchingUp = false;

            bool hasPlannerRecommendation = false;
            uint32 plannerControlRevision = 0;
            std::string plannerPosture;
            time_t plannerRecommendedAt = 0;
        };

        mutable std::mutex _mutex;
        std::unordered_map<uint32, BotPostureState> _states;
    };
}

#define sAFPostureSelector AzerothFriend::PostureSelector::instance()

#endif // MOD_AZEROTH_FRIEND_POSTURE_SELECTOR_H
