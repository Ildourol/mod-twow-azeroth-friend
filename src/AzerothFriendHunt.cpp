#include "AzerothFriendHunt.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendMovement.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendRoute.h"
#if HAVE_TORTOISEBOTS
    #include "ai/playerbot/LootObjectStack.h"
#endif
#include "Chat/Chat.h"
#include "Group/Group.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "Maps/PathFinder.h"
#include "ObjectAccessor.h"
#include "Objects/Creature.h"
#include "Objects/Player.h"
#include "SharedDefines.h"
#include "WorldSession.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace AzerothFriendHunt
{
namespace
{
    constexpr uint32 kHuntTickIntervalMs = 750;
    constexpr uint64 kTargetEngageTimeoutMs = 25000ULL;
    constexpr uint64 kTargetStallTimeoutMs = 10000ULL;
    constexpr uint64 kTargetReassertCooldownMs = 2000ULL;
    constexpr uint64 kPostKillPauseMs = 1500ULL;
    constexpr uint64 kRestPauseMs = 2000ULL;
    constexpr uint64 kMaxRestDurationMs = 20000ULL;
    constexpr uint64 kRestCooldownMs = 15000ULL;
    constexpr uint64 kLootTimeoutMs = 8000ULL;
    constexpr uint64 kIgnoredTargetCooldownMs = 30000ULL;
    constexpr float kMaxTargetZDiffYards = 20.0f;
    constexpr float kApproachRangeYards = 30.0f;
    constexpr float kApproachStopRangeYards = 20.0f;
    constexpr float kTargetMoveRetargetYards = 8.0f;
    constexpr float kMinProgressYards = 2.0f;
    constexpr float kLootRangeYards = 4.5f;

    uint64 NowSteadyMs()
    {
        return static_cast<uint64>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }

    void NotifyOwner(Player* owner, bool ok, std::string const& message)
    {
        if (!owner || message.empty())
            return;
        if (WorldSession* session = owner->GetSession())
        {
            if (!session->IsHeadless() && session->HasNetworkTransport())
                ChatHandler(session).PSendSysMessage("Azeroth Friend [%s]: %s", ok ? "OK" : "Denied", message.c_str());
        }
    }

#if HAVE_TORTOISEBOTS
    struct HuntSession
    {
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint64 startedAtMs = 0;
        uint64 expiresAtMs = 0;
        uint64 nextActionAtMs = 0;
        uint32 durationSeconds = kDefaultHuntDurationSeconds;
        uint32 kills = 0;
        uint32 maxKills = kDefaultHuntMaxKills;
        float searchRadius = 60.0f;
        float leashRadius = 90.0f;
        ObjectGuid currentTargetGuid;
        std::string currentTargetName;
        std::string targetNameLower;
        uint64 targetAssignedAtMs = 0;
        uint64 lastProgressAtMs = 0;
        uint64 lastAttackDispatchMs = 0;
        float bestTargetDist = 9999.0f;
        bool hasLastMovePos = false;
        float lastMoveX = 0.0f;
        float lastMoveY = 0.0f;
        float lastMoveZ = 0.0f;
        ObjectGuid pendingLootGuid;
        uint64 lootStartedAtMs = 0;
        uint8 lootAttempts = 0;
        bool isResting = false;
        uint64 restStartedAtMs = 0;
        uint64 restCooldownUntilMs = 0;
        bool returningToMaster = false;
        std::unordered_map<uint64, uint64> ignoredTargets;
    };

    std::unordered_map<uint32, HuntSession> g_huntSessions;
    uint32 g_tickElapsedMs = 0;

    struct HuntRangeCreatureCheck
    {
        Player const* center;
        float range;

        bool operator()(Creature* c) const
        {
            if (!c || !center || !c->IsAlive() || !c->IsInWorld())
                return false;
            if (c->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE))
                return false;
            CreatureInfo const* info = c->GetCreatureInfo();
            if (info && info->type == CREATURE_TYPE_CRITTER)
                return false;
            if (center->IsFriendlyTo(c) || !center->IsValidAttackTarget(c))
                return false;
            return center->IsWithinDistInMap(c, range);
        }
    };

    bool IsDestinationReachable(Player* bot, float x, float y, float z)
    {
        if (!bot || !bot->IsInWorld())
            return false;
        PathFinder path(bot);
        AzerothFriendRoute::Filter(bot, path);
        if (!path.calculate(x, y, z, false))
            return false;
        PathType const ptype = path.getPathType();
        if (ptype & PATHFIND_NOPATH)
            return false;
        return !path.getPath().empty();
    }

    bool IsAttackingParty(Creature const* c, Player const* bot, Player const* master)
    {
        if (!c || !c->IsInCombat())
            return false;
        Unit const* victim = c->GetVictim();
        if (!victim)
            return false;
        if (victim == bot || (master && victim == master))
            return true;
        if (Group const* group = bot ? bot->GetGroup() : nullptr)
        {
            if (Player const* vPlayer = victim->ToPlayer())
                return vPlayer->GetGroup() == group;
            if (ObjectGuid const ownerGuid = victim->GetCharmerOrOwnerGuid())
            {
                if (ownerGuid.IsPlayer())
                    return group->IsMember(ownerGuid);
            }
        }
        return false;
    }

    bool HasLootRights(Creature* c, Player* bot, Player* master)
    {
        if (!c || !c->HasLootRecipient())
            return true;
        if (c->IsTappedBy(bot) || (master && c->IsTappedBy(master)))
            return true;
        if (Player* recipient = c->GetLootRecipient())
        {
            if (bot->GetGroup() && recipient->GetGroup() == bot->GetGroup())
                return true;
        }
        return false;
    }

    bool IsValidHuntCreature(Player* bot, Player* master, Creature* c, HuntSession const& session,
                             uint64 nowMs, bool& outIsThreat)
    {
        outIsThreat = false;
        if (!bot || !master || !c || !c->IsInWorld() || !c->IsAlive() || c->IsDead())
            return false;
        if (c->GetMap() != bot->GetMap() || c->GetInstanceId() != bot->GetInstanceId())
            return false;
        if (c->IsPet() || c->IsTotem() || c->GetCharmerOrOwnerGuid())
            return false;
        if (c->IsCivilian() || c->IsGuard())
            return false;

        uint32 constexpr kBlockedNpcFlags =
            UNIT_NPC_FLAG_QUESTGIVER | UNIT_NPC_FLAG_VENDOR | UNIT_NPC_FLAG_FLIGHTMASTER |
            UNIT_NPC_FLAG_TRAINER | UNIT_NPC_FLAG_SPIRITHEALER | UNIT_NPC_FLAG_INNKEEPER |
            UNIT_NPC_FLAG_BANKER | UNIT_NPC_FLAG_AUCTIONEER | UNIT_NPC_FLAG_STABLEMASTER |
            UNIT_NPC_FLAG_GOSSIP;
        if (c->HasFlag(UNIT_NPC_FLAGS, kBlockedNpcFlags))
            return false;

        if (c->IsInEvadeMode() || c->IsEvadeBecauseTargetNotReachable())
            return false;
        if (c->GetCreatureType() == CREATURE_TYPE_CRITTER)
            return false;

        CreatureInfo const* info = c->GetCreatureInfo();
        if (info && info->rank == CREATURE_ELITE_WORLDBOSS)
            return false;

        if (!bot->IsValidAttackTarget(c) || bot->IsFriendlyTo(c))
            return false;

        outIsThreat = IsAttackingParty(c, bot, master);
        if (!outIsThreat)
        {
            if (!session.targetNameLower.empty())
            {
                std::string cname = c->GetName();
                std::transform(cname.begin(), cname.end(), cname.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                if (cname.find(session.targetNameLower) == std::string::npos)
                    return false;
            }
            if (!c->IsHostileTo(bot))
                return false;
            if (info && info->rank > CREATURE_ELITE_NORMAL && !bot->GetGroup())
                return false;
            if (c->GetLevel() > bot->GetLevel() + 3)
                return false;
        }

        if (!HasLootRights(c, bot, master))
            return false;

        if (std::fabs(bot->GetPositionZ() - c->GetPositionZ()) > kMaxTargetZDiffYards)
            return false;

        Player* searchCenter = sAzerothFriendConfig->autonomyFreeRoam ? bot : master;
        if (searchCenter->GetDistance(c) > session.searchRadius || bot->GetDistance(c) > session.leashRadius)
            return false;

        auto igIt = session.ignoredTargets.find(c->GetObjectGuid().GetRawValue());
        if (igIt != session.ignoredTargets.end() && nowMs < igIt->second)
            return false;

        return true;
    }

    Creature* SelectBestHuntTarget(Player* bot, Player* master, HuntSession& session, uint64 nowMs)
    {
        if (!bot || !master || !bot->GetMap())
            return nullptr;

        for (auto it = session.ignoredTargets.begin(); it != session.ignoredTargets.end();)
        {
            if (nowMs >= it->second)
                it = session.ignoredTargets.erase(it);
            else
                ++it;
        }

        std::list<Creature*> nearby;
        Player* searchCenter = sAzerothFriendConfig->autonomyFreeRoam ? bot : master;
        HuntRangeCreatureCheck check{ searchCenter, session.searchRadius };
        MaNGOS::CreatureListSearcher<HuntRangeCreatureCheck> searcher(nearby, check);
        Cell::VisitGridObjects(searchCenter, searcher, session.searchRadius);

        struct Candidate
        {
            Creature* creature = nullptr;
            bool isThreat = false;
            float dist = 0.0f;
        };

        std::vector<Candidate> candidates;
        candidates.reserve(nearby.size());
        for (Creature* c : nearby)
        {
            bool isThreat = false;
            if (!IsValidHuntCreature(bot, master, c, session, nowMs, isThreat))
                continue;
            candidates.push_back({ c, isThreat, bot->GetDistance(c) });
        }

        std::sort(candidates.begin(), candidates.end(),
            [](Candidate const& a, Candidate const& b)
            {
                if (a.isThreat != b.isThreat)
                    return a.isThreat > b.isThreat;
                return a.dist < b.dist;
            });

        uint32 checked = 0;
        for (Candidate const& cand : candidates)
        {
            if (checked >= 5)
                break;
            ++checked;

            Creature* c = cand.creature;
            if ((cand.dist <= 8.0f && bot->IsWithinLOSInMap(c)) ||
                IsDestinationReachable(bot, c->GetPositionX(), c->GetPositionY(), c->GetPositionZ()))
            {
                return c;
            }
        }
        return nullptr;
    }

    Creature* SelectBestLocalThreat(Player* bot, Player* master, HuntSession const& session, uint64 nowMs)
    {
        if (!bot || !master || !bot->GetMap())
            return nullptr;

        Creature* best = nullptr;
        float bestDist = 999999.0f;
        bool bestOnBot = false;

        auto considerUnit = [&](Unit* u, bool attackingBot)
        {
            if (!u)
                return;
            Creature* c = u->ToCreature();
            if (!c)
                return;
            bool isThreat = false;
            if (!IsValidHuntCreature(bot, master, c, session, nowMs, isThreat))
                return;
            // Attacker sets may include mobs whose victim recently shifted; require active combat.
            if (!attackingBot && !isThreat)
                return;

            float const dist = bot->GetDistance(c);
            if ((dist <= 8.0f && bot->IsWithinLOSInMap(c)) ||
                IsDestinationReachable(bot, c->GetPositionX(), c->GetPositionY(), c->GetPositionZ()))
            {
                // Prefer threats directly attacking the bot over threats on master, then nearest.
                if (!best || (attackingBot && !bestOnBot) || (attackingBot == bestOnBot && dist < bestDist))
                {
                    best = c;
                    bestDist = dist;
                    bestOnBot = attackingBot;
                }
            }
        };

        for (Unit* attacker : bot->GetAttackers())
            considerUnit(attacker, true);
        for (Unit* attacker : master->GetAttackers())
            considerUnit(attacker, false);

        return best;
    }

    void ClearTarget(HuntSession& session)
    {
        session.currentTargetGuid.Clear();
        session.currentTargetName.clear();
        session.targetAssignedAtMs = 0;
        session.lastProgressAtMs = 0;
        session.bestTargetDist = 9999.0f;
        session.hasLastMovePos = false;
    }

    void StopBotMovement(Player* bot)
    {
        if (!bot)
            return;
        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
            AzerothFriendMovement::Stop(ai);
    }

    bool DispatchEngage(Player* bot, Creature* target, HuntSession& session)
    {
        if (!bot || !target)
            return false;
        if (bot->GetDistance(target) > kApproachRangeYards)
        {
            float const tx = target->GetPositionX();
            float const ty = target->GetPositionY();
            float const tz = target->GetPositionZ();
            // Avoid re-issuing MoveTo while already moving toward the same target position.
            if (!bot->IsStopped() && session.hasLastMovePos &&
                target->GetDistance(session.lastMoveX, session.lastMoveY, session.lastMoveZ) < kTargetMoveRetargetYards)
            {
                return false;
            }
            if (AzerothFriendBotController::MoveTo(bot, tx, ty, tz, kApproachStopRangeYards))
            {
                session.hasLastMovePos = true;
                session.lastMoveX = tx;
                session.lastMoveY = ty;
                session.lastMoveZ = tz;
                return true;
            }
            return false;
        }
        session.hasLastMovePos = false;
        return AzerothFriendBotController::AttackCreature(bot, target);
    }

    void AssignTarget(HuntSession& session, Player* bot, Creature* target, uint64 nowMs)
    {
        session.currentTargetGuid = target->GetObjectGuid();
        session.currentTargetName = target->GetName();
        session.targetAssignedAtMs = nowMs;
        session.lastProgressAtMs = nowMs;
        session.bestTargetDist = bot->GetDistance(target);
        session.hasLastMovePos = false;
        session.pendingLootGuid.Clear();
        session.isResting = false;
        DispatchEngage(bot, target, session);
        session.lastAttackDispatchMs = nowMs;
    }

    void CleanupHuntHandoff(Player* bot, Player* master, bool restoreFollow, bool stopCombat)
    {
        if (!bot || !bot->IsInWorld())
            return;

        PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
        if (stopCombat && bot->IsAlive())
        {
            std::string stopMsg;
            AzerothFriendBotController::StopCombat(bot, stopMsg);
        }

        if (ai)
        {
            ai->DropQueuedMovementOrders();
            if (ai->GetAiObjectContext())
            {
                if (auto* pullTarget = ai->GetAiObjectContext()->GetValue<Unit*>("pull target"))
                    pullTarget->Set(nullptr);
            }
        }

        if (restoreFollow && !sAzerothFriendConfig->autonomyFreeRoam && bot->IsAlive() && master && master->IsInWorld() &&
            bot->GetMap() == master->GetMap() && bot->GetInstanceId() == master->GetInstanceId())
        {
            AzerothFriendBotController::Follow(bot, master);
        }
    }
#endif // HAVE_TORTOISEBOTS
} // namespace

bool StartHunt(Player* issuer, Player* bot,
               uint32 durationSeconds, bool hasDuration,
               float radiusYards, bool hasRadius,
               uint32 maxKills, bool hasMaxKills,
               std::string& outMessage,
               std::string const& targetName)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)durationSeconds;
    (void)hasDuration;
    (void)radiusYards;
    (void)hasRadius;
    (void)maxKills;
    (void)hasMaxKills;
    (void)targetName;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    if (!bot->IsAlive() || bot->IsTaxiFlying() || bot->IsBeingTeleported())
    {
        outMessage = std::string(bot->GetName()) + ": hunt rejected (bot must be alive and not flying/teleporting).";
        return false;
    }

    if (bot->GetMap() != issuer->GetMap() || bot->GetInstanceId() != issuer->GetInstanceId())
    {
        outMessage = std::string(bot->GetName()) + ": hunt rejected (bot is on a different map or instance).";
        return false;
    }

    if (AzerothFriendBotController::IsBotClaimed(bot))
    {
        outMessage = std::string(bot->GetName()) + ": hunt rejected (bot is claimed by owner).";
        return false;
    }

    if (AzerothFriendBotAdapter::HasNativeDungeonRun(bot))
    {
        outMessage = std::string(bot->GetName()) + ": hunt rejected (native dungeon run active).";
        return false;
    }

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    if (AzerothFriendProfessions::HasActiveFishing(botGuid) || AzerothFriendProfessions::HasActiveErrand(botGuid))
    {
        outMessage = std::string(bot->GetName()) + ": hunt rejected (bot is busy with fishing or errands).";
        return false;
    }

    if (g_huntSessions.find(botGuid) != g_huntSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": hunt session already active (use hunt_status or hunt_cancel).";
        return false;
    }

    uint32 const boundedDuration = hasDuration
        ? std::max<uint32>(kMinHuntDurationSeconds, std::min<uint32>(kMaxHuntDurationSeconds, durationSeconds))
        : kDefaultHuntDurationSeconds;

    float const configSearch = sAzerothFriendConfig->grindSearchRadius;
    float const boundedRadius = hasRadius
        ? std::max(kMinHuntRadiusYards, std::min(kMaxHuntRadiusYards, radiusYards))
        : std::max(kMinHuntRadiusYards, std::min(kMaxHuntRadiusYards, configSearch));

    float const configLeash = sAzerothFriendConfig->grindMaxLeashRadius;
    float const boundedLeash = std::max(
        std::min(kMaxHuntLeashYards, boundedRadius + 15.0f),
        std::max(kMinHuntLeashYards, std::min(kMaxHuntLeashYards, configLeash)));

    uint32 const boundedKills = hasMaxKills
        ? std::max<uint32>(kMinHuntMaxKills, std::min<uint32>(kMaxHuntMaxKills, maxKills))
        : kDefaultHuntMaxKills;

    uint64 const now = NowSteadyMs();
    HuntSession session;
    session.botGuid = botGuid;
    session.masterGuid = issuer->GetObjectGuid().GetCounter();
    session.mapId = bot->GetMapId();
    session.instanceId = bot->GetInstanceId();
    session.startedAtMs = now;
    session.expiresAtMs = now + static_cast<uint64>(boundedDuration) * 1000ULL;
    session.nextActionAtMs = now;
    session.durationSeconds = boundedDuration;
    session.maxKills = boundedKills;
    session.searchRadius = boundedRadius;
    session.leashRadius = boundedLeash;
    session.targetNameLower = targetName;
    std::transform(session.targetNameLower.begin(), session.targetNameLower.end(), session.targetNameLower.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    for (char const* art : { "the ", "a ", "an ", "some " })
    {
        size_t const artLen = std::strlen(art);
        if (session.targetNameLower.size() > artLen && session.targetNameLower.compare(0, artLen, art) == 0)
        {
            session.targetNameLower.erase(0, artLen);
            while (!session.targetNameLower.empty() && std::isspace(static_cast<unsigned char>(session.targetNameLower.front())))
                session.targetNameLower.erase(session.targetNameLower.begin());
            break;
        }
    }

    if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
    {
        ai->DropQueuedMovementOrders();
        ai->EndStayForOrder();
        if (sAzerothFriendConfig->autonomyFreeRoam)
            ai->ChangeStrategy("-follow", BotState::BOT_STATE_ALL);
    }

    g_huntSessions[botGuid] = std::move(session);

    std::ostringstream oss;
    oss << bot->GetName() << ": hunt started (duration=" << boundedDuration
        << "s, radius=" << static_cast<uint32>(boundedRadius)
        << "y, leash=";
    if (sAzerothFriendConfig->autonomyFreeRoam)
        oss << "off";
    else
        oss << static_cast<uint32>(boundedLeash) << "y";
    oss << ", max_kills=" << boundedKills << ").";
    outMessage = oss.str();
    return true;
#endif
}

