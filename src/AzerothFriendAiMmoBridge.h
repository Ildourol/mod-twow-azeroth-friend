/*
 * Copyright (C) 2026 mod-twow-azeroth-friend contributors
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * Clean-room additive AI MMO bridge primitives.
 * Pure C++17 standard library only: zero VMaNGOS, core, or Playerbot headers.
 */

#ifndef AZEROTH_FRIEND_AI_MMO_BRIDGE_H
#define AZEROTH_FRIEND_AI_MMO_BRIDGE_H

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace AzerothFriend
{
namespace AiMmo
{

// ---------------------------------------------------------------------------
// Drive model & synthetic life-arc profiling
// ---------------------------------------------------------------------------

struct DriveVector
{
    float progression = 0.0f;
    float wealth = 0.0f;
    float pvp = 0.0f;
    float pveGroup = 0.0f;
    float socialGuild = 0.0f;
    float chillExplore = 0.0f;
};

enum class LifeArc : uint8_t
{
    Leveling = 0,
    PvpTwink = 1,
    DungeonRunner = 2,
    Merchant = 3,
    Socialite = 4,
    Explorer = 5,
    EndgameRaider = 6,
    Idle = 7
};

const char* LifeArcToString(LifeArc arc) noexcept;

struct SyntheticProfile
{
    uint64_t botGuid = 0;
    uint32_t seedRoleHint = 0;
    uint32_t activeStartMinuteUtc = 0;
    uint32_t activeDurationMinutes = 0;
    uint32_t twinkBracket = 0; // 0 = not twinking, else 19/29/39/49
    LifeArc lifeArc = LifeArc::Leveling;
    DriveVector initialDrives{};
};

// Deterministic SplitMix64 PRNG step. Mutates state and returns next 64-bit value.
uint64_t SplitMix64(uint64_t& state) noexcept;

// Generates deterministic initial drives for a bot GUID and optional role hint.
DriveVector InitialDrivesFor(uint64_t botGuid, uint32_t roleHint = 0) noexcept;

// Clamps finite non-negative components and normalizes so sum == 1.0f.
// Falls back to uniform weights if all components are non-positive or non-finite.
void NormalizeDrives(DriveVector& drives) noexcept;

// Applies a signed delta scaled by learningRate, clamps to floor, and renormalizes.
void ApplyOutcome(DriveVector& drives, const DriveVector& delta, float learningRate = 0.15f) noexcept;

// Returns desired twink bracket (19, 29, 39, 49) or 0 if not targeting twinking.
uint32_t DesiredTwinkBracket(uint32_t level, const DriveVector& drives) noexcept;

// Decides whether a bot parked in a twink bracket should graduate and resume leveling.
bool ShouldGraduateTwink(uint32_t bracket, uint32_t matchesPlayed, float pvpDrive, uint64_t botGuid) noexcept;

// Derives the dominant LifeArc from current drives, level, and optional twink bracket.
LifeArc DeriveLifeArc(const DriveVector& drives, uint32_t level, uint32_t twinkBracket = 0) noexcept;

// Builds a deterministic synthetic profile including active schedule and initial drives.
SyntheticProfile BuildSyntheticProfile(uint64_t botGuid, uint32_t level = 1, uint32_t roleHint = 0) noexcept;

// Checks whether utcMinuteOfDay [0, 1439] falls inside the profile's active window (handles midnight wrap).
bool IsWithinActiveSchedule(const SyntheticProfile& profile, uint32_t utcMinuteOfDay) noexcept;

// ---------------------------------------------------------------------------
// Permit replay protection ring (1,024 IDs, 5,000 ms TTL)
// ---------------------------------------------------------------------------

class PermitReplayRing
{
public:
    static constexpr std::size_t kCapacity = 1024;
    static constexpr uint64_t kDefaultTtlMs = 5000;

    explicit PermitReplayRing(uint64_t ttlMs = kDefaultTtlMs) noexcept;

    // Returns true if decisionId is accepted (non-zero and not seen within TTL).
    // Returns false for decisionId == 0 or replays within the TTL window.
    bool TryAccept(uint64_t decisionId, uint64_t nowMs);

    void Clear();

    std::size_t Size() const noexcept;
    uint64_t TtlMs() const noexcept { return m_ttlMs; }

private:
    struct Entry
    {
        uint64_t decisionId = 0;
        uint64_t timestampMs = 0;
        bool occupied = false;
    };

    uint64_t m_ttlMs = kDefaultTtlMs;
    std::size_t m_cursor = 0;
    std::size_t m_count = 0;
    std::array<Entry, kCapacity> m_ring{};
    std::unordered_map<uint64_t, uint64_t> m_lastSeenMs;
};

// ---------------------------------------------------------------------------
// Indeterminate activity guard
// ---------------------------------------------------------------------------

class IndeterminateActivityGuard
{
public:
    void MarkIndeterminate(uint64_t botGuid, uint64_t activityId, uint64_t nowMs);
    bool IsBlocked(uint64_t botGuid, uint64_t activityId) const;
    bool Reconcile(uint64_t botGuid, uint64_t activityId);
    std::size_t BlockedCountForBot(uint64_t botGuid) const;
    std::size_t TotalBlockedCount() const noexcept;
    void Clear();

private:
    struct ActivityKey
    {
        uint64_t botGuid = 0;
        uint64_t activityId = 0;

        bool operator==(const ActivityKey& other) const noexcept
        {
            return botGuid == other.botGuid && activityId == other.activityId;
        }
    };

    struct ActivityKeyHash
    {
        std::size_t operator()(const ActivityKey& key) const noexcept;
    };

    std::unordered_map<ActivityKey, uint64_t, ActivityKeyHash> m_blockedSinceMs;
};

// ---------------------------------------------------------------------------
// Per-bot episodic receipt FIFO ring (last 6 receipts)
// ---------------------------------------------------------------------------

struct EpisodicReceipt
{
    uint64_t bootNonce = 0;
    uint64_t generation = 0;
    uint64_t activityId = 0;
    std::string adapter;
    bool ok = false;
    bool indeterminate = false;
    std::string note;
    uint64_t timestampMs = 0;
};

class EpisodicReceiptRing
{
public:
    static constexpr std::size_t kMaxPerBot = 6;

    void Push(uint64_t botGuid, EpisodicReceipt receipt);
    std::vector<EpisodicReceipt> GetForBot(uint64_t botGuid) const;
    bool GetLatestForBot(uint64_t botGuid, EpisodicReceipt& out) const;
    std::size_t CountForBot(uint64_t botGuid) const;
    void ClearBot(uint64_t botGuid);
    void Clear();

private:
    std::unordered_map<uint64_t, std::deque<EpisodicReceipt>> m_receipts;
};

// ---------------------------------------------------------------------------
// Audience-scoped memory filter (strict OwnerPrivate isolation)
// ---------------------------------------------------------------------------

enum class MemoryAudience : uint8_t
{
    Public = 0,
    Group = 1,
    Guild = 2,
    OwnerPrivate = 3
};

const char* MemoryAudienceToString(MemoryAudience audience) noexcept;

struct MemoryEntry
{
    uint64_t id = 0;
    uint64_t ownerBotGuid = 0;
    uint64_t peerGuid = 0;
    uint64_t timestampMs = 0;
    MemoryAudience audience = MemoryAudience::Public;
    bool selfOriginated = false;
    std::string summary;
};

class AudienceMemoryFilter
{
public:
    // Stores a memory entry. Strictly rejects self-originated OwnerPrivate entries.
    // Returns true if stored, false if rejected.
    bool Add(MemoryEntry entry);

    // Queries memories for ownerBotGuid visible to requestedAudience / peerGuid.
    // OwnerPrivate entries are ONLY returned when requestedAudience == OwnerPrivate
    // AND entry.peerGuid == peerGuid (with peerGuid != 0).
    std::vector<MemoryEntry> Query(uint64_t ownerBotGuid,
                                   MemoryAudience requestedAudience,
                                   uint64_t peerGuid,
                                   std::size_t maxResults = 32) const;

    std::size_t CountForBot(uint64_t ownerBotGuid) const;
    void ClearBot(uint64_t ownerBotGuid);
    void Clear();

private:
    static constexpr std::size_t kMaxEntriesPerBot = 128;
    std::unordered_map<uint64_t, std::deque<MemoryEntry>> m_entries;
};

// ---------------------------------------------------------------------------
// Chat safety & pacing guard
// ---------------------------------------------------------------------------

struct ChatGuardConfig
{
    uint64_t globalCooldownMs = 2500;
    uint64_t zoneCooldownMs = 6000;
    uint64_t botCooldownMs = 12000;
    uint64_t dedupWindowMs = 60000;
    uint64_t echoSuppressWindowMs = 3000;
    uint32_t maxReplyChainDepth = 2;
    uint32_t overnightStartHourUtc = 1; // [1, 7)
    uint32_t overnightEndHourUtc = 7;
    std::size_t maxFoldedBytes = 192;
};

struct ChatCandidate
{
    uint64_t botGuid = 0;
    uint32_t zoneId = 0;
    uint64_t nowMs = 0;
    uint32_t utcHour = 12;
    uint32_t humansOnline = 0;
    uint32_t replyChainDepth = 0;
    bool syntheticOrigin = false;
    bool isDirectHumanReply = false;
    std::string text;
};

enum class ChatDecision : uint8_t
{
    Allow = 0,
    RejectEmpty = 1,
    RejectReadyCheckNoise = 2,
    RejectOvernightGate = 3,
    RejectReplyDepth = 4,
    RejectGlobalCooldown = 5,
    RejectZoneCooldown = 6,
    RejectBotCooldown = 7,
    RejectEchoSuppressed = 8,
    RejectDuplicate = 9
};

const char* ChatDecisionToString(ChatDecision decision) noexcept;

class ChatGuard
{
public:
    explicit ChatGuard(ChatGuardConfig config = {}) noexcept;

    void SetConfig(ChatGuardConfig config) noexcept;
    ChatGuardConfig GetConfig() const noexcept { return m_config; }

    // 64-bit FNV-1a hash of text.
    static uint64_t Fnv1aHash64(std::string_view text) noexcept;

    // UTF-8 safe case folding (ASCII A-Z -> a-z), whitespace collapsing, and truncation
    // that never splits a multi-byte UTF-8 code point.
    static std::string FoldUtf8Safe(std::string_view input, std::size_t maxBytes = 192);

    // Detects common ready-check / bag / consumable inventory noise lines.
    static bool IsReadyCheckInventoryNoise(std::string_view foldedText);

    // Evaluates whether a candidate chat message should be sent. If allowed, updates internal state.
    ChatDecision EvaluateAndRecord(const ChatCandidate& candidate);

    // Records a synthetic outbound echo fingerprint for 3s suppression.
    void RecordSyntheticEcho(uint64_t botGuid, std::string_view text, uint64_t nowMs);

    void Clear();

private:
    ChatGuardConfig m_config{};
    uint64_t m_lastGlobalMs = 0;
    bool m_hasGlobal = false;
    std::unordered_map<uint32_t, uint64_t> m_lastZoneMs;
    std::unordered_map<uint64_t, uint64_t> m_lastBotMs;
    std::unordered_map<uint64_t, uint64_t> m_recentHashesMs;
    std::unordered_map<uint64_t, uint64_t> m_recentSyntheticEchoMs;
};

// ---------------------------------------------------------------------------
// EWMA market bias tracker (alpha = 0.25, reversion = 0.7, clamp [-28, +28])
// ---------------------------------------------------------------------------

class EwmaMarketBias
{
public:
    static constexpr double kAlpha = 0.25;
    static constexpr double kMeanReversion = 0.7;
    static constexpr double kMinBias = -28.0;
    static constexpr double kMaxBias = 28.0;

    // Records a market observation. Strictly ignores AHBot listings for player telemetry.
    // Returns true if the observation updated the item bias.
    void SetConfig(double alpha, double meanReversion, double maxBiasPct) noexcept;
    bool Observe(uint32_t itemId, double percentDeltaFromBaseline, bool sellerIsAhBot);

    // Applies one mean-reversion step toward 0 (multiplies by configured meanReversion).
    void RevertItem(uint32_t itemId);
    void RevertAll();

    double GetBias(uint32_t itemId) const;
    std::vector<std::pair<uint32_t, double>> SnapshotAll() const;
    void ImportItem(uint32_t itemId, double bias);
    std::size_t TrackedItemCount() const noexcept;
    double MeanAbsoluteBias() const noexcept;
    void Clear();

private:
    double m_alpha = kAlpha;
    double m_meanReversion = kMeanReversion;
    double m_maxBias = kMaxBias;
    std::unordered_map<uint32_t, double> m_biasByItem;
};

// ---------------------------------------------------------------------------
// Thread-safe UTC-day budget ledger & HTTP circuit breaker
// ---------------------------------------------------------------------------

struct BudgetConfig
{
    double dailyLimitUsd = 5.0;
    double interactiveReserveFraction = 0.25;
    uint64_t baseBackoffMs = 5000;
    uint64_t maxBackoffMs = 300000;
};

struct BudgetSnapshot
{
    uint32_t utcDayKey = 0; // YYYYMMDD
    double spentUsd = 0.0;
    double dailyLimitUsd = 0.0;
    double interactiveReserveFraction = 0.0;
    bool paused = false;
    bool interactiveAllowed = false;
    bool backgroundAllowed = false;
    bool circuitBreakerOpen = false;
    uint64_t breakerOpenUntilMs = 0;
    uint32_t consecutiveHttpErrors = 0;
    int lastHttpStatus = 0;
};

class BudgetLedger
{
public:
    explicit BudgetLedger(BudgetConfig config = {}) noexcept;

    // Updates daily USD limit and interactive reserve fraction (thread-safe).
    // dailyLimitUsd <= 0.0 means unlimited spend (panic pause & circuit breaker still apply).
    void SetConfig(double dailyLimitUsd, double interactiveReserveFraction) noexcept;

    // Updates HTTP circuit-breaker exponential backoff bounds in milliseconds (thread-safe).
    void SetBackoffConfig(uint64_t baseBackoffMs, uint64_t maxBackoffMs) noexcept;

    // Updates UTC day key (YYYYMMDD). Resets daily spend when day changes.
    void SetUtcDay(uint32_t utcDayKey);

    void SetPaused(bool paused);
    bool IsPaused() const noexcept;

    bool CanSpend(double estimatedUsd, bool interactive, uint64_t nowMs) const;
    bool RecordSpend(double actualUsd, uint32_t utcDayKey, bool interactive, uint64_t nowMs);

    // Handles HTTP status codes. Opens/extends exponential backoff breaker on 401/402/403/404/429/5xx.
    void RecordHttpStatus(int httpStatus, uint64_t nowMs);

    void ResetBreaker();
    void ImportState(uint32_t utcDayKey, double spentUsd);
    BudgetSnapshot Snapshot(uint64_t nowMs) const;

    static bool IsBreakerHttpStatus(int httpStatus) noexcept;

private:
    void RolloverIfNeededLocked(uint32_t utcDayKey) noexcept;
    bool CanSpendLocked(double estimatedUsd, bool interactive, uint64_t nowMs) const noexcept;

    mutable std::mutex m_mutex;
    BudgetConfig m_config{};
    uint32_t m_utcDayKey = 0;
    double m_spentUsd = 0.0;
    bool m_paused = false;
    uint32_t m_consecutiveErrors = 0;
    int m_lastHttpStatus = 0;
    uint64_t m_breakerOpenUntilMs = 0;
};

// ---------------------------------------------------------------------------
// 24-bucket hourly activity rollup ("Since You Left")
// ---------------------------------------------------------------------------

struct HourlyBucket
{
    uint64_t hourIndex = 0;
    uint32_t decisions = 0;
    uint32_t completions = 0;
    uint32_t failures = 0;
    uint32_t fallbacks = 0;
};

struct RollupTotals
{
    uint64_t decisions = 0;
    uint64_t completions = 0;
    uint64_t failures = 0;
    uint64_t fallbacks = 0;
    std::size_t activeBuckets = 0;
};

class HourlyActivityRollup
{
public:
    static constexpr std::size_t kBucketCount = 24;

    void RecordDecision(uint64_t nowMs);
    void RecordCompletion(uint64_t nowMs);
    void RecordFailure(uint64_t nowMs);
    void RecordFallback(uint64_t nowMs);

    RollupTotals Totals(uint64_t nowMs) const noexcept;
    std::array<HourlyBucket, kBucketCount> SnapshotBuckets(uint64_t nowMs) const noexcept;
    void ImportBucket(const HourlyBucket& bucket) noexcept;
    void Clear() noexcept;

private:
    HourlyBucket& BucketForLocked(uint64_t hourIndex) noexcept;

    std::array<HourlyBucket, kBucketCount> m_buckets{};
};

// ---------------------------------------------------------------------------
// Backend execution modes (per-subsystem routing)
// ---------------------------------------------------------------------------

enum class BackendMode : uint8_t
{
    Native = 0,
    Python = 1,
    Hybrid = 2,
    Local = 3
};

enum class SubsystemBackend : uint8_t
{
    Inherit = 0,
    Native = 1,
    Python = 2,
    Local = 3
};

const char* BackendModeToString(BackendMode m) noexcept;
BackendMode ParseBackendMode(std::string_view raw, BackendMode fallback = BackendMode::Native) noexcept;
const char* SubsystemBackendToString(SubsystemBackend m) noexcept;
SubsystemBackend ParseSubsystemBackend(std::string_view raw, SubsystemBackend fallback = SubsystemBackend::Inherit) noexcept;

struct RuntimeModeConfig
{
    BackendMode globalMode = BackendMode::Native;
    SubsystemBackend llmPlanning = SubsystemBackend::Inherit;
    SubsystemBackend v3Decide = SubsystemBackend::Inherit;
    SubsystemBackend budgetLedger = SubsystemBackend::Inherit;
    SubsystemBackend circuitBreaker = SubsystemBackend::Inherit;
    SubsystemBackend chatGuard = SubsystemBackend::Inherit;
    SubsystemBackend marketEwma = SubsystemBackend::Inherit;
    SubsystemBackend drives = SubsystemBackend::Inherit;
    SubsystemBackend worldOrchestrator = SubsystemBackend::Inherit;
    SubsystemBackend eventLogs = SubsystemBackend::Inherit;
    SubsystemBackend whisperPrivacy = SubsystemBackend::Inherit;

    BackendMode Resolve(SubsystemBackend ov) const noexcept;
    BackendMode EffectiveFor(std::string_view subsystem) const noexcept;
    bool SetSubsystem(std::string_view subsystem, SubsystemBackend mode) noexcept;
};

// ---------------------------------------------------------------------------
// Runtime options (privacy-safe; holds env var name only, never secret tokens)
// ---------------------------------------------------------------------------

struct AiMmoRuntimeOptions
{
    std::string routerMode = "local_drive"; // local_drive | openai_compat | external_router
    std::string routerUrl = "http://127.0.0.1:8787";
    std::string tokenEnvVar = "AIMMO_SIDECAR_TOKEN";
    uint32_t timeoutMs = 450;
    double dailyBudgetUsd = 0.0;
    double interactiveReserveFraction = 0.10;
    double minConfidence = 0.70;
    int32_t maxPricingBiasPct = 28;
    uint32_t maxReplyChainDepth = 2;
    uint32_t maxActiveBgBots = 60;
    uint32_t maxRaidSize = 20;
    uint32_t globalChatCooldownMs = 22000;
    uint32_t zoneChatCooldownMs = 20000;
    uint32_t botPublicCooldownMs = 300000;
    uint32_t botReplyCooldownMs = 40000;
    uint32_t orphanReaperIntervalMs = 30000;
    uint32_t orphanAliveTimeoutMs = 90000;
    uint32_t orphanDeadTimeoutMs = 180000;
    uint32_t orphanReaperBatchSize = 24;

    void Clamp();
};

// ---------------------------------------------------------------------------
// Thread-safe feature flag registry
// ---------------------------------------------------------------------------

class FeatureFlagRegistry
{
public:
    FeatureFlagRegistry();

    void Set(const std::string& name, bool value);
    bool Get(const std::string& name, bool fallback = false) const;
    std::vector<std::pair<std::string, bool>> List() const;
    void ResetDefaults();

private:
    void SeedDefaultsLocked();

    mutable std::mutex m_mutex;
    std::map<std::string, bool> m_flags;
};

// ---------------------------------------------------------------------------
// World orchestrator (BG cap, raid quota scaling, orphan dungeon reaper)
// ---------------------------------------------------------------------------

class WorldOrchestrator
{
public:
    struct GroupQuota
    {
        uint32_t tanks = 1;
        uint32_t healers = 1;
        uint32_t dps = 3;
        uint32_t total = 5;
    };

    explicit WorldOrchestrator(uint32_t maxActiveBgBots = 60);

    bool TryReserveBgSlot(uint64_t botGuid);
    void ReleaseBgSlot(uint64_t botGuid);
    std::size_t ActiveBgBotCount() const;
    uint32_t MaxActiveBgBots() const;
    void SetMaxActiveBgBots(uint32_t maxBots);

    static GroupQuota ComputeGroupQuota(bool isRaid, uint32_t maxRaidSize) noexcept;

    void ConfigureOrphanReaper(uint32_t aliveTimeoutMs, uint32_t deadTimeoutMs, uint32_t batchSize);
    void TrackDungeonOccupant(uint64_t botGuid,
                              uint32_t instanceId,
                              bool isAlive,
                              bool hasHumanInInstance,
                              uint64_t nowMs);
    void RemoveDungeonOccupant(uint64_t botGuid);
    std::vector<uint64_t> CollectOrphansToEvacuate(uint64_t nowMs);
    std::size_t TrackedDungeonOccupantCount() const;
    uint64_t TotalOrphansEvacuated() const;

    void Clear();

private:
    struct DungeonOccupant
    {
        uint32_t instanceId = 0;
        bool isAlive = true;
        bool hasHumanInInstance = false;
        uint64_t lastSeenMs = 0;
    };

    mutable std::mutex m_mutex;
    uint32_t m_maxActiveBgBots = 60;
    uint32_t m_orphanAliveTimeoutMs = 90000;
    uint32_t m_orphanDeadTimeoutMs = 180000;
    uint32_t m_orphanReaperBatchSize = 24;
    uint64_t m_totalOrphansEvacuated = 0;
    std::map<uint64_t, uint8_t> m_activeBgBots;
    std::unordered_map<uint64_t, DungeonOccupant> m_dungeonOccupants;
};

// ---------------------------------------------------------------------------
// Demo acceptance gates (5 fixed gates)
// ---------------------------------------------------------------------------

class DemoAcceptanceGates
{
public:
    struct GateState
    {
        std::string name;
        std::string status = "pending"; // pending | passed | failed
        std::string note;
        uint64_t updatedAtMs = 0;
    };

    DemoAcceptanceGates();

    bool SetGate(const std::string& name, const std::string& status, const std::string& note, uint64_t nowMs);
    std::vector<GateState> List() const;
    void Reset();

private:
    void SeedLocked();

    mutable std::mutex m_mutex;
    std::vector<GateState> m_gates;
};

// ---------------------------------------------------------------------------
// Bounded privacy-safe event log (100-entry ring buffer)
// ---------------------------------------------------------------------------

class AiMmoEventLog
{
public:
    static constexpr std::size_t kMaxEntries = 100;
    static constexpr std::size_t kMaxMessageLen = 140;

    struct EventLogEntry
    {
        uint64_t seq = 0;
        uint64_t timestampMs = 0;
        std::string category; // decision | fallback | chat | budget | market | system
        std::string message;
    };

    void Push(const std::string& category, const std::string& message, uint64_t nowMs);
    std::vector<EventLogEntry> Query(const std::string& filter = "", std::size_t maxCount = 20) const;
    std::size_t Size() const;
    void Clear();

private:
    mutable std::mutex m_mutex;
    uint64_t m_nextSeq = 1;
    std::deque<EventLogEntry> m_entries;
};

// ---------------------------------------------------------------------------
// v1.5.0 Mind & Efficiency primitives
// ---------------------------------------------------------------------------

struct GoalHierarchy
{
    std::string longTermArc;
    std::string sessionGoal;
    std::string immediateAction;
    uint64_t updatedAtMs = 0;
};

class InsightStore
{
public:
    static constexpr std::size_t kMaxInsightChars = 240;
    static constexpr std::size_t kMaxInsightsPerBot = 16;

    // Stores a distilled 1-2 sentence insight scoped strictly to (botGuid, peerGuid).
    // Strips control characters/newlines and caps length at 240 bytes (UTF-8 safe).
    bool SetInsight(uint64_t botGuid, uint64_t peerGuid, std::string_view text, uint64_t nowMs);

    // Returns up to maxCount newest insights strictly matching (botGuid, peerGuid).
    std::vector<std::string> GetInsights(uint64_t botGuid, uint64_t peerGuid, std::size_t maxCount = 6) const;

    void ClearBot(uint64_t botGuid);
    void Clear();

private:
    struct InsightEntry
    {
        uint64_t peerGuid = 0;
        std::string text;
        uint64_t updatedAtMs = 0;
    };

    mutable std::mutex m_mutex;
    std::unordered_map<uint64_t, std::deque<InsightEntry>> m_insights;
};

class EventDrivenReplanGate
{
public:
    // Returns true when stateSignatureHash changed OR triggerReason is non-empty
    // (or on the bot's initial evaluation). Suppresses redundant identical timer ticks
    // and tracks allowed vs skipped replans.
    bool ShouldReplan(uint64_t botGuid,
                      uint64_t stateSignatureHash,
                      std::string_view triggerReason,
                      uint64_t nowMs,
                      uint64_t minCooldownMs = 15000);

    uint64_t AllowedReplans() const noexcept;
    uint64_t SkippedReplans() const noexcept;
    void Clear();

private:
    struct BotPlanState
    {
        uint64_t lastSignatureHash = 0;
        uint64_t lastReplanMs = 0;
    };

    mutable std::mutex m_mutex;
    std::unordered_map<uint64_t, BotPlanState> m_states;
    uint64_t m_allowedReplans = 0;
    uint64_t m_skippedReplans = 0;
};

struct FastPathResult
{
    bool matched = false;
    std::string action;
    std::string reason;
};

// Matches common player requests at $0 (< 1 ms) without calling an LLM.
FastPathResult TryZeroTokenFastPath(std::string_view rawMessage);

// Two-tier model router: returns reasoningModel when interactive or novel and non-empty,
// otherwise returns fastModel if non-empty.
std::string SelectModelTier(bool isInteractive,
                            bool isNovel,
                            const std::string& fastModel,
                            const std::string& reasoningModel);

// ---------------------------------------------------------------------------
// v1.6.0 Voice bridge, hourly quotas, companion diary & memory condensation
// ---------------------------------------------------------------------------

struct VoiceEmitEvent
{
    uint64_t botGuid = 0;
    uint32_t channel = 0;
    std::string text;
    uint64_t timestampMs = 0;
};

using VoiceHookCallback = std::function<void(const VoiceEmitEvent&)>;

class HourlyQuotaTracker
{
public:
    static constexpr uint32_t kDefaultPerBotHourly = 30U;
    static constexpr uint32_t kDefaultPerPlayerHourly = 60U;

    void SetLimits(uint32_t perBotHourly, uint32_t perPlayerHourly);
    bool TryConsume(uint64_t botGuid, uint64_t playerGuid, uint64_t nowMs);
    uint32_t BotUsage(uint64_t botGuid, uint64_t nowMs) const;
    uint32_t PlayerUsage(uint64_t playerGuid, uint64_t nowMs) const;
    void Clear();

private:
    static void PruneWindow(std::deque<uint64_t>& timestamps, uint64_t nowMs) noexcept;

    mutable std::mutex m_mutex;
    uint32_t m_perBotHourly = kDefaultPerBotHourly;
    uint32_t m_perPlayerHourly = kDefaultPerPlayerHourly;
    std::unordered_map<uint64_t, std::deque<uint64_t>> m_botCalls;
    std::unordered_map<uint64_t, std::deque<uint64_t>> m_playerCalls;
};

struct DiaryEntry
{
    uint64_t id = 0;
    uint64_t botGuid = 0;
    uint64_t peerGuid = 0;
    uint64_t timestampMs = 0;
    std::string zoneName;
    std::string mood;      // determined | cautious | cheerful | weary | proud | frustrated | neutral
    std::string entryType; // dungeon_run | boss_kill | wipe | quest_arc | social | logout_reflection | condensed
    uint8_t importance = 2; // 1..5
    std::string tags;
    std::string title;
    std::string body;
};

class CompanionDiary
{
public:
    static constexpr std::size_t kMaxEntriesPerBot = 48;
    static constexpr std::size_t kMaxTitleChars = 64;
    static constexpr std::size_t kMaxBodyChars = 360;

    DiaryEntry AddEntry(uint64_t botGuid,
                        uint64_t peerGuid,
                        std::string_view zoneName,
                        std::string_view mood,
                        std::string_view entryType,
                        uint8_t importance,
                        std::string_view tags,
                        std::string_view title,
                        std::string_view body,
                        uint64_t nowMs);

    // Strictly isolates peer-tagged entries when peerGuid is non-zero.
    // peerGuid == 0 returns only non-peer/world entries.
    std::vector<DiaryEntry> GetEntries(uint64_t botGuid,
                                       uint64_t peerGuid = 0,
                                       std::string_view typeFilter = "",
                                       std::size_t maxCount = 24) const;

    // Unfiltered by peerGuid; returns up to maxCount newest entries in chronological order.
    std::vector<DiaryEntry> GetAllEntriesForBot(uint64_t botGuid,
                                                std::size_t maxCount = kMaxEntriesPerBot) const;

    // Hydrates an entry directly from persistence, preserving ID/timestamp and advancing m_nextId.
    void ImportEntry(const DiaryEntry& entry);

    std::string BuildPromptContext(uint64_t botGuid,
                                   uint64_t peerGuid = 0,
                                   std::size_t maxBytes = 420) const;

    std::size_t CondenseSummaries(uint64_t botGuid,
                                  const std::vector<std::string>& rawLines,
                                  std::string_view zoneName,
                                  uint64_t nowMs);

    uint64_t TotalCondensed() const noexcept;
    uint64_t TotalPruned() const noexcept;

    static std::string InferMoodFromOutcome(std::string_view outcomeType);

    void ClearBot(uint64_t botGuid);
    void Clear();

private:
    DiaryEntry AddEntryLocked(uint64_t botGuid,
                              uint64_t peerGuid,
                              std::string_view zoneName,
                              std::string_view mood,
                              std::string_view entryType,
                              uint8_t importance,
                              std::string_view tags,
                              std::string_view title,
                              std::string_view body,
                              uint64_t nowMs);

    mutable std::mutex m_mutex;
    uint64_t m_nextId = 1;
    uint64_t m_totalCondensed = 0;
    uint64_t m_totalPruned = 0;
    std::unordered_map<uint64_t, std::deque<DiaryEntry>> m_entries;
};

// ---------------------------------------------------------------------------
// v1.7.0 Validated Tool-Call Actions (closed allowlist)
// ---------------------------------------------------------------------------

enum class AllowedToolAction : uint8_t
{
    InviteToParty = 0,
    BuffPlayer = 1,
    ChallengeDuel = 2,
    OfferTrade = 3,
    ShareQuest = 4,
    HearthToInn = 5,
    SetCamp = 6,
    SendMailThankYou = 7
};

const char* AllowedToolActionToString(AllowedToolAction a) noexcept;
bool TryParseAllowedToolAction(std::string_view raw, AllowedToolAction& out) noexcept;

struct ToolCallRequest
{
    uint64_t botGuid = 0;
    uint64_t targetGuid = 0;
    std::string toolName;
    std::string note;
    bool inCombat = false;
    uint64_t nowMs = 0;
};

struct ToolCallValidation
{
    bool allowed = false;
    AllowedToolAction action = AllowedToolAction::BuffPlayer;
    std::string sanitizedNote;
    std::string rejectReason;
};

class ToolCallValidator
{
public:
    static constexpr uint64_t kDefaultCooldownMs = 30000ULL;
    static constexpr std::size_t kMaxNoteChars = 140U;

    void SetCooldownMs(uint64_t cooldownMs);
    ToolCallValidation ValidateAndRecord(const ToolCallRequest& req);
    uint64_t AcceptedCount() const noexcept;
    uint64_t RejectedCount() const noexcept;
    std::string BuildToolPromptList() const;
    void Clear();

private:
    struct CooldownKey
    {
        uint64_t botGuid = 0;
        AllowedToolAction action = AllowedToolAction::BuffPlayer;

        bool operator==(const CooldownKey& other) const noexcept
        {
            return botGuid == other.botGuid && action == other.action;
        }
    };

    struct CooldownKeyHash
    {
        std::size_t operator()(const CooldownKey& key) const noexcept;
    };

    mutable std::mutex m_mutex;
    uint64_t m_cooldownMs = kDefaultCooldownMs;
    uint64_t m_acceptedCount = 0;
    uint64_t m_rejectedCount = 0;
    std::unordered_map<CooldownKey, uint64_t, CooldownKeyHash> m_lastAllowedMs;
};

// ---------------------------------------------------------------------------
// Thread-safe runtime facade singleton
// ---------------------------------------------------------------------------

class AiMmoBridgeRuntime
{
public:
    static AiMmoBridgeRuntime& Instance();

    AiMmoBridgeRuntime(const AiMmoBridgeRuntime&) = delete;
    AiMmoBridgeRuntime& operator=(const AiMmoBridgeRuntime&) = delete;

    // Provenance / boot identity
    void SetBootContext(uint64_t bootNonce, uint64_t generation);
    uint64_t BootNonce() const;
    uint64_t Generation() const;

    // Drive & profile helpers
    SyntheticProfile EnsureProfile(uint64_t botGuid, uint32_t level = 1, uint32_t roleHint = 0);
    SyntheticProfile GetProfile(uint64_t botGuid) const;
    void ImportDrives(uint64_t botGuid, LifeArc arc, const DriveVector& drives, uint32_t twinkBracket);
    std::vector<uint64_t> GetLoadedBotGuids() const;
    DriveVector GetDrives(uint64_t botGuid);
    void ApplyDriveOutcome(uint64_t botGuid, const DriveVector& delta, float learningRate = 0.15f);

    // Permit replay ring
    bool TryAcceptPermit(uint64_t decisionId, uint64_t nowMs);

    // Indeterminate activity guard
    void MarkActivityIndeterminate(uint64_t botGuid, uint64_t activityId, uint64_t nowMs);
    bool IsActivityBlocked(uint64_t botGuid, uint64_t activityId) const;
    bool ReconcileActivity(uint64_t botGuid, uint64_t activityId);

    // Episodic receipt ring
    void RecordReceipt(uint64_t botGuid, EpisodicReceipt receipt);
    std::vector<EpisodicReceipt> GetReceipts(uint64_t botGuid) const;

    // Audience memory filter
    bool StoreMemory(MemoryEntry entry);
    std::vector<MemoryEntry> QueryMemories(uint64_t ownerBotGuid,
                                           MemoryAudience requestedAudience,
                                           uint64_t peerGuid,
                                           std::size_t maxResults = 32) const;

    // Chat guard
    ChatDecision EvaluateChat(const ChatCandidate& candidate);
    void RecordSyntheticChatEcho(uint64_t botGuid, std::string_view text, uint64_t nowMs);

    // EWMA market bias
    void SetMarketConfig(double alpha, double meanReversion, double maxBiasPct);
    bool ObserveMarketPrice(uint32_t itemId, double percentDeltaFromBaseline, bool sellerIsAhBot);
    void RevertMarketBiases();
    double GetMarketBias(uint32_t itemId) const;
    std::vector<std::pair<uint32_t, double>> SnapshotMarketBiases() const;
    void ImportMarketBias(uint32_t itemId, double bias);

    // Budget ledger (internally thread-safe)
    BudgetLedger& Budget() noexcept { return m_budget; }
    const BudgetLedger& Budget() const noexcept { return m_budget; }

    // Feature-proofing & orchestration subsystems (internally thread-safe)
    FeatureFlagRegistry& Flags() noexcept { return m_flags; }
    const FeatureFlagRegistry& Flags() const noexcept { return m_flags; }

    WorldOrchestrator& World() noexcept { return m_world; }
    const WorldOrchestrator& World() const noexcept { return m_world; }

    DemoAcceptanceGates& Gates() noexcept { return m_gates; }
    const DemoAcceptanceGates& Gates() const noexcept { return m_gates; }

    AiMmoEventLog& Logs() noexcept { return m_logs; }
    const AiMmoEventLog& Logs() const noexcept { return m_logs; }

    // v1.5.0 Mind & Efficiency subsystems
    InsightStore& Insights() noexcept { return m_insights; }
    const InsightStore& Insights() const noexcept { return m_insights; }

    EventDrivenReplanGate& ReplanGate() noexcept { return m_replanGate; }
    const EventDrivenReplanGate& ReplanGate() const noexcept { return m_replanGate; }

    void SetGoalHierarchy(uint64_t botGuid, GoalHierarchy hierarchy);
    GoalHierarchy GetGoalHierarchy(uint64_t botGuid) const;

    std::string BuildGroundedPromptBlock(uint64_t botGuid,
                                         MemoryAudience audience,
                                         uint64_t peerGuid,
                                         bool prefixCachingOrder = true,
                                         std::size_t maxBytes = 1024) const;

    void RecordFastPathHit() noexcept;
    uint64_t FastPathHits() const noexcept;

    void SetTwoTierModels(std::string fastModel, std::string reasoningModel);
    std::string GetFastModel() const;
    std::string GetReasoningModel() const;

    // v1.6.0 Voice bridge, quotas, paid LLM pause & companion diary
    void SetVoiceHookCallback(VoiceHookCallback cb);
    bool EmitVoiceLine(uint64_t botGuid,
                       MemoryAudience audience,
                       uint32_t channel,
                       std::string_view text,
                       uint64_t nowMs);
    uint64_t VoiceLinesEmitted() const noexcept;

    CompanionDiary& Diary() noexcept { return m_diary; }
    const CompanionDiary& Diary() const noexcept { return m_diary; }

    HourlyQuotaTracker& Quotas() noexcept { return m_quotas; }
    const HourlyQuotaTracker& Quotas() const noexcept { return m_quotas; }

    // v1.7.0 Validated Tool-Call Actions
    ToolCallValidator& Tools() noexcept { return m_tools; }
    const ToolCallValidator& Tools() const noexcept { return m_tools; }

    void SetPaidLlmPaused(bool paused);
    bool IsPaidLlmPaused() const noexcept;

    std::size_t CondenseBotDiary(uint64_t botGuid,
                                 const std::vector<std::string>& rawLines,
                                 std::string_view zoneName,
                                 uint64_t nowMs);

    AiMmoRuntimeOptions GetOptions() const;
    void SetOptions(AiMmoRuntimeOptions opt);
    bool ApplyOptionKV(const std::string& key, const std::string& value, std::string& outError);

    // Backend execution mode routing
    RuntimeModeConfig GetModeConfig() const;
    void SetModeConfig(const RuntimeModeConfig& cfg);
    void SetGlobalMode(BackendMode mode);
    bool SetSubsystemMode(std::string_view subsystem, SubsystemBackend mode);
    BackendMode EffectiveModeFor(std::string_view subsystem) const;
    bool ShouldRunNative(std::string_view subsystem) const;
    // Monotonic counter bumped whenever EffectiveModeFor("llm_planning") changes.
    uint64_t PlanningModeGeneration() const noexcept;

    // Removes per-bot state across bounded runtime caches.
    void ClearBot(uint64_t botGuid);

    // Hourly activity rollup
    void RecordDecisionEvent(uint64_t nowMs);
    void RecordCompletionEvent(uint64_t nowMs);
    void RecordFailureEvent(uint64_t nowMs);
    void RecordFallbackEvent(uint64_t nowMs);
    RollupTotals GetRollupTotals(uint64_t nowMs) const;
    std::array<HourlyBucket, HourlyActivityRollup::kBucketCount> SnapshotRollupBuckets(uint64_t nowMs) const;
    void ImportRollupBucket(const HourlyBucket& bucket);

    // Privacy-safe diagnostics lines (DRIVES|..., PROVENANCE|..., RECEIPT|...,
    // EWMA|..., BUDGET|..., ROLLUP|...). Contains zero secrets or raw prompts.
    std::vector<std::string> BuildDiagnosticsLines(uint64_t botGuid, uint64_t nowMs) const;

    // Full addon telemetry payload (newline-delimited CFG|..., MODE|..., FLAGS|..., DRIVES|...,
    // PROVENANCE|..., RECEIPT|..., EWMA|..., BUDGET|..., ROLLUP|..., WORLD|...,
    // GATES|..., LOG|...). Zero secrets, tokens, or raw prompts.
    std::string BuildAddonTelemetryPayload(uint64_t botGuid,
                                           uint64_t nowMs,
                                           const std::string& logFilter = "") const;

    // Resets mutable runtime state (useful for clean test isolation).
    void ResetAll();

private:
    AiMmoBridgeRuntime();

    mutable std::mutex m_mutex;
    uint64_t m_bootNonce = 0;
    uint64_t m_generation = 1;

    std::unordered_map<uint64_t, SyntheticProfile> m_profiles;
    std::unordered_map<uint64_t, DriveVector> m_drives;
    std::unordered_map<uint64_t, uint32_t> m_levels;

    AiMmoRuntimeOptions m_options{};
    RuntimeModeConfig m_modeConfig{};
    PermitReplayRing m_permitRing;
    IndeterminateActivityGuard m_indeterminateGuard;
    EpisodicReceiptRing m_receiptRing;
    AudienceMemoryFilter m_memoryFilter;
    ChatGuard m_chatGuard;
    EwmaMarketBias m_marketBias;
    BudgetLedger m_budget;
    HourlyActivityRollup m_rollup;
    FeatureFlagRegistry m_flags;
    WorldOrchestrator m_world;
    DemoAcceptanceGates m_gates;
    AiMmoEventLog m_logs;
    InsightStore m_insights;
    EventDrivenReplanGate m_replanGate;
    CompanionDiary m_diary;
    HourlyQuotaTracker m_quotas;
    ToolCallValidator m_tools;
    VoiceHookCallback m_voiceHookCallback;
    std::atomic<uint64_t> m_voiceLinesEmitted{0};
    std::unordered_map<uint64_t, GoalHierarchy> m_goalHierarchies;
    std::atomic<uint64_t> m_fastPathHits{0};
    std::atomic<uint64_t> m_planningModeGeneration{0};
    std::string m_fastModel;
    std::string m_reasoningModel;
};

} // namespace AiMmo
} // namespace AzerothFriend

#endif // AZEROTH_FRIEND_AI_MMO_BRIDGE_H
