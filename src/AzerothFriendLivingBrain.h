/*
 * Copyright (C) 2026 mod-twow-azeroth-friend contributors
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * Living AI Companions cognitive extension layered directly on top of
 * AzerothFriend::AiMmo (AiMmoBridgeRuntime). Pure C++17 stdlib only:
 * zero VMaNGOS, core, or Playerbot headers. Portable across Windows x64,
 * Linux x64, and Linux ARM64.
 */

#ifndef AZEROTH_FRIEND_LIVING_BRAIN_H
#define AZEROTH_FRIEND_LIVING_BRAIN_H

#include "AzerothFriendAiMmoBridge.h"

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
namespace LivingBrain
{

// ---------------------------------------------------------------------------
// Adaptive autonomy levels (0..4). Higher levels never override owner orders
// or server gameplay rules.
// ---------------------------------------------------------------------------

enum class AutonomyLevel : uint8_t
{
    Manual = 0,         // Follow explicit owner instructions only
    Assisted = 1,       // Routine needs + contextual suggestions
    SemiAutonomous = 2, // Routine activities + short-term objectives
    Autonomous = 3,     // Persistent goals + self-selected adventure plans
    LivingPlayer = 4    // Independent simulated MMORPG player within limits
};

const char* AutonomyLevelToString(AutonomyLevel level) noexcept;
bool TryParseAutonomyLevel(std::string_view raw, AutonomyLevel& out) noexcept;

// ---------------------------------------------------------------------------
// Persistent 14-dimension personality profile (simulated state, NOT consciousness)
// ---------------------------------------------------------------------------

struct PersonalityVector
{
    float courage = 0.50f;
    float curiosity = 0.50f;
    float sociability = 0.50f;
    float loyalty = 0.70f;
    float patience = 0.50f;
    float ambition = 0.50f;
    float caution = 0.50f;
    float generosity = 0.50f;
    float competitiveness = 0.50f;
    float humour = 0.50f;
    float independence = 0.50f;
    float discipline = 0.50f;
    float explorationPref = 0.50f;
    float riskTolerance = 0.50f;
};

PersonalityVector InitialPersonalityFor(uint64_t botGuid, uint32_t roleHint = 0) noexcept;
void ClampPersonality(PersonalityVector& p) noexcept;
// Applies tiny experience-driven drift (clamped to [-0.04, +0.04] per event).
void ApplyPersonalityDrift(PersonalityVector& p, const PersonalityVector& delta, float rate = 0.05f) noexcept;

// ---------------------------------------------------------------------------
// Simulated needs (influence activity selection; zero unauthorized penalties)
// ---------------------------------------------------------------------------

struct SimulatedNeeds
{
    float safety = 0.20f;
    float rest = 0.20f;
    float recovery = 0.15f;
    float equipmentMaintenance = 0.10f;
    float resourceAcquisition = 0.30f;
    float progression = 0.50f;
    float exploration = 0.40f;
    float socialInteraction = 0.35f;
    float achievement = 0.40f;
    float companionship = 0.40f;
    float novelty = 0.35f;
};

void ClampNeeds(SimulatedNeeds& n) noexcept;

// ---------------------------------------------------------------------------
// Structured persistent relationships (strictly isolated by (botGuid, peerGuid))
// ---------------------------------------------------------------------------

struct RelationshipState
{
    uint64_t botGuid = 0;
    uint64_t peerGuid = 0;
    std::string peerKind = "player"; // owner | player | companion | party_member | npc
    float familiarity = 0.0f;        // 0..1
    float trust = 0.50f;             // 0..1
    float loyalty = 0.50f;           // 0..1
    float friendship = 0.0f;         // 0..1
    float respect = 0.50f;           // 0..1
    uint32_t sharedExperiences = 0;
    uint32_t cooperationCount = 0;
    uint64_t lastInteractionMs = 0;
};

// ---------------------------------------------------------------------------
// Categorized memory with provenance (verified events != LLM hypotheses)
// ---------------------------------------------------------------------------

enum class MemoryCategory : uint8_t
{
    Working = 0,
    Episodic = 1,
    Semantic = 2,
    Social = 3,
    Tactical = 4
};

enum class MemoryProvenance : uint8_t
{
    VerifiedEvent = 0,
    PlayerInfo = 1,
    Interpretation = 2,
    LlmHypothesis = 3
};

const char* MemoryCategoryToString(MemoryCategory cat) noexcept;
bool TryParseMemoryCategory(std::string_view raw, MemoryCategory& out) noexcept;
const char* MemoryProvenanceToString(MemoryProvenance prov) noexcept;
bool TryParseMemoryProvenance(std::string_view raw, MemoryProvenance& out) noexcept;

struct BrainMemoryEntry
{
    uint64_t id = 0;
    uint64_t botGuid = 0;
    uint64_t peerGuid = 0;
    MemoryCategory category = MemoryCategory::Episodic;
    MemoryProvenance provenance = MemoryProvenance::VerifiedEvent;
    float confidence = 1.0f;
    uint8_t importance = 2; // 1..5
    std::string summary;
    std::string tags;
    uint64_t createdMs = 0;
    uint64_t expiresMs = 0; // 0 = no expiry
};

// ---------------------------------------------------------------------------
// Tactical experience learning (bounded backoff, survives restarts)
// ---------------------------------------------------------------------------

struct TacticalExperience
{
    std::string contextKey;
    uint32_t successCount = 0;
    uint32_t failureCount = 0;
    float confidence = 0.50f; // 0..1
    std::string preferredStrategy;
    std::string lastOutcome = "unknown";
    std::string lastFailureReason;
    uint64_t cooldownUntilMs = 0;
    uint64_t updatedMs = 0;
};

// ---------------------------------------------------------------------------
// Persistent ambitions & goals (interrupt/resume safe)
// ---------------------------------------------------------------------------

enum class AmbitionHorizon : uint8_t
{
    Immediate = 0,
    ShortTerm = 1,
    LongTerm = 2
};

enum class AmbitionStatus : uint8_t
{
    Active = 0,
    Suspended = 1,
    Completed = 2,
    Failed = 3,
    Cancelled = 4
};

const char* AmbitionHorizonToString(AmbitionHorizon h) noexcept;
bool TryParseAmbitionHorizon(std::string_view raw, AmbitionHorizon& out) noexcept;
const char* AmbitionStatusToString(AmbitionStatus s) noexcept;
bool TryParseAmbitionStatus(std::string_view raw, AmbitionStatus& out) noexcept;

struct CompanionAmbition
{
    uint64_t id = 0;
    uint64_t botGuid = 0;
    AmbitionHorizon horizon = AmbitionHorizon::ShortTerm;
    std::string goalType;   // quest | dungeon | level | explore | gear | profession | wealth | social
    std::string targetRef;  // grounded ID or zone/quest key
    std::string title;
    AmbitionStatus status = AmbitionStatus::Active;
    uint8_t priority = 50;  // 0..100
    uint8_t progressPct = 0;
    uint32_t failureCount = 0;
    uint64_t cooldownUntilMs = 0;
    std::string resumeNote;
    uint64_t updatedMs = 0;
};

// ---------------------------------------------------------------------------
// Grounded world context snapshot for deterministic activity selection
// ---------------------------------------------------------------------------

struct ActivityContext
{
    uint64_t botGuid = 0;
    uint64_t nowMs = 0;
    uint32_t level = 1;
    float hpPct = 100.0f;
    float manaPct = 100.0f;
    float durabilityPct = 100.0f;
    uint32_t freeBagSlots = 16;
    bool inCombat = false;
    bool inGroup = false;
    bool inDungeon = false;
    bool hasOwnerCommand = false;
    bool ownerOnline = true;
    bool hasQuestAvailable = true;
    bool hasUnexploredNearby = true;
    bool hasGatherNodeNearby = false;
    bool hasRepairNpcNearby = false;
    bool hasPartyReadyForDungeon = false;
    bool hasResumableGoal = false;
};

struct ActivityChoice
{
    std::string activity; // e.g., follow_owner, recover, repair, quest, explore, dungeon, socialize, gather, resume_goal
    float score = 0.0f;
    std::string reason;
    uint8_t tier = 0; // 0=reflex, 1=routine, 2=contextual, 3=strategic
};

// ---------------------------------------------------------------------------
// Selective reflection event
// ---------------------------------------------------------------------------

struct SignificantEvent
{
    uint64_t botGuid = 0;
    uint64_t peerGuid = 0;
    std::string eventType;   // boss_kill | wipe | dungeon_clear | goal_complete | goal_failed | social_help | death
    std::string contextKey;
    std::string detail;
    bool succeeded = true;
    uint8_t importance = 3;  // 1..5 (reflection runs selectively when >= 3)
    uint64_t nowMs = 0;
};

struct SocialSuggestion
{
    bool shouldSpeak = false;
    std::string topic;       // quest | dungeon | repair | unfinished_goal | celebration | concern | shared_memory
    std::string line;
    std::string reason;
};

// ---------------------------------------------------------------------------
// Per-bot consolidated brain state (authoritative profile inside LivingBrain)
// ---------------------------------------------------------------------------

struct CompanionBrainProfile
{
    uint64_t botGuid = 0;
    uint64_t ownerGuid = 0;
    AutonomyLevel autonomy = AutonomyLevel::SemiAutonomous;
    std::string mood = "neutral";
    float confidence = 0.60f;
    PersonalityVector personality{};
    SimulatedNeeds needs{};
    std::string currentIntention;
    std::string lastActivity;
    std::string lastDecisionReason;
    uint64_t lastDecisionMs = 0;
    uint64_t lastReflectionMs = 0;
    uint64_t lastSocialInitiativeMs = 0;
    uint64_t updatedMs = 0;
};

// ---------------------------------------------------------------------------
// Thread-safe runtime facade layered on top of AiMmoBridgeRuntime
// ---------------------------------------------------------------------------

class LivingBrainRuntime
{
public:
    static constexpr std::size_t kMaxMemoriesPerBot = 64;
    static constexpr std::size_t kMaxRelationshipsPerBot = 64;
    static constexpr std::size_t kMaxAmbitionsPerBot = 16;
    static constexpr std::size_t kMaxTacticsPerBot = 64;

