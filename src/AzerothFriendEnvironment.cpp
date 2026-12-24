#include "AzerothFriendEnvironment.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendAutopilot.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "Objects/TradeData.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendInspector.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendPostureSelector.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendSnapshotMemory.h"
#include "AzerothFriendTacticalFeedback.h"
#include "AzerothFriendUtilities.h"
#include "Database/DBCStores.h"
#include "Database/DatabaseEnv.h"
#include "WorldSession.h"
#include "Group/Group.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include "Objects/Item.h"
#include "Objects/Player.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <memory>
#include <sstream>
#include <type_traits>
#include <utility>
#include <vector>

namespace AzerothFriendBotAdapter
{
    bool GetActiveStrategiesSummary(Player* bot, std::string& outCombat, std::string& outNonCombat, std::string& outReact);
}

AzerothFriendEnvironment* AzerothFriendEnvironment::instance()
{
    static AzerothFriendEnvironment instance;
    return &instance;
}

namespace
{
    struct EntityCandidate
    {
        uint32 guid = 0;
        std::string name;
        std::string type;
        float distance = 0.0f;
        float distToMaster = 0.0f;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        int32 levelDiff = 0;
        bool elite = false;
        bool focus = false;
        bool questTarget = false;
    };

    template <typename T, typename = void>
    struct HasLatestPromptTraceTelemetry : std::false_type {};

    template <typename T>
    struct HasLatestPromptTraceTelemetry<
        T, std::void_t<decltype(std::declval<T const*>()->GetLatestPromptTraceTelemetry(uint32(0)))>>
        : std::true_type {};

    template <typename T>
    std::string TryGetLatestPromptTraceTelemetry(T const* provider, uint32 botGuid)
    {
        if constexpr (HasLatestPromptTraceTelemetry<T>::value)
            return provider ? provider->GetLatestPromptTraceTelemetry(botGuid) : std::string{};
        else
        {
            (void)provider;
            (void)botGuid;
            return std::string{};
        }
    }

    struct RangeCreatureCheck
    {
        Player const* bot;
        float range;
        bool operator()(Creature* c) const
        {
            return c && c->IsInWorld() && bot->IsWithinDistInMap(c, range);
        }
    };

    struct RangeGameObjectCheck
    {
        Player const* bot;
        float range;
        bool operator()(GameObject* go) const
        {
            return go && go->IsInWorld() && bot->IsWithinDistInMap(go, range);
        }
    };

    std::string SafeName(WorldObject const* obj)
    {
        if (!obj)
            return "";
        char const* name = obj->GetName();
        return name ? name : "";
    }

    float Round1(float value)
    {
        return std::isfinite(value) ? (std::round(value * 10.0f) / 10.0f) : 0.0f;
    }

    float Round2(float value)
    {
        return std::isfinite(value) ? (std::round(value * 100.0f) / 100.0f) : 0.0f;
    }

    Player* FindMaster(Player* bot)
    {
        if (!bot)
            return nullptr;

        Group* group = bot->GetGroup();
        if (!group)
            return nullptr;

        Player* fallback = nullptr;
        for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* member = itr->getSource();
            if (!member || member == bot || !member->IsInWorld() || !member->GetMap())
                continue;
            std::string const memberName = SafeName(member);
            if (sAzerothFriendConfig && sAzerothFriendConfig->IsBotControlled(memberName))
                continue;
            if (bot->IsInMap(member))
                return member;
            if (!fallback)
                fallback = member;
        }
        if (fallback)
            return fallback;

        Player* leader = sObjectAccessor.FindPlayer(group->GetLeaderGuid());
        if (leader && leader != bot && leader->IsInWorld() && leader->GetMap())
            return leader;
        return nullptr;
    }

    std::string RenderCandidate(EntityCandidate const& candidate)
    {
        std::ostringstream ss;
        ss << "{"
           << "\"guid\":" << candidate.guid << ","
           << "\"name\":\"" << AzerothFriendShared::EscapeJsonString(candidate.name) << "\","
           << "\"type\":\"" << candidate.type << "\","
           << "\"dist\":" << Round1(candidate.distance) << ","
           << "\"focus\":" << (candidate.focus ? "true" : "false") << ","
           << "\"level_diff\":" << candidate.levelDiff << ","
           << "\"elite\":" << (candidate.elite ? "true" : "false") << ","
           << "\"quest_target\":" << (candidate.questTarget ? "true" : "false") << ","
           << "\"x\":" << Round1(candidate.x) << ","
           << "\"y\":" << Round1(candidate.y) << ","
           << "\"z\":" << Round1(candidate.z)
           << "}";
        return ss.str();
    }

    std::vector<EntityCandidate> CollectNearbyCandidates(Player* bot, Player* master)
    {
        std::vector<EntityCandidate> candidates;

        if (!bot || !bot->IsInWorld() || !bot->GetMap())
            return candidates;

        float const scanDist = sAzerothFriendConfig ? std::max(0.0f, sAzerothFriendConfig->scanRadius) : 30.0f;
        bool const sameMapMaster = master && master->IsInWorld() && master->GetMap() && bot->IsInMap(master);
        Unit* masterSelected = sameMapMaster ? master->GetSelectedUnit() : nullptr;
        AzerothFriendBotController::QuestItemDropSources const questSources =
            AzerothFriendBotController::CollectActiveQuestNeededItemSources(bot);

        std::list<Creature*> creatures;
        RangeCreatureCheck cCheck{ bot, scanDist };
        MaNGOS::CreatureListSearcher<RangeCreatureCheck> cSearcher(creatures, cCheck);
        Cell::VisitGridObjects(bot, cSearcher, scanDist);

        for (Creature* c : creatures)
        {
            if (!c || !c->IsInWorld())
                continue;

            float const dist = bot->GetDistance(c);
            float const dMaster = sameMapMaster ? master->GetDistance(c) : dist;
            std::string type = "neutral";
            bool const isFocus = (masterSelected && masterSelected == c);

            if (isFocus)
            {
                type = "focus_target";
            }
            else if (c->IsDead())
            {
                if (!c->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE))
                    continue;

                bool canLoot = (c->GetLootRecipient() == bot) || c->IsTappedBy(bot);
                if (!canLoot)
                {
                    if (Player* recip = c->GetLootRecipient())
                    {
                        if (bot->GetGroup() && bot->GetGroup() == recip->GetGroup())
                            canLoot = true;
                    }
                }
                if (!canLoot)
                    continue;

                type = "dead_lootable";
            }
            else if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_QUESTGIVER))
            {
                type = "questgiver";
            }
            else if (c->IsInCombat() && (c->GetVictim() == bot || (sameMapMaster && c->GetVictim() == master)))
            {
                type = "threat";
            }
            else if (bot->IsValidAttackTarget(c))
            {
                type = c->IsInCombat() ? "threat" : "hostile";
            }
            else if (c->IsFriendlyTo(bot))
            {
                type = "friendly";
            }

            bool const isQuestTarget = !questSources.creatureEntries.empty() &&
                                       questSources.creatureEntries.count(c->GetEntry()) > 0;
            if (isQuestTarget && !isFocus && type != "threat" && type != "dead_lootable" && type != "questgiver")
                type = "quest_target";

            if (!isFocus && candidates.size() > 8 && type == "neutral" && c->IsCivilian() && dMaster > 10.0f)
                continue;

            if (!bot->IsWithinLOSInMap(c))
                continue;

            EntityCandidate candidate;
            candidate.guid = c->GetObjectGuid().GetCounter();
            std::string cName = SafeName(c);
            if (isQuestTarget)
                cName += cName.empty() ? "[Quest]" : " [Quest]";
            candidate.name = std::move(cName);
            candidate.type = type;
            candidate.distance = std::isfinite(dist) ? dist : 0.0f;
            candidate.distToMaster = std::isfinite(dMaster) ? dMaster : candidate.distance;
            candidate.x = c->GetPositionX();
            candidate.y = c->GetPositionY();
            candidate.z = c->GetPositionZ();
            candidate.levelDiff = static_cast<int32>(c->GetLevel()) - static_cast<int32>(bot->GetLevel());
            candidate.elite = c->IsElite();
            candidate.focus = isFocus;
            candidate.questTarget = isQuestTarget;
            candidates.push_back(std::move(candidate));
        }

        std::list<GameObject*> objects;
        RangeGameObjectCheck goCheck{ bot, scanDist };
        MaNGOS::GameObjectListSearcher<RangeGameObjectCheck> goSearcher(objects, goCheck);
        Cell::VisitGridObjects(bot, goSearcher, scanDist);

        for (GameObject* go : objects)
        {
            if (!go || !go->IsInWorld() || !bot->IsWithinLOSInMap(go))
                continue;

            float const dist = bot->GetDistance(go);
            float const dMaster = sameMapMaster ? master->GetDistance(go) : dist;
            bool const isQuestTarget = !questSources.goEntries.empty() &&
                                       questSources.goEntries.count(go->GetEntry()) > 0;
            EntityCandidate candidate;
            candidate.guid = go->GetObjectGuid().GetCounter();
            std::string goName = SafeName(go);
            if (isQuestTarget)
                goName += goName.empty() ? "[Quest]" : " [Quest]";
            candidate.name = std::move(goName);
            candidate.type = "object";
            if (go->GetGoType() == GAMEOBJECT_TYPE_QUESTGIVER)
                candidate.type = "quest_object";
            else if (isQuestTarget)
                candidate.type = "quest_target";
            else if (go->GetGoType() == GAMEOBJECT_TYPE_CHEST)
                candidate.type = "chest";
            candidate.distance = std::isfinite(dist) ? dist : 0.0f;
            candidate.distToMaster = std::isfinite(dMaster) ? dMaster : candidate.distance;
            candidate.x = go->GetPositionX();
            candidate.y = go->GetPositionY();
            candidate.z = go->GetPositionZ();
            candidate.questTarget = isQuestTarget;
            candidates.push_back(std::move(candidate));
        }

        for (auto const& ref : bot->GetMap()->GetPlayers())
        {
            Player* p = ref.getSource();
            if (!p || p == bot || p == master || !p->IsInWorld() || !bot->IsWithinDistInMap(p, scanDist))
                continue;

            if (sAzerothFriendConfig && sAzerothFriendConfig->snapshotLineOfSight && !bot->IsWithinLOSInMap(p))
                continue;

            float const dist = bot->GetDistance(p);
            float const dMaster = sameMapMaster ? master->GetDistance(p) : dist;
            std::string type = "friendly_bot";
            bool const isFocus = (masterSelected && masterSelected == p);

            if (isFocus)
            {
                type = "focus_target";
            }
            else if (bot->IsInSameGroupWith(p))
            {
                type = "party_bot";
            }
            else if (bot->IsValidAttackTarget(p))
            {
                type = "enemy_player";
            }
            else if (p->IsFriendlyTo(bot))
            {
                type = "friendly_bot";
            }

            if (!isFocus && candidates.size() > 8 && type == "friendly_bot" && dMaster > 15.0f)
                continue;

            EntityCandidate candidate;
            candidate.guid = p->GetObjectGuid().GetCounter();
            candidate.name = SafeName(p);
            candidate.type = type;
            candidate.distance = std::isfinite(dist) ? dist : 0.0f;
            candidate.distToMaster = std::isfinite(dMaster) ? dMaster : candidate.distance;
            candidate.x = p->GetPositionX();
            candidate.y = p->GetPositionY();
            candidate.z = p->GetPositionZ();
            candidate.levelDiff = static_cast<int32>(p->GetLevel()) - static_cast<int32>(bot->GetLevel());
            candidate.focus = isFocus;
            candidates.push_back(std::move(candidate));
        }

        std::sort(candidates.begin(), candidates.end(), [](EntityCandidate const& a, EntityCandidate const& b)
        {
            auto weight = [](std::string const& type)
            {
                if (type == "focus_target") return 0;
                if (type == "threat") return 1;
                if (type == "party_bot") return 2;
                if (type == "questgiver" || type == "quest_object" || type == "quest_target") return 3;
                if (type == "dead_lootable") return 4;
                if (type == "hostile" || type == "enemy_player") return 5;
                if (type == "friendly_bot") return 6;
                return 7;
            };
            int const wa = weight(a.type);
            int const wb = weight(b.type);
            if (wa != wb)
                return wa < wb;
            return a.distToMaster < b.distToMaster;
        });

        return candidates;
    }

    std::string RenderNearbyJson(std::vector<EntityCandidate> const& candidates, uint32 maxEntities)
    {
        std::ostringstream ss;
        ss << "[";
        uint32 count = 0;
        for (size_t i = 0; i < candidates.size() && count < maxEntities; ++i)
        {
            if (count > 0)
                ss << ",";
            ss << RenderCandidate(candidates[i]);
            ++count;
        }
        ss << "]";
        return ss.str();
    }

    std::string JoinJsonObjects(std::vector<std::string> const& parts)
    {
        std::string joined = "{";
        bool first = true;
        for (std::string const& part : parts)
        {
            std::string body = part;
            if (!body.empty() && body.front() == '{')
                body.erase(body.begin());
            if (!body.empty() && body.back() == '}')
                body.pop_back();
            if (body.empty())
                continue;
            if (!first)
                joined += ",";
            joined += body;
            first = false;
        }
        joined += "}";
        return joined;
    }

    std::string DoubleQuote(std::string const& value)
    {
        return "\"" + AzerothFriendShared::EscapeJsonString(value) + "\"";
    }
}

