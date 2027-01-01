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

#include "AzerothFriendAiMmoBridge.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace AzerothFriend
{
namespace AiMmo
{

namespace
{

constexpr float kMinDriveFloor = 0.01f;
constexpr uint64_t kMsPerHour = 3600ULL * 1000ULL;
constexpr uint32_t kMinutesPerDay = 1440U;

float ClampFloat(float value, float lo, float hi) noexcept
{
    if (!std::isfinite(value))
        return lo;
    return (std::max)(lo, (std::min)(hi, value));
}

double ClampDouble(double value, double lo, double hi) noexcept
{
    if (!std::isfinite(value))
        return lo;
    return (std::max)(lo, (std::min)(hi, value));
}

float UnitFloatFromHash(uint64_t value) noexcept
{
    constexpr double kInv53 = 1.0 / 9007199254740992.0; // 2^53
    return static_cast<float>(static_cast<double>(value >> 11) * kInv53);
}

bool IsAsciiSpace(unsigned char ch) noexcept
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
}

char AsciiToLower(unsigned char ch) noexcept
{
    if (ch >= 'A' && ch <= 'Z')
        return static_cast<char>(ch + ('a' - 'A'));
    return static_cast<char>(ch);
}

std::size_t Utf8CharLength(unsigned char lead) noexcept
{
    if ((lead & 0x80U) == 0x00U)
        return 1;
    if ((lead & 0xE0U) == 0xC0U)
        return 2;
    if ((lead & 0xF0U) == 0xE0U)
        return 3;
    if ((lead & 0xF8U) == 0xF0U)
        return 4;
    return 1;
}

std::string SanitizeDiagToken(std::string_view input, std::size_t maxLen = 24)
{
    std::string out;
    out.reserve((std::min)(input.size(), maxLen));
    for (std::size_t i = 0; i < input.size() && out.size() < maxLen; ++i)
    {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        const bool safe =
            (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || c == '.' || c == ':' || c == '/';
        out.push_back(safe ? static_cast<char>(c) : '_');
    }
    return out.empty() ? std::string("none") : out;
}

bool ContainsToken(std::string_view haystack, std::string_view needle) noexcept
{
    return haystack.find(needle) != std::string_view::npos;
}

int32_t ClampInt32(int32_t value, int32_t lo, int32_t hi) noexcept
{
    return (std::max)(lo, (std::min)(hi, value));
}

uint32_t ClampUint32(uint32_t value, uint32_t lo, uint32_t hi) noexcept
{
    return (std::max)(lo, (std::min)(hi, value));
}

std::string ToLowerAscii(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for (char c : input)
        out.push_back(AsciiToLower(static_cast<unsigned char>(c)));
    return out;
}

std::string SanitizeFreeText(std::string_view input, std::size_t maxLen)
{
    std::string out;
    out.reserve((std::min)(input.size(), maxLen));
    bool lastWasSpace = false;
    std::size_t i = 0;
    while (i < input.size() && out.size() < maxLen)
    {
        const unsigned char ch = static_cast<unsigned char>(input[i]);
        if (ch < 0x80U)
        {
            if (ch == '|' || ch == '\r' || ch == '\n' || ch == '\t' || ch < 0x20U || ch == 0x7FU)
            {
                if (!out.empty() && !lastWasSpace && out.size() < maxLen)
                {
                    out.push_back(' ');
                    lastWasSpace = true;
                }
            }
            else if (ch == ' ')
            {
                if (!out.empty() && !lastWasSpace && out.size() < maxLen)
                {
                    out.push_back(' ');
                    lastWasSpace = true;
                }
            }
            else
            {
                out.push_back(static_cast<char>(ch));
                lastWasSpace = false;
            }
            ++i;
        }
        else
        {
            const std::size_t charLen = (std::min)(Utf8CharLength(ch), input.size() - i);
            if (out.size() + charLen > maxLen)
                break;
            out.append(input.data() + i, charLen);
            lastWasSpace = false;
            i += charLen;
        }
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

std::string SanitizeEnvVarName(std::string_view input)
{
    std::string out;
    out.reserve((std::min)(input.size(), static_cast<std::size_t>(64)));
    for (std::size_t i = 0; i < input.size() && out.size() < 64U; ++i)
    {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        const bool ok =
            (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') ||
            c == '_';
        if (ok)
            out.push_back(static_cast<char>(c));
    }
    return out.empty() ? std::string("AIMMO_SIDECAR_TOKEN") : out;
}

std::string SanitizeRouterUrl(std::string_view input)
{
    std::string clean = SanitizeFreeText(input, 200U);
    if (clean.empty())
        return std::string("http://127.0.0.1:8787");

    // Strip any URL userinfo (user:pass@) so credentials never enter config telemetry.
    const std::size_t schemePos = clean.find("://");
    if (schemePos != std::string::npos)
    {
        const std::size_t authorityStart = schemePos + 3U;
        const std::size_t pathStart = clean.find('/', authorityStart);
        const std::size_t atPos = clean.find('@', authorityStart);
        if (atPos != std::string::npos && (pathStart == std::string::npos || atPos < pathStart))
            clean.erase(authorityStart, (atPos + 1U) - authorityStart);
    }
    return clean;
}

std::string NormalizeEventCategory(std::string_view category)
{
    const std::string lower = ToLowerAscii(category);
    if (lower == "decision" || lower == "fallback" || lower == "chat" ||
        lower == "budget" || lower == "market" || lower == "system")
        return lower;
    return std::string("system");
}

bool ParseUint32Strict(const std::string& value, uint32_t& out)
{
    if (value.empty() || value[0] == '-')
        return false;
    try
    {
        std::size_t consumed = 0;
        const unsigned long long parsed = std::stoull(value, &consumed, 10);
        if (consumed != value.size() || parsed > static_cast<unsigned long long>((std::numeric_limits<uint32_t>::max)()))
            return false;
        out = static_cast<uint32_t>(parsed);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool ParseInt32Strict(const std::string& value, int32_t& out)
{
    if (value.empty())
        return false;
    try
    {
        std::size_t consumed = 0;
        const long long parsed = std::stoll(value, &consumed, 10);
        if (consumed != value.size() ||
            parsed < static_cast<long long>((std::numeric_limits<int32_t>::min)()) ||
            parsed > static_cast<long long>((std::numeric_limits<int32_t>::max)()))
            return false;
        out = static_cast<int32_t>(parsed);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        if (AsciiToLower(static_cast<unsigned char>(a[i])) != AsciiToLower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

std::string_view TrimAsciiSpace(std::string_view input) noexcept
{
    while (!input.empty() && IsAsciiSpace(static_cast<unsigned char>(input.front())))
        input.remove_prefix(1);
    while (!input.empty() && IsAsciiSpace(static_cast<unsigned char>(input.back())))
        input.remove_suffix(1);
    return input;
}

bool ParseDoubleStrict(const std::string& value, double& out)
{
    if (value.empty())
        return false;
    try
    {
        std::size_t consumed = 0;
        const double parsed = std::stod(value, &consumed);
        if (consumed != value.size() || !std::isfinite(parsed))
            return false;
        out = parsed;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Drive model & synthetic life-arc profiling
// ---------------------------------------------------------------------------

const char* LifeArcToString(LifeArc arc) noexcept
{
    switch (arc)
    {
        case LifeArc::Leveling:      return "leveling";
        case LifeArc::PvpTwink:      return "pvp_twink";
        case LifeArc::DungeonRunner: return "dungeon_runner";
        case LifeArc::Merchant:      return "merchant";
        case LifeArc::Socialite:     return "socialite";
        case LifeArc::Explorer:      return "explorer";
        case LifeArc::EndgameRaider: return "endgame_raider";
        case LifeArc::Idle:          return "idle";
        default:                     return "unknown";
    }
}

uint64_t SplitMix64(uint64_t& state) noexcept
{
    state += 0x9e3779b97f4a7c15ULL;
    uint64_t z = state;
    z = (z ^ (z >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27U)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31U);
}

DriveVector InitialDrivesFor(uint64_t botGuid, uint32_t roleHint) noexcept
{
    uint64_t state = botGuid ^ (static_cast<uint64_t>(roleHint) * 0x9e3779b97f4a7c15ULL) ^ 0xA2E07F41E4D01234ULL;

    DriveVector d;
    d.progression  = 0.25f + UnitFloatFromHash(SplitMix64(state));
    d.wealth       = 0.20f + UnitFloatFromHash(SplitMix64(state));
    d.pvp          = 0.15f + UnitFloatFromHash(SplitMix64(state));
    d.pveGroup     = 0.20f + UnitFloatFromHash(SplitMix64(state));
    d.socialGuild  = 0.15f + UnitFloatFromHash(SplitMix64(state));
    d.chillExplore = 0.15f + UnitFloatFromHash(SplitMix64(state));

    // Gentle role bias without starving any drive.
    switch (roleHint % 4U)
    {
        case 1: // Tank-leaning
            d.pveGroup += 0.25f;
            d.socialGuild += 0.10f;
            break;
        case 2: // Healer-leaning
            d.socialGuild += 0.25f;
            d.pveGroup += 0.15f;
            break;
        case 3: // PvP / skirmish-leaning
            d.pvp += 0.30f;
            break;
        default: // Balanced / DPS-leaning
            d.progression += 0.15f;
            break;
    }

    NormalizeDrives(d);
    return d;
}

void NormalizeDrives(DriveVector& drives) noexcept
{
    drives.progression  = std::isfinite(drives.progression)  ? (std::max)(0.0f, drives.progression)  : 0.0f;
    drives.wealth       = std::isfinite(drives.wealth)       ? (std::max)(0.0f, drives.wealth)       : 0.0f;
    drives.pvp          = std::isfinite(drives.pvp)          ? (std::max)(0.0f, drives.pvp)          : 0.0f;
    drives.pveGroup     = std::isfinite(drives.pveGroup)     ? (std::max)(0.0f, drives.pveGroup)     : 0.0f;
    drives.socialGuild  = std::isfinite(drives.socialGuild)  ? (std::max)(0.0f, drives.socialGuild)  : 0.0f;
    drives.chillExplore = std::isfinite(drives.chillExplore) ? (std::max)(0.0f, drives.chillExplore) : 0.0f;

    const float sum = drives.progression + drives.wealth + drives.pvp +
                      drives.pveGroup + drives.socialGuild + drives.chillExplore;
    if (!std::isfinite(sum) || sum <= 1e-6f)
    {
        constexpr float kUniform = 1.0f / 6.0f;
        drives.progression = kUniform;
        drives.wealth = kUniform;
        drives.pvp = kUniform;
        drives.pveGroup = kUniform;
        drives.socialGuild = kUniform;
        drives.chillExplore = kUniform;
        return;
    }

    const float inv = 1.0f / sum;
    drives.progression  *= inv;
    drives.wealth       *= inv;
    drives.pvp          *= inv;
    drives.pveGroup     *= inv;
    drives.socialGuild  *= inv;
    drives.chillExplore *= inv;
}

void ApplyOutcome(DriveVector& drives, const DriveVector& delta, float learningRate) noexcept
{
    const float lr = ClampFloat(learningRate, 0.0f, 1.0f);
    drives.progression  = (std::max)(kMinDriveFloor, drives.progression  + delta.progression  * lr);
    drives.wealth       = (std::max)(kMinDriveFloor, drives.wealth       + delta.wealth       * lr);
    drives.pvp          = (std::max)(kMinDriveFloor, drives.pvp          + delta.pvp          * lr);
    drives.pveGroup     = (std::max)(kMinDriveFloor, drives.pveGroup     + delta.pveGroup     * lr);
    drives.socialGuild  = (std::max)(kMinDriveFloor, drives.socialGuild  + delta.socialGuild  * lr);
    drives.chillExplore = (std::max)(kMinDriveFloor, drives.chillExplore + delta.chillExplore * lr);
    NormalizeDrives(drives);
}

uint32_t DesiredTwinkBracket(uint32_t level, const DriveVector& drives) noexcept
{
    if (level > 49U)
        return 0U;

    // Require strong PvP drive relative to progression to consider twinking.
    if (drives.pvp < 0.28f || drives.pvp < drives.progression)
        return 0U;

    if (level <= 19U) return 19U;
    if (level <= 29U) return 29U;
    if (level <= 39U) return 39U;
    return 49U;
}

bool ShouldGraduateTwink(uint32_t bracket, uint32_t matchesPlayed, float pvpDrive, uint64_t botGuid) noexcept
{
    if (bracket != 19U && bracket != 29U && bracket != 39U && bracket != 49U)
        return true;

    const float clampedPvp = ClampFloat(pvpDrive, 0.0f, 1.0f);
    if (clampedPvp < 0.20f)
        return true;

    uint64_t state = botGuid ^ (static_cast<uint64_t>(bracket) * 0x517cc1b727220a95ULL);
    const uint32_t jitter = static_cast<uint32_t>(SplitMix64(state) % 15U);
    const uint32_t baseThreshold = (bracket == 19U) ? 20U :
                                   (bracket == 29U) ? 25U :
                                   (bracket == 39U) ? 30U : 35U;
    const uint32_t scaledThreshold = baseThreshold + jitter + static_cast<uint32_t>(clampedPvp * 20.0f);
    return matchesPlayed >= scaledThreshold;
}

LifeArc DeriveLifeArc(const DriveVector& drives, uint32_t level, uint32_t twinkBracket) noexcept
{
    if (twinkBracket == 19U || twinkBracket == 29U || twinkBracket == 39U || twinkBracket == 49U)
    {
        if (level == twinkBracket && drives.pvp >= 0.25f)
            return LifeArc::PvpTwink;
    }

    float best = drives.progression;
    LifeArc arc = (level >= 60U) ? LifeArc::EndgameRaider : LifeArc::Leveling;

    if (drives.wealth > best)
    {
        best = drives.wealth;
        arc = LifeArc::Merchant;
    }
    if (drives.pvp > best)
    {
        best = drives.pvp;
        arc = (level <= 49U && twinkBracket != 0U) ? LifeArc::PvpTwink : LifeArc::Leveling;
    }
    if (drives.pveGroup > best)
    {
        best = drives.pveGroup;
        arc = (level >= 60U) ? LifeArc::EndgameRaider : LifeArc::DungeonRunner;
    }
    if (drives.socialGuild > best)
    {
        best = drives.socialGuild;
        arc = LifeArc::Socialite;
    }
    if (drives.chillExplore > best)
    {
        best = drives.chillExplore;
        arc = LifeArc::Explorer;
    }

    if (best <= 0.0f)
        return LifeArc::Idle;

    return arc;
}

SyntheticProfile BuildSyntheticProfile(uint64_t botGuid, uint32_t level, uint32_t roleHint) noexcept
{
    SyntheticProfile profile;
    profile.botGuid = botGuid;
    profile.seedRoleHint = roleHint;
    profile.initialDrives = InitialDrivesFor(botGuid, roleHint);
    profile.twinkBracket = DesiredTwinkBracket(level, profile.initialDrives);
    profile.lifeArc = DeriveLifeArc(profile.initialDrives, level, profile.twinkBracket);

    uint64_t state = botGuid ^ 0xD1B54A32D192ED03ULL;
    profile.activeStartMinuteUtc = static_cast<uint32_t>(SplitMix64(state) % kMinutesPerDay);
    // Active window between 180 min (3h) and 600 min (10h) per UTC day.
    profile.activeDurationMinutes = 180U + static_cast<uint32_t>(SplitMix64(state) % 421U);
    return profile;
}

bool IsWithinActiveSchedule(const SyntheticProfile& profile, uint32_t utcMinuteOfDay) noexcept
{
    if (profile.activeDurationMinutes == 0U)
        return false;
    if (profile.activeDurationMinutes >= kMinutesPerDay)
        return true;

    const uint32_t nowMin = utcMinuteOfDay % kMinutesPerDay;
    const uint32_t start = profile.activeStartMinuteUtc % kMinutesPerDay;
    const uint32_t elapsed = (nowMin + kMinutesPerDay - start) % kMinutesPerDay;
    return elapsed < profile.activeDurationMinutes;
}

// ---------------------------------------------------------------------------
// Permit replay protection ring
// ---------------------------------------------------------------------------

PermitReplayRing::PermitReplayRing(uint64_t ttlMs) noexcept
    : m_ttlMs(ttlMs)
{
}

bool PermitReplayRing::TryAccept(uint64_t decisionId, uint64_t nowMs)
{
    if (decisionId == 0ULL)
        return false;

    auto it = m_lastSeenMs.find(decisionId);
    if (it != m_lastSeenMs.end())
    {
        const uint64_t seenAt = it->second;
        // Conservatively reject on backward clock skew or within TTL window.
        if (nowMs < seenAt || (nowMs - seenAt) <= m_ttlMs)
            return false;
    }

    Entry& slot = m_ring[m_cursor];
    if (slot.occupied)
    {
        auto oldIt = m_lastSeenMs.find(slot.decisionId);
        if (oldIt != m_lastSeenMs.end() && oldIt->second == slot.timestampMs)
            m_lastSeenMs.erase(oldIt);
    }
    else
    {
        ++m_count;
    }

    slot.decisionId = decisionId;
    slot.timestampMs = nowMs;
    slot.occupied = true;
    m_lastSeenMs[decisionId] = nowMs;
    m_cursor = (m_cursor + 1U) % kCapacity;
    return true;
}

void PermitReplayRing::Clear()
{
    m_ring.fill(Entry{});
    m_lastSeenMs.clear();
    m_cursor = 0;
    m_count = 0;
}

std::size_t PermitReplayRing::Size() const noexcept
{
    return m_count;
}

// ---------------------------------------------------------------------------
// Indeterminate activity guard
// ---------------------------------------------------------------------------

std::size_t IndeterminateActivityGuard::ActivityKeyHash::operator()(const ActivityKey& key) const noexcept
{
    uint64_t x = key.botGuid ^ (key.activityId + 0x9e3779b97f4a7c15ULL + (key.botGuid << 6U) + (key.botGuid >> 2U));
    return static_cast<std::size_t>(SplitMix64(x));
}

void IndeterminateActivityGuard::MarkIndeterminate(uint64_t botGuid, uint64_t activityId, uint64_t nowMs)
{
    m_blockedSinceMs[ActivityKey{botGuid, activityId}] = nowMs;
}

bool IndeterminateActivityGuard::IsBlocked(uint64_t botGuid, uint64_t activityId) const
{
    return m_blockedSinceMs.find(ActivityKey{botGuid, activityId}) != m_blockedSinceMs.end();
}

bool IndeterminateActivityGuard::Reconcile(uint64_t botGuid, uint64_t activityId)
{
    return m_blockedSinceMs.erase(ActivityKey{botGuid, activityId}) > 0U;
}

std::size_t IndeterminateActivityGuard::BlockedCountForBot(uint64_t botGuid) const
{
    std::size_t count = 0;
    for (const auto& kv : m_blockedSinceMs)
    {
        if (kv.first.botGuid == botGuid)
            ++count;
    }
    return count;
}

std::size_t IndeterminateActivityGuard::TotalBlockedCount() const noexcept
{
    return m_blockedSinceMs.size();
}

void IndeterminateActivityGuard::Clear()
{
    m_blockedSinceMs.clear();
}

// ---------------------------------------------------------------------------
// Per-bot episodic receipt FIFO ring
// ---------------------------------------------------------------------------

void EpisodicReceiptRing::Push(uint64_t botGuid, EpisodicReceipt receipt)
{
    auto& q = m_receipts[botGuid];
    while (q.size() >= kMaxPerBot)
        q.pop_front();
    q.push_back(std::move(receipt));
}

std::vector<EpisodicReceipt> EpisodicReceiptRing::GetForBot(uint64_t botGuid) const
{
    std::vector<EpisodicReceipt> out;
    auto it = m_receipts.find(botGuid);
    if (it == m_receipts.end())
        return out;
    out.assign(it->second.begin(), it->second.end());
    return out;
}

bool EpisodicReceiptRing::GetLatestForBot(uint64_t botGuid, EpisodicReceipt& out) const
{
    auto it = m_receipts.find(botGuid);
    if (it == m_receipts.end() || it->second.empty())
        return false;
    out = it->second.back();
    return true;
}

std::size_t EpisodicReceiptRing::CountForBot(uint64_t botGuid) const
{
    auto it = m_receipts.find(botGuid);
    return (it == m_receipts.end()) ? 0U : it->second.size();
}

void EpisodicReceiptRing::ClearBot(uint64_t botGuid)
{
    m_receipts.erase(botGuid);
}

void EpisodicReceiptRing::Clear()
{
    m_receipts.clear();
}

// ---------------------------------------------------------------------------
// Audience-scoped memory filter
// ---------------------------------------------------------------------------

const char* MemoryAudienceToString(MemoryAudience audience) noexcept
{
    switch (audience)
    {
        case MemoryAudience::Public:       return "public";
        case MemoryAudience::Group:        return "group";
        case MemoryAudience::Guild:        return "guild";
        case MemoryAudience::OwnerPrivate: return "owner_private";
        default:                           return "unknown";
    }
}

bool AudienceMemoryFilter::Add(MemoryEntry entry)
{
    // Strict privacy invariant: reject self-originated OwnerPrivate entries.
    if (entry.audience == MemoryAudience::OwnerPrivate && entry.selfOriginated)
        return false;

    auto& q = m_entries[entry.ownerBotGuid];
    while (q.size() >= kMaxEntriesPerBot)
        q.pop_front();
    q.push_back(std::move(entry));
    return true;
}

std::vector<MemoryEntry> AudienceMemoryFilter::Query(uint64_t ownerBotGuid,
                                                     MemoryAudience requestedAudience,
                                                     uint64_t peerGuid,
                                                     std::size_t maxResults) const
{
    std::vector<MemoryEntry> out;
    if (maxResults == 0U)
        return out;

    auto it = m_entries.find(ownerBotGuid);
    if (it == m_entries.end())
        return out;

    // Iterate newest-first to prioritize recent context.
    for (auto rit = it->second.rbegin(); rit != it->second.rend() && out.size() < maxResults; ++rit)
    {
        const MemoryEntry& e = *rit;
        bool allowed = false;

        if (e.audience == MemoryAudience::OwnerPrivate)
        {
            // Strict isolation: ONLY OwnerPrivate requests with exact non-zero matching peerGuid.
            allowed = (requestedAudience == MemoryAudience::OwnerPrivate) &&
                      (peerGuid != 0ULL) &&
                      (e.peerGuid == peerGuid) &&
                      !e.selfOriginated;
        }
        else
        {
            switch (requestedAudience)
            {
                case MemoryAudience::Public:
                    allowed = (e.audience == MemoryAudience::Public);
                    break;
                case MemoryAudience::Group:
                    allowed = (e.audience == MemoryAudience::Public || e.audience == MemoryAudience::Group);
                    break;
                case MemoryAudience::Guild:
                    allowed = (e.audience == MemoryAudience::Public || e.audience == MemoryAudience::Guild);
                    break;
                case MemoryAudience::OwnerPrivate:
                    allowed = (e.audience == MemoryAudience::Public ||
                               e.audience == MemoryAudience::Group ||
                               e.audience == MemoryAudience::Guild);
                    break;
            }
        }

        if (allowed)
            out.push_back(e);
    }

    return out;
}

std::size_t AudienceMemoryFilter::CountForBot(uint64_t ownerBotGuid) const
{
    auto it = m_entries.find(ownerBotGuid);
    return (it == m_entries.end()) ? 0U : it->second.size();
}

void AudienceMemoryFilter::ClearBot(uint64_t ownerBotGuid)
{
    m_entries.erase(ownerBotGuid);
}

void AudienceMemoryFilter::Clear()
{
    m_entries.clear();
}

// ---------------------------------------------------------------------------
// Chat safety & pacing guard
// ---------------------------------------------------------------------------

const char* ChatDecisionToString(ChatDecision decision) noexcept
{
    switch (decision)
    {
        case ChatDecision::Allow:                 return "allow";
        case ChatDecision::RejectEmpty:           return "reject_empty";
        case ChatDecision::RejectReadyCheckNoise: return "reject_ready_check_noise";
        case ChatDecision::RejectOvernightGate:   return "reject_overnight_gate";
        case ChatDecision::RejectReplyDepth:      return "reject_reply_depth";
        case ChatDecision::RejectGlobalCooldown:  return "reject_global_cooldown";
        case ChatDecision::RejectZoneCooldown:    return "reject_zone_cooldown";
        case ChatDecision::RejectBotCooldown:     return "reject_bot_cooldown";
        case ChatDecision::RejectEchoSuppressed:  return "reject_echo_suppressed";
        case ChatDecision::RejectDuplicate:       return "reject_duplicate";
        default:                                  return "unknown";
    }
}

ChatGuard::ChatGuard(ChatGuardConfig config) noexcept
    : m_config(config)
{
}

void ChatGuard::SetConfig(ChatGuardConfig config) noexcept
{
    m_config = config;
}

uint64_t ChatGuard::Fnv1aHash64(std::string_view text) noexcept
{
    uint64_t hash = 14695981039346656037ULL;
    for (char ch : text)
    {
        hash ^= static_cast<uint64_t>(static_cast<unsigned char>(ch));
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string ChatGuard::FoldUtf8Safe(std::string_view input, std::size_t maxBytes)
{
    std::string out;
    out.reserve((std::min)(input.size(), maxBytes));

    bool pendingSpace = false;
    std::size_t i = 0;
    while (i < input.size())
    {
        const unsigned char lead = static_cast<unsigned char>(input[i]);
        if (lead < 0x80U)
        {
            if (IsAsciiSpace(lead))
            {
                if (!out.empty())
                    pendingSpace = true;
            }
            else
            {
                const std::size_t needed = pendingSpace ? 2U : 1U;
                if (out.size() + needed > maxBytes)
                    break;
                if (pendingSpace)
                {
                    out.push_back(' ');
                    pendingSpace = false;
                }
                out.push_back(AsciiToLower(lead));
            }
            ++i;
        }
        else
        {
            const std::size_t charLen = (std::min)(Utf8CharLength(lead), input.size() - i);
            const std::size_t needed = (pendingSpace ? 1U : 0U) + charLen;
            if (out.size() + needed > maxBytes)
                break;
            if (pendingSpace)
            {
                out.push_back(' ');
                pendingSpace = false;
            }
            out.append(input.data() + i, charLen);
            i += charLen;
        }
    }

    return out;
}

bool ChatGuard::IsReadyCheckInventoryNoise(std::string_view foldedText)
{
    if (foldedText.empty())
        return false;

    const bool hasInventoryWord =
        ContainsToken(foldedText, "water") ||
        ContainsToken(foldedText, "food") ||
        ContainsToken(foldedText, "arrow") ||
        ContainsToken(foldedText, "arrows") ||
        ContainsToken(foldedText, "bullet") ||
        ContainsToken(foldedText, "bullets") ||
        ContainsToken(foldedText, "shard") ||
        ContainsToken(foldedText, "shards") ||
        ContainsToken(foldedText, "bag") ||
        ContainsToken(foldedText, "bags") ||
        ContainsToken(foldedText, "bandage") ||
        ContainsToken(foldedText, "potion") ||
        ContainsToken(foldedText, "reagent");

    if (!hasInventoryWord)
        return false;

    return ContainsToken(foldedText, "ready check") ||
           ContainsToken(foldedText, "out of ") ||
           ContainsToken(foldedText, "need more ") ||
           ContainsToken(foldedText, "low on ") ||
           ContainsToken(foldedText, "bags full") ||
           ContainsToken(foldedText, "no space") ||
           ContainsToken(foldedText, "inventory full") ||
           ContainsToken(foldedText, "free slots") ||
           ContainsToken(foldedText, "0/");
}

ChatDecision ChatGuard::EvaluateAndRecord(const ChatCandidate& candidate)
{
    const std::string folded = FoldUtf8Safe(candidate.text, m_config.maxFoldedBytes);
    if (folded.empty())
        return ChatDecision::RejectEmpty;

    if (IsReadyCheckInventoryNoise(folded))
        return ChatDecision::RejectReadyCheckNoise;

    // Overnight human-online gate: suppress ambient chatter overnight if no humans online.
    const uint32_t hour = candidate.utcHour % 24U;
    const bool inOvernight = (m_config.overnightStartHourUtc <= m_config.overnightEndHourUtc)
        ? (hour >= m_config.overnightStartHourUtc && hour < m_config.overnightEndHourUtc)
        : (hour >= m_config.overnightStartHourUtc || hour < m_config.overnightEndHourUtc);
    if (inOvernight && candidate.humansOnline == 0U && !candidate.isDirectHumanReply)
        return ChatDecision::RejectOvernightGate;

    // Reply-chain depth cap for bot-to-bot banter.
    if (candidate.replyChainDepth > m_config.maxReplyChainDepth && !candidate.isDirectHumanReply)
        return ChatDecision::RejectReplyDepth;

    // Global / zone / per-bot cooldowns (direct human replies still respect echo/dedup).
    if (!candidate.isDirectHumanReply)
    {
        if (m_hasGlobal && (candidate.nowMs < m_lastGlobalMs || (candidate.nowMs - m_lastGlobalMs) < m_config.globalCooldownMs))
            return ChatDecision::RejectGlobalCooldown;

        auto zIt = m_lastZoneMs.find(candidate.zoneId);
        if (zIt != m_lastZoneMs.end() && (candidate.nowMs < zIt->second || (candidate.nowMs - zIt->second) < m_config.zoneCooldownMs))
            return ChatDecision::RejectZoneCooldown;

        auto bIt = m_lastBotMs.find(candidate.botGuid);
        if (bIt != m_lastBotMs.end() && (candidate.nowMs < bIt->second || (candidate.nowMs - bIt->second) < m_config.botCooldownMs))
            return ChatDecision::RejectBotCooldown;
    }

    const uint64_t hash = Fnv1aHash64(folded);

    // 3-second synthetic echo suppression.
    auto echoIt = m_recentSyntheticEchoMs.find(hash);
    if (echoIt != m_recentSyntheticEchoMs.end())
    {
        if (candidate.nowMs < echoIt->second || (candidate.nowMs - echoIt->second) <= m_config.echoSuppressWindowMs)
            return ChatDecision::RejectEchoSuppressed;
    }

    // Dedup hash window.
    auto dedupIt = m_recentHashesMs.find(hash);
    if (dedupIt != m_recentHashesMs.end())
    {
        if (candidate.nowMs < dedupIt->second || (candidate.nowMs - dedupIt->second) < m_config.dedupWindowMs)
            return ChatDecision::RejectDuplicate;
    }

    // Accepted â€” record timestamps.
    m_hasGlobal = true;
    m_lastGlobalMs = candidate.nowMs;
    m_lastZoneMs[candidate.zoneId] = candidate.nowMs;
    m_lastBotMs[candidate.botGuid] = candidate.nowMs;
    m_recentHashesMs[hash] = candidate.nowMs;
    if (candidate.syntheticOrigin)
        m_recentSyntheticEchoMs[hash] = candidate.nowMs;

    // Periodic lazy pruning to keep maps bounded.
    if (m_recentHashesMs.size() > 1024U)
    {
        for (auto it = m_recentHashesMs.begin(); it != m_recentHashesMs.end();)
        {
            if (candidate.nowMs >= it->second && (candidate.nowMs - it->second) >= m_config.dedupWindowMs)
                it = m_recentHashesMs.erase(it);
            else
                ++it;
        }
    }
    if (m_recentSyntheticEchoMs.size() > 512U)
    {
        for (auto it = m_recentSyntheticEchoMs.begin(); it != m_recentSyntheticEchoMs.end();)
        {
            if (candidate.nowMs >= it->second && (candidate.nowMs - it->second) > m_config.echoSuppressWindowMs)
                it = m_recentSyntheticEchoMs.erase(it);
            else
                ++it;
        }
    }

    return ChatDecision::Allow;
}

void ChatGuard::RecordSyntheticEcho(uint64_t /*botGuid*/, std::string_view text, uint64_t nowMs)
{
    const std::string folded = FoldUtf8Safe(text, m_config.maxFoldedBytes);
    if (folded.empty())
        return;
    m_recentSyntheticEchoMs[Fnv1aHash64(folded)] = nowMs;
}

void ChatGuard::Clear()
{
    m_lastGlobalMs = 0;
    m_hasGlobal = false;
    m_lastZoneMs.clear();
    m_lastBotMs.clear();
    m_recentHashesMs.clear();
    m_recentSyntheticEchoMs.clear();
}

// ---------------------------------------------------------------------------
// EWMA market bias tracker
// ---------------------------------------------------------------------------

void EwmaMarketBias::SetConfig(double alpha, double meanReversion, double maxBiasPct) noexcept
{
    m_alpha = std::isfinite(alpha) ? ClampDouble(alpha, 0.0, 1.0) : kAlpha;
    m_meanReversion = std::isfinite(meanReversion) ? ClampDouble(meanReversion, 0.0, 1.0) : kMeanReversion;
    m_maxBias = std::isfinite(maxBiasPct) ? ClampDouble(maxBiasPct, 0.0, 100.0) : kMaxBias;
}

bool EwmaMarketBias::Observe(uint32_t itemId, double percentDeltaFromBaseline, bool sellerIsAhBot)
{
    // Strictly ignore AHBot-originated listings for player market telemetry.
    if (sellerIsAhBot || itemId == 0U || !std::isfinite(percentDeltaFromBaseline))
        return false;

    const double clampedSample = ClampDouble(percentDeltaFromBaseline, -m_maxBias, m_maxBias);
    auto it = m_biasByItem.find(itemId);
    const double prev = (it == m_biasByItem.end()) ? 0.0 : it->second;
    const double revertedPrev = prev * m_meanReversion;
    const double updated = m_alpha * clampedSample + (1.0 - m_alpha) * revertedPrev;
    m_biasByItem[itemId] = ClampDouble(updated, -m_maxBias, m_maxBias);
    return true;
}

void EwmaMarketBias::RevertItem(uint32_t itemId)
{
    auto it = m_biasByItem.find(itemId);
    if (it != m_biasByItem.end())
        it->second = ClampDouble(it->second * m_meanReversion, -m_maxBias, m_maxBias);
}

void EwmaMarketBias::RevertAll()
{
    for (auto& kv : m_biasByItem)
        kv.second = ClampDouble(kv.second * m_meanReversion, -m_maxBias, m_maxBias);
}

double EwmaMarketBias::GetBias(uint32_t itemId) const
{
    auto it = m_biasByItem.find(itemId);
    return (it == m_biasByItem.end()) ? 0.0 : it->second;
}

std::vector<std::pair<uint32_t, double>> EwmaMarketBias::SnapshotAll() const
{
    std::vector<std::pair<uint32_t, double>> out;
    out.reserve(m_biasByItem.size());
    for (const auto& kv : m_biasByItem)
        out.emplace_back(kv.first, kv.second);
    return out;
}

void EwmaMarketBias::ImportItem(uint32_t itemId, double bias)
{
    if (itemId == 0U || !std::isfinite(bias))
        return;
    m_biasByItem[itemId] = ClampDouble(bias, -m_maxBias, m_maxBias);
}

std::size_t EwmaMarketBias::TrackedItemCount() const noexcept
{
    return m_biasByItem.size();
}

double EwmaMarketBias::MeanAbsoluteBias() const noexcept
{
    if (m_biasByItem.empty())
        return 0.0;
    double total = 0.0;
    for (const auto& kv : m_biasByItem)
        total += std::fabs(kv.second);
    return total / static_cast<double>(m_biasByItem.size());
}

void EwmaMarketBias::Clear()
{
    m_biasByItem.clear();
}

// ---------------------------------------------------------------------------
// Thread-safe UTC-day budget ledger & HTTP circuit breaker
// ---------------------------------------------------------------------------

BudgetLedger::BudgetLedger(BudgetConfig config) noexcept
    : m_config(config)
{
    m_config.dailyLimitUsd = std::isfinite(m_config.dailyLimitUsd) ? (std::max)(0.0, m_config.dailyLimitUsd) : 0.0;
    m_config.interactiveReserveFraction = ClampDouble(m_config.interactiveReserveFraction, 0.0, 1.0);
}

void BudgetLedger::SetConfig(double dailyLimitUsd, double interactiveReserveFraction) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_config.dailyLimitUsd = std::isfinite(dailyLimitUsd) ? (std::max)(0.0, dailyLimitUsd) : 0.0;
    m_config.interactiveReserveFraction = ClampDouble(interactiveReserveFraction, 0.0, 1.0);
}

void BudgetLedger::SetBackoffConfig(uint64_t baseBackoffMs, uint64_t maxBackoffMs) noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const uint64_t base = (baseBackoffMs > 0ULL) ? baseBackoffMs : 1000ULL;
    m_config.baseBackoffMs = base;
    m_config.maxBackoffMs = (std::max)(base, maxBackoffMs);
}

bool BudgetLedger::IsBreakerHttpStatus(int httpStatus) noexcept
{
    return httpStatus == 0 ||
           httpStatus == 401 ||
           httpStatus == 402 ||
           httpStatus == 403 ||
           httpStatus == 404 ||
           httpStatus == 429 ||
           (httpStatus >= 500 && httpStatus <= 599);
}

void BudgetLedger::RolloverIfNeededLocked(uint32_t utcDayKey) noexcept
{
    if (utcDayKey != 0U && utcDayKey != m_utcDayKey)
    {
        m_utcDayKey = utcDayKey;
        m_spentUsd = 0.0;
    }
}

bool BudgetLedger::CanSpendLocked(double estimatedUsd, bool interactive, uint64_t nowMs) const noexcept
{
    if (m_paused)
        return false;

    if (nowMs < m_breakerOpenUntilMs)
        return false;

    if (m_config.dailyLimitUsd <= 0.0)
        return true;

    const double est = std::isfinite(estimatedUsd) ? (std::max)(0.0, estimatedUsd) : 0.0;
    const double cap = interactive
        ? m_config.dailyLimitUsd
        : m_config.dailyLimitUsd * (1.0 - m_config.interactiveReserveFraction);

    return (m_spentUsd + est) <= (cap + 1e-12);
}

void BudgetLedger::SetUtcDay(uint32_t utcDayKey)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    RolloverIfNeededLocked(utcDayKey);
}

void BudgetLedger::SetPaused(bool paused)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_paused = paused;
}

bool BudgetLedger::IsPaused() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_paused;
}

bool BudgetLedger::CanSpend(double estimatedUsd, bool interactive, uint64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return CanSpendLocked(estimatedUsd, interactive, nowMs);
}

bool BudgetLedger::RecordSpend(double actualUsd, uint32_t utcDayKey, bool interactive, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    RolloverIfNeededLocked(utcDayKey);

    const bool wasWithinBudget = CanSpendLocked(0.0, interactive, nowMs);
    const double cost = std::isfinite(actualUsd) ? (std::max)(0.0, actualUsd) : 0.0;
    // Always record already-billed post-call spend so crossing the cap or finishing
    // after a pause/breaker trip cannot silently undercount actual daily spend.
    m_spentUsd += cost;
    return wasWithinBudget && CanSpendLocked(0.0, interactive, nowMs);
}

void BudgetLedger::RecordHttpStatus(int httpStatus, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_lastHttpStatus = httpStatus;

    if (IsBreakerHttpStatus(httpStatus))
    {
        m_consecutiveErrors = (std::min)(m_consecutiveErrors + 1U, 16U);
        const uint32_t shift = (std::min)(m_consecutiveErrors - 1U, 10U);
        const uint64_t base = (m_config.baseBackoffMs > 0ULL) ? m_config.baseBackoffMs : 1000ULL;
        const uint64_t maxB = (std::max)(base, m_config.maxBackoffMs);
        uint64_t backoff = base;
        for (uint32_t i = 0; i < shift; ++i)
        {
            if (backoff >= maxB / 2ULL)
            {
                backoff = maxB;
                break;
            }
            backoff *= 2ULL;
        }
        backoff = (std::min)(backoff, maxB);
        m_breakerOpenUntilMs = nowMs + backoff;
    }
    else if (httpStatus >= 200 && httpStatus < 300)
    {
        m_consecutiveErrors = 0;
        m_breakerOpenUntilMs = 0;
    }
}

void BudgetLedger::ResetBreaker()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_consecutiveErrors = 0;
    m_breakerOpenUntilMs = 0;
}

void BudgetLedger::ImportState(uint32_t utcDayKey, double spentUsd)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_utcDayKey = utcDayKey;
    m_spentUsd = std::isfinite(spentUsd) ? (std::max)(0.0, spentUsd) : 0.0;
}

BudgetSnapshot BudgetLedger::Snapshot(uint64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    BudgetSnapshot snap;
    snap.utcDayKey = m_utcDayKey;
    snap.spentUsd = m_spentUsd;
    snap.dailyLimitUsd = m_config.dailyLimitUsd;
    snap.interactiveReserveFraction = m_config.interactiveReserveFraction;
    snap.paused = m_paused;
    snap.circuitBreakerOpen = (nowMs < m_breakerOpenUntilMs);
    snap.breakerOpenUntilMs = m_breakerOpenUntilMs;
    snap.consecutiveHttpErrors = m_consecutiveErrors;
    snap.lastHttpStatus = m_lastHttpStatus;
    snap.interactiveAllowed = CanSpendLocked(0.0, true, nowMs);
    snap.backgroundAllowed = CanSpendLocked(0.0, false, nowMs);
    return snap;
}

// ---------------------------------------------------------------------------
// 24-bucket hourly activity rollup
// ---------------------------------------------------------------------------

HourlyBucket& HourlyActivityRollup::BucketForLocked(uint64_t hourIndex) noexcept
{
    HourlyBucket& b = m_buckets[static_cast<std::size_t>(hourIndex % kBucketCount)];
    if (b.hourIndex != hourIndex)
    {
        b = HourlyBucket{};
        b.hourIndex = hourIndex;
    }
    return b;
}

void HourlyActivityRollup::RecordDecision(uint64_t nowMs)
{
    ++BucketForLocked(nowMs / kMsPerHour).decisions;
}

void HourlyActivityRollup::RecordCompletion(uint64_t nowMs)
{
    ++BucketForLocked(nowMs / kMsPerHour).completions;
}

void HourlyActivityRollup::RecordFailure(uint64_t nowMs)
{
    ++BucketForLocked(nowMs / kMsPerHour).failures;
}

void HourlyActivityRollup::RecordFallback(uint64_t nowMs)
{
    ++BucketForLocked(nowMs / kMsPerHour).fallbacks;
}

RollupTotals HourlyActivityRollup::Totals(uint64_t nowMs) const noexcept
{
    RollupTotals totals;
    const uint64_t currentHour = nowMs / kMsPerHour;
    for (const HourlyBucket& b : m_buckets)
    {
        if (b.hourIndex == 0ULL && b.decisions == 0U && b.completions == 0U &&
            b.failures == 0U && b.fallbacks == 0U)
            continue;
        if (currentHour >= b.hourIndex && (currentHour - b.hourIndex) < kBucketCount)
        {
            totals.decisions += b.decisions;
            totals.completions += b.completions;
            totals.failures += b.failures;
            totals.fallbacks += b.fallbacks;
            ++totals.activeBuckets;
        }
    }
    return totals;
}

std::array<HourlyBucket, HourlyActivityRollup::kBucketCount>
HourlyActivityRollup::SnapshotBuckets(uint64_t nowMs) const noexcept
{
    std::array<HourlyBucket, kBucketCount> out{};
    const uint64_t currentHour = nowMs / kMsPerHour;
    for (std::size_t i = 0; i < kBucketCount; ++i)
    {
        const HourlyBucket& b = m_buckets[i];
        if (currentHour >= b.hourIndex && (currentHour - b.hourIndex) < kBucketCount)
            out[i] = b;
    }
    return out;
}

void HourlyActivityRollup::ImportBucket(const HourlyBucket& bucket) noexcept
{
    if (bucket.hourIndex == 0ULL)
        return;
    HourlyBucket& slot = m_buckets[static_cast<std::size_t>(bucket.hourIndex % kBucketCount)];
    if (slot.hourIndex == 0ULL || bucket.hourIndex >= slot.hourIndex)
        slot = bucket;
}

void HourlyActivityRollup::Clear() noexcept
{
    m_buckets.fill(HourlyBucket{});
}

// ---------------------------------------------------------------------------
// Backend execution modes (per-subsystem routing)
// ---------------------------------------------------------------------------

const char* BackendModeToString(BackendMode m) noexcept
{
    switch (m)
    {
        case BackendMode::Native: return "native";
        case BackendMode::Python: return "python";
        case BackendMode::Hybrid: return "hybrid";
        case BackendMode::Local:  return "local";
        default:                  return "native";
    }
}

BackendMode ParseBackendMode(std::string_view raw, BackendMode fallback) noexcept
{
    const std::string_view trimmed = TrimAsciiSpace(raw);
    if (EqualsIgnoreCaseAscii(trimmed, "native"))
        return BackendMode::Native;
    if (EqualsIgnoreCaseAscii(trimmed, "python"))
        return BackendMode::Python;
    if (EqualsIgnoreCaseAscii(trimmed, "hybrid"))
        return BackendMode::Hybrid;
    if (EqualsIgnoreCaseAscii(trimmed, "local"))
        return BackendMode::Local;
    return fallback;
}

const char* SubsystemBackendToString(SubsystemBackend m) noexcept
{
    switch (m)
    {
        case SubsystemBackend::Inherit: return "inherit";
        case SubsystemBackend::Native:  return "native";
        case SubsystemBackend::Python:  return "python";
        case SubsystemBackend::Local:   return "local";
        default:                        return "inherit";
    }
}

SubsystemBackend ParseSubsystemBackend(std::string_view raw, SubsystemBackend fallback) noexcept
{
    const std::string_view trimmed = TrimAsciiSpace(raw);
    if (EqualsIgnoreCaseAscii(trimmed, "inherit"))
        return SubsystemBackend::Inherit;
    if (EqualsIgnoreCaseAscii(trimmed, "native"))
        return SubsystemBackend::Native;
    if (EqualsIgnoreCaseAscii(trimmed, "python"))
        return SubsystemBackend::Python;
    if (EqualsIgnoreCaseAscii(trimmed, "local"))
        return SubsystemBackend::Local;
    return fallback;
}

BackendMode RuntimeModeConfig::Resolve(SubsystemBackend ov) const noexcept
{
    switch (ov)
    {
        case SubsystemBackend::Native:
            return BackendMode::Native;
        case SubsystemBackend::Python:
            return BackendMode::Python;
        case SubsystemBackend::Local:
            return BackendMode::Local;
        case SubsystemBackend::Inherit:
        default:
            return (globalMode == BackendMode::Hybrid) ? BackendMode::Native : globalMode;
    }
}

BackendMode RuntimeModeConfig::EffectiveFor(std::string_view subsystem) const noexcept
{
    const std::string_view key = TrimAsciiSpace(subsystem);
    if (EqualsIgnoreCaseAscii(key, "llm_planning") || EqualsIgnoreCaseAscii(key, "planning"))
        return Resolve(llmPlanning);
    if (EqualsIgnoreCaseAscii(key, "v3_decide") || EqualsIgnoreCaseAscii(key, "decide"))
        return Resolve(v3Decide);
    if (EqualsIgnoreCaseAscii(key, "budget_ledger") || EqualsIgnoreCaseAscii(key, "budget"))
        return Resolve(budgetLedger);
    if (EqualsIgnoreCaseAscii(key, "circuit_breaker") || EqualsIgnoreCaseAscii(key, "breaker"))
        return Resolve(circuitBreaker);
    if (EqualsIgnoreCaseAscii(key, "chat_guard") || EqualsIgnoreCaseAscii(key, "chat"))
        return Resolve(chatGuard);
    if (EqualsIgnoreCaseAscii(key, "market_ewma") || EqualsIgnoreCaseAscii(key, "market"))
        return Resolve(marketEwma);
    if (EqualsIgnoreCaseAscii(key, "drives"))
        return Resolve(drives);
    if (EqualsIgnoreCaseAscii(key, "world_orchestrator") || EqualsIgnoreCaseAscii(key, "world"))
        return Resolve(worldOrchestrator);
    if (EqualsIgnoreCaseAscii(key, "event_logs") || EqualsIgnoreCaseAscii(key, "logs"))
        return Resolve(eventLogs);
    if (EqualsIgnoreCaseAscii(key, "whisper_privacy") || EqualsIgnoreCaseAscii(key, "privacy"))
        return Resolve(whisperPrivacy);
    return Resolve(SubsystemBackend::Inherit);
}

bool RuntimeModeConfig::SetSubsystem(std::string_view subsystem, SubsystemBackend mode) noexcept
{
    const std::string_view key = TrimAsciiSpace(subsystem);
    if (EqualsIgnoreCaseAscii(key, "llm_planning") || EqualsIgnoreCaseAscii(key, "planning"))
    {
        llmPlanning = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "v3_decide") || EqualsIgnoreCaseAscii(key, "decide"))
    {
        v3Decide = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "budget_ledger") || EqualsIgnoreCaseAscii(key, "budget"))
    {
        budgetLedger = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "circuit_breaker") || EqualsIgnoreCaseAscii(key, "breaker"))
    {
        circuitBreaker = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "chat_guard") || EqualsIgnoreCaseAscii(key, "chat"))
    {
        chatGuard = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "market_ewma") || EqualsIgnoreCaseAscii(key, "market"))
    {
        marketEwma = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "drives"))
    {
        drives = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "world_orchestrator") || EqualsIgnoreCaseAscii(key, "world"))
    {
        worldOrchestrator = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "event_logs") || EqualsIgnoreCaseAscii(key, "logs"))
    {
        eventLogs = mode;
        return true;
    }
    if (EqualsIgnoreCaseAscii(key, "whisper_privacy") || EqualsIgnoreCaseAscii(key, "privacy"))
    {
        whisperPrivacy = mode;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Runtime options
// ---------------------------------------------------------------------------

void AiMmoRuntimeOptions::Clamp()
{
    const std::string mode = ToLowerAscii(routerMode);
    if (mode == "local_drive" || mode == "openai_compat" || mode == "external_router")
        routerMode = mode;
    else
        routerMode = "local_drive";

    routerUrl = SanitizeRouterUrl(routerUrl);
    tokenEnvVar = SanitizeEnvVarName(tokenEnvVar);

    timeoutMs = ClampUint32(timeoutMs, 50U, 30000U);
    dailyBudgetUsd = std::isfinite(dailyBudgetUsd) ? ClampDouble(dailyBudgetUsd, 0.0, 10000.0) : 0.0;
    interactiveReserveFraction = ClampDouble(interactiveReserveFraction, 0.0, 0.95);
    minConfidence = ClampDouble(minConfidence, 0.0, 1.0);
    maxPricingBiasPct = ClampInt32(maxPricingBiasPct, 0, 50);
    maxReplyChainDepth = ClampUint32(maxReplyChainDepth, 0U, 10U);
    maxActiveBgBots = ClampUint32(maxActiveBgBots, 0U, 1000U);
    maxRaidSize = ClampUint32(maxRaidSize, 5U, 40U);

    globalChatCooldownMs = ClampUint32(globalChatCooldownMs, 0U, 3600000U);
    zoneChatCooldownMs = ClampUint32(zoneChatCooldownMs, 0U, 3600000U);
    botPublicCooldownMs = ClampUint32(botPublicCooldownMs, 0U, 86400000U);
    botReplyCooldownMs = ClampUint32(botReplyCooldownMs, 0U, 3600000U);

    orphanReaperIntervalMs = ClampUint32(orphanReaperIntervalMs, 1000U, 600000U);
    orphanAliveTimeoutMs = ClampUint32(orphanAliveTimeoutMs, 5000U, 3600000U);
    orphanDeadTimeoutMs = ClampUint32(orphanDeadTimeoutMs, 5000U, 3600000U);
    orphanReaperBatchSize = ClampUint32(orphanReaperBatchSize, 1U, 256U);
}

// ---------------------------------------------------------------------------
// Thread-safe feature flag registry
// ---------------------------------------------------------------------------

FeatureFlagRegistry::FeatureFlagRegistry()
{
    SeedDefaultsLocked();
}

void FeatureFlagRegistry::SeedDefaultsLocked()
{
    m_flags.clear();
    m_flags.emplace("enable", false);
    m_flags.emplace("local_drive", true);
    m_flags.emplace("drive_arbitration", false);
    m_flags.emplace("emergent_twinks", false);
    m_flags.emplace("chat_guard", true);
    m_flags.emplace("overnight_chat", false);
    m_flags.emplace("strict_whisper_privacy", true);
    m_flags.emplace("ewma_market", true);
    m_flags.emplace("budget_fail_closed", true);
    m_flags.emplace("orphan_reaper", true);
    m_flags.emplace("bg_cap", true);
    m_flags.emplace("raid_scaling", true);
    m_flags.emplace("auto_fallback", true);
    m_flags.emplace("event_driven_replan", true);
    m_flags.emplace("zero_token_fast_paths", true);
    m_flags.emplace("prompt_prefix_caching", true);
    m_flags.emplace("two_tier_models", true);
    m_flags.emplace("allow_ownerless_autonomy", false);
    m_flags.emplace("voice_bridge", false);
    m_flags.emplace("companion_diary", true);
    m_flags.emplace("memory_condensation", true);
    m_flags.emplace("tool_calls", true);
}

void FeatureFlagRegistry::Set(const std::string& name, bool value)
{
    const std::string key = ToLowerAscii(SanitizeDiagToken(name, 48U));
    std::lock_guard<std::mutex> lock(m_mutex);
    m_flags[key] = value;
}

bool FeatureFlagRegistry::Get(const std::string& name, bool fallback) const
{
    const std::string key = ToLowerAscii(SanitizeDiagToken(name, 48U));
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_flags.find(key);
    return (it == m_flags.end()) ? fallback : it->second;
}

std::vector<std::pair<std::string, bool>> FeatureFlagRegistry::List() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::pair<std::string, bool>> out;
    out.reserve(m_flags.size());
    for (const auto& kv : m_flags)
        out.push_back(kv);
    return out;
}

void FeatureFlagRegistry::ResetDefaults()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    SeedDefaultsLocked();
}

