#include "AzerothFriendEnvironment.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendSnapshotMemory.h"
#include "Database/DBCStores.h"
#include "Database/DatabaseEnv.h"
#include "Group/Group.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include "Objects/Player.h"
#include "Spells/Spell.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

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
    };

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

    Player* FindMaster(Player* bot)
    {
        if (!bot)
            return nullptr;

        Group* group = bot->GetGroup();
        if (!group)
            return nullptr;

        for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* member = itr->getSource();
            if (member && member != bot && !sAzerothFriendConfig->IsBotControlled(member->GetName()))
                return member;
        }

        Player* leader = sObjectAccessor.FindPlayer(group->GetLeaderGuid());
        if (leader && leader != bot)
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
           << "\"dist\":" << std::round(candidate.distance * 10.0f) / 10.0f << ","
           << "\"focus\":" << (candidate.focus ? "true" : "false") << ","
           << "\"level_diff\":" << candidate.levelDiff << ","
           << "\"elite\":" << (candidate.elite ? "true" : "false") << ","
           << "\"x\":" << std::round(candidate.x * 10.0f) / 10.0f << ","
           << "\"y\":" << std::round(candidate.y * 10.0f) / 10.0f << ","
           << "\"z\":" << std::round(candidate.z * 10.0f) / 10.0f
           << "}";
        return ss.str();
    }

    std::vector<EntityCandidate> CollectNearbyCandidates(Player* bot, Player* master)
    {
        std::vector<EntityCandidate> candidates;

        if (!bot || !bot->GetMap())
            return candidates;

        float const scanDist = sAzerothFriendConfig->scanRadius;
        Unit* masterSelected = master ? master->GetSelectedUnit() : nullptr;

        std::list<Creature*> creatures;
        RangeCreatureCheck cCheck{ bot, scanDist };
        MaNGOS::CreatureListSearcher<RangeCreatureCheck> cSearcher(creatures, cCheck);
        Cell::VisitGridObjects(bot, cSearcher, scanDist);

        for (Creature* c : creatures)
        {
            if (!c || !bot->IsWithinLOSInMap(c))
                continue;

            float const dist = bot->GetDistance(c);
            float const dMaster = master ? master->GetDistance(c) : dist;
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
            else if (c->IsInCombat() && (c->GetVictim() == bot || (master && c->GetVictim() == master)))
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

            if (!isFocus && candidates.size() > 8 && type == "neutral" && c->IsCivilian() && dMaster > 10.0f)
                continue;

            EntityCandidate candidate;
            candidate.guid = c->GetObjectGuid().GetCounter();
            candidate.name = c->GetName();
            candidate.type = type;
            candidate.distance = dist;
            candidate.distToMaster = dMaster;
            candidate.x = c->GetPositionX();
            candidate.y = c->GetPositionY();
            candidate.z = c->GetPositionZ();
            candidate.levelDiff = static_cast<int32>(c->GetLevel()) - static_cast<int32>(bot->GetLevel());
            candidate.elite = c->IsElite();
            candidate.focus = isFocus;
            candidates.push_back(std::move(candidate));
        }

        std::list<GameObject*> objects;
        RangeGameObjectCheck goCheck{ bot, scanDist };
        MaNGOS::GameObjectListSearcher<RangeGameObjectCheck> goSearcher(objects, goCheck);
        Cell::VisitGridObjects(bot, goSearcher, scanDist);

        for (GameObject* go : objects)
        {
            if (!go || !bot->IsWithinLOSInMap(go))
                continue;

            EntityCandidate candidate;
            candidate.guid = go->GetObjectGuid().GetCounter();
            candidate.name = go->GetName();
            candidate.type = "object";
            if (go->GetGoType() == GAMEOBJECT_TYPE_QUESTGIVER)
                candidate.type = "quest_object";
            else if (go->GetGoType() == GAMEOBJECT_TYPE_CHEST)
                candidate.type = "chest";
            candidate.distance = bot->GetDistance(go);
            candidate.distToMaster = master ? master->GetDistance(go) : candidate.distance;
            candidate.x = go->GetPositionX();
            candidate.y = go->GetPositionY();
            candidate.z = go->GetPositionZ();
            candidates.push_back(std::move(candidate));
        }

        for (auto const& ref : bot->GetMap()->GetPlayers())
        {
            Player* p = ref.getSource();
            if (!p || p == bot || p == master || !p->IsInWorld() || !bot->IsWithinDistInMap(p, scanDist))
                continue;

            if (sAzerothFriendConfig->snapshotLineOfSight && !bot->IsWithinLOSInMap(p))
                continue;

            float const dist = bot->GetDistance(p);
            float const dMaster = master ? master->GetDistance(p) : dist;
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
            candidate.name = p->GetName();
            candidate.type = type;
            candidate.distance = dist;
            candidate.distToMaster = dMaster;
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
                if (type == "questgiver" || type == "quest_object") return 3;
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

std::string AzerothFriendEnvironment::BuildVitalsJson(Player* bot, uint32 /*controlRevision*/) const
{
    if (!bot || !bot->GetMap())
        return "{}";

    char const* mapNamePtr = bot->GetMap()->GetMapName();
    std::string const mapName = mapNamePtr ? mapNamePtr : "";
    bool const isDead = bot->IsDead();
    bool const isGhost = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST);
    bool const isCasting = bot->IsNonMeleeSpellCasted(false);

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
       << "\"pos_x\":" << std::round(bot->GetPositionX() * 10.0f) / 10.0f << ","
       << "\"pos_y\":" << std::round(bot->GetPositionY() * 10.0f) / 10.0f << ","
       << "\"pos_z\":" << std::round(bot->GetPositionZ() * 10.0f) / 10.0f << ","
       << "\"orientation\":" << std::round(bot->GetOrientation() * 100.0f) / 100.0f << ","
       << "\"in_combat\":" << (bot->IsInCombat() ? "true" : "false") << ","
       << "\"is_dead\":" << (isDead ? "true" : "false") << ","
       << "\"is_ghost\":" << (isGhost ? "true" : "false") << ","
       << "\"is_casting\":" << (isCasting ? "true" : "false") << ",";

    Unit* target = bot->GetSelectedUnit();
    if (target)
    {
        ss << "\"target\":{"
           << "\"guid\":" << target->GetObjectGuid().GetCounter() << ","
           << "\"name\":" << DoubleQuote(target->GetName()) << ","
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
           << "\"trader_name\":" << DoubleQuote(trader->GetName()) << ","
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
    Player* master = FindMaster(bot);
    if (!master)
        return "{}";

    Unit* masterTarget = master->GetSelectedUnit();
    std::string targetName = masterTarget ? masterTarget->GetName() : "";
    uint32 targetHpPct = masterTarget ? uint32(masterTarget->GetHealthPercent()) : 0;
    bool targetIsEnemy = masterTarget ? master->IsValidAttackTarget(masterTarget) : false;
    bool isCasting = master->IsNonMeleeSpellCasted(false);

    std::ostringstream ss;
    ss << "{"
       << "\"guid\":" << master->GetObjectGuid().GetCounter() << ","
       << "\"name\":" << DoubleQuote(master->GetName()) << ","
       << "\"dist\":" << std::round(bot->GetDistance(master) * 10.0f) / 10.0f << ","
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
    if (!bot || !bot->GetMap())
        return "{}";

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

    std::vector<EntityCandidate> candidates = CollectNearbyCandidates(bot, master);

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
       << "\"nearby\":" << RenderNearbyJson(candidates, sAzerothFriendConfig->maxVisibleEntities) << ",";

    ss << "\"active_quests\":[";
    bool firstQuest = true;
    for (auto const& pair : bot->getQuestStatusMap())
    {
        uint32 const questId = pair.first;
        QuestStatus const status = pair.second.m_status;
        if (pair.second.m_rewarded || (status != QUEST_STATUS_INCOMPLETE && status != QUEST_STATUS_COMPLETE))
            continue;
        if (!firstQuest)
            ss << ",";
        ss << "{\"id\":" << questId << ",\"complete\":" << (status == QUEST_STATUS_COMPLETE ? "true" : "false") << "}";
        firstQuest = false;
    }
    ss << "]}";
    return ss.str();
}

std::string AzerothFriendEnvironment::BuildCapabilitiesJson(Player* bot, uint32 /*controlRevision*/) const
{
    if (!bot || !sAzerothFriendConfig->selfContextEnable)
        return "{}";

    std::ostringstream ss;
    ss << "{\"self_context\":" << AzerothFriendBotController::CollectSelfContext(bot) << "}";
    return ss.str();
}

std::string AzerothFriendEnvironment::BuildLightEnvironmentJson(Player* bot)
{
    if (!bot || !bot->GetMap())
        return "{}";

    std::vector<std::string> parts = {
        BuildVitalsJson(bot, 0),
        BuildSurroundingsJson(bot),
    };

    Player* master = FindMaster(bot);
    if (master)
        parts.push_back("{\"master\":" + BuildOwnerJson(bot) + "}");
    else
        parts.push_back("{\"master\":null}");

    if (sAzerothFriendConfig->selfContextEnable)
        parts.push_back(BuildCapabilitiesJson(bot, 0));

    return JoinJsonObjects(parts);
}

void AzerothFriendEnvironment::PublishLiveState(Player* bot)
{
    auto const bridge = sAFLiveState->GetStatus();
    if (!bot || !bot->IsInWorld() || !bridge.bridgeAuthorized)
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

    sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Vitals, BuildVitalsJson(bot, revision));
    sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Surroundings, BuildSurroundingsJson(bot));
    sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Owner, BuildOwnerJson(bot));

    bool const controlChanged = haveControl &&
        (state.lastPublishedRevision != revision || now - state.lastControlPublishTime >= 10);
    if (haveControl && (fullRefresh || controlChanged || state.lastControlPublishTime == 0))
    {
        std::ostringstream controlJson;
        controlJson << "{"
                    << "\"control_revision\":" << control.controlRevision << ","
                    << "\"bridge_enabled\":" << (control.bridgeEnabled ? "true" : "false") << ","
                    << "\"autonomy_enabled\":" << (control.autonomyEnabled ? "true" : "false") << ","
                    << "\"goal_status\":" << DoubleQuote(control.goalStatus) << ","
                    << "\"current_goal\":" << DoubleQuote(control.currentGoal) << ","
                    << "\"long_term_goal\":" << DoubleQuote(control.longTermGoal) << ","
                    << "\"goal_progress\":" << DoubleQuote(control.goalProgress) << ","
                    << "\"goal_result\":" << DoubleQuote(control.goalResult) << ","
                    << "\"action_mode\":" << DoubleQuote(control.actionMode.empty() ? "travel" : control.actionMode) << ","
                    << "\"mode\":" << DoubleQuote(control.mode)
                    << "}";
        sAFLiveState->PublishSection(botGuid, revision, AzerothFriend::LiveSection::Control, controlJson.str());
        state.lastPublishedRevision = revision;
        state.lastControlPublishTime = now;
    }

    if (fullRefresh || now - state.lastCapabilityPublishTime >= 30)
    {
        std::string capabilities = BuildCapabilitiesJson(bot, revision);
        if (capabilities != "{}")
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
    std::ostringstream data;
    data << "{\"bot\":" << DoubleQuoteJson(bot->GetName())
         << ",\"enabled\":" << (control.autonomyEnabled ? "true" : "false")
         << ",\"status\":" << DoubleQuoteJson(control.goalStatus)
         << ",\"goal\":" << DoubleQuoteJson(control.currentGoal)
         << ",\"progress\":" << DoubleQuoteJson(control.goalProgress)
         << ",\"result\":" << DoubleQuoteJson(control.goalResult)
         << ",\"long_goal\":" << DoubleQuoteJson(control.longTermGoal)
         << ",\"suggested_actions\":" << DoubleQuoteJson(control.suggestedActions)
         << ",\"action_summary\":" << DoubleQuoteJson(control.actionSummary)
         << "}";
    return data.str();
}
} // namespace