struct AzerothFriendEnvironment::TickCache
{
    bool hasCandidates = false;
    std::vector<EntityCandidate> candidates;
    bool hasProfessionObjects = false;
    std::vector<AzerothFriendBotController::NearbyProfessionObject> professionObjects;
    bool hasVitals = false;
    std::string vitalsJson;
    bool hasSurroundings = false;
    std::string surroundingsJson;
    bool hasOwner = false;
    std::string ownerJson;
    bool hasSelfContext = false;
    std::string selfContext;
    bool hasCapabilities = false;
    std::string capabilitiesJson;

    std::vector<EntityCandidate> const& GetCandidates(Player* bot, Player* master)
    {
        if (!hasCandidates)
        {
            candidates = CollectNearbyCandidates(bot, master);
            hasCandidates = true;
        }
        return candidates;
    }

    std::vector<AzerothFriendBotController::NearbyProfessionObject> const& GetProfessionObjects(Player* bot, float radius)
    {
        if (!hasProfessionObjects)
        {
            professionObjects = AzerothFriendBotController::CollectNearbyProfessionObjects(bot, radius);
            hasProfessionObjects = true;
        }
        return professionObjects;
    }
};

std::string AzerothFriendEnvironment::BuildSurroundingsJsonCached(Player* bot, TickCache* cache) const
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap())
            return "{}";

        if (cache && cache->hasSurroundings)
            return cache->surroundingsJson;

        Player* master = FindMaster(bot);
        uint32 const zoneId = bot->GetZoneId();
        uint32 const areaId = bot->GetAreaId();
        AreaEntry const* zoneEntry = AreaEntry::GetById(zoneId);
        AreaEntry const* areaEntry = AreaEntry::GetById(areaId);
        char const* zp = zoneEntry ? zoneEntry->Name : nullptr;
        char const* ap = areaEntry ? areaEntry->Name : nullptr;
        std::string const zoneName = zp ? zp : "";
        std::string const areaName = ap ? ap : "";

        char const* mapNamePtr = bot->GetMap()->GetMapName();
        std::string const mapName = mapNamePtr ? mapNamePtr : "";
        bool const isDead = bot->IsDead();
        bool const isGhost = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST);
        bool const isCasting = bot->IsNonMeleeSpellCasted(false);
        bool const isResting = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
        bool const isOutdoors = (bot->GetMap() && bot->GetMap()->GetTerrain())
            ? bot->GetMap()->GetTerrain()->IsOutdoors(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ())
            : true;
        uint32 const threatCount = uint32(bot->GetAttackers().size());

        std::vector<EntityCandidate> localCandidates;
        std::vector<EntityCandidate> const& candidates = cache
            ? cache->GetCandidates(bot, master)
            : (localCandidates = CollectNearbyCandidates(bot, master));

        std::ostringstream ss;
        ss << "{"
           << "\"map_id\":" << bot->GetMapId() << ","
           << "\"map_name\":" << DoubleQuote(mapName) << ","
           << "\"zone_name\":" << DoubleQuote(zoneName) << ","
           << "\"area_name\":" << DoubleQuote(areaName) << ","
           << "\"is_outdoors\":" << (isOutdoors ? "true" : "false") << ","
           << "\"in_inn\":" << (isResting ? "true" : "false") << ","
           << "\"is_resting\":" << (isResting ? "true" : "false") << ","
           << "\"is_swimming\":" << (bot->IsInWater() ? "true" : "false") << ","
           << "\"is_underwater\":" << (bot->IsUnderwater() ? "true" : "false") << ","
           << "\"is_mounted\":" << (bot->IsMounted() ? "true" : "false") << ","
           << "\"in_combat\":" << (bot->IsInCombat() ? "true" : "false") << ","
           << "\"is_dead\":" << (isDead ? "true" : "false") << ","
           << "\"is_ghost\":" << (isGhost ? "true" : "false") << ","
           << "\"is_casting\":" << (isCasting ? "true" : "false") << ","
           << "\"threat_count\":" << threatCount << ","
           << "\"crowd_count\":" << candidates.size() << ","
           << "\"nearby\":" << RenderNearbyJson(candidates, sAzerothFriendConfig ? sAzerothFriendConfig->GetThinkingProfile().maxVisibleEntities : 16) << ",";

        ss << "\"active_quests\":" << AzerothFriendBotController::BuildBoundedActiveQuestsJson(
            bot, sAzerothFriendConfig ? sAzerothFriendConfig->GetThinkingProfile().maxQuests : 6);

        float const profScanRadius = sAzerothFriendConfig ? std::max(0.0f, sAzerothFriendConfig->scanRadius) : 30.0f;
        std::vector<AzerothFriendBotController::NearbyProfessionObject> localProfObjects;
        std::vector<AzerothFriendBotController::NearbyProfessionObject> const& profObjects = cache
            ? cache->GetProfessionObjects(bot, profScanRadius)
            : (localProfObjects = AzerothFriendBotController::CollectNearbyProfessionObjects(bot, profScanRadius));
        if (!profObjects.empty())
        {
            size_t const maxProfObjects = std::min<size_t>(profObjects.size(), 12);
            ss << ",\"profession_objects\":[";
            for (size_t i = 0; i < maxProfObjects; ++i)
            {
                auto const& po = profObjects[i];
                if (i > 0)
                    ss << ",";
                ss << "{"
                   << "\"guid\":" << po.guid << ","
                   << "\"entry\":" << po.entry << ","
                   << "\"name\":" << DoubleQuote(po.name) << ","
                   << "\"kind\":" << DoubleQuote(po.kind) << ","
                   << "\"skill_id\":" << po.skillId << ","
                   << "\"req_skill\":" << po.reqSkill << ","
                   << "\"bot_skill\":" << po.botSkill << ","
                   << "\"can_gather\":" << (po.canGather ? "true" : "false") << ","
                   << "\"focus_id\":" << po.spellFocusId << ","
                   << "\"focus_name\":" << DoubleQuote(po.spellFocusName) << ","
                   << "\"dist\":" << Round1(po.distance) << ","
                   << "\"x\":" << Round1(po.x) << ","
                   << "\"y\":" << Round1(po.y) << ","
                   << "\"z\":" << Round1(po.z)
                   << "}";
            }
            ss << "]";
        }
        std::string const tacticalJson = sAFTacticalFeedback->BuildTacticalJson(bot);
        if (!tacticalJson.empty() && tacticalJson != "{}")
            ss << ",\"tactical\":" << tacticalJson;
        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord control;
            if (sAFLiveState->GetBotControl(bot->GetObjectGuid().GetCounter(), control) &&
                control.enabled && control.masterGuid != 0)
            {
                std::string const navJson = AzerothFriendNavHops::BuildPlannerNavJson(
                    bot->GetObjectGuid().GetCounter(),
                    control.controlRevision,
                    bot->GetMapId(),
                    bot->GetMap()->GetInstanceId());
                if (!navJson.empty() && navJson != "{}")
                    ss << ",\"nav\":" << navJson;
            }
        }
        ss << "}";
        if (cache)
        {
            cache->surroundingsJson = ss.str();
            cache->hasSurroundings = true;
            return cache->surroundingsJson;
        }
        return ss.str();
}

