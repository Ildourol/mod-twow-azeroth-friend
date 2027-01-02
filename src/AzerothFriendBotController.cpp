#include "AzerothFriendBotController.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "Objects/TradeData.h"
#include "Server/Packets/Group.h"
#include "Server/Packets/Npc.h"
#include "Server/Packets/Quest.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendMovement.h"
#include "AzerothFriendNeeds.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendRoute.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendTravel.h"
#include "AzerothFriendWorldIndex.h"
#include "Chat/Chat.h"
#include "Database/DBCStores.h"
#include "Database/DatabaseEnv.h"
#include "Group/Group.h"
#include "LootMgr.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "Maps/PathFinder.h"
#include "Movement/MotionMaster.h"
#include "ObjectAccessor.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/DynamicObject.h"
#include "Objects/GameObject.h"
#include "Objects/Item.h"
#include "ObjectMgr.h"
#include "QuestDef.h"
#include "SharedDefines.h"
#include "Spells/SpellMgr.h"
#include "World.h"

#if HAVE_TORTOISEBOTS
#include "ai/playerbot/LootObjectStack.h"
#include "ai/playerbot/PullAggroEstimatePolicy.h"
#include "ai/playerbot/strategy/values/HazardsValue.h"
#include "CreatureGroups.h"
#include "Group/CreatureLinkingMgr.h"
#include "ai/playerbot/PlayerbotAIConfig.h"
#include "ai/playerbot/strategy/actions/AttackAction.h"
#include "ai/playerbot/strategy/actions/MovementActions.h"
#include "ai/playerbot/strategy/values/LastMovementValue.h"
#include "ai/playerbot/strategy/values/TargetValue.h"
#include "runtime/RunGivenItemRegistry.h"
#include <list>
#include <map>
#include "ai/playerbot/strategy/generic/PullStrategy.h"
#include "ai/playerbot/strategy/values/Formations.h"
#include "ai/playerbot/strategy/values/PositionValue.h"
#include "ai/playerbot/strategy/values/RtiTargetValue.h"
#include "ai/playerbot/strategy/values/Stances.h"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <limits>
#include <list>
#include <mutex>
#include <regex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace AzerothFriendBotController
{
    namespace
    {
        std::mutex s_spreadMutex;
        std::unordered_set<uint32> s_spreadActiveBots;

        std::mutex s_travelMutex;
        std::unordered_map<uint32, AutopilotTrip> s_activeTravels;
        std::unordered_map<uint32, bool> s_stuckLateralFlip;
        constexpr float kFreeRoamActionRange = 120.0f;

#if HAVE_TORTOISEBOTS
        constexpr float kAttackNameRange = 45.0f;
        constexpr float kDirectiveFallbackRange = 35.0f;
        constexpr size_t kMaxAttackPackTargets = 5;
        constexpr auto kAttackPackIdleTimeout = std::chrono::minutes(2);

        struct AttackPack
        {
            ObjectGuid owner;
            uint32 mapId;
            uint32 instanceId;
            ObjectGuid engaged;
            std::deque<ObjectGuid> remaining;
            std::chrono::steady_clock::time_point expires;
        };

        // Pack orders are created, advanced and cancelled on the world thread.
        std::unordered_map<uint32, AttackPack> s_attackPacks;

        std::string NormalizeTokenLower(std::string const& input);
#endif

        struct QuestItemDropCacheEntry
        {
            std::vector<uint32> creatureEntries;
            std::vector<uint32> goEntries;
        };
        std::mutex s_questDropCacheMutex;
        std::unordered_map<uint32, QuestItemDropCacheEntry> s_questDropCache;
        std::deque<uint32> s_questDropCacheOrder;

        std::string ResolveSpellFocusLabel(uint32 focusId, std::string const& fallbackName)
        {
            switch (focusId)
            {
                case 1: return "Anvil";
                case 2: return "Loom";
                case 3: return "Forge";
                case 4: return "Cooking Fire";
                case 8: return "Moonwell";
                case 9: return "Alchemy Lab";
                default: break;
            }
            std::string const idxName = AzerothFriendWorldIndex::SpellFocusName(focusId);
            if (!idxName.empty() && idxName != "a crafting station")
                return idxName;
            return fallbackName;
        }

#if HAVE_TORTOISEBOTS
        struct HostileAreaSurvey
        {
            Player* bot;
            struct Area { float distance; float radius; uint32 spellId; };
            std::vector<Area> areas;
            bool truncated = false;

            void Visit(DynamicObjectMapType& objects)
            {
                for (auto& reference : objects)
                {
                    DynamicObject* object = reference.getSource();
                    if (!object || !object->IsInWorld() || object->GetType() != DYNAMIC_OBJECT_AREA_SPELL ||
                        !bot->IsWithinDistInMap(object, 60.0f) || object->GetRadius() <= 0.0f ||
                        static_cast<int32>(object->GetDuration()) <= 0)
                        continue;
                    WorldObject* caster = object->GetCaster();
                    if (!caster)
                        continue;
                    Unit* casterUnit = object->GetUnitCaster();
                    bool const casterPlayerControlled = casterUnit && casterUnit->GetCharmerOrOwnerPlayerOrPlayerItself() != nullptr;
                    if (casterPlayerControlled && caster->IsFriendlyTo(bot))
                        continue;
                    if (object->GetEffIndex() >= MAX_EFFECT_INDEX)
                        continue;
                    SpellEntry const* spell = sSpellMgr.GetSpellEntry(object->GetSpellId());
                    if (!spell || spell->IsPositiveEffect(object->GetEffIndex()))
                        continue;
                    if (areas.size() == 24)
                    {
                        truncated = true;
                        return;
                    }
                    areas.push_back({bot->GetDistance(object), object->GetRadius(), object->GetSpellId()});
                }
            }

            template<class T> void Visit(GridRefManager<T>&) {}
        };

        // Sample the companion's navmesh walk to the engagement point, falling back to a straight line
        // if PathFinder cannot build a walkable route. Bounded to ai::kAggroWalkSamples points.
        std::vector<ai::AggroPoint> SamplePullWalkTo(Player* bot, ai::AggroPoint const& engage, bool& outFallback)
        {
            outFallback = false;
            std::vector<ai::AggroPoint> rawPath;
            ai::AggroPoint const start{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
            rawPath.push_back(start);

            float const dx = engage.x - start.x;
            float const dy = engage.y - start.y;
            float const dz = engage.z - start.z;
            if ((dx * dx + dy * dy + dz * dz) <= 1.0f)
                return ai::SampleAggroWalk(rawPath);

            PathFinder finder(bot);
            AzerothFriendRoute::Filter(bot, finder);
            bool const calculated = finder.calculate(engage.x, engage.y, engage.z, false);
            uint32 const ptype = static_cast<uint32>(finder.getPathType());
            bool const walkable = calculated && (ptype & PATHFIND_NOPATH) == 0 &&
                (ptype & (PATHFIND_NORMAL | PATHFIND_INCOMPLETE)) != 0 &&
                (ptype & (PATHFIND_NOT_USING_PATH | PATHFIND_SHORTCUT)) == 0;

            size_t const beforePush = rawPath.size();
            Movement::PointsArray const& points = finder.getPath();
            if (walkable && points.size() >= 2)
            {
                for (G3D::Vector3 const& pt : points)
                {
                    if (std::isfinite(pt.x) && std::isfinite(pt.y) && std::isfinite(pt.z))
                        rawPath.push_back(ai::AggroPoint{pt.x, pt.y, pt.z});
                }
            }

            if (rawPath.size() - beforePush < 2)
            {
                rawPath.resize(beforePush);
                outFallback = true;
                rawPath.push_back(engage);
            }

            return ai::SampleAggroWalk(rawPath);
        }

        class AfStuckAction : public ai::MovementAction
        {
        public:
            explicit AfStuckAction(PlayerbotAI* ai) : ai::MovementAction(ai, "af stuck") {}

            bool CallTryPlaceUnstick(ai::LastMovement& lastMove)
            {
                return TryPlaceUnstick(lastMove);
            }
        };
#endif

        void StopActiveTravel(uint32 botGuid, PlayerbotAI* ai)
        {
            std::lock_guard<std::mutex> lock(s_travelMutex);
            auto it = s_activeTravels.find(botGuid);
            if (it != s_activeTravels.end())
            {
                AzerothFriendTravel::Stop(ai, it->second);
                s_activeTravels.erase(it);
            }
        }

        void UpdateActiveTravels()
        {
#if HAVE_TORTOISEBOTS
            std::vector<uint32> guids;
            {
                std::lock_guard<std::mutex> lock(s_travelMutex);
                if (s_activeTravels.empty())
                    return;
                guids.reserve(s_activeTravels.size());
                for (auto const& kv : s_activeTravels)
                    guids.push_back(kv.first);
            }

            uint32_t const nowSec = static_cast<uint32_t>(sWorld.GetGameTime());
            for (uint32 guid : guids)
            {
                Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, guid));
                PlayerbotAI* ai = (bot && bot->IsInWorld()) ? PlayerbotAIStorage::Instance().GetAI(bot) : nullptr;
                if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !ai)
                {
                    StopActiveTravel(guid, ai);
                    continue;
                }

                AutopilotTrip tripCopy;
                {
                    std::lock_guard<std::mutex> lock(s_travelMutex);
                    auto it = s_activeTravels.find(guid);
                    if (it == s_activeTravels.end())
                        continue;
                    tripCopy = it->second;
                }

                std::string note;
                AutopilotTripState const st = AzerothFriendTravel::Update(bot, ai, tripCopy, nowSec, note);
                std::lock_guard<std::mutex> lock(s_travelMutex);
                auto it = s_activeTravels.find(guid);
                if (it != s_activeTravels.end())
                {
                    if (st == AutopilotTripState::Going)
                        it->second = std::move(tripCopy);
                    else
                        s_activeTravels.erase(it);
                }
            }
#endif
        }

        struct QuestRangeCreatureCheck
        {
            Player const* bot;
            float range;
            bool operator()(Creature* c) const
            {
                return c && c->IsInWorld() && bot->IsWithinDistInMap(c, range);
            }
        };

        std::string EscapeJson(std::string const& input)
        {
            std::string out;
            out.reserve(input.size());
            for (char c : input)
            {
                switch (c)
                {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default: out += c; break;
                }
            }
            return out;
        }

        bool ContainsCi(std::string const& haystack, std::string const& needle)
        {
            if (needle.empty())
                return true;
            auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
            return it != haystack.end();
        }

        bool TryParseUint32(std::string const& raw, uint32& outVal)
        {
            if (raw.empty())
                return false;
            for (unsigned char ch : raw)
            {
                if (!std::isdigit(ch))
                    return false;
            }
            try
            {
                size_t pos = 0;
                unsigned long long const parsed = std::stoull(raw, &pos, 10);
                if (pos != raw.size() || parsed > std::numeric_limits<uint32>::max())
                    return false;
                outVal = static_cast<uint32>(parsed);
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        Player* FindPlayerByCounter(uint32 lowGuid)
        {
            if (!lowGuid)
                return nullptr;
            return sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, lowGuid));
        }

        PlayerbotAI* GetVerifiedAi(Player* bot, Player* issuerOverride = nullptr)
        {
#if HAVE_TORTOISEBOTS
            if (!bot)
                return nullptr;
            PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
            if (!ai)
                return nullptr;
            Player* issuer = issuerOverride ? issuerOverride : ai->GetLiveMaster();
            std::string denyReason;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, denyReason))
                return nullptr;
            return ai;
#else
            (void)bot;
            (void)issuerOverride;
            return nullptr;
#endif
        }

#if HAVE_TORTOISEBOTS
        void DisableFollowForFreeRoam(PlayerbotAI* ai)
        {
            if (sAzerothFriendConfig->autonomyFreeRoam)
                ai->ChangeStrategy("-follow", BotState::BOT_STATE_ALL);
        }

        float AttackEngagementRange()
        {
            return sAzerothFriendConfig->autonomyFreeRoam
                ? std::max(kFreeRoamActionRange, sPlayerbotAIConfig.reactDistance)
                : sPlayerbotAIConfig.reactDistance;
        }
#endif

        std::unordered_map<uint64, uint32> sLastEmoteTimestamps;
        std::mutex s_emoteMutex;
        constexpr uint32 MIN_EMOTE_INTERVAL_SEC = 3;

        std::unordered_set<uint32> s_claimedBots;
        std::mutex s_claimMutex;

        enum class NpcInteractionKind
        {
            TalkTo,
            Interact,
            AcceptQuest,
            AcceptQuestByQuery,
            AcceptNearbyEligibleQuests,
            TurnInQuest,
            Sell,
            Buy,
            Repair
        };

        struct PendingNpcInteraction
        {
            uint32 botGuid = 0;
            uint32 masterGuid = 0;
            uint32 mapId = 0;
            uint32 instanceId = 0;
            ObjectGuid targetGuid;
            NpcInteractionKind kind = NpcInteractionKind::TalkTo;
            uint32 questId = 0;
            std::optional<uint32> rewardChoice;
            std::string param;
            uint64 expiresAtMs = 0;
            uint64 nextMoveAtMs = 0;
        };

        std::unordered_map<uint32, PendingNpcInteraction> s_pendingNpcInteractions;
        std::mutex s_pendingNpcMutex;

        uint64 NowSteadyMsNpc()
        {
            return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        }

        void QueuePendingNpcInteraction(Player* bot, Player* master, ObjectGuid targetGuid,
                                        NpcInteractionKind kind, uint32 questId = 0, std::string const& param = "",
                                        std::optional<uint32> rewardChoice = std::nullopt)
        {
            if (!bot || !master || !bot->IsInWorld() || targetGuid.IsEmpty())
                return;
            uint64 const now = NowSteadyMsNpc();
            uint32 const timeoutSec = std::max<uint32>(5, sAzerothFriendConfig->npcInteractApproachTimeoutSeconds);
            PendingNpcInteraction entry;
            entry.botGuid = bot->GetObjectGuid().GetCounter();
            entry.masterGuid = master->GetObjectGuid().GetCounter();
            entry.mapId = bot->GetMapId();
            entry.instanceId = bot->GetInstanceId();
            entry.targetGuid = targetGuid;
            entry.kind = kind;
            entry.questId = questId;
            entry.rewardChoice = rewardChoice;
            entry.param = param;
            entry.expiresAtMs = now + static_cast<uint64>(timeoutSec) * 1000ULL;
            entry.nextMoveAtMs = now + 1500ULL;
            AzerothFriendAiControl::AcquireNpcHold(bot, timeoutSec + 12);
            std::lock_guard<std::mutex> lock(s_pendingNpcMutex);
            s_pendingNpcInteractions[entry.botGuid] = std::move(entry);
        }
    }

    bool HasPendingNpcInteraction(uint32 botGuid)
    {
        if (!botGuid)
            return false;
        uint64 const now = NowSteadyMsNpc();
        std::lock_guard<std::mutex> lock(s_pendingNpcMutex);
        auto it = s_pendingNpcInteractions.find(botGuid);
        return it != s_pendingNpcInteractions.end() && now < it->second.expiresAtMs;
    }

    void CancelPendingNpcInteraction(uint32 botGuid)
    {
        if (!botGuid)
            return;
        {
            std::lock_guard<std::mutex> lock(s_pendingNpcMutex);
            s_pendingNpcInteractions.erase(botGuid);
        }
        PlayerbotAI* ai = nullptr;
#if HAVE_TORTOISEBOTS
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            if (bot->IsInWorld())
                ai = PlayerbotAIStorage::Instance().GetAI(bot);
#endif
        StopActiveTravel(botGuid, ai);
    }

    void ClearPendingNpcInteractions()
    {
#if HAVE_TORTOISEBOTS
        s_attackPacks.clear();
#endif
        {
            std::lock_guard<std::mutex> lock(s_pendingNpcMutex);
            s_pendingNpcInteractions.clear();
        }
        std::lock_guard<std::mutex> lock(s_travelMutex);
        for (auto& kv : s_activeTravels)
        {
            PlayerbotAI* ai = nullptr;
#if HAVE_TORTOISEBOTS
            if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, kv.first)))
                if (bot->IsInWorld())
                    ai = PlayerbotAIStorage::Instance().GetAI(bot);
#endif
            AzerothFriendTravel::Stop(ai, kv.second);
        }
        s_activeTravels.clear();
    }

    bool MoveToNpcInteractRangeCoords(Player* bot, float x, float y, float z)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive())
            return false;
        if (std::isnan(x) || std::isnan(y) || std::isnan(z) ||
            std::isinf(x) || std::isinf(y) || std::isinf(z))
            return false;

        float const approachDist = std::min(3.0f, std::max(1.0f, sAzerothFriendConfig->npcInteractApproachDistance));
        float const dx = bot->GetPositionX() - x;
        float const dy = bot->GetPositionY() - y;
        float const dist2d = std::sqrt(dx * dx + dy * dy);
        float const angle = (dist2d > 0.01f) ? std::atan2(dy, dx) : bot->GetOrientation();
        float const destX = x + std::cos(angle) * approachDist;
        float const destY = y + std::sin(angle) * approachDist;

        if (MoveTo(bot, destX, destY, z, 0.0f))
            return true;
#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = GetVerifiedAi(bot); ai && AzerothFriendMovement::MoveTo(ai, destX, destY, z, true))
        {
            DisableFollowForFreeRoam(ai);
            return true;
        }
#endif
        return false;
    }

    bool MoveToNpcInteractRange(Player* bot, WorldObject const* target)
    {
        if (!bot || !target || !target->IsInWorld() || target->GetMap() != bot->GetMap())
            return false;
        return MoveToNpcInteractRangeCoords(bot, target->GetPositionX(), target->GetPositionY(), target->GetPositionZ());
    }

    bool MoveTo(Player* bot, float x, float y, float z, float range)
    {
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
            return false;

        if (std::isnan(x) || std::isnan(y) || std::isnan(z) || std::isinf(x) || std::isinf(y) || std::isinf(z))
            return false;

        float const dx = x - bot->GetPositionX();
        float const dy = y - bot->GetPositionY();
        float const dz = z - bot->GetPositionZ();
        float const dist = std::sqrt(dx * dx + dy * dy + dz * dz);

        bool const accepted = dist <= range || AzerothFriendPlayerbotActions::MoveToCoords(bot, x, y, z, range);
#if HAVE_TORTOISEBOTS
        if (accepted)
            DisableFollowForFreeRoam(ai);
#endif
        return accepted;
    }

#if HAVE_TORTOISEBOTS
    namespace
    {
        class ExplicitTargetAttack : public ai::AttackAction
        {
        public:
            using ai::AttackAction::AttackAction;
            using ai::AttackAction::Attack;
        };

        bool EngageExactTarget(Player* bot, PlayerbotAI* ai, Player* owner, Unit* target)
        {
            if (!bot || !ai || !target || !target->IsInWorld() ||
                target->GetMap() != bot->GetMap() || !target->IsAlive() ||
                !bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
                return false;

            ExplicitTargetAttack order(ai, "azerothfriend attack");
            if (!order.isPossible())
                return false;

            ai->EndPullWindow("order");
            CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
            AzerothFriendAiControl::ClearNpcHold(bot, "come");
            ai->DropQueuedMovementOrders();
            ai->EndStayForOrder();
            ai->ChangeStrategy("-wait for attack,-passive", BotState::BOT_STATE_ALL);
            auto* context = ai->GetAiObjectContext();
            if (auto* wait = context->GetValue<uint8>("wait for attack time"))
                wait->Set(0);

            if (!order.Attack(owner ? owner : bot, target, AttackEngagementRange(), true))
                return false;

            DisableFollowForFreeRoam(ai);
            ObjectGuid const guid = target->GetObjectGuid();
            bot->SetSelectionGuid(guid);
            context->GetValue<ObjectGuid>("attack target")->Set(guid);
            context->GetValue<ObjectGuid>("explicit attack target")->Set(guid);
            context->GetValue<ObjectGuid>("automated attack target")->Set(ObjectGuid());
            context->GetValue<std::map<ObjectGuid, uint32>&>("unreachable targets")->Get().erase(guid);
            context->GetValue<std::map<ObjectGuid, ai::RunnerLedgeEntry>&>("runners let go")->Get().erase(guid);
            context->GetValue<std::map<ObjectGuid, uint32>&>("keepout set aside")->Get().erase(guid);
            if (target->IsCreature())
                context->GetValue<std::map<uint32, uint32>&>("unreachable entries")->Get().erase(target->GetEntry());
            context->GetValue<bool>("invalid target", "current target")->Reset();
            context->GetValue<std::list<ObjectGuid>>("attackers")->Reset();
            context->GetValue<std::list<ObjectGuid>>("attackers", 1)->Reset();
            context->GetValue<std::list<ObjectGuid>>("possible attack targets")->Reset();
            context->GetValue<Unit*>("dps target")->Reset();
            context->GetValue<Unit*>("tank target")->Reset();
            context->GetValue<bool>("has attackers")->Reset();
            return true;
        }

        bool IsAttackPackTarget(Player* bot, Unit* target, float range)
        {
            if (!target || target == bot || !target->IsInWorld() || !target->IsAlive() ||
                !bot->IsWithinDistInMap(target, range) || !bot->IsHostileTo(target) ||
                !bot->IsValidAttackTarget(target) ||
                target->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE))
                return false;

            if (Creature* creature = target->ToCreature())
            {
                if (creature->IsInEvadeMode() || creature->IsEvadeBecauseTargetNotReachable())
                    return false;
                if (CreatureInfo const* info = creature->GetCreatureInfo())
                    return info->type != CREATURE_TYPE_CRITTER;
            }
            return true;
        }

        bool AdvanceAttackPack(Player* bot, PlayerbotAI* ai, AttackPack& pack)
        {
            while (!pack.remaining.empty())
            {
                ObjectGuid const guid = pack.remaining.front();
                pack.remaining.pop_front();
                Unit* target = bot->GetMap()->GetUnit(guid);
                if (IsAttackPackTarget(bot, target, AttackEngagementRange()) &&
                    EngageExactTarget(bot, ai, ai->GetLiveMaster(), target))
                {
                    pack.engaged = guid;
                    pack.expires = std::chrono::steady_clock::now() + kAttackPackIdleTimeout;
                    return true;
                }
            }
            return false;
        }

        void UpdateAttackPacks()
        {
            if (!sAzerothFriendConfig->enable)
            {
                s_attackPacks.clear();
                return;
            }

            auto const now = std::chrono::steady_clock::now();
            for (auto it = s_attackPacks.begin(); it != s_attackPacks.end();)
            {
                AttackPack& pack = it->second;
                Player* bot = FindPlayerByCounter(it->first);
                PlayerbotAI* ai = bot && bot->IsInWorld() && bot->IsAlive() && !bot->IsTaxiFlying() &&
                    bot->GetMapId() == pack.mapId && bot->GetInstanceId() == pack.instanceId &&
                    (bot->IsInCombat() || now < pack.expires) ? GetVerifiedAi(bot) : nullptr;
                Player* owner = ai ? ai->GetLiveMaster() : nullptr;
                if (!owner || owner->GetObjectGuid() != pack.owner || AzerothFriendBotAdapter::HasNativeDungeonRun(bot) ||
                    AzerothFriendAiControl::HasActiveNpcHold(it->first) ||
                    ai->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT) ||
                    ai->HasStrategy("passive", BotState::BOT_STATE_COMBAT) ||
                    (sAzerothFriendConfig->autonomyFreeRoam && ai->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT)))
                {
                    it = s_attackPacks.erase(it);
                    continue;
                }

                ObjectGuid const ordered = ai->GetAiObjectContext()->GetValue<ObjectGuid>("explicit attack target")->Get();
                Unit* engaged = bot->GetMap()->GetUnit(pack.engaged);
                bool const engagedIsViable = IsAttackPackTarget(bot, engaged, AttackEngagementRange());
                if ((ordered && ordered != pack.engaged) || (!ordered && engagedIsViable))
                {
                    it = s_attackPacks.erase(it);
                    continue;
                }
                if (bot->IsInCombat())
                    pack.expires = now + kAttackPackIdleTimeout;
                if (bot->IsInCombat() || engagedIsViable || AzerothFriendAiControl::IsLeased(bot))
                {
                    ++it;
                    continue;
                }

                if (AdvanceAttackPack(bot, ai, pack) && !pack.remaining.empty())
                    ++it;
                else
                    it = s_attackPacks.erase(it);
            }
        }

        bool ExecuteNpcGossipWithFallback(Player* bot, PlayerbotAI* ai, Creature* targetNpc)
        {
            if (!bot || !ai || !targetNpc)
                return false;

            bot->SetFacingToObject(targetNpc);
            bot->SetTargetGuid(targetNpc->GetObjectGuid());
            WorldPacket p;
            p << targetNpc->GetObjectGuid();
            ai::Event event("gossip hello", p);
            if (ai->DoSpecificAction("gossip hello", event))
                return true;

            // Fallback when gossip_menu_id has no gossip items on a valid vendor/trainer/questgiver/service NPC.
            constexpr uint32 kDirectServiceFlags =
                UNIT_NPC_FLAG_VENDOR | UNIT_NPC_FLAG_REPAIR | UNIT_NPC_FLAG_TRAINER |
                UNIT_NPC_FLAG_QUESTGIVER | UNIT_NPC_FLAG_INNKEEPER | UNIT_NPC_FLAG_BANKER |
                UNIT_NPC_FLAG_FLIGHTMASTER | UNIT_NPC_FLAG_AUCTIONEER | UNIT_NPC_FLAG_STABLEMASTER;
            if (targetNpc->HasFlag(UNIT_NPC_FLAGS, kDirectServiceFlags) || targetNpc->IsQuestGiver())
            {
                if (bot->GetNPCIfCanInteractWith(targetNpc->GetObjectGuid(), UNIT_NPC_FLAG_NONE) != nullptr)
                {
                    if (bot->GetSession())
                    {
                        WorldPackets::Npc::GossipHello p1;
                        p1.npcGuid = targetNpc->GetObjectGuid();
                        bot->GetSession()->HandleGossipHelloOpcode(p1);
                    }
                    bot->TalkedToCreature(targetNpc->GetEntry(), targetNpc->GetObjectGuid());
                    return true;
                }
            }
            return false;
        }
    }
