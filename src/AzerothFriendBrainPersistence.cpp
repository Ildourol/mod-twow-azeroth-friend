/*
 * Copyright (C) 2026 mod-twow-azeroth-friend contributors
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 */

#include "AzerothFriendBrainPersistence.h"

#include "AzerothFriendAiMmoBridge.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendLivingBrain.h"
#include "Database/DatabaseEnv.h"
#include "Log.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <locale>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace AzerothFriend
{
namespace BrainPersistence
{

namespace
{

constexpr std::size_t kMaxBatchSqlBytes = 16384;
constexpr std::size_t kMaxReceiptsLoaded = 6;

uint32_t LowGuid(uint64_t guid) noexcept
{
    return static_cast<uint32_t>(guid & 0xFFFFFFFFULL);
}

uint64_t NowEpochMs() noexcept
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

uint32_t CurrentUtcDayKey() noexcept
{
    const std::time_t nowSec = std::time(nullptr);
    std::tm utcTm{};
#if defined(_WIN32)
    gmtime_s(&utcTm, &nowSec);
#else
    gmtime_r(&nowSec, &utcTm);
#endif
    return static_cast<uint32_t>(
        (utcTm.tm_year + 1900) * 10000 +
        (utcTm.tm_mon + 1) * 100 +
        utcTm.tm_mday);
}

std::string FormatDayKeySql(uint32_t utcDayKey)
{
    const uint32_t year = utcDayKey / 10000U;
    const uint32_t month = (utcDayKey / 100U) % 100U;
    const uint32_t day = utcDayKey % 100U;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u", year, month, day);
    return std::string(buf);
}

std::string FormatHourBucketUtcSql(uint64_t hourIndex)
{
    const std::time_t sec = static_cast<std::time_t>(hourIndex * 3600ULL);
    std::tm utcTm{};
#if defined(_WIN32)
    gmtime_s(&utcTm, &sec);
#else
    gmtime_r(&sec, &utcTm);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:00:00",
                  utcTm.tm_year + 1900, utcTm.tm_mon + 1, utcTm.tm_mday, utcTm.tm_hour);
    return std::string(buf);
}

std::string FormatNullableUnixTs(uint64_t ms)
{
    if (ms == 0ULL)
        return "NULL";
    return "FROM_UNIXTIME(" + std::to_string(ms / 1000ULL) + ")";
}

std::string FormatUnixTsOrNow(uint64_t ms)
{
    if (ms == 0ULL)
        return "CURRENT_TIMESTAMP";
    return "FROM_UNIXTIME(" + std::to_string(ms / 1000ULL) + ")";
}

std::string EscapeSql(std::string s)
{
    CharacterDatabase.escape_string(s);
    return s;
}

std::string FormatFloat(double v, int precision = 6)
{
    if (!std::isfinite(v))
        v = 0.0;
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::fixed << std::setprecision(precision) << v;
    return oss.str();
}

std::string SerializeNeedsJson(const LivingBrain::SimulatedNeeds& n)
{
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::fixed << std::setprecision(4)
        << '{'
        << "\"safety\":" << n.safety
        << ",\"rest\":" << n.rest
        << ",\"recovery\":" << n.recovery
        << ",\"equipment_maintenance\":" << n.equipmentMaintenance
        << ",\"resource_acquisition\":" << n.resourceAcquisition
        << ",\"progression\":" << n.progression
        << ",\"exploration\":" << n.exploration
        << ",\"social_interaction\":" << n.socialInteraction
        << ",\"achievement\":" << n.achievement
        << ",\"companionship\":" << n.companionship
        << ",\"novelty\":" << n.novelty
        << '}';
    return oss.str();
}

std::string SerializeDrivesJson(const AiMmo::DriveVector& d)
{
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::fixed << std::setprecision(4)
        << '{'
        << "\"progression\":" << d.progression
        << ",\"wealth\":" << d.wealth
        << ",\"pvp\":" << d.pvp
        << ",\"pve_group\":" << d.pveGroup
        << ",\"social_guild\":" << d.socialGuild
        << ",\"chill_explore\":" << d.chillExplore
        << '}';
    return oss.str();
}

bool ExtractJsonFloat(std::string_view json, std::string_view key, float& out) noexcept
{
    const std::string needle = std::string("\"") + std::string(key) + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string_view::npos)
        return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string_view::npos)
        return false;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
        ++pos;
    if (pos >= json.size())
        return false;

    std::size_t end = pos;
    while (end < json.size())
    {
        const char c = json[end];
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
            ++end;
        else
            break;
    }
    if (end == pos)
        return false;

    char buf[64];
    const std::size_t len = (std::min)(end - pos, sizeof(buf) - 1);
    for (std::size_t i = 0; i < len; ++i)
        buf[i] = json[pos + i];
    buf[len] = '\0';

    char* parsedEnd = nullptr;
    const double val = std::strtod(buf, &parsedEnd);
    if (parsedEnd == buf || !std::isfinite(val))
        return false;
    out = static_cast<float>(val);
    return true;
}

LivingBrain::SimulatedNeeds ParseNeedsJson(std::string_view json)
{
    LivingBrain::SimulatedNeeds n{};
    ExtractJsonFloat(json, "safety", n.safety);
    ExtractJsonFloat(json, "rest", n.rest);
    ExtractJsonFloat(json, "recovery", n.recovery);
    ExtractJsonFloat(json, "equipment_maintenance", n.equipmentMaintenance);
    ExtractJsonFloat(json, "equipmentMaintenance", n.equipmentMaintenance);
    ExtractJsonFloat(json, "resource_acquisition", n.resourceAcquisition);
    ExtractJsonFloat(json, "resourceAcquisition", n.resourceAcquisition);
    ExtractJsonFloat(json, "progression", n.progression);
    ExtractJsonFloat(json, "exploration", n.exploration);
    ExtractJsonFloat(json, "social_interaction", n.socialInteraction);
    ExtractJsonFloat(json, "socialInteraction", n.socialInteraction);
    ExtractJsonFloat(json, "achievement", n.achievement);
    ExtractJsonFloat(json, "companionship", n.companionship);
    ExtractJsonFloat(json, "novelty", n.novelty);
    LivingBrain::ClampNeeds(n);
    return n;
}