// ---------------------------------------------------------------------------
// World orchestrator (BG cap, raid quota scaling, orphan dungeon reaper)
// ---------------------------------------------------------------------------

WorldOrchestrator::WorldOrchestrator(uint32_t maxActiveBgBots)
    : m_maxActiveBgBots(ClampUint32(maxActiveBgBots, 0U, 1000U))
{
}

bool WorldOrchestrator::TryReserveBgSlot(uint64_t botGuid)
{
    if (botGuid == 0ULL)
        return false;

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_activeBgBots.find(botGuid) != m_activeBgBots.end())
        return true;

    if (m_activeBgBots.size() >= static_cast<std::size_t>(m_maxActiveBgBots))
        return false;

    m_activeBgBots.emplace(botGuid, static_cast<uint8_t>(1U));
    return true;
}

void WorldOrchestrator::ReleaseBgSlot(uint64_t botGuid)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_activeBgBots.erase(botGuid);
}

std::size_t WorldOrchestrator::ActiveBgBotCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_activeBgBots.size();
}

uint32_t WorldOrchestrator::MaxActiveBgBots() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_maxActiveBgBots;
}

void WorldOrchestrator::SetMaxActiveBgBots(uint32_t maxBots)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_maxActiveBgBots = ClampUint32(maxBots, 0U, 1000U);
}