void AzerothFriendEnvironment::BroadcastGoalTelemetry(Player* bot, Player* targetPlayer)
{
    if (!bot || !bot->IsInWorld() || !targetPlayer || !targetPlayer->IsInWorld() || !sAzerothFriendConfig->enable)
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

void AzerothFriendEnvironment::UpdateBotEnvironment(Player* bot, Player* verifiedOwner)
{
    if (!bot || !bot->IsInWorld() || !sAzerothFriendConfig->enable)
        return;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto& state = _botStates[botGuid];

    if (verifiedOwner && verifiedOwner->IsInWorld())
    {
        AzerothFriend::BotControlRecord control;
        if (sAFLiveState->GetBotControl(botGuid, control))
        {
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

    auto const bridge = sAFLiveState->GetStatus();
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
        if (now - state.lastTelemetryTime >= time_t(sAzerothFriendConfig->telemetryIntervalSeconds))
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

    std::string envJson = BuildLightEnvironmentJson(bot);

    if (sAzerothFriendConfig->storageMode == 1)
    {
        AzerothFriend::SnapshotMemory::Instance().StoreSnapshot(
            botGuid, envJson,
            sAzerothFriendConfig->ramMaximumSnapshots,
            sAzerothFriendConfig->snapshotTtlMinutes);
    }

    PublishLiveState(bot);

    if (state.checkpointDirty &&
        now - state.lastCheckpointTime >= time_t(sAzerothFriendConfig->environmentCheckpointSeconds))
    {
        state.lastCheckpointTime = now;
        state.checkpointDirty = false;
        SaveEnvironmentCheckpoint(bot, envJson, hpPct, pwrPct, inCombat, targetGuid);
    }

    BroadcastTelemetry(bot);
}

void AzerothFriendEnvironment::SaveEnvironmentCheckpoint(Player* bot, std::string const& envJson,
                                                         uint8 hpPct, uint8 pwrPct, bool inCombat,
                                                         uint32 targetGuid)
{
    if (!bot)
        return;

    std::string targetName;
    if (Unit* target = bot->GetSelectedUnit())
        targetName = target->GetName();

    std::ostringstream sql;
    sql << "INSERT INTO azeroth_friend_state "
        << "(bot_guid, map_id, zone_id, area_id, pos_x, pos_y, pos_z, orientation, "
        << "level, health_pct, power_pct, in_combat, target_guid, target_name, environment_json) "
        << "VALUES ("
        << bot->GetObjectGuid().GetCounter() << ", "
        << bot->GetMapId() << ", "
        << bot->GetZoneId() << ", "
        << bot->GetAreaId() << ", "
        << bot->GetPositionX() << ", "
        << bot->GetPositionY() << ", "
        << bot->GetPositionZ() << ", "
        << bot->GetOrientation() << ", "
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
    if (!bot || !bot->IsInWorld())
        return;

    uint8 const hpPct = uint8(bot->GetHealthPercent());
    uint8 const pwrPct = uint8(bot->GetPowerPercent(bot->GetPowerType()));
    bool const inCombat = bot->IsInCombat();
    Unit* target = bot->GetSelectedUnit();
    std::string const targetName = target ? target->GetName() : "";

    uint32 const zoneId = bot->GetZoneId();
    uint32 const areaId = bot->GetAreaId();
    AreaEntry const* zoneEntry = AreaEntry::GetById(zoneId);
    AreaEntry const* areaEntry = AreaEntry::GetById(areaId);
    char const* zp = zoneEntry ? zoneEntry->Name : nullptr;
    std::string const zoneName = zp ? zp : "";
    char const* ap = areaEntry ? areaEntry->Name : nullptr;
    std::string const areaName = ap ? ap : "";

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();

    std::ostringstream statePayload;
    statePayload << "Name: " << bot->GetName()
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
                 << "|ActionMode: " << ([&]() -> std::string {
                        AzerothFriend::BotControlRecord ctrl;
                        if (sAFLiveState->GetBotControl(botGuid, ctrl) && !ctrl.actionMode.empty())
                            return ctrl.actionMode;
                        return "travel";
                    })();
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_STATE", statePayload.str(), targetPlayer);

    bool const isResting = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
    bool const isOutdoors = (bot->GetMap() && bot->GetMap()->GetTerrain())
        ? bot->GetMap()->GetTerrain()->IsOutdoors(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ())
        : true;
    std::string const selfCtx = AzerothFriendBotController::CollectSelfContext(bot);
    std::ostringstream ctxPayload;
    ctxPayload << "Bot: " << bot->GetName()
               << "|SelfContext: " << selfCtx
               << "|ZoneName: " << (zoneName.empty() ? std::to_string(zoneId) : zoneName)
               << "|AreaName: " << (areaName.empty() ? std::to_string(areaId) : areaName)
               << "|Outdoors: " << (isOutdoors ? "Yes" : "No")
               << "|InInn: " << (isResting ? "Yes" : "No")
               << "|Resting: " << (isResting ? "Yes" : "No")
               << "|Swimming: " << (bot->IsInWater() ? "Yes" : "No")
               << "|Mounted: " << (bot->IsMounted() ? "Yes" : "No");

    Player* master = FindMaster(bot);
    if (master)
    {
        Unit* masterTarget = master->GetSelectedUnit();
        std::string const masterTargetName = masterTarget ? masterTarget->GetName() : "None";
        uint32 const targetHpPct = masterTarget ? uint32(masterTarget->GetHealthPercent()) : 0;
        bool const targetEnemy = masterTarget ? master->IsValidAttackTarget(masterTarget) : false;
        bool const isCasting = master->IsNonMeleeSpellCasted(false);

        ctxPayload << "|MasterName: " << master->GetName()
                   << "|MasterDist: " << std::round(bot->GetDistance(master) * 10.0f) / 10.0f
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
    std::ostringstream mindsetPayload;
    mindsetPayload << "Bot: " << bot->GetName()
                   << "|Claimed: " << (isClaimed ? "CLAIMED" : "RELEASED")
                   << "|Bridge: " << (isClaimed ? "DISCONNECTED" : "CONNECTED")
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
    apiPayload << "Bot: " << bot->GetName()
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
    if (sAFLiveState->GetLastAction(botGuid, lastAction) && !lastAction.text.empty())
        AzerothFriendShared::SendTelemetry(bot, "FRIEND_HISTORY", lastAction.text, targetPlayer);

    std::ostringstream players;
    for (auto const& entry : sObjectAccessor.GetPlayers())
    {
        Player* other = entry.second;
        if (other && other != bot && other->IsInWorld() && bot->IsWithinDistInMap(other, sAzerothFriendConfig->scanRadius))
            players << other->GetName() << " | level " << other->GetLevel() << " | HP " << uint32(other->GetHealthPercent())
                    << "% | " << uint32(bot->GetDistance(other)) << " yards\n";
    }
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_PLAYERS", players.str(), targetPlayer);

    std::vector<EntityCandidate> const candidates = CollectNearbyCandidates(bot, master);
    size_t const shown = std::min<size_t>(candidates.size(), sAzerothFriendConfig->maxVisibleEntities);
    std::ostringstream envPayload;
    envPayload << "Scan: " << int(sAzerothFriendConfig->scanRadius) << "y | " << candidates.size() << " in range | showing " << shown;
    for (size_t i = 0; i < shown; ++i)
        envPayload << "|" << candidates[i].type << ": " << candidates[i].name << " (" << int(candidates[i].distance) << "y)";
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_ENV", envPayload.str(), targetPlayer);

    AzerothFriend::LiveStateStatus const status = sAFLiveState->GetStatus();
    AzerothFriend::BridgeDiagnostics const diagnostics = sAFLiveState->GetDiagnostics();
    time_t const now = time(nullptr);
    std::string transport = "OFFLINE";
    if (status.bridgeAuthorized)
        transport = (now - status.lastClientActivity <= 5) ? "LIVE" : "STALLED";
    else if (status.bridgeConnected)
        transport = "HANDSHAKE";

    std::ostringstream diagPayload;
    diagPayload << "Bot: " << bot->GetName()
                << "|Transport: " << transport
                << "|Session: " << status.sessionId
                << "|FramesSent: " << status.framesSent
                << "|Refreshes: " << status.refreshesRequested
                << "|ContextTokens: " << diagnostics.contextTokens
                << "|ContextCeiling: " << sAzerothFriendConfig->contextMaxInputTokens
                << "|RamBytes: " << diagnostics.cacheBytes
                << "|RamCachedBots: " << diagnostics.cacheBots
                << "|RolloutStage: " << sAzerothFriendConfig->rolloutStage;
    if (!diagnostics.lastDiagnostic.empty())
        diagPayload << "|Diagnostic: " << diagnostics.lastDiagnostic;
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_DIAG", diagPayload.str(), targetPlayer);
}
