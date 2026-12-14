#ifndef MOD_AZEROTH_FRIEND_LIVESTATE_H
#define MOD_AZEROTH_FRIEND_LIVESTATE_H

#include "Common.h"
#include "Objects/Player.h"
#include <atomic>
#include <cstdint>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class QueryResult;

namespace AzerothFriend
{
    enum class LiveSection : uint8
    {
        Vitals = 0,
        Surroundings = 1,
        Owner = 2,
        Control = 3,
        Capabilities = 4,
        Outcomes = 5
    };

    inline char const* LiveSectionName(LiveSection section)
    {
        switch (section)
        {
            case LiveSection::Vitals: return "vitals";
            case LiveSection::Surroundings: return "surroundings";
            case LiveSection::Owner: return "owner";
            case LiveSection::Control: return "control";
            case LiveSection::Capabilities: return "capabilities";
            case LiveSection::Outcomes: return "outcomes";
            default: return "unknown";
        }
    }

    struct PendingPublish
    {
        uint32 botGuid = 0;
        uint32 controlRevision = 0;
        int64 observationTs = 0;
        LiveSection section = LiveSection::Vitals;
        std::string payloadJson;
    };

    struct BotControlRecord
    {
        uint32 botGuid = 0;
        std::string botName;
        std::string mode = "companion";
        std::string actionMode = "travel";
        std::string personality;
        int32 affinity = 0;
        std::string currentGoal;
        std::string longTermGoal;
        bool autonomyEnabled = false;
        std::string goalStatus = "paused";
        std::string goalProgress;
        std::string goalResult;
        uint32 controlRevision = 0;
        uint32 masterGuid = 0;
        bool enabled = true;
        bool bridgeEnabled = true;
        uint32 capabilityRevision = 0;
        std::string suggestedActions;
        std::string actionSummary;
        time_t refreshedAt = 0;
        std::string standingDirective;
        std::string standingDirectiveKind;
        time_t standingDirectiveAt = 0;
        std::vector<std::string> pastCommands;
    };

    struct TelemetryCounters
    {
        uint32 coProcessed = 0;
        uint32 sensoryReused = 0;
        uint32 tokensSaved = 0;
        time_t refreshedAt = 0;
    };

    struct BotActionSummary
    {
        std::string text;
        time_t at = 0;
    };

    struct CompanionMemoryEntry
    {
        time_t timestamp = 0;
        std::string kind;    // "talk", "command", "thought", "action"
        std::string speaker;
        std::string text;
    };

    struct BridgeDiagnostics
    {
        uint32 contextTokens = 0;
        uint64 cacheBytes = 0;
        uint32 cacheBots = 0;
        int64 summaryTimestamp = 0;
        std::string lastDiagnostic;
        time_t receivedAt = 0;
    };

    struct LiveStateStatus
    {
        bool running = false;
        bool bridgeConnected = false;
        bool bridgeAuthorized = false;
        std::string sessionId;
        uint64 framesSent = 0;
        uint64 framesRejected = 0;
        uint64 refreshesRequested = 0;
        uint32 queuedSections = 0;
        time_t lastClientActivity = 0;
        time_t lastDiagnostics = 0;
    };

    struct LiveStateConfigSnapshot
    {
        bool enabled = false;
        std::string host = "127.0.0.1";
        uint16 port = 8377;
        std::string secret;
        uint32 heartbeatSeconds = 2;
        uint32 frameCapBytes = 256 * 1024;
        uint32 publishIntervalMs = 250;
    };

    class LiveStateService
    {
    public:
        static LiveStateService* instance();

        void Start();
        void Stop();
        void Update(uint32 diffMs);

        void PublishSection(uint32 botGuid, uint32 controlRevision, LiveSection section, std::string const& payloadJson);
        void RequestFullRefresh(uint32 botGuid);
        void RefreshBotControlAsync();
        bool HasInitialControlLoaded() const;

        bool GetBotControl(uint32 botGuid, BotControlRecord& out) const;
        void UpsertBotControl(BotControlRecord const& rec);
        std::vector<BotControlRecord> GetControlledBots() const;
        bool IsBotBridgeEnabled(uint32 botGuid) const;

        void SetLastAction(uint32 botGuid, std::string const& text);
        bool GetLastAction(uint32 botGuid, BotActionSummary& out) const;

        void AppendMemoryEntry(uint32 botGuid, std::string const& kind, std::string const& speaker, std::string const& text);
        std::string GetMemorySummary(uint32 botGuid) const;
        std::vector<CompanionMemoryEntry> GetMemoryEntries(uint32 botGuid, uint32 limit = 12) const;
        void ClearMemoryLog(uint32 botGuid);

        void SetStandingDirective(uint32 botGuid, std::string const& kind, std::string const& directive);
        void ClearStandingDirective(uint32 botGuid);
        void RecordPastCommand(uint32 botGuid, std::string const& commandText);
        std::vector<std::string> GetPastCommands(uint32 botGuid, size_t maxCount = 8) const;

        TelemetryCounters GetTelemetry() const;
        BridgeDiagnostics GetDiagnostics() const;
        LiveStateStatus GetStatus() const;

    private:
        LiveStateService() = default;
        ~LiveStateService();
        void WorkerLoop(LiveStateConfigSnapshot cfg);
        void OnBotControlLoaded(std::unique_ptr<QueryResult> res);
        void ApplyRuntimeStateLocked(BotControlRecord& rec) const;

        struct StandingDirectiveState
        {
            std::string kind;
            std::string directive;
            time_t at = 0;
        };

        mutable std::mutex _mutex;
        std::unordered_map<uint32, BotControlRecord> _botControl;
        std::unordered_map<uint32, uint64> _ramBotEpochs;
        std::unordered_map<uint32, BotActionSummary> _lastActions;
        std::unordered_map<uint32, std::deque<CompanionMemoryEntry>> _memoryLogs;
        std::unordered_map<uint32, std::string> _memorySummaries;
        std::unordered_map<uint32, StandingDirectiveState> _standingDirectives;
        std::unordered_map<uint32, std::deque<std::string>> _pastCommands;
        std::vector<PendingPublish> _pending;
        TelemetryCounters _telemetry;
        BridgeDiagnostics _diagnostics;
        LiveStateStatus _status;
        uint32 _refreshTimerMs = 0;
        uint64 _ramMutationEpoch = 0;
        uint64 _refreshStartEpoch = 0;
        bool _initialControlLoaded = false;
        bool _controlRefreshPending = false;
        std::atomic<bool> _stopWorker{false};
        std::thread _workerThread;
    };
}

#define sAFLiveState AzerothFriend::LiveStateService::instance()

#endif // MOD_AZEROTH_FRIEND_LIVESTATE_H