WorldOrchestrator::GroupQuota WorldOrchestrator::ComputeGroupQuota(bool isRaid, uint32_t maxRaidSize) noexcept
{
    if (!isRaid)
        return GroupQuota{1U, 1U, 3U, 5U};

    if (maxRaidSize <= 10U)
        return GroupQuota{2U, 2U, 6U, 10U};

    if (maxRaidSize <= 20U)
        return GroupQuota{2U, 4U, 14U, 20U};

    return GroupQuota{4U, 8U, 28U, 40U};
}

void WorldOrchestrator::ConfigureOrphanReaper(uint32_t aliveTimeoutMs, uint32_t deadTimeoutMs, uint32_t batchSize)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_orphanAliveTimeoutMs = ClampUint32(aliveTimeoutMs, 5000U, 3600000U);
    m_orphanDeadTimeoutMs = ClampUint32(deadTimeoutMs, 5000U, 3600000U);
    m_orphanReaperBatchSize = ClampUint32(batchSize, 1U, 256U);
}

void WorldOrchestrator::TrackDungeonOccupant(uint64_t botGuid,
                                             uint32_t instanceId,
                                             bool isAlive,
                                             bool hasHumanInInstance,
                                             uint64_t nowMs)
{
    if (botGuid == 0ULL)
        return;

    std::lock_guard<std::mutex> lock(m_mutex);
    auto& occ = m_dungeonOccupants[botGuid];
    if (occ.instanceId != instanceId || hasHumanInInstance || occ.lastSeenMs == 0ULL)
        occ.lastSeenMs = nowMs;
    occ.instanceId = instanceId;
    occ.isAlive = isAlive;
    occ.hasHumanInInstance = hasHumanInInstance;
}

