#ifndef MOD_AZEROTH_FRIEND_SHARED_H
#define MOD_AZEROTH_FRIEND_SHARED_H

#include "Common.h"
#include "ObjectGuid.h"
#include "Objects/Player.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include <string>
#include <string_view>
#include <vector>

class Map;
class WorldObject;

namespace AzerothFriendShared
{
    bool EqualCaseInsensitive(std::string_view a, std::string_view b);
    bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle);
    bool CanControl(Player* issuer, Player* bot);
    void InvalidateControl(Player* bot, bool persistRevision = true);
    std::string EscapeJsonString(std::string const& input);
    std::string EscapeSqlString(std::string const& input);
    Creature* FindCreatureByCounter(Map* map, uint32 lowGuid);
    Creature* FindCreatureByCounter(WorldObject const* origin, uint32 lowGuid, float range = 120.0f);
    GameObject* FindGameObjectByCounter(Map* map, uint32 lowGuid);
    GameObject* FindGameObjectByCounter(WorldObject const* origin, uint32 lowGuid, float range = 120.0f);
    Player* FindPlayerByCounter(uint32 lowGuid);

    struct DiagnosticEntry
    {
        uint64 timestamp = 0;
        std::string level;
        std::string category;
        uint32 botGuid = 0;
        std::string message;
    };

    void RecordDiagnostic(std::string const& level, std::string const& category, uint32 botGuid, std::string const& message);
    std::vector<DiagnosticEntry> GetRecentDiagnostics(uint32 limit = 25, uint32 botGuidFilter = 0);
    void ClearDiagnostics();
    void QueueEvent(uint32 botGuid, std::string const& eventType, uint8 priority,
                    uint32 sourceGuid, std::string const& sourceName, std::string const& payloadJson);
    void SendTelemetry(Player* bot, std::string const& tag, std::string const& payload, Player* targetPlayer = nullptr);
    void SendOrderFeedback(Player* bot, Player* owner, char const* stage, std::string const& action, std::string const& detail);
    void SendAddonError(Player* recipient, std::string const& errorMsg, std::string const& botName = "");
}

#endif // MOD_AZEROTH_FRIEND_SHARED_H
