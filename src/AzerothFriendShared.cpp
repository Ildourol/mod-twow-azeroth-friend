#include "AzerothFriendShared.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendUtilities.h"
#include "Chat/Chat.h"
#include "Database/DatabaseEnv.h"
#include "Group/Group.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <ctime>
#include <deque>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>

namespace
{
    uint64 NextTelemetrySequence()
    {
        static std::atomic<uint64> sequence{0};
        return ++sequence;
    }

    std::mutex g_diagMutex;
    std::deque<AzerothFriendShared::DiagnosticEntry> g_diagRing;
    constexpr size_t kMaxDiagnostics = 200;

    void AppendDiagnosticToRing(std::string const& level, std::string const& category, uint32 botGuid, std::string const& message)
    {
        std::string const safeMessage = Utf8Truncate(SanitizeUTF8(message), 16384);
        std::lock_guard<std::mutex> lock(g_diagMutex);
        AzerothFriendShared::DiagnosticEntry entry;
        entry.timestamp = static_cast<uint64>(std::time(nullptr));
        entry.level = level;
        entry.category = category;
        entry.botGuid = botGuid;
        entry.message = safeMessage;
        g_diagRing.push_back(std::move(entry));
        while (g_diagRing.size() > kMaxDiagnostics)
            g_diagRing.pop_front();

        if (sAzerothFriendConfig && sAzerothFriendConfig->debug)
        {
            std::ofstream out("logs/azeroth_friend_debug.log", std::ios::app);
            if (!out.is_open())
                out.open("../logs/azeroth_friend_debug.log", std::ios::app);
            if (out.is_open())
            {
                out << "[" << g_diagRing.back().timestamp << "] [" << level << "] [" << category << "]"
                    << (botGuid ? " [bot:" + std::to_string(botGuid) + "]" : "")
                    << " " << safeMessage << "\n";
            }
        }
    }

    std::string SanitizeLogMessage(std::string const& message)
    {
        // Cap well below tortoise-wow vutf8printf's 32KB stack buffer and strip invalid UTF-8 / NULs.
        std::string cleaned = SanitizeUTF8(message);
        for (char& c : cleaned)
        {
            if (c == '\0')
                c = ' ';
        }
        return Utf8Truncate(std::move(cleaned), 16384);
    }
}

namespace AzerothFriendCompat
{
    void EmitWarnLog(std::string const& message)
    {
        std::string const safe = SanitizeLogMessage(message);
        sLog.outBasic("%s", safe.c_str());
        AppendDiagnosticToRing("WARN", "log", 0, safe);
    }

    void EmitErrorLog(std::string const& message)
    {
        std::string const safe = SanitizeLogMessage(message);
        sLog.outError("%s", safe.c_str());
        AppendDiagnosticToRing("ERROR", "log", 0, safe);
    }

    void EmitDebugLog(std::string const& message)
    {
        if (sAzerothFriendConfig && sAzerothFriendConfig->debug)
        {
            std::string const safe = SanitizeLogMessage(message);
            sLog.outBasic("[AF-DBG] %s", safe.c_str());
            AppendDiagnosticToRing("DEBUG", "log", 0, safe);
        }
    }
}