void WorldOrchestrator::RemoveDungeonOccupant(uint64_t botGuid)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_dungeonOccupants.erase(botGuid);
}

std::vector<uint64_t> WorldOrchestrator::CollectOrphansToEvacuate(uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<uint64_t> toEvacuate;
    toEvacuate.reserve((std::min)(m_dungeonOccupants.size(), static_cast<std::size_t>(m_orphanReaperBatchSize)));

    for (auto it = m_dungeonOccupants.begin();
         it != m_dungeonOccupants.end() && toEvacuate.size() < static_cast<std::size_t>(m_orphanReaperBatchSize);)
    {
        const DungeonOccupant& occ = it->second;
        if (occ.hasHumanInInstance)
        {
            ++it;
            continue;
        }

        const uint64_t timeoutMs = static_cast<uint64_t>(occ.isAlive ? m_orphanAliveTimeoutMs : m_orphanDeadTimeoutMs);
        if (nowMs >= occ.lastSeenMs && (nowMs - occ.lastSeenMs) >= timeoutMs)
        {
            toEvacuate.push_back(it->first);
            it = m_dungeonOccupants.erase(it);
            ++m_totalOrphansEvacuated;
        }
        else
        {
            ++it;
        }
    }

    return toEvacuate;
}

std::size_t WorldOrchestrator::TrackedDungeonOccupantCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dungeonOccupants.size();
}

uint64_t WorldOrchestrator::TotalOrphansEvacuated() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_totalOrphansEvacuated;
}

void WorldOrchestrator::Clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_activeBgBots.clear();
    m_dungeonOccupants.clear();
    m_totalOrphansEvacuated = 0ULL;
}

// ---------------------------------------------------------------------------
// Demo acceptance gates (5 fixed gates)
// ---------------------------------------------------------------------------

DemoAcceptanceGates::DemoAcceptanceGates()
{
    SeedLocked();
}

void DemoAcceptanceGates::SeedLocked()
{
    m_gates.clear();
    m_gates.reserve(5U);
    m_gates.push_back(GateState{"cross_session_memory", "pending", "", 0ULL});
    m_gates.push_back(GateState{"observation_callback", "pending", "", 0ULL});
    m_gates.push_back(GateState{"natural_language_group", "pending", "", 0ULL});
    m_gates.push_back(GateState{"lfg_dungeon_run", "pending", "", 0ULL});
    m_gates.push_back(GateState{"opposite_personas", "pending", "", 0ULL});
}

bool DemoAcceptanceGates::SetGate(const std::string& name,
                                  const std::string& status,
                                  const std::string& note,
                                  uint64_t nowMs)
{
    const std::string normStatus = ToLowerAscii(status);
    if (normStatus != "pending" && normStatus != "passed" && normStatus != "failed")
        return false;

    const std::string normName = ToLowerAscii(name);
    const std::string cleanNote = SanitizeFreeText(note, 120U);

    std::lock_guard<std::mutex> lock(m_mutex);
    for (GateState& g : m_gates)
    {
        if (g.name == normName)
        {
            g.status = normStatus;
            g.note = cleanNote;
            g.updatedAtMs = nowMs;
            return true;
        }
    }
    return false;
}

std::vector<DemoAcceptanceGates::GateState> DemoAcceptanceGates::List() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_gates;
}

void DemoAcceptanceGates::Reset()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    SeedLocked();
}

// ---------------------------------------------------------------------------
// Bounded privacy-safe event log (100-entry ring buffer)
// ---------------------------------------------------------------------------

void AiMmoEventLog::Push(const std::string& category, const std::string& message, uint64_t nowMs)
{
    EventLogEntry entry;
    entry.timestampMs = nowMs;
    entry.category = NormalizeEventCategory(category);
    entry.message = SanitizeFreeText(message, kMaxMessageLen);

    std::lock_guard<std::mutex> lock(m_mutex);
    entry.seq = m_nextSeq++;
    while (m_entries.size() >= kMaxEntries)
        m_entries.pop_front();
    m_entries.push_back(std::move(entry));
}

std::vector<AiMmoEventLog::EventLogEntry> AiMmoEventLog::Query(const std::string& filter, std::size_t maxCount) const
{
    std::vector<EventLogEntry> out;
    if (maxCount == 0U)
        return out;

    const std::string normFilter = ToLowerAscii(SanitizeFreeText(filter, 48U));
    std::lock_guard<std::mutex> lock(m_mutex);
    out.reserve((std::min)(maxCount, m_entries.size()));

    for (auto rit = m_entries.rbegin(); rit != m_entries.rend() && out.size() < maxCount; ++rit)
    {
        if (!normFilter.empty() && rit->category != normFilter)
        {
            const std::string lowerMsg = ToLowerAscii(rit->message);
            if (lowerMsg.find(normFilter) == std::string::npos)
                continue;
        }
        out.push_back(*rit);
    }
    return out;
}

std::size_t AiMmoEventLog::Size() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_entries.size();
}

void AiMmoEventLog::Clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.clear();
    m_nextSeq = 1ULL;
}

// ---------------------------------------------------------------------------
// v1.5.0 Mind & Efficiency primitives
// ---------------------------------------------------------------------------

