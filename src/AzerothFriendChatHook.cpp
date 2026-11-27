#include "AzerothFriendChatHook.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendShared.h"
#include "Objects/Creature.h"
#include "Objects/Player.h"
#include "QuestDef.h"
#include "WorldSession.h"
#include <sstream>

void AzerothFriendPlayerScript::OnLogin(Player* player)
{
    if (!player)
        return;

    if (WorldSession* session = player->GetSession())
    {
        if (!session->IsHeadless())
            AzerothFriendBotQueue::PurgeForGuid(player->GetObjectGuid());
    }
}

void AzerothFriendPlayerScript::OnLogout(Player* player)
{
    if (!player)
        return;

    AzerothFriendBotQueue::PurgeForGuid(player->GetObjectGuid());
}

void AzerothFriendPlayerScript::OnBeforeSendChatMessage(Player* player, uint32& type, uint32& language, std::string& msg)
{
    (void)player;
    (void)type;
    (void)language;
    (void)msg;
}

void AzerothFriendPlayerScript::OnChatSay(Player* from, float /*range*/, char const* msg)
{
    if (!from || !msg || !sAzerothFriendConfig->enable)
        return;
    // Ambient dialogue observation hook for owned bots
}

void AzerothFriendPlayerScript::OnChatYell(Player* from, float /*range*/, char const* msg)
{
    if (!from || !msg || !sAzerothFriendConfig->enable)
        return;
}

void AzerothFriendPlayerScript::OnChatWhisper(Player* from, char const* msg)
{
    if (!from || !msg || !sAzerothFriendConfig->enable)
        return;
}

void AzerothFriendPlayerScript::OnChatGuild(Player* from, char const* msg)
{
    if (!from || !msg || !sAzerothFriendConfig->enable)
        return;
}

void AzerothFriendPlayerScript::OnChatChannel(Player* from, char const* /*channel*/, char const* msg)
{
    if (!from || !msg || !sAzerothFriendConfig->enable)
        return;
}

void AzerothFriendPlayerScript::OnPlayerJustDied(Player* player)
{
    if (!player || !sAzerothFriendConfig->enable)
        return;

    if (sAzerothFriendConfig->IsBotControlled(player->GetName()))
    {
        AzerothFriendShared::QueueEvent(
            player->GetObjectGuid().GetCounter(),
            "bot_died",
            1,
            0,
            player->GetName(),
            "{}");
    }
}

void AzerothFriendPlayerScript::OnCreatureKill(Player* killer, Creature* killed)
{
    if (!killer || !killed || !sAzerothFriendConfig->enable)
        return;

    if (sAzerothFriendConfig->IsBotControlled(killer->GetName()))
    {
        std::ostringstream oss;
        oss << "{\"entry\":" << killed->GetEntry() << ",\"name\":\"" << AzerothFriendShared::EscapeJsonString(killed->GetName()) << "\"}";
        AzerothFriendShared::QueueEvent(
            killer->GetObjectGuid().GetCounter(),
            "creature_kill",
            3,
            killed->GetObjectGuid().GetCounter(),
            killed->GetName(),
            oss.str());
    }
}

void AzerothFriendPlayerScript::OnPlayerCompleteQuest(Player* player, Quest const* quest)
{
    if (!player || !quest || !sAzerothFriendConfig->enable)
        return;

    if (sAzerothFriendConfig->IsBotControlled(player->GetName()))
    {
        std::ostringstream oss;
        oss << "{\"quest_id\":" << quest->GetQuestId() << "}";
        AzerothFriendShared::QueueEvent(
            player->GetObjectGuid().GetCounter(),
            "quest_complete",
            2,
            0,
            player->GetName(),
            oss.str());
    }
}

void AzerothFriendPlayerScript::OnLevelChanged(Player* player, uint8 oldLevel)
{
    if (!player || !sAzerothFriendConfig->enable)
        return;

    if (sAzerothFriendConfig->IsBotControlled(player->GetName()))
    {
        std::ostringstream oss;
        oss << "{\"old_level\":" << static_cast<uint32>(oldLevel) << ",\"new_level\":" << static_cast<uint32>(player->GetLevel()) << "}";
        AzerothFriendShared::QueueEvent(
            player->GetObjectGuid().GetCounter(),
            "level_up",
            2,
            0,
            player->GetName(),
            oss.str());
    }
}
