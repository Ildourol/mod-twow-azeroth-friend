#ifndef MOD_AZEROTH_FRIEND_MONITOR_H
#define MOD_AZEROTH_FRIEND_MONITOR_H

#include "ScriptObjects.h"
#include <cstdint>
#include <string>

void Monitor_LoadConfig();
void Monitor_Update(uint32_t diff);
void Monitor_HandleCommand(Player* player, std::string const& payload);
void Monitor_SendRoster(Player* player);

class AzerothFriendMonitorScript : public PlayerScript
{
public:
    AzerothFriendMonitorScript();

    bool OnAddonMessage(Player* from, std::string const& msg) override;
    void OnBeforeTeleport(Player* player, uint32 mapId, float x, float y, float z, float orientation) override;
    void OnLogout(Player* player) override;
};

#endif // MOD_AZEROTH_FRIEND_MONITOR_H