namespace AzerothFriendShared
{
    bool CanControl(Player* issuer, Player* bot)
    {
        if (!bot || !sAzerothFriendConfig || !sAzerothFriendConfig->enable)
            return false;

        if (issuer && issuer == bot)
            return true;

        if (!issuer)
            return false;

        std::string denyReason;
        return AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, denyReason);
    }

    void InvalidateControl(Player* bot, bool persistRevision)
    {
        if (!bot)
            return;

        uint32 const lowGuid = bot->GetObjectGuid().GetCounter();
        if (persistRevision)
            CharacterDatabase.PExecute("UPDATE azeroth_friend_bots SET control_revision = control_revision + 1 WHERE bot_guid = %u", lowGuid);
        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord control;
            if (sAFLiveState->GetBotControl(lowGuid, control))
            {
                ++control.controlRevision;
                sAFLiveState->UpsertBotControl(control);
            }
            sAFLiveState->RequestFullRefresh(lowGuid);
            sAFLiveState->RefreshBotControlAsync();
        }
    }

    bool EqualCaseInsensitive(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                return false;
        }
        return true;
    }

    bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle)
    {
        if (needle.empty())
            return true;
        if (haystack.size() < needle.size())
            return false;
        auto it = std::search(
            haystack.begin(), haystack.end(),
            needle.begin(), needle.end(),
            [](char ch1, char ch2) {
                return std::tolower(static_cast<unsigned char>(ch1)) == std::tolower(static_cast<unsigned char>(ch2));
            }
        );
        return it != haystack.end();
    }

    std::string EscapeJsonString(std::string const& input)
    {
        constexpr char hex[] = "0123456789abcdef";
        std::ostringstream ss;
        for (unsigned char c : input)
        {
            switch (c)
            {
                case '"': ss << "\\\""; break;
                case '\\': ss << "\\\\"; break;
                case '\b': ss << "\\b"; break;
                case '\f': ss << "\\f"; break;
                case '\n': ss << "\\n"; break;
                case '\r': ss << "\\r"; break;
                case '\t': ss << "\\t"; break;
                default:
                    if (c <= 0x1f)
                        ss << "\\u00" << hex[c >> 4] << hex[c & 0x0f];
                    else
                        ss << static_cast<char>(c);
                    break;
            }
        }
        return ss.str();
    }

    std::string EscapeSqlString(std::string const& input)
    {
        std::ostringstream ss;
        for (char c : input)
        {
            if (c == '\0')
                ss << "\\0";
            else if (c == '\'')
                ss << "\\'";
            else if (c == '\\')
                ss << "\\\\";
            else
                ss << c;
        }
        return ss.str();
    }

    Creature* FindCreatureByCounter(Map* map, uint32 lowGuid)
    {
        if (!map || !lowGuid)
            return nullptr;
        if (CreatureData const* data = sObjectMgr.GetCreatureData(lowGuid))
            return map->GetCreature(data->GetObjectGuid(lowGuid));
        return nullptr;
    }

    Creature* FindCreatureByCounter(WorldObject const* origin, uint32 lowGuid, float range)
    {
        if (!origin || !origin->IsInWorld() || !origin->GetMap() || !lowGuid)
            return nullptr;

        if (CreatureData const* data = sObjectMgr.GetCreatureData(lowGuid))
            if (Creature* direct = origin->GetMap()->GetCreature(data->GetObjectGuid(lowGuid)))
                return direct;

        std::list<Creature*> nearby;
        MaNGOS::AnyUnitInObjectRangeCheck check(origin, range);
        MaNGOS::CreatureListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
        Cell::VisitGridObjects(origin, searcher, range);
        for (Creature* creature : nearby)
        {
            if (creature && creature->GetObjectGuid().GetCounter() == lowGuid)
                return creature;
        }
        return nullptr;
    }

    GameObject* FindGameObjectByCounter(Map* map, uint32 lowGuid)
    {
        if (!map || !lowGuid)
            return nullptr;
        GameObjectData const* data = sObjectMgr.GetGOData(lowGuid);
        if (!data)
            return nullptr;
        HighGuid high = HIGHGUID_GAMEOBJECT;
        if (GameObjectInfo const* info = sObjectMgr.GetGameObjectTemplate(data->id))
            if (info->type == GAMEOBJECT_TYPE_TRANSPORT)
                high = HIGHGUID_TRANSPORT;
        return map->GetGameObject(ObjectGuid(high, data->id, lowGuid));
    }

    GameObject* FindGameObjectByCounter(WorldObject const* origin, uint32 lowGuid, float range)
    {
        if (!origin || !origin->IsInWorld() || !origin->GetMap() || !lowGuid)
            return nullptr;

        if (GameObjectData const* data = sObjectMgr.GetGOData(lowGuid))
        {
            HighGuid high = HIGHGUID_GAMEOBJECT;
            if (GameObjectInfo const* info = sObjectMgr.GetGameObjectTemplate(data->id))
                if (info->type == GAMEOBJECT_TYPE_TRANSPORT)
                    high = HIGHGUID_TRANSPORT;
            if (GameObject* direct = origin->GetMap()->GetGameObject(ObjectGuid(high, data->id, lowGuid)))
                return direct;
        }

        struct AnyGameObjectInRangeCheck
        {
            WorldObject const* i_obj;
            float i_range;
            AnyGameObjectInRangeCheck(WorldObject const* obj, float range) : i_obj(obj), i_range(range) {}
            WorldObject const& GetFocusObject() const { return *i_obj; }
            bool operator()(GameObject* go) const { return go && i_obj->IsWithinDistInMap(go, i_range); }
        };

        std::list<GameObject*> nearby;
        AnyGameObjectInRangeCheck check(origin, range);
        MaNGOS::GameObjectListSearcher<AnyGameObjectInRangeCheck> searcher(nearby, check);
        Cell::VisitGridObjects(origin, searcher, range);
        for (GameObject* go : nearby)
        {
            if (go && go->GetObjectGuid().GetCounter() == lowGuid)
                return go;
        }
        return nullptr;
    }

    Player* FindPlayerByCounter(uint32 lowGuid)
    {
        if (!lowGuid)
            return nullptr;
        return sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, lowGuid));
    }

    void RecordDiagnostic(std::string const& level, std::string const& category, uint32 botGuid, std::string const& message)
    {
        AppendDiagnosticToRing(level, category, botGuid, message);
    }

    std::vector<DiagnosticEntry> GetRecentDiagnostics(uint32 limit, uint32 botGuidFilter)
    {
        std::lock_guard<std::mutex> lock(g_diagMutex);
        std::vector<DiagnosticEntry> result;
        if (limit == 0)
            return result;

        for (auto it = g_diagRing.rbegin(); it != g_diagRing.rend() && result.size() < limit; ++it)
        {
            if (botGuidFilter && it->botGuid && it->botGuid != botGuidFilter)
                continue;
            result.push_back(*it);
        }
        std::reverse(result.begin(), result.end());
        return result;
    }

    void ClearDiagnostics()
    {
        std::lock_guard<std::mutex> lock(g_diagMutex);
        g_diagRing.clear();
    }

    void QueueEvent(uint32 botGuid, std::string const& eventType, uint8 priority,
                    uint32 sourceGuid, std::string const& sourceName, std::string const& payloadJson)
    {
        if (!botGuid || !sAzerothFriendConfig ||
            (sAzerothFriendConfig->nativeModeEnable && !sAzerothFriendConfig->liveStateEnable) ||
            (sAFLiveState && !sAFLiveState->IsBotBridgeEnabled(botGuid)))
            return;

        std::string query = "INSERT INTO azeroth_friend_events "
                            "(bot_guid, event_type, priority, source_guid, source_name, payload_json, status) "
                            "VALUES (" +
                            std::to_string(botGuid) + ", '" +
                            EscapeSqlString(eventType) + "', " +
                            std::to_string(priority) + ", " +
                            (sourceGuid ? std::to_string(sourceGuid) : "NULL") + ", " +
                            (sourceName.empty() ? "NULL" : "'" + EscapeSqlString(sourceName) + "'") + ", " +
                            (payloadJson.empty() ? "'{}'" : "'" + EscapeSqlString(payloadJson) + "'") + ", 'pending')";

        CharacterDatabase.Execute(query.c_str());
    }

    void SendTelemetry(Player* bot, std::string const& tag, std::string const& payload, Player* targetPlayer)
    {
        if (!bot || !bot->IsInWorld() || !sAzerothFriendConfig || !sAzerothFriendConfig->enable)
            return;

        uint32 const botLowGuid = bot->GetObjectGuid().GetCounter();
        char const* botNamePtr = bot->GetName();
        std::string msg = "[AFBOT " + std::to_string(botLowGuid) + " " +
                          (botNamePtr ? botNamePtr : "") + "] [" + tag + "] " + payload;
        if (msg.size() > 512 * 90)
            return;
        std::string serial = std::to_string(NextTelemetrySequence());
        std::string encoded;
        encoded.reserve(msg.size() * 2);
        static char const hex[] = "0123456789abcdef";
        for (unsigned char c : msg)
        {
            encoded += hex[c >> 4];
            encoded += hex[c & 15];
        }

        std::set<uint32> delivered;
        auto deliver = [&](Player* recipient)
        {
            if (!recipient || !recipient->IsInWorld() || !recipient->GetSession() ||
                recipient->GetSession()->IsHeadless() || !recipient->GetSession()->HasNetworkTransport())
                return;
            if (!CanControl(recipient, bot))
                return;
            if (!delivered.insert(recipient->GetObjectGuid().GetCounter()).second)
                return;
            size_t total = (encoded.size() + 179) / 180;
            if (total > 512)
                return;
            for (size_t part = 0; part < total; ++part)
            {
                std::string packet = "[AF1] " + serial + ":" + std::to_string(part + 1) + ":" +
                    std::to_string(total) + ":" + encoded.substr(part * 180, 180);
                ChatHandler(recipient->GetSession()).SendSysMessage(packet.c_str());
            }
        };

        if (targetPlayer && targetPlayer->GetSession())
        {
            deliver(targetPlayer);
            return;
        }

        if (Group* grp = bot->GetGroup())
        {
            for (GroupReference* itr = grp->GetFirstMember(); itr != nullptr; itr = itr->next())
            {
                Player* member = itr->getSource();
                if (member && member->IsInWorld() && member->GetSession() && member != bot)
                    deliver(member);
            }
        }
    }

    void SendOrderFeedback(Player* bot, Player* owner, char const* stage, std::string const& action, std::string const& detail)
    {
        if (!owner || !owner->GetSession())
            return;
        std::string message = Utf8Truncate(SanitizeUTF8(detail), 240);
        for (char& ch : message)
        {
            if (ch == '|' || std::iscntrl(static_cast<unsigned char>(ch)))
                ch = ' ';
        }
        SendTelemetry(bot, "FRIEND_ORDER_RESULT", AzerothFriendCompat::FormatMessage("{} {} {}", stage, action, message), owner);
    }

    void SendAddonError(Player* recipient, std::string const& errorMsg, std::string const& botName)
    {
        if (!recipient || !recipient->IsInWorld() || !recipient->GetSession() ||
            recipient->GetSession()->IsHeadless() || !recipient->GetSession()->HasNetworkTransport() ||
            !sAzerothFriendConfig || !sAzerothFriendConfig->enable)
            return;

        std::string msg = "[FRIEND_ERROR] error:" + errorMsg;
        if (!botName.empty())
            msg += "|bot:" + botName;
        if (msg.size() > 512 * 90)
            return;

        std::string serial = std::to_string(NextTelemetrySequence());
        std::string encoded;
        encoded.reserve(msg.size() * 2);
        static char const hex[] = "0123456789abcdef";
        for (unsigned char c : msg)
        {
            encoded += hex[c >> 4];
            encoded += hex[c & 15];
        }

        size_t total = (encoded.size() + 179) / 180;
        if (total > 512)
            return;

        for (size_t part = 0; part < total; ++part)
        {
            std::string packet = "[AF1] " + serial + ":" + std::to_string(part + 1) + ":" +
                std::to_string(total) + ":" + encoded.substr(part * 180, 180);
            ChatHandler(recipient->GetSession()).SendSysMessage(packet.c_str());
        }
    }
}