#endif

    bool AttackCreature(Player* bot, Creature* target)
    {
#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        return ai && EngageExactTarget(bot, ai, ai->GetLiveMaster(), target);
#else
        return false;
#endif
    }

    bool Attack(Player* bot, uint32 targetGuid)
    {
#if HAVE_TORTOISEBOTS
        if (!bot || !bot->GetMap() || !targetGuid)
            return false;

        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;
        Unit* target = FindPlayerByCounter(targetGuid);
        if (!target)
        {
            float const range = AttackEngagementRange();
            std::list<Creature*> nearby;
            MaNGOS::AnyUnitInObjectRangeCheck check(bot, range);
            MaNGOS::CreatureListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
            Cell::VisitGridObjects(bot, searcher, range);
            for (Creature* creature : nearby)
            {
                if (creature->GetObjectGuid().GetCounter() == targetGuid)
                {
                    target = creature;
                    break;
                }
            }
        }
        return EngageExactTarget(bot, ai, ai->GetLiveMaster(), target);
#else
        return false;
#endif
    }

    bool AttackMultipleTargets(Player* bot, std::vector<uint32> const& targetGuids,
                               std::string const& nameQuery, std::string& outMessage)
    {
        return AttackMultipleTargets(bot, targetGuids, std::vector<std::string>{nameQuery}, outMessage);
    }

    bool AttackMultipleTargets(Player* bot, std::vector<uint32> const& targetGuids,
                               std::vector<std::string> const& nameQueries, std::string& outMessage,
                               bool allowDirectiveFallback)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)targetGuids;
        (void)nameQueries;
        (void)allowDirectiveFallback;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        Player* owner = ai ? ai->GetLiveMaster() : nullptr;
        if (!owner || !bot->IsAlive() || !bot->GetMap() || bot->IsTaxiFlying())
        {
            outMessage = "attack: bot cannot engage or has no verified owner.";
            return false;
        }
        if (AzerothFriendBotAdapter::HasNativeDungeonRun(bot))
        {
            outMessage = "attack: a native dungeon run controls the companion.";
            return false;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        AzerothFriendAiControl::ClearNpcHold(bot, "combat_direction");

        std::vector<std::string> names;
        bool anyNearbyHostile = false;
        for (std::string const& query : nameQueries)
        {
            std::string name = NormalizeTokenLower(query);
            if (name == "*")
            {
                anyNearbyHostile = true;
                continue;
            }
            if (name.empty())
                continue;
            names.push_back(name);
            // Owner directions often refer to a type of mob in the plural.
            if (name.size() >= 6 && name.compare(name.size() - 6, 6, "wolves") == 0)
                names.push_back(name.substr(0, name.size() - 6) + "wolf");
            else if (name.size() >= 4 && name.back() == 's' && name[name.size() - 2] != 's')
                names.push_back(name.substr(0, name.size() - 1));
        }

        bool const freeRoam = sAzerothFriendConfig->autonomyFreeRoam;
        float const nameRange = freeRoam ? kFreeRoamActionRange : kAttackNameRange;
        float const fallbackRange = freeRoam ? kFreeRoamActionRange : kDirectiveFallbackRange;
        float const engagementRange = AttackEngagementRange();
        float const scanRange = targetGuids.empty() ? nameRange : std::max(nameRange, engagementRange);
        std::list<Unit*> nearby;
        MaNGOS::AnyUnitInObjectRangeCheck check(bot, scanRange);
        MaNGOS::UnitListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
        Cell::VisitGridObjects(bot, searcher, scanRange);
        Cell::VisitWorldObjects(bot, searcher, scanRange);

        std::vector<Unit*> matches;
        std::unordered_set<uint32> const guidSet(targetGuids.begin(), targetGuids.end());
        std::unordered_set<ObjectGuid> seen;
        Unit* fallback = nullptr;
        for (Unit* target : nearby)
        {
            if (!IsAttackPackTarget(bot, target, scanRange) || !seen.insert(target->GetObjectGuid()).second)
                continue;

            float const distance = bot->GetDistance(target);
            if (distance <= fallbackRange && (!fallback || distance < bot->GetDistance(fallback)))
                fallback = target;

            bool match = distance <= engagementRange && guidSet.count(target->GetObjectGuid().GetCounter()) != 0;
            if (!match && distance <= nameRange)
            {
                match = anyNearbyHostile && target->IsCreature();
                if (!match && !names.empty())
                {
                    std::string const name = NormalizeTokenLower(target->GetName());
                    match = std::any_of(names.begin(), names.end(),
                        [&name](std::string const& query) { return name.find(query) != std::string::npos; });
                }
            }
            if (match)
                matches.push_back(target);
        }

        std::sort(matches.begin(), matches.end(), [bot](Unit* left, Unit* right)
        {
            return bot->GetDistance(left) < bot->GetDistance(right);
        });
        if (matches.size() > kMaxAttackPackTargets)
            matches.resize(kMaxAttackPackTargets);

        bool usedFallback = false;
        if (matches.empty() && allowDirectiveFallback && fallback && sAFLiveState)
        {
            AzerothFriend::BotControlRecord control;
            if (sAFLiveState->GetBotControl(botGuid, control) &&
                (control.standingDirectiveKind == "grind" || control.standingDirectiveKind == "attack_en_route"))
            {
                matches.push_back(fallback);
                usedFallback = true;
            }
        }
        if (matches.empty())
        {
            outMessage = "attack: no matching live, attackable hostile targets in range.";
            return false;
        }

        AttackPack pack{owner->GetObjectGuid(), bot->GetMapId(), bot->GetInstanceId(), {}, {}, {}};
        for (Unit* target : matches)
            pack.remaining.push_back(target->GetObjectGuid());

        if (!AdvanceAttackPack(bot, ai, pack))
        {
            outMessage = "attack: TortoiseBots could not engage any matching target.";
            return false;
        }

        Unit* primary = bot->GetMap()->GetUnit(pack.engaged);
        outMessage = usedFallback ? "attack: engaging nearby fallback " : "attack: engaging ";
        outMessage += primary ? primary->GetName() : "target";
        if (!pack.remaining.empty())
        {
            outMessage += " with " + std::to_string(pack.remaining.size()) + " more queued";
            s_attackPacks.insert_or_assign(botGuid, std::move(pack));
        }
        else
            CancelAttackPack(botGuid);
        outMessage += ".";
        return true;
#endif
    }

    bool HasActiveAttackPack(uint32 botGuid)
    {
#if HAVE_TORTOISEBOTS
        return s_attackPacks.find(botGuid) != s_attackPacks.end();
#else
        (void)botGuid;
        return false;
#endif
    }

    void CancelAttackPack(uint32 botGuid)
    {
#if HAVE_TORTOISEBOTS
        s_attackPacks.erase(botGuid);
#else
        (void)botGuid;
#endif
    }

    bool CastSpell(Player* bot, uint32 spellId, uint32 targetGuid, Unit* resolvedTarget)
    {
#if HAVE_TORTOISEBOTS
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !spellId || !bot->HasSpell(spellId))
            return false;

        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        SpellEntry const* spellInfo = sSpellMgr.GetSpellEntry(spellId);
        if (!spellInfo || spellInfo->IsPassiveSpell() || bot->HasSpellCooldown(spellId))
            return false;

        Unit* target = resolvedTarget;
        if (!target && targetGuid && bot->GetMap())
        {
            Unit* cand = AzerothFriendShared::FindCreatureByCounter(bot, targetGuid);
            Unit* player = FindPlayerByCounter(targetGuid);
            if (cand && player)
                return false;
            target = cand ? cand : player;
            if (!target)
                return false;
        }

        if (!target)
        {
            if (!Spells::IsPositiveSpell(spellId))
            {
                target = bot->GetSelectedUnit();
                if (!target)
                {
                    if (Player* master = ai->GetLiveMaster())
                        target = master->GetSelectedUnit();
                }
                if (!target)
                    target = bot->GetVictim();

                if (!target || !target->IsAlive() || !bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
                    return false;
            }
            else
            {
                Unit* selected = bot->GetSelectedUnit();
                if (selected && selected->IsAlive() && bot->IsFriendlyTo(selected))
                    target = selected;
                else
                    target = bot;
            }
        }

        if (!target || !target->IsInWorld() || target->GetMap() != bot->GetMap() ||
            !bot->IsWithinLOSInMap(target))
            return false;

        bot->SetFacingToObject(target);

        if (ai->CanCastSpell(spellId, target, 0, true))
            return ai->CastSpell(spellId, target);

#endif
        return false;
    }

    uint32 ResolveSpellId(Player* bot, std::string const& spellName, uint8 rank)
    {
        if (!bot || spellName.empty())
            return 0;

        std::string cleanName = spellName;
        uint8 parsedRank = rank;
        size_t rankPos = cleanName.find("Rank ");
        if (rankPos == std::string::npos)
            rankPos = cleanName.find("rank ");
        if (rankPos != std::string::npos)
        {
            std::string const numStr = cleanName.substr(rankPos + 5);
            uint32 parsedVal = 0;
            if (TryParseUint32(numStr, parsedVal) && parsedVal <= std::numeric_limits<uint8>::max())
                parsedRank = static_cast<uint8>(parsedVal);
            cleanName = cleanName.substr(0, rankPos);
            while (!cleanName.empty() && (cleanName.back() == ' ' || cleanName.back() == '(' || cleanName.back() == ':'))
                cleanName.pop_back();
        }

        auto strEqualsCi = [](std::string const& a, std::string const& b) -> bool
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            }
            return true;
        };

        uint32 bestLearnedSpellId = 0;
        uint8 highestLearnedRank = 0;

        for (auto const& pair : bot->GetSpellMap())
        {
            if (pair.second.state != PLAYERSPELL_REMOVED && pair.second.active)
            {
                SpellEntry const* info = sSpellMgr.GetSpellEntry(pair.first);
                if (info && !info->SpellName[0].empty() && strEqualsCi(info->SpellName[0], cleanName))
                {
                    uint8 const r = static_cast<uint8>(sSpellMgr.GetSpellRank(info->Id));
                    if (parsedRank > 0)
                    {
                        if (r == parsedRank)
                            return info->Id;
                    }
                    if (r >= highestLearnedRank)
                    {
                        highestLearnedRank = r;
                        bestLearnedSpellId = info->Id;
                    }
                }
            }
        }

        return parsedRank ? 0 : bestLearnedSpellId;
    }

    bool Interact(Player* bot, uint32 targetGuid)
    {
#if HAVE_TORTOISEBOTS
        if (!bot || !bot->GetMap() || !targetGuid)
            return false;

        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        if (Creature* c = AzerothFriendShared::FindCreatureByCounter(bot, targetGuid))
        {
            if (bot->GetDistance(c) > INTERACTION_DISTANCE)
            {
                if (MoveToNpcInteractRange(bot, c))
                {
                    QueuePendingNpcInteraction(bot, ai->GetLiveMaster(), c->GetObjectGuid(), NpcInteractionKind::Interact);
                    return true;
                }
                return false;
            }

            bot->SetFacingToObject(c);
            bool const ok = ExecuteNpcGossipWithFallback(bot, ai, c);
            if (ok)
                AzerothFriendAiControl::AcquireNpcHold(bot);
            return ok;
        }

        if (GameObject* go = AzerothFriendShared::FindGameObjectByCounter(bot, targetGuid))
        {
            if (bot->GetDistance(go) > INTERACTION_DISTANCE)
            {
                if (MoveToNpcInteractRange(bot, go))
                {
                    QueuePendingNpcInteraction(bot, ai->GetLiveMaster(), go->GetObjectGuid(), NpcInteractionKind::Interact);
                    return true;
                }
                return false;
            }

            bot->SetFacingToObject(go);
            GameObjectInfo const* goInfo = go->GetGOInfo();
            ai::Event event("", goInfo ? goInfo->name : "");
            return ai->DoSpecificAction("use", event);
        }


#endif
        return false;
    }

    bool TalkToNpc(Player* bot, Player* master, std::string const& targetQuery, std::string const& kind, std::string& outMessage)
    {
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !ai)
        {
            outMessage = "talk_to: companion is unavailable, dead, or ownership verification failed.";
            return false;
        }

        auto toLowerStr = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            return s;
        };
        auto trimStr = [](std::string s) {
            size_t const start = s.find_first_not_of(" \t\r\n");
            if (start == std::string::npos)
                return std::string();
            size_t const end = s.find_last_not_of(" \t\r\n");
            return s.substr(start, end - start + 1);
        };

        std::string const trimmedQuery = trimStr(targetQuery);
        std::string const queryLower = toLowerStr(trimmedQuery);
        std::string const kindLower = toLowerStr(trimStr(kind));

        auto npcFlagForKind = [](std::string const& k) -> uint32 {
            if (k == "vendor" || k == "merchant") return UNIT_NPC_FLAG_VENDOR;
            if (k == "repair") return UNIT_NPC_FLAG_REPAIR;
            if (k == "trainer") return UNIT_NPC_FLAG_TRAINER;
            if (k == "innkeeper" || k == "inn") return UNIT_NPC_FLAG_INNKEEPER;
            if (k == "banker" || k == "bank") return UNIT_NPC_FLAG_BANKER;
            if (k == "questgiver" || k == "quest") return UNIT_NPC_FLAG_QUESTGIVER;
            if (k == "gossip") return UNIT_NPC_FLAG_GOSSIP;
            if (k == "flightmaster" || k == "flight") return UNIT_NPC_FLAG_FLIGHTMASTER;
            if (k == "auctioneer" || k == "ah") return UNIT_NPC_FLAG_AUCTIONEER;
            if (k == "stablemaster" || k == "stable") return UNIT_NPC_FLAG_STABLEMASTER;
            return UNIT_NPC_FLAG_NONE;
        };

        uint32 const requiredFlag = npcFlagForKind(kindLower);
        float const scanRange = sAzerothFriendConfig->autonomyFreeRoam ? kFreeRoamActionRange : 60.0f;
        float const approachRange = sAzerothFriendConfig->autonomyFreeRoam ? kFreeRoamActionRange : 100.0f;
        Creature* targetNpc = nullptr;

        if (queryLower.empty() || queryLower == "target" || queryLower == "selected" || queryLower == "npc")
        {
            Unit* selected = master ? master->GetSelectedUnit() : nullptr;
            if (!selected)
                selected = bot->GetSelectedUnit();
            if (!selected)
            {
                outMessage = "talk_to: no friendly NPC selected or specified.";
                return false;
            }
            targetNpc = selected->ToCreature();
            if (!targetNpc)
            {
                outMessage = "talk_to: selected target is not an NPC.";
                return false;
            }
            if (!targetNpc->IsInWorld() || targetNpc->GetMap() != bot->GetMap() ||
                targetNpc->GetMapId() != bot->GetMapId() || targetNpc->GetInstanceId() != bot->GetInstanceId())
            {
                outMessage = "talk_to: selected NPC is not on the same map.";
                return false;
            }
            if (!targetNpc->IsAlive())
            {
                outMessage = "talk_to: selected NPC " + std::string(targetNpc->GetName()) + " is dead.";
                return false;
            }
            if (bot->IsHostileTo(targetNpc))
            {
                outMessage = "talk_to: selected NPC " + std::string(targetNpc->GetName()) + " is hostile.";
                return false;
            }
        }
        else
        {
            bool isNumeric = !trimmedQuery.empty() && std::all_of(trimmedQuery.begin(), trimmedQuery.end(), [](unsigned char ch) {
                return std::isdigit(ch) != 0;
            });
            if (isNumeric)
            {
                uint32 const numericId = static_cast<uint32>(std::strtoul(trimmedQuery.c_str(), nullptr, 10));
                if (numericId > 0)
                {
                    if (Creature* byGuid = AzerothFriendShared::FindCreatureByCounter(bot, numericId))
                    {
                        if (byGuid->IsInWorld() && byGuid->GetInstanceId() == bot->GetInstanceId() &&
                            byGuid->IsAlive() && !bot->IsHostileTo(byGuid))
                        {
                            targetNpc = byGuid;
                        }
                    }
                    if (!targetNpc)
                    {
                        std::list<Creature*> nearby;
                        QuestRangeCreatureCheck cCheck{ bot, scanRange };
                        MaNGOS::CreatureListSearcher<QuestRangeCreatureCheck> cSearcher(nearby, cCheck);
                        Cell::VisitGridObjects(bot, cSearcher, scanRange);
                        float bestDist = scanRange + 1.0f;
                        for (Creature* c : nearby)
                        {
                            if (!c || !c->IsAlive() || bot->IsHostileTo(c) || c->GetInstanceId() != bot->GetInstanceId())
                                continue;
                            if (c->GetEntry() != numericId)
                                continue;
                            float const d = bot->GetDistance(c);
                            if (d < bestDist)
                            {
                                bestDist = d;
                                targetNpc = c;
                            }
                        }
                    }
                }
                if (!targetNpc)
                {
                    outMessage = "talk_to: no nearby friendly NPC found for id " + trimmedQuery + ".";
                    return false;
                }
            }
            else
            {
                std::list<Creature*> nearby;
                QuestRangeCreatureCheck cCheck{ bot, scanRange };
                MaNGOS::CreatureListSearcher<QuestRangeCreatureCheck> cSearcher(nearby, cCheck);
                Cell::VisitGridObjects(bot, cSearcher, scanRange);

                Creature* bestExact = nullptr;
                float bestExactDist = scanRange + 1.0f;
                Creature* bestSub = nullptr;
                float bestSubDist = scanRange + 1.0f;
                Creature* bestFlag = nullptr;
                float bestFlagDist = scanRange + 1.0f;
                uint32 const queryServiceFlag = npcFlagForKind(queryLower);

                for (Creature* c : nearby)
                {
                    if (!c || !c->IsAlive() || bot->IsHostileTo(c) || c->GetInstanceId() != bot->GetInstanceId())
                        continue;
                    if (requiredFlag != UNIT_NPC_FLAG_NONE && !c->HasFlag(UNIT_NPC_FLAGS, requiredFlag))
                        continue;

                    float const d = bot->GetDistance(c);
                    std::string const cNameLower = toLowerStr(c->GetName());
                    if (cNameLower == queryLower)
                    {
                        if (d < bestExactDist)
                        {
                            bestExactDist = d;
                            bestExact = c;
                        }
                    }
                    else if (cNameLower.find(queryLower) != std::string::npos)
                    {
                        if (d < bestSubDist)
                        {
                            bestSubDist = d;
                            bestSub = c;
                        }
                    }
                    else if (queryServiceFlag != UNIT_NPC_FLAG_NONE && c->HasFlag(UNIT_NPC_FLAGS, queryServiceFlag))
                    {
                        if (d < bestFlagDist)
                        {
                            bestFlagDist = d;
                            bestFlag = c;
                        }
                    }
                }

                targetNpc = bestExact ? bestExact : (bestSub ? bestSub : bestFlag);
                if (!targetNpc)
                {
                    outMessage = "talk_to: no nearby friendly NPC matching '" + trimmedQuery + "'.";
                    return false;
                }
            }
        }

        if (requiredFlag != UNIT_NPC_FLAG_NONE && !targetNpc->HasFlag(UNIT_NPC_FLAGS, requiredFlag))
        {
            outMessage = "talk_to: " + std::string(targetNpc->GetName()) + " does not offer " + kindLower + ".";
            return false;
        }
        if (targetNpc->GetUInt32Value(UNIT_NPC_FLAGS) == 0 && !targetNpc->IsQuestGiver())
        {
            outMessage = "talk_to: " + std::string(targetNpc->GetName()) + " has no dialogue or service.";
            return false;
        }

        float const dist = bot->GetDistance(targetNpc);
        bool const inRange = (bot->GetNPCIfCanInteractWith(targetNpc->GetObjectGuid(), UNIT_NPC_FLAG_NONE) != nullptr) ||
                             (dist <= INTERACTION_DISTANCE);
        if (!inRange)
        {
            if (dist > approachRange)
            {
                outMessage = "talk_to: " + std::string(targetNpc->GetName()) + " is out of interaction range (" +
                             std::to_string(static_cast<uint32>(std::round(dist))) + "y).";
                return false;
            }
            bool const moved = MoveToNpcInteractRange(bot, targetNpc);
            if (moved)
                QueuePendingNpcInteraction(bot, master, targetNpc->GetObjectGuid(), NpcInteractionKind::TalkTo, 0, kindLower);
            outMessage = moved
                ? ("talk_to: moving to " + std::string(targetNpc->GetName()) + " (" +
                   std::to_string(static_cast<uint32>(std::round(dist))) + "y).")
                : ("talk_to: failed to move to " + std::string(targetNpc->GetName()) + ".");
            return moved;
        }

        bot->SetFacingToObject(targetNpc);
        bot->SetTargetGuid(targetNpc->GetObjectGuid());
#if HAVE_TORTOISEBOTS
        bool const ok = ExecuteNpcGossipWithFallback(bot, ai, targetNpc);
        if (ok)
        {
            if (kindLower == "trainer" && targetNpc->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_TRAINER))
                AzerothFriendPlayerbotActions::DoAction(bot, "trainer", "learn");
            DisableFollowForFreeRoam(ai);
            AzerothFriendAiControl::AcquireNpcHold(bot);
        }
        outMessage = ok
            ? ("talk_to: talked to " + std::string(targetNpc->GetName()) + ".")
            : ("talk_to: failed to talk to " + std::string(targetNpc->GetName()) + ".");
        return ok;
#else
        outMessage = "talk_to: TortoiseBots support not compiled.";
        return false;
#endif
    }

    bool Loot(Player* bot)
    {
        return AzerothFriendPlayerbotActions::DoAction(bot, "loot");
    }

    bool AcceptQuest(Player* bot, uint32 questId)
    {
        std::string unused;
        return AcceptQuest(bot, questId, unused, nullptr);
    }

    bool Say(Player* bot, std::string const& message, std::string const& channel)
    {
        if (!bot || !bot->IsInWorld() || message.empty() || !GetVerifiedAi(bot))
            return false;

        std::string sanitized;
        sanitized.reserve(std::min<size_t>(message.size(), 255));
        for (char ch : message)
        {
            if (ch == '\r' || ch == '\n')
                sanitized += ' ';
            else
                sanitized += ch;
            if (sanitized.size() >= 255)
                break;
        }
        if (channel == "yell")
            bot->Yell(sanitized.c_str(), LANG_UNIVERSAL);
        else
            bot->Say(sanitized.c_str(), LANG_UNIVERSAL);

        return true;
    }

    bool Follow(Player* bot, Player* master)
    {
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !ai)
            return false;

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "follow");

#if HAVE_TORTOISEBOTS
        if (sAzerothFriendConfig->autonomyFreeRoam)
        {
            AzerothFriendHunt::CancelHuntForOrder(bot, "follow order", false);
            CancelAttackPack(bot->GetObjectGuid().GetCounter());
        }
        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        if (ai->GetAiObjectContext())
        {
            if (auto* manualFollow = ai->GetAiObjectContext()->GetValue<ai::GuidPosition>("manual follow target"))
                manualFollow->Reset();
        }
        ai->DropQueuedMovementOrders();
        if (MotionMaster* mm = bot->GetMotionMaster())
            mm->Clear(false);
        if (AzerothFriendPlayerbotActions::DoAction(bot, "follow chat shortcut"))
            return true;
#endif
        if (AzerothFriendPlayerbotActions::FollowMaster(bot))
            return true;

        return ExecutePlayerbotCommand(bot, "follow", master);
    }

    bool Stop(Player* bot)
    {
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !ai)
            return false;

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "stop");

#if HAVE_TORTOISEBOTS
        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        if (ai->GetAiObjectContext())
        {
            if (auto* manualFollow = ai->GetAiObjectContext()->GetValue<ai::GuidPosition>("manual follow target"))
                manualFollow->Reset();
        }
        ai->DropQueuedMovementOrders();
        AzerothFriendMovement::Stop(ai);
        if (AzerothFriendPlayerbotActions::DoAction(bot, "stay chat shortcut"))
        {
            AzerothFriendMovement::Stop(ai);
            return true;
        }