std::string AzerothFriendEnvironment::BuildVitalsJson(Player* bot, uint32 /*controlRevision*/) const
{
    if (!bot || !bot->IsInWorld() || !bot->GetMap())
        return "{}";

    char const* mapNamePtr = bot->GetMap()->GetMapName();
    std::string const mapName = mapNamePtr ? mapNamePtr : "";
    bool const isDead = bot->IsDead();
    bool const isGhost = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST);
    bool const isCasting = bot->IsNonMeleeSpellCasted(false);
    AzerothFriend::TacticalSignals tacticalSig;
    bool const hasTactical = sAFTacticalFeedback->GetSignalsSnapshot(bot, tacticalSig);
    bool const isMounted = hasTactical ? tacticalSig.isMounted : bot->IsMounted();
    bool const isSeated = hasTactical ? tacticalSig.isSeated : (bot->GetStandState() == UNIT_STAND_STATE_SIT);
    bool const isEatingOrDrinking = hasTactical ? tacticalSig.isEatingOrDrinking : false;
    uint16 const threatCount = hasTactical ? tacticalSig.threatCount : static_cast<uint16>(std::min<size_t>(bot->GetAttackers().size(), 0xFFFFu));
    uint16 const harmfulDebuffCount = hasTactical ? tacticalSig.harmfulDebuffCount : 0;
    bool const hasDispellableDebuff = hasTactical ? tacticalSig.hasDispellableDebuff : false;

    std::ostringstream ss;
    ss << "{";
    ss << "\"race\":" << uint32(bot->GetRace()) << ","
       << "\"class\":" << uint32(bot->GetClass()) << ","
       << "\"level\":" << uint32(bot->GetLevel()) << ","
       << "\"health_pct\":" << uint32(bot->GetHealthPercent()) << ","
       << "\"power_pct\":" << uint32(bot->GetPowerPercent(bot->GetPowerType())) << ","
       << "\"map_id\":" << bot->GetMapId() << ","
       << "\"map_name\":" << DoubleQuote(mapName) << ","
       << "\"zone_id\":" << bot->GetZoneId() << ","
       << "\"area_id\":" << bot->GetAreaId() << ","
       << "\"pos_x\":" << Round1(bot->GetPositionX()) << ","
       << "\"pos_y\":" << Round1(bot->GetPositionY()) << ","
       << "\"pos_z\":" << Round1(bot->GetPositionZ()) << ","
       << "\"orientation\":" << Round2(bot->GetOrientation()) << ","
       << "\"in_combat\":" << (bot->IsInCombat() ? "true" : "false") << ","
       << "\"is_dead\":" << (isDead ? "true" : "false") << ","
       << "\"is_ghost\":" << (isGhost ? "true" : "false") << ","
       << "\"is_casting\":" << (isCasting ? "true" : "false") << ","
       << "\"is_mounted\":" << (isMounted ? "true" : "false") << ","
       << "\"is_seated\":" << (isSeated ? "true" : "false") << ","
       << "\"is_eating_or_drinking\":" << (isEatingOrDrinking ? "true" : "false") << ","
       << "\"threat_count\":" << threatCount << ","
       << "\"harmful_debuff_count\":" << harmfulDebuffCount << ","
       << "\"has_dispellable_debuff\":" << (hasDispellableDebuff ? "true" : "false") << ",";

    Unit* target = bot->GetSelectedUnit();
    if (target && target->IsInWorld())
    {
        ss << "\"target\":{"
           << "\"guid\":" << target->GetObjectGuid().GetCounter() << ","
           << "\"name\":" << DoubleQuote(SafeName(target)) << ","
           << "\"hp_pct\":" << uint32(target->GetHealthPercent()) << ","
           << "\"level_diff\":" << (int32(target->GetLevel()) - int32(bot->GetLevel())) << ","
           << "\"is_enemy\":" << (bot->IsValidAttackTarget(target) ? "true" : "false")
           << "}";
    }
    else
    {
        ss << "\"target\":null";
    }

    Player* trader = bot->GetTrader();
    TradeData* pTrade = bot->GetTradeData();
    if (trader && pTrade)
    {
        ss << ",\"trade\":{"
           << "\"active\":true,"
           << "\"trader_guid\":" << trader->GetObjectGuid().GetCounter() << ","
           << "\"trader_name\":" << DoubleQuote(SafeName(trader)) << ","
           << "\"gold\":" << pTrade->GetMoney()
           << "}";
    }
    else
    {
        ss << ",\"trade\":null";
    }

    ss << "}";
    return ss.str();
}

std::string AzerothFriendEnvironment::BuildOwnerJson(Player* bot) const
{
    if (!bot || !bot->IsInWorld() || !bot->GetMap())
        return "{}";

    Player* master = FindMaster(bot);
    if (!master || !master->IsInWorld() || !master->GetMap())
        return "{}";

    bool const sameMap = bot->IsInMap(master);
    Unit* masterTarget = master->GetSelectedUnit();
    std::string targetName = (masterTarget && masterTarget->IsInWorld()) ? SafeName(masterTarget) : "";
    uint32 targetHpPct = (masterTarget && masterTarget->IsInWorld()) ? uint32(masterTarget->GetHealthPercent()) : 0;
    bool targetIsEnemy = (masterTarget && masterTarget->IsInWorld() && master->IsInMap(masterTarget))
        ? master->IsValidAttackTarget(masterTarget)
        : false;
    bool isCasting = master->IsNonMeleeSpellCasted(false);
    float const masterDist = sameMap ? Round1(bot->GetDistance(master)) : 0.0f;

    std::ostringstream ss;
    ss << "{"
       << "\"guid\":" << master->GetObjectGuid().GetCounter() << ","
       << "\"name\":" << DoubleQuote(SafeName(master)) << ","
       << "\"dist\":" << masterDist << ","
       << "\"hp_pct\":" << uint32(master->GetHealthPercent()) << ","
       << "\"in_combat\":" << (master->IsInCombat() ? "true" : "false") << ","
       << "\"is_casting\":" << (isCasting ? "true" : "false") << ","
       << "\"target_name\":" << DoubleQuote(targetName) << ","
       << "\"target_hp_pct\":" << targetHpPct << ","
       << "\"target_is_enemy\":" << (targetIsEnemy ? "true" : "false")
       << "}";
    return ss.str();
}

std::string AzerothFriendEnvironment::BuildSurroundingsJson(Player* bot) const
{
    return BuildSurroundingsJsonCached(bot, nullptr);
}

