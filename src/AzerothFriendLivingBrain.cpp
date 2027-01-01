/*
 * Copyright (C) 2026 mod-twow-azeroth-friend contributors
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 */

#include "AzerothFriendLivingBrain.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <unordered_set>

namespace AzerothFriend
{
namespace LivingBrain
{

namespace
{

float UnitFloat(uint64_t& rng) noexcept
{
    uint64_t v = AiMmo::SplitMix64(rng);
    return static_cast<float>(v >> 40) / static_cast<float>(1ULL << 24);
}

float TraitRange(uint64_t& rng, float lo, float hi) noexcept
{
    return lo + (hi - lo) * UnitFloat(rng);
}

std::string LowerAscii(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (char ch : s)
    {
        if (ch >= 'A' && ch <= 'Z')
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        else
            out.push_back(ch);
    }
    return out;
}

std::string FormatPct(float unit)
{
    char buf[16];
    int pct = static_cast<int>(std::lround(std::clamp(unit, 0.0f, 1.0f) * 100.0f));
    std::snprintf(buf, sizeof(buf), "%d", pct);
    return std::string(buf);
}

} // namespace

const char* AutonomyLevelToString(AutonomyLevel level) noexcept
{
    switch (level)
    {
        case AutonomyLevel::Manual: return "manual";
        case AutonomyLevel::Assisted: return "assisted";
        case AutonomyLevel::SemiAutonomous: return "semi_autonomous";
        case AutonomyLevel::Autonomous: return "autonomous";
        case AutonomyLevel::LivingPlayer: return "living_player";
        default: return "semi_autonomous";
    }
}

static bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z')
            ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb)
            return false;
    }
    return true;
}

bool TryParseAutonomyLevel(std::string_view raw, AutonomyLevel& out) noexcept
{
    if (raw == "0" || EqualsIgnoreCaseAscii(raw, "manual"))
    {
        out = AutonomyLevel::Manual;
        return true;
    }
    if (raw == "1" || EqualsIgnoreCaseAscii(raw, "assisted"))
    {
        out = AutonomyLevel::Assisted;
        return true;
    }
    if (raw == "2" || EqualsIgnoreCaseAscii(raw, "semi") ||
        EqualsIgnoreCaseAscii(raw, "semi_autonomous") ||
        EqualsIgnoreCaseAscii(raw, "semiautonomous"))
    {
        out = AutonomyLevel::SemiAutonomous;
        return true;
    }
    if (raw == "3" || EqualsIgnoreCaseAscii(raw, "auto") ||
        EqualsIgnoreCaseAscii(raw, "autonomous"))
    {
        out = AutonomyLevel::Autonomous;
        return true;
    }
    if (raw == "4" || EqualsIgnoreCaseAscii(raw, "living") ||
        EqualsIgnoreCaseAscii(raw, "living_player") ||
        EqualsIgnoreCaseAscii(raw, "livingplayer"))
    {
        out = AutonomyLevel::LivingPlayer;
        return true;
    }
    return false;
}

const char* MemoryCategoryToString(MemoryCategory cat) noexcept
{
    switch (cat)
    {
        case MemoryCategory::Working: return "working";
        case MemoryCategory::Episodic: return "episodic";
        case MemoryCategory::Semantic: return "semantic";
        case MemoryCategory::Social: return "social";
        case MemoryCategory::Tactical: return "tactical";
        default: return "episodic";
    }
}

bool TryParseMemoryCategory(std::string_view raw, MemoryCategory& out) noexcept
{
    if (EqualsIgnoreCaseAscii(raw, "working"))
    {
        out = MemoryCategory::Working;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "episodic"))
    {
        out = MemoryCategory::Episodic;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "semantic"))
    {
        out = MemoryCategory::Semantic;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "social"))
    {
        out = MemoryCategory::Social;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "tactical"))
    {
        out = MemoryCategory::Tactical;
        return true;
    }
    return false;
}

const char* MemoryProvenanceToString(MemoryProvenance prov) noexcept
{
    switch (prov)
    {
        case MemoryProvenance::VerifiedEvent: return "verified_event";
        case MemoryProvenance::PlayerInfo: return "player_info";
        case MemoryProvenance::Interpretation: return "interpretation";
        case MemoryProvenance::LlmHypothesis: return "llm_hypothesis";
        default: return "verified_event";
    }
}

bool TryParseMemoryProvenance(std::string_view raw, MemoryProvenance& out) noexcept
{
    if (EqualsIgnoreCaseAscii(raw, "verified_event"))
    {
        out = MemoryProvenance::VerifiedEvent;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "player_info"))
    {
        out = MemoryProvenance::PlayerInfo;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "interpretation"))
    {
        out = MemoryProvenance::Interpretation;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "llm_hypothesis"))
    {
        out = MemoryProvenance::LlmHypothesis;
        return true;
    }
    return false;
}

const char* AmbitionHorizonToString(AmbitionHorizon h) noexcept
{
    switch (h)
    {
        case AmbitionHorizon::Immediate: return "immediate";
        case AmbitionHorizon::ShortTerm: return "short_term";
        case AmbitionHorizon::LongTerm: return "long_term";
        default: return "short_term";
    }
}

bool TryParseAmbitionHorizon(std::string_view raw, AmbitionHorizon& out) noexcept
{
    if (EqualsIgnoreCaseAscii(raw, "immediate"))
    {
        out = AmbitionHorizon::Immediate;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "short_term"))
    {
        out = AmbitionHorizon::ShortTerm;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "long_term"))
    {
        out = AmbitionHorizon::LongTerm;
        return true;
    }
    return false;
}

const char* AmbitionStatusToString(AmbitionStatus s) noexcept
{
    switch (s)
    {
        case AmbitionStatus::Active: return "active";
        case AmbitionStatus::Suspended: return "suspended";
        case AmbitionStatus::Completed: return "completed";
        case AmbitionStatus::Failed: return "failed";
        case AmbitionStatus::Cancelled: return "cancelled";
        default: return "active";
    }
}