#endif
        if (AzerothFriendPlayerbotActions::StopMovement(bot))
        {
#if HAVE_TORTOISEBOTS
            AzerothFriendMovement::Stop(ai);
#endif
            return true;
        }

        return ExecutePlayerbotCommand(bot, "stay");
    }

    bool Emote(Player* bot, std::string const& emoteName)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;

        if (bot->IsInCombat())
            return true;

        uint32 const now = static_cast<uint32>(sWorld.GetGameTime());
        uint64 const raw = bot->GetObjectGuid().GetRawValue();
        {
            std::lock_guard<std::mutex> lock(s_emoteMutex);
            auto it = sLastEmoteTimestamps.find(raw);
            if (it != sLastEmoteTimestamps.end() && (now - it->second) < MIN_EMOTE_INTERVAL_SEC)
                return true;

            sLastEmoteTimestamps[raw] = now;
        }
        return AzerothFriendPlayerbotActions::DoAction(bot, "emote", emoteName);
    }

    bool AcceptDuel(Player* bot)
    {
        if (!bot)
            return false;
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;
#if HAVE_TORTOISEBOTS
        ai::Event event("accept duel", "");
        return ai->DoSpecificAction("accept duel", event);
#else
        return false;
#endif
    }

    bool DeclineDuel(Player* bot)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;
        if (bot->m_duel && !bot->m_duel->finished)
        {
            bot->DuelComplete(DUEL_INTERRUPTED);
            return !bot->m_duel || bot->m_duel->finished;
        }
        return false;
    }

    bool InitiateDuel(Player* bot, uint32 targetGuid)
    {
        if (!bot)
            return false;
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        Player* target = FindPlayerByCounter(targetGuid);
        if (!target || !bot->IsWithinDistInMap(target, 30.0f))
            return false;

#if HAVE_TORTOISEBOTS
        ai::Event event("cast", ai->GetChatHelper()->formatWorldobject(target) + " 7266", bot);
        return ai->DoSpecificAction("cast", event);
#else
        return false;
#endif
    }

    bool AcceptTrade(Player* bot)
    {
        if (!bot)
            return false;
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;
#if HAVE_TORTOISEBOTS
        ai::Event event("accept trade", "");
        if (ai->DoSpecificAction("accept trade", event))
            return true;
#endif
        if (TradeData* trade = bot->GetTradeData())
        {
            trade->SetAccepted(true);
            return true;
        }
        return false;
    }

    bool CancelTrade(Player* bot)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;
        bot->TradeCancel(true);
        return true;
    }

    bool InitiateTrade(Player* bot, Player* target)
    {
        if (!bot || !target || bot == target || !target->IsInWorld())
            return false;

        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        if (bot->GetTrader() || target->GetTrader() || !bot->IsWithinDistInMap(target, 11.11f))
            return false;

#if HAVE_TORTOISEBOTS
        ai::Event event("trade", target->GetName());
        return ai->DoSpecificAction("trade", event);
#else
        return false;
#endif
    }

    std::string FormatItemHyperlink(ItemPrototype const* proto, uint32 count)
    {
        if (!proto)
            return "";

        char color[32];
        uint32 const q = proto->Quality < MAX_ITEM_QUALITY ? proto->Quality : 0;
        std::snprintf(color, sizeof(color), "%08x", ItemQualityColors[q]);

        std::string const& itemName = proto->Name1;
        std::ostringstream out;
        out << "|c" << color << "|Hitem:" << proto->ItemId << ":0:0:0:0:0:0:0"
            << "|h[" << itemName << "]|h|r";

        if (count > 1)
            out << " x" << count;

        return out.str();
    }

    bool TradeSetItem(Player* bot, std::string const& itemQuery, uint32 count,
                      int8 specificSlot, std::string* outItemLink)
    {
        (void)count;
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot) || itemQuery.empty())
            return false;

        TradeData* pTrade = bot->GetTradeData();
        if (!pTrade || !bot->GetTrader())
            return false;

        uint32 targetItemId = 0;
        std::string cleanName = itemQuery;
        std::regex linkRegex(R"(\|Hitem:(\d+))");
        std::smatch linkMatch;
        if (std::regex_search(itemQuery, linkMatch, linkRegex) && linkMatch.size() > 1)
        {
            if (!TryParseUint32(linkMatch[1].str(), targetItemId) || targetItemId == 0)
                return false;
        }
        else if (std::all_of(itemQuery.begin(), itemQuery.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        {
            if (!TryParseUint32(itemQuery, targetItemId) || targetItemId == 0)
                return false;
        }
        else
        {
            if (cleanName.front() == '[') cleanName.erase(0, 1);
            if (!cleanName.empty() && cleanName.back() == ']') cleanName.pop_back();
        }

        Item* matchedItem = nullptr;
        auto checkItemMatch = [&](Item* item) -> bool
        {
            if (!item || pTrade->HasItem(item->GetObjectGuid()) || !item->CanBeTraded() || item->IsSoulBound())
                return false;
            ItemPrototype const* proto = item->GetProto();
            if (!proto)
                return false;
            if (targetItemId != 0)
                return proto->ItemId == targetItemId;
            return proto->Name1 && *proto->Name1 && ContainsCi(proto->Name1, cleanName);
        };

        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        {
            if (checkItemMatch(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i)))
            {
                matchedItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
                break;
            }
        }

        if (!matchedItem)
        {
            for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
            {
                Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
                if (Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr)
                {
                    for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                    {
                        if (checkItemMatch(bag->GetItemByPos(s)))
                        {
                            matchedItem = bag->GetItemByPos(s);
                            break;
                        }
                    }
                    if (matchedItem)
                        break;
                }
            }
        }

        if (!matchedItem)
            return false;

        int8 tradeSlot = -1;
        if (specificSlot >= 0 && specificSlot < TRADE_SLOT_TRADED_COUNT && !pTrade->GetItem(TradeSlots(specificSlot)))
            tradeSlot = specificSlot;
        if (tradeSlot == -1)
        {
            for (uint8 i = 0; i < TRADE_SLOT_TRADED_COUNT; ++i)
            {
                if (!pTrade->GetItem(TradeSlots(i)))
                {
                    tradeSlot = i;
                    break;
                }
            }
        }
        if (tradeSlot == -1)
            return false;

        pTrade->SetItem(TradeSlots(tradeSlot), matchedItem);
        if (pTrade->GetItem(TradeSlots(tradeSlot)) != matchedItem)
            return false;
        if (outItemLink)
            *outItemLink = FormatItemHyperlink(matchedItem->GetProto(), matchedItem->GetCount());
        return true;
    }

    bool TradeClearItem(Player* bot, std::string const& itemQuery, int8 slot)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
            return false;

        TradeData* pTrade = bot->GetTradeData();
        if (!pTrade || !bot->GetTrader())
            return false;

        int8 clearSlot = -1;
        if (slot >= 0 && slot < TRADE_SLOT_TRADED_COUNT && pTrade->GetItem(TradeSlots(slot)))
            clearSlot = slot;

        if (clearSlot == -1 && !itemQuery.empty())
        {
            for (uint8 i = 0; i < TRADE_SLOT_TRADED_COUNT; ++i)
            {
                if (Item* tradedItem = pTrade->GetItem(TradeSlots(i)))
                {
                    if (ItemPrototype const* proto = tradedItem->GetProto())
                    {
                        if (proto->Name1 && *proto->Name1 && ContainsCi(proto->Name1, itemQuery))
                        {
                            clearSlot = i;
                            break;
                        }
                    }
                }
            }
        }

        if (clearSlot == -1)
            return false;

        pTrade->SetItem(TradeSlots(clearSlot), nullptr);
        return pTrade->GetItem(TradeSlots(clearSlot)) == nullptr;
    }

    bool TradeSetGold(Player* bot, uint32 copper, uint32* outActualCopper)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
            return false;

        TradeData* pTrade = bot->GetTradeData();
        if (!pTrade || !bot->GetTrader())
            return false;

        uint32 const clampedCopper = std::min(copper, bot->GetMoney());
        pTrade->SetMoney(clampedCopper);
        if (pTrade->GetMoney() != clampedCopper)
            return false;
        if (outActualCopper)
            *outActualCopper = clampedCopper;
        return true;
    }

    std::string LinkItemsInChat(Player* bot, Player* receiver, std::string const& category, uint32 maxItems)
    {
        if (!bot || !bot->IsInWorld() || !receiver || !receiver->IsInWorld() || !GetVerifiedAi(bot))
            return "";

        std::string cat = category;
        std::transform(cat.begin(), cat.end(), cat.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        std::vector<std::pair<ItemPrototype const*, uint32>> tradeableItems;
        std::unordered_set<uint32> seenItems;

        auto processItem = [&](Item* it)
        {
            if (!it || !it->CanBeTraded() || it->IsSoulBound())
                return;
            ItemPrototype const* proto = it->GetProto();
            if (!proto)
                return;

            if ((cat == "consumable" || cat == "food" || cat == "drink") && proto->Class != ITEM_CLASS_CONSUMABLE)
                return;
            if ((cat == "potion" || cat == "potions" || cat == "elixir") &&
                (proto->Class != ITEM_CLASS_CONSUMABLE || (proto->SubClass != ITEM_SUBCLASS_POTION && proto->SubClass != ITEM_SUBCLASS_ELIXIR)))
                return;
            if ((cat == "trade" || cat == "trade_goods" || cat == "crafting" || cat == "reagent") &&
                proto->Class != ITEM_CLASS_TRADE_GOODS && proto->Class != ITEM_CLASS_REAGENT)
                return;
            if ((cat == "equipment" || cat == "gear" || cat == "armor" || cat == "weapon") &&
                proto->Class != ITEM_CLASS_ARMOR && proto->Class != ITEM_CLASS_WEAPON)
                return;

            if (seenItems.insert(proto->ItemId).second)
            {
                tradeableItems.push_back({ proto, it->GetCount() });
            }
            else
            {
                for (auto& pair : tradeableItems)
                {
                    if (pair.first->ItemId == proto->ItemId)
                    {
                        pair.second += it->GetCount();
                        break;
                    }
                }
            }
        };

        auto notifyReceiver = [&](std::string const& line)
        {
            if (WorldSession* rs = receiver->GetSession())
            {
                if (!rs->IsHeadless() && rs->HasNetworkTransport())
                    ChatHandler(rs).PSendSysMessage("[%s]: %s", bot->GetName(), line.c_str());
            }
        };

        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            processItem(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i));

        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            if (Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr)
            {
                for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                    processItem(bag->GetItemByPos(s));
            }
        }

        if (tradeableItems.empty())
        {
            std::string const emptyMsg = std::string("I don't have any tradeable items") + (cat.empty() || cat == "all" ? "." : " in that category.");
            notifyReceiver(emptyMsg);
            return emptyMsg;
        }

        std::ostringstream summary;
        std::ostringstream currentLine;
        uint32 itemCount = 0;
        uint32 inLine = 0;

        for (auto const& pair : tradeableItems)
        {
            if (itemCount >= maxItems)
                break;

            std::string const link = FormatItemHyperlink(pair.first, pair.second);
            if (inLine > 0)
                currentLine << ", ";
            currentLine << link;
            inLine++;
            itemCount++;

            if (inLine >= 3)
            {
                notifyReceiver(currentLine.str());
                if (!summary.str().empty())
                    summary << " ";
                summary << currentLine.str();
                currentLine.str("");
                inLine = 0;
            }
        }

        if (inLine > 0)
        {
            notifyReceiver(currentLine.str());
            if (!summary.str().empty())
                summary << " ";
            summary << currentLine.str();
        }

        return summary.str();
    }

    bool Mount(Player* bot)
    {
        if (!bot || bot->IsInCombat() || bot->IsMounted())
            return false;
        return AzerothFriendPlayerbotActions::DoAction(bot, "mount");
    }

    bool Dismount(Player* bot)
    {
        if (!bot || !bot->IsMounted() || !GetVerifiedAi(bot))
            return false;
        bot->Unmount();
        return true;
    }

    bool EatDrink(Player* bot)
    {
        std::string ignored;
        return RestRecovery(bot, ignored);
    }

    bool CampfireCook(Player* bot)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || !GetVerifiedAi(bot))
            return false;
        return AzerothFriendPlayerbotActions::DoAction(bot, "rpg camp");
    }

    bool UseRacial(Player* bot)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
            return false;

        char const* actionName = nullptr;
        switch (bot->GetRace())
        {
            case RACE_HUMAN:    actionName = "perception"; break;
            case RACE_ORC:      actionName = "blood fury"; break;
            case RACE_DWARF:    actionName = "stoneform"; break;
            case RACE_NIGHTELF: actionName = "shadowmeld"; break;
            case RACE_UNDEAD:   actionName = "will of the forsaken"; break;
            case RACE_TAUREN:   actionName = "war stomp"; break;
            case RACE_GNOME:    actionName = "escape artist"; break;
            case RACE_TROLL:    actionName = "berserking"; break;
            case RACE_HIGH_ELF: actionName = "arcane torrent"; break;
            default:            return false;
        }
        return AzerothFriendPlayerbotActions::DoAction(bot, actionName);
    }

    bool TravelTo(Player* bot, uint32 mapId, float x, float y, float z, float radius, std::string& outMessage)
    {
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !ai)
        {
            outMessage = "travel_to: bot is unavailable or dead.";
            return false;
        }
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        {
            outMessage = "travel_to: invalid destination coordinates.";
            return false;
        }

        float const clampedRadius = std::max(1.0f, std::min(50.0f, radius));
        bool const crossMap = (bot->GetMapId() != mapId);
        float const dist = crossMap ? 999999.0f : bot->GetDistance(x, y, z);

        constexpr float kNearbyRange = 60.0f;
        float const directRange = sAzerothFriendConfig->autonomyFreeRoam ? kFreeRoamActionRange : kNearbyRange;
        if (!crossMap && dist <= directRange)
        {
            CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
            if (MoveTo(bot, x, y, z, clampedRadius))
            {
                outMessage = "travel_to: moving to nearby destination.";
                return true;
            }
            if (dist <= kNearbyRange)
            {
                outMessage = "travel_to: movement failed.";
                return false;
            }
        }

        AutopilotTrip trip;
        AutopilotTravelPoint const dest{ mapId, x, y, z };
        uint32_t const nowSec = static_cast<uint32_t>(sWorld.GetGameTime());
        std::string const err = AzerothFriendTravel::Start(bot, dest, clampedRadius, 0, trip, nowSec, true);
        if (!err.empty())
        {
            outMessage = "travel_to: " + err;
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(s_travelMutex);
            s_activeTravels[bot->GetObjectGuid().GetCounter()] = std::move(trip);
        }
#if HAVE_TORTOISEBOTS
        DisableFollowForFreeRoam(ai);