    static LivingBrainRuntime& Instance();

    LivingBrainRuntime(const LivingBrainRuntime&) = delete;
    LivingBrainRuntime& operator=(const LivingBrainRuntime&) = delete;

    // Profile & autonomy
    CompanionBrainProfile EnsureProfile(uint64_t botGuid,
                                        uint64_t ownerGuid = 0,
                                        uint32_t roleHint = 0,
                                        uint64_t nowMs = 0);
    CompanionBrainProfile GetProfile(uint64_t botGuid) const;
    bool SetAutonomyLevel(uint64_t botGuid, AutonomyLevel level, uint64_t nowMs = 0);
    AutonomyLevel GetAutonomyLevel(uint64_t botGuid) const;
    void UpdateNeeds(uint64_t botGuid, const SimulatedNeeds& needs, uint64_t nowMs = 0);

    // Relationships (peer-isolated)
    RelationshipState RecordInteraction(uint64_t botGuid,
                                        uint64_t peerGuid,
                                        std::string_view peerKind,
                                        float familiarityDelta,
                                        float trustDelta,
                                        float friendshipDelta,
                                        float respectDelta,
                                        bool sharedExperience,
                                        bool cooperated,
                                        uint64_t nowMs);
    RelationshipState GetRelationship(uint64_t botGuid, uint64_t peerGuid) const;
    std::vector<RelationshipState> GetRelationships(uint64_t botGuid, std::size_t maxCount = 16) const;