bool HuntStatus(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto it = g_huntSessions.find(botGuid);
    if (it == g_huntSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": hunt status = inactive.";
        return true;
    }

    HuntSession const& session = it->second;
    uint64 const now = NowSteadyMs();
    uint64 const remainingSec = (session.expiresAtMs > now) ? ((session.expiresAtMs - now) / 1000ULL) : 0ULL;
    std::ostringstream oss;
    oss << bot->GetName() << ": hunt status = active (remaining=" << remainingSec
        << "s, kills=" << session.kills << "/" << session.maxKills
        << ", radius=" << static_cast<uint32>(session.searchRadius)
        << "y, leash=";
    if (sAzerothFriendConfig->autonomyFreeRoam)
        oss << "off";
    else
        oss << static_cast<uint32>(session.leashRadius) << "y";
    if (!session.currentTargetName.empty())
        oss << ", target=" << session.currentTargetName;
    if (session.returningToMaster)
        oss << ", returning_to_leash";
    oss << ").";
    outMessage = oss.str();
    return true;
#endif
}

bool CancelHunt(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto it = g_huntSessions.find(botGuid);
    if (it == g_huntSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": no active hunt session.";
        return true;
    }

    HuntSession const session = it->second;
    g_huntSessions.erase(it);
    CleanupHuntHandoff(bot, issuer, true, false);

    std::ostringstream oss;
    oss << bot->GetName() << ": hunt cancelled (kills=" << session.kills << "/" << session.maxKills << ").";
    outMessage = oss.str();
    return true;
#endif
}

