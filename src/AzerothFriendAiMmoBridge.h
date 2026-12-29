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
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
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
    bool Observe(uint32_t itemId, double percentDeltaFromBaseline, bool sellerIsAhBot);

    // Applies one mean-reversion step toward 0 (multiplies by 0.7).
    void RevertItem(uint32_t itemId);
    void RevertAll();

    double GetBias(uint32_t itemId) const;
    std::size_t TrackedItemCount() const noexcept;
    double MeanAbsoluteBias() const noexcept;
    void Clear();

private:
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

    // Updates UTC day key (YYYYMMDD). Resets daily spend when day changes.
    void SetUtcDay(uint32_t utcDayKey);

    bool CanSpend(double estimatedUsd, bool interactive, uint64_t nowMs) const;
    bool RecordSpend(double actualUsd, uint32_t utcDayKey, bool interactive, uint64_t nowMs);

    // Handles HTTP status codes. Opens/extends exponential backoff breaker on 401/402/403/404/429/5xx.
    void RecordHttpStatus(int httpStatus, uint64_t nowMs);

    void ResetBreaker();
    BudgetSnapshot Snapshot(uint64_t nowMs) const;

    static bool IsBreakerHttpStatus(int httpStatus) noexcept;

private:
    void RolloverIfNeededLocked(uint32_t utcDayKey) noexcept;
    bool CanSpendLocked(double estimatedUsd, bool interactive, uint64_t nowMs) const noexcept;

    mutable std::mutex m_mutex;
    BudgetConfig m_config{};
    uint32_t m_utcDayKey = 0;
    double m_spentUsd = 0.0;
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
    void Clear() noexcept;

private:
    HourlyBucket& BucketForLocked(uint64_t hourIndex) noexcept;

    std::array<HourlyBucket, kBucketCount> m_buckets{};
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
    bool ObserveMarketPrice(uint32_t itemId, double percentDeltaFromBaseline, bool sellerIsAhBot);
    void RevertMarketBiases();
    double GetMarketBias(uint32_t itemId) const;

    // Budget ledger (internally thread-safe)
    BudgetLedger& Budget() noexcept { return m_budget; }
    const BudgetLedger& Budget() const noexcept { return m_budget; }

    // Hourly activity rollup
    void RecordDecisionEvent(uint64_t nowMs);
    void RecordCompletionEvent(uint64_t nowMs);
    void RecordFailureEvent(uint64_t nowMs);
    void RecordFallbackEvent(uint64_t nowMs);
    RollupTotals GetRollupTotals(uint64_t nowMs) const;

    // Privacy-safe diagnostics lines (DRIVES|..., PROVENANCE|..., RECEIPT|...,
    // EWMA|..., BUDGET|..., ROLLUP|...). Contains zero secrets or raw prompts.
    std::vector<std::string> BuildDiagnosticsLines(uint64_t botGuid, uint64_t nowMs) const;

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

    PermitReplayRing m_permitRing;
    IndeterminateActivityGuard m_indeterminateGuard;
    EpisodicReceiptRing m_receiptRing;
    AudienceMemoryFilter m_memoryFilter;
    ChatGuard m_chatGuard;
    EwmaMarketBias m_marketBias;
    BudgetLedger m_budget;
    HourlyActivityRollup m_rollup;
};

} // namespace AiMmo
} // namespace AzerothFriend

#endif // AZEROTH_FRIEND_AI_MMO_BRIDGE_H