bool TryParseAmbitionStatus(std::string_view raw, AmbitionStatus& out) noexcept
{
    if (EqualsIgnoreCaseAscii(raw, "active"))
    {
        out = AmbitionStatus::Active;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "suspended"))
    {
        out = AmbitionStatus::Suspended;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "completed"))
    {
        out = AmbitionStatus::Completed;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "failed"))
    {
        out = AmbitionStatus::Failed;
        return true;
    }
    if (EqualsIgnoreCaseAscii(raw, "cancelled"))
    {
        out = AmbitionStatus::Cancelled;
        return true;
    }
    return false;
}

PersonalityVector InitialPersonalityFor(uint64_t botGuid, uint32_t roleHint) noexcept
{
    uint64_t rng = botGuid ^ (static_cast<uint64_t>(roleHint) * 0x9E3779B97F4A7C15ULL) ^ 0xA1F0B3C5D7E91234ULL;
    PersonalityVector p{};
    p.courage = TraitRange(rng, 0.25f, 0.85f);
    p.curiosity = TraitRange(rng, 0.20f, 0.88f);
    p.sociability = TraitRange(rng, 0.20f, 0.90f);
    p.loyalty = TraitRange(rng, 0.45f, 0.95f);
    p.patience = TraitRange(rng, 0.25f, 0.85f);
    p.ambition = TraitRange(rng, 0.25f, 0.90f);
    p.caution = TraitRange(rng, 0.20f, 0.85f);
    p.generosity = TraitRange(rng, 0.25f, 0.88f);
    p.competitiveness = TraitRange(rng, 0.20f, 0.88f);
    p.humour = TraitRange(rng, 0.15f, 0.90f);
    p.independence = TraitRange(rng, 0.20f, 0.85f);
    p.discipline = TraitRange(rng, 0.30f, 0.90f);
    p.explorationPref = TraitRange(rng, 0.20f, 0.90f);
    p.riskTolerance = TraitRange(rng, 0.20f, 0.85f);

    // Subtle role-informed tendencies (1=tank, 2=healer, 3=dps).
    if (roleHint == 1U)
    {
        p.courage += 0.10f;
        p.discipline += 0.08f;
    }
    else if (roleHint == 2U)
    {
        p.patience += 0.08f;
        p.generosity += 0.08f;
        p.caution += 0.06f;
    }
    else if (roleHint == 3U)
    {
        p.competitiveness += 0.08f;
        p.ambition += 0.06f;
    }
    ClampPersonality(p);
    return p;
}

void ClampPersonality(PersonalityVector& p) noexcept
{
    auto clampF = [](float& v) noexcept
    {
        if (!std::isfinite(v))
            v = 0.50f;
        v = std::clamp(v, 0.0f, 1.0f);
    };
    clampF(p.courage);
    clampF(p.curiosity);
    clampF(p.sociability);
    clampF(p.loyalty);
    clampF(p.patience);
    clampF(p.ambition);
    clampF(p.caution);
    clampF(p.generosity);
    clampF(p.competitiveness);
    clampF(p.humour);
    clampF(p.independence);
    clampF(p.discipline);
    clampF(p.explorationPref);
    clampF(p.riskTolerance);
}

void ApplyPersonalityDrift(PersonalityVector& p, const PersonalityVector& delta, float rate) noexcept
{
    const float r = std::isfinite(rate) ? std::clamp(rate, 0.0f, 0.25f) : 0.0f;
    auto step = [r](float& cur, float d) noexcept
    {
        if (!std::isfinite(d))
            return;
        const float capped = std::clamp(d * r, -0.04f, 0.04f);
        cur += capped;
    };
    step(p.courage, delta.courage);
    step(p.curiosity, delta.curiosity);
    step(p.sociability, delta.sociability);
    step(p.loyalty, delta.loyalty);
    step(p.patience, delta.patience);
    step(p.ambition, delta.ambition);
    step(p.caution, delta.caution);
    step(p.generosity, delta.generosity);
    step(p.competitiveness, delta.competitiveness);
    step(p.humour, delta.humour);
    step(p.independence, delta.independence);
    step(p.discipline, delta.discipline);
    step(p.explorationPref, delta.explorationPref);
    step(p.riskTolerance, delta.riskTolerance);
    ClampPersonality(p);
}

void ClampNeeds(SimulatedNeeds& n) noexcept
{
    auto clampF = [](float& v) noexcept
    {
        if (!std::isfinite(v))
            v = 0.25f;
        v = std::clamp(v, 0.0f, 1.0f);
    };
    clampF(n.safety);
    clampF(n.rest);
    clampF(n.recovery);
    clampF(n.equipmentMaintenance);
    clampF(n.resourceAcquisition);
    clampF(n.progression);
    clampF(n.exploration);
    clampF(n.socialInteraction);
    clampF(n.achievement);
    clampF(n.companionship);
    clampF(n.novelty);
}

LivingBrainRuntime& LivingBrainRuntime::Instance()
{
    static LivingBrainRuntime s_instance;
    return s_instance;
}

float LivingBrainRuntime::Clamp01(float v) noexcept
{
    if (!std::isfinite(v))
        return 0.0f;
    return std::clamp(v, 0.0f, 1.0f);
}

std::string LivingBrainRuntime::SanitizeField(std::string_view raw, std::size_t maxLen)
{
    std::string out;
    out.reserve((std::min)(raw.size(), maxLen));
    for (unsigned char ch : raw)
    {
        if (out.size() >= maxLen)
            break;
        if (ch < 0x20 || ch == 0x7F)
            out.push_back(' ');
        else if (ch == '|' || ch == ';')
            out.push_back('/');
        else
            out.push_back(static_cast<char>(ch));
    }
    return out;
}

CompanionBrainProfile& LivingBrainRuntime::EnsureProfileLocked(uint64_t botGuid,
                                                               uint64_t ownerGuid,
                                                               uint32_t roleHint,
                                                               uint64_t nowMs)
{
    auto it = m_profiles.find(botGuid);
    if (it != m_profiles.end())
    {
        if (ownerGuid != 0 && it->second.ownerGuid == 0)
            it->second.ownerGuid = ownerGuid;
        return it->second;
    }

    CompanionBrainProfile prof{};
    prof.botGuid = botGuid;
    prof.ownerGuid = ownerGuid;
    prof.autonomy = AutonomyLevel::SemiAutonomous;
    prof.mood = "neutral";
    prof.confidence = 0.60f;
    prof.personality = InitialPersonalityFor(botGuid, roleHint);
    prof.updatedMs = nowMs;
    auto inserted = m_profiles.emplace(botGuid, std::move(prof));
    return inserted.first->second;
}