namespace
{

std::string TruncateUtf8Safe(std::string_view input, std::size_t maxBytes)
{
    if (input.size() <= maxBytes)
        return std::string(input);

    std::size_t pos = 0;
    while (pos < input.size())
    {
        const unsigned char lead = static_cast<unsigned char>(input[pos]);
        const std::size_t charLen = (lead < 0x80U)
            ? 1U
            : (std::min)(Utf8CharLength(lead), input.size() - pos);
        if (pos + charLen > maxBytes)
            break;
        pos += charLen;
    }
    return std::string(input.substr(0, pos));
}

bool HasWordToken(std::string_view haystack, std::string_view token) noexcept
{
    if (token.empty() || haystack.size() < token.size())
        return false;

    auto isWordChar = [](unsigned char c) noexcept
    {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    };

    std::size_t pos = 0;
    while ((pos = haystack.find(token, pos)) != std::string_view::npos)
    {
        const bool leftOk = (pos == 0U) || !isWordChar(static_cast<unsigned char>(haystack[pos - 1U]));
        const std::size_t endPos = pos + token.size();
        const bool rightOk = (endPos == haystack.size()) || !isWordChar(static_cast<unsigned char>(haystack[endPos]));
        if (leftOk && rightOk)
            return true;
        pos += 1U;
    }
    return false;
}

} // namespace

bool InsightStore::SetInsight(uint64_t botGuid, uint64_t peerGuid, std::string_view text, uint64_t nowMs)
{
    if (botGuid == 0ULL)
        return false;

    const std::string clean = SanitizeFreeText(text, kMaxInsightChars);
    if (clean.empty())
        return false;

    std::lock_guard<std::mutex> lock(m_mutex);
    auto& q = m_insights[botGuid];
    while (q.size() >= kMaxInsightsPerBot)
        q.pop_front();
    q.push_back(InsightEntry{peerGuid, clean, nowMs});
    return true;
}

std::vector<std::string> InsightStore::GetInsights(uint64_t botGuid, uint64_t peerGuid, std::size_t maxCount) const
{
    std::vector<std::string> out;
    if (botGuid == 0ULL || peerGuid == 0ULL || maxCount == 0U)
        return out;

    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_insights.find(botGuid);
    if (it == m_insights.end())
        return out;

    for (auto rit = it->second.rbegin(); rit != it->second.rend() && out.size() < maxCount; ++rit)
    {
        if (rit->peerGuid == peerGuid)
            out.push_back(rit->text);
    }
    return out;
}

void InsightStore::ClearBot(uint64_t botGuid)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_insights.erase(botGuid);
}

void InsightStore::Clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_insights.clear();
}

bool EventDrivenReplanGate::ShouldReplan(uint64_t botGuid,
                                         uint64_t stateSignatureHash,
                                         std::string_view triggerReason,
                                         uint64_t nowMs,
                                         uint64_t minCooldownMs)
{
    const std::string_view trimmedReason = TrimAsciiSpace(triggerReason);
    const bool hasTrigger = !trimmedReason.empty();

    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_states.find(botGuid);
    if (it == m_states.end())
    {
        m_states.emplace(botGuid, BotPlanState{stateSignatureHash, nowMs});
        ++m_allowedReplans;
        return true;
    }

    BotPlanState& state = it->second;
    const bool sigChanged = (state.lastSignatureHash != stateSignatureHash);

    if (hasTrigger || sigChanged)
    {
        const bool inCooldown = !hasTrigger && (minCooldownMs > 0ULL) &&
                                (nowMs >= state.lastReplanMs) &&
                                ((nowMs - state.lastReplanMs) < minCooldownMs);
        if (inCooldown)
        {
            ++m_skippedReplans;
            return false;
        }
        state.lastSignatureHash = stateSignatureHash;
        state.lastReplanMs = nowMs;
        ++m_allowedReplans;
        return true;
    }

    ++m_skippedReplans;
    return false;
}

uint64_t EventDrivenReplanGate::AllowedReplans() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_allowedReplans;
}

uint64_t EventDrivenReplanGate::SkippedReplans() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_skippedReplans;
}

void EventDrivenReplanGate::Clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_states.clear();
    m_allowedReplans = 0ULL;
    m_skippedReplans = 0ULL;
}

FastPathResult TryZeroTokenFastPath(std::string_view rawMessage)
{
    FastPathResult result;
    const std::string folded = ChatGuard::FoldUtf8Safe(rawMessage, 192U);
    if (folded.empty())
        return result;

    // Order matters: check "dismount" before "mount".
    static constexpr std::array<std::pair<const char*, const char*>, 14> kRules = {{
        {"dismount", "fast_path:dismount"},
        {"mount",    "fast_path:mount"},
        {"buff",     "fast_path:buff"},
        {"drink",    "fast_path:drink"},
        {"eat",      "fast_path:eat"},
        {"wait",     "fast_path:wait"},
        {"stay",     "fast_path:stay"},
        {"vendor",   "fast_path:vendor"},
        {"repair",   "fast_path:repair"},
        {"follow",   "fast_path:follow"},
        {"loot",     "fast_path:loot"},
        {"stop",     "fast_path:stop"},
        {"attack",   "fast_path:attack"},
        {"help",     "fast_path:help"}
    }};

    for (const auto& rule : kRules)
    {
        if (HasWordToken(folded, rule.first))
        {
            result.matched = true;
            result.action = rule.first;
            result.reason = rule.second;
            return result;
        }
    }

    return result;
}

std::string SelectModelTier(bool isInteractive,
                            bool isNovel,
                            const std::string& fastModel,
                            const std::string& reasoningModel)
{
    if ((isInteractive || isNovel) && !reasoningModel.empty())
        return reasoningModel;
    if (!fastModel.empty())
        return fastModel;
    return std::string();
}

// ---------------------------------------------------------------------------
// v1.6.0 Voice bridge, hourly quotas, companion diary & memory condensation
// ---------------------------------------------------------------------------

namespace
{

std::string NormalizeDiaryMood(std::string_view mood)
{
    const std::string lower = ToLowerAscii(TrimAsciiSpace(mood));
    if (lower == "determined" || lower == "cautious" || lower == "cheerful" ||
        lower == "weary" || lower == "proud" || lower == "frustrated" || lower == "neutral")
        return lower;
    return std::string("neutral");
}

std::string NormalizeDiaryType(std::string_view entryType)
{
    const std::string lower = ToLowerAscii(TrimAsciiSpace(entryType));
    if (lower == "dungeon_run" || lower == "boss_kill" || lower == "wipe" ||
        lower == "quest_arc" || lower == "social" || lower == "logout_reflection" ||
        lower == "condensed")
        return lower;
    return std::string("social");
}

uint8_t ClampImportance(uint8_t value) noexcept
{
    if (value < 1U)
        return 1U;
    if (value > 5U)
        return 5U;
    return value;
}

} // namespace

void HourlyQuotaTracker::PruneWindow(std::deque<uint64_t>& timestamps, uint64_t nowMs) noexcept
{
    while (!timestamps.empty())
    {
        const uint64_t ts = timestamps.front();
        if (nowMs >= ts && (nowMs - ts) >= kMsPerHour)
            timestamps.pop_front();
        else
            break;
    }
}

void HourlyQuotaTracker::SetLimits(uint32_t perBotHourly, uint32_t perPlayerHourly)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_perBotHourly = perBotHourly;
    m_perPlayerHourly = perPlayerHourly;
}

bool HourlyQuotaTracker::TryConsume(uint64_t botGuid, uint64_t playerGuid, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    if (botGuid != 0ULL && m_perBotHourly > 0U)
    {
        auto& q = m_botCalls[botGuid];
        PruneWindow(q, nowMs);
        if (q.size() >= static_cast<std::size_t>(m_perBotHourly))
            return false;
    }

    if (playerGuid != 0ULL && m_perPlayerHourly > 0U)
    {
        auto& q = m_playerCalls[playerGuid];
        PruneWindow(q, nowMs);
        if (q.size() >= static_cast<std::size_t>(m_perPlayerHourly))
            return false;
    }

    if (botGuid != 0ULL)
    {
        auto& q = m_botCalls[botGuid];
        PruneWindow(q, nowMs);
        q.push_back(nowMs);
    }

    if (playerGuid != 0ULL)
    {
        auto& q = m_playerCalls[playerGuid];
        PruneWindow(q, nowMs);
        q.push_back(nowMs);
    }

    return true;
}

uint32_t HourlyQuotaTracker::BotUsage(uint64_t botGuid, uint64_t nowMs) const
{
    if (botGuid == 0ULL)
        return 0U;

    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_botCalls.find(botGuid);
    if (it == m_botCalls.end())
        return 0U;

    uint32_t count = 0U;
    for (uint64_t ts : it->second)
    {
        if (nowMs < ts || (nowMs - ts) < kMsPerHour)
            ++count;
    }
    return count;
}

uint32_t HourlyQuotaTracker::PlayerUsage(uint64_t playerGuid, uint64_t nowMs) const
{
    if (playerGuid == 0ULL)
        return 0U;

    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_playerCalls.find(playerGuid);
    if (it == m_playerCalls.end())
        return 0U;

    uint32_t count = 0U;
    for (uint64_t ts : it->second)
    {
        if (nowMs < ts || (nowMs - ts) < kMsPerHour)
            ++count;
    }
    return count;
}

void HourlyQuotaTracker::Clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_botCalls.clear();
    m_playerCalls.clear();
}

DiaryEntry CompanionDiary::AddEntryLocked(uint64_t botGuid,
                                          uint64_t peerGuid,
                                          std::string_view zoneName,
                                          std::string_view mood,
                                          std::string_view entryType,
                                          uint8_t importance,
                                          std::string_view tags,
                                          std::string_view title,
                                          std::string_view body,
                                          uint64_t nowMs)
{
    DiaryEntry entry;
    entry.id = m_nextId++;
    entry.botGuid = botGuid;
    entry.peerGuid = peerGuid;
    entry.timestampMs = nowMs;
    entry.zoneName = SanitizeFreeText(zoneName, 48U);
    entry.mood = NormalizeDiaryMood(mood);
    entry.entryType = NormalizeDiaryType(entryType);
    entry.importance = ClampImportance(importance);
    entry.tags = SanitizeFreeText(tags, 64U);
    entry.title = SanitizeFreeText(title, kMaxTitleChars);
    entry.body = SanitizeFreeText(body, kMaxBodyChars);

    if (botGuid == 0ULL)
        return entry;

    auto& q = m_entries[botGuid];
    while (q.size() >= kMaxEntriesPerBot)
    {
        // Evict the lowest-importance oldest entry first so major memories survive.
        auto victim = q.begin();
        for (auto it = q.begin(); it != q.end(); ++it)
        {
            if (it->importance < victim->importance)
                victim = it;
        }
        q.erase(victim);
        ++m_totalPruned;
    }

    q.push_back(entry);
    return entry;
}

DiaryEntry CompanionDiary::AddEntry(uint64_t botGuid,
                                    uint64_t peerGuid,
                                    std::string_view zoneName,
                                    std::string_view mood,
                                    std::string_view entryType,
                                    uint8_t importance,
                                    std::string_view tags,
                                    std::string_view title,
                                    std::string_view body,
                                    uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return AddEntryLocked(botGuid, peerGuid, zoneName, mood, entryType, importance, tags, title, body, nowMs);
}

std::vector<DiaryEntry> CompanionDiary::GetEntries(uint64_t botGuid,
                                                   uint64_t peerGuid,
                                                   std::string_view typeFilter,
                                                   std::size_t maxCount) const
{
    std::vector<DiaryEntry> out;
    if (botGuid == 0ULL || maxCount == 0U)
        return out;

    const std::string normFilter = ToLowerAscii(TrimAsciiSpace(typeFilter));
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_entries.find(botGuid);
    if (it == m_entries.end())
        return out;

    for (auto rit = it->second.rbegin(); rit != it->second.rend() && out.size() < maxCount; ++rit)
    {
        if (rit->peerGuid != peerGuid)
            continue;
        if (!normFilter.empty() && rit->entryType != normFilter)
            continue;
        out.push_back(*rit);
    }
    return out;
}

std::vector<DiaryEntry> CompanionDiary::GetAllEntriesForBot(uint64_t botGuid, std::size_t maxCount) const
{
    std::vector<DiaryEntry> out;
    if (botGuid == 0ULL || maxCount == 0U)
        return out;

    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_entries.find(botGuid);
    if (it == m_entries.end())
        return out;

    const auto& q = it->second;
    const std::size_t start = (q.size() > maxCount) ? (q.size() - maxCount) : 0U;
    out.reserve(q.size() - start);
    for (std::size_t i = start; i < q.size(); ++i)
        out.push_back(q[i]);
    return out;
}

void CompanionDiary::ImportEntry(const DiaryEntry& entry)
{
    if (entry.botGuid == 0ULL)
        return;

    std::lock_guard<std::mutex> lock(m_mutex);
    DiaryEntry copy = entry;
    if (copy.id >= m_nextId)
        m_nextId = copy.id + 1ULL;
    copy.zoneName = SanitizeFreeText(copy.zoneName, 48U);
    copy.mood = NormalizeDiaryMood(copy.mood);
    copy.entryType = NormalizeDiaryType(copy.entryType);
    copy.importance = ClampImportance(copy.importance);
    copy.tags = SanitizeFreeText(copy.tags, 64U);
    copy.title = SanitizeFreeText(copy.title, kMaxTitleChars);
    copy.body = SanitizeFreeText(copy.body, kMaxBodyChars);

    auto& q = m_entries[copy.botGuid];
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
    while (q.size() >= kMaxEntriesPerBot)
    {
        auto victim = q.begin();
        for (auto it = q.begin(); it != q.end(); ++it)
        {
            if (it->importance < victim->importance)
                victim = it;
        }
        q.erase(victim);
        ++m_totalPruned;
    }
    q.push_back(std::move(copy));
}

std::string CompanionDiary::BuildPromptContext(uint64_t botGuid,
                                               uint64_t peerGuid,
                                               std::size_t maxBytes) const
{
    if (botGuid == 0ULL || maxBytes == 0U)
        return std::string();

    const std::vector<DiaryEntry> entries = GetEntries(botGuid, peerGuid, "", 6U);
    if (entries.empty())
        return std::string();

    std::ostringstream oss;
    for (const DiaryEntry& e : entries)
    {
        oss << "DIARY|mood=" << e.mood
            << "|type=" << e.entryType
            << "|zone=" << SanitizeFreeText(e.zoneName, 32U)
            << "|title=" << SanitizeFreeText(e.title, 48U)
            << "|body=" << SanitizeFreeText(e.body, 140U)
            << '\n';
    }
    return TruncateUtf8Safe(oss.str(), maxBytes);
}

std::size_t CompanionDiary::CondenseSummaries(uint64_t botGuid,
                                              const std::vector<std::string>& rawLines,
                                              std::string_view zoneName,
                                              uint64_t nowMs)
{
    if (botGuid == 0ULL || rawLines.empty())
        return 0U;

    std::vector<std::string> cleaned;
    cleaned.reserve(rawLines.size());
    for (const std::string& line : rawLines)
    {
        const std::string s = SanitizeFreeText(line, 120U);
        if (!s.empty())
            cleaned.push_back(s);
    }
    if (cleaned.empty())
        return 0U;

    std::ostringstream bodyOss;
    bodyOss << "Condensed " << cleaned.size() << " notes:";
    for (std::size_t i = 0; i < cleaned.size(); ++i)
    {
        const std::string piece = (i == 0U) ? (" " + cleaned[i]) : ("; " + cleaned[i]);
        if (bodyOss.str().size() + piece.size() > kMaxBodyChars)
            break;
        bodyOss << piece;
    }

    const std::string title = "Condensed memory (" + std::to_string(cleaned.size()) + ")";
    std::lock_guard<std::mutex> lock(m_mutex);
    AddEntryLocked(botGuid, 0ULL, zoneName, "neutral", "condensed", 3U, "condensed", title, bodyOss.str(), nowMs);
    m_totalCondensed += static_cast<uint64_t>(cleaned.size());
    return cleaned.size();
}

