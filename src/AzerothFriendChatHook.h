#ifndef MOD_AZEROTH_FRIEND_CHAT_HOOK_H
#define MOD_AZEROTH_FRIEND_CHAT_HOOK_H

#include "Common.h"
#include "ScriptObjects.h"
#include <string>

class Player;

class AzerothFriendPlayerScript : public PlayerScript
{
public:
    AzerothFriendPlayerScript();

    void OnLogin(Player* player) override;
    void OnLogout(Player* player) override;
    void OnBeforeSendChatMessage(Player* player, uint32& type, uint32& language, std::string& msg) override;
    void OnChatSay(Player* from, float range, char const* msg) override;
    void OnChatYell(Player* from, float range, char const* msg) override;
    void OnChatWhisper(Player* from, char const* msg) override;
    void OnChatGuild(Player* from, char const* msg) override;
    void OnChatChannel(Player* from, char const* channel, char const* msg) override;
    void OnPlayerJustDied(Player* player) override;
    void OnCreatureKill(Player* killer, Creature* killed) override;
    void OnPlayerCompleteQuest(Player* player, Quest const* quest) override;
    void OnLevelChanged(Player* player, uint8 oldLevel) override;
};

#endif // MOD_AZEROTH_FRIEND_CHAT_HOOK_H