CompanionBrainProfile LivingBrainRuntime::EnsureProfile(uint64_t botGuid,
                                                        uint64_t ownerGuid,
                                                        uint32_t roleHint,
                                                        uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return EnsureProfileLocked(botGuid, ownerGuid, roleHint, nowMs);
}

CompanionBrainProfile LivingBrainRuntime::GetProfile(uint64_t botGuid) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_profiles.find(botGuid);
    if (it != m_profiles.end())
        return it->second;
    CompanionBrainProfile fallback{};
    fallback.botGuid = botGuid;
    fallback.personality = InitialPersonalityFor(botGuid, 0);
    return fallback;
}

bool LivingBrainRuntime::SetAutonomyLevel(uint64_t botGuid, AutonomyLevel level, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& prof = EnsureProfileLocked(botGuid, 0, 0, nowMs);
    prof.autonomy = level;
    prof.updatedMs = nowMs;
    return true;
}

AutonomyLevel LivingBrainRuntime::GetAutonomyLevel(uint64_t botGuid) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_profiles.find(botGuid);
    return it != m_profiles.end() ? it->second.autonomy : AutonomyLevel::SemiAutonomous;
}

void LivingBrainRuntime::UpdateNeeds(uint64_t botGuid, const SimulatedNeeds& needs, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& prof = EnsureProfileLocked(botGuid, 0, 0, nowMs);
    prof.needs = needs;
    ClampNeeds(prof.needs);
    prof.updatedMs = nowMs;
}

RelationshipState LivingBrainRuntime::RecordInteraction(uint64_t botGuid,
                                                        uint64_t peerGuid,
                                                        std::string_view peerKind,
                                                        float familiarityDelta,
                                                        float trustDelta,
                                                        float friendshipDelta,
                                                        float respectDelta,
                                                        bool sharedExperience,
                                                        bool cooperated,
                                                        uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& peerMap = m_relationships[botGuid];
    auto it = peerMap.find(peerGuid);
    if (it == peerMap.end())
    {
        if (peerMap.size() >= kMaxRelationshipsPerBot)
        {
            auto oldestIt = peerMap.begin();
            for (auto scan = peerMap.begin(); scan != peerMap.end(); ++scan)
            {
                if (scan->second.lastInteractionMs < oldestIt->second.lastInteractionMs)
                    oldestIt = scan;
            }
            peerMap.erase(oldestIt);
        }
        RelationshipState init{};
        init.botGuid = botGuid;
        init.peerGuid = peerGuid;
        init.peerKind = SanitizeField(peerKind.empty() ? "player" : peerKind, 24);
        it = peerMap.emplace(peerGuid, std::move(init)).first;
    }

    auto& rel = it->second;
    if (!peerKind.empty())
        rel.peerKind = SanitizeField(peerKind, 24);
    rel.familiarity = Clamp01(rel.familiarity + (std::isfinite(familiarityDelta) ? familiarityDelta : 0.0f));
    rel.trust = Clamp01(rel.trust + (std::isfinite(trustDelta) ? trustDelta : 0.0f));
    rel.friendship = Clamp01(rel.friendship + (std::isfinite(friendshipDelta) ? friendshipDelta : 0.0f));
    rel.respect = Clamp01(rel.respect + (std::isfinite(respectDelta) ? respectDelta : 0.0f));
    if (sharedExperience)
        ++rel.sharedExperiences;
    if (cooperated)
        ++rel.cooperationCount;
    if (rel.peerKind == "owner")
        rel.loyalty = Clamp01(rel.loyalty + (cooperated ? 0.01f : 0.0f));
    rel.lastInteractionMs = nowMs;
    return rel;
}

RelationshipState LivingBrainRuntime::GetRelationship(uint64_t botGuid, uint64_t peerGuid) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto botIt = m_relationships.find(botGuid);
    if (botIt != m_relationships.end())
    {
        auto peerIt = botIt->second.find(peerGuid);
        if (peerIt != botIt->second.end())
            return peerIt->second;
    }
    RelationshipState empty{};
    empty.botGuid = botGuid;
    empty.peerGuid = peerGuid;
    return empty;
}

std::vector<RelationshipState> LivingBrainRuntime::GetRelationships(uint64_t botGuid, std::size_t maxCount) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<RelationshipState> out;
    auto botIt = m_relationships.find(botGuid);
    if (botIt == m_relationships.end())
        return out;
    out.reserve(botIt->second.size());
    for (const auto& kv : botIt->second)
        out.push_back(kv.second);
    std::sort(out.begin(), out.end(), [](const RelationshipState& a, const RelationshipState& b) {
        return a.lastInteractionMs > b.lastInteractionMs;
    });
    if (out.size() > maxCount)
        out.resize(maxCount);
    return out;
}

BrainMemoryEntry LivingBrainRuntime::AddMemory(uint64_t botGuid,
                                               uint64_t peerGuid,
                                               MemoryCategory category,
                                               MemoryProvenance provenance,
                                               float confidence,
                                               uint8_t importance,
                                               std::string_view summary,
                                               std::string_view tags,
                                               uint64_t nowMs,
                                               uint64_t expiresMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string cleanSummary = SanitizeField(summary, 320);
    const std::string cleanTags = SanitizeField(tags, 160);
    auto& q = m_memories[botGuid];

    // Deduplicate identical recent summaries for the same (category, peerGuid).
    for (auto it = q.rbegin(); it != q.rend(); ++it)
    {
        if (it->category == category && it->peerGuid == peerGuid && it->summary == cleanSummary)
        {
            it->importance = (std::max)(it->importance, std::clamp<uint8_t>(importance, 1, 5));
            it->createdMs = nowMs;
            // Never allow an LLM hypothesis to overwrite a verified event's provenance or raise its confidence.
            if (static_cast<uint8_t>(provenance) < static_cast<uint8_t>(it->provenance))
                it->provenance = provenance;
            if (static_cast<uint8_t>(provenance) <= static_cast<uint8_t>(it->provenance))
                it->confidence = (std::max)(it->confidence, Clamp01(confidence));
            return *it;
        }
    }

    BrainMemoryEntry entry{};
    entry.id = m_nextMemoryId++;
    entry.botGuid = botGuid;
    entry.peerGuid = peerGuid;
    entry.category = category;
    entry.provenance = provenance;
    entry.confidence = Clamp01(confidence);
    entry.importance = std::clamp<uint8_t>(importance, 1, 5);
    entry.summary = cleanSummary;
    entry.tags = cleanTags;
    entry.createdMs = nowMs;
    entry.expiresMs = expiresMs;

    q.push_back(entry);
    while (q.size() > kMaxMemoriesPerBot)
    {
        // Prefer evicting the lowest-importance oldest entry.
        auto victim = q.begin();
        for (auto scan = q.begin(); scan != q.end(); ++scan)
        {
            if (scan->importance < victim->importance)
                victim = scan;
        }
        q.erase(victim);
    }
    return entry;
}