uint64_t CompanionDiary::TotalCondensed() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_totalCondensed;
}

uint64_t CompanionDiary::TotalPruned() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_totalPruned;
}

std::string CompanionDiary::InferMoodFromOutcome(std::string_view outcomeType)
{
    const std::string lower = ToLowerAscii(TrimAsciiSpace(outcomeType));
    if (ContainsToken(lower, "boss_kill") || ContainsToken(lower, "victory") || ContainsToken(lower, "level_up"))
        return std::string("proud");
    if (ContainsToken(lower, "wipe") || ContainsToken(lower, "fail") || ContainsToken(lower, "death"))
        return std::string("frustrated");
    if (ContainsToken(lower, "social") || ContainsToken(lower, "loot") || ContainsToken(lower, "complete"))
        return std::string("cheerful");
    if (ContainsToken(lower, "logout") || ContainsToken(lower, "tired") || ContainsToken(lower, "long_run"))
        return std::string("weary");
    if (ContainsToken(lower, "dungeon") || ContainsToken(lower, "quest") || ContainsToken(lower, "raid"))
        return std::string("determined");
    if (ContainsToken(lower, "low_hp") || ContainsToken(lower, "ambush") || ContainsToken(lower, "risk"))
        return std::string("cautious");
    return std::string("neutral");
}

void CompanionDiary::ClearBot(uint64_t botGuid)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.erase(botGuid);
}

void CompanionDiary::Clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.clear();
    m_nextId = 1ULL;
    m_totalCondensed = 0ULL;
    m_totalPruned = 0ULL;
}

// ---------------------------------------------------------------------------
// v1.7.0 Validated Tool-Call Actions (closed allowlist)
// ---------------------------------------------------------------------------

namespace
{

bool IsCombatDisallowedTool(AllowedToolAction action) noexcept
{
    switch (action)
    {
        case AllowedToolAction::HearthToInn:
        case AllowedToolAction::SetCamp:
        case AllowedToolAction::OfferTrade:
        case AllowedToolAction::ChallengeDuel:
            return true;
        default:
            return false;
    }
}

} // namespace

const char* AllowedToolActionToString(AllowedToolAction a) noexcept
{
    switch (a)
    {
        case AllowedToolAction::InviteToParty:    return "invite_to_party";
        case AllowedToolAction::BuffPlayer:       return "buff_player";
        case AllowedToolAction::ChallengeDuel:    return "challenge_duel";
        case AllowedToolAction::OfferTrade:       return "offer_trade";
        case AllowedToolAction::ShareQuest:       return "share_quest";
        case AllowedToolAction::HearthToInn:      return "hearth_to_inn";
        case AllowedToolAction::SetCamp:          return "set_camp";
        case AllowedToolAction::SendMailThankYou: return "send_mail_thank_you";
        default:                                  return "unknown";
    }
}

bool TryParseAllowedToolAction(std::string_view raw, AllowedToolAction& out) noexcept
{
    const std::string_view trimmed = TrimAsciiSpace(raw);
    if (trimmed.empty())
        return false;

    if (EqualsIgnoreCaseAscii(trimmed, "invite_to_party") || EqualsIgnoreCaseAscii(trimmed, "InviteToParty"))
    {
        out = AllowedToolAction::InviteToParty;
        return true;
    }
    if (EqualsIgnoreCaseAscii(trimmed, "buff_player") || EqualsIgnoreCaseAscii(trimmed, "BuffPlayer"))
    {
        out = AllowedToolAction::BuffPlayer;
        return true;
    }
    if (EqualsIgnoreCaseAscii(trimmed, "challenge_duel") || EqualsIgnoreCaseAscii(trimmed, "ChallengeDuel"))
    {
        out = AllowedToolAction::ChallengeDuel;
        return true;
    }
    if (EqualsIgnoreCaseAscii(trimmed, "offer_trade") || EqualsIgnoreCaseAscii(trimmed, "OfferTrade"))
    {
        out = AllowedToolAction::OfferTrade;
        return true;
    }
    if (EqualsIgnoreCaseAscii(trimmed, "share_quest") || EqualsIgnoreCaseAscii(trimmed, "ShareQuest"))
    {
        out = AllowedToolAction::ShareQuest;
        return true;
    }
    if (EqualsIgnoreCaseAscii(trimmed, "hearth_to_inn") || EqualsIgnoreCaseAscii(trimmed, "HearthToInn"))
    {
        out = AllowedToolAction::HearthToInn;
        return true;
    }
    if (EqualsIgnoreCaseAscii(trimmed, "set_camp") || EqualsIgnoreCaseAscii(trimmed, "SetCamp"))
    {
        out = AllowedToolAction::SetCamp;
        return true;
    }
    if (EqualsIgnoreCaseAscii(trimmed, "send_mail_thank_you") ||
        EqualsIgnoreCaseAscii(trimmed, "send_mail_thankyou") ||
        EqualsIgnoreCaseAscii(trimmed, "SendMailThankYou"))
    {
        out = AllowedToolAction::SendMailThankYou;
        return true;
    }
    return false;
}

std::size_t ToolCallValidator::CooldownKeyHash::operator()(const CooldownKey& key) const noexcept
{
    uint64_t x = key.botGuid ^ (static_cast<uint64_t>(key.action) + 0x9e3779b97f4a7c15ULL +
                                (key.botGuid << 6U) + (key.botGuid >> 2U));
    return static_cast<std::size_t>(SplitMix64(x));
}

void ToolCallValidator::SetCooldownMs(uint64_t cooldownMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_cooldownMs = cooldownMs;
}

ToolCallValidation ToolCallValidator::ValidateAndRecord(const ToolCallRequest& req)
{
    ToolCallValidation res;
    res.sanitizedNote = SanitizeFreeText(req.note, kMaxNoteChars);

    std::lock_guard<std::mutex> lock(m_mutex);
    if (req.botGuid == 0ULL)
    {
        res.rejectReason = "invalid_bot_guid";
        ++m_rejectedCount;
        return res;
    }

    AllowedToolAction action = AllowedToolAction::BuffPlayer;
    if (!TryParseAllowedToolAction(req.toolName, action))
    {
        res.rejectReason = "tool_not_allowed";
        ++m_rejectedCount;
        return res;
    }
    res.action = action;

    if (req.inCombat && IsCombatDisallowedTool(action))
    {
        res.rejectReason = "disallowed_in_combat";
        ++m_rejectedCount;
        return res;
    }

    const CooldownKey key{req.botGuid, action};
    if (m_cooldownMs > 0ULL)
    {
        auto it = m_lastAllowedMs.find(key);
        if (it != m_lastAllowedMs.end())
        {
            const uint64_t lastMs = it->second;
            if (req.nowMs < lastMs || (req.nowMs - lastMs) < m_cooldownMs)
            {
                res.rejectReason = "cooldown_active";
                ++m_rejectedCount;
                return res;
            }
        }
    }

    m_lastAllowedMs[key] = req.nowMs;
    res.allowed = true;
    ++m_acceptedCount;
    return res;
}

uint64_t ToolCallValidator::AcceptedCount() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_acceptedCount;
}

uint64_t ToolCallValidator::RejectedCount() const noexcept
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_rejectedCount;
}

std::string ToolCallValidator::BuildToolPromptList() const
{
    return "TOOLS:invite_to_party,buff_player,challenge_duel,offer_trade,share_quest,hearth_to_inn,set_camp,send_mail_thank_you";
}

void ToolCallValidator::Clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_cooldownMs = kDefaultCooldownMs;
    m_acceptedCount = 0ULL;
    m_rejectedCount = 0ULL;
    m_lastAllowedMs.clear();
}

// ---------------------------------------------------------------------------
// Thread-safe runtime facade singleton
// ---------------------------------------------------------------------------

AiMmoBridgeRuntime& AiMmoBridgeRuntime::Instance()
{
    static AiMmoBridgeRuntime s_instance;
    return s_instance;
}

AiMmoBridgeRuntime::AiMmoBridgeRuntime()
{
    m_options.Clamp();
    m_world.SetMaxActiveBgBots(m_options.maxActiveBgBots);
    m_world.ConfigureOrphanReaper(m_options.orphanAliveTimeoutMs,
                                  m_options.orphanDeadTimeoutMs,
                                  m_options.orphanReaperBatchSize);
}

void AiMmoBridgeRuntime::SetBootContext(uint64_t bootNonce, uint64_t generation)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_bootNonce = bootNonce;
    m_generation = generation;
}

uint64_t AiMmoBridgeRuntime::BootNonce() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_bootNonce;
}

uint64_t AiMmoBridgeRuntime::Generation() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_generation;
}

SyntheticProfile AiMmoBridgeRuntime::EnsureProfile(uint64_t botGuid, uint32_t level, uint32_t roleHint)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_levels[botGuid] = level;

    auto it = m_profiles.find(botGuid);
    if (it != m_profiles.end())
        return it->second;

    SyntheticProfile profile = BuildSyntheticProfile(botGuid, level, roleHint);
    m_drives[botGuid] = profile.initialDrives;
    m_profiles.emplace(botGuid, profile);
    return profile;
}

SyntheticProfile AiMmoBridgeRuntime::GetProfile(uint64_t botGuid) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_profiles.find(botGuid);
    if (it != m_profiles.end())
        return it->second;
    SyntheticProfile fallback{};
    fallback.botGuid = botGuid;
    return fallback;
}

void AiMmoBridgeRuntime::ImportDrives(uint64_t botGuid, LifeArc arc, const DriveVector& drives, uint32_t twinkBracket)
{
    if (botGuid == 0ULL)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    DriveVector normalized = drives;
    NormalizeDrives(normalized);
    m_drives[botGuid] = normalized;
    auto& profile = m_profiles[botGuid];
    if (profile.botGuid == 0ULL)
        profile = BuildSyntheticProfile(botGuid, 1U, 0U);
    profile.botGuid = botGuid;
    profile.lifeArc = arc;
    profile.initialDrives = normalized;
    profile.twinkBracket = twinkBracket;
}

std::vector<uint64_t> AiMmoBridgeRuntime::GetLoadedBotGuids() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::unordered_set<uint64_t> unique;
    for (const auto& kv : m_profiles)
        unique.insert(kv.first);
    for (const auto& kv : m_drives)
        unique.insert(kv.first);
    for (const auto& kv : m_goalHierarchies)
        unique.insert(kv.first);
    std::vector<uint64_t> out;
    out.reserve(unique.size());
    for (uint64_t guid : unique)
        out.push_back(guid);
    return out;
}

DriveVector AiMmoBridgeRuntime::GetDrives(uint64_t botGuid)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_drives.find(botGuid);
    if (it != m_drives.end())
        return it->second;

    DriveVector d = InitialDrivesFor(botGuid, 0U);
    m_drives.emplace(botGuid, d);
    return d;
}

void AiMmoBridgeRuntime::ApplyDriveOutcome(uint64_t botGuid, const DriveVector& delta, float learningRate)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_drives.find(botGuid);
    if (it == m_drives.end())
        it = m_drives.emplace(botGuid, InitialDrivesFor(botGuid, 0U)).first;
    ApplyOutcome(it->second, delta, learningRate);
}

bool AiMmoBridgeRuntime::TryAcceptPermit(uint64_t decisionId, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_permitRing.TryAccept(decisionId, nowMs);
}

void AiMmoBridgeRuntime::MarkActivityIndeterminate(uint64_t botGuid, uint64_t activityId, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_indeterminateGuard.MarkIndeterminate(botGuid, activityId, nowMs);
}

bool AiMmoBridgeRuntime::IsActivityBlocked(uint64_t botGuid, uint64_t activityId) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_indeterminateGuard.IsBlocked(botGuid, activityId);
}

bool AiMmoBridgeRuntime::ReconcileActivity(uint64_t botGuid, uint64_t activityId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_indeterminateGuard.Reconcile(botGuid, activityId);
}

void AiMmoBridgeRuntime::RecordReceipt(uint64_t botGuid, EpisodicReceipt receipt)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (receipt.bootNonce == 0ULL)
        receipt.bootNonce = m_bootNonce;
    if (receipt.generation == 0ULL)
        receipt.generation = m_generation;
    m_receiptRing.Push(botGuid, std::move(receipt));
}

std::vector<EpisodicReceipt> AiMmoBridgeRuntime::GetReceipts(uint64_t botGuid) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_receiptRing.GetForBot(botGuid);
}

bool AiMmoBridgeRuntime::StoreMemory(MemoryEntry entry)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_memoryFilter.Add(std::move(entry));
}

std::vector<MemoryEntry> AiMmoBridgeRuntime::QueryMemories(uint64_t ownerBotGuid,
                                                           MemoryAudience requestedAudience,
                                                           uint64_t peerGuid,
                                                           std::size_t maxResults) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_memoryFilter.Query(ownerBotGuid, requestedAudience, peerGuid, maxResults);
}

ChatDecision AiMmoBridgeRuntime::EvaluateChat(const ChatCandidate& candidate)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_chatGuard.EvaluateAndRecord(candidate);
}

void AiMmoBridgeRuntime::RecordSyntheticChatEcho(uint64_t botGuid, std::string_view text, uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_chatGuard.RecordSyntheticEcho(botGuid, text, nowMs);
}

void AiMmoBridgeRuntime::SetMarketConfig(double alpha, double meanReversion, double maxBiasPct)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_marketBias.SetConfig(alpha, meanReversion, maxBiasPct);
}

bool AiMmoBridgeRuntime::ObserveMarketPrice(uint32_t itemId, double percentDeltaFromBaseline, bool sellerIsAhBot)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_marketBias.Observe(itemId, percentDeltaFromBaseline, sellerIsAhBot);
}

void AiMmoBridgeRuntime::RevertMarketBiases()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_marketBias.RevertAll();
}

double AiMmoBridgeRuntime::GetMarketBias(uint32_t itemId) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_marketBias.GetBias(itemId);
}

std::vector<std::pair<uint32_t, double>> AiMmoBridgeRuntime::SnapshotMarketBiases() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_marketBias.SnapshotAll();
}

void AiMmoBridgeRuntime::ImportMarketBias(uint32_t itemId, double bias)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_marketBias.ImportItem(itemId, bias);
}

void AiMmoBridgeRuntime::RecordDecisionEvent(uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rollup.RecordDecision(nowMs);
}

void AiMmoBridgeRuntime::RecordCompletionEvent(uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rollup.RecordCompletion(nowMs);
}

void AiMmoBridgeRuntime::RecordFailureEvent(uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rollup.RecordFailure(nowMs);
}

void AiMmoBridgeRuntime::RecordFallbackEvent(uint64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rollup.RecordFallback(nowMs);
}

RollupTotals AiMmoBridgeRuntime::GetRollupTotals(uint64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_rollup.Totals(nowMs);
}

std::array<HourlyBucket, HourlyActivityRollup::kBucketCount>
AiMmoBridgeRuntime::SnapshotRollupBuckets(uint64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_rollup.SnapshotBuckets(nowMs);
}

void AiMmoBridgeRuntime::ImportRollupBucket(const HourlyBucket& bucket)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rollup.ImportBucket(bucket);
}

