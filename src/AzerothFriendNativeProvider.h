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
#include <thread>
#include <unordered_map>
#include <vector>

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
        uint32 planIntervalSeconds = 15;
        uint32 maxPlanSteps = 3;
    };

    struct NativeBotSnapshot
    {
        uint32 botGuid = 0;
        std::string botName;
        uint32 masterGuid = 0;
        uint32 controlRevision = 0;
        uint32 mapId = 0;
        uint32 zoneId = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        uint8 healthPct = 100;
        uint8 powerPct = 100;
        bool inCombat = false;
        bool isAlive = true;
        bool autonomyEnabled = false;
        uint64 generation = 0;
        float masterDist = 0.0f;
        bool masterInCombat = false;
        std::string actionMode = "travel";
        std::string currentGoal;
        std::string longTermGoal;
        std::vector<std::string> recentOutcomes;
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
        uint64 generation = 0;
        bool ok = false;
        std::string posture;
        std::string thought;
        std::string error;
        std::vector<NativePlannedStep> steps;
    };

    class NativeProviderService
    {
    public:
        static NativeProviderService* instance();

        void Start();
        void Stop();
        void Reload();
        void Update(uint32 diffMs);

        bool IsRunning() const { return _running.load(); }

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
            time_t planInProgressUntil = 0;
            time_t nextAllowedPlanAt = 0;
            uint32 consecutiveFailures = 0;
            std::string activePlanId;
            std::vector<std::string> recentOutcomes;
        };

        void WorkerLoop();
        void ScheduleNextPlans(uint32 diffMs);
        void DrainResponses();
        void ObserveBotOutcomes(uint32 botGuid, BotNativeState& state);
        void CancelAndHandoffBot(uint32 botGuid, Player* bot, BotNativeState& state, std::string const& reason);
        void HandoffAllTrackedBots(std::string const& reason);
        static NativePlanResponse ExecuteRequest(NativeProviderConfigSnapshot const& cfg,
                                                 NativeBotSnapshot const& snap);
        static void CancelAllHttp();

        std::atomic<bool> _running{false};
        std::atomic<bool> _stopping{false};
        std::atomic<uint64> _generation{0};
        uint32 _scheduleTimerMs = 0;

        mutable std::mutex _mutex;
        std::condition_variable _cv;
        std::deque<NativePlanRequest> _requests;
        std::deque<NativePlanResponse> _responses;
        std::unordered_map<uint32, uint64> _inFlightBots;
        std::unordered_map<uint32, BotNativeState> _botStates;
        std::thread _worker;
    };
}

#define sAFNativeProvider AzerothFriend::NativeProviderService::instance()

#endif // MOD_AZEROTH_FRIEND_NATIVE_PROVIDER_H