std::vector<BrainMemoryEntry> LivingBrainRuntime::QueryMemories(uint64_t botGuid,
                                                                uint64_t peerGuid,
                                                                bool filterByCategory,
                                                                MemoryCategory category,
                                                                std::size_t maxCount,
                                                                uint64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<BrainMemoryEntry> out;
    auto it = m_memories.find(botGuid);
    if (it == m_memories.end())
        return out;

    for (auto rit = it->second.rbegin(); rit != it->second.rend(); ++rit)
    {
        if (rit->expiresMs != 0 && nowMs != 0 && nowMs >= rit->expiresMs)
            continue;
        if (rit->peerGuid != 0 && rit->peerGuid != peerGuid)
            continue;
        if (filterByCategory && rit->category != category)
            continue;
        out.push_back(*rit);
        if (out.size() >= maxCount)
            break;
    }
    return out;
}

std::vector<BrainMemoryEntry> LivingBrainRuntime::GetAllMemories(uint64_t botGuid,
                                                                 std::size_t maxCount) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<BrainMemoryEntry> out;
    auto it = m_memories.find(botGuid);
    if (it == m_memories.end())
        return out;

    for (auto rit = it->second.rbegin(); rit != it->second.rend(); ++rit)
    {
        out.push_back(*rit);
        if (out.size() >= maxCount)
            break;
    }
    return out;
}

TacticalExperience LivingBrainRuntime::RecordTacticalOutcome(uint64_t botGuid,
                                                             std::string_view contextKey,
                                                             bool succeeded,
                                                             std::string_view strategy,
                                                             std::string_view failureReason,
                                                             uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string key = SanitizeField(contextKey.empty() ? "general" : contextKey, 96);
    auto& botMap = m_tactics[botGuid];
    auto it = botMap.find(key);
    if (it == botMap.end())
    {
        if (botMap.size() >= kMaxTacticsPerBot)
        {
            auto oldestIt = botMap.begin();
            for (auto scan = botMap.begin(); scan != botMap.end(); ++scan)
            {
                if (scan->second.updatedMs < oldestIt->second.updatedMs)
                    oldestIt = scan;
            }
            botMap.erase(oldestIt);
        }
        TacticalExperience init{};
        init.contextKey = key;
        it = botMap.emplace(key, std::move(init)).first;
    }

    auto& tx = it->second;
    if (succeeded)
    {
        ++tx.successCount;
        tx.confidence = Clamp01(tx.confidence + 0.10f * (1.0f - tx.confidence));
        if (!strategy.empty())
            tx.preferredStrategy = SanitizeField(strategy, 64);
        tx.lastOutcome = "success";
        tx.lastFailureReason.clear();
        tx.cooldownUntilMs = 0;
    }
    else
    {
        ++tx.failureCount;
        tx.confidence = Clamp01(tx.confidence - 0.12f * tx.confidence);
        tx.lastOutcome = "failure";
        tx.lastFailureReason = SanitizeField(failureReason, 160);
        // Bounded exponential failure cooldown (30s, 60s, 120s, max 5m) only after repeated failures.
        if (tx.failureCount >= 2U)
        {
            const uint32_t shift = (std::min)(tx.failureCount - 2U, 4U);
            const uint64_t backoffMs = (std::min)(30000ULL << shift, 300000ULL);
            tx.cooldownUntilMs = nowMs + backoffMs;
        }
    }
    tx.updatedMs = nowMs;
    return tx;
}

TacticalExperience LivingBrainRuntime::GetTacticalExperience(uint64_t botGuid, std::string_view contextKey) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string key = SanitizeField(contextKey.empty() ? "general" : contextKey, 96);
    auto botIt = m_tactics.find(botGuid);
    if (botIt != m_tactics.end())
    {
        auto it = botIt->second.find(key);
        if (it != botIt->second.end())
            return it->second;
    }
    TacticalExperience empty{};
    empty.contextKey = key;
    return empty;
}

std::vector<TacticalExperience> LivingBrainRuntime::GetAllTactics(uint64_t botGuid) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<TacticalExperience> out;
    auto botIt = m_tactics.find(botGuid);
    if (botIt == m_tactics.end())
        return out;
    out.reserve(botIt->second.size());
    for (const auto& kv : botIt->second)
        out.push_back(kv.second);
    return out;
}

bool LivingBrainRuntime::IsContextOnFailureCooldown(uint64_t botGuid, std::string_view contextKey, uint64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string key = SanitizeField(contextKey.empty() ? "general" : contextKey, 96);
    auto botIt = m_tactics.find(botGuid);
    if (botIt == m_tactics.end())
        return false;
    auto it = botIt->second.find(key);
    return it != botIt->second.end() && it->second.cooldownUntilMs > nowMs;
}