std::string AzerothFriendEnvironment::BuildCapabilitiesJson(Player* bot, uint32 /*controlRevision*/) const
{
    if (!bot || !bot->IsInWorld() || !sAzerothFriendConfig || !sAzerothFriendConfig->selfContextEnable)
        return "{}";

    std::ostringstream ss;
    ss << "{\"self_context\":" << AzerothFriendBotController::CollectSelfContext(bot) << "}";
    return ss.str();
}

std::string AzerothFriendEnvironment::BuildLightEnvironmentJsonCached(Player* bot, TickCache* cache)
{
    if (!bot || !bot->IsInWorld() || !bot->GetMap())
        return "{}";

    std::string vitals;
    if (cache && cache->hasVitals)
        vitals = cache->vitalsJson;
    else
    {
        vitals = BuildVitalsJson(bot, 0);
        if (cache)
        {
            cache->vitalsJson = vitals;
            cache->hasVitals = true;
        }
    }

    std::string surroundings = BuildSurroundingsJsonCached(bot, cache);

    std::vector<std::string> parts = {
        std::move(vitals),
        std::move(surroundings),
    };

    std::string ownerJson;
    if (cache && cache->hasOwner)
        ownerJson = cache->ownerJson;
    else
    {
        ownerJson = BuildOwnerJson(bot);
        if (cache)
        {
            cache->ownerJson = ownerJson;
            cache->hasOwner = true;
        }
    }
    if (ownerJson != "{}")
        parts.push_back("{\"master\":" + ownerJson + "}");
    else
        parts.push_back("{\"master\":null}");

    if (sAzerothFriendConfig && sAzerothFriendConfig->selfContextEnable)
    {
        if (cache)
        {
            if (!cache->hasCapabilities)
            {
                if (!cache->hasSelfContext)
                {
                    cache->selfContext = AzerothFriendBotController::CollectSelfContext(bot);
                    cache->hasSelfContext = true;
                }
                cache->capabilitiesJson = "{\"self_context\":" + cache->selfContext + "}";
                cache->hasCapabilities = true;
            }
            parts.push_back(cache->capabilitiesJson);
        }
        else
        {
            parts.push_back(BuildCapabilitiesJson(bot, 0));
        }
    }

    return JoinJsonObjects(parts);
}

std::string AzerothFriendEnvironment::BuildLightEnvironmentJson(Player* bot)
{
    return BuildLightEnvironmentJsonCached(bot, nullptr);
}

void AzerothFriendEnvironment::PublishLiveState(Player* bot)
{
    PublishLiveStateCached(bot, nullptr);
}

void AzerothFriendEnvironment::PublishLiveStateCached(Player* bot, TickCache* cache)
{
    if (!sAFLiveState)
        return;

    auto const bridge = sAFLiveState->GetStatus();
    if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bridge.bridgeAuthorized)
        return;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    if (!sAFLiveState->IsBotBridgeEnabled(botGuid))
        return;

    auto& state = _botStates[botGuid];
    time_t const now = time(nullptr);
    bool const fullRefresh = state.lastPublishSession != bridge.sessionId ||
                             state.lastRefreshRequest != bridge.refreshesRequested;
    state.lastPublishSession = bridge.sessionId;
    state.lastRefreshRequest = bridge.refreshesRequested;

    AzerothFriend::BotControlRecord control;
    bool const haveControl = sAFLiveState->GetBotControl(botGuid, control);
    uint32 const revision = haveControl ? control.controlRevision : 0;

    if (cache)
    {
        if (!cache->hasVitals)
        {
            cache->vitalsJson = BuildVitalsJson(bot, revision);
            cache->hasVitals = true;
        }
        if (!cache->hasOwner)
        {
            cache->ownerJson = BuildOwnerJson(bot);
            cache->hasOwner = true;
        }
        sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Vitals, cache->vitalsJson);
        sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Surroundings, BuildSurroundingsJsonCached(bot, cache));
        sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Owner, cache->ownerJson);
    }
    else
    {
        sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Vitals, BuildVitalsJson(bot, revision));
        sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Surroundings, BuildSurroundingsJson(bot));
        sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Owner, BuildOwnerJson(bot));
    }

    auto const postureState = (haveControl && sAFPostureSelector)
        ? sAFPostureSelector->GetCurrentDisplayState(botGuid, control.actionMode)
        : AzerothFriend::PostureDecision{};
    bool const controlChanged = haveControl &&
        (state.lastPublishedRevision != revision || now - state.lastControlPublishTime >= 10 ||
         postureState.effectiveMode != state.lastPublishedEffectiveMode ||
         postureState.modeReason != state.lastPublishedModeReason);
    if (haveControl && (fullRefresh || controlChanged || state.lastControlPublishTime == 0))
    {
        std::ostringstream controlJson;
        controlJson << "{"
                    << "\"control_revision\":" << control.controlRevision << ","
                    << "\"bridge_enabled\":" << (control.bridgeEnabled ? "true" : "false") << ","
                    << "\"autonomy_enabled\":" << (control.autonomyEnabled ? "true" : "false") << ","
                    << "\"memory_summary\":" << DoubleQuote(sAFLiveState->GetMemorySummary(botGuid)) << ","
                    << "\"action_mode\":" << DoubleQuote(postureState.configuredMode) << ","
                    << "\"effective_mode\":" << DoubleQuote(postureState.effectiveMode) << ","
                    << "\"mode_reason\":" << DoubleQuote(postureState.modeReason) << ","
                    << "\"mode\":" << DoubleQuote(control.mode)
                    << "}";
        sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Control, controlJson.str());
        state.lastPublishedRevision = revision;
        state.lastPublishedEffectiveMode = postureState.effectiveMode;
        state.lastPublishedModeReason = postureState.modeReason;
        state.lastControlPublishTime = now;
    }

    if (fullRefresh || now - state.lastCapabilityPublishTime >= 30)
    {
        std::string capabilities;
        if (cache && sAzerothFriendConfig && sAzerothFriendConfig->selfContextEnable)
        {
            if (!cache->hasCapabilities)
            {
                if (!cache->hasSelfContext)
                {
                    cache->selfContext = AzerothFriendBotController::CollectSelfContext(bot);
                    cache->hasSelfContext = true;
                }
                cache->capabilitiesJson = "{\"self_context\":" + cache->selfContext + "}";
                cache->hasCapabilities = true;
            }
            capabilities = cache->capabilitiesJson;
        }
        else
        {
            capabilities = BuildCapabilitiesJson(bot, revision);
        }
        if (capabilities != "{}" && !capabilities.empty() && capabilities.back() == '}')
        {
            capabilities.pop_back();
            capabilities += ",\"revision\":" + std::to_string(revision) + "}";
            sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Capabilities, capabilities);
        }
        state.lastCapabilityPublishTime = now;
    }

    if (sAFDispatcher)
    {
        uint64 const outcomeSince = fullRefresh ? 0 : state.lastOutcomeSeq;
        AFActionEventPage const outcomePage = sAFDispatcher->GetBotEvents(botGuid, outcomeSince, 32);
        if (fullRefresh || !outcomePage.events.empty() || outcomePage.dropped)
        {
            sAFLiveState->PublishSection(
                botGuid, revision, AzerothFriend::LiveSection::Outcomes,
                sAFDispatcher->GetBotEventsJson(botGuid, outcomeSince, 32));
            state.lastOutcomeSeq = outcomePage.nextSeq;
        }
    }
}

namespace
{
std::string DoubleQuoteJson(std::string const& s)
{
    return "\"" + AzerothFriendShared::EscapeJsonString(s) + "\"";
}

std::string BuildFriendGoalJson(Player* bot, AzerothFriend::BotControlRecord const& control)
{
    if (!bot)
        return "{}";

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    std::string const memorySummary = sAFLiveState ? sAFLiveState->GetMemorySummary(botGuid) : "";
    std::ostringstream data;
    data << "{\"bot\":" << DoubleQuoteJson(SafeName(bot))
         << ",\"enabled\":" << (control.autonomyEnabled ? "true" : "false")
         << ",\"autonomy_enabled\":" << (control.autonomyEnabled ? "true" : "false")
         << ",\"status\":" << DoubleQuoteJson(control.goalStatus)
         << ",\"memory_summary\":" << DoubleQuoteJson(memorySummary)
         << ",\"suggested_actions\":" << DoubleQuoteJson(control.suggestedActions)
         << ",\"action_summary\":" << DoubleQuoteJson(control.actionSummary)
         << "}";
    return data.str();
}
} // namespace

void AzerothFriendEnvironment::BroadcastGoalTelemetry(Player* bot, Player* targetPlayer)
{
    if (!bot || !bot->IsInWorld() || !targetPlayer || !targetPlayer->IsInWorld() ||
        !sAzerothFriendConfig || !sAzerothFriendConfig->enable || !sAFLiveState)
        return;

    std::string denyReason;
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(targetPlayer, bot, denyReason))
        return;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    AzerothFriend::BotControlRecord control;
    if (!sAFLiveState->GetBotControl(botGuid, control))
        return;

    AzerothFriendShared::SendTelemetry(bot, "FRIEND_GOAL", BuildFriendGoalJson(bot, control), targetPlayer);
}