AiMmo::DriveVector ParseDrivesJson(std::string_view json)
{
    AiMmo::DriveVector d{};
    ExtractJsonFloat(json, "progression", d.progression);
    ExtractJsonFloat(json, "wealth", d.wealth);
    ExtractJsonFloat(json, "pvp", d.pvp);
    ExtractJsonFloat(json, "pve_group", d.pveGroup);
    ExtractJsonFloat(json, "pveGroup", d.pveGroup);
    ExtractJsonFloat(json, "social_guild", d.socialGuild);
    ExtractJsonFloat(json, "socialGuild", d.socialGuild);
    ExtractJsonFloat(json, "chill_explore", d.chillExplore);
    ExtractJsonFloat(json, "chillExplore", d.chillExplore);
    AiMmo::NormalizeDrives(d);
    return d;
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept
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

AiMmo::LifeArc ParseLifeArc(std::string_view raw) noexcept
{
    if (EqualsIgnoreCaseAscii(raw, "leveling") || EqualsIgnoreCaseAscii(raw, "leveler"))
        return AiMmo::LifeArc::Leveling;
    if (EqualsIgnoreCaseAscii(raw, "pvp_twink"))
        return AiMmo::LifeArc::PvpTwink;
    if (EqualsIgnoreCaseAscii(raw, "dungeon_runner"))
        return AiMmo::LifeArc::DungeonRunner;
    if (EqualsIgnoreCaseAscii(raw, "merchant"))
        return AiMmo::LifeArc::Merchant;
    if (EqualsIgnoreCaseAscii(raw, "socialite"))
        return AiMmo::LifeArc::Socialite;
    if (EqualsIgnoreCaseAscii(raw, "explorer"))
        return AiMmo::LifeArc::Explorer;
    if (EqualsIgnoreCaseAscii(raw, "endgame_raider"))
        return AiMmo::LifeArc::EndgameRaider;
    if (EqualsIgnoreCaseAscii(raw, "idle"))
        return AiMmo::LifeArc::Idle;
    return AiMmo::LifeArc::Leveling;
}

bool CanUseSql()
{
    return sAzerothFriendConfig && sAzerothFriendConfig->sqlCompatibilityMode;
}

void ExecuteBatchedInserts(std::string const& header, std::vector<std::string> const& rows)
{
    if (rows.empty())
        return;

    std::size_t i = 0;
    while (i < rows.size())
    {
        std::string sql = header;
        std::size_t count = 0;
        while (i < rows.size())
        {
            const std::string& row = rows[i];
            if (count > 0 && sql.size() + 1 + row.size() > kMaxBatchSqlBytes)
                break;
            if (count > 0)
                sql.push_back(',');
            sql += row;
            ++i;
            ++count;
        }
        CharacterDatabase.Execute(sql.c_str());
    }
}

bool CheckTableExists(char const* tableName)
{
    static std::mutex s_cacheMutex;
    static std::unordered_set<std::string> s_knownPresent;
    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        if (s_knownPresent.find(tableName) != s_knownPresent.end())
            return true;
    }

    std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
        "SELECT 1 FROM information_schema.tables "
        "WHERE table_schema = DATABASE() AND table_name = '%s' LIMIT 1",
        tableName));
    if (res)
    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        s_knownPresent.emplace(tableName);
        return true;
    }
    return false;
}

} // namespace

void LoadGlobalState()
{
    if (!CanUseSql())
        return;

    try
    {
        auto& rt = AiMmo::AiMmoBridgeRuntime::Instance();

        if (CheckTableExists("azeroth_friend_budget_daily"))
        {
            const uint32_t todayKey = CurrentUtcDayKey();
            const std::string todaySql = FormatDayKeySql(todayKey);
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT CAST(DATE_FORMAT(budget_day, '%%Y%%m%%d') AS UNSIGNED), spent_usd "
                "FROM azeroth_friend_budget_daily "
                "ORDER BY (budget_day = '%s') DESC, budget_day DESC LIMIT 1",
                todaySql.c_str()));
            if (res)
            {
                if (Field* f = res->Fetch())
                    rt.Budget().ImportState(f[0].GetUInt32(), f[1].GetString() ? std::strtod(f[1].GetString(), nullptr) : 0.0);
            }
        }
        else
        {
            sLog.outError("[AzerothFriend] Table azeroth_friend_budget_daily missing; skipping global budget load.");
        }

        if (CheckTableExists("azeroth_friend_market_ewma"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT item_entry, ewma_signal FROM azeroth_friend_market_ewma"));
            if (res)
            {
                do
                {
                    if (Field* f = res->Fetch())
                        rt.ImportMarketBias(f[0].GetUInt32(), f[1].GetString() ? std::strtod(f[1].GetString(), nullptr) : 0.0);
                } while (res->NextRow());
            }
        }
        else
        {
            sLog.outError("[AzerothFriend] Table azeroth_friend_market_ewma missing; skipping market EWMA load.");
        }

        if (CheckTableExists("azeroth_friend_activity_hourly"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT TIMESTAMPDIFF(SECOND, '1970-01-01 00:00:00', hour_bucket) DIV 3600, "
                "decisions_ok, completions, failures, fallbacks "
                "FROM azeroth_friend_activity_hourly "
                "WHERE hour_bucket >= DATE_SUB(UTC_TIMESTAMP(), INTERVAL 48 HOUR) "
                "ORDER BY hour_bucket ASC"));
            if (res)
            {
                do
                {
                    if (Field* f = res->Fetch())
                    {
                        AiMmo::HourlyBucket bucket{};
                        bucket.hourIndex = f[0].GetUInt64();
                        bucket.decisions = f[1].GetUInt32();
                        bucket.completions = f[2].GetUInt32();
                        bucket.failures = f[3].GetUInt32();
                        bucket.fallbacks = f[4].GetUInt32();
                        rt.ImportRollupBucket(bucket);
                    }
                } while (res->NextRow());
            }
        }
        else
        {
            sLog.outError("[AzerothFriend] Table azeroth_friend_activity_hourly missing; skipping hourly rollup load.");
        }
    }
    catch (std::exception const& ex)
    {
        sLog.outError("[AzerothFriend] BrainPersistence::LoadGlobalState exception: %s", ex.what());
    }
    catch (...)
    {
        sLog.outError("[AzerothFriend] BrainPersistence::LoadGlobalState unknown exception.");
    }
}