CompanionAmbition LivingBrainRuntime::AddOrUpdateAmbition(uint64_t botGuid,
                                                          AmbitionHorizon horizon,
                                                          std::string_view goalType,
                                                          std::string_view targetRef,
                                                          std::string_view title,
                                                          uint8_t priority,
                                                          uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& q = m_ambitions[botGuid];
    const std::string gType = SanitizeField(goalType, 32);
    const std::string tRef = SanitizeField(targetRef, 64);
    const std::string cleanTitle = SanitizeField(title, 120);

    for (auto& amb : q)
    {
        if (amb.horizon == horizon && amb.goalType == gType && amb.targetRef == tRef &&
            (amb.status == AmbitionStatus::Active || amb.status == AmbitionStatus::Suspended))
        {
            amb.title = cleanTitle;
            amb.priority = std::clamp<uint8_t>(priority, 0, 100);
            amb.updatedMs = nowMs;
            return amb;
        }
    }

    CompanionAmbition amb{};
    amb.id = m_nextAmbitionId++;
    amb.botGuid = botGuid;
    amb.horizon = horizon;
    amb.goalType = gType;
    amb.targetRef = tRef;
    amb.title = cleanTitle;
    amb.status = AmbitionStatus::Active;
    amb.priority = std::clamp<uint8_t>(priority, 0, 100);
    amb.updatedMs = nowMs;

    q.push_back(amb);
    while (q.size() > kMaxAmbitionsPerBot)
    {
        auto victim = q.begin();
        for (auto scan = q.begin(); scan != q.end(); ++scan)
        {
            const bool scanTerminal = (scan->status != AmbitionStatus::Active && scan->status != AmbitionStatus::Suspended);
            const bool victimTerminal = (victim->status != AmbitionStatus::Active && victim->status != AmbitionStatus::Suspended);
            if (scanTerminal && !victimTerminal)
                victim = scan;
            else if (scanTerminal == victimTerminal && scan->updatedMs < victim->updatedMs)
                victim = scan;
        }
        q.erase(victim);
    }
    return amb;
}

bool LivingBrainRuntime::SuspendActiveAmbitions(uint64_t botGuid, std::string_view resumeNote, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_ambitions.find(botGuid);
    if (it == m_ambitions.end())
        return false;
    bool any = false;
    const std::string note = SanitizeField(resumeNote, 160);
    for (auto& amb : it->second)
    {
        if (amb.status == AmbitionStatus::Active)
        {
            amb.status = AmbitionStatus::Suspended;
            amb.resumeNote = note;
            amb.updatedMs = nowMs;
            any = true;
        }
    }
    return any;
}

bool LivingBrainRuntime::ResumeSuspendedAmbition(uint64_t botGuid, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_ambitions.find(botGuid);
    if (it == m_ambitions.end())
        return false;
    CompanionAmbition* best = nullptr;
    for (auto& amb : it->second)
    {
        if (amb.status == AmbitionStatus::Suspended && amb.cooldownUntilMs <= nowMs)
        {
            if (!best || amb.priority > best->priority)
                best = &amb;
        }
    }
    if (!best)
        return false;
    best->status = AmbitionStatus::Active;
    best->updatedMs = nowMs;
    return true;
}

bool LivingBrainRuntime::CompleteAmbition(uint64_t botGuid, uint64_t ambitionId, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_ambitions.find(botGuid);
    if (it == m_ambitions.end())
        return false;
    for (auto& amb : it->second)
    {
        if (amb.id == ambitionId)
        {
            amb.status = AmbitionStatus::Completed;
            amb.progressPct = 100;
            amb.updatedMs = nowMs;
            return true;
        }
    }
    return false;
}

bool LivingBrainRuntime::CancelAmbition(uint64_t botGuid, uint64_t ambitionId, std::string_view reason,
                                        uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto const it = m_ambitions.find(botGuid);
    if (it == m_ambitions.end())
        return false;
    for (auto& ambition : it->second)
    {
        if (ambition.id == ambitionId && ambition.status == AmbitionStatus::Active)
        {
            ambition.status = AmbitionStatus::Cancelled;
            ambition.resumeNote = SanitizeField(reason, 160);
            ambition.updatedMs = nowMs;
            return true;
        }
    }
    return false;
}

bool LivingBrainRuntime::FailAmbition(uint64_t botGuid, uint64_t ambitionId, std::string_view reason, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_ambitions.find(botGuid);
    if (it == m_ambitions.end())
        return false;
    for (auto& amb : it->second)
    {
        if (amb.id == ambitionId)
        {
            ++amb.failureCount;
            amb.status = AmbitionStatus::Failed;
            amb.resumeNote = SanitizeField(reason, 160);
            const uint32_t shift = (std::min)(amb.failureCount, 4U);
            amb.cooldownUntilMs = nowMs + (std::min)(30000ULL << shift, 300000ULL);
            amb.updatedMs = nowMs;
            return true;
        }
    }
    return false;
}

std::vector<CompanionAmbition> LivingBrainRuntime::GetAmbitions(uint64_t botGuid, bool activeOrSuspendedOnly) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<CompanionAmbition> out;
    auto it = m_ambitions.find(botGuid);
    if (it == m_ambitions.end())
        return out;
    for (const auto& amb : it->second)
    {
        if (activeOrSuspendedOnly &&
            amb.status != AmbitionStatus::Active &&
            amb.status != AmbitionStatus::Suspended)
            continue;
        out.push_back(amb);
    }
    std::sort(out.begin(), out.end(), [](const CompanionAmbition& a, const CompanionAmbition& b) {
        return a.priority > b.priority;
    });
    return out;
}