void AzerothFriendEnvironment::BroadcastNativeSuggestions(Player* bot, Player* owner, std::string const& scope)
{
    if (!bot || !bot->IsInWorld() || !owner || !owner->IsInWorld() || !sAFLiveState || !sAFPostureSelector)
        return;

    std::string reason;
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, reason))
        return;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    uint32 const ownerGuid = owner->GetObjectGuid().GetCounter();
    std::string const botName = SafeName(bot);
    std::string const ownerName = SafeName(owner);
    AzerothFriend::BotControlRecord control;
    if (!sAFLiveState->GetBotControl(botGuid, control) || control.masterGuid != ownerGuid)
    {
        control = AzerothFriend::BotControlRecord{};
        control.botGuid = botGuid;
        control.botName = botName;
        control.masterGuid = ownerGuid;
        control.enabled = true;
    }

    uint32 activeQuestId = 0;
    bool activeQuestComplete = false;
    for (auto const& pair : bot->GetQuestStatusMap())
    {
        if (pair.second.m_rewarded)
            continue;
        if (pair.second.m_status == QUEST_STATUS_COMPLETE)
        {
            activeQuestId = pair.first;
            activeQuestComplete = true;
            break;
        }
        if (pair.second.m_status == QUEST_STATUS_INCOMPLETE && activeQuestId == 0)
            activeQuestId = pair.first;
    }

    AreaEntry const* zoneEntry = AreaEntry::GetById(bot->GetZoneId());
    std::string const zoneName = (zoneEntry && zoneEntry->Name) ? zoneEntry->Name : "";

    std::string suggestedAction;
    std::string shortGoal;
    if (!bot->IsAlive())
    {
        suggestedAction = "release";
        shortGoal = "Recover and return to body";
    }
    else if (bot->IsInCombat())
    {
        suggestedAction = "attack";
        shortGoal = "Defeat current hostile target";
    }
    else if (bot->GetHealth() * 2u < bot->GetMaxHealth())
    {
        suggestedAction = "eat_drink";
        shortGoal = "Recover health and mana before continuing";
    }
    else if (sAFPostureSelector->GetCurrentDisplayState(botGuid, control.actionMode).effectiveMode == "idle")
    {
        suggestedAction = "follow";
        shortGoal = "Rejoin owner and resume formation";
    }
    else if (activeQuestId != 0)
    {
        suggestedAction = "quest_do " + std::to_string(activeQuestId);
        shortGoal = (activeQuestComplete ? "Turn in completed quest #" : "Progress quest #") + std::to_string(activeQuestId);
    }
    else
    {
        suggestedAction = "follow";
        shortGoal = "Escort owner and clear nearby threats";
    }

    std::string const longGoal = activeQuestId != 0
        ? ("Complete active quests" + (zoneName.empty() ? std::string() : (" in " + zoneName)))
        : ("Adventure and level up with " + ownerName + (zoneName.empty() ? std::string() : (" in " + zoneName)));

    if (scope == "short" || scope == "both")
    {
        control.currentGoal = shortGoal;
        control.goalStatus = "active";
    }
    if (scope == "long" || scope == "both")
        control.longTermGoal = longGoal;
    if (scope == "actions" || scope == "both")
        control.suggestedActions = suggestedAction;

    control.actionSummary.clear();
    if (scope == "both" || scope == "short")
        control.actionSummary = "Short term: " + control.currentGoal;
    if (scope == "both" || scope == "long")
    {
        if (!control.actionSummary.empty())
            control.actionSummary += "\n";
        control.actionSummary += "Long term: " + control.longTermGoal;
    }
    if (scope == "actions")
        control.actionSummary = "Action: " + suggestedAction + " (" + shortGoal + ")";

    if (control.botGuid)
    {
        if (scope == "short" || scope == "long" || scope == "both")
        {
            std::string const shortEsc = AzerothFriendShared::EscapeSqlString(control.currentGoal);
            std::string const longEsc = AzerothFriendShared::EscapeSqlString(control.longTermGoal);
            std::string const statusEsc = AzerothFriendShared::EscapeSqlString(control.goalStatus.empty() ? "active" : control.goalStatus);
            ++control.controlRevision;
            CharacterDatabase.PExecute(
                "UPDATE azeroth_friend_bots SET current_goal='%s', long_term_goal='%s', goal_status='%s', "
                "control_revision=%u WHERE bot_guid=%u AND master_guid=%u",
                shortEsc.c_str(), longEsc.c_str(), statusEsc.c_str(),
                control.controlRevision, control.botGuid, control.masterGuid);
        }
        std::string const actions = AzerothFriendShared::EscapeSqlString(control.suggestedActions);
        std::string const summary = AzerothFriendShared::EscapeSqlString(control.actionSummary);
        CharacterDatabase.PExecute(
            "INSERT INTO azeroth_friend_suggestion_result "
            "(bot_guid,owner_guid,control_revision,suggested_actions,action_summary) "
            "SELECT bot_guid,master_guid,control_revision,'%s','%s' FROM azeroth_friend_bots "
            "WHERE bot_guid=%u AND master_guid=%u AND control_revision=%u "
            "ON DUPLICATE KEY UPDATE owner_guid=VALUES(owner_guid),control_revision=VALUES(control_revision),"
            "suggested_actions=VALUES(suggested_actions),action_summary=VALUES(action_summary)",
            actions.c_str(), summary.c_str(), control.botGuid, control.masterGuid, control.controlRevision);
        sAFLiveState->UpsertBotControl(control);
    }
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_GOAL", BuildFriendGoalJson(bot, control), owner);
    if (WorldSession* session = owner->GetSession())
    {
        if (!session->IsHeadless() && session->HasNetworkTransport())
        {
            std::string const notifyText = Utf8Truncate(
                SanitizeUTF8(control.actionSummary.empty() ? suggestedAction : control.actionSummary), 900);
            session->SendNotification("%s", notifyText.c_str());
        }
    }
}

void AzerothFriendEnvironment::ClearBot(uint32 botGuid)
{
    _botStates.erase(botGuid);
    sAFTacticalFeedback->ClearBot(botGuid);
}