void SaveGlobalState()
{
    if (!CanUseSql())
        return;

    try
    {
        auto& rt = AiMmo::AiMmoBridgeRuntime::Instance();
        const uint64_t nowMs = NowEpochMs();

        const bool hasBudget = CheckTableExists("azeroth_friend_budget_daily");
        const bool hasMarket = CheckTableExists("azeroth_friend_market_ewma");
        const bool hasHourly = CheckTableExists("azeroth_friend_activity_hourly");
        if (!hasBudget && !hasMarket && !hasHourly)
            return;

        if (!CharacterDatabase.BeginTransaction())
        {
            sLog.outError("[AzerothFriend] BrainPersistence::SaveGlobalState: BeginTransaction failed.");
            return;
        }
        bool committed = false;

        if (hasBudget)
        {
            const AiMmo::BudgetSnapshot snap = rt.Budget().Snapshot(nowMs);
            const uint32_t dayKey = snap.utcDayKey != 0U ? snap.utcDayKey : CurrentUtcDayKey();
            const std::string daySql = FormatDayKeySql(dayKey);
            std::string sql =
                "INSERT INTO azeroth_friend_budget_daily (budget_day, budget_usd, spent_usd) VALUES ('" +
                daySql + "'," + FormatFloat(snap.dailyLimitUsd, 4) + "," + FormatFloat(snap.spentUsd, 4) +
                ") ON DUPLICATE KEY UPDATE budget_usd=VALUES(budget_usd), spent_usd=VALUES(spent_usd)";
            CharacterDatabase.Execute(sql.c_str());
        }

        if (hasMarket)
        {
            const auto items = rt.SnapshotMarketBiases();
            std::vector<std::string> rows;
            rows.reserve(items.size());
            for (const auto& kv : items)
            {
                const double safeBias = std::isfinite(kv.second) ? std::clamp(kv.second, -100.0, 100.0) : 0.0;
                const int16_t biasPct = static_cast<int16_t>(std::lround(safeBias));
                rows.push_back("(" + std::to_string(kv.first) + "," + FormatFloat(kv.second, 6) + "," +
                               std::to_string(biasPct) + ")");
            }
            if (!rows.empty())
            {
                const std::string header =
                    "INSERT INTO azeroth_friend_market_ewma (item_entry, ewma_signal, pricing_bias_pct) VALUES ";
                const std::string suffix =
                    " ON DUPLICATE KEY UPDATE ewma_signal=VALUES(ewma_signal), pricing_bias_pct=VALUES(pricing_bias_pct)";
                std::size_t i = 0;
                while (i < rows.size())
                {
                    std::string sql = header;
                    std::size_t count = 0;
                    while (i < rows.size())
                    {
                        if (count > 0 && sql.size() + 1 + rows[i].size() + suffix.size() > kMaxBatchSqlBytes)
                            break;
                        if (count > 0)
                            sql.push_back(',');
                        sql += rows[i];
                        ++i;
                        ++count;
                    }
                    sql += suffix;
                    CharacterDatabase.Execute(sql.c_str());
                }
            }
        }

        if (hasHourly)
        {
            const auto buckets = rt.SnapshotRollupBuckets(nowMs);
            std::vector<std::string> rows;
            for (const auto& b : buckets)
            {
                if (b.hourIndex == 0ULL)
                    continue;
                rows.push_back("('" + FormatHourBucketUtcSql(b.hourIndex) + "'," +
                               std::to_string(b.decisions) + "," +
                               std::to_string(b.fallbacks) + "," +
                               std::to_string(b.completions) + "," +
                               std::to_string(b.failures) + ")");
            }
            if (!rows.empty())
            {
                const std::string header =
                    "INSERT INTO azeroth_friend_activity_hourly "
                    "(hour_bucket, decisions_ok, fallbacks, completions, failures) VALUES ";
                const std::string suffix =
                    " ON DUPLICATE KEY UPDATE decisions_ok=VALUES(decisions_ok), fallbacks=VALUES(fallbacks), "
                    "completions=VALUES(completions), failures=VALUES(failures)";
                std::size_t i = 0;
                while (i < rows.size())
                {
                    std::string sql = header;
                    std::size_t count = 0;
                    while (i < rows.size())
                    {
                        if (count > 0 && sql.size() + 1 + rows[i].size() + suffix.size() > kMaxBatchSqlBytes)
                            break;
                        if (count > 0)
                            sql.push_back(',');
                        sql += rows[i];
                        ++i;
                        ++count;
                    }
                    sql += suffix;
                    CharacterDatabase.Execute(sql.c_str());
                }
            }
        }

        committed = CharacterDatabase.CommitTransaction();
        if (!committed)
            sLog.outError("[AzerothFriend] BrainPersistence::SaveGlobalState: CommitTransaction failed.");
    }
    catch (std::exception const& ex)
    {
        CharacterDatabase.RollbackTransaction();
        sLog.outError("[AzerothFriend] BrainPersistence::SaveGlobalState exception: %s", ex.what());
    }
    catch (...)
    {
        CharacterDatabase.RollbackTransaction();
        sLog.outError("[AzerothFriend] BrainPersistence::SaveGlobalState unknown exception.");
    }
}