    // Categorized memory with provenance & dedupe
    BrainMemoryEntry AddMemory(uint64_t botGuid,
                               uint64_t peerGuid,
                               MemoryCategory category,
                               MemoryProvenance provenance,
                               float confidence,
                               uint8_t importance,
                               std::string_view summary,
                               std::string_view tags,
                               uint64_t nowMs,
                               uint64_t expiresMs = 0);
    std::vector<BrainMemoryEntry> QueryMemories(uint64_t botGuid,
                                                uint64_t peerGuid = 0,
                                                bool filterByCategory = false,
                                                MemoryCategory category = MemoryCategory::Episodic,
                                                std::size_t maxCount = 16,
                                                uint64_t nowMs = 0) const;
    // Returns all non-expired memories across every peer (used by DB persistence).
    std::vector<BrainMemoryEntry> GetAllMemories(uint64_t botGuid,
                                                 std::size_t maxCount = kMaxMemoriesPerBot) const;

    // Tactical learning from verified outcomes
    TacticalExperience RecordTacticalOutcome(uint64_t botGuid,
                                             std::string_view contextKey,
                                             bool succeeded,
                                             std::string_view strategy,
                                             std::string_view failureReason,
                                             uint64_t nowMs);
    TacticalExperience GetTacticalExperience(uint64_t botGuid, std::string_view contextKey) const;
    std::vector<TacticalExperience> GetAllTactics(uint64_t botGuid) const;
    bool IsContextOnFailureCooldown(uint64_t botGuid, std::string_view contextKey, uint64_t nowMs) const;