void AzerothFriendEnvironment::UpdateBotEnvironment(Player* bot, Player* verifiedOwner)
{
    if (!bot || !bot->IsInWorld() || !bot->GetMap() || !sAzerothFriendConfig || !sAzerothFriendConfig->enable)
        return;

    sAFTacticalFeedback->UpdateBotTacticalSignals(bot, verifiedOwner);

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto& state = _botStates[botGuid];
    std::string const botName = SanitizeUTF8(SafeName(bot));

    if (verifiedOwner && verifiedOwner->IsInWorld())
    {
        AzerothFriend::BotControlRecord control;
        if (sAFLiveState && sAFLiveState->GetBotControl(botGuid, control))
        {
            if (sAFPostureSelector)
                sAFPostureSelector->EvaluateAndApplyWorldTick(bot, verifiedOwner, control, sWorld.GetGameTime());
            if (control.enabled && control.autonomyEnabled && control.masterGuid == verifiedOwner->GetObjectGuid().GetCounter())
                AzerothFriendNavHops::RefreshForBot(bot, verifiedOwner, control.controlRevision);
            uint32 const ownerGuid = verifiedOwner->GetObjectGuid().GetCounter();
            if (!state.hasPublishedGoal ||
                state.lastGoalControlRevision != control.controlRevision ||
                state.lastGoalOwnerGuid != ownerGuid)
            {
                state.hasPublishedGoal = true;
                state.lastGoalControlRevision = control.controlRevision;
                state.lastGoalOwnerGuid = ownerGuid;
                BroadcastGoalTelemetry(bot, verifiedOwner);
            }
        }

        if (WorldSession* ownerSession = verifiedOwner->GetSession())
        {
            if (!ownerSession->IsHeadless() && ownerSession->HasNetworkTransport())
            {
                time_t const notifyNow = time(nullptr);
                if (notifyNow - state.lastMaintenanceCheckTime >= 5)
                {
                    state.lastMaintenanceCheckTime = notifyNow;

                    for (auto const& qPair : bot->GetQuestStatusMap())
                    {
                        uint32 const questId = qPair.first;
                        bool const isComplete = !qPair.second.m_rewarded &&
                                                qPair.second.m_status == QUEST_STATUS_COMPLETE;
                        if (!state.seededCompletedQuests)
                        {
                            if (isComplete)
                                state.notifiedCompletedQuests.insert(questId);
                            continue;
                        }
                        if (isComplete)
                        {
                            if (state.notifiedCompletedQuests.insert(questId).second)
                            {
                                Quest const* q = sObjectMgr.GetQuestTemplate(questId);
                                std::string const title = Utf8Truncate(
                                    SanitizeUTF8(q ? q->GetTitle() : ("Quest #" + std::to_string(questId))), 512);
                                ownerSession->SendNotification("%s completed objectives for: %s",
                                                               botName.c_str(), title.c_str());
                            }
                        }
                        else
                        {
                            state.notifiedCompletedQuests.erase(questId);
                        }
                    }
                    state.seededCompletedQuests = true;

                    uint8 lowestDur = 100;
                    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
                    {
                        Item* eq = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
                        if (!eq)
                            continue;
                        uint32 const maxDur = eq->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
                        if (maxDur == 0)
                            continue;
                        uint32 const curDur = eq->GetUInt32Value(ITEM_FIELD_DURABILITY);
                        uint8 const pct = static_cast<uint8>((curDur * 100ULL) / maxDur);
                        lowestDur = std::min(lowestDur, pct);
                    }
                    if (lowestDur <= 20 && notifyNow - state.lastLowDurabilityNotifyTime >= 180)
                    {
                        state.lastLowDurabilityNotifyTime = notifyNow;
                        ownerSession->SendNotification("%s: gear durability is critically low (%u%%).",
                                                       botName.c_str(), uint32(lowestDur));
                    }

                    uint32 freeSlots = 0;
                    for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
                    {
                        if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                            ++freeSlots;
                    }
                    for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
                    {
                        Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
                        if (Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr)
                            freeSlots += bag->GetFreeSlots();
                    }
                    if (freeSlots == 0 && notifyNow - state.lastFullBagsNotifyTime >= 180)
                    {
                        state.lastFullBagsNotifyTime = notifyNow;
                        ownerSession->SendNotification("%s: bags are full (0 free slots).", botName.c_str());
                    }
                }
            }
        }
    }

    float const dx = bot->GetPositionX() - state.lastPosX;
    float const dy = bot->GetPositionY() - state.lastPosY;
    float const dz = bot->GetPositionZ() - state.lastPosZ;
    float const distSq = dx * dx + dy * dy + dz * dz;

    uint8 const hpPct = uint8(bot->GetHealthPercent());
    uint8 const pwrPct = uint8(bot->GetPowerPercent(bot->GetPowerType()));
    bool const inCombat = bot->IsInCombat();
    bool const isDead = bot->IsDead();
    bool const isGhost = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST);
    bool const isCasting = bot->IsNonMeleeSpellCasted(false);
    Unit* target = bot->GetSelectedUnit();
    uint32 const targetGuid = target ? target->GetObjectGuid().GetCounter() : 0;
    time_t const now = time(nullptr);

    auto const bridge = sAFLiveState ? sAFLiveState->GetStatus() : AzerothFriend::LiveStateStatus{};
    bool const fullRefresh = bridge.bridgeAuthorized &&
        (state.lastPublishSession != bridge.sessionId || state.lastRefreshRequest != bridge.refreshesRequested);
    bool const deltaTriggered = fullRefresh ||
                                (distSq >= (sAzerothFriendConfig->deltaDistance * sAzerothFriendConfig->deltaDistance)) ||
                                (std::abs(int(hpPct) - int(state.lastHealthPct)) >= 10) ||
                                (inCombat != state.lastInCombat) ||
                                (isDead != state.lastIsDead) ||
                                (isGhost != state.lastIsGhost) ||
                                (isCasting != state.lastIsCasting) ||
                                (targetGuid != state.lastTargetGuid) ||
                                (now - state.lastSnapshotTime >= 10);

    if (!deltaTriggered)
    {
        time_t const telemetryInterval = time_t(std::max<uint32>(
            1, sAzerothFriendConfig->GetThinkingProfile().telemetryIntervalSeconds));
        if (now - state.lastTelemetryTime >= telemetryInterval)
        {
            state.lastTelemetryTime = now;
            BroadcastTelemetry(bot);
        }
        return;
    }

    state.lastPosX = bot->GetPositionX();
    state.lastPosY = bot->GetPositionY();
    state.lastPosZ = bot->GetPositionZ();
    state.lastHealthPct = hpPct;
    state.lastPowerPct = pwrPct;
    state.lastInCombat = inCombat;
    state.lastIsDead = isDead;
    state.lastIsGhost = isGhost;
    state.lastIsCasting = isCasting;
    state.lastTargetGuid = targetGuid;
    state.lastSnapshotTime = now;
    state.lastTelemetryTime = now;
    state.checkpointDirty = true;

    TickCache cache;
    bool const needRamSnapshot = (sAzerothFriendConfig->storageMode == 1);
    bool const needCheckpoint = state.checkpointDirty &&
        (now - state.lastCheckpointTime >= time_t(sAzerothFriendConfig->environmentCheckpointSeconds));

    std::string envJson;
    if (needRamSnapshot || needCheckpoint)
        envJson = BuildLightEnvironmentJsonCached(bot, &cache);

    if (needRamSnapshot)
    {
        AzerothFriend::SnapshotMemory::Instance().StoreSnapshot(
            botGuid, envJson,
            sAzerothFriendConfig->ramMaximumSnapshots,
            sAzerothFriendConfig->snapshotTtlMinutes);
    }

    PublishLiveStateCached(bot, &cache);

    auto& stateAfter = _botStates[botGuid];
    if (stateAfter.checkpointDirty &&
        now - stateAfter.lastCheckpointTime >= time_t(sAzerothFriendConfig->environmentCheckpointSeconds))
    {
        stateAfter.lastCheckpointTime = now;
        stateAfter.checkpointDirty = false;
        if (envJson.empty())
            envJson = BuildLightEnvironmentJsonCached(bot, &cache);
        SaveEnvironmentCheckpoint(bot, envJson, hpPct, pwrPct, inCombat, targetGuid);
    }

    BroadcastTelemetryCached(bot, nullptr, &cache);
}

void AzerothFriendEnvironment::SaveEnvironmentCheckpoint(Player* bot, std::string const& envJson,
                                                         uint8 hpPct, uint8 pwrPct, bool inCombat,
                                                         uint32 targetGuid)
{
    if (!bot || !bot->IsInWorld() || !bot->GetMap())
        return;

    std::string targetName;
    if (Unit* target = bot->GetSelectedUnit())
        targetName = SafeName(target);

    float const posX = std::isfinite(bot->GetPositionX()) ? bot->GetPositionX() : 0.0f;
    float const posY = std::isfinite(bot->GetPositionY()) ? bot->GetPositionY() : 0.0f;
    float const posZ = std::isfinite(bot->GetPositionZ()) ? bot->GetPositionZ() : 0.0f;
    float const orient = std::isfinite(bot->GetOrientation()) ? bot->GetOrientation() : 0.0f;

    std::ostringstream sql;
    sql << "INSERT INTO azeroth_friend_state "
        << "(bot_guid, map_id, zone_id, area_id, pos_x, pos_y, pos_z, orientation, "
        << "level, health_pct, power_pct, in_combat, target_guid, target_name, environment_json) "
        << "VALUES ("
        << bot->GetObjectGuid().GetCounter() << ", "
        << bot->GetMapId() << ", "
        << bot->GetZoneId() << ", "
        << bot->GetAreaId() << ", "
        << posX << ", "
        << posY << ", "
        << posZ << ", "
        << orient << ", "
        << uint32(bot->GetLevel()) << ", "
        << uint32(hpPct) << ", "
        << uint32(pwrPct) << ", "
        << (inCombat ? 1 : 0) << ", "
        << (targetGuid ? std::to_string(targetGuid) : "NULL") << ", "
        << (targetName.empty() ? "NULL" : "'" + AzerothFriendShared::EscapeSqlString(targetName) + "'") << ", "
        << "'" + AzerothFriendShared::EscapeSqlString(envJson) + "') "
        << "ON DUPLICATE KEY UPDATE "
        << "map_id = VALUES(map_id), "
        << "zone_id = VALUES(zone_id), "
        << "area_id = VALUES(area_id), "
        << "pos_x = VALUES(pos_x), "
        << "pos_y = VALUES(pos_y), "
        << "pos_z = VALUES(pos_z), "
        << "orientation = VALUES(orientation), "
        << "level = VALUES(level), "
        << "health_pct = VALUES(health_pct), "
        << "power_pct = VALUES(power_pct), "
        << "in_combat = VALUES(in_combat), "
        << "target_guid = VALUES(target_guid), "
        << "target_name = VALUES(target_name), "
        << "environment_json = VALUES(environment_json), "
        << "updated_at = NOW()";

    CharacterDatabase.Execute(sql.str().c_str());
}

void AzerothFriendEnvironment::BroadcastTelemetry(Player* bot, Player* targetPlayer)
{
    BroadcastTelemetryCached(bot, targetPlayer, nullptr);
}

