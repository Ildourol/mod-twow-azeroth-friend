#ifndef MOD_AZEROTH_FRIEND_AUTOPILOT_H
#define MOD_AZEROTH_FRIEND_AUTOPILOT_H

#include "Chat/Chat.h"
#include "ScriptObjects.h"

#include <cstdint>
#include <string>
#include <vector>

class Player;
class Guild;

void Autopilot_LoadConfig();
void Autopilot_Load();
void Autopilot_Update(uint32_t diff);
void Autopilot_SaveAll();
void Autopilot_Off();

bool Autopilot_IsActive();
std::vector<std::string> Autopilot_InactiveReasons();

bool Autopilot_MonitorCommand(Player* gm, std::string const& sub, std::string const& name);
std::string Autopilot_ChatContext(Player* bot);
int Autopilot_RequestMode(Player* bot, Player* player);
void Autopilot_NotePlayerRequest(uint64_t botGuid, uint64_t playerGuid, std::string const& what, std::string const& words);
void Autopilot_NoteWhisper(Player* from, Player* to, std::string const& text);

std::vector<ChatCommand> const& Autopilot_CommandTable();

struct AutopilotMonitorRow
{
    uint64_t    guid  = 0;
    std::string name;
    uint8_t     level = 0;
    uint8_t     cls   = 0;
    std::string zone;
    std::string tier;
    std::string state;
    std::string doing;
};
std::vector<AutopilotMonitorRow> Autopilot_MonitorList();
bool Autopilot_MonitorPage(Player* bot, std::string const& page, std::vector<std::string>& lines);

class AutopilotPlayerScript : public PlayerScript
{
public:
    AutopilotPlayerScript();

    void OnLogin(Player* player) override;
    void OnLogout(Player* player) override;
    void OnCreatureKill(Player* killer, Creature* victim) override;
    void OnPVPKill(Player* killer, Player* killed) override;
    void OnPlayerJustDied(Player* player) override;
    void OnPlayerCompleteQuest(Player* player, Quest const* quest) override;
    void OnLevelChanged(Player* player, uint8 oldLevel) override;
    void OnLootItem(Player* player, Item* item, uint32 count, ObjectGuid lootGuid) override;
    void OnDelete(ObjectGuid guid, uint32 accountId) override;
};

class AutopilotGuildScript : public GuildScript
{
public:
    AutopilotGuildScript();
};

#endif // MOD_AZEROTH_FRIEND_AUTOPILOT_H
