#ifndef MOD_AZEROTH_FRIEND_CHAT_HOOK_H
#define MOD_AZEROTH_FRIEND_CHAT_HOOK_H

#include "Common.h"
#include "ScriptObjects.h"
#include <string>

class Player;

class AzerothFriendPlayerScript : public PlayerScript
{
public:
    AzerothFriendPlayerScript()
        : PlayerScript("AzerothFriendPlayerScript", {
            PLAYERHOOK_ON_LOGIN,
            PLAYERHOOK_ON_LOGOUT,
            PLAYERHOOK_ON_BEFORE_SEND_CHAT_MESSAGE,
            PLAYERHOOK_ON_CHAT_SAY,
            PLAYERHOOK_ON_CHAT_YELL,
            PLAYERHOOK_ON_CHAT_WHISPER,
            PLAYERHOOK_ON_CHAT_GUILD,
            PLAYERHOOK_ON_CHAT_CHANNEL,
            PLAYERHOOK_ON_PLAYER_JUST_DIED,
            PLAYERHOOK_ON_CREATURE_KILL,
            PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST,
            PLAYERHOOK_ON_LEVEL_CHANGED
        })
    {
    }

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