#endif
        outMessage = crossMap ? "travel_to: cross-map travel started." : "travel_to: long-range travel started.";
        return true;
    }

    bool GotoService(Player* bot, std::string const& serviceName, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_service: bot is unavailable or dead.";
            return false;
        }
        AutopilotService svc = AutopilotService::Count;
        if (!AutopilotService_FromName(serviceName, svc))
        {
            outMessage = "goto_service: unknown service '" + serviceName + "'.";
            return false;
        }
        AutopilotPlace place;
        if (!AzerothFriendWorldIndex::NearestService(bot, svc, place))
        {
            outMessage = "goto_service: no service found on current map.";
            return false;
        }
        if (place.map != bot->GetMapId() || bot->GetDistance(place.x, place.y, place.z) > 60.0f)
        {
            std::string travelMsg;
            bool const ok = TravelTo(bot, place.map, place.x, place.y, place.z, 4.0f, travelMsg);
            outMessage = ok ? ("goto_service: travelling to " + place.name + ".") : ("goto_service: " + travelMsg);
            return ok;
        }
        bool const ok = MoveToNpcInteractRangeCoords(bot, place.x, place.y, place.z);
        outMessage = ok ? ("goto_service: moving to " + place.name + ".") : "goto_service: movement failed.";
        return ok;
    }

    bool GotoNpc(Player* bot, std::string const& npcName, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_npc: bot is unavailable or dead.";
            return false;
        }
        if (npcName.empty())
        {
            outMessage = "goto_npc: NPC name is required.";
            return false;
        }
        AutopilotPlace place;
        if (!AzerothFriendWorldIndex::FindNpc(bot, npcName, place))
        {
            outMessage = "goto_npc: NPC not found on current map.";
            return false;
        }
        if (place.map != bot->GetMapId() || bot->GetDistance(place.x, place.y, place.z) > 60.0f)
        {
            std::string travelMsg;
            bool const ok = TravelTo(bot, place.map, place.x, place.y, place.z, 4.0f, travelMsg);
            outMessage = ok ? ("goto_npc: travelling to " + place.name + ".") : ("goto_npc: " + travelMsg);
            return ok;
        }
        bool const ok = MoveToNpcInteractRangeCoords(bot, place.x, place.y, place.z);
        outMessage = ok ? ("goto_npc: moving to " + place.name + ".") : "goto_npc: movement failed.";
        return ok;
    }

    bool GotoPlayer(Player* bot, std::string const& playerName, std::string& outMessage)
    {
#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !ai)
        {
            outMessage = "goto_player: bot is unavailable or dead.";
            return false;
        }
        if (playerName.empty())
        {
            outMessage = "goto_player: player name is required.";
            return false;
        }
        Player* target = sObjectAccessor.FindPlayerByName(playerName.c_str());
        if (!target || !target->IsInWorld())
        {
            outMessage = "goto_player: target player not found.";
            return false;
        }
        if (target != ai->GetLiveMaster() && !bot->IsInSameGroupWith(target))
        {
            outMessage = "goto_player: target player must be master or in group.";
            return false;
        }
        if (target->GetMap() != bot->GetMap() || bot->GetDistance(target) > 60.0f)
        {
            std::string travelMsg;
            bool const ok = TravelTo(bot, target->GetMapId(), target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(), 3.0f, travelMsg);
            outMessage = ok ? ("goto_player: travelling to " + std::string(target->GetName()) + ".") : ("goto_player: " + travelMsg);
            return ok;
        }
        bool const ok = MoveTo(bot, target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(), 3.0f);
        outMessage = ok ? ("goto_player: moving to " + std::string(target->GetName()) + ".") : "goto_player: movement failed.";
        return ok;
#else
        outMessage = "goto_player: bot is unavailable or dead.";
        return false;
#endif
    }

    bool GotoZone(Player* bot, std::string const& zoneName, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_zone: bot is unavailable or dead.";
            return false;
        }
        if (zoneName.empty())
        {
            outMessage = "goto_zone: zone name is required.";
            return false;
        }
        std::string display;
        uint32_t const zoneId = AzerothFriendWorldIndex::FindZone(zoneName, display);
        if (!zoneId)
        {
            outMessage = "goto_zone: unknown zone '" + zoneName + "'.";
            return false;
        }
        AutopilotPlace place;
        std::string why;
        if (!AzerothFriendWorldIndex::ZonePlace(bot, zoneId, place, why))
        {
            outMessage = why.empty() ? "goto_zone: zone unreachable on current map." : ("goto_zone: " + why);
            return false;
        }
        if (place.map != bot->GetMapId() || bot->GetDistance(place.x, place.y, place.z) > 60.0f)
        {
            std::string travelMsg;
            bool const ok = TravelTo(bot, place.map, place.x, place.y, place.z, 15.0f, travelMsg);
            outMessage = ok ? ("goto_zone: travelling to " + display + ".") : ("goto_zone: " + travelMsg);
            return ok;
        }
        bool const ok = MoveTo(bot, place.x, place.y, place.z, 15.0f);
        outMessage = ok ? ("goto_zone: moving to " + display + ".") : "goto_zone: movement failed.";
        return ok;
    }

    bool GotoHunt(Player* bot, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_hunt: bot is unavailable or dead.";
            return false;
        }
        AutopilotPlace place;
        if (!AzerothFriendWorldIndex::HuntingGround(bot, place))
        {
            outMessage = "goto_hunt: no hunting ground found on current map.";
            return false;
        }
        if (place.map != bot->GetMapId() || bot->GetDistance(place.x, place.y, place.z) > 60.0f)
        {
            std::string travelMsg;
            bool const ok = TravelTo(bot, place.map, place.x, place.y, place.z, 10.0f, travelMsg);
            outMessage = ok ? ("goto_hunt: travelling to " + place.name + ".") : ("goto_hunt: " + travelMsg);
            return ok;
        }
        bool const ok = MoveTo(bot, place.x, place.y, place.z, 10.0f);
        outMessage = ok ? ("goto_hunt: moving to " + place.name + ".") : "goto_hunt: movement failed.";
        return ok;
    }

    bool GotoMailbox(Player* bot, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_mailbox: bot is unavailable or dead.";
            return false;
        }
        AutopilotPlace place;
        if (!AzerothFriendWorldIndex::NearestMailbox(bot, place))
        {
            outMessage = "goto_mailbox: no mailbox found on current map.";
            return false;
        }
        if (place.map != bot->GetMapId() || bot->GetDistance(place.x, place.y, place.z) > 60.0f)
        {
            std::string travelMsg;
            bool const ok = TravelTo(bot, place.map, place.x, place.y, place.z, 3.0f, travelMsg);
            outMessage = ok ? "goto_mailbox: travelling to nearest mailbox." : ("goto_mailbox: " + travelMsg);
            return ok;
        }
        bool const ok = MoveTo(bot, place.x, place.y, place.z, 3.0f);
        outMessage = ok ? "goto_mailbox: moving to nearest mailbox." : "goto_mailbox: movement failed.";
        return ok;
    }

    namespace
    {
        struct QuestRangeGameObjectCheck
        {
            Player const* bot;
            float range;
            bool operator()(GameObject* go) const
            {
                return go && go->IsInWorld() && bot->IsWithinDistInMap(go, range);
            }
        };

        bool SameMapAndInstance(Player const* bot, WorldObject const* obj)
        {
            return bot && obj && obj->IsInWorld() && bot->GetMap() &&
                   obj->GetMap() == bot->GetMap() &&
                   obj->GetMapId() == bot->GetMapId() &&
                   obj->GetInstanceId() == bot->GetInstanceId();
        }

        std::vector<uint32> CollectIncompleteQuestItems(Player* bot, Quest const* quest, QuestStatusData const* qStatus)
        {
            std::vector<uint32> needed;
            if (!bot || !quest || !qStatus)
                return needed;

            auto addUnique = [&needed](uint32 itemId)
            {
                if (itemId && std::find(needed.begin(), needed.end(), itemId) == needed.end())
                    needed.push_back(itemId);
            };

            for (uint8 j = 0; j < QUEST_ITEM_OBJECTIVES_COUNT; ++j)
            {
                if (quest->ReqItemId[j] != 0 && qStatus->m_itemcount[j] < quest->ReqItemCount[j])
                    addUnique(quest->ReqItemId[j]);
            }

            for (uint8 j = 0; j < QUEST_SOURCE_ITEM_IDS_COUNT; ++j)
            {
                uint32 const sourceItemId = quest->ReqSourceId[j];
                if (!sourceItemId)
                    continue;
                ItemPrototype const* proto = sObjectMgr.GetItemPrototype(sourceItemId);
                if (!proto)
                    continue;
                uint32 const held = bot->GetItemCount(sourceItemId, true);
                bool const stillNeeded =
                    (proto->MaxCount && held < proto->MaxCount) ||
                    (quest->ReqSourceCount[j] ? (held < quest->ReqSourceCount[j]) : (held < proto->Stackable));
                if (stillNeeded)
                    addUnique(sourceItemId);
            }

            return needed;
        }

        bool IsBotLootRecipient(Player* bot, Creature* c)
        {
            if (!bot || !c)
                return false;
            if (c->GetLootRecipient() == bot || c->IsTappedBy(bot) || c->loot.IsAllowedLooter(bot->GetObjectGuid()))
                return true;
            if (Player* recip = c->GetLootRecipient())
            {
                if (bot->GetGroup() && bot->GetGroup() == recip->GetGroup())
                    return true;
            }
            return false;
        }

        bool CanLootQuestItemFromCorpse(Player* bot, Creature* c, std::vector<uint32> const& neededItems)
        {
            if (!bot || !c || !c->IsDead() || !c->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE))
                return false;
            if (!IsBotLootRecipient(bot, c))
                return false;

            auto isNeeded = [&neededItems](uint32 itemId)
            {
                return std::find(neededItems.begin(), neededItems.end(), itemId) != neededItems.end();
            };

            for (LootItem const& li : c->loot.items)
            {
                if (!li.is_looted && isNeeded(li.itemid) && li.AllowedForPlayer(bot, c))
                    return true;
            }

            auto pqIt = c->loot.m_playerQuestItems.find(bot->GetGUIDLow());
            if (pqIt != c->loot.m_playerQuestItems.end() && pqIt->second)
            {
                for (QuestItem const& qi : *pqIt->second)
                {
                    if (qi.is_looted || qi.index >= c->loot.m_questItems.size())
                        continue;
                    LootItem const& li = c->loot.m_questItems[qi.index];
                    if (!li.is_looted && isNeeded(li.itemid) && li.AllowedForPlayer(bot, c))
                        return true;
                }
                return false;
            }

            for (LootItem const& li : c->loot.m_questItems)
            {
                if (!li.is_looted && isNeeded(li.itemid) && li.AllowedForPlayer(bot, c))
                    return true;
            }
            return false;
        }

        bool IsAliveQuestItemCreature(Player* bot, Creature* c, std::vector<uint32> const& neededItems)
        {
            if (!bot || !c || !c->IsAlive() || !bot->IsValidAttackTarget(c) || bot->IsFriendlyTo(c))
                return false;
            uint32 const lootId = c->GetCreatureInfo()->loot_id;
            if (!lootId)
                return false;
            for (uint32 itemId : neededItems)
            {
                if (AzerothFriendWorldIndex::HasEligibleCreatureLootForItem(bot, lootId, itemId, c))
                    return true;
            }
            return false;
        }

        std::vector<uint32> CollectIncompleteQuestKills(Quest const* quest, QuestStatusData const* qStatus)
        {
            std::vector<uint32> needed;
            if (!quest || !qStatus || !quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_KILL_OR_CAST))
                return needed;

            for (uint8 j = 0; j < QUEST_OBJECTIVES_COUNT; ++j)
            {
                if (quest->ReqCreatureOrGOId[j] > 0 && quest->ReqSpell[j] == 0 &&
                    quest->ReqCreatureOrGOCount[j] > 0 &&
                    qStatus->m_creatureOrGOcount[j] < quest->ReqCreatureOrGOCount[j])
                {
                    uint32 const entry = static_cast<uint32>(quest->ReqCreatureOrGOId[j]);
                    if (std::find(needed.begin(), needed.end(), entry) == needed.end())
                        needed.push_back(entry);
                }
            }
            return needed;
        }

        std::vector<uint32> CollectIncompleteQuestGameObjects(Quest const* quest, QuestStatusData const* qStatus)
        {
            std::vector<uint32> needed;
            if (!quest || !qStatus)
                return needed;

            for (uint8 j = 0; j < QUEST_OBJECTIVES_COUNT; ++j)
            {
                if (quest->ReqCreatureOrGOId[j] < 0 && quest->ReqSpell[j] == 0 &&
                    quest->ReqCreatureOrGOCount[j] > 0 &&
                    qStatus->m_creatureOrGOcount[j] < quest->ReqCreatureOrGOCount[j])
                {
                    uint32 const entry = static_cast<uint32>(-quest->ReqCreatureOrGOId[j]);
                    if (std::find(needed.begin(), needed.end(), entry) == needed.end())
                        needed.push_back(entry);
                }
            }
            return needed;
        }

        bool IsAliveQuestKillCreature(Player* bot, Creature* c, std::vector<uint32> const& neededKills)
        {
            if (!bot || !c || !c->IsAlive() || !bot->IsValidAttackTarget(c) || bot->IsFriendlyTo(c))
                return false;
            return std::find(neededKills.begin(), neededKills.end(), c->GetEntry()) != neededKills.end();
        }

        bool CanActivateQuestGameObject(Player* bot, GameObject* go)
        {
            return bot && go && go->isSpawned() && go->getLootState() == GO_READY &&
                   go->GetGoState() == GO_STATE_READY &&
                   !go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_NO_INTERACT) &&
                   go->GetGoType() != GAMEOBJECT_TYPE_GENERIC &&
                   go->PlayerCanUse(bot);
        }

        bool IsEligibleQuestItemGameObject(Player* bot, GameObject* go, std::vector<uint32> const& neededItems)
        {
            if (!CanActivateQuestGameObject(bot, go))
                return false;
            GameObjectInfo const* goInfo = go->GetGOInfo();
            uint32 const lootId = goInfo ? goInfo->GetLootId() : 0;
            if (!lootId)
                return false;
            for (uint32 itemId : neededItems)
            {
                if (AzerothFriendWorldIndex::HasEligibleGameObjectLootForItem(bot, lootId, itemId, go))
                    return true;
            }
            return false;
        }

        bool IsEligibleQuestActivationGameObject(Player* bot, GameObject* go, std::vector<uint32> const& neededObjects)
        {
            if (!CanActivateQuestGameObject(bot, go))
                return false;
            return std::find(neededObjects.begin(), neededObjects.end(), go->GetEntry()) != neededObjects.end();
        }

        WorldObject* FindLocalQuestEnder(Player* bot, uint32 questId, float maxDistance)
        {
            if (!bot || !bot->GetMap() || !questId)
                return nullptr;

            WorldObject* best = nullptr;
            float bestDist = maxDistance + 1.0f;

            std::list<Creature*> nearbyCreatures;
            QuestRangeCreatureCheck cCheck{ bot, maxDistance };
            MaNGOS::CreatureListSearcher<QuestRangeCreatureCheck> cSearcher(nearbyCreatures, cCheck);
            Cell::VisitGridObjects(bot, cSearcher, maxDistance);
            for (Creature* c : nearbyCreatures)
            {
                if (!SameMapAndInstance(bot, c) || !c->IsAlive() || bot->IsHostileTo(c) ||
                    !c->IsQuestGiver() || !c->HasInvolvedQuest(questId))
                    continue;
                float const d = bot->GetDistance(c);
                if (d <= maxDistance && (!best || d < bestDist))
                {
                    best = c;
                    bestDist = d;
                }
            }

            std::list<GameObject*> nearbyObjects;
            QuestRangeGameObjectCheck goCheck{ bot, maxDistance };
            MaNGOS::GameObjectListSearcher<QuestRangeGameObjectCheck> goSearcher(nearbyObjects, goCheck);
            Cell::VisitGridObjects(bot, goSearcher, maxDistance);
            for (GameObject* go : nearbyObjects)
            {
                if (!SameMapAndInstance(bot, go) || !go->isSpawned() ||
                    go->GetGoType() != GAMEOBJECT_TYPE_QUESTGIVER || !go->HasInvolvedQuest(questId))
                    continue;
                float const d = bot->GetDistance(go);
                if (d <= maxDistance && (!best || d < bestDist))
                {
                    best = go;
                    bestDist = d;
                }
            }

            return best;
        }

        struct NearbyQuestOffer
        {
            uint32 questId = 0;
            std::string title;
            WorldObject* giver = nullptr;
            std::string giverName;
            float distance = 0.0f;
            bool inInteractionRange = false;
            bool canAddToLog = false;
        };

        bool IsCompanionHired(Player* bot)
        {
#if HAVE_TORTOISEBOTS
            return bot && TortoiseBots::HireLifecycle::Instance().IsHired(bot->GetObjectGuid());
#else
            (void)bot;
            return false;
#endif
        }

        bool IsQuestDisallowedForCompanion(Quest const* quest, WorldObject* giver)
        {
            if (!quest || !quest->IsActive())
                return true;
            uint32 const questId = quest->GetQuestId();
            if (questId == 80388) // Challenge / Hardcore quest
                return true;
            if (giver)
            {
                uint32 const entry = giver->GetEntry();
                if (entry == 81030 || entry == 62609 || (entry >= 95000 && entry <= 95067))
                    return true;
            }
            return false;
        }

        void ConsiderQuestOffer(Player* bot, WorldObject* giver, uint32 questId, float dist,
                                std::unordered_map<uint32, NearbyQuestOffer>& byQuest)
        {
            if (!bot || !giver || !questId)
                return;
            Quest const* quest = sObjectMgr.GetQuestTemplate(questId);
            if (IsQuestDisallowedForCompanion(quest, giver))
                return;
            if (bot->GetQuestStatus(questId) != QUEST_STATUS_NONE || !bot->CanTakeQuest(quest, false))
                return;

            bool const inRange = bot->CanInteractWithQuestGiver(giver);
            auto it = byQuest.find(questId);
            if (it != byQuest.end())
            {
                if (it->second.inInteractionRange && !inRange)
                    return;
                if (it->second.inInteractionRange == inRange && dist >= it->second.distance)
                    return;
            }

            NearbyQuestOffer offer;
            offer.questId = questId;
            offer.title = quest->GetTitle();
            offer.giver = giver;
            offer.giverName = giver->GetName();
            offer.distance = dist;
            offer.inInteractionRange = inRange;
            offer.canAddToLog = bot->CanAddQuest(quest, false);
            byQuest[questId] = std::move(offer);
        }

        std::vector<NearbyQuestOffer> CollectNearbyEligibleQuests(Player* bot, float searchRadius)
        {
            std::vector<NearbyQuestOffer> offers;
            if (!bot || !bot->IsInWorld() || !bot->GetMap())
                return offers;

            float const clampedRadius = std::max(5.0f, std::min(60.0f, searchRadius));
            std::unordered_map<uint32, NearbyQuestOffer> byQuest;

            std::list<Creature*> nearbyCreatures;
            QuestRangeCreatureCheck cCheck{ bot, clampedRadius };
            MaNGOS::CreatureListSearcher<QuestRangeCreatureCheck> cSearcher(nearbyCreatures, cCheck);
            Cell::VisitGridObjects(bot, cSearcher, clampedRadius);
            for (Creature* c : nearbyCreatures)
            {
                if (!SameMapAndInstance(bot, c) || !c->IsAlive() || bot->IsHostileTo(c) || !c->IsQuestGiver())
                    continue;
                float const dist = bot->GetDistance(c);
                if (dist > clampedRadius)
                    continue;
                QuestRelationsMapBounds bounds = sObjectMgr.GetCreatureQuestRelationsMapBounds(c->GetEntry());
                for (auto itr = bounds.first; itr != bounds.second; ++itr)
                    ConsiderQuestOffer(bot, c, itr->second, dist, byQuest);
            }

            std::list<GameObject*> nearbyObjects;
            QuestRangeGameObjectCheck goCheck{ bot, clampedRadius };
            MaNGOS::GameObjectListSearcher<QuestRangeGameObjectCheck> goSearcher(nearbyObjects, goCheck);
            Cell::VisitGridObjects(bot, goSearcher, clampedRadius);
            for (GameObject* go : nearbyObjects)
            {
                if (!SameMapAndInstance(bot, go) || !go->isSpawned() || go->GetGoType() != GAMEOBJECT_TYPE_QUESTGIVER)
                    continue;
                float const dist = bot->GetDistance(go);
                if (dist > clampedRadius)
                    continue;
                QuestRelationsMapBounds bounds = sObjectMgr.GetGOQuestRelationsMapBounds(go->GetEntry());
                for (auto itr = bounds.first; itr != bounds.second; ++itr)
                    ConsiderQuestOffer(bot, go, itr->second, dist, byQuest);
            }

            offers.reserve(byQuest.size());
            for (auto& kv : byQuest)
                offers.push_back(std::move(kv.second));

            std::sort(offers.begin(), offers.end(), [](NearbyQuestOffer const& a, NearbyQuestOffer const& b) {
                if (a.inInteractionRange != b.inInteractionRange)
                    return a.inInteractionRange > b.inInteractionRange;
                if (std::fabs(a.distance - b.distance) > 0.1f)
                    return a.distance < b.distance;
                return a.questId < b.questId;
            });
            return offers;
        }

        bool AcceptQuestFromGiver(Player* bot, Quest const* quest, WorldObject* giver, std::string& outMessage)
        {
            if (!bot || !quest || !giver)
            {
                outMessage = "accept_quest: invalid bot, quest, or quest giver.";
                return false;
            }
            uint32 const questId = quest->GetQuestId();
            if (!giver->HasQuest(questId))
            {
                outMessage = "accept_quest: quest giver does not offer quest " + std::to_string(questId) + ".";
                return false;
            }
            if (!bot->CanInteractWithQuestGiver(giver))
            {
                outMessage = "accept_quest: quest giver is not in interaction range.";
                return false;
            }
            if (IsQuestDisallowedForCompanion(quest, giver))
            {
                outMessage = "accept_quest: quest " + std::to_string(questId) + " is not eligible for companions.";
                return false;
            }
            if (bot->GetQuestStatus(questId) != QUEST_STATUS_NONE || !bot->CanTakeQuest(quest, false))
            {
                outMessage = "accept_quest: companion is not eligible to take quest " + std::to_string(questId) + ".";
                return false;
            }
            if (!bot->CanAddQuest(quest, false))
            {
                outMessage = "accept_quest: companion quest log or inventory cannot accept quest " + std::to_string(questId) + ".";
                return false;
            }

            bot->SetFacingToObject(giver);
            bot->AddQuest(quest, giver);
            if (bot->CanCompleteQuest(questId))
                bot->CompleteQuest(questId);
            if (quest->GetSrcSpell() > 0)
                bot->CastSpell(bot, quest->GetSrcSpell(), true);

            QuestStatus const afterStatus = bot->GetQuestStatus(questId);
            bool const observedInLog = (afterStatus != QUEST_STATUS_NONE && afterStatus != QUEST_STATUS_AVAILABLE) ||
                                       bot->IsCurrentQuest(questId);
            if (!observedInLog)
            {
                outMessage = "accept_quest: quest " + std::to_string(questId) + " was not observed in companion quest log.";
                return false;
            }

            outMessage = "accept_quest: accepted [" + std::to_string(questId) + "] " + quest->GetTitle() +
                         " from " + giver->GetName() + ".";
            return true;
        }

        bool DispatchQuestCreature(Player* bot, Creature* c, bool isCorpseLoot, std::string& outMessage)
        {
            if (isCorpseLoot)
            {
                if (bot->GetDistance(c) > 4.5f)
                {
                    bool const ok = MoveTo(bot, c->GetPositionX(), c->GetPositionY(), c->GetPositionZ(), 3.0f);
                    outMessage = ok ? ("quest_do: moving to loot " + std::string(c->GetName()) + ".") : "quest_do: movement failed.";
                    return ok;
                }
#if HAVE_TORTOISEBOTS
                auto* ai = GetVerifiedAi(bot);
                auto* context = ai ? ai->GetAiObjectContext() : nullptr;
                auto* target = context ? context->GetValue<ai::LootObject>("loot target") : nullptr;
                ai::LootObject questLoot(bot, c->GetObjectGuid(), false);
                if (!target || questLoot.IsEmpty() || !questLoot.IsLootPossible(bot))
                {
                    outMessage = "quest_do: validated corpse is not available to the bot loot action.";
                    return false;
                }
                ai::LootObject const previous = target->Get();
                target->Set(questLoot);
                bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "open loot");
                if (!ok)
                    target->Set(previous);
#else
                bool const ok = false;
#endif
                outMessage = ok ? ("quest_do: looting " + std::string(c->GetName()) + ".") : "quest_do: loot failed.";
                return ok;
            }

            if (bot->GetDistance(c) > 30.0f)
            {
                bool const ok = MoveTo(bot, c->GetPositionX(), c->GetPositionY(), c->GetPositionZ(), 20.0f);
                outMessage = ok ? ("quest_do: moving to quest target " + std::string(c->GetName()) + ".") : "quest_do: movement failed.";
                return ok;
            }
            // Attack's low-GUID interface checks players before creatures.
            if (FindPlayerByCounter(c->GetGUIDLow()))
            {
                outMessage = "quest_do: creature target conflicts with a player identifier.";
                return false;
            }
            bool const ok = Attack(bot, c->GetGUIDLow());
            outMessage = ok ? ("quest_do: engaging " + std::string(c->GetName()) + ".") : "quest_do: attack failed.";
            return ok;
        }

        bool DispatchQuestGameObject(Player* bot, GameObject* go, std::string& outMessage)
        {
            if (bot->GetDistance(go) > INTERACTION_DISTANCE)
            {
                bool const ok = MoveToNpcInteractRange(bot, go);
                outMessage = ok ? ("quest_do: moving to quest object " + std::string(go->GetName()) + ".") : "quest_do: movement failed.";
                return ok;
            }
#if HAVE_TORTOISEBOTS
            PlayerbotAI* botAi = GetVerifiedAi(bot);
            if (botAi && CanActivateQuestGameObject(bot, go))
            {
                bot->SetFacingToObject(go);
                bool const ok = AzerothFriendPlayerbotActions::DoAction(
                    bot, "use", botAi->GetChatHelper()->formatWorldobject(go));
                outMessage = ok ? "quest_do: quest object use dispatched." : "quest_do: quest object use failed.";
                return ok;
            }
#endif
            outMessage = "quest_do: quest object is no longer available for use.";
            return false;
        }
    }

    bool ListNearbyEligibleQuests(Player* bot, Player* master, float radius, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive() || !GetVerifiedAi(bot, master))
        {
            outMessage = "nearby_quests: companion is unavailable, dead, or ownership verification failed.";
            return false;
        }
        if (IsCompanionHired(bot))
        {
            outMessage = "nearby_quests: hired companions cannot accept quests.";
            return false;
        }

        float const searchRadius = (radius > 0.0f && std::isfinite(radius))
            ? std::max(5.0f, std::min(60.0f, radius))
            : 30.0f;
        std::vector<NearbyQuestOffer> const offers = CollectNearbyEligibleQuests(bot, searchRadius);
        if (offers.empty())
        {
            std::ostringstream oss;
            oss << bot->GetName() << ": nearby_quests found 0 eligible quests within "
                << static_cast<uint32>(std::round(searchRadius)) << "y.";
            outMessage = oss.str();
            return true;
        }

        std::ostringstream oss;
        oss << bot->GetName() << ": nearby_quests (" << offers.size() << " within "
            << static_cast<uint32>(std::round(searchRadius)) << "y): ";
        size_t const shown = std::min<size_t>(offers.size(), 8);
        for (size_t i = 0; i < shown; ++i)
        {
            NearbyQuestOffer const& offer = offers[i];
            if (i > 0)
                oss << "; ";
            oss << "[" << offer.questId << "] " << offer.title
                << " (" << offer.giverName << ", " << static_cast<uint32>(std::round(offer.distance)) << "y, "
                << (offer.inInteractionRange ? (offer.canAddToLog ? "ready" : "log_full") : "move_closer") << ")";
        }
        if (offers.size() > shown)
            oss << "; +" << (offers.size() - shown) << " more";
        outMessage = oss.str();
        return true;
    }

    bool AcceptQuest(Player* bot, uint32 questId, std::string& outMessage, Player* master)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !GetVerifiedAi(bot, master))
        {
            outMessage = "accept_quest: companion is unavailable, dead, or ownership verification failed.";
            return false;
        }
        if (IsCompanionHired(bot))
        {
            outMessage = "accept_quest: hired companions cannot accept quests.";
            return false;
        }
        if (!questId)
        {
            outMessage = "accept_quest: quest_id is required.";
            return false;
        }
        Quest const* quest = sObjectMgr.GetQuestTemplate(questId);
        if (!quest)
        {
            outMessage = "accept_quest: unknown quest template.";
            return false;
        }

        std::vector<NearbyQuestOffer> const offers = CollectNearbyEligibleQuests(bot, 30.0f);
        NearbyQuestOffer const* matched = nullptr;
        for (NearbyQuestOffer const& offer : offers)
        {
            if (offer.questId == questId)
            {
                matched = &offer;
                break;
            }
        }
        if (!matched)
        {
            outMessage = "accept_quest: no nearby eligible quest giver offers quest " + std::to_string(questId) + ".";
            return false;
        }
        if (!matched->inInteractionRange)
        {
            if (matched->giver && MoveToNpcInteractRange(bot, matched->giver))
            {
                QueuePendingNpcInteraction(bot, master, matched->giver->GetObjectGuid(),
                                           NpcInteractionKind::AcceptQuest, questId);
                outMessage = "accept_quest: moving to " + matched->giverName + " (" +
                             std::to_string(static_cast<uint32>(std::round(matched->distance))) + "y).";
                return true;
            }
            outMessage = "accept_quest: quest giver " + matched->giverName + " is out of interaction range (" +
                         std::to_string(static_cast<uint32>(std::round(matched->distance))) + "y).";
            return false;
        }
        bool const ok = AcceptQuestFromGiver(bot, quest, matched->giver, outMessage);
        if (ok)
            AzerothFriendAiControl::AcquireNpcHold(bot);
        return ok;
    }

    bool AcceptQuestByQuery(Player* bot, Player* master, std::string const& query, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !GetVerifiedAi(bot, master))
        {
            outMessage = "accept_quest: companion is unavailable, dead, or ownership verification failed.";
            return false;
        }
        if (IsCompanionHired(bot))
        {
            outMessage = "accept_quest: hired companions cannot accept quests.";
            return false;
        }

        auto trimStr = [](std::string s) {
            size_t const start = s.find_first_not_of(" \t\r\n");
            if (start == std::string::npos)
                return std::string();
            size_t const end = s.find_last_not_of(" \t\r\n");
            return s.substr(start, end - start + 1);
        };
        auto toLowerStr = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            return s;
        };

        std::string trimmed = trimStr(query);
        size_t const hquestPos = trimmed.find("|Hquest:");
        if (hquestPos != std::string::npos)
        {
            size_t const idStart = hquestPos + 8;
            size_t idEnd = idStart;
            while (idEnd < trimmed.size() && std::isdigit(static_cast<unsigned char>(trimmed[idEnd])))
                ++idEnd;
            if (idEnd > idStart)
            {
                uint32 const linkQuestId = static_cast<uint32>(std::strtoul(trimmed.substr(idStart, idEnd - idStart).c_str(), nullptr, 10));
                if (linkQuestId > 0)
                    return AcceptQuest(bot, linkQuestId, outMessage, master);
            }
        }

        if (!trimmed.empty() && trimmed.front() == '#')
            trimmed = trimStr(trimmed.substr(1));

        bool const isNumeric = !trimmed.empty() && std::all_of(trimmed.begin(), trimmed.end(), [](unsigned char ch) {
            return std::isdigit(ch) != 0;
        });
        if (isNumeric)
        {
            uint32 const questId = static_cast<uint32>(std::strtoul(trimmed.c_str(), nullptr, 10));
            return AcceptQuest(bot, questId, outMessage, master);
        }

        std::vector<NearbyQuestOffer> const offers = CollectNearbyEligibleQuests(bot, 30.0f);
        if (offers.empty())
        {
            outMessage = "accept_quest: no nearby eligible quests found.";
            return false;
        }

        NearbyQuestOffer const* matched = nullptr;
        if (trimmed.empty())
        {
            Unit* selected = master ? master->GetSelectedUnit() : nullptr;
            if (Creature* selectedNpc = selected ? selected->ToCreature() : nullptr)
            {
                std::vector<NearbyQuestOffer const*> fromNpc;
                for (NearbyQuestOffer const& offer : offers)
                {
                    if (offer.giver == selectedNpc)
                        fromNpc.push_back(&offer);
                }
                if (fromNpc.empty())
                {
                    outMessage = "accept_quest: " + std::string(selectedNpc->GetName()) + " has no eligible quests for companion.";
                    return false;
                }
                if (fromNpc.size() > 1)
                {
                    outMessage = "accept_quest: multiple eligible quests from " + std::string(selectedNpc->GetName()) +
                                 "; specify quest id/title or say 'accept all quests'.";
                    return false;
                }
                matched = fromNpc[0];
            }
            else if (offers.size() == 1)
            {
                matched = &offers[0];
            }
            else
            {
                outMessage = "accept_quest: multiple nearby eligible quests; specify quest id/title or say 'accept all quests'.";
                return false;
            }
        }
        else
        {
            std::string const qLower = toLowerStr(trimmed);
            std::vector<NearbyQuestOffer const*> exactMatches;
            std::vector<NearbyQuestOffer const*> subMatches;
            for (NearbyQuestOffer const& offer : offers)
            {
                std::string const tLower = toLowerStr(offer.title);
                if (tLower == qLower)
                    exactMatches.push_back(&offer);
                else if (tLower.find(qLower) != std::string::npos)
                    subMatches.push_back(&offer);
            }
            std::vector<NearbyQuestOffer const*> const& chosen = !exactMatches.empty() ? exactMatches : subMatches;
            if (chosen.empty())
            {
                outMessage = "accept_quest: no nearby eligible quest matching '" + trimmed + "'.";
                return false;
            }
            if (chosen.size() > 1)
            {
                outMessage = "accept_quest: multiple nearby quests match '" + trimmed + "'; specify quest id.";
                return false;
            }
            matched = chosen[0];
        }

        if (!matched->inInteractionRange)
        {
            if (matched->giver && MoveToNpcInteractRange(bot, matched->giver))
            {
                QueuePendingNpcInteraction(bot, master, matched->giver->GetObjectGuid(),
                                           NpcInteractionKind::AcceptQuestByQuery, matched->questId);
                outMessage = "accept_quest: moving to " + matched->giverName + " (" +
                             std::to_string(static_cast<uint32>(std::round(matched->distance))) + "y).";
                return true;
            }
            outMessage = "accept_quest: quest giver " + matched->giverName + " is out of interaction range (" +
                         std::to_string(static_cast<uint32>(std::round(matched->distance))) + "y).";
            return false;
        }
        Quest const* quest = sObjectMgr.GetQuestTemplate(matched->questId);
        if (!quest)
        {
            outMessage = "accept_quest: unknown quest template.";
            return false;
        }
        bool const ok = AcceptQuestFromGiver(bot, quest, matched->giver, outMessage);
        if (ok)
            AzerothFriendAiControl::AcquireNpcHold(bot);
        return ok;
    }

    bool AcceptNearbyEligibleQuests(Player* bot, Player* master, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !GetVerifiedAi(bot, master))
        {
            outMessage = "accept_all_quests: companion is unavailable, dead, or ownership verification failed.";
            return false;
        }
        if (IsCompanionHired(bot))
        {
            outMessage = "accept_all_quests: hired companions cannot accept quests.";
            return false;
        }

        std::vector<NearbyQuestOffer> const offers = CollectNearbyEligibleQuests(bot, 30.0f);
        if (offers.empty())
        {
            outMessage = "accept_all_quests: no nearby eligible quests found.";
            return false;
        }

        std::vector<std::string> acceptedLabels;
        uint32 outOfRangeCount = 0;
        uint32 blockedCount = 0;
        for (NearbyQuestOffer const& offer : offers)
        {
            if (!offer.inInteractionRange)
            {
                ++outOfRangeCount;
                continue;
            }
            Quest const* quest = sObjectMgr.GetQuestTemplate(offer.questId);
            if (!quest)
            {
                ++blockedCount;
                continue;
            }
            std::string singleMsg;
            if (AcceptQuestFromGiver(bot, quest, offer.giver, singleMsg))
                acceptedLabels.push_back("[" + std::to_string(offer.questId) + "] " + offer.title);
            else
                ++blockedCount;
        }

        if (acceptedLabels.empty())
        {
            if (outOfRangeCount > 0)
            {
                NearbyQuestOffer const* nearest = nullptr;
                for (NearbyQuestOffer const& offer : offers)
                {
                    if (!offer.inInteractionRange && offer.giver && (!nearest || offer.distance < nearest->distance))
                        nearest = &offer;
                }
                if (nearest && MoveToNpcInteractRange(bot, nearest->giver))
                {
                    QueuePendingNpcInteraction(bot, master, nearest->giver->GetObjectGuid(),
                                               NpcInteractionKind::AcceptNearbyEligibleQuests);
                    outMessage = "accept_all_quests: moving to " + nearest->giverName + " (" +
                                 std::to_string(static_cast<uint32>(std::round(nearest->distance))) + "y).";
                    return true;
                }
            }
            std::ostringstream oss;
            oss << "accept_all_quests: accepted 0 quests (out_of_range=" << outOfRangeCount
                << ", ineligible_or_full=" << blockedCount << ").";
            outMessage = oss.str();
            return false;
        }
        AzerothFriendAiControl::AcquireNpcHold(bot);

        std::ostringstream oss;
        oss << "accept_all_quests: accepted " << acceptedLabels.size() << " quest(s): ";
        size_t const shown = std::min<size_t>(acceptedLabels.size(), 6);
        for (size_t i = 0; i < shown; ++i)
        {
            if (i > 0)
                oss << ", ";
            oss << acceptedLabels[i];
        }
        if (acceptedLabels.size() > shown)
            oss << ", +" << (acceptedLabels.size() - shown) << " more";
        outMessage = oss.str();
        return true;
    }

    bool TurnInQuest(Player* bot, uint32 questId, std::string& outMessage, std::optional<uint32> rewardChoice,
                     Player* owner, WorldObject* arrivedAt)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive())
        {
            outMessage = "turn_in_quest: bot is unavailable or dead.";
            return false;
        }
        PlayerbotAI* ai = GetVerifiedAi(bot, owner);
        if (!ai)
        {
            outMessage = "turn_in_quest: companion ownership could not be verified.";
            return false;
        }
        if (!questId)
        {
            outMessage = "turn_in_quest: quest_id is required.";
            return false;
        }
        Quest const* quest = sObjectMgr.GetQuestTemplate(questId);
        if (!quest)
        {
            outMessage = "turn_in_quest: unknown quest template.";
            return false;
        }
        if (bot->GetQuestRewardStatus(questId))
        {
            outMessage = "turn_in_quest: quest is already rewarded.";
            return false;
        }
        QuestStatus const qs = bot->GetQuestStatus(questId);
        bool const autoReady = quest->IsAutoComplete() && bot->CanTakeQuest(quest, false);
        if (qs != QUEST_STATUS_COMPLETE && !autoReady)
        {
            outMessage = "turn_in_quest: quest is not complete.";
            return false;
        }
        uint32 const choiceCount = quest->GetRewChoiceItemsCount();
        if (choiceCount > 1 && !rewardChoice)
        {
            outMessage = "turn_in_quest: quest has multiple reward choices; owner must choose reward.";
            return false;
        }
        if (rewardChoice && *rewardChoice >= choiceCount)
        {
            outMessage = choiceCount == 0 ? "turn_in_quest: this quest has no selectable rewards."
                : "turn_in_quest: reward index is outside the available choices.";
            return false;
        }
        uint32 const rewardIndex = rewardChoice.value_or(0);
        if (choiceCount > 0 && !quest->RewChoiceItemId[rewardIndex])
        {
            outMessage = "turn_in_quest: the selected slot has no reward item.";
            return false;
        }
        if (!bot->CanRewardQuest(quest, rewardIndex, false))
        {
            outMessage = "turn_in_quest: bot is not eligible for quest reward.";
            return false;
        }
        WorldObject* questEnder = arrivedAt ? arrivedAt : FindLocalQuestEnder(bot, questId, INTERACTION_DISTANCE);
        if (!questEnder)
        {
#if HAVE_TORTOISEBOTS
            if (WorldObject* farEnder = FindLocalQuestEnder(bot, questId, 60.0f))
            {
                if (MoveToNpcInteractRange(bot, farEnder))
                {
                    QueuePendingNpcInteraction(bot, owner ? owner : ai->GetLiveMaster(), farEnder->GetObjectGuid(),
                                               NpcInteractionKind::TurnInQuest, questId, "", rewardChoice);
                    outMessage = "turn_in_quest: moving to " + std::string(farEnder->GetName()) + ".";
                    return true;
                }
            }
#endif
            outMessage = "turn_in_quest: no eligible quest giver in interaction range.";
            return false;
        }

        if (!questEnder->HasInvolvedQuest(questId) || !bot->CanInteractWithQuestGiver(questEnder))
        {
            outMessage = "turn_in_quest: the quest giver cannot be interacted with.";
            return false;
        }
        bot->SetFacingToObject(questEnder);
        bool const announce = choiceCount > 0;
        bot->RewardQuest(quest, rewardIndex, questEnder, announce);

        bool const observedHandedIn = bot->GetQuestRewardStatus(questId) ||
            (quest->IsRepeatable() && bot->GetQuestStatus(questId) == QUEST_STATUS_NONE &&
             !bot->IsCurrentQuest(questId));
        if (!observedHandedIn)
        {
            outMessage = "turn_in_quest: reward hand-in was not reflected in quest status.";
            return false;
        }

        AzerothFriendAiControl::AcquireNpcHold(bot);
        outMessage = "turn_in_quest: turned in completed quest.";
        return true;
    }

    bool TurnInQuest(Player* bot, uint32 questId)
    {
        std::string unused;
        return TurnInQuest(bot, questId, unused);
    }

    bool QuestDo(Player* bot, uint32 questId, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "quest_do: bot is unavailable or dead.";
            return false;
        }
        if (!questId)
        {
            outMessage = "quest_do: quest_id is required.";
            return false;
        }
        Quest const* quest = sObjectMgr.GetQuestTemplate(questId);
        if (!quest)
        {
            outMessage = "quest_do: unknown quest template.";
            return false;
        }
        QuestStatus const qs = bot->GetQuestStatus(questId);
        QuestStatusData const* qStatus = bot->GetQuestStatusData(questId);
        if (qs != QUEST_STATUS_INCOMPLETE && qs != QUEST_STATUS_COMPLETE)
        {
            outMessage = "quest_do: quest is not active in bot quest log.";
            return false;
        }
        if (qs == QUEST_STATUS_COMPLETE)
        {
            if (quest->GetRewChoiceItemsCount() > 1)
            {
                outMessage = "quest_do: quest is complete but has multiple reward choices; owner must choose reward.";
                return false;
            }
            std::string turnInMsg;
            if (TurnInQuest(bot, questId, turnInMsg))
            {
                outMessage = "quest_do: turned in completed quest.";
                return true;
            }
            bool const eligible = (quest->GetRewChoiceItemsCount() == 1)
                ? bot->CanRewardQuest(quest, 0, false)
                : bot->CanRewardQuest(quest, false);
            if (!eligible)
            {
                outMessage = "quest_do: " + turnInMsg;
                return false;
            }
            for (uint32_t ender : AzerothFriendWorldIndex::QuestEnders(questId))
            {
                AutopilotPlace place;
                if (AzerothFriendWorldIndex::NearestSpawn(bot, ender, place) && place.map == bot->GetMapId())
                {
                    bool const ok = MoveToNpcInteractRangeCoords(bot, place.x, place.y, place.z);
                    outMessage = ok ? ("quest_do: moving to turn-in " + place.name + ".") : "quest_do: movement failed.";
                    return ok;
                }
            }
            outMessage = "quest_do: quest is complete but no turn-in target found on current map.";
            return false;
        }

        if (!qStatus)
        {
            outMessage = "quest_do: quest status unavailable.";
            return false;
        }
        if (bot->GetGroup() && bot->GetGroup()->isRaidGroup() && !quest->IsAllowedInRaid() && !bot->InBattleGround())
        {
            outMessage = "quest_do: quest is not allowed in raid group.";
            return false;
        }

        std::vector<uint32> const neededItems = CollectIncompleteQuestItems(bot, quest, qStatus);
        std::vector<uint32> const neededKills = CollectIncompleteQuestKills(quest, qStatus);
        std::vector<uint32> const neededObjects = CollectIncompleteQuestGameObjects(quest, qStatus);
        if (neededItems.empty() && neededKills.empty() && neededObjects.empty())
        {
            outMessage = "quest_do: no incomplete quest item, kill, or object objectives.";
            return false;
        }

        ObjectGuid const currentTargetGuid = bot->GetTargetGuid();
        if (!currentTargetGuid.IsEmpty())
        {
            if (currentTargetGuid.IsAnyTypeCreature())
            {
                Creature* c = bot->GetMap()->GetCreature(currentTargetGuid);
                if (!SameMapAndInstance(bot, c))
                {
                    outMessage = "quest_do: current target is stale or in wrong map/instance.";
                    return false;
                }
                if (!neededItems.empty() && CanLootQuestItemFromCorpse(bot, c, neededItems))
                    return DispatchQuestCreature(bot, c, true, outMessage);
                if ((!neededItems.empty() && IsAliveQuestItemCreature(bot, c, neededItems)) ||
                    (!neededKills.empty() && IsAliveQuestKillCreature(bot, c, neededKills)))
                    return DispatchQuestCreature(bot, c, false, outMessage);

                outMessage = "quest_do: current creature target is not an eligible quest objective.";
                return false;
            }
            if (currentTargetGuid.IsGameObject())
            {
                GameObject* go = bot->GetMap()->GetGameObject(currentTargetGuid);
                if (!SameMapAndInstance(bot, go))
                {
                    outMessage = "quest_do: current gameobject target is stale or in wrong map/instance.";
                    return false;
                }
                if ((!neededItems.empty() && IsEligibleQuestItemGameObject(bot, go, neededItems)) ||
                    (!neededObjects.empty() && IsEligibleQuestActivationGameObject(bot, go, neededObjects)))
                    return DispatchQuestGameObject(bot, go, outMessage);

                outMessage = "quest_do: current gameobject target is not an eligible quest objective.";
                return false;
            }
            outMessage = "quest_do: current target is not a creature or gameobject.";
            return false;
        }

        float const searchRange = std::max<float>(sAzerothFriendConfig->scanRadius, 60.0f);
        Creature* bestCreature = nullptr;
        bool bestCreatureCorpse = false;
        float bestCreatureDist = searchRange + 1.0f;

        std::list<Creature*> nearbyCreatures;
        QuestRangeCreatureCheck cCheck{ bot, searchRange };
        MaNGOS::CreatureListSearcher<QuestRangeCreatureCheck> cSearcher(nearbyCreatures, cCheck);
        Cell::VisitGridObjects(bot, cSearcher, searchRange);
        for (Creature* c : nearbyCreatures)
        {
            if (!SameMapAndInstance(bot, c))
                continue;
            bool const corpse = !neededItems.empty() && CanLootQuestItemFromCorpse(bot, c, neededItems);
            bool const alive = !corpse &&
                ((!neededItems.empty() && IsAliveQuestItemCreature(bot, c, neededItems)) ||
                 (!neededKills.empty() && IsAliveQuestKillCreature(bot, c, neededKills)));
            if (!corpse && !alive)
                continue;
            float const d = bot->GetDistance(c);
            if (!bestCreature || d < bestCreatureDist)
            {
                bestCreature = c;
                bestCreatureCorpse = corpse;
                bestCreatureDist = d;
            }
        }

        GameObject* bestGo = nullptr;
        float bestGoDist = searchRange + 1.0f;
        std::list<GameObject*> nearbyObjects;
        QuestRangeGameObjectCheck goCheck{ bot, searchRange };
        MaNGOS::GameObjectListSearcher<QuestRangeGameObjectCheck> goSearcher(nearbyObjects, goCheck);
        Cell::VisitGridObjects(bot, goSearcher, searchRange);
        for (GameObject* go : nearbyObjects)
        {
            if (!SameMapAndInstance(bot, go))
                continue;
            bool const itemGo = !neededItems.empty() && IsEligibleQuestItemGameObject(bot, go, neededItems);
            bool const actGo = !itemGo && !neededObjects.empty() && IsEligibleQuestActivationGameObject(bot, go, neededObjects);
            if (!itemGo && !actGo)
                continue;
            float const d = bot->GetDistance(go);
            if (!bestGo || d < bestGoDist)
            {
                bestGo = go;
                bestGoDist = d;
            }
        }

        if (bestCreature && (!bestGo || bestCreatureDist <= bestGoDist))
            return DispatchQuestCreature(bot, bestCreature, bestCreatureCorpse, outMessage);
        if (bestGo)
            return DispatchQuestGameObject(bot, bestGo, outMessage);

        for (uint32 itemId : neededItems)
        {
            std::vector<uint32_t> eligibleCreatures;
            for (uint32_t entry : AzerothFriendWorldIndex::CreaturesDropping(itemId))
            {
                CreatureInfo const* info = sObjectMgr.GetCreatureTemplate(entry);
                if (info && info->loot_id &&
                    AzerothFriendWorldIndex::HasEligibleCreatureLootForItem(bot, info->loot_id, itemId, nullptr))
                {
                    eligibleCreatures.push_back(entry);
                }
            }

            std::vector<uint32_t> eligibleObjects;
            for (uint32_t entry : AzerothFriendWorldIndex::ObjectsHolding(itemId))
            {
                GameObjectInfo const* info = sObjectMgr.GetGameObjectTemplate(entry);
                uint32_t const lootId = info ? info->GetLootId() : 0;
                if (lootId &&
                    AzerothFriendWorldIndex::HasEligibleGameObjectLootForItem(bot, lootId, itemId, nullptr))
                {
                    eligibleObjects.push_back(entry);
                }
            }

            AutopilotPlace place;
            if (AzerothFriendWorldIndex::SpawnBeyond(bot, eligibleCreatures, eligibleObjects, 0.0f, place))
            {
                bool const ok = MoveTo(bot, place.x, place.y, place.z, 4.0f);
                outMessage = ok ? ("quest_do: moving to quest source " + place.name + ".") : "quest_do: movement failed.";
                return ok;
            }
        }

        for (uint32 killEntry : neededKills)
        {
            AutopilotPlace place;
            if (AzerothFriendWorldIndex::SpawnBeyond(bot, { killEntry }, {}, 0.0f, place))
            {
                bool const ok = MoveTo(bot, place.x, place.y, place.z, 4.0f);
                outMessage = ok ? ("quest_do: moving to quest target " + place.name + ".") : "quest_do: movement failed.";
                return ok;
            }
        }

        for (uint32 goEntry : neededObjects)
        {
            AutopilotPlace place;
            if (AzerothFriendWorldIndex::SpawnBeyond(bot, {}, { goEntry }, 0.0f, place))
            {
                bool const ok = MoveTo(bot, place.x, place.y, place.z, 4.0f);
                outMessage = ok ? ("quest_do: moving to quest object " + place.name + ".") : "quest_do: movement failed.";
                return ok;
            }
        }

        outMessage = "quest_do: no eligible quest objective source found.";
        return false;
    }

    bool GroupInvite(Player* bot, std::string const& playerName, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
        {
            outMessage = "group_invite: bot is unavailable.";
            return false;
        }
        if (playerName.empty())
        {
            outMessage = "group_invite: player name is required.";
            return false;
        }
        Player* target = sObjectAccessor.FindPlayerByName(playerName.c_str());
        if (!target || !target->IsInWorld() || target == bot)
        {
            outMessage = "group_invite: target player not found or invalid.";
            return false;
        }
        if (target->GetGroup() || target->GetGroupInvite())
        {
            outMessage = "group_invite: target player already has a group or pending invite.";
            return false;
        }
        if (Group* grp = bot->GetGroup())
        {
            if (!grp->IsLeader(bot->GetObjectGuid()) && !grp->IsAssistant(bot->GetObjectGuid()))
            {
                outMessage = "group_invite: bot is neither group leader nor assistant.";
                return false;
            }
        }
        WorldPackets::Group::GroupInvite p;
        p.memberName = target->GetName();
        bot->GetSession()->HandleGroupInviteOpcode(p);
        bool const ok = (target->GetGroupInvite() != nullptr);
        outMessage = ok ? ("group_invite: invited " + std::string(target->GetName()) + ".") : "group_invite: invite did not take effect.";
        return ok;
    }

    bool GroupAccept(Player* bot, Player* expectedInviter, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
        {
            outMessage = "group_accept: bot is unavailable.";
            return false;
        }
        Group* grp = bot->GetGroupInvite();
        if (!grp)
        {
            outMessage = "group_accept: no pending group invite.";
            return false;
        }
        if (expectedInviter && grp->GetLeaderGuid() != expectedInviter->GetObjectGuid())
        {
            outMessage = "group_accept: pending invite is not from issuing owner.";
            return false;
        }
        bot->GetSession()->HandleGroupAcceptOpcode(NullClientPacket(CMSG_GROUP_ACCEPT));
        bool const ok = (bot->GetGroup() != nullptr && bot->GetGroupInvite() == nullptr);
        outMessage = ok ? "group_accept: joined group." : "group_accept: failed to join group.";
        return ok;
    }

    bool GroupDecline(Player* bot, Player* expectedInviter, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
        {
            outMessage = "group_decline: bot is unavailable.";
            return false;
        }
        Group* grp = bot->GetGroupInvite();
        if (!grp)
        {
            outMessage = "group_decline: no pending group invite.";
            return false;
        }
        if (expectedInviter && grp->GetLeaderGuid() != expectedInviter->GetObjectGuid())
        {
            outMessage = "group_decline: pending invite is not from issuing owner.";
            return false;
        }
        bot->GetSession()->HandleGroupDeclineOpcode(NullClientPacket(CMSG_GROUP_DECLINE));
        bool const ok = (bot->GetGroupInvite() == nullptr);
        outMessage = ok ? "group_decline: declined group invite." : "group_decline: failed to decline invite.";
        return ok;
    }

    bool GroupShare(Player* bot, uint32 questId, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
        {
            outMessage = "group_share: bot is unavailable.";
            return false;
        }
        if (!bot->GetGroup())
        {
            outMessage = "group_share: bot is not in a group.";
            return false;
        }
        if (questId > 0)
        {
            if (!sObjectMgr.GetQuestTemplate(questId) || !bot->GetQuestStatusData(questId))
            {
                outMessage = "group_share: quest is not in bot quest log.";
                return false;
            }
            WorldPackets::Quest::PushQuestToParty p;
            p.questId = questId;
            bot->GetSession()->HandlePushQuestToParty(p);
            outMessage = "group_share: pushed quest " + std::to_string(questId) + " to party.";
            return true;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "auto share quest");
        outMessage = ok ? "group_share: shared quests with party." : "group_share: no quests shared.";
        return ok;
    }

    bool OpenObject(Player* bot, uint32 targetGuid, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive() || !targetGuid)
        {
            outMessage = "open: invalid bot or target guid.";
            return false;
        }
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
        {
            outMessage = "open: bot AI unavailable.";
            return false;
        }
        GameObject* go = AzerothFriendShared::FindGameObjectByCounter(bot, targetGuid);
        if (!SameMapAndInstance(bot, go))
        {
            outMessage = "open: target gameobject not found on current map.";
            return false;
        }
        if (!CanActivateQuestGameObject(bot, go))
        {
            outMessage = "open: target gameobject cannot be activated in current state.";
            return false;
        }
        if (bot->GetDistance(go) > 4.5f)
        {
            outMessage = "open: target gameobject is out of interaction range (>4.5y).";
            return false;
        }
        bot->SetFacingToObject(go);