std::vector<std::string> AiMmoBridgeRuntime::BuildDiagnosticsLines(uint64_t botGuid, uint64_t nowMs) const
{
    std::vector<std::string> lines;
    lines.reserve(6);

    DriveVector d;
    uint32_t level = 1U;
    uint32_t twink = 0U;
    LifeArc arc = LifeArc::Leveling;
    uint64_t bootNonce = 0ULL;
    uint64_t generation = 0ULL;
    std::size_t blockedForBot = 0U;
    std::size_t permitRingSize = 0U;
    std::size_t receiptCount = 0U;
    bool hasLatest = false;
    EpisodicReceipt latest{};
    std::size_t ewmaItems = 0U;
    double ewmaMeanAbs = 0.0;
    RollupTotals rollup{};

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        bootNonce = m_bootNonce;
        generation = m_generation;
        auto lvlIt = m_levels.find(botGuid);
        if (lvlIt != m_levels.end())
            level = lvlIt->second;

        auto drvIt = m_drives.find(botGuid);
        d = (drvIt != m_drives.end()) ? drvIt->second : InitialDrivesFor(botGuid, 0U);
        twink = DesiredTwinkBracket(level, d);
        arc = DeriveLifeArc(d, level, twink);

        blockedForBot = m_indeterminateGuard.BlockedCountForBot(botGuid);
        permitRingSize = m_permitRing.Size();
        receiptCount = m_receiptRing.CountForBot(botGuid);
        hasLatest = m_receiptRing.GetLatestForBot(botGuid, latest);
        ewmaItems = m_marketBias.TrackedItemCount();
        ewmaMeanAbs = m_marketBias.MeanAbsoluteBias();
        rollup = m_rollup.Totals(nowMs);
    }

    const BudgetSnapshot budget = m_budget.Snapshot(nowMs);

    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(3)
            << "DRIVES|bot=" << botGuid
            << "|prog=" << d.progression
            << "|wealth=" << d.wealth
            << "|pvp=" << d.pvp
            << "|pve=" << d.pveGroup
            << "|social=" << d.socialGuild
            << "|chill=" << d.chillExplore
            << "|arc=" << LifeArcToString(arc)
            << "|twink=" << twink;
        lines.push_back(oss.str());
    }

    {
        std::ostringstream oss;
        oss << "PROVENANCE|bot=" << botGuid
            << "|boot=" << bootNonce
            << "|gen=" << generation
            << "|indeterminate=" << blockedForBot
            << "|permit_ring=" << permitRingSize;
        lines.push_back(oss.str());
    }

    {
        std::ostringstream oss;
        oss << "RECEIPT|bot=" << botGuid
            << "|count=" << receiptCount;
        if (hasLatest)
        {
            oss << "|last_act=" << latest.activityId
                << "|adapter=" << SanitizeDiagToken(latest.adapter, 24)
                << "|ok=" << (latest.ok ? 1 : 0)
                << "|indet=" << (latest.indeterminate ? 1 : 0)
                << "|ts=" << latest.timestampMs;
        }
        else
        {
            oss << "|last_act=0|adapter=none|ok=0|indet=0|ts=0";
        }
        lines.push_back(oss.str());
    }

    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(3)
            << "EWMA|items=" << ewmaItems
            << "|mean_abs_bias=" << ewmaMeanAbs
            << "|alpha=" << EwmaMarketBias::kAlpha
            << "|reversion=" << EwmaMarketBias::kMeanReversion
            << "|clamp=" << EwmaMarketBias::kMaxBias;
        lines.push_back(oss.str());
    }

    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(4)
            << "BUDGET|day=" << budget.utcDayKey
            << "|spent=" << budget.spentUsd
            << "|limit=" << budget.dailyLimitUsd
            << "|reserve=" << budget.interactiveReserveFraction
            << "|paused=" << (budget.paused ? 1 : 0)
            << "|interactive_ok=" << (budget.interactiveAllowed ? 1 : 0)
            << "|bg_ok=" << (budget.backgroundAllowed ? 1 : 0)
            << "|breaker_open=" << (budget.circuitBreakerOpen ? 1 : 0)
            << "|http_err=" << budget.consecutiveHttpErrors
            << "|last_status=" << budget.lastHttpStatus;
        lines.push_back(oss.str());
    }

    {
        std::ostringstream oss;
        oss << "ROLLUP|decisions=" << rollup.decisions
            << "|completions=" << rollup.completions
            << "|failures=" << rollup.failures
            << "|fallbacks=" << rollup.fallbacks
            << "|active_buckets=" << rollup.activeBuckets
            << "|window_hours=" << HourlyActivityRollup::kBucketCount;
        lines.push_back(oss.str());
    }

    return lines;
}

void AiMmoBridgeRuntime::SetVoiceHookCallback(VoiceHookCallback cb)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_voiceHookCallback = std::move(cb);
}

bool AiMmoBridgeRuntime::EmitVoiceLine(uint64_t botGuid,
                                       MemoryAudience audience,
                                       uint32_t channel,
                                       std::string_view text,
                                       uint64_t nowMs)
{
    // Critical privacy & opt-in guard: never emit when voice_bridge is OFF
    // and never leak OwnerPrivate whispers into proximity voice.
    if (!m_flags.Get("voice_bridge", false) || audience == MemoryAudience::OwnerPrivate || botGuid == 0ULL)
        return false;

    const std::string cleanText = SanitizeFreeText(text, 240U);
    if (cleanText.empty())
        return false;

    VoiceHookCallback cb;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cb = m_voiceHookCallback;
    }
    if (!cb)
        return false;

    VoiceEmitEvent ev;
    ev.botGuid = botGuid;
    ev.channel = channel;
    ev.text = cleanText;
    ev.timestampMs = nowMs;
    cb(ev);
    m_voiceLinesEmitted.fetch_add(1ULL, std::memory_order_relaxed);
    return true;
}

uint64_t AiMmoBridgeRuntime::VoiceLinesEmitted() const noexcept
{
    return m_voiceLinesEmitted.load(std::memory_order_relaxed);
}

void AiMmoBridgeRuntime::SetPaidLlmPaused(bool paused)
{
    m_budget.SetPaused(paused);
}

bool AiMmoBridgeRuntime::IsPaidLlmPaused() const noexcept
{
    return m_budget.IsPaused();
}

std::size_t AiMmoBridgeRuntime::CondenseBotDiary(uint64_t botGuid,
                                                 const std::vector<std::string>& rawLines,
                                                 std::string_view zoneName,
                                                 uint64_t nowMs)
{
    if (!m_flags.Get("memory_condensation", true))
        return 0U;
    return m_diary.CondenseSummaries(botGuid, rawLines, zoneName, nowMs);
}

AiMmoRuntimeOptions AiMmoBridgeRuntime::GetOptions() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_options;
}

void AiMmoBridgeRuntime::SetOptions(AiMmoRuntimeOptions opt)
{
    opt.Clamp();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_options = opt;
        ChatGuardConfig cg = m_chatGuard.GetConfig();
        cg.globalCooldownMs = opt.globalChatCooldownMs;
        cg.zoneCooldownMs = opt.zoneChatCooldownMs;
        cg.botCooldownMs = opt.botReplyCooldownMs;
        cg.maxReplyChainDepth = opt.maxReplyChainDepth;
        m_chatGuard.SetConfig(cg);
    }
    // Push budget settings into the thread-safe ledger (dailyLimitUsd <= 0.0 stays unlimited).
    m_budget.SetConfig(opt.dailyBudgetUsd, opt.interactiveReserveFraction);
    m_world.SetMaxActiveBgBots(opt.maxActiveBgBots);
    m_world.ConfigureOrphanReaper(opt.orphanAliveTimeoutMs,
                                  opt.orphanDeadTimeoutMs,
                                  opt.orphanReaperBatchSize);
}

bool AiMmoBridgeRuntime::ApplyOptionKV(const std::string& key, const std::string& value, std::string& outError)
{
    outError.clear();
    const std::string normKey = ToLowerAscii(key);

    AiMmoRuntimeOptions opt = GetOptions();
    if (normKey == "routermode" || normKey == "router_mode")
    {
        const std::string mode = ToLowerAscii(value);
        if (mode != "local_drive" && mode != "openai_compat" && mode != "external_router")
        {
            outError = "invalid routerMode (expected local_drive|openai_compat|external_router)";
            return false;
        }
        opt.routerMode = mode;
    }
    else if (normKey == "routerurl" || normKey == "router_url")
    {
        opt.routerUrl = SanitizeRouterUrl(value);
    }
    else if (normKey == "tokenenvvar" || normKey == "token_env_var")
    {
        opt.tokenEnvVar = SanitizeEnvVarName(value);
    }
    else if (normKey == "timeoutms" || normKey == "timeout_ms")
    {
        if (!ParseUint32Strict(value, opt.timeoutMs))
        {
            outError = "invalid uint32 for timeoutMs";
            return false;
        }
    }
    else if (normKey == "dailybudgetusd" || normKey == "daily_budget_usd" || normKey == "daily_cap_usd")
    {
        if (!ParseDoubleStrict(value, opt.dailyBudgetUsd))
        {
            outError = "invalid double for dailyBudgetUsd";
            return false;
        }
    }
    else if (normKey == "interactivereservefraction" || normKey == "interactive_reserve_fraction")
    {
        if (!ParseDoubleStrict(value, opt.interactiveReserveFraction))
        {
            outError = "invalid double for interactiveReserveFraction";
            return false;
        }
    }
    else if (normKey == "reserve_pct")
    {
        double pct = 0.0;
        if (!ParseDoubleStrict(value, pct))
        {
            outError = "invalid double for reserve_pct";
            return false;
        }
        opt.interactiveReserveFraction = pct / 100.0;
    }
    else if (normKey == "minconfidence" || normKey == "min_confidence")
    {
        if (!ParseDoubleStrict(value, opt.minConfidence))
        {
            outError = "invalid double for minConfidence";
            return false;
        }
    }
    else if (normKey == "min_confidence_pct")
    {
        double pct = 0.0;
        if (!ParseDoubleStrict(value, pct))
        {
            outError = "invalid double for min_confidence_pct";
            return false;
        }
        opt.minConfidence = pct / 100.0;
    }
    else if (normKey == "maxpricingbiaspct" || normKey == "max_pricing_bias_pct" || normKey == "max_bias_pct")
    {
        if (!ParseInt32Strict(value, opt.maxPricingBiasPct))
        {
            outError = "invalid int32 for maxPricingBiasPct";
            return false;
        }
    }
    else if (normKey == "maxreplychaindepth" || normKey == "max_reply_chain_depth" || normKey == "max_reply_depth")
    {
        if (!ParseUint32Strict(value, opt.maxReplyChainDepth))
        {
            outError = "invalid uint32 for maxReplyChainDepth";
            return false;
        }
    }
    else if (normKey == "maxactivebgbots" || normKey == "max_active_bg_bots" || normKey == "max_bg_bots")
    {
        if (!ParseUint32Strict(value, opt.maxActiveBgBots))
        {
            outError = "invalid uint32 for maxActiveBgBots";
            return false;
        }
    }
    else if (normKey == "maxraidsize" || normKey == "max_raid_size")
    {
        if (!ParseUint32Strict(value, opt.maxRaidSize))
        {
            outError = "invalid uint32 for maxRaidSize";
            return false;
        }
    }
    else if (normKey == "globalchatcooldownms" || normKey == "global_chat_cooldown_ms" || normKey == "global_chat_cd_ms")
    {
        if (!ParseUint32Strict(value, opt.globalChatCooldownMs))
        {
            outError = "invalid uint32 for globalChatCooldownMs";
            return false;
        }
    }
    else if (normKey == "zonechatcooldownms" || normKey == "zone_chat_cooldown_ms" || normKey == "zone_chat_cd_ms")
    {
        if (!ParseUint32Strict(value, opt.zoneChatCooldownMs))
        {
            outError = "invalid uint32 for zoneChatCooldownMs";
            return false;
        }
    }
    else if (normKey == "botpubliccooldownms" || normKey == "bot_public_cooldown_ms" || normKey == "bot_public_cd_ms")
    {
        if (!ParseUint32Strict(value, opt.botPublicCooldownMs))
        {
            outError = "invalid uint32 for botPublicCooldownMs";
            return false;
        }
    }
    else if (normKey == "botreplycooldownms" || normKey == "bot_reply_cooldown_ms")
    {
        if (!ParseUint32Strict(value, opt.botReplyCooldownMs))
        {
            outError = "invalid uint32 for botReplyCooldownMs";
            return false;
        }
    }
    else if (normKey == "orphanreaperintervalms" || normKey == "orphan_reaper_interval_ms")
    {
        if (!ParseUint32Strict(value, opt.orphanReaperIntervalMs))
        {
            outError = "invalid uint32 for orphanReaperIntervalMs";
            return false;
        }
    }
    else if (normKey == "orphanalivetimeoutms" || normKey == "orphan_alive_timeout_ms")
    {
        if (!ParseUint32Strict(value, opt.orphanAliveTimeoutMs))
        {
            outError = "invalid uint32 for orphanAliveTimeoutMs";
            return false;
        }
    }
    else if (normKey == "orphandeadtimeoutms" || normKey == "orphan_dead_timeout_ms")
    {
        if (!ParseUint32Strict(value, opt.orphanDeadTimeoutMs))
        {
            outError = "invalid uint32 for orphanDeadTimeoutMs";
            return false;
        }
    }
    else if (normKey == "orphanreaperbatchsize" || normKey == "orphan_reaper_batch_size")
    {
        if (!ParseUint32Strict(value, opt.orphanReaperBatchSize))
        {
            outError = "invalid uint32 for orphanReaperBatchSize";
            return false;
        }
    }
    else
    {
        outError = "unknown option key";
        return false;
    }

    SetOptions(std::move(opt));
    return true;
}

RuntimeModeConfig AiMmoBridgeRuntime::GetModeConfig() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_modeConfig;
}

void AiMmoBridgeRuntime::SetModeConfig(const RuntimeModeConfig& cfg)
{
    bool planningChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const BackendMode before = m_modeConfig.EffectiveFor("llm_planning");
        m_modeConfig = cfg;
        planningChanged = (m_modeConfig.EffectiveFor("llm_planning") != before);
    }
    if (planningChanged)
        m_planningModeGeneration.fetch_add(1ULL, std::memory_order_release);
}

void AiMmoBridgeRuntime::SetGlobalMode(BackendMode mode)
{
    bool planningChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const BackendMode before = m_modeConfig.EffectiveFor("llm_planning");
        m_modeConfig.globalMode = mode;
        planningChanged = (m_modeConfig.EffectiveFor("llm_planning") != before);
    }
    if (planningChanged)
        m_planningModeGeneration.fetch_add(1ULL, std::memory_order_release);
}

bool AiMmoBridgeRuntime::SetSubsystemMode(std::string_view subsystem, SubsystemBackend mode)
{
    bool ok = false;
    bool planningChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const BackendMode before = m_modeConfig.EffectiveFor("llm_planning");
        ok = m_modeConfig.SetSubsystem(subsystem, mode);
        if (ok)
            planningChanged = (m_modeConfig.EffectiveFor("llm_planning") != before);
    }
    if (planningChanged)
        m_planningModeGeneration.fetch_add(1ULL, std::memory_order_release);
    return ok;
}

BackendMode AiMmoBridgeRuntime::EffectiveModeFor(std::string_view subsystem) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_modeConfig.EffectiveFor(subsystem);
}

bool AiMmoBridgeRuntime::ShouldRunNative(std::string_view subsystem) const
{
    return EffectiveModeFor(subsystem) == BackendMode::Native;
}

uint64_t AiMmoBridgeRuntime::PlanningModeGeneration() const noexcept
{
    return m_planningModeGeneration.load(std::memory_order_acquire);
}