ActivityChoice LivingBrainRuntime::SelectNextActivity(const ActivityContext& ctx)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& prof = EnsureProfileLocked(ctx.botGuid, 0, 0, ctx.nowMs);
    const auto& p = prof.personality;
    const auto& n = prof.needs;

    auto finish = [&](std::string act, float score, std::string reason, uint8_t tier)
    {
        prof.lastActivity = act;
        prof.lastDecisionReason = reason;
        prof.currentIntention = act;
        prof.lastDecisionMs = ctx.nowMs;
        prof.updatedMs = ctx.nowMs;
        ActivityChoice choice{};
        choice.activity = std::move(act);
        choice.score = score;
        choice.reason = std::move(reason);
        choice.tier = tier;
        return choice;
    };

    // Priority 1: Explicit owner commands always override autonomy (all levels 0..4).
    if (ctx.hasOwnerCommand)
        return finish("follow_owner", 1.0f, "owner_command_priority", 0);

    // Priority 2: Immediate combat & survival reflexes.
    if (ctx.inCombat)
        return finish("combat_reflex", 0.98f, "native_combat_reflex", 0);

    if (prof.autonomy == AutonomyLevel::Manual)
        return finish("await_owner", 0.90f, "manual_autonomy_level", 1);

    const float cautionRecoverThresh = 35.0f + p.caution * 30.0f; // 35%..65%
    if (ctx.hpPct < cautionRecoverThresh || ctx.manaPct < 25.0f)
        return finish("recover", 0.92f, "survival_recovery_threshold", 0);

    // Routine maintenance & deterministic personality-weighted scoring.
    ActivityChoice best{"rest", 0.25f + n.rest * 0.25f, "default_rest", 1};
    auto consider = [&](const char* name, float score, const char* reason, uint8_t tier)
    {
        if (score > best.score)
        {
            best.activity = name;
            best.score = score;
            best.reason = reason;
            best.tier = tier;
        }
    };

    if (ctx.durabilityPct < (30.0f + p.discipline * 25.0f))
        consider("repair", 0.72f + p.discipline * 0.22f + n.equipmentMaintenance * 0.15f, "equipment_maintenance", 1);

    if (ctx.freeBagSlots <= 2U)
        consider("sell_inventory", 0.68f + p.discipline * 0.18f, "low_bag_space", 1);

    if (ctx.hasResumableGoal)
        consider("resume_goal", 0.62f + p.ambition * 0.20f + p.patience * 0.12f, "resume_interrupted_goal", 1);

    if (prof.autonomy >= AutonomyLevel::SemiAutonomous)
    {
        if (ctx.hasQuestAvailable)
            consider("quest", 0.45f + p.ambition * 0.30f + n.progression * 0.22f, "personality_ambition_quest", 1);

        if (ctx.hasUnexploredNearby)
            consider("explore", 0.40f + p.curiosity * 0.30f + p.explorationPref * 0.25f + n.exploration * 0.18f, "personality_curiosity_explore", 1);

        if (ctx.hasGatherNodeNearby)
            consider("gather", 0.38f + p.patience * 0.28f + n.resourceAcquisition * 0.22f, "personality_resource_gather", 1);

        consider("socialize", 0.30f + p.sociability * 0.36f + n.socialInteraction * 0.24f, "personality_social_drive", 1);
    }

    if (prof.autonomy >= AutonomyLevel::Autonomous && ctx.hasPartyReadyForDungeon)
    {
        consider("dungeon", 0.50f + p.courage * 0.25f + p.competitiveness * 0.20f + n.achievement * 0.18f, "autonomous_party_dungeon", 2);
    }

    return finish(best.activity, best.score, best.reason, best.tier);
}

bool LivingBrainRuntime::ReflectOnEvent(const SignificantEvent& ev)
{
    if (ev.importance < 3U)
        return false; // Selective reflection only.

    std::lock_guard<std::mutex> lock(m_mutex);
    auto& prof = EnsureProfileLocked(ev.botGuid, 0, 0, ev.nowMs);
    prof.lastReflectionMs = ev.nowMs;

    PersonalityVector drift{};
    if (ev.succeeded)
    {
        prof.confidence = Clamp01(prof.confidence + 0.04f);
        if (ev.eventType == "boss_kill" || ev.eventType == "dungeon_clear" || ev.eventType == "goal_complete")
        {
            prof.mood = "proud";
            drift.courage = 0.08f;
            drift.ambition = 0.06f;
        }
        else if (ev.eventType == "social_help")
        {
            prof.mood = "cheerful";
            drift.sociability = 0.06f;
            drift.generosity = 0.06f;
        }
    }
    else
    {
        prof.confidence = Clamp01(prof.confidence - 0.05f);
        if (ev.eventType == "wipe" || ev.eventType == "death")
        {
            prof.mood = "cautious";
            drift.caution = 0.08f;
            drift.riskTolerance = -0.06f;
        }
        else
        {
            prof.mood = "determined";
            drift.patience = 0.05f;
        }
    }
    ApplyPersonalityDrift(prof.personality, drift, 0.10f);

    // Record episodic memory directly under lock-safe local state.
    BrainMemoryEntry mem{};
    mem.id = m_nextMemoryId++;
    mem.botGuid = ev.botGuid;
    mem.peerGuid = ev.peerGuid;
    mem.category = (ev.eventType == "wipe" || ev.eventType == "boss_kill")
                       ? MemoryCategory::Tactical
                       : MemoryCategory::Episodic;
    mem.provenance = MemoryProvenance::VerifiedEvent;
    mem.confidence = 1.0f;
    mem.importance = std::clamp<uint8_t>(ev.importance, 1, 5);
    mem.summary = SanitizeField(ev.eventType + ": " + ev.detail, 320);
    mem.tags = SanitizeField(ev.contextKey, 160);
    mem.createdMs = ev.nowMs;
    auto& q = m_memories[ev.botGuid];
    q.push_back(std::move(mem));
    while (q.size() > kMaxMemoriesPerBot)
    {
        auto victim = q.begin();
        for (auto scan = q.begin(); scan != q.end(); ++scan)
        {
            if (scan->importance < victim->importance)
                victim = scan;
        }
        q.erase(victim);
    }

    prof.updatedMs = ev.nowMs;
    return true;
}