void LoadBotState(uint64_t botGuid)
{
    if (!CanUseSql())
        return;

    const uint32_t lowGuid = LowGuid(botGuid);
    if (lowGuid == 0U)
        return;

    try
    {
        auto& brain = LivingBrain::LivingBrainRuntime::Instance();
        auto& aimmo = AiMmo::AiMmoBridgeRuntime::Instance();

        // 1. azeroth_friend_personality
        if (CheckTableExists("azeroth_friend_personality"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT owner_guid, autonomy_level, mood, confidence, "
                "courage, curiosity, sociability, loyalty, patience, ambition, caution, "
                "generosity, competitiveness, humour, independence, discipline, exploration_pref, risk_tolerance, "
                "needs_json, IFNULL(UNIX_TIMESTAMP(updated_at), 0) "
                "FROM azeroth_friend_personality WHERE bot_guid=%u LIMIT 1",
                lowGuid));
            if (res)
            {
                if (Field* f = res->Fetch())
                {
                    LivingBrain::CompanionBrainProfile prof{};
                    prof.botGuid = botGuid;
                    prof.ownerGuid = f[0].GetUInt32();
                    const uint8_t levelRaw = f[1].GetUInt8();
                    prof.autonomy = static_cast<LivingBrain::AutonomyLevel>(
                        std::min<uint8_t>(levelRaw, static_cast<uint8_t>(LivingBrain::AutonomyLevel::LivingPlayer)));
                    prof.mood = f[2].GetCppString();
                    prof.confidence = f[3].GetFloat();
                    prof.personality.courage = f[4].GetFloat();
                    prof.personality.curiosity = f[5].GetFloat();
                    prof.personality.sociability = f[6].GetFloat();
                    prof.personality.loyalty = f[7].GetFloat();
                    prof.personality.patience = f[8].GetFloat();
                    prof.personality.ambition = f[9].GetFloat();
                    prof.personality.caution = f[10].GetFloat();
                    prof.personality.generosity = f[11].GetFloat();
                    prof.personality.competitiveness = f[12].GetFloat();
                    prof.personality.humour = f[13].GetFloat();
                    prof.personality.independence = f[14].GetFloat();
                    prof.personality.discipline = f[15].GetFloat();
                    prof.personality.explorationPref = f[16].GetFloat();
                    prof.personality.riskTolerance = f[17].GetFloat();
                    prof.needs = ParseNeedsJson(f[18].GetCppString());
                    prof.updatedMs = static_cast<uint64_t>(f[19].GetUInt64()) * 1000ULL;
                    brain.ImportProfile(prof);
                }
            }
        }

        // 2. azeroth_friend_relationships
        if (CheckTableExists("azeroth_friend_relationships"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT peer_guid, peer_kind, familiarity, trust, loyalty, friendship, respect, "
                "shared_experiences, cooperation_count, IFNULL(UNIX_TIMESTAMP(last_interaction_at), 0) "
                "FROM azeroth_friend_relationships WHERE bot_guid=%u",
                lowGuid));
            if (res)
            {
                do
                {
                    if (Field* f = res->Fetch())
                    {
                        LivingBrain::RelationshipState rel{};
                        rel.botGuid = botGuid;
                        rel.peerGuid = f[0].GetUInt32();
                        rel.peerKind = f[1].GetCppString();
                        rel.familiarity = f[2].GetFloat();
                        rel.trust = f[3].GetFloat();
                        rel.loyalty = f[4].GetFloat();
                        rel.friendship = f[5].GetFloat();
                        rel.respect = f[6].GetFloat();
                        rel.sharedExperiences = f[7].GetUInt32();
                        rel.cooperationCount = f[8].GetUInt32();
                        rel.lastInteractionMs = static_cast<uint64_t>(f[9].GetUInt64()) * 1000ULL;
                        brain.ImportRelationship(rel);
                    }
                } while (res->NextRow());
            }
        }

        // 3. azeroth_friend_brain_memories
        if (CheckTableExists("azeroth_friend_brain_memories"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT id, peer_guid, category, provenance, confidence, importance, summary, tags, "
                "IFNULL(UNIX_TIMESTAMP(expires_at), 0), IFNULL(UNIX_TIMESTAMP(created_at), 0) "
                "FROM azeroth_friend_brain_memories WHERE bot_guid=%u ORDER BY id ASC",
                lowGuid));
            if (res)
            {
                do
                {
                    if (Field* f = res->Fetch())
                    {
                        LivingBrain::BrainMemoryEntry mem{};
                        mem.id = f[0].GetUInt64();
                        mem.botGuid = botGuid;
                        mem.peerGuid = f[1].GetUInt32();
                        LivingBrain::TryParseMemoryCategory(f[2].GetCppString(), mem.category);
                        LivingBrain::TryParseMemoryProvenance(f[3].GetCppString(), mem.provenance);
                        mem.confidence = f[4].GetFloat();
                        mem.importance = f[5].GetUInt8();
                        mem.summary = f[6].GetCppString();
                        mem.tags = f[7].GetCppString();
                        mem.expiresMs = static_cast<uint64_t>(f[8].GetUInt64()) * 1000ULL;
                        mem.createdMs = static_cast<uint64_t>(f[9].GetUInt64()) * 1000ULL;
                        brain.ImportMemory(mem);
                    }
                } while (res->NextRow());
            }
        }

        // 4. azeroth_friend_tactical_learning
        if (CheckTableExists("azeroth_friend_tactical_learning"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT context_key, success_count, failure_count, confidence, "
                "preferred_strategy, last_outcome, last_failure_reason, IFNULL(UNIX_TIMESTAMP(updated_at), 0) "
                "FROM azeroth_friend_tactical_learning WHERE bot_guid=%u",
                lowGuid));
            if (res)
            {
                do
                {
                    if (Field* f = res->Fetch())
                    {
                        LivingBrain::TacticalExperience tx{};
                        tx.contextKey = f[0].GetCppString();
                        tx.successCount = f[1].GetUInt32();
                        tx.failureCount = f[2].GetUInt32();
                        tx.confidence = f[3].GetFloat();
                        tx.preferredStrategy = f[4].GetCppString();
                        tx.lastOutcome = f[5].GetCppString();
                        tx.lastFailureReason = f[6].GetCppString();
                        tx.updatedMs = static_cast<uint64_t>(f[7].GetUInt64()) * 1000ULL;
                        brain.ImportTacticalExperience(botGuid, tx);
                    }
                } while (res->NextRow());
            }
        }

        // 5. azeroth_friend_ambitions
        if (CheckTableExists("azeroth_friend_ambitions"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT id, horizon, goal_type, target_ref, title, status, priority, progress_pct, "
                "failure_count, IFNULL(UNIX_TIMESTAMP(cooldown_until), 0), resume_note, IFNULL(UNIX_TIMESTAMP(updated_at), 0) "
                "FROM azeroth_friend_ambitions WHERE bot_guid=%u ORDER BY id ASC",
                lowGuid));
            if (res)
            {
                do
                {
                    if (Field* f = res->Fetch())
                    {
                        LivingBrain::CompanionAmbition amb{};
                        amb.id = f[0].GetUInt64();
                        amb.botGuid = botGuid;
                        LivingBrain::TryParseAmbitionHorizon(f[1].GetCppString(), amb.horizon);
                        amb.goalType = f[2].GetCppString();
                        amb.targetRef = f[3].GetCppString();
                        amb.title = f[4].GetCppString();
                        LivingBrain::TryParseAmbitionStatus(f[5].GetCppString(), amb.status);
                        amb.priority = f[6].GetUInt8();
                        amb.progressPct = f[7].GetUInt8();
                        amb.failureCount = f[8].GetUInt32();
                        amb.cooldownUntilMs = static_cast<uint64_t>(f[9].GetUInt64()) * 1000ULL;
                        amb.resumeNote = f[10].GetCppString();
                        amb.updatedMs = static_cast<uint64_t>(f[11].GetUInt64()) * 1000ULL;
                        brain.ImportAmbition(amb);
                    }
                } while (res->NextRow());
            }
        }

        // 6. azeroth_friend_drives
        if (CheckTableExists("azeroth_friend_drives"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT life_arc, drives_json, twink_tag FROM azeroth_friend_drives WHERE bot_guid=%u LIMIT 1",
                lowGuid));
            if (res)
            {
                if (Field* f = res->Fetch())
                {
                    const AiMmo::LifeArc arc = ParseLifeArc(f[0].GetCppString());
                    const AiMmo::DriveVector drives = ParseDrivesJson(f[1].GetCppString());
                    uint32_t twinkBracket = 0U;
                    const std::string twinkTag = f[2].GetCppString();
                    if (!twinkTag.empty())
                    {
                        char* end = nullptr;
                        const unsigned long parsed = std::strtoul(twinkTag.c_str(), &end, 10);
                        if (end != twinkTag.c_str() && parsed <= 60UL)
                            twinkBracket = static_cast<uint32_t>(parsed);
                    }
                    aimmo.ImportDrives(botGuid, arc, drives, twinkBracket);
                }
            }
        }

        // 7. azeroth_friend_receipts (latest 6 ascending)
        if (CheckTableExists("azeroth_friend_receipts"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT activity_id, boot_nonce, generation, adapter, status, note, created_ts FROM ("
                "SELECT id, activity_id, boot_nonce, generation, adapter, status, note, "
                "IFNULL(UNIX_TIMESTAMP(created_at), 0) AS created_ts "
                "FROM azeroth_friend_receipts WHERE bot_guid=%u ORDER BY id DESC LIMIT %u"
                ") t ORDER BY id ASC",
                lowGuid, static_cast<uint32_t>(kMaxReceiptsLoaded)));
            if (res)
            {
                do
                {
                    if (Field* f = res->Fetch())
                    {
                        AiMmo::EpisodicReceipt rec{};
                        rec.activityId = f[0].GetUInt64();
                        rec.bootNonce = f[1].GetUInt64();
                        rec.generation = f[2].GetUInt32();
                        rec.adapter = f[3].GetCppString();
                        const std::string status = f[4].GetCppString();
                        rec.indeterminate = (status == "indeterminate");
                        rec.ok = (status == "completed" || status == "ok");
                        rec.note = f[5].GetCppString();
                        rec.timestampMs = static_cast<uint64_t>(f[6].GetUInt64()) * 1000ULL;
                        aimmo.RecordReceipt(botGuid, std::move(rec));
                    }
                } while (res->NextRow());
            }
        }

        // 8. azeroth_friend_diary (latest entries ascending)
        if (CheckTableExists("azeroth_friend_diary"))
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.PQuery(
                "SELECT id, peer_guid, zone_name, mood, entry_type, importance, tags, title, body, created_ts FROM ("
                "SELECT id, peer_guid, zone_name, mood, entry_type, importance, tags, title, body, "
                "IFNULL(UNIX_TIMESTAMP(created_at), 0) AS created_ts "
                "FROM azeroth_friend_diary WHERE bot_guid=%u ORDER BY id DESC LIMIT %u"
                ") t ORDER BY id ASC",
                lowGuid, static_cast<uint32_t>(AiMmo::CompanionDiary::kMaxEntriesPerBot)));
            if (res)
            {
                do
                {
                    if (Field* f = res->Fetch())
                    {
                        AiMmo::DiaryEntry entry{};
                        entry.id = f[0].GetUInt64();
                        entry.botGuid = botGuid;
                        entry.peerGuid = f[1].GetUInt32();
                        entry.zoneName = f[2].GetCppString();
                        entry.mood = f[3].GetCppString();
                        entry.entryType = f[4].GetCppString();
                        entry.importance = f[5].GetUInt8();
                        entry.tags = f[6].GetCppString();
                        entry.title = f[7].GetCppString();
                        entry.body = f[8].GetCppString();
                        entry.timestampMs = static_cast<uint64_t>(f[9].GetUInt64()) * 1000ULL;
                        aimmo.Diary().ImportEntry(entry);
                    }
                } while (res->NextRow());
            }
        }
    }
    catch (std::exception const& ex)
    {
        sLog.outError("[AzerothFriend] BrainPersistence::LoadBotState(%u) exception: %s", lowGuid, ex.what());
    }
    catch (...)
    {
        sLog.outError("[AzerothFriend] BrainPersistence::LoadBotState(%u) unknown exception.", lowGuid);
    }
}

