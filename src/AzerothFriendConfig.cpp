#include "AzerothFriendConfig.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendLiveState.h"
#include <algorithm>
#include <cctype>
#include <sstream>

#ifdef _WIN32
#define strcasecmp _stricmp
#endif

namespace
{
    std::string TrimConfigValue(std::string value)
    {
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
        value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
        {
            value = value.substr(1, value.size() - 2);
            value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
            value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
        }
        return value;
    }

    bool IsPlaceholderApiKey(std::string const& value)
    {
        return value.empty() || strcasecmp(value.c_str(), "YOUR_API_KEY_HERE") == 0;
    }

    std::string NormalizeProviderEndpoint(std::string value)
    {
        while (value.size() > 8 && value.back() == '/')
            value.pop_back();
        if (value.size() >= 3 && value.compare(value.size() - 3, 3, "/v1") == 0)
            value += "/chat/completions";
        return value;
    }
}

AzerothFriendConfig* AzerothFriendConfig::instance()
{
    static AzerothFriendConfig instance;
    return &instance;
}

void AzerothFriendConfig::Load()
{
    using namespace AzerothFriendCompat;

    enable = GetConfigBool("AzerothFriend.Enable", false);
    botControlEnable = GetConfigBool("AzerothFriend.BotControl.Enable", false);
    debug = GetConfigBool("AzerothFriend.Debug", true);
    tickIntervalMs = GetConfigUInt32("AzerothFriend.TickIntervalMs", 500);

    maxControlledBots = GetConfigUInt32("AzerothFriend.ControlledBots.MaxCount", 1);
    if (maxControlledBots == 1 && GetConfigUInt32("AzerothFriend.MaxControlledBots", 0) > 0)
        maxControlledBots = GetConfigUInt32("AzerothFriend.MaxControlledBots", 1);

    controlledBots.clear();
    std::string botsStr = GetConfigString("AzerothFriend.ControlledBots", "Friendbot,Ollamatest");
    std::stringstream ss(botsStr);
    std::string item;
    while (std::getline(ss, item, ','))
    {
        item.erase(item.begin(), std::find_if(item.begin(), item.end(), [](unsigned char ch) { return !std::isspace(ch); }));
        item.erase(std::find_if(item.rbegin(), item.rend(), [](unsigned char ch) { return !std::isspace(ch); }).base(), item.end());
        if (!item.empty())
            controlledBots.push_back(item);
    }

    if (maxControlledBots > 0 && controlledBots.size() > maxControlledBots)
        controlledBots.resize(maxControlledBots);

    deltaDistance = GetConfigFloat("AzerothFriend.Environment.DeltaDistance", 5.0f);
    maxVisibleEntities = GetConfigUInt32("AzerothFriend.Environment.MaxVisibleEntities", 20);
    scanRadius = GetConfigFloat("AzerothFriend.Environment.ScanRadius", 30.0f);
    telemetryIntervalSeconds = GetConfigUInt32("AzerothFriend.Environment.TelemetryIntervalSeconds", 3);
    storageMode = GetConfigUInt32("AzerothFriend.Environment.StorageMode", 1);
    ramMaximumSnapshots = GetConfigUInt32("AzerothFriend.Environment.RamMaximumSnapshots", 3);
    sqlMaximumSnapshots = GetConfigUInt32("AzerothFriend.Environment.SqlMaximumSnapshots", 10);
    snapshotTtlMinutes = GetConfigUInt32("AzerothFriend.Environment.SnapshotTTLMinutes", 30);
    snapshotLineOfSight = GetConfigBool("AzerothFriend.Environment.SnapshotLineOfSight", true);

    selfContextEnable = GetConfigBool("AzerothFriend.SelfContext.Enable", true);

    leaseEnable = GetConfigBool("AzerothFriend.Control.Lease.Enable", true);
    leaseStrategyMode = GetConfigString("AzerothFriend.Control.Lease.StrategyMode", "suspend");
    leaseRefreshSeconds = std::max<uint32>(5, GetConfigUInt32("AzerothFriend.Control.Lease.RefreshSeconds", 20));

    actionStepTimeoutSeconds = std::max<uint32>(3, GetConfigUInt32("AzerothFriend.ActionStep.TimeoutSeconds", 12));
    actionStepRetries = GetConfigUInt32("AzerothFriend.ActionStep.RetryCount", 1);

    actionQueueEnable = GetConfigBool("AzerothFriend.ActionQueue.Enable", true);
    actionQueuePollMs = std::max<uint32>(500, GetConfigUInt32("AzerothFriend.ActionQueue.PollIntervalMs", 1000));
    actionQueueMaxInFlight = std::min<uint32>(16, std::max<uint32>(1, GetConfigUInt32("AzerothFriend.ActionQueue.MaxInFlight", 4)));

    rawPassthroughEnable = GetConfigBool("AzerothFriend.PlayerbotActions.AllowRawPassthrough", false);
    deniedActions = GetConfigString("AzerothFriend.PlayerbotActions.Denylist",
        "logout,reset,leave,uninvite,destroy,cheat,repop,teleport,guild remove,guild demote,guild leave,wipe,bg join,bg leave,lfg leave,self resurrect");
    deniedCommands = GetConfigString("AzerothFriend.PlayerbotActions.DeniedCommands",
        "logout,reset,leave,destroy,cheat,repop,teleport,uninvite,wipe,debug,cdebug,cs,guild remove,guild demote,guild leave");
    botApiEnable = GetConfigBool("AzerothFriend.BotApi.Enable", true);
    botApiOwnerTierEnable = GetConfigBool("AzerothFriend.BotApi.OwnerTierEnable", true);
    botApiNativeDiscoveryEnable = GetConfigBool("AzerothFriend.BotApi.NativeDiscoveryEnable", true);

    sayFallback = GetConfigBool("AzerothFriend.Chat.SayFallback", false);
    sayFallbackChannel = GetConfigString("AzerothFriend.Chat.SayFallbackChannel", "party");

    autonomyEnable = GetConfigBool("AzerothFriend.Autonomy.Enable", true);
    autonomyTickSeconds = std::max<uint32>(3, GetConfigUInt32("AzerothFriend.Autonomy.TickSeconds", 5));
    thinkingCadence = GetConfigString("AzerothFriend.Autonomy.ThinkingCadence", "low");
    std::transform(thinkingCadence.begin(), thinkingCadence.end(), thinkingCadence.begin(), ::tolower);
    if (thinkingCadence != "normal" && thinkingCadence != "high")
        thinkingCadence = "low";
    autonomyModes = GetConfigString("AzerothFriend.Autonomy.Modes", "companion,guard,autonomous");
    autonomyLootRadius = GetConfigUInt32("AzerothFriend.Autonomy.LootRadius", 20);
    autonomyHealthPct = GetConfigUInt32("AzerothFriend.Autonomy.HealthPct", 40);
    autonomyCombatTicks = GetConfigBool("AzerothFriend.Autonomy.CombatTicks", false);

    multiActionPlanEnable = GetConfigBool("AzerothFriend.MultiActionPlan.Enable", true);
    multiActionPlanMaxSteps = GetConfigUInt32("AzerothFriend.MultiActionPlan.MaxSteps", 5);
    sessionContextReuseEnable = GetConfigBool("AzerothFriend.SessionContextReuse.Enable", true);

    liveStateEnable = GetConfigBool("AzerothFriend.LiveState.Enable", false);
    liveStateShadowMode = GetConfigBool("AzerothFriend.LiveState.ShadowMode", false);
    liveStateHost = GetConfigString("AzerothFriend.LiveState.Host", "127.0.0.1");
    liveStatePort = GetConfigUInt32("AzerothFriend.LiveState.Port", 8377);
    liveStateSecret = GetConfigString("AzerothFriend.LiveState.Secret", "");
    liveStateHeartbeatSeconds = std::max<uint32>(1, GetConfigUInt32("AzerothFriend.LiveState.HeartbeatSeconds", 2));
    liveStateFrameCapBytes = GetConfigUInt32("AzerothFriend.LiveState.FrameCapBytes", 256 * 1024);
    liveStatePublishIntervalMs = std::max<uint32>(50, GetConfigUInt32("AzerothFriend.LiveState.PublishIntervalMs", 250));
    liveStateQueueLimit = GetConfigUInt32("AzerothFriend.LiveState.QueueLimit", 1024);
    liveStateRequireFresh = GetConfigBool("AzerothFriend.LiveState.RequireFresh", true);

    contextCompactEnable = GetConfigBool("AzerothFriend.Context.Compact.Enable", true);
    contextTargetInputTokens = GetConfigUInt32("AzerothFriend.Context.TargetInputTokens", 2000);
    contextMaxInputTokens = std::max<uint32>(contextTargetInputTokens, GetConfigUInt32("AzerothFriend.Context.MaxInputTokens", 3500));
    summaryIntervalSeconds = GetConfigUInt32("AzerothFriend.Summary.IntervalSeconds", 60);
    sqlCompatibilityMode = GetConfigBool("AzerothFriend.Context.SqlCompatibilityMode", false);
    cacheBotRefreshSeconds = std::max<uint32>(1, GetConfigUInt32("AzerothFriend.Cache.BotRefreshSeconds", 15));
    environmentCheckpointSeconds = std::max<uint32>(1, GetConfigUInt32("AzerothFriend.Environment.CheckpointSeconds", 60));
    telemetryCheckpointSeconds = GetConfigUInt32("AzerothFriend.Telemetry.CheckpointSeconds", 10);
    diagnosticRetentionDays = GetConfigUInt32("AzerothFriend.Diagnostics.RetentionDays", 7);
    rolloutStage = std::min<uint32>(4, std::max<uint32>(1, GetConfigUInt32("AzerothFriend.Rollout.Stage", 3)));

    defaultChannel = GetConfigString("AzerothFriend.Chat.DefaultChannel", "party");

    combatReflexes = GetConfigBool("AzerothFriend.DualMind.CombatReflexes", true);
    emergencyThresholdPct = GetConfigUInt32("AzerothFriend.DualMind.EmergencyThresholdPct", 20);

    stuckDetectionEnable = GetConfigBool("AzerothFriend.StuckDetection.Enable", true);
    stuckTimeoutSeconds = GetConfigUInt32("AzerothFriend.StuckDetection.TimeoutSeconds", 4);
    stuckStrategy = GetConfigString("AzerothFriend.StuckDetection.Strategy", "jump_repath_teleport");

    affinitySystem = GetConfigBool("AzerothFriend.Memory.AffinitySystem", true);
    episodicMemory = GetConfigBool("AzerothFriend.Memory.EpisodicMemory", true);
    maxMemoriesPerPrompt = GetConfigUInt32("AzerothFriend.Memory.MaxMemoriesPerPrompt", 4);

    autoRepairSell = GetConfigBool("AzerothFriend.Autonomous.AutoRepairSell", true);
    autoEquipUpgrades = GetConfigBool("AzerothFriend.Autonomous.AutoEquipUpgrades", true);
    downtimeInns = GetConfigBool("AzerothFriend.Autonomous.DowntimeInns", true);

    mindsetEnable = GetConfigBool("AzerothFriend.Mindset.Enable", true);
    mindsetCommitmentSeconds = GetConfigUInt32("AzerothFriend.Mindset.CommitmentSeconds", 20);
    mindsetAllowOpportunistic = GetConfigBool("AzerothFriend.Mindset.AllowOpportunistic", true);

    hearOtherBots = GetConfigBool("AzerothFriend.Chatter.HearOtherBots", true);
    hearNPCs = GetConfigBool("AzerothFriend.Chatter.HearNPCs", true);
    maxRecentDialogue = GetConfigUInt32("AzerothFriend.Chatter.MaxRecentDialogue", 6);

    grindSearchRadius = std::min(100.0f, std::max(10.0f, GetConfigFloat("AzerothFriend.Grind.SearchRadiusYards", 60.0f)));
    grindMaxLeashRadius = std::min(150.0f, std::max(20.0f, GetConfigFloat("AzerothFriend.Grind.MaxLeashRadiusYards", 90.0f)));

    nativeModeEnable = GetConfigBool("AzerothFriend.NativeMode.Enable", true);

    std::string const friendUrl = NormalizeProviderEndpoint(TrimConfigValue(GetConfigString("AzerothFriend.LLM.BaseUrl", "")));
    std::string const botUrl = NormalizeProviderEndpoint(TrimConfigValue(GetConfigString("AiPlayerbot.LLMApiEndpoint", "")));
    std::string const friendKey = TrimConfigValue(GetConfigString("AzerothFriend.LLM.ApiKey", ""));
    bool const explicitFriendKey = !IsPlaceholderApiKey(friendKey);
    nativeModeProviderUrl = friendUrl;
    if (nativeModeProviderUrl.empty())
        nativeModeProviderUrl = !explicitFriendKey && !botUrl.empty() ? botUrl : "https://api.openai.com/v1/chat/completions";

    std::string const friendModel = TrimConfigValue(GetConfigString("AzerothFriend.LLM.Model", ""));
    std::string const voicesModel = TrimConfigValue(GetConfigString("AzerothVoices.Model", ""));
    nativeModeModel = !friendModel.empty() ? friendModel : (!voicesModel.empty() ? voicesModel : "gpt-4o-mini");

    std::string const botKey = TrimConfigValue(GetConfigString("AiPlayerbot.LLMApiKey", ""));
    nativeModeApiKey.clear();
    if (explicitFriendKey)
        nativeModeApiKey = friendKey;
    else if (nativeModeProviderUrl == botUrl && !IsPlaceholderApiKey(botKey))
        nativeModeApiKey = botKey;
    else if (nativeModeProviderUrl == "https://api.openai.com/v1/chat/completions" ||
             nativeModeProviderUrl == "https://api.openai.com/v1/responses")
        nativeModeApiKey = "env:OPENAI_API_KEY";

    nativeModeCaCertFile = TrimConfigValue(GetConfigString("AzerothVoices.CACertFile", ""));
    nativeModeAllowInsecureLocalHttp = GetConfigBool("AzerothVoices.AllowLocalHttp", true);
    nativeModeAllowedHttpHosts = TrimConfigValue(GetConfigString("AzerothVoices.AllowedHttpHosts", ""));
    nativeModeConnectTimeoutSeconds = std::min<uint32>(60, std::max<uint32>(1, GetConfigUInt32("AzerothVoices.ConnectTimeoutSeconds", 10)));
    nativeModeRequestTimeoutSeconds = std::min<uint32>(120, std::max<uint32>(2, GetConfigUInt32("AiPlayerbot.LLMGenerationTimeout", 60)));
    nativeModeMaxResponseBytes = std::min<uint32>(262144, std::max<uint32>(4096, GetConfigUInt32("AzerothFriend.NativeMode.MaxResponseBytes", 65536)));
    nativeModePlanIntervalSeconds = std::min<uint32>(300, std::max<uint32>(5, GetConfigUInt32("AzerothFriend.NativeMode.PlanIntervalSeconds", 30)));
    nativeModeMaxPlanSteps = std::min<uint32>(5, std::max<uint32>(1, GetConfigUInt32("AzerothFriend.NativeMode.MaxPlanSteps", 3)));

    npcInteractApproachDistance = std::min(3.0f, std::max(1.0f, GetConfigFloat("AzerothFriend.NpcInteract.ApproachDistance", 2.2f)));
    npcInteractHoldSeconds = std::min<uint32>(60, GetConfigUInt32("AzerothFriend.NpcInteract.HoldSeconds", 12));
    npcInteractApproachTimeoutSeconds = std::min<uint32>(60, std::max<uint32>(5, GetConfigUInt32("AzerothFriend.NpcInteract.ApproachTimeoutSeconds", 20)));

    AF_LOG_INFO("[AzerothFriend] Configuration loaded (Enabled: {}, StorageMode: {}, Controlled bots: {} (max: {}), Primary: '{}')",
                enable ? "Yes" : "No", storageMode == 1 ? "RAM" : "SQL", controlledBots.size(), maxControlledBots, GetPrimaryBotName());
}