bool CancelHuntForOrder(Player* bot, std::string const& reason, bool restoreFollow)
{
#if !HAVE_TORTOISEBOTS
    (void)bot;
    (void)reason;
    (void)restoreFollow;
    return false;
#else
    if (!bot)
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto it = g_huntSessions.find(botGuid);
    if (it == g_huntSessions.end())
        return false;

    HuntSession const session = it->second;
    g_huntSessions.erase(it);

    Player* master = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.masterGuid));
    CleanupHuntHandoff(bot, master, restoreFollow, false);
    if (master)
    {
        std::ostringstream oss;
        oss << bot->GetName() << ": hunt stopped (" << (reason.empty() ? "owner order" : reason)
            << ", kills=" << session.kills << "/" << session.maxKills << ").";
        NotifyOwner(master, true, oss.str());
    }
    return true;
#endif
}

bool HasActiveHunt(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
    return false;
#else
    return g_huntSessions.find(botGuid) != g_huntSessions.end();
#endif
}

void Update(uint32 diffMs)
{
#if !HAVE_TORTOISEBOTS
    (void)diffMs;
#else
    if (g_huntSessions.empty())
        return;

    g_tickElapsedMs += diffMs;
    if (g_tickElapsedMs < kHuntTickIntervalMs)
        return;
    g_tickElapsedMs = 0;

    uint64 const now = NowSteadyMs();
    bool const freeRoam = sAzerothFriendConfig->autonomyFreeRoam;
    std::vector<uint32> botGuids;
    botGuids.reserve(g_huntSessions.size());
    for (auto const& kv : g_huntSessions)
        botGuids.push_back(kv.first);

    for (uint32 botGuid : botGuids)
    {
        auto it = g_huntSessions.find(botGuid);
        if (it == g_huntSessions.end())
            continue;

        HuntSession& session = it->second;
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid));
        Player* master = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.masterGuid));
        std::string denyReason;
        if (AzerothFriendBotAdapter::HasNativeDungeonRun(bot))
        {
            g_huntSessions.erase(it);
            CleanupHuntHandoff(bot, master, false, false);
            continue;
        }
        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot); ai && ai->HasPullWindow())
            continue;
        if (!bot || !master || !bot->IsInWorld() || !master->IsInWorld() ||
            !AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, denyReason))
        {
            g_huntSessions.erase(it);
            continue;
        }

        if (!bot->IsAlive() || bot->IsTaxiFlying() || bot->IsBeingTeleported() ||
            bot->GetMapId() != session.mapId || bot->GetInstanceId() != session.instanceId ||
            bot->GetMap() != master->GetMap() || bot->GetInstanceId() != master->GetInstanceId() ||
            AzerothFriendBotController::IsBotClaimed(bot))
        {
            uint32 const kills = session.kills;
            uint32 const maxKills = session.maxKills;
            g_huntSessions.erase(it);
            CleanupHuntHandoff(bot, master, true, false);
            NotifyOwner(master, true, std::string(bot->GetName()) + ": hunt ended (state changed, kills=" +
                        std::to_string(kills) + "/" + std::to_string(maxKills) + ").");
            continue;
        }

        if (now >= session.expiresAtMs || session.kills >= session.maxKills)
        {
            uint32 const kills = session.kills;
            uint32 const maxKills = session.maxKills;
            bool const reachedGoal = (kills >= maxKills);
            g_huntSessions.erase(it);
            CleanupHuntHandoff(bot, master, true, false);
            NotifyOwner(master, true, std::string(bot->GetName()) + ": hunt " +
                        (reachedGoal ? "completed" : "expired") + " (kills=" +
                        std::to_string(kills) + "/" + std::to_string(maxKills) + ").");
            continue;
        }

        if (!freeRoam && bot->GetDistance(master) > session.leashRadius)
        {
            ClearTarget(session);
            session.pendingLootGuid.Clear();
            session.isResting = false;
            session.returningToMaster = true;
            CleanupHuntHandoff(bot, master, true, bot->IsInCombat());
            continue;
        }

        if (session.returningToMaster)
        {
            if (freeRoam || bot->GetDistance(master) <= session.searchRadius * 0.75f)
            {
                session.returningToMaster = false;
            }
            else
            {
                if (bot->IsStopped())
                    AzerothFriendBotController::Follow(bot, master);
                continue;
            }
        }

        // Persist on current target until dead, invalid, out of leash, or stalled/timed out.
        if (session.currentTargetGuid)
        {
            Creature* target = bot->GetMap() ? bot->GetMap()->GetCreature(session.currentTargetGuid) : nullptr;
            if (!target || !target->IsInWorld() || !target->IsAlive() || target->IsDead())
            {
                if (target && target->IsDead())
                    ++session.kills;
                ClearTarget(session);
                if (session.kills >= session.maxKills)
                {
                    uint32 const kills = session.kills;
                    uint32 const maxKills = session.maxKills;
                    g_huntSessions.erase(it);
                    CleanupHuntHandoff(bot, master, true, false);
                    NotifyOwner(master, true, std::string(bot->GetName()) + ": hunt completed (kills=" +
                                std::to_string(kills) + "/" + std::to_string(maxKills) + ").");
                    continue;
                }
                if (target && target->IsInWorld() && target->IsDead() &&
                    (freeRoam || master->GetDistance(target) <= session.leashRadius))
                {
                    ai::LootObject corpseLoot(bot, target->GetObjectGuid(), false);
                    if (!corpseLoot.IsEmpty() && corpseLoot.IsLootPossible(bot))
                    {
                        session.pendingLootGuid = target->GetObjectGuid();
                        session.lootStartedAtMs = now;
                        session.lootAttempts = 0;
                    }
                }
                session.nextActionAtMs = now + kPostKillPauseMs;
                continue;
            }

            bool const overLeash = !freeRoam && master->GetDistance(target) > session.leashRadius;
            if (target->IsInEvadeMode() || target->IsEvadeBecauseTargetNotReachable() ||
                !bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target) || overLeash)
            {
                session.ignoredTargets[session.currentTargetGuid.GetRawValue()] = now + kIgnoredTargetCooldownMs;
                ClearTarget(session);
                if (overLeash)
                {
                    session.returningToMaster = true;
                    CleanupHuntHandoff(bot, master, true, bot->IsInCombat());
                }
                else
                {
                    StopBotMovement(bot);
                }
                continue;
            }

            // If we are not yet fighting a threat attacking us, prioritize any local threat on bot/master.
            bool const currentIsThreat = IsAttackingParty(target, bot, master) ||
                                         (bot->IsInCombat() && bot->GetVictim() == target);
            if (!currentIsThreat)
            {
                if (Creature* threat = SelectBestLocalThreat(bot, master, session, now))
                {
                    if (threat->GetObjectGuid() != target->GetObjectGuid())
                    {
                        AssignTarget(session, bot, threat, now);
                        continue;
                    }
                }
            }

            float const currentDist = bot->GetDistance(target);
            if (currentDist + kMinProgressYards <= session.bestTargetDist ||
                (bot->IsInCombat() && bot->GetVictim() == target) ||
                target->GetHealthPercent() < 99.0f)
            {
                session.bestTargetDist = std::min(session.bestTargetDist, currentDist);
                session.lastProgressAtMs = now;
            }

            if (!bot->IsInCombat() && target->GetHealthPercent() >= 99.0f &&
                (now >= session.lastProgressAtMs + kTargetStallTimeoutMs ||
                 now >= session.targetAssignedAtMs + kTargetEngageTimeoutMs))
            {
                session.ignoredTargets[session.currentTargetGuid.GetRawValue()] = now + kIgnoredTargetCooldownMs;
                ClearTarget(session);
                StopBotMovement(bot);
                continue;
            }

            bool const needReassert = (!bot->IsInCombat() || bot->GetVictim() != target) &&
                                      now >= session.lastAttackDispatchMs + kTargetReassertCooldownMs;
            if (needReassert)
            {
                if (DispatchEngage(bot, target, session))
                    session.lastAttackDispatchMs = now;
            }
            continue;
        }

        // Always respond immediately to combat or local threats before post-kill/loot/rest pauses.
        if (bot->IsInCombat())
        {
            session.pendingLootGuid.Clear();
            session.isResting = false;
            Creature* combatTarget = nullptr;
            if (Unit* victim = bot->GetVictim())
            {
                if (Creature* cVictim = victim->ToCreature())
                {
                    if (cVictim->IsAlive() && (freeRoam || master->GetDistance(cVictim) <= session.leashRadius) &&
                        bot->IsValidAttackTarget(cVictim) && !bot->IsFriendlyTo(cVictim))
                        combatTarget = cVictim;
                }
            }
            if (!combatTarget)
                combatTarget = SelectBestLocalThreat(bot, master, session, now);
            if (!combatTarget)
                combatTarget = SelectBestHuntTarget(bot, master, session, now);
            if (combatTarget)
                AssignTarget(session, bot, combatTarget, now);
            continue;
        }

        if (Creature* threat = SelectBestLocalThreat(bot, master, session, now))
        {
            AssignTarget(session, bot, threat, now);
            continue;
        }

        if (now < session.nextActionAtMs)
            continue;

        // Loot recent kill if safe and within leash.
        if (session.pendingLootGuid)
        {
            if (now >= session.lootStartedAtMs + kLootTimeoutMs || session.lootAttempts >= 3)
            {
                session.pendingLootGuid.Clear();
                session.hasLastMovePos = false;
            }
            else
            {
                Creature* corpse = bot->GetMap() ? bot->GetMap()->GetCreature(session.pendingLootGuid) : nullptr;
                if (!corpse || !corpse->IsInWorld() || corpse->IsAlive() ||
                    (!freeRoam && master->GetDistance(corpse) > session.leashRadius))
                {
                    session.pendingLootGuid.Clear();
                    session.hasLastMovePos = false;
                }
                else
                {
                    ai::LootObject corpseLoot(bot, session.pendingLootGuid, false);
                    if (corpseLoot.IsEmpty() || !corpseLoot.IsLootPossible(bot))
                    {
                        session.pendingLootGuid.Clear();
                        session.hasLastMovePos = false;
                    }
                    else if (bot->IsNonMeleeSpellCasted(false, true, true))
                    {
                        continue;
                    }
                    else if (bot->GetDistance(corpse) > kLootRangeYards)
                    {
                        float const cx = corpse->GetPositionX();
                        float const cy = corpse->GetPositionY();
                        float const cz = corpse->GetPositionZ();
                        if (bot->IsStopped() || !session.hasLastMovePos ||
                            corpse->GetDistance(session.lastMoveX, session.lastMoveY, session.lastMoveZ) >= kTargetMoveRetargetYards)
                        {
                            if (AzerothFriendBotController::MoveTo(bot, cx, cy, cz, 3.0f))
                            {
                                session.hasLastMovePos = true;
                                session.lastMoveX = cx;
                                session.lastMoveY = cy;
                                session.lastMoveZ = cz;
                            }
                            else
                            {
                                session.pendingLootGuid.Clear();
                                session.hasLastMovePos = false;
                            }
                        }
                        continue;
                    }
                    else
                    {
                        session.hasLastMovePos = false;
                        bool opened = false;
                        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
                        {
                            if (auto* ctx = ai->GetAiObjectContext())
                            {
                                if (auto* lootVal = ctx->GetValue<ai::LootObject>("loot target"))
                                {
                                    ai::LootObject const prev = lootVal->Get();
                                    lootVal->Set(corpseLoot);
                                    opened = AzerothFriendPlayerbotActions::DoAction(bot, "open loot");
                                    if (!opened)
                                        lootVal->Set(prev);
                                }
                            }
                        }
                        ++session.lootAttempts;
                        if (!opened && session.lootAttempts >= 3)
                            session.pendingLootGuid.Clear();
                        session.nextActionAtMs = now + 750ULL;
                        continue;
                    }
                }
            }
        }

        // Rest sensibly when low on health or mana, without interrupting active eating/drinking.
        if (session.isResting)
        {
            bool const recoveredHp = bot->GetHealthPercent() >= 85.0f;
            bool const recoveredMana = (bot->GetPowerType() != POWER_MANA || bot->GetPowerPercent(POWER_MANA) >= 80.0f);
            if (recoveredHp && recoveredMana)
            {
                session.isResting = false;
            }
            else if (now >= session.restStartedAtMs + kMaxRestDurationMs)
            {
                session.isResting = false;
                session.restCooldownUntilMs = now + kRestCooldownMs;
            }
            else if (bot->GetStandState() == UNIT_STAND_STATE_SIT)
            {
                continue;
            }
            else
            {
                session.isResting = false;
                session.restCooldownUntilMs = now + 10000ULL;
            }
        }

        if (!session.isResting && now >= session.restCooldownUntilMs)
        {
            bool const needsHealthRest = bot->GetHealthPercent() < 50.0f;
            bool const needsManaRest = (bot->GetPowerType() == POWER_MANA && bot->GetPowerPercent(POWER_MANA) < 30.0f);
            if (needsHealthRest || needsManaRest)
            {
                if (AzerothFriendBotController::EatDrink(bot))
                {
                    session.isResting = true;
                    session.restStartedAtMs = now;
                    session.nextActionAtMs = now + kRestPauseMs;
                    continue;
                }
                session.restCooldownUntilMs = now + kRestCooldownMs;
            }
        }

        Creature* picked = SelectBestHuntTarget(bot, master, session, now);
        if (picked)
        {
            AssignTarget(session, bot, picked, now);
            continue;
        }

        // Stay in the search area when free roaming and wait for the next scan.
        if (!freeRoam && bot->GetDistance(master) > 15.0f)
        {
            if (bot->IsStopped())
                AzerothFriendBotController::Follow(bot, master);
        }
        else if (!bot->IsStopped())
        {
            StopBotMovement(bot);
        }
        session.nextActionAtMs = now + 1500ULL;
    }
#endif
}

void ClearBot(uint32 botGuid)
{
#if HAVE_TORTOISEBOTS
    g_huntSessions.erase(botGuid);
#else
    (void)botGuid;
#endif
}

void ClearAll()
{
#if HAVE_TORTOISEBOTS
    g_huntSessions.clear();
    g_tickElapsedMs = 0;
#endif
}

} // namespace AzerothFriendHunt
