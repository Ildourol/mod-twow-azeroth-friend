#include "AzerothFriendShared.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendLiveState.h"
#include "Chat/Chat.h"
#include "Database/DatabaseEnv.h"
#include "Group/Group.h"
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <set>
#include <sstream>

namespace
{
    uint64 NextTelemetrySequence()
    {
        static std::atomic<uint64> sequence{0};
        return ++sequence;
    }
}

namespace AzerothFriendShared
{
    bool CanControl(Player* issuer, Player* bot)
    {
        if (!bot || !sAzerothFriendConfig->enable)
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
            if (c == '\'')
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
        return map->GetCreature(ObjectGuid(HIGHGUID_UNIT, lowGuid));
    }

    GameObject* FindGameObjectByCounter(Map* map, uint32 lowGuid)
    {
        if (!map || !lowGuid)
            return nullptr;
        return map->GetGameObject(ObjectGuid(HIGHGUID_GAMEOBJECT, lowGuid));
    }

    Player* FindPlayerByCounter(uint32 lowGuid)
    {
        if (!lowGuid)
            return nullptr;
        return sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, lowGuid));
    }

    void QueueEvent(uint32 botGuid, std::string const& eventType, uint8 priority,
                    uint32 sourceGuid, std::string const& sourceName, std::string const& payloadJson)
    {
        if (!botGuid || (sAFLiveState && !sAFLiveState->IsBotBridgeEnabled(botGuid)))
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
        if (!bot || !bot->IsInWorld() || !sAzerothFriendConfig->enable)
            return;

        uint32 const botLowGuid = bot->GetObjectGuid().GetCounter();
        std::string msg = "[AFBOT " + std::to_string(botLowGuid) + " " +
                          bot->GetName() + "] [" + tag + "] " + payload;
        std::string serial = std::to_string(NextTelemetrySequence());
        std::string encoded;
        static char const hex[] = "0123456789abcdef";
        for (unsigned char c : msg)
        {
            encoded += hex[c >> 4];
            encoded += hex[c & 15];
        }

        std::set<uint32> delivered;
        auto deliver = [&](Player* recipient)
        {
            if (!recipient || !recipient->GetSession() ||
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
                if (member && member->GetSession() && member != bot)
                    deliver(member);
            }
        }
    }

    void SendAddonError(Player* recipient, std::string const& errorMsg, std::string const& botName)
    {
        if (!recipient || !recipient->GetSession() ||
            recipient->GetSession()->IsHeadless() || !recipient->GetSession()->HasNetworkTransport() ||
            !sAzerothFriendConfig->enable)
            return;

        std::string msg = "[FRIEND_ERROR] error:" + errorMsg;
        if (!botName.empty())
            msg += "|bot:" + botName;

        std::string serial = std::to_string(NextTelemetrySequence());
        std::string encoded;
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
