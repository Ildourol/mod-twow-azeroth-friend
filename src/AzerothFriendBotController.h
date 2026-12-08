#ifndef MOD_AZEROTH_FRIEND_BOT_CONTROLLER_H
#define MOD_AZEROTH_FRIEND_BOT_CONTROLLER_H

#include "Common.h"
#include "ObjectGuid.h"
#include "Objects/Player.h"
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct ItemPrototype;
class WorldObject;

namespace AzerothFriendBotController
{
    bool MoveTo(Player* bot, float x, float y, float z, float range = 1.0f);
    bool MoveToNpcInteractRange(Player* bot, WorldObject const* target);
    bool MoveToNpcInteractRangeCoords(Player* bot, float x, float y, float z);
    void UpdatePendingNpcInteractions(uint32 diffMs);
    bool HasPendingNpcInteraction(uint32 botGuid);
    void ClearPendingNpcInteractions();
    void CancelPendingNpcInteraction(uint32 botGuid);
    bool Attack(Player* bot, uint32 targetGuid);
    bool AttackCreature(Player* bot, Creature* target);
    bool AttackMultipleTargets(Player* bot, std::vector<uint32> const& targetGuids,
                               std::string const& nameQuery, std::string& outMessage);
    bool AttackMultipleTargets(Player* bot, std::vector<uint32> const& targetGuids,
                               std::vector<std::string> const& nameQueries, std::string& outMessage,
                               bool allowDirectiveFallback = true);
    bool HasActiveAttackPack(uint32 botGuid);
    void CancelAttackPack(uint32 botGuid);
    bool CastSpell(Player* bot, uint32 spellId, uint32 targetGuid = 0, Unit* resolvedTarget = nullptr);
    uint32 ResolveSpellId(Player* bot, std::string const& spellName, uint8 rank = 0);
    bool Interact(Player* bot, uint32 targetGuid);
    bool TalkToNpc(Player* bot, Player* master, std::string const& targetQuery, std::string const& kind, std::string& outMessage);
    bool Loot(Player* bot);
    bool AcceptQuest(Player* bot, uint32 questId);
    bool AcceptQuest(Player* bot, uint32 questId, std::string& outMessage, Player* master = nullptr);
    bool AcceptQuestByQuery(Player* bot, Player* master, std::string const& query, std::string& outMessage);
    bool ListNearbyEligibleQuests(Player* bot, Player* master, float radius, std::string& outMessage);
    bool AcceptNearbyEligibleQuests(Player* bot, Player* master, std::string& outMessage);
    bool TurnInQuest(Player* bot, uint32 questId);
    bool TurnInQuest(Player* bot, uint32 questId, std::string& outMessage,
                     std::optional<uint32> rewardChoice = std::nullopt, Player* owner = nullptr,
                     WorldObject* arrivedAt = nullptr);
    bool PreviewPull(Player* bot, Player* owner, std::string& outMessage);
    bool ReportHazards(Player* bot, Player* owner, std::string& outMessage);
    bool Say(Player* bot, std::string const& message, std::string const& channel = "party");
    bool Emote(Player* bot, std::string const& emoteName);
    bool Follow(Player* bot, Player* master = nullptr);
    bool FollowTarget(Player* bot, Player* master, std::string const& targetName, std::string& outMessage);
    bool Stop(Player* bot);
    bool Come(Player* bot, Player* master, std::string& outMessage);
    bool Guard(Player* bot, std::string& outMessage);
    bool Free(Player* bot, std::string& outMessage);
    bool Flee(Player* bot, Player* master, std::string& outMessage);
    bool SetFormation(Player* bot, std::string const& formation, std::string& outMessage);
    bool SetStance(Player* bot, std::string const& stance, std::string& outMessage);
    bool StopCombat(Player* bot, std::string& outMessage);
    bool AttackMyTarget(Player* bot, Player* master, std::string& outMessage);
    bool Interrupt(Player* bot, Player* master, uint32 targetGuid, std::string& outMessage);
    bool Pull(Player* bot, Player* master, uint32 targetGuid, uint32 joinDelaySeconds,
              std::string const& mode, bool pullback, std::string& outMessage);
    bool EndPull(Player* bot, std::string& outMessage);
    bool Engage(Player* bot, Player* master, std::string& outMessage);
    bool ControlledSpread(Player* bot, Player* master, float distanceYards, bool hasDistance,
                          std::string const& mode, std::string& outMessage);
    bool Spread(Player* bot, Player* master, float distanceYards, bool hasDistance,
                std::string const& mode, std::string& outMessage);
    bool ResetSpread(Player* bot, Player* master, std::string& outMessage);
    bool Disperse(Player* bot, Player* master, float distanceYards, bool hasDistance, std::string& outMessage);
    bool DisperseDisable(Player* bot, Player* master, std::string& outMessage);
    bool RoamNearby(Player* bot, float radiusYards, bool hasRadius, std::string& outMessage);
    bool TravelTo(Player* bot, uint32 mapId, float x, float y, float z, float radius, std::string& outMessage);
    bool CrowdControlMark(Player* bot, Player* master, std::string const& mark, std::string& outMessage);
    bool FocusSkull(Player* bot, Player* master, uint32 targetGuid, std::string& outMessage);
    bool ToggleCombatBehavior(Player* bot, std::string const& key, std::string const& mode, std::string& outMessage);
    bool EatFood(Player* bot, std::string& outMessage);
    bool DrinkWater(Player* bot, std::string& outMessage);
    bool RestRecovery(Player* bot, std::string& outMessage);
    bool Rebuff(Player* bot, std::string& outMessage);
    bool ReadyCheck(Player* bot, std::string& outMessage);
    bool ReleaseSpirit(Player* bot, std::string& outMessage);
    bool CorpseRun(Player* bot, std::string& outMessage);
    bool AcceptDuel(Player* bot);
    bool DeclineDuel(Player* bot);
    bool InitiateDuel(Player* bot, uint32 targetGuid);
    bool AcceptTrade(Player* bot);
    bool CancelTrade(Player* bot);
    bool InitiateTrade(Player* bot, Player* target);
    bool TradeSetItem(Player* bot, std::string const& itemQuery, uint32 count = 1,
                      int8 specificSlot = -1, std::string* outItemLink = nullptr);
    bool TradeClearItem(Player* bot, std::string const& itemQuery, int8 slot = -1);
    bool TradeSetGold(Player* bot, uint32 copper, uint32* outActualCopper = nullptr);
    std::string LinkItemsInChat(Player* bot, Player* receiver, std::string const& category = "all", uint32 maxItems = 10);
    std::string FormatItemHyperlink(ItemPrototype const* proto, uint32 count = 1);
    bool Mount(Player* bot);
    bool Dismount(Player* bot);
    bool EatDrink(Player* bot);
    bool CampfireCook(Player* bot);
    bool UseRacial(Player* bot);
    bool GotoService(Player* bot, std::string const& serviceName, std::string& outMessage);
    bool GotoNpc(Player* bot, std::string const& npcName, std::string& outMessage);
    bool GotoPlayer(Player* bot, std::string const& playerName, std::string& outMessage);
    bool GotoZone(Player* bot, std::string const& zoneName, std::string& outMessage);
    bool GotoHunt(Player* bot, std::string& outMessage);
    bool GotoMailbox(Player* bot, std::string& outMessage);
    bool QuestDo(Player* bot, uint32 questId, std::string& outMessage);
    bool GroupInvite(Player* bot, std::string const& playerName, std::string& outMessage);
    bool GroupAccept(Player* bot, Player* expectedInviter, std::string& outMessage);
    bool GroupDecline(Player* bot, Player* expectedInviter, std::string& outMessage);
    bool GroupShare(Player* bot, uint32 questId, std::string& outMessage);
    bool OpenObject(Player* bot, uint32 targetGuid, std::string& outMessage);
    bool DisenchantItem(Player* bot, std::string const& itemQuery, std::string& outMessage);
    bool UseItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage);
    bool EquipItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage);
    bool UnequipItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage);
    bool DisenchantItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage);
    bool DestroyItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage);
    bool TradeItemToOwner(Player* bot, Player* master, std::string const& itemQuery, uint32 count, std::string& outMessage);
    bool AhSell(Player* bot, std::string const& itemQuery, std::string const& priceStr, std::string& outMessage);
    bool AhBuy(Player* bot, std::string const& itemQuery, std::string const& priceStr, std::string& outMessage);

    bool ClaimBot(Player* bot);
    void ReleaseBot(Player* bot);
    bool IsBotClaimed(Player* bot);
    void PurgeClaimForGuid(ObjectGuid guid);

    struct QuestItemDropSources
    {
        std::unordered_set<uint32> creatureEntries;
        std::unordered_set<uint32> goEntries;
        std::unordered_map<uint32, std::vector<uint32>> itemCreatureEntries;
        std::unordered_map<uint32, std::vector<uint32>> itemGoEntries;
    };

    struct NearbyProfessionObject
    {
        uint32 guid = 0;
        uint32 entry = 0;
        std::string name;
        std::string kind;
        uint32 skillId = 0;
        uint32 reqSkill = 0;
        uint32 botSkill = 0;
        bool canGather = false;
        uint32 spellFocusId = 0;
        std::string spellFocusName;
        float distance = 0.0f;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    std::string CollectSelfContext(Player* bot);
    std::string BuildBoundedActiveQuestsJson(Player* bot, uint32 maxQuests = 6);
    void GetQuestItemDropSources(uint32 itemId, std::vector<uint32>& outCreatureEntries, std::vector<uint32>& outGoEntries);
    QuestItemDropSources CollectActiveQuestNeededItemSources(Player* bot);
    std::vector<NearbyProfessionObject> CollectNearbyProfessionObjects(Player* bot, float radius);

    bool ExecutePlayerbotCommand(Player* bot, std::string const& command, Player* senderOverride = nullptr);

    void TriggerStuckRecovery(Player* bot, float targetX, float targetY, float targetZ);

    void AutoRepairAll(Player* bot);
    uint32 AutoSellJunk(Player* bot);
    void AutoEquipUpgrades(Player* bot);
}

#endif // MOD_AZEROTH_FRIEND_BOT_CONTROLLER_H
