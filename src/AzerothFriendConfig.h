#ifndef MOD_AZEROTH_FRIEND_CONFIG_H
#define MOD_AZEROTH_FRIEND_CONFIG_H

#include "Common.h"
#include <string>
#include <vector>

struct AzerothFriendConfig
{
    static AzerothFriendConfig* instance();

    bool enable = false;
    bool botControlEnable = false;
    bool debug = true;
    bool debugPromptTrace = true;
    std::vector<std::string> controlledBots;
    uint32 maxControlledBots = 1;
    uint32 tickIntervalMs = 500;

    // Light Environment & Storage Modes (RAM vs SQL)
    float deltaDistance = 5.0f;
    uint32 maxVisibleEntities = 20;
    float scanRadius = 30.0f;
    uint32 telemetryIntervalSeconds = 3;
    uint32 storageMode = 1;
    uint32 ramMaximumSnapshots = 3;
    uint32 sqlMaximumSnapshots = 10;
    uint32 snapshotTtlMinutes = 30;
    bool snapshotLineOfSight = true;

    // Self-Context & Bot Claiming (Autonomous Bot Control)
    bool selfContextEnable = true;

    // Playerbot Control Lease
    bool leaseEnable = true;
    std::string leaseStrategyMode = "suspend";
    uint32 leaseRefreshSeconds = 20;

    // Step execution
    uint32 actionStepTimeoutSeconds = 12;
    uint32 actionStepRetries = 1;

    // NPC / Vendor / Quest close-range interaction & dwell hold
    float npcInteractApproachDistance = 2.2f;
    uint32 npcInteractHoldSeconds = 12;
    uint32 npcInteractApproachTimeoutSeconds = 20;

    // Bounded SQL Action Queue (enabled by default for Native Mode; set 0 to disable)
    bool actionQueueEnable = true;
    uint32 actionQueuePollMs = 1000;
    uint32 actionQueueMaxInFlight = 4;

    // Raw playerbot passthrough
    bool rawPassthroughEnable = false;
    std::string deniedActions;
    std::string deniedCommands;

    // Semantic Bot API
    bool botApiEnable = true;
    bool botApiOwnerTierEnable = true;
    bool botApiNativeDiscoveryEnable = true;

    // Speech fallback
    bool sayFallback = false;
    std::string sayFallbackChannel = "party";

    // Autonomous ambient action ticks
    bool autonomyEnable = true;
    bool autonomyFreeRoam = true;
    uint32 autonomyTickSeconds = 5;
    std::string thinkingCadence = "medium";
    std::string autonomyModes = "companion,guard,autonomous";
    uint32 autonomyLootRadius = 20;
    uint32 autonomyHealthPct = 40;
    bool autonomyCombatTicks = false;

    // Multi-Action Planning
    bool multiActionPlanEnable = true;
    uint32 multiActionPlanMaxSteps = 5;
    bool sessionContextReuseEnable = true;

    // RAM-first live state transport
    bool liveStateEnable = false;
    bool liveStateShadowMode = false;
    std::string liveStateHost = "127.0.0.1";
    uint32 liveStatePort = 8377;
    std::string liveStateSecret;
    uint32 liveStateHeartbeatSeconds = 2;
    uint32 liveStateFrameCapBytes = 256 * 1024;
    uint32 liveStatePublishIntervalMs = 250;
    uint32 liveStateQueueLimit = 1024;
    bool liveStateRequireFresh = true;

    // Compact planning context & summaries
    bool contextCompactEnable = true;
    uint32 contextTargetInputTokens = 2000;
    uint32 contextMaxInputTokens = 3500;
    uint32 summaryIntervalSeconds = 60;
    bool sqlCompatibilityMode = false;
    uint32 cacheBotRefreshSeconds = 15;
    uint32 environmentCheckpointSeconds = 60;
    uint32 telemetryCheckpointSeconds = 10;
    uint32 diagnosticRetentionDays = 7;
    uint32 rolloutStage = 3;

    // mod-llm-chatter integration
    std::string defaultChannel = "party";

    // Dual-Mind & Reflexes
    bool combatReflexes = true;
    uint32 emergencyThresholdPct = 20;

    // Stuck Detection
    bool stuckDetectionEnable = true;
    uint32 stuckTimeoutSeconds = 4;
    std::string stuckStrategy = "jump_repath_teleport";

    // Memory & Affinity
    bool affinitySystem = true;
    bool episodicMemory = true;
    uint32 maxMemoriesPerPrompt = 4;

    // Autonomous Downtime
    bool autoRepairSell = true;
    bool autoEquipUpgrades = true;
    bool downtimeInns = true;

    // Mindset Latency & Cognitive Inertia
    bool mindsetEnable = true;
    uint32 mindsetCommitmentSeconds = 20;
    bool mindsetAllowOpportunistic = true;

    // Dialogue & Overhearing
    bool hearOtherBots = true;
    bool hearNPCs = true;
    uint32 maxRecentDialogue = 6;

    // Ambient Nearby Mob Grinding & Roaming
    float grindSearchRadius = 60.0f;
    float grindMaxLeashRadius = 90.0f;

    // Native Standalone Provider Mode (default-on; Python bridge remains optional)
    bool nativeModeEnable = true;
    std::string nativeModeProviderUrl;
    std::string nativeModeModel;
    std::string nativeModeApiKey;
    std::string nativeModeCaCertFile;
    bool nativeModeAllowInsecureLocalHttp = true;
    std::string nativeModeAllowedHttpHosts;
    uint32 nativeModeConnectTimeoutSeconds = 10;
    uint32 nativeModeRequestTimeoutSeconds = 20;
    uint32 nativeModeMaxResponseBytes = 65536;
    uint32 nativeModePlanIntervalSeconds = 30;
    uint32 nativeModeMaxPlanSteps = 3;
    uint32 companionRepairMaxCopper = 0;
    bool companionSellJunkEnabled = false;

    struct ThinkingBracketProfile
    {
        std::string bracket = "medium";
        uint32 cadenceSeconds = 10;
        uint32 planIntervalSeconds = 20;
        uint32 autonomyTickSeconds = 6;
        uint32 telemetryIntervalSeconds = 3;
        uint32 maxTokens = 650;
        uint32 maxPlanSteps = 4;
        uint32 maxVisibleEntities = 16;
        uint32 maxQuests = 6;
        uint32 maxMemoryEntries = 12;
        uint32 proactiveCooldownSeconds = 90;
        uint32 townDiscoveryCooldownSeconds = 25;
        std::string reasoningEffort = "medium";
    };

    ThinkingBracketProfile thinkingLow;
    ThinkingBracketProfile thinkingMedium;
    ThinkingBracketProfile thinkingHigh;

    void Load();
    bool IsBotControlled(std::string const& botName) const;
    bool IsAutonomyMode(std::string const& mode) const;
    std::string GetPrimaryBotName() const;
    uint32 GetThinkingCadenceSeconds() const;
    ThinkingBracketProfile const& GetThinkingProfile() const;
    void SetThinkingCadence(std::string const& cadence);
};

#define sAzerothFriendConfig AzerothFriendConfig::instance()

#endif // MOD_AZEROTH_FRIEND_CONFIG_H