void AiMmoBridgeRuntime::ClearBot(uint64_t botGuid)
{
    if (botGuid == 0ULL)
        return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_profiles.erase(botGuid);
        m_drives.erase(botGuid);
        m_levels.erase(botGuid);
        m_goalHierarchies.erase(botGuid);
        m_receiptRing.ClearBot(botGuid);
        m_memoryFilter.ClearBot(botGuid);
    }
    m_insights.ClearBot(botGuid);
    m_diary.ClearBot(botGuid);
    m_world.RemoveDungeonOccupant(botGuid);
    m_world.ReleaseBgSlot(botGuid);
}

void AiMmoBridgeRuntime::SetGoalHierarchy(uint64_t botGuid, GoalHierarchy hierarchy)
{
    if (botGuid == 0ULL)
        return;

    hierarchy.longTermArc = SanitizeFreeText(hierarchy.longTermArc, 160U);
    hierarchy.sessionGoal = SanitizeFreeText(hierarchy.sessionGoal, 160U);
    hierarchy.immediateAction = SanitizeFreeText(hierarchy.immediateAction, 160U);

    std::lock_guard<std::mutex> lock(m_mutex);
    m_goalHierarchies[botGuid] = std::move(hierarchy);
}

GoalHierarchy AiMmoBridgeRuntime::GetGoalHierarchy(uint64_t botGuid) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_goalHierarchies.find(botGuid);
    if (it != m_goalHierarchies.end())
        return it->second;
    return GoalHierarchy{};
}

void AiMmoBridgeRuntime::RecordFastPathHit() noexcept
{
    m_fastPathHits.fetch_add(1ULL, std::memory_order_relaxed);
}

uint64_t AiMmoBridgeRuntime::FastPathHits() const noexcept
{
    return m_fastPathHits.load(std::memory_order_relaxed);
}

void AiMmoBridgeRuntime::SetTwoTierModels(std::string fastModel, std::string reasoningModel)
{
    std::string cleanFast = SanitizeFreeText(fastModel, 96U);
    std::string cleanReasoning = SanitizeFreeText(reasoningModel, 96U);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_fastModel = std::move(cleanFast);
    m_reasoningModel = std::move(cleanReasoning);
}

std::string AiMmoBridgeRuntime::GetFastModel() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_fastModel;
}

std::string AiMmoBridgeRuntime::GetReasoningModel() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_reasoningModel;
}

std::string AiMmoBridgeRuntime::BuildGroundedPromptBlock(uint64_t botGuid,
                                                         MemoryAudience audience,
                                                         uint64_t peerGuid,
                                                         bool prefixCachingOrder,
                                                         std::size_t maxBytes) const
{
    if (maxBytes == 0U)
        return std::string();

    SyntheticProfile profile;
    DriveVector d;
    uint32_t level = 1U;
    GoalHierarchy goals;
    std::vector<EpisodicReceipt> receipts;
    std::vector<MemoryEntry> memories;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto lvlIt = m_levels.find(botGuid);
        if (lvlIt != m_levels.end())
            level = lvlIt->second;

        auto profIt = m_profiles.find(botGuid);
        profile = (profIt != m_profiles.end())
            ? profIt->second
            : BuildSyntheticProfile(botGuid, level, 0U);

        auto drvIt = m_drives.find(botGuid);
        d = (drvIt != m_drives.end()) ? drvIt->second : profile.initialDrives;

        auto goalIt = m_goalHierarchies.find(botGuid);
        if (goalIt != m_goalHierarchies.end())
            goals = goalIt->second;

        receipts = m_receiptRing.GetForBot(botGuid);
        memories = m_memoryFilter.Query(botGuid, audience, peerGuid, 8U);
    }

    const std::vector<std::string> insights = m_insights.GetInsights(botGuid, peerGuid, 4U);

    // Static cache-friendly prefix: persona / archetype / schedule.
    std::ostringstream staticOss;
    staticOss << "PERSONA|bot=" << botGuid
              << "|arc=" << LifeArcToString(profile.lifeArc)
              << "|role=" << profile.seedRoleHint
              << "|sched_start=" << profile.activeStartMinuteUtc
              << "|sched_dur=" << profile.activeDurationMinutes
              << "|twink=" << profile.twinkBracket
              << '\n';
    const std::string staticBlock = staticOss.str();

    // Dynamic suffix: drives, goal hierarchy, insights, last 6 receipts, audience-isolated memories.
    std::ostringstream dynOss;
    dynOss << std::fixed << std::setprecision(2)
           << "DRIVES|prog=" << d.progression
           << "|wealth=" << d.wealth
           << "|pvp=" << d.pvp
           << "|pve=" << d.pveGroup
           << "|social=" << d.socialGuild
           << "|chill=" << d.chillExplore
           << '\n';

    if (!goals.longTermArc.empty() || !goals.sessionGoal.empty() || !goals.immediateAction.empty())
    {
        dynOss << "GOALS|arc=" << SanitizeFreeText(goals.longTermArc, 120U)
               << "|session=" << SanitizeFreeText(goals.sessionGoal, 120U)
               << "|now=" << SanitizeFreeText(goals.immediateAction, 120U)
               << '\n';
    }

    for (const std::string& insight : insights)
        dynOss << "INSIGHT|" << SanitizeFreeText(insight, InsightStore::kMaxInsightChars) << '\n';

    if (m_flags.Get("companion_diary", true))
    {
        const std::string diaryCtx = m_diary.BuildPromptContext(botGuid, peerGuid, 420U);
        if (!diaryCtx.empty())
            dynOss << diaryCtx;
    }

    for (const EpisodicReceipt& r : receipts)
    {
        dynOss << "RECEIPT|act=" << r.activityId
               << "|adapter=" << SanitizeDiagToken(r.adapter, 24U)
               << "|ok=" << (r.ok ? 1 : 0)
               << "|indet=" << (r.indeterminate ? 1 : 0)
               << "|note=" << SanitizeFreeText(r.note, 64U)
               << '\n';
    }

    for (const MemoryEntry& m : memories)
    {
        // Defense in depth: never emit OwnerPrivate memories unless exact matching peer and audience.
        if (m.audience == MemoryAudience::OwnerPrivate)
        {
            if (audience != MemoryAudience::OwnerPrivate || peerGuid == 0ULL || m.peerGuid != peerGuid || m.selfOriginated)
                continue;
        }
        dynOss << "MEM|aud=" << MemoryAudienceToString(m.audience)
               << "|txt=" << SanitizeFreeText(m.summary, 120U)
               << '\n';
    }

    const std::string dynamicBlock = dynOss.str();
    const std::string combined = prefixCachingOrder
        ? (staticBlock + dynamicBlock)
        : (dynamicBlock + staticBlock);

    return TruncateUtf8Safe(combined, maxBytes);
}

std::string AiMmoBridgeRuntime::BuildAddonTelemetryPayload(uint64_t botGuid,
                                                           uint64_t nowMs,
                                                           const std::string& logFilter) const
{
    const AiMmoRuntimeOptions opt = GetOptions();
    const RuntimeModeConfig modeCfg = GetModeConfig();
    const auto flags = m_flags.List();
    const auto diagLines = BuildDiagnosticsLines(botGuid, nowMs);
    const std::size_t activeBg = m_world.ActiveBgBotCount();
    const uint32_t bgCap = m_world.MaxActiveBgBots();
    const WorldOrchestrator::GroupQuota partyQuota = WorldOrchestrator::ComputeGroupQuota(false, opt.maxRaidSize);
    const WorldOrchestrator::GroupQuota raidQuota = WorldOrchestrator::ComputeGroupQuota(true, opt.maxRaidSize);
    const std::size_t dungeonOccupants = m_world.TrackedDungeonOccupantCount();
    const uint64_t orphansEvacuated = m_world.TotalOrphansEvacuated();
    const auto gates = m_gates.List();
    const auto logs = m_logs.Query(logFilter, 20U);

    std::ostringstream oss;

    // CFG|...
    oss << std::fixed << std::setprecision(2)
        << "CFG|mode=" << SanitizeDiagToken(opt.routerMode, 24U)
        << "|url=" << SanitizeFreeText(opt.routerUrl, 120U)
        << "|token_env=" << SanitizeEnvVarName(opt.tokenEnvVar)
        << "|timeout_ms=" << opt.timeoutMs
        << "|daily_budget=" << opt.dailyBudgetUsd
        << "|reserve=" << opt.interactiveReserveFraction
        << "|min_conf=" << opt.minConfidence
        << "|max_bias_pct=" << opt.maxPricingBiasPct
        << "|reply_depth=" << opt.maxReplyChainDepth
        << "|bg_cap=" << opt.maxActiveBgBots
        << "|raid_size=" << opt.maxRaidSize
        << "|chat_global_ms=" << opt.globalChatCooldownMs
        << "|chat_zone_ms=" << opt.zoneChatCooldownMs
        << "|chat_pub_ms=" << opt.botPublicCooldownMs
        << "|chat_reply_ms=" << opt.botReplyCooldownMs
        << "|reaper_int_ms=" << opt.orphanReaperIntervalMs
        << "|reaper_alive_ms=" << opt.orphanAliveTimeoutMs
        << "|reaper_dead_ms=" << opt.orphanDeadTimeoutMs
        << "|reaper_batch=" << opt.orphanReaperBatchSize
        << '\n';

    // MODE|...
    oss << "MODE|global=" << BackendModeToString(modeCfg.globalMode)
        << "|planning=" << BackendModeToString(modeCfg.EffectiveFor("planning"))
        << "|decide=" << BackendModeToString(modeCfg.EffectiveFor("decide"))
        << "|budget=" << BackendModeToString(modeCfg.EffectiveFor("budget"))
        << "|breaker=" << BackendModeToString(modeCfg.EffectiveFor("breaker"))
        << "|chat=" << BackendModeToString(modeCfg.EffectiveFor("chat"))
        << "|market=" << BackendModeToString(modeCfg.EffectiveFor("market"))
        << "|drives=" << BackendModeToString(modeCfg.EffectiveFor("drives"))
        << "|world=" << BackendModeToString(modeCfg.EffectiveFor("world"))
        << "|logs=" << BackendModeToString(modeCfg.EffectiveFor("logs"))
        << "|privacy=" << BackendModeToString(modeCfg.EffectiveFor("privacy"))
        << '\n';

    // FLAGS|...
    oss << "FLAGS";
    for (const auto& kv : flags)
        oss << '|' << SanitizeDiagToken(kv.first, 48U) << '=' << (kv.second ? 1 : 0);
    oss << '\n';

    // MIND|...
    oss << "MIND|fast_hits=" << FastPathHits()
        << "|replan_allowed=" << m_replanGate.AllowedReplans()
        << "|replan_skipped=" << m_replanGate.SkippedReplans()
        << "|prefix_cache=" << (m_flags.Get("prompt_prefix_caching", true) ? 1 : 0)
        << "|event_replan=" << (m_flags.Get("event_driven_replan", true) ? 1 : 0)
        << "|fast_paths=" << (m_flags.Get("zero_token_fast_paths", true) ? 1 : 0)
        << "|two_tier=" << (m_flags.Get("two_tier_models", true) ? 1 : 0)
        << "|ownerless=" << (m_flags.Get("allow_ownerless_autonomy", false) ? 1 : 0)
        << "|voice_emitted=" << VoiceLinesEmitted()
        << "|llm_paused=" << (IsPaidLlmPaused() ? 1 : 0)
        << "|condensed=" << m_diary.TotalCondensed()
        << "|pruned=" << m_diary.TotalPruned()
        << "|tools_ok=" << m_tools.AcceptedCount()
        << "|tools_rej=" << m_tools.RejectedCount()
        << '\n';

    // DRIVES|..., PROVENANCE|..., RECEIPT|..., EWMA|..., BUDGET|..., ROLLUP|...
    for (const std::string& line : diagLines)
        oss << line << '\n';

    // DIARY|... (capped to 8 latest for packet size safety)
    const auto diaryEntries = m_diary.GetEntries(botGuid, 0ULL, "", 8U);
    for (const DiaryEntry& entry : diaryEntries)
    {
        oss << "DIARY|id=" << entry.id
            << "|ts=" << entry.timestampMs
            << "|zone=" << SanitizeFreeText(entry.zoneName, 32U)
            << "|mood=" << SanitizeDiagToken(entry.mood, 16U)
            << "|type=" << SanitizeDiagToken(entry.entryType, 24U)
            << "|imp=" << static_cast<uint32_t>(entry.importance)
            << "|tags=" << SanitizeFreeText(entry.tags, 40U)
            << "|title=" << SanitizeFreeText(entry.title, CompanionDiary::kMaxTitleChars)
            << "|body=" << SanitizeFreeText(entry.body, 140U)
            << '\n';
    }

    // WORLD|...
    oss << "WORLD|bg_active=" << activeBg
        << "|bg_cap=" << bgCap
        << "|raid_size=" << opt.maxRaidSize
        << "|party_t=" << partyQuota.tanks
        << "|party_h=" << partyQuota.healers
        << "|party_d=" << partyQuota.dps
        << "|raid_t=" << raidQuota.tanks
        << "|raid_h=" << raidQuota.healers
        << "|raid_d=" << raidQuota.dps
        << "|dungeon_occupants=" << dungeonOccupants
        << "|orphans_evacuated=" << orphansEvacuated
        << '\n';

    // GATES|...
    for (const auto& g : gates)
    {
        oss << "GATES|name=" << SanitizeDiagToken(g.name, 48U)
            << "|status=" << SanitizeDiagToken(g.status, 16U)
            << "|ts=" << g.updatedAtMs
            << "|note=" << SanitizeFreeText(g.note, 120U)
            << '\n';
    }

    // LOG|...
    for (const auto& entry : logs)
    {
        oss << "LOG|seq=" << entry.seq
            << "|ts=" << entry.timestampMs
            << "|cat=" << SanitizeDiagToken(entry.category, 16U)
            << "|msg=" << SanitizeFreeText(entry.message, AiMmoEventLog::kMaxMessageLen)
            << '\n';
    }

    return oss.str();
}

void AiMmoBridgeRuntime::ResetAll()
{
    AiMmoRuntimeOptions defaults;
    defaults.Clamp();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_bootNonce = 0ULL;
        m_generation = 1ULL;
        m_profiles.clear();
        m_drives.clear();
        m_levels.clear();
        m_options = defaults;
        m_modeConfig = RuntimeModeConfig{};
        m_permitRing.Clear();
        m_indeterminateGuard.Clear();
        m_receiptRing.Clear();
        m_memoryFilter.Clear();
        m_chatGuard.Clear();
        m_marketBias.Clear();
        m_budget.ResetBreaker();
        m_budget.SetPaused(false);
        m_rollup.Clear();
        m_goalHierarchies.clear();
        m_fastModel.clear();
        m_reasoningModel.clear();
        m_voiceHookCallback = nullptr;
    }
    m_voiceLinesEmitted.store(0ULL, std::memory_order_relaxed);
    m_fastPathHits.store(0ULL, std::memory_order_relaxed);
    m_diary.Clear();
    m_quotas.Clear();
    m_tools.Clear();
    m_insights.Clear();
    m_replanGate.Clear();
    m_flags.ResetDefaults();
    m_world.Clear();
    m_world.SetMaxActiveBgBots(defaults.maxActiveBgBots);
    m_world.ConfigureOrphanReaper(defaults.orphanAliveTimeoutMs,
                                  defaults.orphanDeadTimeoutMs,
                                  defaults.orphanReaperBatchSize);
    m_gates.Reset();
    m_logs.Clear();
}

} // namespace AiMmo
} // namespace AzerothFriend
