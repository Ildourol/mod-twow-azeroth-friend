#include "AzerothFriendProgress.h"
#include "AzerothFriendCompat.h"
#include "Maps/Map.h"
#include "AzerothFriendConfig.h"
#include "Database/DatabaseEnv.h"
#include "Database/DatabaseImpl.h"
#include "Database/DBCStores.h"
#include "Objects/Bag.h"
#include "Objects/Item.h"
#include "Objects/Player.h"
#include "SharedDefines.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace
{
    std::mutex                             g_mutex;
    std::vector<ProgressSnapshot>          g_pendingSnapshots;
    std::vector<ProgressEvent>             g_pendingEvents;
    std::unordered_map<uint64_t, uint32_t> g_lastTrim;

    struct DiaryCache
    {
        std::vector<ProgressEvent>    events;
        std::vector<ProgressSnapshot> snapshots;
        uint32_t lastAccess = 0;
        uint32_t snapshotsAt = 0;
        uint32_t snapshotsSince = 0;
        uint32_t snapshotsLimit = 0;
        bool     snapshotsLoading = false;
    };
    std::unordered_map<uint64_t, DiaryCache> g_diaries;
    constexpr size_t   kMaxDiaryBots        = 256;
    constexpr uint32_t kMaxDiaryEvents      = 32;
    constexpr uint32_t kMaxDiarySnapshots   = 64;
    constexpr uint32_t kDiaryRefreshSeconds = 10;
    constexpr uint32_t kTrimEverySeconds = 3600;
    constexpr uint32_t kDay             = 86400;
    constexpr uint32_t kWeek            = 7 * kDay;
    constexpr size_t   kRowsPerInsert   = 200;

    constexpr uint32_t kProfessionSkills[] = {
        SKILL_ALCHEMY, SKILL_BLACKSMITHING, SKILL_ENCHANTING, SKILL_ENGINEERING,
        SKILL_HERBALISM, SKILL_LEATHERWORKING, SKILL_MINING, SKILL_SKINNING,
        SKILL_TAILORING, SKILL_COOKING, SKILL_FIRST_AID, SKILL_FISHING,
    };

    std::string TruncateUtf8(std::string const& s, size_t maxBytes)
    {
        std::string out;
        out.reserve(std::min(s.size(), maxBytes));
        size_t i = 0;
        while (i < s.size() && out.size() < maxBytes)
        {
            unsigned char const b0 = static_cast<unsigned char>(s[i]);
            if (b0 < 0x80)
            {
                out.push_back(static_cast<char>(b0));
                ++i;
                continue;
            }

            size_t seqLen = 0;
            if ((b0 & 0xE0) == 0xC0 && b0 >= 0xC2)
                seqLen = 2;
            else if ((b0 & 0xF0) == 0xE0)
                seqLen = 3;
            else if ((b0 & 0xF8) == 0xF0 && b0 <= 0xF4)
                seqLen = 4;

            bool valid = (seqLen > 0 && i + seqLen <= s.size());
            if (valid)
            {
                for (size_t k = 1; k < seqLen; ++k)
                {
                    if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80)
                    {
                        valid = false;
                        break;
                    }
                }
                if (valid && seqLen == 3)
                {
                    unsigned char const b1 = static_cast<unsigned char>(s[i + 1]);
                    if ((b0 == 0xE0 && b1 < 0xA0) || (b0 == 0xED && b1 >= 0xA0))
                        valid = false;
                }
                else if (valid && seqLen == 4)
                {
                    unsigned char const b1 = static_cast<unsigned char>(s[i + 1]);
                    if ((b0 == 0xF0 && b1 < 0x90) || (b0 == 0xF4 && b1 > 0x8F))
                        valid = false;
                }
            }

            if (valid)
            {
                if (out.size() + seqLen > maxBytes)
                    break;
                out.append(s, i, seqLen);
                i += seqLen;
            }
            else
            {
                // Drop malformed/overlong/surrogate byte so downstream Json::dump never throws type_error.316.
                ++i;
            }
        }
        return out;
    }

    DiaryCache& GetDiary(uint64_t botGuid, uint32_t now)
    {
        auto found = g_diaries.find(botGuid);
        if (found != g_diaries.end())
        {
            found->second.lastAccess = now;
            return found->second;
        }
        if (g_diaries.size() >= kMaxDiaryBots)
        {
            auto oldest = std::min_element(g_diaries.begin(), g_diaries.end(),
                [](auto const& a, auto const& b) { return a.second.lastAccess < b.second.lastAccess; });
            g_diaries.erase(oldest);
        }
        DiaryCache& cache = g_diaries[botGuid];
        cache.lastAccess = now;
        return cache;
    }

    std::string Escape(std::string s)
    {
        CharacterDatabase.escape_string(s);
        return s;
    }

    std::string Professions(Player* bot)
    {
        std::string out;
        for (uint32_t skill : kProfessionSkills)
        {
            if (!bot->HasSkill(skill))
                continue;

            if (!out.empty())
                out += ',';
            out += AzerothFriendCompat::FormatMessage("{}:{}/{}", skill, bot->GetSkillValue(skill),
                               bot->GetSkillMaxPure(skill));
        }
        return out;
    }

    std::string FormatMoney(int64_t copper)
    {
        char const* sign = copper < 0 ? "-" : "";
        uint64_t const c = static_cast<uint64_t>(copper < 0 ? -copper : copper);
        return AzerothFriendCompat::FormatMessage("{}{}g {}s {}c", sign, c / 10000, (c / 100) % 100, c % 100);
    }

    std::vector<std::string> SplitStr(std::string const& input, char delim)
    {
        std::vector<std::string> parts;
        std::stringstream ss(input);
        std::string item;
        while (std::getline(ss, item, delim))
            parts.push_back(item);
        return parts;
    }
}

