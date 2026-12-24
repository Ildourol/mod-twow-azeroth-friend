#ifndef MOD_AZEROTH_FRIEND_ENVIRONMENT_H
#define MOD_AZEROTH_FRIEND_ENVIRONMENT_H

#include "Common.h"
#include "Objects/Player.h"
#include <ctime>
#include <string>
#include <unordered_map>
#include <unordered_set>

struct BotEnvironmentState
{
    float lastPosX = 0.0f;
    float lastPosY = 0.0f;
    float lastPosZ = 0.0f;
    uint8 lastHealthPct = 0;
    uint8 lastPowerPct = 0;
    bool lastInCombat = false;
    bool lastIsDead = false;
    bool lastIsGhost = false;
    bool lastIsCasting = false;
    uint32 lastTargetGuid = 0;
    time_t lastSnapshotTime = 0;
    time_t lastTelemetryTime = 0;
    time_t lastCheckpointTime = 0;
    time_t lastCapabilityPublishTime = 0;
    time_t lastControlPublishTime = 0;
    uint32 lastPublishedRevision = 0;
    std::string lastPublishedEffectiveMode;
    std::string lastPublishedModeReason;
    uint32 lastGoalControlRevision = 0;
    uint32 lastGoalOwnerGuid = 0;
    bool hasPublishedGoal = false;
    std::string lastPublishSession;
    uint64 lastRefreshRequest = 0;
    uint64 lastOutcomeSeq = 0;
    bool checkpointDirty = false;
    std::string lastSentThought;
    std::unordered_set<uint32> notifiedCompletedQuests;
    bool seededCompletedQuests = false;
    time_t lastLowDurabilityNotifyTime = 0;
    time_t lastFullBagsNotifyTime = 0;
    time_t lastMaintenanceCheckTime = 0;
};

class AzerothFriendEnvironment
{
public:
    static AzerothFriendEnvironment* instance();

    void UpdateBotEnvironment(Player* bot, Player* verifiedOwner = nullptr);
    void ClearBot(uint32 botGuid);
    void BroadcastGoalTelemetry(Player* bot, Player* targetPlayer);
    void BroadcastNativeSuggestions(Player* bot, Player* owner, std::string const& scope);
    void BroadcastTelemetry(Player* bot, Player* targetPlayer = nullptr);
    std::string BuildLightEnvironmentJson(Player* bot);
    void PublishLiveState(Player* bot);
    std::string BuildVitalsJson(Player* bot, uint32 controlRevision) const;
    std::string BuildOwnerJson(Player* bot) const;
    std::string BuildSurroundingsJson(Player* bot) const;
    std::string BuildCapabilitiesJson(Player* bot, uint32 controlRevision) const;

private:
    struct TickCache;
    std::string BuildSurroundingsJsonCached(Player* bot, TickCache* cache) const;
    void PublishLiveStateCached(Player* bot, TickCache* cache);
    void BroadcastTelemetryCached(Player* bot, Player* targetPlayer, TickCache* cache);
    std::string BuildLightEnvironmentJsonCached(Player* bot, TickCache* cache);
    void SaveEnvironmentCheckpoint(Player* bot, std::string const& envJson, uint8 hpPct,
                                   uint8 pwrPct, bool inCombat, uint32 targetGuid);
    std::unordered_map<uint32, BotEnvironmentState> _botStates;
};

#define sAFEnvironment AzerothFriendEnvironment::instance()

#endif // MOD_AZEROTH_FRIEND_ENVIRONMENT_H