#if HAVE_TORTOISEBOTS
        GameObjectInfo const* goInfo = go->GetGOInfo();
        ai::Event event("", goInfo ? goInfo->name : "");
        bool const ok = ai->DoSpecificAction("use", event);
        outMessage = ok ? "open: interacted with gameobject." : "open: failed to use gameobject.";
        return ok;
#else
        outMessage = "open: TortoiseBots unavailable.";
        return false;
#endif
    }

    bool DisenchantItem(Player* bot, std::string const& itemQuery, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || bot->IsMounted())
        {
            outMessage = "disenchant: bot cannot disenchant in current state.";
            return false;
        }
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
        {
            outMessage = "disenchant: bot AI unavailable.";
            return false;
        }
        if (!bot->HasSpell(13262))
        {
            outMessage = "disenchant: bot does not know Disenchant.";
            return false;
        }
        if (itemQuery.empty())
        {
            outMessage = "disenchant: item is required.";
            return false;
        }

        uint32 targetItemId = 0;
        std::string cleanName = itemQuery;
        std::regex linkRegex(R"(\|Hitem:(\d+))");
        std::smatch linkMatch;
        if (std::regex_search(itemQuery, linkMatch, linkRegex) && linkMatch.size() > 1)
        {
            if (!TryParseUint32(linkMatch[1].str(), targetItemId) || targetItemId == 0)
            {
                outMessage = "disenchant: invalid item link.";
                return false;
            }
        }
        else if (std::all_of(itemQuery.begin(), itemQuery.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        {
            if (!TryParseUint32(itemQuery, targetItemId) || targetItemId == 0)
            {
                outMessage = "disenchant: invalid item id.";
                return false;
            }
        }
        else
        {
            if (!cleanName.empty() && cleanName.front() == '[') cleanName.erase(0, 1);
            if (!cleanName.empty() && cleanName.back() == ']') cleanName.pop_back();
        }

        Item* matchedItem = nullptr;
        auto checkDisenchantMatch = [&](Item* item) -> bool
        {
            if (!item)
                return false;
            ItemPrototype const* proto = item->GetProto();
            if (!proto || !proto->DisenchantID)
                return false;
            if (targetItemId != 0)
                return proto->ItemId == targetItemId;
            return proto->Name1 && *proto->Name1 && ContainsCi(proto->Name1, cleanName);
        };

        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END && !matchedItem; ++i)
        {
            if (Item* cand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            {
                if (checkDisenchantMatch(cand))
                    matchedItem = cand;
            }
        }
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END && !matchedItem; ++b)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            if (Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr)
            {
                for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                {
                    if (Item* cand = bag->GetItemByPos(s))
                    {
                        if (checkDisenchantMatch(cand))
                        {
                            matchedItem = cand;
                            break;
                        }
                    }
                }
            }
        }

        if (!matchedItem)
        {
            outMessage = "disenchant: no matching disenchantable item in bags.";
            return false;
        }
#if HAVE_TORTOISEBOTS
        std::string const param = "13262 " + FormatItemHyperlink(matchedItem->GetProto(), 1);
        ai::Event event("cast", param, bot);
        bool const ok = ai->DoSpecificAction("cast", event);
        outMessage = ok ? (std::string("disenchant: casting on ") + matchedItem->GetProto()->Name1 + ".") : "disenchant: cast failed.";
        return ok;
#else
        outMessage = "disenchant: TortoiseBots unavailable.";
        return false;
#endif
    }

    namespace
    {
        bool ParseItemQueryForOwner(std::string const& itemQuery, uint32& outItemId, std::string& outCleanName)
        {
            outItemId = 0;
            outCleanName = itemQuery;
            if (itemQuery.empty())
                return false;

            std::regex linkRegex(R"(\|Hitem:(\d+))");
            std::smatch linkMatch;
            if (std::regex_search(itemQuery, linkMatch, linkRegex) && linkMatch.size() > 1)
                return TryParseUint32(linkMatch[1].str(), outItemId) && outItemId != 0;

            if (std::all_of(itemQuery.begin(), itemQuery.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                return TryParseUint32(itemQuery, outItemId) && outItemId != 0;

            if (!outCleanName.empty() && outCleanName.front() == '[') outCleanName.erase(0, 1);
            if (!outCleanName.empty() && outCleanName.back() == ']') outCleanName.pop_back();
            return !outCleanName.empty();
        }

        bool ItemMatchesQuery(Item const* item, uint32 targetItemId, std::string const& cleanName)
        {
            if (!item || !item->GetProto())
                return false;
            ItemPrototype const* proto = item->GetProto();
            if (targetItemId != 0)
                return proto->ItemId == targetItemId;
            return proto->Name1 && *proto->Name1 && ContainsCi(proto->Name1, cleanName);
        }

        Item* FindBagItemForOwner(Player* bot, std::string const& itemQuery)
        {
            uint32 targetItemId = 0;
            std::string cleanName;
            if (!bot || !ParseItemQueryForOwner(itemQuery, targetItemId, cleanName))
                return nullptr;

            for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            {
                if (Item* cand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                {
                    if (ItemMatchesQuery(cand, targetItemId, cleanName))
                        return cand;
                }
            }
            for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
            {
                Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
                if (Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr)
                {
                    for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                    {
                        if (Item* cand = bag->GetItemByPos(static_cast<uint8>(s)))
                        {
                            if (ItemMatchesQuery(cand, targetItemId, cleanName))
                                return cand;
                        }
                    }
                }
            }
            return nullptr;
        }

        Item* FindEquippedItemForOwner(Player* bot, std::string const& itemQuery)
        {
            uint32 targetItemId = 0;
            std::string cleanName;
            if (!bot || !ParseItemQueryForOwner(itemQuery, targetItemId, cleanName))
                return nullptr;

            for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            {
                if (Item* cand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                {
                    if (ItemMatchesQuery(cand, targetItemId, cleanName))
                        return cand;
                }
            }
            return nullptr;
        }
    }

    bool UseItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage)
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, outMessage))
            return false;
        if (!bot->IsInWorld() || !bot->IsAlive() || bot->IsBeingTeleported())
        {
            outMessage = "use_item: bot must be alive and in world.";
            return false;
        }
        Item* item = FindBagItemForOwner(bot, itemQuery);
        if (!item)
        {
            outMessage = "use_item: matching item not found in bags.";
            return false;
        }
        InventoryResult const res = bot->CanUseItem(item);
        if (res != EQUIP_ERR_OK)
        {
            outMessage = "use_item: item cannot be used right now (err=" + std::to_string(res) + ").";
            return false;
        }
        SpellCastTargets targets;
        bot->CastItemUseSpell(item, targets);
        outMessage = "use_item: used " + FormatItemHyperlink(item->GetProto(), 1) + ".";
        return true;
    }

    bool EquipItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage)
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, outMessage))
            return false;
        if (!bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat())
        {
            outMessage = "equip_item: bot must be alive and out of combat.";
            return false;
        }
        Item* item = FindBagItemForOwner(bot, itemQuery);
        if (!item)
        {
            outMessage = "equip_item: matching item not found in bags.";
            return false;
        }
        uint16 dest = 0;
        InventoryResult const res = bot->CanEquipItem(NULL_SLOT, dest, item, true);
        if (res != EQUIP_ERR_OK)
        {
            outMessage = "equip_item: cannot equip item (err=" + std::to_string(res) + ").";
            return false;
        }
        std::string const link = FormatItemHyperlink(item->GetProto(), 1);
        bot->SwapItem(item->GetPos(), dest);
        outMessage = "equip_item: equipped " + link + ".";
        return true;
    }

    bool UnequipItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage)
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, outMessage))
            return false;
        if (!bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat())
        {
            outMessage = "unequip_item: bot must be alive and out of combat.";
            return false;
        }
        Item* item = FindEquippedItemForOwner(bot, itemQuery);
        if (!item)
        {
            outMessage = "unequip_item: matching equipped item not found.";
            return false;
        }
        ItemPosCountVec dest;
        InventoryResult const res = bot->CanStoreItem(NULL_BAG, NULL_SLOT, dest, item, false);
        if (res != EQUIP_ERR_OK)
        {
            outMessage = "unequip_item: no free bag space to unequip item.";
            return false;
        }
        std::string const link = FormatItemHyperlink(item->GetProto(), 1);
        bot->RemoveItem(INVENTORY_SLOT_BAG_0, item->GetSlot(), true);
        bot->StoreItem(dest, item, true);
        outMessage = "unequip_item: unequipped " + link + ".";
        return true;
    }

    bool DisenchantItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage)
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, outMessage))
            return false;
        return DisenchantItem(bot, itemQuery, outMessage);
    }

    bool DestroyItemOwner(Player* bot, Player* master, std::string const& itemQuery, std::string& outMessage)
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, outMessage))
            return false;
        if (!bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat())
        {
            outMessage = "destroy_item: bot must be alive and out of combat.";
            return false;
        }
        Item* item = FindBagItemForOwner(bot, itemQuery);
        if (!item || !item->GetProto())
        {
            outMessage = "destroy_item: matching item not found in bags.";
            return false;
        }
        uint16 const pos = item->GetPos();
        if (!Player::IsInventoryPos(pos) || Player::IsEquipmentPos(pos) || Player::IsBankPos(pos))
        {
            outMessage = "destroy_item: refused (only bag inventory items can be destroyed).";
            return false;
        }
        ItemPrototype const* proto = item->GetProto();
        if (proto->Class == ITEM_CLASS_QUEST || proto->StartQuest != 0)
        {
            outMessage = "destroy_item: refused (quest items are protected).";
            return false;
        }
        if (Bag* bag = item->IsBag() ? static_cast<Bag*>(item) : nullptr)
        {
            if (!bag->IsEmpty())
            {
                outMessage = "destroy_item: refused (cannot destroy a non-empty bag).";
                return false;
            }
        }
#if HAVE_TORTOISEBOTS
        if (TortoiseBots::RunGivenItems::Has(item->GetObjectGuid().GetCounter()))
        {
            outMessage = "destroy_item: refused (run-given items are protected).";
            return false;
        }
#endif
        std::string const link = FormatItemHyperlink(proto, item->GetCount());
        bot->DestroyItem(item->GetBagSlot(), item->GetSlot(), true);
        outMessage = "destroy_item: destroyed " + link + ".";
        return true;
    }

    bool TradeItemToOwner(Player* bot, Player* master, std::string const& itemQuery, uint32 count, std::string& outMessage)
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, outMessage))
            return false;
        if (!bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || !master || !master->IsInWorld() || !master->IsAlive())
        {
            outMessage = "trade_item: bot and owner must be alive and out of combat.";
            return false;
        }
        if (!bot->IsWithinDistInMap(master, 11.0f))
        {
            outMessage = "trade_item: owner must be within 11 yards of bot.";
            return false;
        }
        Item* item = FindBagItemForOwner(bot, itemQuery);
        if (!item)
        {
            outMessage = "trade_item: matching item not found in bags.";
            return false;
        }
        if (item->IsSoulBound() || !item->CanBeTraded())
        {
            outMessage = "trade_item: item is soulbound or cannot be traded.";
            return false;
        }
        if (!bot->GetTrader())
        {
            if (!InitiateTrade(bot, master))
            {
                outMessage = "trade_item: failed to initiate trade with owner.";
                return false;
            }
        }
        else if (bot->GetTrader() != master)
        {
            outMessage = "trade_item: bot is already trading with someone else.";
            return false;
        }

        std::string link;
        if (!TradeSetItem(bot, itemQuery, count == 0 ? 1u : count, -1, &link))
        {
            outMessage = "trade_item: failed to place item in trade window.";
            return false;
        }
        outMessage = "trade_item: placed " + link + " in trade with " + master->GetName() + ".";
        return true;
    }

    bool AhSell(Player* bot, std::string const& itemQuery, std::string const& priceStr, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || !GetVerifiedAi(bot))
        {
            outMessage = "ah_sell: bot is unavailable or in combat.";
            return false;
        }
        if (itemQuery.empty() || priceStr.empty())
        {
            outMessage = "ah_sell: item and price are required.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "ah", priceStr + " " + itemQuery);
        outMessage = ok ? ("ah_sell: posted " + itemQuery + " for " + priceStr + ".") : "ah_sell: failed to post auction (check auctioneer range, item, and deposit).";
        return ok;
    }

    bool AhBuy(Player* bot, std::string const& itemQuery, std::string const& priceStr, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || !GetVerifiedAi(bot))
        {
            outMessage = "ah_buy: bot is unavailable or in combat.";
            return false;
        }
        if (itemQuery.empty())
        {
            outMessage = "ah_buy: item is required.";
            return false;
        }
        std::string const param = (priceStr.empty() ? "0c" : priceStr) + " " + itemQuery;
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "ah bid", param);
        outMessage = ok ? ("ah_buy: bid/bought " + itemQuery + ".") : "ah_buy: failed to bid/buy auction (check auctioneer range, item, and funds).";
        return ok;
    }

    bool ExecutePlayerbotCommand(Player* bot, std::string const& command, Player* senderOverride)
    {
        return AzerothFriendPlayerbotActions::DoCommand(bot, command, senderOverride);
    }

    void TriggerStuckRecovery(Player* bot, float targetX, float targetY, float targetZ)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)targetX;
        (void)targetY;
        (void)targetZ;
        return;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !ai || bot->IsTaxiFlying() || bot->IsBeingTeleported())
            return;

        AF_LOG_INFO("[AzerothFriend] Bot {} stuck during movement! Attempting recovery.", bot->GetName());

        if (!bot->IsInWater())
            ai->DoSpecificAction("jump", ai::Event(), true);

        float const bx = bot->GetPositionX();
        float const by = bot->GetPositionY();
        float const dx = targetX - bx;
        float const dy = targetY - by;
        float const len = std::hypot(dx, dy);

        bool movedLateral = false;
        if (len > 0.5f)
        {
            uint32 const guid = bot->GetObjectGuid().GetCounter();
            bool& flip = s_stuckLateralFlip[guid];
            float const sign = flip ? -1.0f : 1.0f;
            flip = !flip;

            float const px = (-dy / len) * sign;
            float const py = (dx / len) * sign;
            float const latX = bx + px * 5.0f + (dx / len) * 2.0f;
            float const latY = by + py * 5.0f + (dy / len) * 2.0f;

            AutopilotRoutePoint detour;
            if (AzerothFriendRoute::WalkableNear(bot, latX, latY, detour))
                movedLateral = AzerothFriendMovement::MoveTo(ai, detour.x, detour.y, detour.z, true);
        }

        if (!movedLateral)
        {
            if (ai->GetAiObjectContext())
            {
                if (auto* lastMoveVal = ai->GetAiObjectContext()->GetValue<ai::LastMovement&>("last movement"))
                {
                    AfStuckAction unstick(ai);
                    if (unstick.CallTryPlaceUnstick(lastMoveVal->Get()))
                        return;
                }
            }
            AzerothFriendPlayerbotActions::MoveToCoords(bot, targetX, targetY, targetZ, 2.0f);
        }