SocialSuggestion LivingBrainRuntime::EvaluateSocialInitiative(const ActivityContext& ctx,
                                                              uint64_t peerGuid,
                                                              uint64_t minCooldownMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    SocialSuggestion out{};
    auto& prof = EnsureProfileLocked(ctx.botGuid, 0, 0, ctx.nowMs);
    if (prof.autonomy < AutonomyLevel::Assisted || ctx.inCombat)
    {
        out.reason = "autonomy_or_combat_gate";
        return out;
    }

    // Sociability scales cooldown modestly while keeping chatter bounded.
    const float socialFactor = 0.70f + (1.0f - prof.personality.sociability) * 0.60f;
    const uint64_t effectiveCd = static_cast<uint64_t>(static_cast<double>(minCooldownMs) * socialFactor);
    if (prof.lastSocialInitiativeMs != 0 && ctx.nowMs < prof.lastSocialInitiativeMs + effectiveCd)
    {
        out.reason = "cooldown";
        return out;
    }

    if (ctx.durabilityPct < 35.0f)
    {
        out.shouldSpeak = true;
        out.topic = "repair";
        out.line = "My gear is getting worn down — mind if we swing by a repair NPC soon?";
        out.reason = "low_durability";
    }
    else if (ctx.hasPartyReadyForDungeon && prof.personality.courage >= 0.45f)
    {
        out.shouldSpeak = true;
        out.topic = "dungeon";
        out.line = "Party looks ready — want to push into a dungeon run?";
        out.reason = "party_ready";
    }
    else if (ctx.hasResumableGoal)
    {
        out.shouldSpeak = true;
        out.topic = "unfinished_goal";
        out.line = "Whenever you're ready, I still have an unfinished objective we can wrap up.";
        out.reason = "resumable_goal";
    }
    else if (prof.mood == "cautious" && peerGuid != 0)
    {
        out.shouldSpeak = true;
        out.topic = "concern";
        out.line = "That last pull was rough. Let's regroup and take a careful approach next time.";
        out.reason = "post_wipe_concern";
    }
    else if (ctx.hasQuestAvailable && prof.personality.sociability >= 0.55f)
    {
        out.shouldSpeak = true;
        out.topic = "quest";
        out.line = "I spotted a quest lead nearby if you feel like tackling it together.";
        out.reason = "quest_opportunity";
    }

    if (out.shouldSpeak)
        prof.lastSocialInitiativeMs = ctx.nowMs;
    return out;
}

std::vector<std::string> LivingBrainRuntime::BuildBrainInspectorLines(uint64_t botGuid, uint64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::string> lines;
    auto it = m_profiles.find(botGuid);
    CompanionBrainProfile prof{};
    if (it != m_profiles.end())
        prof = it->second;
    else
    {
        prof.botGuid = botGuid;
        prof.personality = InitialPersonalityFor(botGuid, 0);
    }

    std::ostringstream b;
    b << "BRAIN|bot=" << botGuid
      << "|autonomy=" << AutonomyLevelToString(prof.autonomy)
      << "|mood=" << prof.mood
      << "|conf=" << FormatPct(prof.confidence)
      << "|intention=" << (prof.currentIntention.empty() ? "none" : prof.currentIntention)
      << "|activity=" << (prof.lastActivity.empty() ? "idle" : prof.lastActivity)
      << "|reason=" << (prof.lastDecisionReason.empty() ? "none" : prof.lastDecisionReason);
    lines.push_back(b.str());

    std::ostringstream p;
    p << "PERS|courage=" << FormatPct(prof.personality.courage)
      << "|curiosity=" << FormatPct(prof.personality.curiosity)
      << "|social=" << FormatPct(prof.personality.sociability)
      << "|loyalty=" << FormatPct(prof.personality.loyalty)
      << "|caution=" << FormatPct(prof.personality.caution)
      << "|ambition=" << FormatPct(prof.personality.ambition)
      << "|discipline=" << FormatPct(prof.personality.discipline)
      << "|explore=" << FormatPct(prof.personality.explorationPref)
      << "|risk=" << FormatPct(prof.personality.riskTolerance);
    lines.push_back(p.str());

    std::ostringstream n;
    n << "NEEDS|safety=" << FormatPct(prof.needs.safety)
      << "|rest=" << FormatPct(prof.needs.rest)
      << "|recover=" << FormatPct(prof.needs.recovery)
      << "|repair=" << FormatPct(prof.needs.equipmentMaintenance)
      << "|prog=" << FormatPct(prof.needs.progression)
      << "|explore=" << FormatPct(prof.needs.exploration)
      << "|social=" << FormatPct(prof.needs.socialInteraction);
    lines.push_back(n.str());

    auto ambIt = m_ambitions.find(botGuid);
    if (ambIt != m_ambitions.end())
    {
        std::size_t emitted = 0;
        for (const auto& amb : ambIt->second)
        {
            if (amb.status != AmbitionStatus::Active && amb.status != AmbitionStatus::Suspended)
                continue;
            std::ostringstream a;
            a << "AMB|id=" << amb.id
              << "|horizon=" << AmbitionHorizonToString(amb.horizon)
              << "|type=" << amb.goalType
              << "|status=" << AmbitionStatusToString(amb.status)
              << "|prio=" << static_cast<int>(amb.priority)
              << "|pct=" << static_cast<int>(amb.progressPct)
              << "|title=" << amb.title;
            lines.push_back(a.str());
            if (++emitted >= 4)
                break;
        }
    }

    auto relIt = m_relationships.find(botGuid);
    if (relIt != m_relationships.end())
    {
        std::size_t emitted = 0;
        for (const auto& kv : relIt->second)
        {
            const auto& r = kv.second;
            std::ostringstream rs;
            rs << "REL|peer=" << r.peerGuid
               << "|kind=" << r.peerKind
               << "|fam=" << FormatPct(r.familiarity)
               << "|trust=" << FormatPct(r.trust)
               << "|friend=" << FormatPct(r.friendship)
               << "|shared=" << r.sharedExperiences;
            lines.push_back(rs.str());
            if (++emitted >= 4)
                break;
        }
    }

    auto txIt = m_tactics.find(botGuid);
    if (txIt != m_tactics.end())
    {
        std::size_t emitted = 0;
        for (const auto& kv : txIt->second)
        {
            const auto& tx = kv.second;
            std::ostringstream ts;
            ts << "LEARN|ctx=" << tx.contextKey
               << "|ok=" << tx.successCount
               << "|fail=" << tx.failureCount
               << "|conf=" << FormatPct(tx.confidence)
               << "|cd=" << (tx.cooldownUntilMs > nowMs ? 1 : 0);
            lines.push_back(ts.str());
            if (++emitted >= 4)
                break;
        }
    }

    return lines;
}

std::vector<uint64_t> LivingBrainRuntime::GetLoadedBotGuids() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::unordered_set<uint64_t> unique;
    for (const auto& kv : m_profiles)
        unique.insert(kv.first);
    for (const auto& kv : m_relationships)
        unique.insert(kv.first);
    for (const auto& kv : m_memories)
        unique.insert(kv.first);
    for (const auto& kv : m_tactics)
        unique.insert(kv.first);
    for (const auto& kv : m_ambitions)
        unique.insert(kv.first);
    std::vector<uint64_t> out;
    out.reserve(unique.size());
    for (uint64_t guid : unique)
        out.push_back(guid);
    return out;
}

