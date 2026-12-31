#include "AzerothFriendConfig.h"
#include "AzerothFriendAiMmoBridge.h"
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
    debugPromptTrace = GetConfigBool("AzerothFriend.Debug.PromptTrace", true);
    tickIntervalMs = GetConfigUInt32("AzerothFriend.TickIntervalMs", 500);

    maxControlledBots = GetConfigUInt32("AzerothFriend.ControlledBots.MaxCount", 1);
    if (maxControlledBots == 1 && GetConfigUInt32("AzerothFriend.MaxControlledBots", 0) > 0)
        maxControlledBots = GetConfigUInt32("AzerothFriend.MaxControlledBots", 1);

    controlledBots.clear();
    std::string botsStr = TrimConfigValue(GetConfigString("AzerothFriend.ControlledBots", "Friendbot,Ollamatest"));
    std::stringstream ss(botsStr);
    std::string item;
    while (std::getline(ss, item, ','))
    {
        item = TrimConfigValue(item);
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
    leaseStrategyMode = TrimConfigValue(GetConfigString("AzerothFriend.Control.Lease.StrategyMode", "suspend"));
    leaseRefreshSeconds = std::max<uint32>(5, GetConfigUInt32("AzerothFriend.Control.Lease.RefreshSeconds", 20));

    actionStepTimeoutSeconds = std::max<uint32>(3, GetConfigUInt32("AzerothFriend.ActionStep.TimeoutSeconds", 12));
    actionStepRetries = GetConfigUInt32("AzerothFriend.ActionStep.RetryCount", 1);

    actionQueueEnable = GetConfigBool("AzerothFriend.ActionQueue.Enable", true);
    actionQueuePollMs = std::max<uint32>(500, GetConfigUInt32("AzerothFriend.ActionQueue.PollIntervalMs", 1000));
    actionQueueMaxInFlight = std::min<uint32>(16, std::max<uint32>(1, GetConfigUInt32("AzerothFriend.ActionQueue.MaxInFlight", 4)));

    rawPassthroughEnable = GetConfigBool("AzerothFriend.PlayerbotActions.AllowRawPassthrough", false);
    deniedActions = TrimConfigValue(GetConfigString("AzerothFriend.PlayerbotActions.Denylist",
        "logout,reset,leave,uninvite,destroy,cheat,repop,teleport,guild remove,guild demote,guild leave,wipe,bg join,bg leave,lfg leave,self resurrect"));
    deniedCommands = TrimConfigValue(GetConfigString("AzerothFriend.PlayerbotActions.DeniedCommands",
        "logout,reset,leave,destroy,cheat,repop,teleport,uninvite,wipe,debug,cdebug,cs,guild remove,guild demote,guild leave"));
    botApiEnable = GetConfigBool("AzerothFriend.BotApi.Enable", true);
    botApiOwnerTierEnable = GetConfigBool("AzerothFriend.BotApi.OwnerTierEnable", true);
    botApiNativeDiscoveryEnable = GetConfigBool("AzerothFriend.BotApi.NativeDiscoveryEnable", true);

    sayFallback = GetConfigBool("AzerothFriend.Chat.SayFallback", false);
    sayFallbackChannel = TrimConfigValue(GetConfigString("AzerothFriend.Chat.SayFallbackChannel", "party"));

    autonomyEnable = GetConfigBool("AzerothFriend.Autonomy.Enable", true);
    autonomyFreeRoam = GetConfigBool("AzerothFriend.Autonomy.FreeRoam", true);
    autonomyTickSeconds = std::max<uint32>(3, GetConfigUInt32("AzerothFriend.Autonomy.TickSeconds", 5));
    thinkingCadence = TrimConfigValue(GetConfigString("AzerothFriend.Autonomy.ThinkingCadence", "medium"));
    std::transform(thinkingCadence.begin(), thinkingCadence.end(), thinkingCadence.begin(), ::tolower);
    if (thinkingCadence == "normal")
        thinkingCadence = "medium";
    if (thinkingCadence != "low" && thinkingCadence != "medium" && thinkingCadence != "high")
        thinkingCadence = "medium";
    autonomyModes = TrimConfigValue(GetConfigString("AzerothFriend.Autonomy.Modes", "companion,guard,autonomous"));
    autonomyLootRadius = GetConfigUInt32("AzerothFriend.Autonomy.LootRadius", 20);
    autonomyHealthPct = GetConfigUInt32("AzerothFriend.Autonomy.HealthPct", 40);
    autonomyCombatTicks = GetConfigBool("AzerothFriend.Autonomy.CombatTicks", false);

    multiActionPlanEnable = GetConfigBool("AzerothFriend.MultiActionPlan.Enable", true);
    multiActionPlanMaxSteps = GetConfigUInt32("AzerothFriend.MultiActionPlan.MaxSteps", 5);
    sessionContextReuseEnable = GetConfigBool("AzerothFriend.SessionContextReuse.Enable", true);

    liveStateEnable = false;
    liveStateShadowMode = false;
    liveStateHost = "127.0.0.1";
    liveStatePort = 8377;
    liveStateSecret.clear();
    liveStateHeartbeatSeconds = 2;
    liveStateFrameCapBytes = 256 * 1024;
    liveStatePublishIntervalMs = 250;
    liveStateQueueLimit = 1024;
    liveStateRequireFresh = true;

    contextCompactEnable = GetConfigBool("AzerothFriend.Context.Compact.Enable", true);
    contextTargetInputTokens = GetConfigUInt32("AzerothFriend.Context.TargetInputTokens", 2000);
    contextMaxInputTokens = std::max<uint32>(contextTargetInputTokens, GetConfigUInt32("AzerothFriend.Context.MaxInputTokens", 3500));
    summaryIntervalSeconds = GetConfigUInt32("AzerothFriend.Summary.IntervalSeconds", 60);
    sqlCompatibilityMode = false;
    cacheBotRefreshSeconds = std::max<uint32>(1, GetConfigUInt32("AzerothFriend.Cache.BotRefreshSeconds", 15));
    environmentCheckpointSeconds = std::max<uint32>(1, GetConfigUInt32("AzerothFriend.Environment.CheckpointSeconds", 60));
    telemetryCheckpointSeconds = GetConfigUInt32("AzerothFriend.Telemetry.CheckpointSeconds", 10);
    diagnosticRetentionDays = GetConfigUInt32("AzerothFriend.Diagnostics.RetentionDays", 7);
    rolloutStage = std::min<uint32>(4, std::max<uint32>(1, GetConfigUInt32("AzerothFriend.Rollout.Stage", 3)));

    defaultChannel = TrimConfigValue(GetConfigString("AzerothFriend.Chat.DefaultChannel", "party"));

    combatReflexes = GetConfigBool("AzerothFriend.DualMind.CombatReflexes", true);
    emergencyThresholdPct = GetConfigUInt32("AzerothFriend.DualMind.EmergencyThresholdPct", 20);

    stuckDetectionEnable = GetConfigBool("AzerothFriend.StuckDetection.Enable", true);
    stuckTimeoutSeconds = GetConfigUInt32("AzerothFriend.StuckDetection.TimeoutSeconds", 4);
    stuckStrategy = TrimConfigValue(GetConfigString("AzerothFriend.StuckDetection.Strategy", "jump_repath_teleport"));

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

    std::string friendProvider = TrimConfigValue(GetConfigString("AzerothFriend.LLM.Provider", ""));
    std::transform(friendProvider.begin(), friendProvider.end(), friendProvider.begin(), ::tolower);
    std::string const friendUrl = NormalizeProviderEndpoint(TrimConfigValue(GetConfigString("AzerothFriend.LLM.BaseUrl", "")));
    std::string const botUrl = NormalizeProviderEndpoint(TrimConfigValue(GetConfigString("AiPlayerbot.LLMApiEndpoint", "")));
    std::string const friendKey = TrimConfigValue(GetConfigString("AzerothFriend.LLM.ApiKey", ""));
    bool const explicitFriendKey = !IsPlaceholderApiKey(friendKey);

    std::string const kDefaultOpenAiUrl = "https://api.openai.com/v1/chat/completions";
    bool const isDefaultShippedOpenAiUrl = friendUrl.empty() || friendUrl == kDefaultOpenAiUrl;

    nativeModeProviderUrl = friendUrl;
    if (friendProvider == "ollama" && isDefaultShippedOpenAiUrl)
        nativeModeProviderUrl = "http://localhost:11434/v1/chat/completions";
    else if (friendProvider == "openrouter" && isDefaultShippedOpenAiUrl)
        nativeModeProviderUrl = "https://openrouter.ai/api/v1/chat/completions";
    else if (nativeModeProviderUrl.empty() ||
             (!explicitFriendKey && (friendProvider.empty() || friendProvider == "openai") &&
              isDefaultShippedOpenAiUrl && !botUrl.empty()))
        nativeModeProviderUrl = !botUrl.empty() ? botUrl : kDefaultOpenAiUrl;

    std::string const friendModel = TrimConfigValue(GetConfigString("AzerothFriend.LLM.Model", ""));
    std::string const voicesModel = TrimConfigValue(GetConfigString("AzerothVoices.Model", ""));
    bool const isDefaultShippedModel = friendModel.empty() || friendModel == "gpt-4o-mini";
    if (!friendModel.empty() && (!isDefaultShippedModel || explicitFriendKey || voicesModel.empty()))
        nativeModeModel = friendModel;
    else if (!voicesModel.empty())
        nativeModeModel = voicesModel;
    else
        nativeModeModel = "gpt-4o-mini";

    std::string const botKey = TrimConfigValue(GetConfigString("AiPlayerbot.LLMApiKey", ""));
    nativeModeApiKey.clear();
    if (explicitFriendKey)
        nativeModeApiKey = friendKey;
    else if (nativeModeProviderUrl == botUrl && !IsPlaceholderApiKey(botKey))
        nativeModeApiKey = botKey;
    else if (nativeModeProviderUrl == kDefaultOpenAiUrl ||
             nativeModeProviderUrl == "https://api.openai.com/v1/responses")
        nativeModeApiKey = "env:OPENAI_API_KEY";

    nativeModeCaCertFile = TrimConfigValue(GetConfigString("AzerothVoices.CACertFile", ""));
    nativeModeAllowInsecureLocalHttp = GetConfigBool("AzerothVoices.AllowLocalHttp", true);
    nativeModeAllowedHttpHosts = TrimConfigValue(GetConfigString("AzerothVoices.AllowedHttpHosts", ""));
    nativeModeConnectTimeoutSeconds = std::min<uint32>(60, std::max<uint32>(1, GetConfigUInt32("AzerothVoices.ConnectTimeoutSeconds", 10)));
    nativeModeRequestTimeoutSeconds = std::min<uint32>(120, std::max<uint32>(2,
        GetConfigUInt32("AzerothFriend.NativeMode.RequestTimeoutSeconds",
            GetConfigUInt32("AiPlayerbot.LLMGenerationTimeout", 60))));
    nativeModeMaxResponseBytes = std::min<uint32>(262144, std::max<uint32>(4096, GetConfigUInt32("AzerothFriend.NativeMode.MaxResponseBytes", 65536)));
    nativeModePlanIntervalSeconds = std::min<uint32>(300, std::max<uint32>(5, GetConfigUInt32("AzerothFriend.NativeMode.PlanIntervalSeconds", 30)));
    nativeModeMaxPlanSteps = std::min<uint32>(5, std::max<uint32>(1, GetConfigUInt32("AzerothFriend.NativeMode.MaxPlanSteps", 3)));

    auto loadBracket = [&](char const* prefix, ThinkingBracketProfile& out, ThinkingBracketProfile const& def)
    {
        out.bracket = def.bracket;
        out.cadenceSeconds = std::max<uint32>(2, GetConfigUInt32((std::string(prefix) + ".CadenceSeconds").c_str(), def.cadenceSeconds));
        out.planIntervalSeconds = std::max<uint32>(1, GetConfigUInt32((std::string(prefix) + ".PlanIntervalSeconds").c_str(), def.planIntervalSeconds));
        out.autonomyTickSeconds = std::max<uint32>(2, GetConfigUInt32((std::string(prefix) + ".AutonomyTickSeconds").c_str(), def.autonomyTickSeconds));
        out.telemetryIntervalSeconds = std::max<uint32>(1, GetConfigUInt32((std::string(prefix) + ".TelemetryIntervalSeconds").c_str(), def.telemetryIntervalSeconds));
        out.maxTokens = std::min<uint32>(4096, std::max<uint32>(128, GetConfigUInt32((std::string(prefix) + ".MaxTokens").c_str(), def.maxTokens)));
        out.maxPlanSteps = std::min<uint32>(5, std::max<uint32>(1, GetConfigUInt32((std::string(prefix) + ".MaxPlanSteps").c_str(), def.maxPlanSteps)));
        out.maxVisibleEntities = std::min<uint32>(40, std::max<uint32>(4, GetConfigUInt32((std::string(prefix) + ".MaxVisibleEntities").c_str(), def.maxVisibleEntities)));
        out.maxQuests = std::min<uint32>(12, std::max<uint32>(1, GetConfigUInt32((std::string(prefix) + ".MaxQuests").c_str(), def.maxQuests)));
        out.maxMemoryEntries = std::min<uint32>(24, std::max<uint32>(3, GetConfigUInt32((std::string(prefix) + ".MaxMemoryEntries").c_str(), def.maxMemoryEntries)));
        out.proactiveCooldownSeconds = std::max<uint32>(15, GetConfigUInt32((std::string(prefix) + ".ProactiveCooldownSeconds").c_str(), def.proactiveCooldownSeconds));
        out.townDiscoveryCooldownSeconds = std::max<uint32>(5, GetConfigUInt32((std::string(prefix) + ".TownDiscoveryCooldownSeconds").c_str(), def.townDiscoveryCooldownSeconds));
        out.reasoningEffort = TrimConfigValue(GetConfigString((std::string(prefix) + ".ReasoningEffort").c_str(), def.reasoningEffort));
        std::transform(out.reasoningEffort.begin(), out.reasoningEffort.end(), out.reasoningEffort.begin(), ::tolower);
    };

    loadBracket("AzerothFriend.Thinking.Low", thinkingLow,
        ThinkingBracketProfile{ "low", 24, 12, 12, 6, 320, 2, 8, 3, 6, 180, 60, "low" });
    loadBracket("AzerothFriend.Thinking.Medium", thinkingMedium,
        ThinkingBracketProfile{ "medium", 10, 6, 6, 3, 650, 4, 16, 6, 12, 90, 25, "medium" });
    loadBracket("AzerothFriend.Thinking.High", thinkingHigh,
        ThinkingBracketProfile{ "high", 4, 3, 3, 2, 1200, 5, 24, 8, 16, 45, 12, "high" });

    npcInteractApproachDistance = std::min(3.0f, std::max(1.0f, GetConfigFloat("AzerothFriend.NpcInteract.ApproachDistance", 2.2f)));
    npcInteractHoldSeconds = std::min<uint32>(60, GetConfigUInt32("AzerothFriend.NpcInteract.HoldSeconds", 12));
    npcInteractApproachTimeoutSeconds = std::min<uint32>(60, std::max<uint32>(5, GetConfigUInt32("AzerothFriend.NpcInteract.ApproachTimeoutSeconds", 20)));

    // AI-MMO Best-of-Both-Worlds additive config (defaults match conf.dist).
    {
        auto& rt = AzerothFriend::AiMmo::AiMmoBridgeRuntime::Instance();
        auto& flags = rt.Flags();
        flags.Set("enable", GetConfigBool("AzerothFriend.AiMmo.Enable", true));
        flags.Set("drive_arbitration", GetConfigBool("AzerothFriend.AiMmo.DriveArbitration", false));
        flags.Set("emergent_twinks", GetConfigBool("AzerothFriend.AiMmo.EmergentTwinks", false));
        flags.Set("chat_guard", GetConfigBool("AzerothFriend.AiMmo.ChatGuard.Enable", true));
        flags.Set("overnight_chat", GetConfigBool("AzerothFriend.AiMmo.ChatGuard.OvernightChat", false));
        flags.Set("event_driven_replan", GetConfigBool("AzerothFriend.AiMmo.EventDrivenReplan", true));
        flags.Set("zero_token_fast_paths", GetConfigBool("AzerothFriend.AiMmo.ZeroTokenFastPaths", true));
        flags.Set("prompt_prefix_caching", GetConfigBool("AzerothFriend.AiMmo.PromptPrefixCaching", true));
        flags.Set("two_tier_models", GetConfigBool("AzerothFriend.AiMmo.TwoTierModels.Enable", true));
        flags.Set("allow_ownerless_autonomy", GetConfigBool("AzerothFriend.AiMmo.AllowOwnerlessAutonomy", false));
        flags.Set("voice_bridge", GetConfigBool("AzerothFriend.AiMmo.VoiceBridge.Enable", false));
        flags.Set("companion_diary", GetConfigBool("AzerothFriend.AiMmo.Diary.Enable", true));
        flags.Set("memory_condensation", GetConfigBool("AzerothFriend.AiMmo.Diary.MemoryCondensation", true));
        flags.Set("tool_calls", GetConfigBool("AzerothFriend.AiMmo.ToolCalls.Enable", true));

        uint32 const toolCooldownSec = GetConfigUInt32("AzerothFriend.AiMmo.ToolCalls.CooldownSeconds", 30);
        rt.Tools().SetCooldownMs(static_cast<uint64_t>(toolCooldownSec) * 1000ULL);

        uint32 const perBotHourlyCalls = GetConfigUInt32("AzerothFriend.AiMmo.Budget.PerBotHourlyCalls", 30);
        uint32 const perPlayerHourlyCalls = GetConfigUInt32("AzerothFriend.AiMmo.Budget.PerPlayerHourlyCalls", 60);
        rt.Quotas().SetLimits(perBotHourlyCalls, perPlayerHourlyCalls);

        std::string const fastModel = TrimConfigValue(GetConfigString("AzerothFriend.AiMmo.TwoTierModels.FastModel", ""));
        std::string const reasoningModel = TrimConfigValue(GetConfigString("AzerothFriend.AiMmo.TwoTierModels.ReasoningModel", ""));
        rt.SetTwoTierModels(fastModel, reasoningModel);

        AzerothFriend::AiMmo::AiMmoRuntimeOptions opt = rt.GetOptions();
        opt.globalChatCooldownMs = GetConfigUInt32("AzerothFriend.AiMmo.ChatGuard.GlobalCooldownMs", 22000);
        opt.zoneChatCooldownMs = GetConfigUInt32("AzerothFriend.AiMmo.ChatGuard.ZoneCooldownMs", 20000);
        opt.botPublicCooldownMs = GetConfigUInt32("AzerothFriend.AiMmo.ChatGuard.BotPublicCooldownMs", 300000);
        opt.botReplyCooldownMs = GetConfigUInt32("AzerothFriend.AiMmo.ChatGuard.BotReplyCooldownMs", 40000);
        opt.maxReplyChainDepth = GetConfigUInt32("AzerothFriend.AiMmo.ChatGuard.MaxReplyChainDepth", 2);
        opt.dailyBudgetUsd = static_cast<double>(GetConfigFloat("AzerothFriend.AiMmo.Budget.DailyCapUsd", 0.0f));
        opt.interactiveReserveFraction = static_cast<double>(GetConfigFloat("AzerothFriend.AiMmo.Budget.InteractiveReserveFraction", 0.10f));
        opt.maxPricingBiasPct = static_cast<int32_t>(GetConfigUInt32("AzerothFriend.AiMmo.Market.MaxBiasPct", 28));
        opt.routerMode = TrimConfigValue(GetConfigString("AzerothFriend.AiMmo.Router.Mode", "local_drive"));
        opt.routerUrl = TrimConfigValue(GetConfigString("AzerothFriend.AiMmo.Router.Url", "http://127.0.0.1:8787"));
        opt.tokenEnvVar = TrimConfigValue(GetConfigString("AzerothFriend.AiMmo.Router.TokenEnvVar", "AIMMO_SIDECAR_TOKEN"));
        opt.timeoutMs = GetConfigUInt32("AzerothFriend.AiMmo.Router.TimeoutMs", 450);
        opt.minConfidence = static_cast<double>(GetConfigFloat("AzerothFriend.AiMmo.Router.MinConfidence", 0.70f));
        rt.SetOptions(opt);

        uint32 const cbBaseBackoffMs = GetConfigUInt32("AzerothFriend.AiMmo.CircuitBreaker.BaseBackoffMs", 30000);
        uint32 const cbMaxBackoffMs = GetConfigUInt32("AzerothFriend.AiMmo.CircuitBreaker.MaxBackoffMs", 900000);
        rt.Budget().SetBackoffConfig(static_cast<uint64_t>(cbBaseBackoffMs), static_cast<uint64_t>(cbMaxBackoffMs));

        double const ewmaAlpha = static_cast<double>(GetConfigFloat("AzerothFriend.AiMmo.Market.EwmaAlpha", 0.25f));
        double const ewmaDecay = static_cast<double>(GetConfigFloat("AzerothFriend.AiMmo.Market.EwmaDecay", 0.70f));
        rt.SetMarketConfig(ewmaAlpha, ewmaDecay, static_cast<double>(opt.maxPricingBiasPct));

        AzerothFriend::AiMmo::RuntimeModeConfig modeCfg;
        modeCfg.globalMode = AzerothFriend::AiMmo::ParseBackendMode(
            TrimConfigValue(GetConfigString("AzerothFriend.RuntimeMode", "native")));
        modeCfg.llmPlanning = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.LlmPlanning", "inherit")));
        modeCfg.v3Decide = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.V3Decide", "inherit")));
        modeCfg.budgetLedger = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.BudgetLedger", "inherit")));
        modeCfg.circuitBreaker = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.CircuitBreaker", "inherit")));
        modeCfg.chatGuard = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.ChatGuard", "inherit")));
        modeCfg.marketEwma = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.MarketEwma", "inherit")));
        modeCfg.drives = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.Drives", "inherit")));
        modeCfg.worldOrchestrator = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.WorldOrchestrator", "inherit")));
        modeCfg.eventLogs = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.EventLogs", "inherit")));
        modeCfg.whisperPrivacy = AzerothFriend::AiMmo::ParseSubsystemBackend(
            TrimConfigValue(GetConfigString("AzerothFriend.Mode.WhisperPrivacy", "inherit")));
        rt.SetModeConfig(modeCfg);
    }

    AF_LOG_INFO("[AzerothFriend] Configuration loaded (Enabled: {}, RuntimeMode: {}, StorageMode: {}, Controlled bots: {} (max: {}), Primary: '{}')",
                enable ? "Yes" : "No",
                AzerothFriend::AiMmo::BackendModeToString(AzerothFriend::AiMmo::AiMmoBridgeRuntime::Instance().GetModeConfig().globalMode),
                storageMode == 1 ? "RAM" : "SQL",
                controlledBots.size(),
                maxControlledBots,
                GetPrimaryBotName());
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
        item = TrimConfigValue(item);
        if (!item.empty() && strcasecmp(item.c_str(), mode.c_str()) == 0)
            return true;
    }
    return false;
}

uint32 AzerothFriendConfig::GetThinkingCadenceSeconds() const
{
    return GetThinkingProfile().cadenceSeconds;
}

AzerothFriendConfig::ThinkingBracketProfile const& AzerothFriendConfig::GetThinkingProfile() const
{
    if (thinkingCadence == "low")
        return thinkingLow;
    if (thinkingCadence == "high")
        return thinkingHigh;
    return thinkingMedium;
}

void AzerothFriendConfig::SetThinkingCadence(std::string const& cadence)
{
    std::string c = cadence;
    std::transform(c.begin(), c.end(), c.begin(), ::tolower);
    if (c == "normal")
        c = "medium";
    if (c == "low" || c == "medium" || c == "high")
        thinkingCadence = c;
}