#endif
    }

    void AutoRepairAll(Player* bot)
    {
        if (bot)
            AzerothFriendPlayerbotActions::DoAction(bot, "repair");
    }

    uint32 AutoSellJunk(Player* bot)
    {
        if (!bot)
            return 0;
        return AzerothFriendPlayerbotActions::DoAction(bot, "sell", "*poor") ? 1u : 0u;
    }

    void AutoEquipUpgrades(Player* bot)
    {
        if (bot)
            AzerothFriendPlayerbotActions::DoAction(bot, "equip upgrades");
    }

    bool ClaimBot(Player* bot)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;

        uint32 const lowGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(s_claimMutex);
            s_claimedBots.insert(lowGuid);
        }

        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord rec;
            if (!sAFLiveState->GetBotControl(lowGuid, rec))
            {
                rec.botGuid = lowGuid;
                rec.botName = bot->GetName();
            }
            rec.bridgeEnabled = false;
            rec.autonomyEnabled = false;
            ++rec.controlRevision;
            sAFLiveState->UpsertBotControl(rec);
        }

        std::string leaseReason;
        if (!AzerothFriendAiControl::AcquireClaim(bot, &leaseReason))
        {
            {
                std::lock_guard<std::mutex> lock(s_claimMutex);
                s_claimedBots.erase(lowGuid);
            }
            if (sAzerothFriendConfig->debug)
            {
                AF_LOG_DEBUG("[AzerothFriend] Claim lease not acquired for {} ({}).",
                             bot->GetName() ? bot->GetName() : "", leaseReason);
            }
            return false;
        }

        if (sAzerothFriendConfig->debug)
        {
            AF_LOG_DEBUG("[AzerothFriend] Claimed bot {} (GUID: {})", bot->GetName(), lowGuid);
        }
        return true;
    }

    void ReleaseBot(Player* bot)
    {
        if (!bot)
            return;

        uint32 const lowGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(s_claimMutex);
            s_claimedBots.erase(lowGuid);
        }
        {
            std::lock_guard<std::mutex> lock(s_spreadMutex);
            s_spreadActiveBots.erase(lowGuid);
        }

        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord rec;
            if (sAFLiveState->GetBotControl(lowGuid, rec))
            {
                rec.bridgeEnabled = true;
                ++rec.controlRevision;
                sAFLiveState->UpsertBotControl(rec);
            }
        }

        AzerothFriendAiControl::ReleaseClaim(bot, "manual release");
        AzerothFriendAiControl::Release(bot, "manual release");
    }

    void PurgeClaimForGuid(ObjectGuid guid)
    {
        if (guid.IsEmpty() || !guid.IsPlayer())
            return;
        uint32 const lowGuid = guid.GetCounter();
        {
            std::lock_guard<std::mutex> lock(s_claimMutex);
            s_claimedBots.erase(lowGuid);
        }

        // A claim-held AI lease is persistent, so lifecycle purges (login, logout,
        // delete) must end it explicitly without touching ordinary timed leases.
        if (Player* bot = FindPlayerByCounter(lowGuid))
            AzerothFriendAiControl::ReleaseClaim(bot, "claim purged");
        else
            AzerothFriendAiControl::ReleaseClaimGuid(lowGuid);
    }

    bool IsBotClaimed(Player* bot)
    {
        if (!bot)
            return false;

        uint32 const lowGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(s_claimMutex);
            if (s_claimedBots.find(lowGuid) != s_claimedBots.end())
                return true;
        }

        if (!sAzerothFriendConfig->nativeModeEnable)
        {
            AzerothFriend::BotControlRecord control;
            if (sAFLiveState && sAFLiveState->GetBotControl(lowGuid, control))
                return !control.bridgeEnabled;
        }

        return false;
    }

    std::string CollectSelfContext(Player* bot)
    {
        if (!bot)
            return "{}";

        std::ostringstream ss;
        ss << "{";

        uint32 equippedCount = 0;
        uint32 totalIlvl = 0;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD)
                continue;
            if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            {
                totalIlvl += item->GetProto()->ItemLevel;
                ++equippedCount;
            }
        }
        uint32 const avgIlvl = equippedCount ? totalIlvl / equippedCount : 0;
        ss << "\"avg_item_level\":" << avgIlvl
           << ",\"avg_ilvl\":" << avgIlvl;

        uint32 freeSlots = 0;
        uint32 totalSlots = (INVENTORY_SLOT_ITEM_END - INVENTORY_SLOT_ITEM_START);
        uint32 waterCount = 0;
        uint32 foodCount = 0;
        uint32 potionsCount = 0;

        auto tallyConsumable = [&](Item* item)
        {
            if (!item)
                return;
            ItemPrototype const* tmpl = item->GetProto();
            if (!tmpl || tmpl->Class != ITEM_CLASS_CONSUMABLE || (!tmpl->Name1 || !*tmpl->Name1))
                return;
            std::string nl = tmpl->Name1;
            std::transform(nl.begin(), nl.end(), nl.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (nl.find("water") != std::string::npos || nl.find("drink") != std::string::npos || nl.find("milk") != std::string::npos || nl.find("juice") != std::string::npos || nl.find("tea") != std::string::npos)
                waterCount += item->GetCount();
            else if (nl.find("potion") != std::string::npos || nl.find("elixir") != std::string::npos || nl.find("flask") != std::string::npos || nl.find("bandage") != std::string::npos)
                potionsCount += item->GetCount();
            else
                foodCount += item->GetCount();
        };

        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        {
            Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
            if (!item)
                freeSlots++;
            else
                tallyConsumable(item);
        }

        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            if (Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr)
            {
                uint32 const bSlots = bag->GetBagSize();
                totalSlots += bSlots;
                freeSlots += bag->GetFreeSlots();
                for (uint32 s = 0; s < bSlots; ++s)
                    tallyConsumable(bag->GetItemByPos(s));
            }
        }

        ss << ",\"free_bag_slots\":" << freeSlots
           << ",\"total_bag_slots\":" << totalSlots
           << ",\"water_count\":" << waterCount
           << ",\"food_count\":" << foodCount
           << ",\"potions_count\":" << potionsCount;

        ss << ",\"active_quests\":[";
        uint32 questCount = 0;
        for (auto const& pair : bot->GetQuestStatusMap())
        {
            if (pair.second.m_status == QUEST_STATUS_INCOMPLETE)
            {
                if (Quest const* q = sObjectMgr.GetQuestTemplate(pair.first))
                {
                    if (questCount > 0) ss << ",";
                    ss << "{\"id\":" << q->GetQuestId() << ",\"title\":\""
                       << EscapeJson(q->GetTitle()) << "\"}";
                    if (++questCount >= 10)
                        break;
                }
            }
        }
        ss << "]";

        uint32 const money = bot->GetMoney();
        ss << ",\"money\":{\"gold\":" << (money / 10000)
           << ",\"silver\":" << ((money % 10000) / 100)
           << ",\"copper\":" << (money % 100) << "}";

        static std::vector<std::pair<uint32, char const*>> const kProfessions = {
            { SKILL_BLACKSMITHING, "Blacksmithing" },
            { SKILL_LEATHERWORKING, "Leatherworking" },
            { SKILL_ALCHEMY, "Alchemy" },
            { SKILL_HERBALISM, "Herbalism" },
            { SKILL_MINING, "Mining" },
            { SKILL_TAILORING, "Tailoring" },
            { SKILL_ENGINEERING, "Engineering" },
            { SKILL_ENCHANTING, "Enchanting" },
            { SKILL_SKINNING, "Skinning" },
            { SKILL_COOKING, "Cooking" },
            { SKILL_FIRST_AID, "First Aid" },
            { SKILL_FISHING, "Fishing" }
        };

        ss << ",\"professions\":[";
        bool firstProf = true;
        for (auto const& prof : kProfessions)
        {
            if (bot->HasSkill(prof.first))
            {
                if (!firstProf) ss << ",";
                ss << "{\"id\":" << prof.first
                   << ",\"name\":\"" << prof.second << "\""
                   << ",\"value\":" << static_cast<uint32>(bot->GetSkillValue(prof.first))
                   << ",\"max\":" << static_cast<uint32>(bot->GetSkillMaxPure(prof.first)) << "}";
                firstProf = false;
            }
        }
        ss << "]";

#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = GetVerifiedAi(bot))
        {
            ss << ",\"playerbot\":{\"strategies_combat\":[";
            bool firstCbt = true;
            for (std::string_view sv : ai->GetStrategies(BotState::BOT_STATE_COMBAT))
            {
                if (!firstCbt) ss << ",";
                ss << "\"" << EscapeJson(std::string(sv)) << "\"";
                firstCbt = false;
            }
            ss << "],\"strategies_non_combat\":[";
            bool firstNc = true;
            for (std::string_view sv : ai->GetStrategies(BotState::BOT_STATE_NON_COMBAT))
            {
                if (!firstNc) ss << ",";
                ss << "\"" << EscapeJson(std::string(sv)) << "\"";
                firstNc = false;
            }
            ss << "]}";
        }
#endif

        ss << "}";
        return ss.str();
    }

    std::string BuildBoundedActiveQuestsJson(Player* bot, uint32 maxQuests)
    {
        if (!bot || !bot->IsInWorld() || maxQuests == 0)
            return "[]";

        std::ostringstream ss;
        ss << "[";
        uint32 questCount = 0;
        for (auto const& pair : bot->GetQuestStatusMap())
        {
            if (questCount >= maxQuests)
                break;
            uint32 const questId = pair.first;
            QuestStatusData const& qStatus = pair.second;
            QuestStatus const status = qStatus.m_status;
            if (qStatus.m_rewarded || (status != QUEST_STATUS_INCOMPLETE && status != QUEST_STATUS_COMPLETE))
                continue;
            Quest const* q = sObjectMgr.GetQuestTemplate(questId);
            if (!q)
                continue;

            std::string title = q->GetTitle();
            if (title.size() > 64)
                title.resize(64);

            if (questCount > 0)
                ss << ",";
            ++questCount;

            bool const isComplete = (status == QUEST_STATUS_COMPLETE);
            bool const needsRewardChoice = (q->GetRewChoiceItemsCount() > 1);

            ss << "{\"id\":" << questId
               << ",\"title\":\"" << EscapeJson(title) << "\""
               << ",\"status\":\"" << (isComplete ? "complete" : "incomplete") << "\""
               << ",\"complete\":" << (isComplete ? "true" : "false")
               << ",\"needs_reward_choice\":" << (needsRewardChoice ? "true" : "false")
               << ",\"objectives\":[";

            uint32 objCount = 0;
            constexpr uint32 kMaxObjectivesPerQuest = 6;
            auto emitObjective = [&](char const* kind, uint32 entry, std::string name, uint32 current, uint32 required)
            {
                if (objCount >= kMaxObjectivesPerQuest || required == 0)
                    return;
                if (name.size() > 48)
                    name.resize(48);
                if (objCount > 0)
                    ss << ",";
                ++objCount;
                ss << "{\"kind\":\"" << kind << "\""
                   << ",\"entry\":" << entry
                   << ",\"name\":\"" << EscapeJson(name) << "\""
                   << ",\"current\":" << current
                   << ",\"required\":" << required
                   << ",\"done\":" << (current >= required ? "true" : "false") << "}";
            };

            for (uint8 j = 0; j < QUEST_ITEM_OBJECTIVES_COUNT && objCount < kMaxObjectivesPerQuest; ++j)
            {
                if (q->ReqItemId[j] == 0 || q->ReqItemCount[j] == 0)
                    continue;
                ItemPrototype const* proto = sObjectMgr.GetItemPrototype(q->ReqItemId[j]);
                emitObjective("item", q->ReqItemId[j], proto ? proto->Name1 : "", qStatus.m_itemcount[j], q->ReqItemCount[j]);
            }

            for (uint8 j = 0; j < QUEST_OBJECTIVES_COUNT && objCount < kMaxObjectivesPerQuest; ++j)
            {
                if (q->ReqCreatureOrGOId[j] == 0 || q->ReqCreatureOrGOCount[j] == 0)
                    continue;
                if (q->ReqCreatureOrGOId[j] > 0)
                {
                    uint32 const entry = static_cast<uint32>(q->ReqCreatureOrGOId[j]);
                    CreatureInfo const* info = sObjectMgr.GetCreatureTemplate(entry);
                    char const* kind = "kill";
                    if (q->ReqSpell[j] != 0)
                        kind = "spell";
                    else if (q->HasSpecialFlag(QUEST_SPECIAL_FLAG_SPEAKTO) && !q->HasSpecialFlag(QUEST_SPECIAL_FLAG_KILL_OR_CAST))
                        kind = "talk";
                    emitObjective(kind, entry, info ? info->name : "", qStatus.m_creatureOrGOcount[j], q->ReqCreatureOrGOCount[j]);
                }
                else
                {
                    uint32 const entry = static_cast<uint32>(-q->ReqCreatureOrGOId[j]);
                    GameObjectInfo const* info = sObjectMgr.GetGameObjectTemplate(entry);
                    char const* kind = (q->ReqSpell[j] != 0) ? "spell" : "object";
                    emitObjective(kind, entry, info ? info->name : "", qStatus.m_creatureOrGOcount[j], q->ReqCreatureOrGOCount[j]);
                }
            }

            if (q->HasSpecialFlag(QUEST_SPECIAL_FLAG_EXPLORATION_OR_EVENT) && objCount < kMaxObjectivesPerQuest)
                emitObjective("explore", 0, "", qStatus.m_explored ? 1 : 0, 1);

            ss << "]}";
        }
        ss << "]";
        return ss.str();
    }

    void GetQuestItemDropSources(uint32 itemId, std::vector<uint32>& outCreatureEntries, std::vector<uint32>& outGoEntries)
    {
        outCreatureEntries.clear();
        outGoEntries.clear();
        if (itemId == 0)
            return;

        constexpr size_t kMaxCachedItems = 512;
        constexpr size_t kMaxSourcesPerType = 128;

        {
            std::lock_guard<std::mutex> lock(s_questDropCacheMutex);
            auto it = s_questDropCache.find(itemId);
            if (it != s_questDropCache.end())
            {
                outCreatureEntries = it->second.creatureEntries;
                outGoEntries = it->second.goEntries;
                return;
            }
        }

        std::unordered_set<uint32> creatureLootIds;
        if (std::unique_ptr<QueryResult> res{ WorldDatabase.PQuery(
            "SELECT DISTINCT entry FROM creature_loot_template WHERE item = %u LIMIT %u",
            itemId, static_cast<uint32>(kMaxSourcesPerType)) })
        {
            do
            {
                Field* f = res->Fetch();
                if (uint32 const lootId = f[0].GetUInt32())
                    creatureLootIds.insert(lootId);
            } while (res->NextRow());
        }

        std::unordered_set<uint32> goLootIds;
        if (std::unique_ptr<QueryResult> res{ WorldDatabase.PQuery(
            "SELECT DISTINCT entry FROM gameobject_loot_template WHERE item = %u LIMIT %u",
            itemId, static_cast<uint32>(kMaxSourcesPerType)) })
        {
            do
            {
                Field* f = res->Fetch();
                if (uint32 const lootId = f[0].GetUInt32())
                    goLootIds.insert(lootId);
            } while (res->NextRow());
        }

        std::vector<uint32> creatureEntries;
        if (!creatureLootIds.empty())
        {
            for (auto const& kv : sObjectMgr.GetCreatureInfoMap())
            {
                if (kv.second && kv.second->loot_id != 0 && creatureLootIds.count(kv.second->loot_id))
                {
                    creatureEntries.push_back(kv.first);
                    if (creatureEntries.size() >= kMaxSourcesPerType)
                        break;
                }
            }
        }

        std::vector<uint32> goEntries;
        if (!goLootIds.empty())
        {
            for (auto const& kv : sObjectMgr.GetGameObjectInfoMap())
            {
                uint32 const lootId = kv.second->GetLootId();
                if (lootId != 0 && goLootIds.count(lootId))
                {
                    goEntries.push_back(kv.first);
                    if (goEntries.size() >= kMaxSourcesPerType)
                        break;
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(s_questDropCacheMutex);
            auto it = s_questDropCache.find(itemId);
            if (it == s_questDropCache.end())
            {
                if (s_questDropCacheOrder.size() >= kMaxCachedItems)
                {
                    uint32 const evictId = s_questDropCacheOrder.front();
                    s_questDropCacheOrder.pop_front();
                    s_questDropCache.erase(evictId);
                }
                s_questDropCacheOrder.push_back(itemId);
                s_questDropCache.emplace(itemId, QuestItemDropCacheEntry{ creatureEntries, goEntries });
            }
            else
            {
                creatureEntries = it->second.creatureEntries;
                goEntries = it->second.goEntries;
            }
        }

        outCreatureEntries = std::move(creatureEntries);
        outGoEntries = std::move(goEntries);
    }

    QuestItemDropSources CollectActiveQuestNeededItemSources(Player* bot)
    {
        QuestItemDropSources sources;
        if (!bot || !bot->IsInWorld())
            return sources;

        for (auto const& pair : bot->GetQuestStatusMap())
        {
            QuestStatusData const& qStatus = pair.second;
            if (qStatus.m_rewarded || qStatus.m_status != QUEST_STATUS_INCOMPLETE)
                continue;

            Quest const* q = sObjectMgr.GetQuestTemplate(pair.first);
            if (!q)
                continue;

            for (uint8 j = 0; j < QUEST_ITEM_OBJECTIVES_COUNT; ++j)
            {
                uint32 const itemId = q->ReqItemId[j];
                uint32 const reqCount = q->ReqItemCount[j];
                if (itemId == 0 || reqCount == 0 || qStatus.m_itemcount[j] >= reqCount)
                    continue;

                std::vector<uint32> creatureEntries;
                std::vector<uint32> goEntries;
                GetQuestItemDropSources(itemId, creatureEntries, goEntries);

                if (!creatureEntries.empty())
                {
                    sources.creatureEntries.insert(creatureEntries.begin(), creatureEntries.end());
                    sources.itemCreatureEntries[itemId] = std::move(creatureEntries);
                }
                if (!goEntries.empty())
                {
                    sources.goEntries.insert(goEntries.begin(), goEntries.end());
                    sources.itemGoEntries[itemId] = std::move(goEntries);
                }
            }
        }

        return sources;
    }

    std::vector<NearbyProfessionObject> CollectNearbyProfessionObjects(Player* bot, float radius)
    {
        std::vector<NearbyProfessionObject> result;
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || radius <= 0.0f)
            return result;

        struct ProfessionGoRangeCheck
        {
            Player const* bot;
            float range;
            bool operator()(GameObject* go) const
            {
                return go && go->IsInWorld() && go->isSpawned() && bot->IsWithinDistInMap(go, range);
            }
        };

        std::list<GameObject*> objects;
        ProfessionGoRangeCheck check{ bot, radius };
        MaNGOS::GameObjectListSearcher<ProfessionGoRangeCheck> searcher(objects, check);
        Cell::VisitGridObjects(bot, searcher, radius);

        for (GameObject* go : objects)
        {
            if (!go || !go->IsInWorld() || !go->isSpawned())
                continue;

            GameObjectInfo const* info = go->GetGOInfo();
            if (!info)
                continue;

            GameobjectTypes const goType = go->GetGoType();
            if (goType != GAMEOBJECT_TYPE_CHEST &&
                goType != GAMEOBJECT_TYPE_SPELL_FOCUS &&
                goType != GAMEOBJECT_TYPE_GOOBER)
                continue;

            if (goType == GAMEOBJECT_TYPE_SPELL_FOCUS)
            {
                uint32 const focusId = info->spellFocus.focusId;
                NearbyProfessionObject obj;
                obj.guid = go->GetObjectGuid().GetCounter();
                obj.entry = go->GetEntry();
                obj.name = info->name;
                obj.kind = "spell_focus";
                obj.spellFocusId = focusId;
                obj.spellFocusName = ResolveSpellFocusLabel(focusId, info->name);
                obj.distance = bot->GetDistance(go);
                obj.x = go->GetPositionX();
                obj.y = go->GetPositionY();
                obj.z = go->GetPositionZ();
                result.push_back(std::move(obj));
                continue;
            }

            if (goType == GAMEOBJECT_TYPE_CHEST && go->getLootState() != GO_READY)
                continue;

            uint32 const lockId = info->GetLockId();
            if (!lockId)
                continue;

            LockEntry const* lockInfo = sLockStore.LookupEntry(lockId);
            if (!lockInfo)
                continue;

            for (int j = 0; j < MAX_LOCK_CASE; ++j)
            {
                if (lockInfo->Type[j] != LOCK_KEY_SKILL)
                    continue;

                SkillType const skillId = SkillByLockType(LockType(lockInfo->Index[j]));
                char const* kindStr = nullptr;
                switch (skillId)
                {
                    case SKILL_HERBALISM:   kindStr = "herbalism"; break;
                    case SKILL_MINING:      kindStr = "mining"; break;
                    case SKILL_LOCKPICKING: kindStr = "lockpicking"; break;
                    case SKILL_FISHING:     kindStr = "fishing"; break;
                    default: break;
                }
                if (!kindStr)
                    continue;

                uint32 const reqSkill = lockInfo->Skill[j];
                uint32 const skillVal = static_cast<uint32>(bot->GetSkillValue(skillId));
                bool const canGather = (skillVal >= reqSkill) && (reqSkill > 0 || bot->HasSkill(skillId));

                NearbyProfessionObject obj;
                obj.guid = go->GetObjectGuid().GetCounter();
                obj.entry = go->GetEntry();
                obj.name = info->name;
                obj.kind = kindStr;
                obj.skillId = static_cast<uint32>(skillId);
                obj.reqSkill = reqSkill;
                obj.botSkill = skillVal;
                obj.canGather = canGather;
                obj.distance = bot->GetDistance(go);
                obj.x = go->GetPositionX();
                obj.y = go->GetPositionY();
                obj.z = go->GetPositionZ();
                result.push_back(std::move(obj));
                break;
            }
        }

        std::sort(result.begin(), result.end(), [](NearbyProfessionObject const& a, NearbyProfessionObject const& b)
        {
            return a.distance < b.distance;
        });

        return result;
    }

    namespace
    {
        std::string NormalizeTokenLower(std::string const& input)
        {
            size_t begin = input.find_first_not_of(" \t\r\n");
            if (begin == std::string::npos)
                return "";
            size_t end = input.find_last_not_of(" \t\r\n");
            std::string out = input.substr(begin, end - begin + 1);
            std::transform(out.begin(), out.end(), out.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }

        bool ResolveLiveEnemyTarget(Player* bot, Player* master, uint32 targetGuid,
                                    Unit*& outTarget, std::string& outError)
        {
            outTarget = nullptr;
            if (!bot || !bot->IsInWorld() || !bot->GetMap())
            {
                outError = "Bot is not in world.";
                return false;
            }

            Unit* target = nullptr;
            if (targetGuid != 0)
            {
                Player* playerTarget = FindPlayerByCounter(targetGuid);
                Creature* creatureTarget = AzerothFriendShared::FindCreatureByCounter(bot, targetGuid);
                if (playerTarget && creatureTarget)
                {
                    outError = "Ambiguous target guid.";
                    return false;
                }
                target = playerTarget ? static_cast<Unit*>(playerTarget) : static_cast<Unit*>(creatureTarget);
            }
            else if (master && !master->GetSelectionGuid().IsEmpty())
            {
                target = bot->GetMap()->GetUnit(master->GetSelectionGuid());
            }

            if (!target || !target->IsInWorld() || target->GetMap() != bot->GetMap() ||
                target->GetInstanceId() != bot->GetInstanceId())
            {
                outError = "No valid target on bot's current map/instance.";
                return false;
            }

            if (!target->IsAlive())
            {
                outError = "Target is dead.";
                return false;
            }

            if (!bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
            {
                outError = "Target is friendly or cannot be attacked.";
                return false;
            }

            outTarget = target;
            return true;
        }
    }

    bool Come(Player* bot, Player* master, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "come: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "come: bot is dead.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "come: bot is flying or teleporting.";
            return false;
        }
        Player* owner = master ? master : ai->GetLiveMaster();
        if (!owner || !owner->IsInWorld() || !owner->IsAlive() ||
            owner->GetMap() != bot->GetMap() || owner->GetInstanceId() != bot->GetInstanceId())
        {
            outMessage = "come: master is unavailable or on a different map/instance.";
            return false;
        }

        if (sAzerothFriendConfig->autonomyFreeRoam)
        {
            AzerothFriendHunt::CancelHuntForOrder(bot, "come order", false);
            CancelAttackPack(bot->GetObjectGuid().GetCounter());
        }
        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        ai->DropQueuedMovementOrders();
        ai->SetMovementStrategy("stay");
        if (ai::AiObjectContext* ctx = ai->GetAiObjectContext())
        {
            if (auto* posVal = ctx->GetValue<ai::PositionMap&>("position"))
            {
                ai::PositionMap& posMap = posVal->Get();
                posMap["stay"].Set(owner->GetPositionX(), owner->GetPositionY(), owner->GetPositionZ(), owner->GetMapId());
                posMap["return"].Set(owner->GetPositionX(), owner->GetPositionY(), owner->GetPositionZ(), owner->GetMapId());
                posMap["random"].Reset();
            }
        }

        if (bot->GetDistance(owner) <= 2.0f)
        {
            AzerothFriendMovement::Stop(ai);
            outMessage = "come: already at master position and holding.";
            return true;
        }

        if (!AzerothFriendMovement::MoveTo(ai, owner->GetPositionX(), owner->GetPositionY(), owner->GetPositionZ(), true))
        {
            outMessage = "come: no valid path to master.";
            return false;
        }

        outMessage = "come: moving to master position and holding.";
        return true;
#endif
    }

    bool Guard(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "guard: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "guard: bot is dead.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "guard: bot is flying or teleporting.";
            return false;
        }

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        ai->DropQueuedMovementOrders();
        ai->Reset(false);
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "guard chat shortcut");
        outMessage = ok ? "guard: guarding current position." : "guard: failed to activate guard mode.";
        return ok;
#endif
    }

    bool Free(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "free: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "free: bot is dead.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "free: bot is flying or teleporting.";
            return false;
        }
        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "free");

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        ai->DropQueuedMovementOrders();
        ai->Reset(false);
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "free chat shortcut");
        outMessage = ok ? "free: free movement enabled." : "free: failed to activate free mode.";
        return ok;
#endif
    }

    bool Flee(Player* bot, Player* master, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "flee: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "flee: bot is dead.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "flee: bot is flying or teleporting.";
            return false;
        }
        Player* owner = master ? master : ai->GetLiveMaster();
        if (!owner || !owner->IsInWorld() || owner->GetMap() != bot->GetMap())
        {
            outMessage = "flee: master is unavailable or on a different map.";
            return false;
        }

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        ai->DropQueuedMovementOrders();
        ai->ChangeStrategy("-wait for attack", BotState::BOT_STATE_ALL);
        bot->CombatStopWithPets(true);
        ai->Reset(false);
        if (MotionMaster* mm = bot->GetMotionMaster())
            mm->Clear(false);

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "flee chat shortcut");
        outMessage = ok ? "flee: disengaged and fleeing to master." : "flee: failed to enter flee mode.";
        return ok;
#endif
    }

    bool SetFormation(Player* bot, std::string const& formation, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)formation;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "formation: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "formation: bot is dead.";
            return false;
        }

        std::string const norm = NormalizeTokenLower(formation);
        static std::unordered_set<std::string> const kAllowed = {
            "near", "queue", "chaos", "circle", "line", "shield", "arrow", "melee", "far", "default", "reset"
        };
        if (norm.empty() || !kAllowed.count(norm))
        {
            outMessage = "formation: invalid formation (expected near, queue, chaos, circle, line, shield, arrow, melee, far, default, reset).";
            return false;
        }

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "formation", norm);
        outMessage = ok ? ("formation: set to " + norm + ".") : ("formation: failed to set " + norm + ".");
        return ok;
#endif
    }

    bool SetStance(Player* bot, std::string const& stance, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)stance;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "stance: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "stance: bot is dead.";
            return false;
        }

        std::string norm = NormalizeTokenLower(stance);
        if (norm == "turn")
            norm = "turnback";
        static std::unordered_set<std::string> const kAllowed = {
            "near", "tank", "turnback", "behind"
        };
        if (norm.empty() || !kAllowed.count(norm))
        {
            outMessage = "stance: invalid stance (expected near, tank, turnback, behind).";
            return false;
        }

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "stance", norm);
        outMessage = ok ? ("stance: set to " + norm + ".") : ("stance: failed to set " + norm + ".");
        return ok;
#endif
    }

    bool StopCombat(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "stop_combat: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "stop_combat: bot is dead.";
            return false;
        }

        CancelAttackPack(bot->GetObjectGuid().GetCounter());
        bot->CombatStopWithPets(true);
        ai->Reset(false);
        AzerothFriendMovement::Stop(ai);
        outMessage = "stop_combat: combat stopped and AI reset.";
        return true;
#endif
    }

    bool AttackMyTarget(Player* bot, Player* master, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "attack_my_target: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "attack_my_target: bot is dead.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "attack_my_target: bot is flying or teleporting.";
            return false;
        }

        Player* owner = master ? master : ai->GetLiveMaster();
        Unit* target = nullptr;
        std::string targetErr;
        if (!ResolveLiveEnemyTarget(bot, owner, 0, target, targetErr))
        {
            outMessage = "attack_my_target: " + targetErr;
            return false;
        }

        bool const ok = EngageExactTarget(bot, ai, owner, target);
        outMessage = ok ? ("attack_my_target: engaging " + std::string(target->GetName()) + ".")
                        : "attack_my_target: failed to engage target.";
        return ok;