void LivingBrainRuntime::ImportProfile(const CompanionBrainProfile& profile)
{
    if (profile.botGuid == 0ULL)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    CompanionBrainProfile copy = profile;
    copy.mood = SanitizeField(copy.mood.empty() ? "neutral" : copy.mood, 24);
    copy.confidence = Clamp01(copy.confidence);
    ClampPersonality(copy.personality);
    ClampNeeds(copy.needs);
    m_profiles[copy.botGuid] = std::move(copy);
}

void LivingBrainRuntime::ImportRelationship(const RelationshipState& rel)
{
    if (rel.botGuid == 0ULL || rel.peerGuid == 0ULL)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& peerMap = m_relationships[rel.botGuid];
    if (peerMap.find(rel.peerGuid) == peerMap.end() && peerMap.size() >= kMaxRelationshipsPerBot)
    {
        auto oldestIt = peerMap.begin();
        for (auto scan = peerMap.begin(); scan != peerMap.end(); ++scan)
        {
            if (scan->second.lastInteractionMs < oldestIt->second.lastInteractionMs)
                oldestIt = scan;
        }
        peerMap.erase(oldestIt);
    }
    RelationshipState copy = rel;
    copy.peerKind = SanitizeField(copy.peerKind.empty() ? "player" : copy.peerKind, 24);
    copy.familiarity = Clamp01(copy.familiarity);
    copy.trust = Clamp01(copy.trust);
    copy.loyalty = Clamp01(copy.loyalty);
    copy.friendship = Clamp01(copy.friendship);
    copy.respect = Clamp01(copy.respect);
    peerMap[copy.peerGuid] = std::move(copy);
}

void LivingBrainRuntime::ImportMemory(const BrainMemoryEntry& entry)
{
    if (entry.botGuid == 0ULL)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    BrainMemoryEntry copy = entry;
    if (copy.id >= m_nextMemoryId)
        m_nextMemoryId = copy.id + 1ULL;
    copy.confidence = Clamp01(copy.confidence);
    copy.importance = std::clamp<uint8_t>(copy.importance, 1, 5);
    copy.summary = SanitizeField(copy.summary, 320);
    copy.tags = SanitizeField(copy.tags, 160);

    auto& q = m_memories[copy.botGuid];
    if (copy.id != 0ULL)
    {
        for (auto& existing : q)
        {
            if (existing.id == copy.id)
            {
                existing = std::move(copy);
                return;
            }
        }
    }
    q.push_back(std::move(copy));
    while (q.size() > kMaxMemoriesPerBot)
    {
        auto victim = q.begin();
        for (auto scan = q.begin(); scan != q.end(); ++scan)
        {
            if (scan->importance < victim->importance)
                victim = scan;
        }
        q.erase(victim);
    }
}

void LivingBrainRuntime::ImportTacticalExperience(uint64_t botGuid, const TacticalExperience& exp)
{
    if (botGuid == 0ULL || exp.contextKey.empty())
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& botMap = m_tactics[botGuid];
    const std::string key = SanitizeField(exp.contextKey, 96);
    if (botMap.find(key) == botMap.end() && botMap.size() >= kMaxTacticsPerBot)
    {
        auto oldestIt = botMap.begin();
        for (auto scan = botMap.begin(); scan != botMap.end(); ++scan)
        {
            if (scan->second.updatedMs < oldestIt->second.updatedMs)
                oldestIt = scan;
        }
        botMap.erase(oldestIt);
    }
    TacticalExperience copy = exp;
    copy.contextKey = key;
    copy.confidence = Clamp01(copy.confidence);
    copy.preferredStrategy = SanitizeField(copy.preferredStrategy, 64);
    copy.lastOutcome = SanitizeField(copy.lastOutcome.empty() ? "unknown" : copy.lastOutcome, 24);
    copy.lastFailureReason = SanitizeField(copy.lastFailureReason, 160);
    botMap[key] = std::move(copy);
}

void LivingBrainRuntime::ImportAmbition(const CompanionAmbition& amb)
{
    if (amb.botGuid == 0ULL)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    CompanionAmbition copy = amb;
    if (copy.id >= m_nextAmbitionId)
        m_nextAmbitionId = copy.id + 1ULL;
    copy.goalType = SanitizeField(copy.goalType, 32);
    copy.targetRef = SanitizeField(copy.targetRef, 64);
    copy.title = SanitizeField(copy.title, 120);
    copy.priority = std::clamp<uint8_t>(copy.priority, 0, 100);
    copy.progressPct = std::clamp<uint8_t>(copy.progressPct, 0, 100);
    copy.resumeNote = SanitizeField(copy.resumeNote, 160);

    auto& q = m_ambitions[copy.botGuid];
    if (copy.id != 0ULL)
    {
        for (auto& existing : q)
        {
            if (existing.id == copy.id)
            {
                existing = std::move(copy);
                return;
            }
        }
    }
    q.push_back(std::move(copy));
    while (q.size() > kMaxAmbitionsPerBot)
    {
        auto victim = q.begin();
        for (auto scan = q.begin(); scan != q.end(); ++scan)
        {
            const bool scanTerminal = (scan->status != AmbitionStatus::Active && scan->status != AmbitionStatus::Suspended);
            const bool victimTerminal = (victim->status != AmbitionStatus::Active && victim->status != AmbitionStatus::Suspended);
            if (scanTerminal && !victimTerminal)
                victim = scan;
            else if (scanTerminal == victimTerminal && scan->updatedMs < victim->updatedMs)
                victim = scan;
        }
        q.erase(victim);
    }
}

void LivingBrainRuntime::ClearBot(uint64_t botGuid)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_profiles.erase(botGuid);
    m_relationships.erase(botGuid);
    m_memories.erase(botGuid);
    m_tactics.erase(botGuid);
    m_ambitions.erase(botGuid);
}

void LivingBrainRuntime::ResetAll()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_profiles.clear();
    m_relationships.clear();
    m_memories.clear();
    m_tactics.clear();
    m_ambitions.clear();
    m_nextMemoryId = 1;
    m_nextAmbitionId = 1;
}

} // namespace LivingBrain
} // namespace AzerothFriend
