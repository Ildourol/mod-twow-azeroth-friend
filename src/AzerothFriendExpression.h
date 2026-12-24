#ifndef MOD_AZEROTH_FRIEND_EXPRESSION_H
#define MOD_AZEROTH_FRIEND_EXPRESSION_H

#include "Common.h"
#include "ObjectGuid.h"
#include "ScriptObjects.h"
#include <cstdint>
#include <string>

class Player;

uint32_t LookupTextEmoteId(std::string const& name);
std::string LookupTextEmoteName(uint32_t id);
uint32_t ExtractEmoteTag(std::string& response);
std::string Expression_BuildGesturePrompt();
bool IsSafeForFacing(Player* bot);
void BotPlayTextEmote(Player* bot, uint32_t textEmoteId, ObjectGuid targetGuid = ObjectGuid());
void ScheduleBotExpression(Player* bot, ObjectGuid targetGuid, uint32_t textEmoteId, uint32_t delayMs);
uint32_t GetMirrorEmote(uint32_t inbound);
uint32_t GetCounterEmote(uint32_t inbound);

class AzerothFriendEmoteScript : public PlayerScript
{
public:
    AzerothFriendEmoteScript();
    void OnTextEmote(Player* player, uint32 textEmote, uint32 emoteNum, ObjectGuid guid) override;
};

class AzerothFriendEventScript : public PlayerScript
{
public:
    AzerothFriendEventScript();
    void OnCreatureKill(Player* killer, Creature* killed) override;
    void OnLevelChanged(Player* player, uint8 oldLevel) override;
};

#endif // MOD_AZEROTH_FRIEND_EXPRESSION_H