#endif
    }

    bool Interrupt(Player* bot, Player* master, uint32 targetGuid, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        (void)targetGuid;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai || !ai->GetAiObjectContext())
        {
            outMessage = "interrupt: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "interrupt: bot is dead.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "interrupt: bot is flying or teleporting.";
            return false;
        }

        Player* owner = master ? master : ai->GetLiveMaster();
        Unit* target = nullptr;
        std::string targetErr;
        if (targetGuid != 0 || (owner && !owner->GetSelectionGuid().IsEmpty()))
        {
            if (!ResolveLiveEnemyTarget(bot, owner, targetGuid, target, targetErr))
            {
                outMessage = "interrupt: " + targetErr;
                return false;
            }
        }
        else if (Unit* victim = bot->GetVictim())
        {
            if (!victim->IsInWorld() || victim->GetMap() != bot->GetMap() ||
                victim->GetInstanceId() != bot->GetInstanceId() || !victim->IsAlive() ||
                !bot->IsValidAttackTarget(victim) || bot->IsFriendlyTo(victim))
            {
                outMessage = "interrupt: no valid enemy target.";
                return false;
            }
            target = victim;
        }
        else
        {
            outMessage = "interrupt: no enemy target selected.";
            return false;
        }

        if (!target->IsNonMeleeSpellCasted(true))
        {
            outMessage = "interrupt: target is not casting an interruptible spell.";
            return false;
        }

        static char const* const kInterruptActions[] = {
            "counterspell", "silence", "spell lock", "kick", "pummel",
            "shield bash", "bash", "hammer of justice", "repentance",
            "earth shock", "death coil"
        };

        std::string chosenAction;
        for (char const* action : kInterruptActions)
        {
            if (ai->GetAiObjectContext()->GetAction(action) &&
                ai->HasSpell(action) &&
                ai->IsInterruptableSpellCasting(target, action, 1) &&
                ai->CanCastSpell(action, target, 0, nullptr, true, true, true))
            {
                chosenAction = action;
                break;
            }
        }

        if (chosenAction.empty())
        {
            outMessage = "interrupt: bot has no ready interrupt for target.";
            return false;
        }

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        ai->DropQueuedMovementOrders();
        ai->EndStayForOrder();
        bot->SetSelectionGuid(target->GetObjectGuid());
        if (auto* curTarget = ai->GetAiObjectContext()->GetValue<Unit*>("current target"))
            curTarget->Set(target);

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, chosenAction);
        ai->DoNextAction(false, true);
        outMessage = ok ? ("interrupt: used " + chosenAction + " on " + std::string(target->GetName()) + ".")
                        : ("interrupt: " + chosenAction + " failed to execute.");
        return ok;
#endif
    }

    bool ReportHazards(Player* bot, Player* owner, std::string& outMessage)
    {
#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot, owner);
        if (ai && bot->IsInWorld() && ai->GetAiObjectContext())
        {
            auto* value = ai->GetAiObjectContext()->GetValue<std::list<ai::HazardPosition>>("hazards");
            if (value)
            {
                ai::WorldPosition const origin(bot);
                std::vector<std::pair<float, float>> nearby;
                for (auto const& [position, radius] : value->Get())
                {
                    if (position.GetMapId() != origin.GetMapId())
                        continue;
                    float const distance = origin.distance(position);
                    if (distance <= 60.0f + radius)
                        nearby.emplace_back(distance, radius);
                }
                std::sort(nearby.begin(), nearby.end());
                outMessage = AzerothFriendCompat::FormatMessage("{} tracked hazard(s) nearby.", nearby.size());
                for (size_t i = 0; i < std::min<size_t>(nearby.size(), 5); ++i)
                {
                    auto const [distance, radius] = nearby[i];
                    outMessage += AzerothFriendCompat::FormatMessage(" {:.1f} y away (radius {:.1f} y{}).",
                        distance, radius, distance <= radius ? ", inside" : "");
                }
                HostileAreaSurvey live{bot, {}, false};
                Cell::VisitGridObjects(bot, live, 60.0f);
                if (!live.areas.empty())
                {
                    std::sort(live.areas.begin(), live.areas.end(), [](auto const& left, auto const& right)
                    {
                        return left.distance < right.distance;
                    });
                    outMessage += AzerothFriendCompat::FormatMessage(" {}{} hostile ground spell(s).", live.areas.size(), live.truncated ? "+" : "");
                    for (size_t i = 0; i < std::min<size_t>(live.areas.size(), 3); ++i)
                    {
                        auto const& area = live.areas[i];
                        outMessage += AzerothFriendCompat::FormatMessage(" Spell {}: {:.1f} y away (radius {:.1f} y).", area.spellId, area.distance, area.radius);
                    }
                }
                return true;
            }
        }
#else
        (void)bot;
        (void)owner;
#endif
        outMessage = "Companion hazard tracking is unavailable.";
        return false;
    }

    bool PreviewPull(Player* bot, Player* owner, std::string& outMessage)
    {
#if HAVE_TORTOISEBOTS
        if (!owner || !GetVerifiedAi(bot, owner) || !bot->IsInWorld() || !bot->IsAlive())
        {
            outMessage = "Pull preview requires a living owned companion in the world.";
            return false;
        }

        Unit* selected = owner->GetSelectedUnit();
        Creature* target = selected ? selected->ToCreature() : nullptr;
        if (!target || !target->IsAlive() || target->IsInCombat() || !bot->IsInMap(target) ||
            !bot->IsValidAttackTarget(target) || !target->IsHostileTo(bot) || bot->GetDistance(target) > 80.0f)
        {
            outMessage = "Select a living hostile creature within 80 yards of the companion and out of combat.";
            return false;
        }

        float const botToTarget = bot->GetDistance(target);
        ai::AggroPoint const engage = ai::EngagePoint(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(),
            ai::AggroPoint{target->GetPositionX(), target->GetPositionY(), target->GetPositionZ()}, botToTarget);
        bool usedFallbackPath = false;
        std::vector<ai::AggroPoint> const walkSamples = SamplePullWalkTo(bot, engage, usedFallbackPath);

        constexpr float scanRadius = 45.0f;
        constexpr float scanRadiusSq = scanRadius * scanRadius;
        float const gridScanRadius = std::min(botToTarget + scanRadius, 125.0f);
        constexpr size_t maxOtherCreatures = 63;
        std::list<Creature*> others;
        bool truncated = false;
        auto nearRouteOrTarget = [&](Creature* creature)
        {
            if (target->IsWithinDistInMap(creature, scanRadius))
                return true;
            float const cx = creature->GetPositionX();
            float const cy = creature->GetPositionY();
            float const cz = creature->GetPositionZ();
            for (ai::AggroPoint const& pt : walkSamples)
            {
                float const dx = cx - pt.x;
                float const dy = cy - pt.y;
                float const dz = cz - pt.z;
                if (dx * dx + dy * dy + dz * dz <= scanRadiusSq)
                    return true;
            }
            return false;
        };
        auto check = [&](Creature* creature)
        {
            if (truncated)
                return false;
            if (!creature || creature == target || !creature->IsAlive() || !creature->IsInWorld() ||
                !creature->GetOwnerGuid().IsEmpty() || creature->IsInCombat() || !creature->IsHostileTo(bot) ||
                !bot->IsValidAttackTarget(creature) || !bot->IsInMap(creature) || !nearRouteOrTarget(creature))
                return false;
            if (others.size() >= maxOtherCreatures)
            {
                truncated = true;
                return false;
            }
            return true;
        };
        MaNGOS::CreatureListSearcher<decltype(check)> searcher(others, check);
        Cell::VisitGridObjects(bot, searcher, gridScanRadius);

        ai::AggroEstimateParams params;
        params.engageX = engage.x;
        params.engageY = engage.y;
        params.engageZ = engage.z;
        params.lowestPartyLevel = bot->GetLevel();
        params.aggroRate = sWorld.getConfig(CONFIG_FLOAT_RATE_CREATURE_AGGRO);
        params.familyAssistYd = std::max(ai::kAggroFamilyAssistMinYd,
            sWorld.getConfig(CONFIG_FLOAT_CREATURE_FAMILY_ASSISTANCE_RADIUS));
        params.ringYd = ai::kAggroRingYd;
        params.ringHops = ai::kAggroRingHops;
        params.floorDz = ai::kAggroFloorDz;
        bool isRaid = false;
        if (Group* group = bot->GetGroup())
        {
            isRaid = group->isRaidGroup();
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->getSource(); member && member->IsAlive() && member->IsInMap(bot) && member->GetDistance(bot) <= 45.0f)
                    params.lowestPartyLevel = std::min<uint32>(params.lowestPartyLevel, member->GetLevel());
        }

        others.push_front(target);
        std::vector<Creature*> const creatures(others.begin(), others.end());
        std::vector<ai::AggroMob> mobs;
        mobs.reserve(creatures.size());
        for (Creature* creature : creatures)
        {
            ai::AggroMob mob;
            mob.guid = creature->GetObjectGuid().GetRawValue();
            mob.x = creature->GetPositionX();
            mob.y = creature->GetPositionY();
            mob.z = creature->GetPositionZ();
            mob.level = creature->GetLevel();
            mob.detectionYd = creature->GetDetectionRange();
            mob.faction = creature->GetFactionTemplateId();
            mob.noAggro = creature->HasExtraFlag(CREATURE_FLAG_EXTRA_NO_AGGRO);
            mob.noAssist = creature->HasExtraFlag(CREATURE_FLAG_EXTRA_NO_ASSIST);
            mob.patroller = creature->GetDefaultMovementType() == WAYPOINT_MOTION_TYPE;
            mob.normalRank = !creature->IsElite();
            if (CreatureGroup* pack = creature->GetCreatureGroup(); pack && pack->HasGroupFlag(OPTION_AGGRO_TOGETHER))
                mob.groupId = pack->GetOriginalLeaderGuid().GetCounter();
            mobs.push_back(mob);
        }

        for (size_t slave = 0; slave < creatures.size(); ++slave)
        {
            CreatureLinkingInfo const* link = sCreatureLinkingMgr.GetLinkedTriggerInformation(creatures[slave]);
            if (!link || !(link->linkingFlag & (FLAG_AGGRO_ON_AGGRO | FLAG_TO_AGGRO_ON_AGGRO)))
                continue;
            bool addedReverse = false;
            for (size_t master = 0; master < creatures.size(); ++master)
            {
                if (master == slave)
                    continue;
                Creature* candidate = creatures[master];
                bool const matches = link->masterDBGuid ? candidate->GetGUIDLow() == link->masterDBGuid
                                                       : candidate->GetEntry() == link->masterId;
                if (!matches || (link->searchRange && creatures[slave]->GetDistance(candidate) > link->searchRange))
                    continue;
                if (link->linkingFlag & FLAG_AGGRO_ON_AGGRO)
                    params.links.push_back({master, slave});
                if (!addedReverse && (link->linkingFlag & FLAG_TO_AGGRO_ON_AGGRO))
                {
                    params.links.push_back({slave, master});
                    addedReverse = true;
                }
            }
        }

        constexpr float kPartyStandSpreadYd = 3.0f;
        constexpr float kRaidStandSpreadYd = 10.0f;
        ai::AggroGeometry geometry;
        geometry.walk = walkSamples;
        geometry.walkSpreadYd = 3.0f;
        geometry.stand = engage;
        geometry.standSpreadYd = isRaid ? kRaidStandSpreadYd : kPartyStandSpreadYd;
        geometry.hasFight = true;
        geometry.fight = geometry.stand;

        params.mobSees = [&](std::size_t mob, ai::AggroPoint const& point)
        {
            return creatures[mob]->IsWithinLOS(point.x, point.y, point.z + 1.0f, true, 0.0f);
        };
        params.mobsSee = [&](std::size_t from, std::size_t to)
        {
            return creatures[from]->IsWithinLOSInMap(creatures[to]);
        };

        ai::AggroEstimate estimate = ai::EstimateAggroRing(mobs, 0, geometry, params);
        bool usedLocalFallback = false;
        if (estimate.bodies == 0)
        {
            usedLocalFallback = true;
            for (size_t i = 1; i < creatures.size(); ++i)
            {
                ai::AggroMob& mob = mobs[i];
                float const reach = ai::AggroRadius(mob, params.lowestPartyLevel, params.aggroRate) + params.spreadYd;
                if (creatures[i]->GetDistanceSqr(engage.x, engage.y, engage.z) <= reach * reach)
                    mob.partySees = creatures[i]->IsWithinLOS(engage.x, engage.y, engage.z + 1.0f, true, 0.0f);
                if (creatures[i]->GetDistance(target) <= params.familyAssistYd)
                    mob.seen = target->IsWithinLOSInMap(creatures[i]);
            }
            estimate = ai::EstimateAggro(mobs, 0, params);
        }

        uint32 packCount = 0;
        uint32 walkCount = 0;
        uint32 standCount = 0;
        uint32 ringCount = 0;
        for (ai::AggroMember const& member : estimate.members)
        {
            if (member.index == 0)
                continue;
            switch (member.why)
            {
                case ai::AggroWhy::Pack: ++packCount; break;
                case ai::AggroWhy::Walk:
                case ai::AggroWhy::TankWalk: ++walkCount; break;
                case ai::AggroWhy::Stand:
                case ai::AggroWhy::Fight: ++standCount; break;
                case ai::AggroWhy::Ring1:
                case ai::AggroWhy::Ring2:
                case ai::AggroWhy::Drag: ++ringCount; break;
                case ai::AggroWhy::Target: break;
            }
        }

        std::string breakdown;
        auto appendReason = [&](uint32 count, char const* label)
        {
            if (!count)
                return;
            breakdown += breakdown.empty() ? " (" : ", ";
            breakdown += AzerothFriendCompat::FormatMessage("{} {}", count, label);
        };
        appendReason(packCount, "pack");
        appendReason(walkCount, "walk");
        appendReason(standCount, "stand");
        appendReason(ringCount, "ring");
        if (!breakdown.empty())
            breakdown += ")";

        char const* modeNote = usedLocalFallback
            ? " Local estimate at engagement."
            : (usedFallbackPath ? " Route-aware estimate (straight-line fallback)." : " Route-aware estimate.");
        outMessage = AzerothFriendCompat::FormatMessage("{}: approximately {} hostile(s), including {} joiner(s){}.{}{}{}",
            target->GetName(), estimate.bodies, estimate.joiners, breakdown,
            truncated ? " Scan capped." : "",
            estimate.losBudgetSpent ? " LOS capped." : "",
            modeNote);
        return true;
#else
        (void)bot;
        (void)owner;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#endif
    }

    bool Pull(Player* bot, Player* master, uint32 targetGuid, uint32 joinDelaySeconds,
              std::string const& mode, bool pullback, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        (void)targetGuid;
        (void)joinDelaySeconds;
        (void)mode;
        (void)pullback;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai || !ai->GetAiObjectContext())
        {
            outMessage = "pull: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "pull: bot is dead.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "pull: bot is flying or teleporting.";
            return false;
        }
        if (joinDelaySeconds > 60)
        {
            outMessage = "pull: seconds must be in [0, 60].";
            return false;
        }

        std::string const normMode = NormalizeTokenLower(mode);
        if (!normMode.empty() && normMode != "ranged" && normMode != "body")
        {
            outMessage = "pull: mode must be 'ranged' or 'body'.";
            return false;
        }

        Player* owner = master ? master : ai->GetLiveMaster();
        Unit* target = nullptr;
        std::string targetErr;
        if (!ResolveLiveEnemyTarget(bot, owner, targetGuid, target, targetErr))
        {
            outMessage = "pull: " + targetErr;
            return false;
        }

        float const maxPullDistance = sPlayerbotAIConfig.reactDistance * 3.0f;
        if (target->GetDistance(bot) > maxPullDistance)
        {
            outMessage = "pull: target is beyond maximum pull distance.";
            return false;
        }

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        ai->DropQueuedMovementOrders();
        ai->EndStayForOrder();
        bool const hadPullBack = ai->HasStrategy("pull back", BotState::BOT_STATE_COMBAT) ||
                                 ai->HasStrategy("pull back", BotState::BOT_STATE_NON_COMBAT);
        ai::PullStrategy* strategy = ai::PullStrategy::Get(ai);
        ai::PullStrategy::CommandState commandBefore{};
        bool hasCommandBefore = false;
        if (strategy)
        {
            commandBefore = strategy->SaveCommand();
            hasCommandBefore = true;
        }
        ai->ChangeStrategy(pullback ? "+pull back" : "-pull back", BotState::BOT_STATE_ALL);

        if (strategy)
        {
            strategy->BeginCommand(pullback, hadPullBack, joinDelaySeconds,
                                   normMode == "ranged", normMode == "body");
        }

        Unit* prevPullTarget = nullptr;
        if (auto* pullTarget = ai->GetAiObjectContext()->GetValue<Unit*>("pull target"))
        {
            prevPullTarget = pullTarget->Get();
            pullTarget->Set(target);
        }
        if (auto* curTarget = ai->GetAiObjectContext()->GetValue<Unit*>("current target"))
            curTarget->Set(target);

        ai::Event pullEvent("action pull", target->GetObjectGuid(), owner);
        bool const ok = ai->DoSpecificAction("pull my target", pullEvent, true);
        if (!ok)
        {
            if (strategy)
            {
                if (hasCommandBefore)
                    strategy->RestoreCommand(commandBefore);
                else
                    strategy->OnPullEnded();
            }
            if (!hadPullBack)
                ai->ChangeStrategy("-pull back", BotState::BOT_STATE_ALL);
            if (auto* pullTarget = ai->GetAiObjectContext()->GetValue<Unit*>("pull target"))
                pullTarget->Set(prevPullTarget);
        }
        outMessage = ok ? (std::string(pullback ? "pull_back: pulling " : "pull: pulling ") + target->GetName() + ".")
                        : (std::string(pullback ? "pull_back" : "pull") + ": failed to start pull.");
        return ok;
#endif
    }

    bool EndPull(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "end_pull: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "end_pull: bot is dead.";
            return false;
        }

        bool endedEngage = false;
        if (ai->HasEngagePullWindow())
        {
            ai->EndPullWindow("order");
            endedEngage = true;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "end pull") || endedEngage;
        outMessage = ok ? "end_pull: active pull ended." : "end_pull: no active pull to end.";
        return ok;
#endif
    }

    bool Engage(Player* bot, Player* master, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai || !ai->GetAiObjectContext())
        {
            outMessage = "engage: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "engage: bot is dead.";
            return false;
        }
        if (!ai->HasPullWindow())
        {
            outMessage = "engage: dispatched=false, observed=not_held (no active pull hold on this bot).";
            return false;
        }

        bool const wasEngageWindow = ai->HasEngagePullWindow();
        ai->EndPullWindow("order");
        bool const stillHeld = ai->HasPullWindow();
        if (stillHeld)
        {
            outMessage = "engage: dispatched=true, observed=still_held (pull hold did not clear).";
            return false;
        }

        outMessage = std::string("engage: dispatched=true, observed=released (window=") +
                     (wasEngageWindow ? "engage" : "pull") +
                     ", unrelated_combat_state=preserved).";
        return true;
#endif
    }

    bool ResetSpread(Player* bot, Player* master, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai || !ai->GetAiObjectContext())
        {
            outMessage = "spread_reset: bot is not in world or has no verified AI.";
            return false;
        }

        if (ai->HasStrategy("spread", BotState::BOT_STATE_COMBAT))
            ai->ChangeStrategy("-spread", BotState::BOT_STATE_COMBAT);

        bool resetSpreadDist = false;
        if (auto* spreadVal = ai->GetAiObjectContext()->GetValue<float>("spread distance"))
        {
            spreadVal->Reset();
            resetSpreadDist = true;
        }

        bool stoppedSpreadMove = false;
        {
            std::lock_guard<std::mutex> lock(s_spreadMutex);
            if (s_spreadActiveBots.erase(bot->GetObjectGuid().GetCounter()) > 0)
            {
                bot->StopMoving();
                if (bot->GetMotionMaster())
                    bot->GetMotionMaster()->Clear();
                stoppedSpreadMove = true;
            }
        }

        if (ai->HasStrategy("spread", BotState::BOT_STATE_COMBAT))
        {
            outMessage = "spread_reset: dispatched=true, observed=failed (spread strategy still active).";
            return false;
        }

        outMessage = std::string("spread_reset: dispatched=true, observed=reset (spread_strategy=off, spread_distance=") +
                     (resetSpreadDist ? "default" : "unavailable") +
                     ", spread_move_stopped=" + (stoppedSpreadMove ? "true" : "false") +
                     ", unrelated_movement=preserved).";
        return true;
#endif
    }

    bool ControlledSpread(Player* bot, Player* master, float distanceYards, bool hasDistance,
                          std::string const& mode, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        (void)distanceYards;
        (void)hasDistance;
        (void)mode;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        std::string const normMode = NormalizeTokenLower(mode);
        if (normMode == "off" || normMode == "stop" || normMode == "reset")
            return ResetSpread(bot, master, outMessage);
        if (!normMode.empty() && normMode != "step" && normMode != "on")
        {
            outMessage = "spread: mode must be step, on, off, stop, or reset.";
            return false;
        }

        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai || !ai->GetAiObjectContext() || !bot->GetMap())
        {
            outMessage = "spread: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "spread: bot is dead.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "spread: bot is flying or teleporting.";
            return false;
        }

        constexpr float kMinSpreadYards = 2.0f;
        constexpr float kMaxSpreadYards = 25.0f;
        if (hasDistance)
        {
            if (!std::isfinite(distanceYards) || distanceYards < kMinSpreadYards || distanceYards > kMaxSpreadYards)
            {
                outMessage = "spread: distance must be between 2 and 25 yards.";
                return false;
            }
        }
        else
        {
            distanceYards = ai->IsRanged(bot) ? 8.0f : 4.0f;
        }

        if (PlayerbotAI::IsTank(bot))
        {
            outMessage = "spread: tank role cannot spread (would drag target/cleave).";
            return false;
        }
        if (ai->HasPullWindow())
        {
            outMessage = "spread: bot has an active pull hold; release with engage before spreading.";
            return false;
        }
        if (ai->HasStrategy("stay", BotState::BOT_STATE_COMBAT) ||
            ai->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT) ||
            ai->HasStrategy("passive", BotState::BOT_STATE_NON_COMBAT))
        {
            outMessage = "spread: bot has an active stay or flee hold; clear it before spreading.";
            return false;
        }

        if (auto* spreadVal = ai->GetAiObjectContext()->GetValue<float>("spread distance"))
            spreadVal->Set(distanceYards);

        if (normMode == "on")
            ai->ChangeStrategy("+spread", BotState::BOT_STATE_COMBAT);

        float nearestDist = (std::numeric_limits<float>::max)();
        float nearestX = 0.0f;
        float nearestY = 0.0f;
        bool hasNearest = false;
        uint32 const mapId = bot->GetMapId();
        uint32 const instanceId = bot->GetMap()->GetInstanceId();

        auto considerAlly = [&](Player* ally)
        {
            if (!ally || ally == bot || !ally->IsInWorld() || !ally->IsAlive() || !ally->GetMap())
                return;
            if (ally->GetMapId() != mapId || ally->GetMap()->GetInstanceId() != instanceId)
                return;
            float const d = bot->GetDistance(ally);
            if (std::isfinite(d) && d < nearestDist)
            {
                nearestDist = d;
                nearestX = ally->GetPositionX();
                nearestY = ally->GetPositionY();
                hasNearest = true;
            }
        };

        if (Group* group = bot->GetGroup())
        {
            for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
                considerAlly(itr->getSource());
        }
        considerAlly(master ? master : ai->GetLiveMaster());

        bool const strategyOn = ai->HasStrategy("spread", BotState::BOT_STATE_COMBAT);
        if (!hasNearest || nearestDist >= distanceYards)
        {
            std::ostringstream oss;
            oss << "spread: dispatched=" << (normMode == "on" ? "true" : "false")
                << ", observed=already_spaced (range=" << distanceYards
                << "yd, spread_strategy=" << (strategyOn ? "on" : "off") << ").";
            outMessage = oss.str();
            return true;
        }

        float const botX = bot->GetPositionX();
        float const botY = bot->GetPositionY();
        float const botZ = bot->GetPositionZ();
        float const awayAngle = (nearestDist > 0.05f)
            ? std::atan2(botY - nearestY, botX - nearestX)
            : bot->GetOrientation();
        float const stepDist = std::min(distanceYards + 1.0f, 15.0f);
        static float const kAngleOffsets[] = { 0.0f, 0.6f, -0.6f, 1.2f, -1.2f, 2.0f, -2.0f, 3.14159265f };

        for (float offset : kAngleOffsets)
        {
            float const angle = awayAngle + offset;
            float const cx = botX + std::cos(angle) * stepDist;
            float const cy = botY + std::sin(angle) * stepDist;
            float const cz = bot->GetMap()->GetHeight(cx, cy, botZ + 2.0f, true);
            if (!std::isfinite(cz) || cz <= INVALID_HEIGHT + 1.0f || std::fabs(cz - botZ) > 8.0f)
                continue;
            if (!bot->IsWithinLOS(cx, cy, cz))
                continue;

            PathFinder path(bot);
            AzerothFriendRoute::Filter(bot, path);
            if (!path.calculate(cx, cy, cz, false))
                continue;

            PathType const ptype = path.getPathType();
            if (ptype & (PATHFIND_NOPATH | PATHFIND_SHORTCUT | PATHFIND_NOT_USING_PATH))
                continue;

            Movement::PointsArray const& pts = path.getPath();
            if (pts.size() < 2)
                continue;

            G3D::Vector3 const& end = pts.back();
            if (!std::isfinite(end.x) || !std::isfinite(end.y) || !std::isfinite(end.z))
                continue;

            float const moveDist = bot->GetDistance(end.x, end.y, end.z);
            if (!std::isfinite(moveDist) || moveDist < 1.5f || moveDist > kMaxSpreadYards)
                continue;

            float const allyDistAfter = std::hypot(end.x - nearestX, end.y - nearestY);
            if (allyDistAfter <= nearestDist + 0.5f)
                continue;

            if (AzerothFriendPlayerbotActions::MoveToCoords(bot, end.x, end.y, end.z, 1.0f))
            {
                {
                    std::lock_guard<std::mutex> lock(s_spreadMutex);
                    s_spreadActiveBots.insert(bot->GetObjectGuid().GetCounter());
                }
                std::ostringstream oss;
                oss << "spread: dispatched=true, observed=step_initiated (move_dist=" << moveDist
                    << "yd, ally_dist=" << nearestDist << "->" << allyDistAfter
                    << "yd, spread_strategy=" << (strategyOn ? "on" : "off") << ").";
                outMessage = oss.str();
                return true;
            }
        }

        outMessage = "spread: dispatched=false, observed=no_reachable_position (terrain, LOS, or PathFinder blocked all headings).";
        return false;
#endif
    }

    bool Spread(Player* bot, Player* master, float distanceYards, bool hasDistance,
                std::string const& mode, std::string& outMessage)
    {
        return ControlledSpread(bot, master, distanceYards, hasDistance, mode, outMessage);
    }

    bool Disperse(Player* bot, Player* master, float distanceYards, bool hasDistance, std::string& outMessage)
    {
        return ControlledSpread(bot, master, distanceYards, hasDistance, "on", outMessage);
    }

    bool DisperseDisable(Player* bot, Player* master, std::string& outMessage)
    {
        return ResetSpread(bot, master, outMessage);
    }

    bool FollowTarget(Player* bot, Player* master, std::string const& targetName, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        (void)targetName;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !ai)
        {
            outMessage = "follow_target: bot is unavailable or dead.";
            return false;
        }

        std::string trimmed = targetName;
        size_t const start = trimmed.find_first_not_of(" \t\r\n");
        if (start == std::string::npos)
            trimmed.clear();
        else
            trimmed = trimmed.substr(start, trimmed.find_last_not_of(" \t\r\n") - start + 1);

        std::string const lowerTarget = NormalizeTokenLower(trimmed);
        if (lowerTarget == "none" || lowerTarget == "unset" || lowerTarget == "clear")
        {
            if (ai->GetAiObjectContext())
            {
                if (auto* val = ai->GetAiObjectContext()->GetValue<ai::GuidPosition>("manual follow target"))
                    val->Set(ai::GuidPosition());
            }
            outMessage = "follow_target: cleared manual follow target.";
            return true;
        }

        if (trimmed.empty() || lowerTarget == "master" || lowerTarget == "me")
        {
            bool const ok = Follow(bot, master);
            outMessage = ok ? "follow_target: following master." : "follow_target: failed to follow master.";
            return ok;
        }

        Player* target = sObjectAccessor.FindPlayerByName(trimmed.c_str());
        if (!target || !target->IsInWorld() || !target->IsAlive() ||
            (target != ai->GetLiveMaster() && !bot->IsInSameGroupWith(target)))
        {
            outMessage = "follow_target: target player '" + trimmed + "' not found in group/world.";
            return false;
        }

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "follow");

        if (ai->GetAiObjectContext())
        {
            if (auto* val = ai->GetAiObjectContext()->GetValue<ai::GuidPosition>("manual follow target"))
                val->Set(ai::GuidPosition(target));
        }
        ai->SetMovementStrategy("follow");

        bool moved = true;
        if (target->GetMap() != bot->GetMap() || bot->GetDistance(target) > 60.0f)
        {
            std::string travelMsg;
            moved = TravelTo(bot, target->GetMapId(), target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(), 3.0f, travelMsg);
        }
        else
        {
            // Use AzerothFriendMovement directly so autonomyFreeRoam doesn't strip -follow.
            moved = AzerothFriendMovement::MoveTo(ai, target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(), false);
        }

        outMessage = moved ? ("follow_target: following " + std::string(target->GetName()) + ".")
                           : ("follow_target: failed to follow " + std::string(target->GetName()) + ".");
        return moved;