std::string AzerothFriendConfig::GetPrimaryBotName() const
{
    return !controlledBots.empty() ? controlledBots.front() : "Friendbot";
}

bool AzerothFriendConfig::IsBotControlled(std::string const& botName) const
{
    if (botName.empty())
        return false;

    for (auto const& name : controlledBots)
    {
        if (strcasecmp(name.c_str(), botName.c_str()) == 0)
            return true;
    }

    if (sAFLiveState)
    {
        for (auto const& rec : sAFLiveState->GetControlledBots())
        {
            if (strcasecmp(rec.botName.c_str(), botName.c_str()) == 0)
                return true;
        }
    }

    return false;
}

bool AzerothFriendConfig::IsAutonomyMode(std::string const& mode) const
{
    if (autonomyModes.empty())
        return true;

    std::stringstream ss(autonomyModes);
    std::string item;
    while (std::getline(ss, item, ','))
    {
        item.erase(item.begin(), std::find_if(item.begin(), item.end(), [](unsigned char ch) { return !std::isspace(ch); }));
        item.erase(std::find_if(item.rbegin(), item.rend(), [](unsigned char ch) { return !std::isspace(ch); }).base(), item.end());
        if (!item.empty() && strcasecmp(item.c_str(), mode.c_str()) == 0)
            return true;
    }
    return false;
}

uint32 AzerothFriendConfig::GetThinkingCadenceSeconds() const
{
    if (thinkingCadence == "low")
        return 20;
    if (thinkingCadence == "high")
        return 4;
    return 10;
}

void AzerothFriendConfig::SetThinkingCadence(std::string const& cadence)
{
    std::string c = cadence;
    std::transform(c.begin(), c.end(), c.begin(), ::tolower);
    if (c == "low" || c == "normal" || c == "high")
        thinkingCadence = c;
}