    // Persistent ambitions with interrupt & resume
    CompanionAmbition AddOrUpdateAmbition(uint64_t botGuid,
                                          AmbitionHorizon horizon,
                                          std::string_view goalType,
                                          std::string_view targetRef,
                                          std::string_view title,
                                          uint8_t priority,
                                          uint64_t nowMs);
    bool SuspendActiveAmbitions(uint64_t botGuid, std::string_view resumeNote, uint64_t nowMs);
    bool ResumeSuspendedAmbition(uint64_t botGuid, uint64_t nowMs);
    bool CompleteAmbition(uint64_t botGuid, uint64_t ambitionId, uint64_t nowMs);
    bool CancelAmbition(uint64_t botGuid, uint64_t ambitionId, std::string_view reason, uint64_t nowMs);
    bool FailAmbition(uint64_t botGuid, uint64_t ambitionId, std::string_view reason, uint64_t nowMs);
    std::vector<CompanionAmbition> GetAmbitions(uint64_t botGuid, bool activeOrSuspendedOnly = false) const;

    // Deterministic personality-driven activity selection (zero tokens)
    ActivityChoice SelectNextActivity(const ActivityContext& ctx);

    // Selective reflection (ignores minor events with importance < 3)
    bool ReflectOnEvent(const SignificantEvent& ev);

    // Contextual, cooldown-gated social initiative
    SocialSuggestion EvaluateSocialInitiative(const ActivityContext& ctx,
                                              uint64_t peerGuid,
                                              uint64_t minCooldownMs = 120000ULL);

    // Privacy-safe telemetry lines for addon Brain Inspector
    std::vector<std::string> BuildBrainInspectorLines(uint64_t botGuid, uint64_t nowMs) const;

    // Persistence hydration/import API (preserves IDs, timestamps, counts, and exact state)
    std::vector<uint64_t> GetLoadedBotGuids() const;
    void ImportProfile(const CompanionBrainProfile& profile);
    void ImportRelationship(const RelationshipState& rel);
    void ImportMemory(const BrainMemoryEntry& entry);
    void ImportTacticalExperience(uint64_t botGuid, const TacticalExperience& exp);
    void ImportAmbition(const CompanionAmbition& amb);

    void ClearBot(uint64_t botGuid);
    void ResetAll();

private:
    LivingBrainRuntime() = default;

    CompanionBrainProfile& EnsureProfileLocked(uint64_t botGuid,
                                               uint64_t ownerGuid,
                                               uint32_t roleHint,
                                               uint64_t nowMs);
    static float Clamp01(float v) noexcept;
    static std::string SanitizeField(std::string_view raw, std::size_t maxLen);

    mutable std::mutex m_mutex;
    uint64_t m_nextMemoryId = 1;
    uint64_t m_nextAmbitionId = 1;
    std::unordered_map<uint64_t, CompanionBrainProfile> m_profiles;
    std::unordered_map<uint64_t, std::unordered_map<uint64_t, RelationshipState>> m_relationships;
    std::unordered_map<uint64_t, std::deque<BrainMemoryEntry>> m_memories;
    std::unordered_map<uint64_t, std::unordered_map<std::string, TacticalExperience>> m_tactics;
    std::unordered_map<uint64_t, std::deque<CompanionAmbition>> m_ambitions;
};

} // namespace LivingBrain
} // namespace AzerothFriend

#endif // AZEROTH_FRIEND_LIVING_BRAIN_H