#endif
    }

    bool RoamNearby(Player* bot, float radiusYards, bool hasRadius, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)radiusYards;
        (void)hasRadius;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !bot->GetMap() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported() || !ai)
        {
            outMessage = "roam_nearby: bot is unavailable or dead.";
            return false;
        }

        float radius = hasRadius ? radiusYards : 12.0f;
        if (!std::isfinite(radius) || radius < 3.0f || radius > 40.0f)
        {
            outMessage = "roam_nearby: radius must be between 3 and 40 yards.";
            return false;
        }

        float const bx = bot->GetPositionX();
        float const by = bot->GetPositionY();
        for (int attempt = 0; attempt < 8; ++attempt)
        {
            float const angle = static_cast<float>(attempt) * 0.785398163397f +
                                static_cast<float>((bot->GetObjectGuid().GetCounter() + sWorld.GetGameTime()) % 8) * 0.392699081698f;
            float const aimX = bx + std::cos(angle) * radius;
            float const aimY = by + std::sin(angle) * radius;
            AutopilotRoutePoint pt;
            if (AzerothFriendRoute::WalkableNear(bot, aimX, aimY, pt) &&
                AzerothFriendMovement::MoveTo(ai, pt.x, pt.y, pt.z, true))
            {
                DisableFollowForFreeRoam(ai);
                outMessage = "roam_nearby: moving to nearby point.";
                return true;
            }

        }

        if (AzerothFriendPlayerbotActions::DoAction(bot, "move random"))
        {
            DisableFollowForFreeRoam(ai);
            outMessage = "roam_nearby: roaming via move random.";
            return true;
        }

        outMessage = "roam_nearby: no reachable nearby point found.";
        return false;
#endif
    }

    bool CrowdControlMark(Player* bot, Player* master, std::string const& mark, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        (void)mark;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai || !ai->GetAiObjectContext() || !bot->GetMap())
        {
            outMessage = "cc_mark: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "cc_mark: bot is dead.";
            return false;
        }

        std::string normMark = NormalizeTokenLower(mark);
        if (normMark.empty())
            normMark = "moon";

        int const markIndex = ai::RtiTargetValue::GetRtiIndex(normMark);
        if (markIndex < 0)
        {
            outMessage = "cc_mark: invalid raid target mark (use star, circle, diamond, triangle, moon, square, cross, skull).";
            return false;
        }

        Player* owner = master ? master : ai->GetLiveMaster();
        Group* group = bot->GetGroup();
        if (!group || !owner || owner->GetGroup() != group)
        {
            outMessage = "cc_mark: bot and verified owner must be in the same group.";
            return false;
        }
        if (!group->IsLeader(owner->GetObjectGuid()) && !group->IsAssistant(owner->GetObjectGuid()))
        {
            outMessage = "cc_mark: requires group leader or assistant authority.";
            return false;
        }

        if (auto* focusVal = ai->GetAiObjectContext()->GetValue<std::string>("rti"))
        {
            if (NormalizeTokenLower(focusVal->Get()) == normMark)
            {
                outMessage = "cc_mark: focus-mark conflict (bot is currently focusing " + normMark + ").";
                return false;
            }
        }

        ObjectGuid const markGuid = group->GetTargetIcon(static_cast<uint8>(markIndex));
        if (markGuid.IsEmpty())
        {
            outMessage = "cc_mark: no target is marked with " + normMark + ".";
            return false;
        }

        Unit* target = bot->GetMap()->GetUnit(markGuid);
        if (!target || !target->IsInWorld() || !target->IsAlive())
        {
            outMessage = "cc_mark: marked target (" + normMark + ") is stale or dead.";
            return false;
        }
        if (target->GetMap() != bot->GetMap() ||
            target->GetMap()->GetInstanceId() != bot->GetMap()->GetInstanceId())
        {
            outMessage = "cc_mark: marked target is not in the bot's map instance.";
            return false;
        }
        if (!bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
        {
            outMessage = "cc_mark: marked target is not a valid hostile target.";
            return false;
        }

        auto ccPreference = [](std::string const& spell) -> uint32
        {
            static char const* const kOrder[] = {
                "polymorph", "shackle undead", "banish", "hibernate",
                "freezing trap", "sap", "seduction", "repentance",
                "scare beast", "fear"
            };
            for (uint32 i = 0; i < sizeof(kOrder) / sizeof(kOrder[0]); ++i)
            {
                if (spell == kOrder[i])
                    return i;
            }
            return sizeof(kOrder) / sizeof(kOrder[0]);
        };

        ai::AiObjectContext* context = ai->GetAiObjectContext();
        std::set<std::string> actionNames;
        context->GetSupportedActions(actionNames);

        std::string chosenAction;
        std::string chosenSpell;
        uint32 chosenPref = 0;
        bool anyCcKnown = false;
        bool anyOutdoorsOnly = false;
        bool anyWrongCreatureType = false;
        bool anyOutOfRange = false;
        bool anySapInCombat = false;

        for (std::string const& actionName : actionNames)
        {
            ai::Action* action = context->GetAction(actionName);
            if (!action || !action->IsCrowdControlAction())
                continue;

            std::string const spell = action->GetCrowdControlSpellName();
            if (spell.empty() || !ai->HasSpell(spell))
                continue;

            anyCcKnown = true;
            uint32 const pref = ccPreference(spell);
            if (!chosenAction.empty() && pref >= chosenPref)
                continue;

            if (auto* spellIdVal = context->GetValue<uint32>("spell id", spell))
            {
                if (SpellEntry const* info = sServerFacade.LookupSpellInfo(spellIdVal->Get()))
                {
                    if ((info->Attributes & SPELL_ATTR_OUTDOORS_ONLY) &&
                        !bot->GetMap()->GetTerrain()->IsOutdoors(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()))
                    {
                        anyOutdoorsOnly = true;
                        continue;
                    }
                    if (info->TargetCreatureType && !(info->TargetCreatureType & target->GetCreatureTypeMask()))
                    {
                        anyWrongCreatureType = true;
                        continue;
                    }
                }
            }

            if (spell == "sap" && target->IsInCombat())
            {
                anySapInCombat = true;
                continue;
            }

            SpellCastResult castResult = SPELL_FAILED_DONT_REPORT;
            if (!ai->CanCastSpell(spell, target, 0, nullptr, false, false, false, &castResult))
            {
                if (castResult == SPELL_FAILED_OUT_OF_RANGE || castResult == SPELL_FAILED_LINE_OF_SIGHT)
                    anyOutOfRange = true;
                else if (castResult == SPELL_FAILED_ONLY_OUTDOORS)
                    anyOutdoorsOnly = true;
                else if (castResult == SPELL_FAILED_BAD_TARGETS ||
                         castResult == SPELL_FAILED_TARGET_IS_PLAYER ||
                         castResult == SPELL_FAILED_IMMUNE)
                    anyWrongCreatureType = true;
                continue;
            }

            chosenAction = actionName;
            chosenSpell = spell;
            chosenPref = pref;
        }

        if (chosenAction.empty())
        {
            if (!anyCcKnown)
                outMessage = "cc_mark: bot has no supported crowd control ability.";
            else if (anyOutdoorsOnly)
                outMessage = "cc_mark: crowd control ability requires outdoors.";
            else if (anyWrongCreatureType)
                outMessage = "cc_mark: marked target creature type or immunity is unsuitable for bot's CC.";
            else if (anySapInCombat)
                outMessage = "cc_mark: sap requires an out-of-combat target.";
            else if (anyOutOfRange)
                outMessage = "cc_mark: marked target is out of spell range or line of sight.";
            else
                outMessage = "cc_mark: bot's CC ability is not currently ready or castable.";
            return false;
        }

        auto* ccMarkVal = context->GetValue<std::string>("rti cc");
        std::string const previousCcMark = ccMarkVal ? ccMarkVal->Get() : "moon";
        if (ccMarkVal)
            ccMarkVal->Set(normMark);
        if (auto* rtiCcTarget = context->GetValue<Unit*>("rti cc target"))
            rtiCcTarget->Reset();
        if (auto* ccTargetVal = context->GetValue<Unit*>("cc target", chosenSpell))
            ccTargetVal->Reset();

        ai::Action* selectedAction = context->GetAction(chosenAction);
        if (!selectedAction || selectedAction->GetTarget() != target)
        {
            if (ccMarkVal)
                ccMarkVal->Set(previousCcMark);
            if (auto* rtiCcTarget = context->GetValue<Unit*>("rti cc target"))
                rtiCcTarget->Reset();
            if (auto* ccTargetVal = context->GetValue<Unit*>("cc target", chosenSpell))
                ccTargetVal->Reset();
            outMessage = "cc_mark: native action did not resolve the marked target.";
            return false;
        }

        bot->SetSelectionGuid(target->GetObjectGuid());
        if (auto* curTarget = context->GetValue<Unit*>("current target"))
            curTarget->Set(target);
        bot->SetFacingToObject(target);

        ai::Event ccEvent("cc", "cc " + normMark, owner);
        bool const dispatched = ai->DoSpecificAction(chosenAction, ccEvent, true);
        if (!dispatched)
        {
            if (ccMarkVal)
                ccMarkVal->Set(previousCcMark);
            outMessage = "cc_mark: dispatched=false, observed=rejected (action '" + chosenAction + "' failed to start).";
            return false;
        }

        bool const casting = bot->IsNonMeleeSpellCasted(false, true, true);
        outMessage = "cc_mark: dispatched=true, action=" + chosenAction +
                     ", spell=" + chosenSpell +
                     ", mark=" + normMark +
                     ", target=" + std::string(target->GetName()) +
                     ", observed_casting=" + (casting ? "true" : "false") + ".";
        return true;
#endif
    }

    bool FocusSkull(Player* bot, Player* master, uint32 targetGuid, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)master;
        (void)targetGuid;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot, master);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "focus_skull: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "focus_skull: bot is dead.";
            return false;
        }

        Player* owner = master ? master : ai->GetLiveMaster();
        int const skullIndex = ai::RtiTargetValue::GetRtiIndex("skull");
        Group* group = bot->GetGroup();
        Unit* target = nullptr;
        std::string targetErr;

        if (targetGuid != 0 || (owner && !owner->GetSelectionGuid().IsEmpty()))
        {
            if (!ResolveLiveEnemyTarget(bot, owner, targetGuid, target, targetErr))
            {
                outMessage = "focus_skull: " + targetErr;
                return false;
            }
            if (!group || skullIndex < 0 || !owner || owner->GetGroup() != group ||
                (!group->IsLeader(owner->GetObjectGuid()) && !group->IsAssistant(owner->GetObjectGuid())))
            {
                outMessage = "focus_skull: changing Skull requires the bot's group leader or assistant.";
                return false;
            }
            group->SetTargetIcon(static_cast<uint8>(skullIndex), target->GetObjectGuid());
        }
        else if (!group || skullIndex < 0 || group->GetTargetIcon(static_cast<uint8>(skullIndex)).IsEmpty())
        {
            outMessage = "focus_skull: select a live enemy target or mark Skull first.";
            return false;
        }
        else
        {
            target = bot->GetMap() ? bot->GetMap()->GetUnit(group->GetTargetIcon(static_cast<uint8>(skullIndex))) : nullptr;
            if (!target || !target->IsAlive() || target->GetMap() != bot->GetMap() ||
                !bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
            {
                outMessage = "focus_skull: marked target is not a live enemy in this map instance.";
                return false;
            }
        }

        CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "come");
        ai->DropQueuedMovementOrders();
        ai->EndStayForOrder();
        bool const setRti = AzerothFriendPlayerbotActions::DoAction(bot, "rti", "skull");
        bool const attackRti = setRti && AzerothFriendPlayerbotActions::DoAction(bot, "attack rti target");
        ai->DoNextAction(false, true);
        outMessage = attackRti ? "focus_skull: focusing Skull target."
                               : "focus_skull: failed to focus Skull target.";
        return attackRti;
#endif
    }

    bool ToggleCombatBehavior(Player* bot, std::string const& key, std::string const& mode, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)key;
        (void)mode;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = key + ": bot is not in world or has no verified AI.";
            return false;
        }

        std::string const normMode = NormalizeTokenLower(mode);
        if (!normMode.empty() && normMode != "on" && normMode != "off" && normMode != "toggle")
        {
            outMessage = key + ": mode must be on, off, or toggle.";
            return false;
        }

        struct ToggleBehaviorSpec
        {
            char const* strategy;
            bool inverted;
            BotState primaryState;
            bool syncNonCombat;
        };

        ToggleBehaviorSpec specInfo{ nullptr, false, BotState::BOT_STATE_COMBAT, false };
        if (key == "aoe")
            specInfo = { "no aoe", true, BotState::BOT_STATE_COMBAT, false };
        else if (key == "aoe_fear")
            specInfo = { "aoe fear", false, BotState::BOT_STATE_COMBAT, false };
        else if (key == "auto_cc")
            specInfo = { "auto cc", false, BotState::BOT_STATE_COMBAT, false };
        else if (key == "focus_fire")
            specInfo = { "focus", false, BotState::BOT_STATE_COMBAT, false };
        else if (key == "focus_heal")
            specInfo = { "focus heal targets", false, BotState::BOT_STATE_COMBAT, false };
        else if (key == "kite")
            specInfo = { "kite", false, BotState::BOT_STATE_COMBAT, false };
        else if (key == "mark_rti")
            specInfo = { "mark rti", false, BotState::BOT_STATE_COMBAT, false };
        else if (key == "potions")
            specInfo = { "potions", false, BotState::BOT_STATE_REACTION, false };
        else if (key == "mimic_consumables")
            specInfo = { "mimic consumables", false, BotState::BOT_STATE_COMBAT, true };
        else if (key == "cure" || key == "dispel")
            specInfo = { "cure", false, BotState::BOT_STATE_COMBAT, true };
        else
        {
            outMessage = "Unsupported combat behavior key.";
            return false;
        }

        bool const currentlyOn = ai->HasStrategy(specInfo.strategy, specInfo.primaryState) != specInfo.inverted;
        bool targetOn = !currentlyOn;
        if (normMode == "on")
            targetOn = true;
        else if (normMode == "off")
            targetOn = false;

        std::string const stratCmd = std::string((targetOn != specInfo.inverted) ? "+" : "-") + specInfo.strategy;
        ai->ChangeStrategy(stratCmd, specInfo.primaryState);
        if (specInfo.syncNonCombat)
            ai->ChangeStrategy(stratCmd, BotState::BOT_STATE_NON_COMBAT);
        bool const nowOn = ai->HasStrategy(specInfo.strategy, specInfo.primaryState) != specInfo.inverted;
        outMessage = key + ": " + (nowOn ? "enabled." : "disabled.");
        return nowOn == targetOn;
#endif
    }

    bool EatFood(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "food: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "food: bot is dead.";
            return false;
        }
        if (bot->IsInCombat())
        {
            outMessage = "food: bot is in combat.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "food: bot is flying or teleporting.";
            return false;
        }
        if (bot->GetHealth() >= bot->GetMaxHealth())
        {
            outMessage = "food: health is already full.";
            return true;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "food");
        outMessage = ok ? "food: eating to restore health." : "food: no usable food or cannot eat now.";
        return ok;
#endif
    }

    bool DrinkWater(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "drink: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "drink: bot is dead.";
            return false;
        }
        if (bot->IsInCombat())
        {
            outMessage = "drink: bot is in combat.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "drink: bot is flying or teleporting.";
            return false;
        }
        if (bot->GetPowerType() != POWER_MANA)
        {
            outMessage = "drink: bot does not use mana.";
            return false;
        }
        if (bot->GetPower(POWER_MANA) >= bot->GetMaxPower(POWER_MANA))
        {
            outMessage = "drink: mana is already full.";
            return true;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "drink");
        outMessage = ok ? "drink: drinking to restore mana." : "drink: no usable drink or cannot drink now.";
        return ok;
#endif
    }

    bool RestRecovery(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai || !ai->GetAiObjectContext())
        {
            outMessage = "eat_drink: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "eat_drink: bot is dead.";
            return false;
        }
        if (bot->IsInCombat())
        {
            outMessage = "eat_drink: bot is in combat.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "eat_drink: bot is flying or teleporting.";
            return false;
        }

        bool const needMana = bot->GetPowerType() == POWER_MANA &&
                              bot->GetPower(POWER_MANA) < bot->GetMaxPower(POWER_MANA);
        bool const needHealth = bot->GetHealth() < bot->GetMaxHealth();
        if (!needMana && !needHealth)
        {
            outMessage = "eat_drink: already at full health and mana.";
            return true;
        }

        ai::Value<bool>* restToFull = ai->GetAiObjectContext()->GetValue<bool>("rest to full");
        if (restToFull)
            restToFull->Set(true);

        bool drank = needMana && AzerothFriendPlayerbotActions::DoAction(bot, "drink");
        bool ate = needHealth && AzerothFriendPlayerbotActions::DoAction(bot, "food");
        if (drank || ate)
        {
            ai->SetActionDuration(30000);
            outMessage = (drank && ate) ? "eat_drink: eating and drinking to full."
                       : drank          ? "eat_drink: drinking to full."
                                        : "eat_drink: eating to full.";
            return true;
        }

        if (restToFull)
            restToFull->Set(false);
        outMessage = "eat_drink: no usable food/drink or party is still fighting.";
        return false;
#endif
    }

    bool Rebuff(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "rebuff: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->IsAlive())
        {
            outMessage = "rebuff: bot is dead.";
            return false;
        }
        if (bot->IsInCombat())
        {
            outMessage = "rebuff: bot is in combat.";
            return false;
        }
        if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outMessage = "rebuff: bot is flying or teleporting.";
            return false;
        }

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "force rebuff");
        ai->DoNextAction(false, true);
        outMessage = ok ? "rebuff: refreshing buffs." : "rebuff: no missing buffs or unable to rebuff.";
        return ok;
#endif
    }

    bool ReadyCheck(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "ready: bot is not in world or has no verified AI.";
            return false;
        }
        if (!bot->GetGroup())
        {
            outMessage = "ready: bot is not in a group.";
            return false;
        }

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "ready check");
        outMessage = ok ? "ready: ready check answered." : "ready: ready check action failed.";
        return ok;
#endif
    }

    bool ReleaseSpirit(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "release: bot is not in world or has no verified AI.";
            return false;
        }
        if (bot->IsAlive())
        {
            outMessage = "release: bot is alive.";
            return false;
        }

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "release", "release");
        outMessage = ok ? "release: released spirit." : "release: unable to release spirit.";
        return ok;
#endif
    }

    bool CorpseRun(Player* bot, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !ai)
        {
            outMessage = "revive: bot is not in world or has no verified AI.";
            return false;
        }
        if (bot->IsAlive())
        {
            outMessage = "revive: bot is alive.";
            return false;
        }

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "corpse run", "corpse run") ||
                        AzerothFriendPlayerbotActions::DoAction(bot, "revive from corpse");
        outMessage = ok ? "revive: running to corpse / reviving." : "revive: unable to corpse run or revive.";
        return ok;
#endif
    }

    bool ArbitrateBotNeeds(Player* bot, std::string& outMessage)
    {
        BotNeedAssessment const need = AssessBotNeeds(bot);
        if (need.kind == BotNeedKind::None || !need.urgent)
        {
            return false;
        }

        if (!bot || !bot->IsAlive())
        {
            CorpseRun(bot, outMessage);
            if (outMessage.empty())
                outMessage = "needs_override: " + need.reason;
            return true;
        }

        if (need.kind == BotNeedKind::Survival && bot->IsInCombat())
        {
            outMessage = "needs_override: " + need.reason + " (score " + std::to_string(need.score) + ")";
            return true;
        }

        if (!bot->IsInCombat() && (need.kind == BotNeedKind::Health || need.kind == BotNeedKind::Mana))
        {
            RestRecovery(bot, outMessage);
            if (outMessage.empty())
                outMessage = "needs_override: " + need.reason;
            return true;
        }

        outMessage = "needs_override: " + need.reason;
        return true;
    }

    void UpdatePendingNpcInteractions(uint32 /*diffMs*/)
    {
#if HAVE_TORTOISEBOTS
        UpdateActiveTravels();
        UpdateAttackPacks();

        std::vector<PendingNpcInteraction> snapshot;
        {
            std::lock_guard<std::mutex> lock(s_pendingNpcMutex);
            if (s_pendingNpcInteractions.empty())
                return;
            snapshot.reserve(s_pendingNpcInteractions.size());
            for (auto const& kv : s_pendingNpcInteractions)
                snapshot.push_back(kv.second);
        }

        uint64 const now = NowSteadyMsNpc();
        for (PendingNpcInteraction& entry : snapshot)
        {
            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, entry.botGuid));
            Player* master = FindPlayerByCounter(entry.masterGuid);
            PlayerbotAI* ai = master ? GetVerifiedAi(bot, master) : nullptr;
            if (!bot || !bot->IsInWorld() || !bot->GetMap() || !ai || IsBotClaimed(bot))
            {
                if (bot)
                    AzerothFriendAiControl::ClearNpcHold(bot, "npc_approach_cancelled");
                else
                    AzerothFriendAiControl::ClearNpcHoldGuid(entry.botGuid);
                CancelPendingNpcInteraction(entry.botGuid);
                continue;
            }
            if (!bot->IsAlive() || bot->IsInCombat() || bot->IsTaxiFlying() || bot->IsBeingTeleported() ||
                bot->GetMapId() != entry.mapId || bot->GetInstanceId() != entry.instanceId)
            {
                AzerothFriendAiControl::ClearNpcHold(bot, "npc_approach_interrupted");
                AzerothFriendShared::SendOrderFeedback(bot, master, "interrupted", "npc_interaction",
                    "Approach interrupted by combat, death or travel.");
                CancelPendingNpcInteraction(entry.botGuid);
                continue;
            }

            if (now >= entry.expiresAtMs)
            {
                bot->StopMoving();
                AzerothFriendAiControl::ClearNpcHold(bot, "npc_approach_timeout");
                AzerothFriendShared::RecordDiagnostic("warn", "npc_approach", entry.botGuid,
                    "Approach timeout waiting to reach interaction range.");
                AzerothFriendShared::SendOrderFeedback(bot, master, "failed", "npc_interaction",
                    "Timed out before reaching interaction range.");
                CancelPendingNpcInteraction(entry.botGuid);
                continue;
            }

            WorldObject* target = entry.targetGuid.IsGameObject()
                ? static_cast<WorldObject*>(bot->GetMap()->GetGameObject(entry.targetGuid))
                : static_cast<WorldObject*>(bot->GetMap()->GetCreature(entry.targetGuid));
            if (!target || !target->IsInWorld() || target->GetMap() != bot->GetMap() ||
                target->GetInstanceId() != bot->GetInstanceId())
            {
                AzerothFriendAiControl::ClearNpcHold(bot, "npc_target_missing");
                AzerothFriendShared::SendOrderFeedback(bot, master, "failed", "npc_interaction",
                    "The interaction target is no longer available.");
                CancelPendingNpcInteraction(entry.botGuid);
                continue;
            }

            if (Creature* c = target->ToCreature())
            {
                if (!c->IsAlive() || bot->IsHostileTo(c))
                {
                    AzerothFriendAiControl::ClearNpcHold(bot, "npc_target_hostile");
                    AzerothFriendShared::SendOrderFeedback(bot, master, "failed", "npc_interaction",
                        "The NPC is no longer alive and friendly.");
                    CancelPendingNpcInteraction(entry.botGuid);
                    continue;
                }
            }

            if (bot->GetDistance(target) <= INTERACTION_DISTANCE)
            {
                bot->StopMoving();
                bot->SetFacingToObject(target);
                bool ok = false;
                std::string msg;
                switch (entry.kind)
                {
                    case NpcInteractionKind::TalkTo:
                        if (Creature* c = target->ToCreature())
                        {
                            ok = ExecuteNpcGossipWithFallback(bot, ai, c);
                            if (ok && entry.param == "trainer" && c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_TRAINER))
                                AzerothFriendPlayerbotActions::DoAction(bot, "trainer", "learn");
                        }
                        break;
                    case NpcInteractionKind::Interact:
                        if (Creature* c = target->ToCreature())
                            ok = ExecuteNpcGossipWithFallback(bot, ai, c);
                        else if (GameObject* go = target->ToGameObject())
                        {
                            GameObjectInfo const* goInfo = go->GetGOInfo();
                            ai::Event event("", goInfo ? goInfo->name : "");
                            ok = ai->DoSpecificAction("use", event);
                        }
                        break;
                    case NpcInteractionKind::AcceptQuest:
                    case NpcInteractionKind::AcceptQuestByQuery:
                        if (Creature* c = target->ToCreature())
                        {
                            if (Quest const* q = sObjectMgr.GetQuestTemplate(entry.questId))
                                ok = AcceptQuestFromGiver(bot, q, c, msg);
                        }
                        break;
                    case NpcInteractionKind::AcceptNearbyEligibleQuests:
                        ok = AcceptNearbyEligibleQuests(bot, master, msg);
                        break;
                    case NpcInteractionKind::TurnInQuest:
                        ok = TurnInQuest(bot, entry.questId, msg, entry.rewardChoice, master, target);
                        break;
                    case NpcInteractionKind::Sell:
                        ok = AzerothFriendPlayerbotActions::DoAction(bot, "sell", entry.param.empty() ? "*" : entry.param);
                        break;
                    case NpcInteractionKind::Buy:
                        ok = AzerothFriendPlayerbotActions::DoAction(bot, "buy", entry.param);
                        break;
                    case NpcInteractionKind::Repair:
                        AutoRepairAll(bot);
                        ok = true;
                        break;
                }

                if (ok && target->IsCreature())
                    AzerothFriendAiControl::AcquireNpcHold(bot);

                if (msg.empty())
                    msg = ok ? "Reached the target and dispatched the interaction." : "Interaction failed on arrival.";
                AzerothFriendShared::SendOrderFeedback(bot, master, ok ? "arrived" : "failed", "npc_interaction", msg);

                if (!ok && sAzerothFriendConfig->debug)
                {
                    AzerothFriendShared::RecordDiagnostic("warn", "npc_interact", entry.botGuid,
                        msg);
                }
                CancelPendingNpcInteraction(entry.botGuid);
                continue;
            }

            if (now >= entry.nextMoveAtMs)
            {
                MoveToNpcInteractRange(bot, target);
                std::lock_guard<std::mutex> lock(s_pendingNpcMutex);
                auto it = s_pendingNpcInteractions.find(entry.botGuid);
                if (it != s_pendingNpcInteractions.end())
                    it->second.nextMoveAtMs = now + 1500ULL;
            }
        }
#endif
    }
}