void SaveBotState(uint64_t botGuid)
{
    if (!CanUseSql())
        return;

    const uint32_t lowGuid = LowGuid(botGuid);
    if (lowGuid == 0U)
        return;

    try
    {
        auto& brain = LivingBrain::LivingBrainRuntime::Instance();
        auto& aimmo = AiMmo::AiMmoBridgeRuntime::Instance();

        const bool hasPersonality = CheckTableExists("azeroth_friend_personality");
        const bool hasRelationships = CheckTableExists("azeroth_friend_relationships");
        const bool hasMemories = CheckTableExists("azeroth_friend_brain_memories");
        const bool hasTactics = CheckTableExists("azeroth_friend_tactical_learning");
        const bool hasAmbitions = CheckTableExists("azeroth_friend_ambitions");
        const bool hasDrives = CheckTableExists("azeroth_friend_drives");
        const bool hasReceipts = CheckTableExists("azeroth_friend_receipts");
        const bool hasDiary = CheckTableExists("azeroth_friend_diary");

        if (!hasPersonality && !hasRelationships && !hasMemories && !hasTactics &&
            !hasAmbitions && !hasDrives && !hasReceipts && !hasDiary)
            return;

        if (!CharacterDatabase.BeginTransaction())
        {
            sLog.outError("[AzerothFriend] BrainPersistence::SaveBotState(%u): BeginTransaction failed.", lowGuid);
            return;
        }
        bool committed = false;

        // 1. azeroth_friend_personality
        if (hasPersonality)
        {
            const LivingBrain::CompanionBrainProfile prof = brain.GetProfile(botGuid);
            const auto& p = prof.personality;
            std::ostringstream oss;
            oss.imbue(std::locale::classic());
            oss << "INSERT INTO azeroth_friend_personality ("
                << "bot_guid, owner_guid, autonomy_level, mood, confidence, "
                << "courage, curiosity, sociability, loyalty, patience, ambition, caution, "
                << "generosity, competitiveness, humour, independence, discipline, exploration_pref, risk_tolerance, "
                << "needs_json) VALUES ("
                << lowGuid << ','
                << LowGuid(prof.ownerGuid) << ','
                << static_cast<uint32_t>(prof.autonomy) << ','
                << '\'' << EscapeSql(prof.mood) << "',"
                << FormatFloat(prof.confidence, 4) << ','
                << FormatFloat(p.courage, 4) << ','
                << FormatFloat(p.curiosity, 4) << ','
                << FormatFloat(p.sociability, 4) << ','
                << FormatFloat(p.loyalty, 4) << ','
                << FormatFloat(p.patience, 4) << ','
                << FormatFloat(p.ambition, 4) << ','
                << FormatFloat(p.caution, 4) << ','
                << FormatFloat(p.generosity, 4) << ','
                << FormatFloat(p.competitiveness, 4) << ','
                << FormatFloat(p.humour, 4) << ','
                << FormatFloat(p.independence, 4) << ','
                << FormatFloat(p.discipline, 4) << ','
                << FormatFloat(p.explorationPref, 4) << ','
                << FormatFloat(p.riskTolerance, 4) << ','
                << '\'' << EscapeSql(SerializeNeedsJson(prof.needs)) << "'"
                << ") ON DUPLICATE KEY UPDATE "
                << "owner_guid=VALUES(owner_guid), autonomy_level=VALUES(autonomy_level), mood=VALUES(mood), "
                << "confidence=VALUES(confidence), courage=VALUES(courage), curiosity=VALUES(curiosity), "
                << "sociability=VALUES(sociability), loyalty=VALUES(loyalty), patience=VALUES(patience), "
                << "ambition=VALUES(ambition), caution=VALUES(caution), generosity=VALUES(generosity), "
                << "competitiveness=VALUES(competitiveness), humour=VALUES(humour), independence=VALUES(independence), "
                << "discipline=VALUES(discipline), exploration_pref=VALUES(exploration_pref), "
                << "risk_tolerance=VALUES(risk_tolerance), needs_json=VALUES(needs_json)";
            CharacterDatabase.Execute(oss.str().c_str());
        }

        // 2. azeroth_friend_relationships
        if (hasRelationships)
        {
            const auto rels = brain.GetRelationships(botGuid, LivingBrain::LivingBrainRuntime::kMaxRelationshipsPerBot);
            std::vector<std::string> rows;
            rows.reserve(rels.size());
            for (const auto& r : rels)
            {
                std::ostringstream row;
                row.imbue(std::locale::classic());
                row << '('
                    << lowGuid << ','
                    << LowGuid(r.peerGuid) << ','
                    << '\'' << EscapeSql(r.peerKind) << "',"
                    << FormatFloat(r.familiarity, 4) << ','
                    << FormatFloat(r.trust, 4) << ','
                    << FormatFloat(r.loyalty, 4) << ','
                    << FormatFloat(r.friendship, 4) << ','
                    << FormatFloat(r.respect, 4) << ','
                    << r.sharedExperiences << ','
                    << r.cooperationCount << ','
                    << FormatNullableUnixTs(r.lastInteractionMs)
                    << ')';
                rows.push_back(row.str());
            }
            if (!rows.empty())
            {
                const std::string header =
                    "INSERT INTO azeroth_friend_relationships "
                    "(bot_guid, peer_guid, peer_kind, familiarity, trust, loyalty, friendship, respect, "
                    "shared_experiences, cooperation_count, last_interaction_at) VALUES ";
                const std::string suffix =
                    " ON DUPLICATE KEY UPDATE peer_kind=VALUES(peer_kind), familiarity=VALUES(familiarity), "
                    "trust=VALUES(trust), loyalty=VALUES(loyalty), friendship=VALUES(friendship), "
                    "respect=VALUES(respect), shared_experiences=VALUES(shared_experiences), "
                    "cooperation_count=VALUES(cooperation_count), last_interaction_at=VALUES(last_interaction_at)";
                std::size_t i = 0;
                while (i < rows.size())
                {
                    std::string sql = header;
                    std::size_t count = 0;
                    while (i < rows.size())
                    {
                        if (count > 0 && sql.size() + 1 + rows[i].size() + suffix.size() > kMaxBatchSqlBytes)
                            break;
                        if (count > 0)
                            sql.push_back(',');
                        sql += rows[i];
                        ++i;
                        ++count;
                    }
                    sql += suffix;
                    CharacterDatabase.Execute(sql.c_str());
                }
            }
        }

        // 3. azeroth_friend_brain_memories (sync bounded per-bot ring)
        if (hasMemories)
        {
            const std::string delSql =
                "DELETE FROM azeroth_friend_brain_memories WHERE bot_guid=" + std::to_string(lowGuid);
            CharacterDatabase.Execute(delSql.c_str());

            const auto mems = brain.GetAllMemories(
                botGuid, LivingBrain::LivingBrainRuntime::kMaxMemoriesPerBot);
            std::vector<std::string> rows;
            rows.reserve(mems.size());
            // QueryMemories returns newest-first; insert oldest-first so auto IDs preserve order.
            for (auto rit = mems.rbegin(); rit != mems.rend(); ++rit)
            {
                const auto& m = *rit;
                std::ostringstream row;
                row.imbue(std::locale::classic());
                row << '('
                    << lowGuid << ','
                    << LowGuid(m.peerGuid) << ','
                    << '\'' << LivingBrain::MemoryCategoryToString(m.category) << "',"
                    << '\'' << LivingBrain::MemoryProvenanceToString(m.provenance) << "',"
                    << FormatFloat(m.confidence, 4) << ','
                    << static_cast<uint32_t>(m.importance) << ','
                    << '\'' << EscapeSql(m.summary) << "',"
                    << '\'' << EscapeSql(m.tags) << "',"
                    << FormatNullableUnixTs(m.expiresMs) << ','
                    << FormatUnixTsOrNow(m.createdMs)
                    << ')';
                rows.push_back(row.str());
            }
            ExecuteBatchedInserts(
                "INSERT INTO azeroth_friend_brain_memories "
                "(bot_guid, peer_guid, category, provenance, confidence, importance, summary, tags, expires_at, created_at) VALUES ",
                rows);
        }

        // 4. azeroth_friend_tactical_learning
        if (hasTactics)
        {
            const auto tactics = brain.GetAllTactics(botGuid);
            std::vector<std::string> rows;
            rows.reserve(tactics.size());
            for (const auto& tx : tactics)
            {
                std::ostringstream row;
                row.imbue(std::locale::classic());
                row << '('
                    << lowGuid << ','
                    << '\'' << EscapeSql(tx.contextKey) << "',"
                    << tx.successCount << ','
                    << tx.failureCount << ','
                    << FormatFloat(tx.confidence, 4) << ','
                    << '\'' << EscapeSql(tx.preferredStrategy) << "',"
                    << '\'' << EscapeSql(tx.lastOutcome) << "',"
                    << '\'' << EscapeSql(tx.lastFailureReason) << "'"
                    << ')';
                rows.push_back(row.str());
            }
            if (!rows.empty())
            {
                const std::string header =
                    "INSERT INTO azeroth_friend_tactical_learning "
                    "(bot_guid, context_key, success_count, failure_count, confidence, "
                    "preferred_strategy, last_outcome, last_failure_reason) VALUES ";
                const std::string suffix =
                    " ON DUPLICATE KEY UPDATE success_count=VALUES(success_count), failure_count=VALUES(failure_count), "
                    "confidence=VALUES(confidence), preferred_strategy=VALUES(preferred_strategy), "
                    "last_outcome=VALUES(last_outcome), last_failure_reason=VALUES(last_failure_reason)";
                std::size_t i = 0;
                while (i < rows.size())
                {
                    std::string sql = header;
                    std::size_t count = 0;
                    while (i < rows.size())
                    {
                        if (count > 0 && sql.size() + 1 + rows[i].size() + suffix.size() > kMaxBatchSqlBytes)
                            break;
                        if (count > 0)
                            sql.push_back(',');
                        sql += rows[i];
                        ++i;
                        ++count;
                    }
                    sql += suffix;
                    CharacterDatabase.Execute(sql.c_str());
                }
            }
        }

        // 5. azeroth_friend_ambitions (sync bounded per-bot ring)
        if (hasAmbitions)
        {
            const std::string delSql =
                "DELETE FROM azeroth_friend_ambitions WHERE bot_guid=" + std::to_string(lowGuid);
            CharacterDatabase.Execute(delSql.c_str());

            const auto ambs = brain.GetAmbitions(botGuid, false);
            std::vector<std::string> rows;
            rows.reserve(ambs.size());
            for (const auto& a : ambs)
            {
                std::ostringstream row;
                row.imbue(std::locale::classic());
                row << '('
                    << lowGuid << ','
                    << '\'' << LivingBrain::AmbitionHorizonToString(a.horizon) << "',"
                    << '\'' << EscapeSql(a.goalType) << "',"
                    << '\'' << EscapeSql(a.targetRef) << "',"
                    << '\'' << EscapeSql(a.title) << "',"
                    << '\'' << LivingBrain::AmbitionStatusToString(a.status) << "',"
                    << static_cast<uint32_t>(a.priority) << ','
                    << static_cast<uint32_t>(a.progressPct) << ','
                    << a.failureCount << ','
                    << FormatNullableUnixTs(a.cooldownUntilMs) << ','
                    << '\'' << EscapeSql(a.resumeNote) << "'"
                    << ')';
                rows.push_back(row.str());
            }
            ExecuteBatchedInserts(
                "INSERT INTO azeroth_friend_ambitions "
                "(bot_guid, horizon, goal_type, target_ref, title, status, priority, progress_pct, "
                "failure_count, cooldown_until, resume_note) VALUES ",
                rows);
        }

        // 6. azeroth_friend_drives
        if (hasDrives)
        {
            const AiMmo::SyntheticProfile prof = aimmo.GetProfile(botGuid);
            const AiMmo::DriveVector drives = aimmo.GetDrives(botGuid);
            const std::string twinkTag = prof.twinkBracket != 0U ? std::to_string(prof.twinkBracket) : "";
            const uint32_t xpLocked = prof.twinkBracket != 0U ? 1U : 0U;
            const uint32_t leaseGen = static_cast<uint32_t>(aimmo.Generation() & 0xFFFFFFFFULL);
            std::ostringstream oss;
            oss.imbue(std::locale::classic());
            oss << "INSERT INTO azeroth_friend_drives "
                << "(bot_guid, life_arc, drives_json, persona_json, twink_tag, xp_locked, lease_gen) VALUES ("
                << lowGuid << ','
                << '\'' << EscapeSql(AiMmo::LifeArcToString(prof.lifeArc)) << "',"
                << '\'' << EscapeSql(SerializeDrivesJson(drives)) << "',"
                << "'{}',"
                << '\'' << EscapeSql(twinkTag) << "',"
                << xpLocked << ','
                << leaseGen
                << ") ON DUPLICATE KEY UPDATE life_arc=VALUES(life_arc), drives_json=VALUES(drives_json), "
                << "twink_tag=VALUES(twink_tag), xp_locked=VALUES(xp_locked), lease_gen=VALUES(lease_gen)";
            CharacterDatabase.Execute(oss.str().c_str());
        }

        // 7. azeroth_friend_receipts (sync bounded ring of 6)
        if (hasReceipts)
        {
            const std::string delSql =
                "DELETE FROM azeroth_friend_receipts WHERE bot_guid=" + std::to_string(lowGuid);
            CharacterDatabase.Execute(delSql.c_str());

            const auto receipts = aimmo.GetReceipts(botGuid);
            std::vector<std::string> rows;
            rows.reserve(receipts.size());
            for (const auto& r : receipts)
            {
                const char* statusStr = r.indeterminate ? "indeterminate" : (r.ok ? "completed" : "failed");
                std::ostringstream row;
                row.imbue(std::locale::classic());
                row << '('
                    << lowGuid << ','
                    << r.activityId << ','
                    << r.bootNonce << ','
                    << static_cast<uint32_t>(r.generation & 0xFFFFFFFFULL) << ','
                    << '\'' << EscapeSql(r.adapter) << "',"
                    << '\'' << statusStr << "',"
                    << '\'' << EscapeSql(r.note) << "',"
                    << FormatUnixTsOrNow(r.timestampMs)
                    << ')';
                rows.push_back(row.str());
            }
            ExecuteBatchedInserts(
                "INSERT INTO azeroth_friend_receipts "
                "(bot_guid, activity_id, boot_nonce, generation, adapter, status, note, created_at) VALUES ",
                rows);
        }

        // 8. azeroth_friend_diary (sync bounded ring of up to kMaxEntriesPerBot)
        if (hasDiary)
        {
            const std::string delSql =
                "DELETE FROM azeroth_friend_diary WHERE bot_guid=" + std::to_string(lowGuid);
            CharacterDatabase.Execute(delSql.c_str());

            const auto entries = aimmo.Diary().GetAllEntriesForBot(
                botGuid, AiMmo::CompanionDiary::kMaxEntriesPerBot);
            std::vector<std::string> rows;
            rows.reserve(entries.size());
            for (const auto& e : entries)
            {
                std::ostringstream row;
                row.imbue(std::locale::classic());
                row << '('
                    << lowGuid << ','
                    << LowGuid(e.peerGuid) << ','
                    << '\'' << EscapeSql(e.zoneName) << "',"
                    << '\'' << EscapeSql(e.mood) << "',"
                    << '\'' << EscapeSql(e.entryType) << "',"
                    << static_cast<uint32_t>(e.importance) << ','
                    << '\'' << EscapeSql(e.tags) << "',"
                    << '\'' << EscapeSql(e.title) << "',"
                    << '\'' << EscapeSql(e.body) << "',"
                    << FormatUnixTsOrNow(e.timestampMs)
                    << ')';
                rows.push_back(row.str());
            }
            ExecuteBatchedInserts(
                "INSERT INTO azeroth_friend_diary "
                "(bot_guid, peer_guid, zone_name, mood, entry_type, importance, tags, title, body, created_at) VALUES ",
                rows);
        }

        committed = CharacterDatabase.CommitTransaction();
        if (!committed)
            sLog.outError("[AzerothFriend] BrainPersistence::SaveBotState(%u): CommitTransaction failed.", lowGuid);
    }
    catch (std::exception const& ex)
    {
        CharacterDatabase.RollbackTransaction();
        sLog.outError("[AzerothFriend] BrainPersistence::SaveBotState(%u) exception: %s", lowGuid, ex.what());
    }
    catch (...)
    {
        CharacterDatabase.RollbackTransaction();
        sLog.outError("[AzerothFriend] BrainPersistence::SaveBotState(%u) unknown exception.", lowGuid);
    }
}

void SaveAllLoadedBots()
{
    if (!CanUseSql())
        return;

    std::unordered_set<uint64_t> guids;
    for (uint64_t g : LivingBrain::LivingBrainRuntime::Instance().GetLoadedBotGuids())
        guids.insert(g);
    for (uint64_t g : AiMmo::AiMmoBridgeRuntime::Instance().GetLoadedBotGuids())
        guids.insert(g);

    for (uint64_t guid : guids)
        SaveBotState(guid);

    SaveGlobalState();
}

} // namespace BrainPersistence
} // namespace AzerothFriend