namespace AzerothFriendProgress
{
    uint32_t Now()
    {
        return static_cast<uint32_t>(std::time(nullptr));
    }

    uint8_t DurabilityPct(Player* bot)
    {
        if (!bot)
            return 100;

        uint64_t cur = 0;
        uint64_t max = 0;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!item)
                continue;

            uint32 const itemMax = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
            if (itemMax == 0)
                continue;

            max += itemMax;
            cur += item->GetUInt32Value(ITEM_FIELD_DURABILITY);
        }
        return max == 0 ? 100 : static_cast<uint8_t>((cur * 100) / max);
    }

    uint16_t FreeBagSlots(Player* bot)
    {
        if (!bot)
            return 0;

        uint32 freeSlots = 0;
        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        {
            if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                ++freeSlots;
        }
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            if (Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr)
                freeSlots += bag->GetFreeSlots();
        }
        return static_cast<uint16_t>(std::min<uint32>(freeSlots, 0xFFFF));
    }

    ProgressSnapshot Capture(Player* bot)
    {
        ProgressSnapshot s;
        if (!bot)
            return s;

        s.botGuid        = bot->GetObjectGuid().GetRawValue();
        s.takenAt        = Now();
        s.level          = static_cast<uint8_t>(bot->GetLevel());
        s.xp             = bot->GetUInt32Value(PLAYER_XP);
        s.money          = bot->GetMoney();
        s.mapId          = static_cast<uint16_t>(bot->GetMapId());
        s.zoneId         = bot->GetZoneId();
        s.areaId         = bot->GetAreaId();
        s.durabilityPct  = DurabilityPct(bot);
        s.freeBagSlots   = FreeBagSlots(bot);
        uint32_t rewarded = 0;
        uint32_t active = 0;
        for (auto const& pair : bot->GetQuestStatusMap())
        {
            if (pair.second.m_rewarded)
                ++rewarded;
            else if (pair.second.m_status == QUEST_STATUS_INCOMPLETE || pair.second.m_status == QUEST_STATUS_COMPLETE)
                ++active;
        }
        s.questsRewarded = rewarded;
        s.professions    = Professions(bot);
        s.questsActive   = static_cast<uint8_t>(std::min<uint32_t>(active, 255));

        return s;
    }

    char const* SnapshotColumns()
    {
        return "taken_at, level, xp, money, map_id, zone_id, area_id, durability_pct, "
               "free_bag_slots, quests_active, quests_rewarded, kills_total, deaths_total, "
               "quests_total, professions";
    }

    ProgressSnapshot ReadSnapshot(Field* f, uint64_t botGuid)
    {
        ProgressSnapshot s;
        s.botGuid        = botGuid;
        s.takenAt        = f[0].GetUInt32();
        s.level          = f[1].GetUInt8();
        s.xp             = f[2].GetUInt32();
        s.money          = f[3].GetUInt32();
        s.mapId          = f[4].GetUInt16();
        s.zoneId         = f[5].GetUInt32();
        s.areaId         = f[6].GetUInt32();
        s.durabilityPct  = f[7].GetUInt8();
        s.freeBagSlots   = f[8].GetUInt16();
        s.questsActive   = f[9].GetUInt8();
        s.questsRewarded = f[10].GetUInt32();
        s.killsTotal     = f[11].GetUInt32();
        s.deathsTotal    = f[12].GetUInt32();
        s.questsTotal    = f[13].GetUInt32();
        s.professions    = f[14].GetCppString();
        return s;
    }

    void QueueSnapshot(ProgressSnapshot snapshot)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_pendingSnapshots.push_back(std::move(snapshot));
    }

    void QueueEvent(uint64_t botGuid, std::string type, std::string detail)
    {
        ProgressEvent e;
        e.botGuid = botGuid;
        e.at      = Now();
        e.type    = TruncateUtf8(type, 32);
        e.detail  = TruncateUtf8(detail, 255);

        std::lock_guard<std::mutex> lock(g_mutex);
        auto& diary = GetDiary(botGuid, e.at);
        diary.events.insert(diary.events.begin(), e);
        if (diary.events.size() > kMaxDiaryEvents)
            diary.events.resize(kMaxDiaryEvents);
        g_pendingEvents.push_back(std::move(e));
    }

    void Forget(uint64_t botGuid)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_diaries.erase(botGuid);
        g_pendingSnapshots.erase(
            std::remove_if(g_pendingSnapshots.begin(), g_pendingSnapshots.end(),
                           [botGuid](ProgressSnapshot const& s) { return s.botGuid == botGuid; }),
            g_pendingSnapshots.end());
        g_pendingEvents.erase(
            std::remove_if(g_pendingEvents.begin(), g_pendingEvents.end(),
                           [botGuid](ProgressEvent const& e) { return e.botGuid == botGuid; }),
            g_pendingEvents.end());
    }

    void Flush(uint32_t maxSnapshotsPerBot, uint32_t maxEventsPerBot)
    {
        std::vector<ProgressSnapshot> snapshots;
        std::vector<ProgressEvent>    events;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            snapshots.swap(g_pendingSnapshots);
            events.swap(g_pendingEvents);
        }

        if (snapshots.empty() && events.empty())
            return;

        if (!sAzerothFriendConfig->sqlCompatibilityMode)
            return;

        CharacterDatabase.BeginTransaction();

        constexpr size_t kMaxBatchSqlBytes = 16384;
        for (size_t i = 0; i < snapshots.size();)
        {
            std::string values;
            size_t count = 0;
            while (i < snapshots.size() && count < kRowsPerInsert)
            {
                ProgressSnapshot const& s = snapshots[i];
                std::string const row = AzerothFriendCompat::FormatMessage(
                    "({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, '{}')",
                    s.botGuid, s.takenAt, uint32_t(s.level), s.xp, s.money, uint32_t(s.mapId),
                    s.zoneId, s.areaId, uint32_t(s.durabilityPct), uint32_t(s.freeBagSlots),
                    uint32_t(s.questsActive), s.questsRewarded, s.killsTotal, s.deathsTotal,
                    s.questsTotal, Escape(TruncateUtf8(s.professions, 255)));
                if (!values.empty() && values.size() + 1 + row.size() > kMaxBatchSqlBytes)
                    break;
                if (!values.empty())
                    values += ',';
                values += row;
                ++i;
                ++count;
            }
            std::string const sql =
                "INSERT INTO azeroth_friend_autopilot_snapshots "
                "(bot_guid, taken_at, level, xp, money, map_id, zone_id, area_id, durability_pct, "
                "free_bag_slots, quests_active, quests_rewarded, kills_total, deaths_total, "
                "quests_total, professions) VALUES " + values;
            CharacterDatabase.Execute(sql.c_str());
        }

        for (size_t i = 0; i < events.size();)
        {
            std::string values;
            size_t count = 0;
            while (i < events.size() && count < kRowsPerInsert)
            {
                ProgressEvent const& e = events[i];
                std::string const row = AzerothFriendCompat::FormatMessage("({}, {}, '{}', '{}')", e.botGuid, e.at,
                                                    Escape(TruncateUtf8(e.type, 32)), Escape(TruncateUtf8(e.detail, 255)));
                if (!values.empty() && values.size() + 1 + row.size() > kMaxBatchSqlBytes)
                    break;
                if (!values.empty())
                    values += ',';
                values += row;
                ++i;
                ++count;
            }
            std::string const sql =
                "INSERT INTO azeroth_friend_autopilot_events (bot_guid, at, type, detail) VALUES " + values;
            CharacterDatabase.Execute(sql.c_str());
        }

        std::unordered_set<uint64_t> touched;
        for (ProgressSnapshot const& s : snapshots)
            touched.insert(s.botGuid);
        for (ProgressEvent const& e : events)
            touched.insert(e.botGuid);

        uint32_t const now = Now();
        for (uint64_t guid : touched)
        {
            uint32_t& last = g_lastTrim[guid];
            if (last != 0 && now - last < kTrimEverySeconds)
                continue;
            last = now;

            if (now > kDay)
            {
                std::string const q = AzerothFriendCompat::FormatMessage(
                    "DELETE s FROM azeroth_friend_autopilot_snapshots s "
                    "JOIN (SELECT MIN(id) AS keep_id, taken_at DIV 3600 AS bucket "
                    "FROM azeroth_friend_autopilot_snapshots WHERE bot_guid = {0} AND taken_at >= {1} AND taken_at < {2} GROUP BY bucket) k "
                    "ON s.taken_at DIV 3600 = k.bucket AND s.id <> k.keep_id "
                    "WHERE s.bot_guid = {0} AND s.taken_at >= {1} AND s.taken_at < {2}",
                    guid, now > kWeek ? now - kWeek : 0, now - kDay);
                CharacterDatabase.Execute(q.c_str());
            }
            if (maxSnapshotsPerBot > 0)
            {
                std::string const q = AzerothFriendCompat::FormatMessage(
                    "DELETE FROM azeroth_friend_autopilot_snapshots WHERE bot_guid = {0} AND id < "
                    "(SELECT id FROM (SELECT id FROM azeroth_friend_autopilot_snapshots WHERE bot_guid = {0} ORDER BY id DESC LIMIT 1 OFFSET {1}) t)",
                    guid, maxSnapshotsPerBot - 1);
                CharacterDatabase.Execute(q.c_str());
            }
            if (maxEventsPerBot > 0)
            {
                std::string const q = AzerothFriendCompat::FormatMessage(
                    "DELETE FROM azeroth_friend_autopilot_events WHERE bot_guid = {0} AND id < "
                    "(SELECT id FROM (SELECT id FROM azeroth_friend_autopilot_events WHERE bot_guid = {0} ORDER BY id DESC LIMIT 1 OFFSET {1}) t)",
                    guid, maxEventsPerBot - 1);
                CharacterDatabase.Execute(q.c_str());
            }
        }

        CharacterDatabase.CommitTransaction();
    }

    std::vector<ProgressEvent> LoadEvents(uint64_t botGuid, uint32_t limit)
    {
        limit = std::min(limit, kMaxDiaryEvents);
        if (!limit)
            return {};

        std::lock_guard<std::mutex> lock(g_mutex);
        auto& cache = GetDiary(botGuid, Now());
        std::vector<ProgressEvent> out;
        out.assign(cache.events.begin(), cache.events.begin() + std::min<size_t>(limit, cache.events.size()));
        return out;
    }

    struct SnapshotQueryKey
    {
        uint64_t botGuid   = 0;
        uint32_t sinceUnix = 0;
        uint32_t limit     = 0;
    };

    void OnSnapshotsLoaded(std::unique_ptr<QueryResult> result, SnapshotQueryKey key)
    {
        std::vector<ProgressSnapshot> loaded;
        if (result)
        {
            do
            {
                if (Field* f = result->Fetch())
                    loaded.push_back(ReadSnapshot(f, key.botGuid));
            } while (result->NextRow());
        }

        std::lock_guard<std::mutex> lock(g_mutex);
        auto it = g_diaries.find(key.botGuid);
        if (it == g_diaries.end())
            return;
        auto& cache = it->second;
        cache.snapshots = std::move(loaded);
        cache.snapshotsLoading = false;
        cache.snapshotsSince = key.sinceUnix;
        cache.snapshotsLimit = key.limit;
        cache.snapshotsAt = Now();
    }

    std::vector<ProgressSnapshot> LoadSnapshots(uint64_t botGuid, uint32_t sinceUnix, uint32_t limit)
    {
        limit = std::min(limit, kMaxDiarySnapshots);
        if (!limit)
            return {};

        std::vector<ProgressSnapshot> out;
        bool refresh = false;
        uint32_t const now = Now();
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            auto& cache = GetDiary(botGuid, now);
            if (cache.snapshotsSince == sinceUnix)
                out.assign(cache.snapshots.begin(), cache.snapshots.begin() + std::min<size_t>(limit, cache.snapshots.size()));
            refresh = !cache.snapshotsLoading && (!cache.snapshotsAt ||
                now - cache.snapshotsAt >= kDiaryRefreshSeconds || cache.snapshotsSince != sinceUnix ||
                cache.snapshotsLimit != limit);
            if (refresh)
                cache.snapshotsLoading = true;
        }

        if (refresh && sAzerothFriendConfig->sqlCompatibilityMode)
        {
            std::string const sql = AzerothFriendCompat::FormatMessage(
                "SELECT {} FROM azeroth_friend_autopilot_snapshots WHERE bot_guid = {} AND taken_at >= {} ORDER BY taken_at ASC LIMIT {}",
                SnapshotColumns(), botGuid, sinceUnix, limit);
            SnapshotQueryKey const key{ botGuid, sinceUnix, limit };
            if (!CharacterDatabase.AsyncQueryUnsafe(&OnSnapshotsLoaded, key, sql.c_str()))
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                auto it = g_diaries.find(botGuid);
                if (it != g_diaries.end())
                    it->second.snapshotsLoading = false;
            }
        }
        else if (refresh)
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            auto it = g_diaries.find(botGuid);
            if (it != g_diaries.end())
            {
                it->second.snapshotsLoading = false;
                it->second.snapshotsAt = now;
            }
        }
        return out;
    }

    std::string DescribeProfessions(std::string const& compact)
    {
        std::string out;
        for (std::string const& entry : SplitStr(compact, ','))
        {
            size_t const colon = entry.find(':');
            if (colon == std::string::npos)
                continue;

            uint32_t skill = 0;
            try { skill = static_cast<uint32_t>(std::stoul(entry.substr(0, colon))); }
            catch (...) { continue; }

            std::string name = std::to_string(skill);
            if (SkillLineEntry const* line = sSkillLineStore.LookupEntry(skill))
            {
                if (line->name[0] && *line->name[0])
                    name = line->name[0];
            }

            if (!out.empty())
                out += ", ";
            out += name + " " + entry.substr(colon + 1);
        }
        return out;
    }

    std::string ZoneName(uint32_t zoneId)
    {
        if (AreaEntry const* area = AreaEntry::GetById(zoneId))
        {
            if (area->Name && *area->Name)
                return area->Name;
        }
        return std::to_string(zoneId);
    }

    std::string Summarize(std::vector<ProgressSnapshot> const& oldestFirst)
    {
        if (oldestFirst.size() < 2)
            return "";

        ProgressSnapshot const& a = oldestFirst.front();
        ProgressSnapshot const& b = oldestFirst.back();
        uint32_t const span = b.takenAt > a.takenAt ? b.takenAt - a.takenAt : 0;
        if (span < 60)
            return "";

        std::string const window = span >= 7200 ? AzerothFriendCompat::FormatMessage("{}h", span / 3600) : AzerothFriendCompat::FormatMessage("{}m", span / 60);
        std::string out = AzerothFriendCompat::FormatMessage("Over the last {}: ", window);
        out += a.level == b.level ? AzerothFriendCompat::FormatMessage("still level {}", uint32_t(b.level))
                                  : AzerothFriendCompat::FormatMessage("level {} -> {}", uint32_t(a.level), uint32_t(b.level));

        int64_t const money = int64_t(b.money) - int64_t(a.money);
        out += money >= 0 ? ", +" + FormatMoney(money) : ", " + FormatMoney(money);
        out += AzerothFriendCompat::FormatMessage(", {} quests done, {} kills, {} deaths.",
                           b.questsTotal - a.questsTotal, b.killsTotal - a.killsTotal,
                           b.deathsTotal - a.deathsTotal);

        std::vector<uint32_t> zones;
        for (ProgressSnapshot const& s : oldestFirst)
        {
            if (std::find(zones.begin(), zones.end(), s.zoneId) == zones.end())
                zones.push_back(s.zoneId);
        }
        out += " Zones:";
        for (size_t i = 0; i < zones.size(); ++i)
            out += (i ? ", " : " ") + ZoneName(zones[i]);
        out += ".";

        auto parseProfs = [](std::string const& compact)
        {
            std::unordered_map<uint32_t, uint32_t> values;
            for (std::string const& entry : SplitStr(compact, ','))
            {
                size_t const colon = entry.find(':');
                size_t const slash = entry.find('/');
                if (colon == std::string::npos || colon == 0)
                    continue;
                if (slash != std::string::npos && slash <= colon + 1)
                    continue;
                std::string const skillStr = entry.substr(0, colon);
                std::string const valueStr = (slash == std::string::npos)
                    ? entry.substr(colon + 1)
                    : entry.substr(colon + 1, slash - colon - 1);
                auto isDigits = [](std::string const& tok)
                {
                    return !tok.empty() && std::all_of(tok.begin(), tok.end(), [](unsigned char ch) {
                        return std::isdigit(ch) != 0;
                    });
                };
                if (!isDigits(skillStr) || !isDigits(valueStr))
                    continue;
                try
                {
                    values[static_cast<uint32_t>(std::stoul(skillStr))] =
                        static_cast<uint32_t>(std::stoul(valueStr));
                }
                catch (...) {}
            }
            return values;
        };

        auto const before = parseProfs(a.professions);
        auto const after  = parseProfs(b.professions);
        std::string skills;
        for (auto const& kv : after)
        {
            auto it = before.find(kv.first);
            uint32_t const was = (it == before.end()) ? 0 : it->second;
            if (kv.second == was)
                continue;
            std::string name = std::to_string(kv.first);
            if (SkillLineEntry const* line = sSkillLineStore.LookupEntry(kv.first))
            {
                if (line->name[0] && *line->name[0])
                    name = line->name[0];
            }
            skills += AzerothFriendCompat::FormatMessage("{}{} {} -> {}", skills.empty() ? " " : ", ", name, was, kv.second);
        }
        if (!skills.empty())
            out += skills + ".";

        return out;
    }
}