void AzerothFriendEnvironment::BroadcastTelemetryCached(Player* bot, Player* targetPlayer, TickCache* cache)
{
    if (!bot || !bot->IsInWorld() || !bot->GetMap() ||
        !sAzerothFriendConfig || !sAFLiveState || !sAFPostureSelector)
        return;

    uint8 const hpPct = uint8(bot->GetHealthPercent());
    uint8 const pwrPct = uint8(bot->GetPowerPercent(bot->GetPowerType()));
    bool const inCombat = bot->IsInCombat();
    Unit* target = bot->GetSelectedUnit();
    std::string const targetName = (target && target->IsInWorld()) ? SafeName(target) : "";
    std::string const botName = SafeName(bot);

    uint32 const zoneId = bot->GetZoneId();
    uint32 const areaId = bot->GetAreaId();
    AreaEntry const* zoneEntry = AreaEntry::GetById(zoneId);
    AreaEntry const* areaEntry = AreaEntry::GetById(areaId);
    char const* zp = zoneEntry ? zoneEntry->Name : nullptr;
    std::string const zoneName = zp ? zp : "";
    char const* ap = areaEntry ? areaEntry->Name : nullptr;
    std::string const areaName = ap ? ap : "";

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();

    std::string configuredMode = "travel";
    {
        AzerothFriend::BotControlRecord ctrl;
        if (sAFLiveState && sAFLiveState->GetBotControl(botGuid, ctrl) && !ctrl.actionMode.empty())
            configuredMode = ctrl.actionMode;
    }
    AzerothFriend::PostureDecision const postureState =
        sAFPostureSelector->GetCurrentDisplayState(botGuid, configuredMode);

    Spell* currentSpell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    bool const channeling = currentSpell != nullptr;
    if (!currentSpell)
        currentSpell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);

    std::ostringstream statePayload;
    statePayload << "Name: " << botName
                 << "|Guid: " << botGuid
                 << "|Race: " << uint32(bot->GetRace())
                 << "|Class: " << uint32(bot->GetClass())
                 << "|Level: " << uint32(bot->GetLevel())
                 << "|Health: " << uint32(hpPct) << "% (" << bot->GetHealth() << "/" << bot->GetMaxHealth() << ")"
                 << "|Power: " << uint32(pwrPct) << "% (" << bot->GetPower(bot->GetPowerType()) << "/" << bot->GetMaxPower(bot->GetPowerType()) << ")"
                 << "|Zone: " << (zoneName.empty() ? std::to_string(zoneId) : zoneName)
                 << "|Subzone: " << (areaName.empty() ? std::to_string(areaId) : areaName)
                 << "|Coordinates: " << int(bot->GetPositionX()) << ", " << int(bot->GetPositionY()) << ", " << int(bot->GetPositionZ())
                 << "|Spellbook: " << uint32(bot->GetSpellMap().size()) << " known"
                 << "|Combat: " << (inCombat ? "IN COMBAT" : "NOT IN COMBAT")
                 << "|Target: " << (targetName.empty() ? "None" : targetName)
                 << "|Life: " << (bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST) ? "Ghost" : (bot->IsAlive() ? "Alive" : "Dead"))
                 << "|Combo: " << uint32(bot->GetComboPoints())
                 << "|Casting: ";
    if (currentSpell && currentSpell->m_spellInfo)
        statePayload << (channeling ? "Channeling" : "Casting") << " spell " << currentSpell->m_spellInfo->Id
                     << " (" << currentSpell->GetCastedTime() << " ms)";
    else
        statePayload << "idle";
    bool const autopilotSystemActive = Autopilot_IsActive();
    std::string autopilotStatus = autopilotSystemActive ? "STANDBY" : "INACTIVE";
    std::string autopilotTier = autopilotSystemActive ? "owned" : "none";
    std::string autopilotState = autopilotSystemActive ? (inCombat ? "fighting" : "idle") : "inactive";
    std::string autopilotDoing = autopilotSystemActive ? "Standby" : "Autopilot inactive";
    if (autopilotSystemActive)
    {
        uint64_t const rawGuid = bot->GetObjectGuid().GetRawValue();
        for (AutopilotMonitorRow const& row : Autopilot_MonitorList())
        {
            if (row.guid == rawGuid)
            {
                autopilotStatus = "ACTIVE";
                if (!row.tier.empty())
                    autopilotTier = row.tier;
                if (!row.state.empty())
                    autopilotState = row.state;
                autopilotDoing = row.doing.empty() ? "Normal companion play" : row.doing;
                break;
            }
        }
    }
    auto sanitizeTelemetryField = [](std::string s)
    {
        std::replace(s.begin(), s.end(), '|', '/');
        std::replace(s.begin(), s.end(), '\n', ' ');
        std::replace(s.begin(), s.end(), '\r', ' ');
        return s;
    };
    std::string const errandStatus = AzerothFriendProfessions::HasActiveErrand(botGuid) ? "Active" : "None";
    statePayload
                 << "|ActionMode: " << postureState.configuredMode
                 << "|EffectiveMode: " << postureState.effectiveMode
                 << "|ModeReason: " << postureState.modeReason
                 << "|Autopilot: " << autopilotStatus
                 << "|Tier: " << sanitizeTelemetryField(autopilotTier)
                 << "|State: " << sanitizeTelemetryField(autopilotState)
                 << "|Doing: " << sanitizeTelemetryField(autopilotDoing)
                 << "|Errand: " << errandStatus;
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_STATE", statePayload.str(), targetPlayer);

    {
        std::string co;
        std::string nc;
        std::string react;
        if (AzerothFriendBotAdapter::GetActiveStrategiesSummary(bot, co, nc, react))
        {
            std::ostringstream stratsPayload;
            stratsPayload << "Bot: " << botName
                          << "|Combat: " << (co.empty() ? "none" : sanitizeTelemetryField(co))
                          << "|NonCombat: " << (nc.empty() ? "none" : sanitizeTelemetryField(nc))
                          << "|React: " << (react.empty() ? "none" : sanitizeTelemetryField(react));
            AzerothFriendShared::SendTelemetry(bot, "FRIEND_STRATS", stratsPayload.str(), targetPlayer);
        }
    }

    if (sAFNativeProvider)
    {
        std::string const tracePayload = TryGetLatestPromptTraceTelemetry(sAFNativeProvider, botGuid);
        if (!tracePayload.empty())
            AzerothFriendShared::SendTelemetry(bot, "FRIEND_TRACE", tracePayload, targetPlayer);
    }

    if (sAFTacticalFeedback)
    {
        std::string const brainFields = sAFTacticalFeedback->FormatBrainTelemetry(botGuid);
        if (!brainFields.empty())
        {
            std::string const brainPayload = "Bot: " + botName + "|" + brainFields;
            AzerothFriendShared::SendTelemetry(bot, "FRIEND_BRAIN", brainPayload, targetPlayer);
        }
    }

    bool const isResting = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
    bool const isOutdoors = (bot->GetMap() && bot->GetMap()->GetTerrain())
        ? bot->GetMap()->GetTerrain()->IsOutdoors(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ())
        : true;
    std::string selfCtx;
    if (cache)
    {
        if (!cache->hasSelfContext)
        {
            cache->selfContext = AzerothFriendBotController::CollectSelfContext(bot);
            cache->hasSelfContext = true;
        }
        selfCtx = cache->selfContext;
    }
    else
    {
        selfCtx = AzerothFriendBotController::CollectSelfContext(bot);
    }
    std::ostringstream ctxPayload;
    ctxPayload << "Bot: " << botName
               << "|SelfContext: " << selfCtx
               << "|ZoneName: " << (zoneName.empty() ? std::to_string(zoneId) : zoneName)
               << "|AreaName: " << (areaName.empty() ? std::to_string(areaId) : areaName)
               << "|Outdoors: " << (isOutdoors ? "Yes" : "No")
               << "|InInn: " << (isResting ? "Yes" : "No")
               << "|Resting: " << (isResting ? "Yes" : "No")
               << "|Swimming: " << (bot->IsInWater() ? "Yes" : "No")
               << "|Mounted: " << (bot->IsMounted() ? "Yes" : "No");

    Player* master = FindMaster(bot);
    if (master && master->IsInWorld() && master->GetMap())
    {
        bool const sameMapMaster = bot->IsInMap(master);
        Unit* masterTarget = master->GetSelectedUnit();
        bool const validMasterTarget = (masterTarget && masterTarget->IsInWorld());
        std::string const masterTargetName = validMasterTarget ? SafeName(masterTarget) : "None";
        uint32 const targetHpPct = validMasterTarget ? uint32(masterTarget->GetHealthPercent()) : 0;
        bool const targetEnemy = (validMasterTarget && master->IsInMap(masterTarget))
            ? master->IsValidAttackTarget(masterTarget)
            : false;
        bool const isCasting = master->IsNonMeleeSpellCasted(false);
        float const masterDist = sameMapMaster ? Round1(bot->GetDistance(master)) : 0.0f;

        ctxPayload << "|MasterName: " << SafeName(master)
                   << "|MasterDist: " << masterDist
                   << "|MasterHP: " << uint32(master->GetHealthPercent())
                   << "|MasterCombat: " << (master->IsInCombat() ? "In Combat" : "Out of Combat")
                   << "|MasterTarget: " << masterTargetName
                   << "|MasterTargetHP: " << targetHpPct
                   << "|MasterTargetEnemy: " << (targetEnemy ? "Enemy" : "Friendly")
                   << "|MasterCasting: " << (isCasting ? "Casting" : "None");
    }
    else
    {
        ctxPayload << "|MasterName: None|MasterDist: 0|MasterHP: 0|MasterCombat: None|MasterTarget: None|MasterTargetHP: 0|MasterTargetEnemy: None|MasterCasting: None";
    }
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_CONTEXT", ctxPayload.str(), targetPlayer);

    AzerothFriend::TelemetryCounters const counters = sAFLiveState->GetTelemetry();
    bool const isClaimed = AzerothFriendBotController::IsBotClaimed(bot);
    std::string const& actMode = postureState.effectiveMode;

    std::string mindset = "IDLE";
    if (!bot->IsAlive())
        mindset = "DEAD";
    else if (inCombat)
        mindset = "COMBAT";
    else if (postureState.modeReason == "low_resources_recover" ||
             postureState.modeReason == "recovery_hysteresis")
        mindset = "RESTING";
    else if (actMode == "social")
        mindset = "SOCIAL";
    else if (actMode == "travel" || actMode == "combat")
        mindset = "FOLLOWING";
    else if (actMode == "idle")
        mindset = "IDLE";

    bool const llmConnected = !isClaimed &&
        !sAzerothFriendConfig->nativeModeProviderUrl.empty() &&
        !sAzerothFriendConfig->nativeModeModel.empty() &&
        !sAzerothFriendConfig->nativeModeApiKey.empty();
    std::ostringstream mindsetPayload;
    mindsetPayload << "Bot: " << botName
                   << "|Mindset: " << mindset
                   << "|Claimed: " << (isClaimed ? "CLAIMED" : "RELEASED")
                   << "|LLM: " << (llmConnected ? "CONNECTED" : "DISCONNECTED")
                   << "|CommitmentWindow: " << sAzerothFriendConfig->mindsetCommitmentSeconds << "s"
                   << "|TokensSaved: " << counters.tokensSaved
                   << "|CoProcessed: " << counters.coProcessed
                   << "|SensoryReused: " << counters.sensoryReused
                   << "|ThinkingCadence: " << sAzerothFriendConfig->thinkingCadence;
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_MINDSET", mindsetPayload.str(), targetPlayer);

    uint32 autonomousCapabilities = 0;
    uint32 ownerCapabilities = 0;
    uint32 gmCapabilities = 0;
    std::vector<AzerothFriendActionRegistry::ActionInfo> const& capabilities = AzerothFriendActionRegistry::Curated();
    for (AzerothFriendActionRegistry::ActionInfo const& info : capabilities)
    {
        if (info.authority == "owner_command")
            ++ownerCapabilities;
        else if (info.authority == "gm_manual")
            ++gmCapabilities;
        else
            ++autonomousCapabilities;
    }

    std::ostringstream apiPayload;
    apiPayload << "Bot: " << botName
               << "|View: overview|ApiVersion: 1|CapabilityRevision: 1"
               << "|Execution: " << (sAzerothFriendConfig->botApiEnable ? "ENABLED" : "DISABLED")
               << "|OwnerTier: " << (sAzerothFriendConfig->botApiOwnerTierEnable ? "ENABLED" : "DISABLED")
               << "|RawPassthrough: " << (sAzerothFriendConfig->rawPassthroughEnable ? "ENABLED" : "DISABLED")
               << "|NativeDiscovery: " << (sAzerothFriendConfig->botApiNativeDiscoveryEnable ? "ENABLED" : "DISABLED")
               << "|Curated: " << capabilities.size()
               << "|Autonomous: " << autonomousCapabilities
               << "|OwnerCommand: " << ownerCapabilities
               << "|GmManual: " << gmCapabilities;
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_API", apiPayload.str(), targetPlayer);

    AzerothFriend::BotControlRecord control;
    if (sAFLiveState->GetBotControl(botGuid, control))
        AzerothFriendShared::SendTelemetry(bot, "FRIEND_GOAL", BuildFriendGoalJson(bot, control), targetPlayer);

    AzerothFriend::BotActionSummary lastAction;
    bool const hasLastAction = sAFLiveState->GetLastAction(botGuid, lastAction) && !lastAction.text.empty();
    if (hasLastAction)
        AzerothFriendShared::SendTelemetry(bot, "FRIEND_HISTORY", lastAction.text, targetPlayer);

    std::string liveActionStatus = "READY";
    if (!bot->IsAlive())
        liveActionStatus = "DEAD";
    else if (inCombat)
        liveActionStatus = "IN COMBAT";
    else if (bot->IsNonMeleeSpellCasted(false))
        liveActionStatus = "CASTING";
    else if (bot->IsMoving())
        liveActionStatus = "MOVING";
    else if (isResting)
        liveActionStatus = "RESTING";
    else if (actMode == "idle")
        liveActionStatus = "IDLE";

    std::string const activeActionText = hasLastAction
        ? lastAction.text
        : (inCombat ? "combat" : (actMode == "idle" ? "stay" : actMode));
    std::ostringstream actionsPayload;
    actionsPayload << "Active: " << activeActionText
                   << "|Status: " << liveActionStatus;
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_ACTIONS", actionsPayload.str(), targetPlayer);

    std::ostringstream players;
    for (auto const& ref : bot->GetMap()->GetPlayers())
    {
        Player* other = ref.getSource();
        if (other && other != bot && other->IsInWorld() && bot->IsWithinDistInMap(other, sAzerothFriendConfig->scanRadius))
            players << SafeName(other) << " | level " << other->GetLevel() << " | HP " << uint32(other->GetHealthPercent())
                    << "% | " << uint32(bot->GetDistance(other)) << " yards\n";
    }
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_PLAYERS", players.str(), targetPlayer);

    std::vector<EntityCandidate> localCandidates;
    std::vector<EntityCandidate> const& candidates = cache
        ? cache->GetCandidates(bot, master)
        : (localCandidates = CollectNearbyCandidates(bot, master));
    size_t const shown = std::min<size_t>(candidates.size(), sAzerothFriendConfig->GetThinkingProfile().maxVisibleEntities);
    std::ostringstream envPayload;
    envPayload << "Scan: " << int(sAzerothFriendConfig->scanRadius) << "y | " << candidates.size() << " in range | showing " << shown;
    for (size_t i = 0; i < shown; ++i)
        envPayload << "|" << candidates[i].type << ": " << candidates[i].name << " (" << int(candidates[i].distance) << "y)";

    float const profScanRadius = std::max(0.0f, sAzerothFriendConfig->scanRadius);
    std::vector<AzerothFriendBotController::NearbyProfessionObject> localProfObjects;
    std::vector<AzerothFriendBotController::NearbyProfessionObject> const& profObjects = cache
        ? cache->GetProfessionObjects(bot, profScanRadius)
        : (localProfObjects = AzerothFriendBotController::CollectNearbyProfessionObjects(bot, profScanRadius));
    size_t const profShown = std::min<size_t>(profObjects.size(), 8);
    for (size_t i = 0; i < profShown; ++i)
    {
        auto const& po = profObjects[i];
        if (po.kind == "spell_focus")
        {
            std::string label = po.spellFocusName.empty() ? po.name : po.spellFocusName;
            if (!po.name.empty() && !po.spellFocusName.empty() && po.name != po.spellFocusName)
                label = po.name + " [" + po.spellFocusName + "]";
            envPayload << "|spell_focus: " << label << " (" << int(po.distance) << "y)";
        }
        else
        {
            envPayload << "|" << po.kind << ": " << po.name
                       << " [req " << po.reqSkill << ", " << (po.canGather ? "ready" : "too_low") << "] ("
                       << int(po.distance) << "y)";
        }
    }
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_ENV", envPayload.str(), targetPlayer);

    AzerothFriend::LiveStateStatus const status = sAFLiveState->GetStatus();
    AzerothFriend::BridgeDiagnostics const diagnostics = sAFLiveState->GetDiagnostics();
    time_t const now = time(nullptr);
    std::string transport = "OFFLINE";
    if (status.bridgeAuthorized)
        transport = (now - status.lastClientActivity <= 5) ? "LIVE" : "STALLED";
    else if (status.bridgeConnected)
        transport = "HANDSHAKE";

    auto* native = sAFNativeProvider;
    bool const nativeRunning = native ? native->IsRunning() : false;
    auto const nativeDiag = native ? native->GetDiagnostics()
                                   : AzerothFriend::NativeProviderService::Diagnostics{};

    std::ostringstream diagPayload;
    diagPayload << "Bot: " << botName
                << "|Transport: " << transport
                << "|Session: " << status.sessionId
                << "|FramesSent: " << status.framesSent
                << "|Refreshes: " << status.refreshesRequested
                << "|ContextTokens: " << diagnostics.contextTokens
                << "|ContextCeiling: " << sAzerothFriendConfig->contextMaxInputTokens
                << "|RamBytes: " << diagnostics.cacheBytes
                << "|RamCachedBots: " << diagnostics.cacheBots
                << "|RolloutStage: " << sAzerothFriendConfig->rolloutStage
                << "|NativeRunning: " << (nativeRunning ? "1" : "0")
                << "|NativeEligible: " << nativeDiag.eligibleBots
                << "|NativeScheduled: " << nativeDiag.requestsScheduled
                << "|NativeValid: " << nativeDiag.validResponses
                << "|NativeFailed: " << nativeDiag.failedResponses;
    if (!diagnostics.lastDiagnostic.empty())
        diagPayload << "|Diagnostic: " << diagnostics.lastDiagnostic;
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_DIAG", diagPayload.str(), targetPlayer);

    if (targetPlayer && targetPlayer->IsInWorld())
    {
        std::string diagDeny;
        AzerothFriendInspector::BroadcastPlannerDiagnostics(bot, targetPlayer, diagDeny);
    }
}
