#include "AzerothFriendNavHops.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendRoute.h"
#include "Maps/Map.h"
#include "Maps/PathFinder.h"
#include "Objects/Player.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <deque>
#include <exception>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace
{
    uint64 NowSteadyMs()
    {
        auto const now = std::chrono::steady_clock::now().time_since_epoch();
        return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
    }

    struct BearingSpec
    {
        char const* label;
        float angleRad;
    };

    // 6 evenly spaced bearings (60 deg apart) within kMaxProbesPerBotRefresh.
    constexpr std::array<BearingSpec, 6> kBearings = {{
        { "N",  0.0f },
        { "NE", 1.04719755f },
        { "SE", 2.09439510f },
        { "S",  3.14159265f },
        { "SW", 4.18879020f },
        { "NW", 5.23598776f }
    }};

    struct BotHopState
    {
        uint32 nextEpoch = 1;
        uint32 lastMasterGuid = 0;
        uint32 lastControlRevision = 0;
        uint32 lastMapId = 0;
        uint32 lastInstanceId = 0;
        uint64 lastRefreshMs = 0;
        std::deque<AzerothFriendNavHops::NavHopSnapshot> history;
        std::unordered_map<std::string, uint64> sectorPenaltyExpiryMs;
    };

    std::mutex s_navMutex;
    std::unordered_map<uint32, BotHopState> s_botStates;
    uint32 s_probesRemainingThisTick = AzerothFriendNavHops::kMaxProbesPerTick;

    void PrunePenaltiesLocked(BotHopState& state, uint64 nowMs)
    {
        for (auto it = state.sectorPenaltyExpiryMs.begin(); it != state.sectorPenaltyExpiryMs.end();)
        {
            if (nowMs >= it->second)
                it = state.sectorPenaltyExpiryMs.erase(it);
            else
                ++it;
        }
        while (state.sectorPenaltyExpiryMs.size() > AzerothFriendNavHops::kMaxPenaltyEntries)
        {
            auto oldest = std::min_element(
                state.sectorPenaltyExpiryMs.begin(), state.sectorPenaltyExpiryMs.end(),
                [](auto const& a, auto const& b) { return a.second < b.second; });
            if (oldest == state.sectorPenaltyExpiryMs.end())
                break;
            state.sectorPenaltyExpiryMs.erase(oldest);
        }
    }

    void PruneHistoryLocked(BotHopState& state, uint64 nowMs)
    {
        while (!state.history.empty() && nowMs >= state.history.front().expiresAtMs)
            state.history.pop_front();
        while (state.history.size() > AzerothFriendNavHops::kMaxEpochHistory)
            state.history.pop_front();
    }

    void PenalizeLocked(BotHopState& state, std::string const& sectorKey, uint64 nowMs, uint32 durationMs)
    {
        if (sectorKey.empty() || durationMs == 0)
            return;
        PrunePenaltiesLocked(state, nowMs);
        uint32 const clampedDuration = std::min(durationMs, AzerothFriendNavHops::kMaxPenaltyMs);
        uint64 const newExpiry = nowMs + clampedDuration;
        auto it = state.sectorPenaltyExpiryMs.find(sectorKey);
        if (it == state.sectorPenaltyExpiryMs.end())
        {
            state.sectorPenaltyExpiryMs.emplace(sectorKey, newExpiry);
            return;
        }
        uint64 const maxExpiry = nowMs + AzerothFriendNavHops::kMaxPenaltyMs;
        it->second = std::min(maxExpiry, std::max(it->second, newExpiry));
    }

    uint32 RemainingPenaltyLocked(BotHopState const& state, std::string const& sectorKey, uint64 nowMs)
    {
        auto it = state.sectorPenaltyExpiryMs.find(sectorKey);
        if (it == state.sectorPenaltyExpiryMs.end() || nowMs >= it->second)
            return 0;
        return static_cast<uint32>(it->second - nowMs);
    }

    void ResetForContextChangeLocked(BotHopState& state, uint32 masterGuid, uint32 controlRevision, uint32 mapId, uint32 instanceId)
    {
        if (state.lastMasterGuid != masterGuid ||
            state.lastControlRevision != controlRevision ||
            state.lastMapId != mapId ||
            state.lastInstanceId != instanceId)
        {
            state.history.clear();
            if (state.lastMasterGuid != masterGuid || state.lastMapId != mapId || state.lastInstanceId != instanceId)
                state.sectorPenaltyExpiryMs.clear();
            state.lastRefreshMs = 0;
            state.lastMasterGuid = masterGuid;
            state.lastControlRevision = controlRevision;
            state.lastMapId = mapId;
            state.lastInstanceId = instanceId;
        }
    }

#if HAVE_TORTOISEBOTS
    bool ProbeReachablePoint(Player* bot, float destX, float destY, float destZ, float& outX, float& outY, float& outZ, float& outDist)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->GetTerrain())
            return false;
        if (!std::isfinite(destX) || !std::isfinite(destY) || !std::isfinite(destZ))
            return false;

        try
        {
            PathFinder path(bot);
            AzerothFriendRoute::Filter(bot, path);
            if (!path.calculate(destX, destY, destZ, false))
                return false;

            bool const inWater = bot->IsInWater() || bot->IsUnderwater() || bot->HasMovementFlag(MOVEFLAG_SWIMMING);
            uint32 const disallowed = inWater
                ? (PATHFIND_NOPATH | PATHFIND_SHORTCUT)
                : (PATHFIND_NOPATH | PATHFIND_SHORTCUT | PATHFIND_NOT_USING_PATH);
            PathType const ptype = path.getPathType();
            if (ptype & disallowed)
                return false;

            Movement::PointsArray const& pts = path.getPath();
            if (pts.size() < 2)
                return false;

            G3D::Vector3 const& end = pts.back();
            if (!std::isfinite(end.x) || !std::isfinite(end.y) || !std::isfinite(end.z))
                return false;
            float const distFromBot = bot->GetDistance(end.x, end.y, end.z);
            if (!std::isfinite(distFromBot) || distFromBot < AzerothFriendNavHops::kMinHopProgressYards)
                return false;

            outX = end.x;
            outY = end.y;
            outZ = end.z;
            outDist = distFromBot;
            return true;
        }
        catch (std::exception const&)
        {
            return false;
        }
        catch (...)
        {
            return false;
        }
    }
#endif
}

namespace AzerothFriendNavHops
{
    void BeginWorldTick()
    {
        std::lock_guard<std::mutex> lock(s_navMutex);
        s_probesRemainingThisTick = kMaxProbesPerTick;
    }

    bool IsValidCandidateId(std::string const& candidateId)
    {
        if (candidateId.empty() || candidateId.size() > 32)
            return false;
        for (unsigned char ch : candidateId)
        {
            if (!std::isalnum(ch) && ch != '_' && ch != '-')
                return false;
        }
        return true;
    }

    void RefreshForBot(Player* bot, Player* verifiedOwner, uint32 controlRevision)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)verifiedOwner;
        (void)controlRevision;
        return;
#else
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !bot->GetMap() || !bot->GetTerrain() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported())
            return;

        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(verifiedOwner, bot, denyReason))
            return;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        uint32 const masterGuid = verifiedOwner->GetObjectGuid().GetCounter();
        uint32 const mapId = bot->GetMapId();
        uint32 const instanceId = bot->GetMap()->GetInstanceId();
        uint64 const nowMs = NowSteadyMs();

        uint32 budget = 0;
        {
            std::lock_guard<std::mutex> lock(s_navMutex);
            BotHopState& state = s_botStates[botGuid];
            ResetForContextChangeLocked(state, masterGuid, controlRevision, mapId, instanceId);
            PruneHistoryLocked(state, nowMs);
            PrunePenaltiesLocked(state, nowMs);

            bool const haveFresh = !state.history.empty() &&
                                   state.lastRefreshMs != 0 &&
                                   nowMs >= state.lastRefreshMs &&
                                   (nowMs - state.lastRefreshMs) < kRefreshIntervalMs;
            if (haveFresh || s_probesRemainingThisTick == 0)
                return;

            budget = std::min<uint32>(kMaxProbesPerBotRefresh, s_probesRemainingThisTick);
            s_probesRemainingThisTick -= budget;
            state.lastRefreshMs = nowMs;
        }

        if (budget == 0)
            return;

        float const botX = bot->GetPositionX();
        float const botY = bot->GetPositionY();
        float const botZ = bot->GetPositionZ();
        if (!std::isfinite(botX) || !std::isfinite(botY) || !std::isfinite(botZ))
            return;

        NavHopSnapshot snap;
        snap.botGuid = botGuid;
        snap.masterGuid = masterGuid;
        snap.controlRevision = controlRevision;
        snap.mapId = mapId;
        snap.instanceId = instanceId;
        snap.createdAtMs = nowMs;
        snap.expiresAtMs = nowMs + kSnapshotTtlMs;

        uint32 probesUsed = 0;
        for (size_t i = 0; i < kBearings.size() && probesUsed < budget; ++i)
        {
            BearingSpec const& b = kBearings[i];
            float const aimX = botX + std::cos(b.angleRad) * kHopDistanceYards;
            float const aimY = botY + std::sin(b.angleRad) * kHopDistanceYards;

            AutopilotRoutePoint walkable;
            bool foundWalkable = false;
            try
            {
                foundWalkable = AzerothFriendRoute::WalkableNear(bot, aimX, aimY, walkable);
            }
            catch (...)
            {
                foundWalkable = false;
            }
            if (!foundWalkable ||
                !std::isfinite(walkable.x) || !std::isfinite(walkable.y) || !std::isfinite(walkable.z))
                continue;
            if (std::fabs(walkable.z - botZ) > 15.0f)
                continue;

            ++probesUsed;
            float endX = 0.0f, endY = 0.0f, endZ = 0.0f, dist = 0.0f;
            if (!ProbeReachablePoint(bot, walkable.x, walkable.y, walkable.z, endX, endY, endZ, dist))
                continue;

            NavHopCandidate cand;
            cand.candidateId = "nav_" + std::to_string(snap.candidates.size());
            cand.direction = b.label;
            cand.sectorKey = b.label;
            cand.distance = std::round(dist * 10.0f) / 10.0f;
            cand.reachable = true;
            cand.mapId = mapId;
            cand.instanceId = instanceId;
            cand.x = endX;
            cand.y = endY;
            cand.z = endZ;
            snap.candidates.push_back(std::move(cand));
        }

        std::lock_guard<std::mutex> lock(s_navMutex);
        BotHopState& state = s_botStates[botGuid];
        // Re-check context in case it changed while probing (same thread, defensive).
        if (state.lastMasterGuid != masterGuid || state.lastControlRevision != controlRevision ||
            state.lastMapId != mapId || state.lastInstanceId != instanceId)
            return;

        PrunePenaltiesLocked(state, nowMs);
        for (NavHopCandidate& cand : snap.candidates)
        {
            uint32 const rem = RemainingPenaltyLocked(state, cand.sectorKey, nowMs);
            cand.penaltyRemainingMs = rem;
            cand.temporarilyBlocked = (rem > 0);
            cand.canMove = cand.reachable && !cand.temporarilyBlocked;
        }

        if (state.nextEpoch == 0)
            ++state.nextEpoch;
        snap.navEpoch = state.nextEpoch++;
        state.history.push_back(std::move(snap));
        PruneHistoryLocked(state, nowMs);
#endif
    }

    std::string BuildPlannerNavJson(uint32 botGuid, uint32 controlRevision, uint32 mapId, uint32 instanceId)
    {
        std::lock_guard<std::mutex> lock(s_navMutex);
        auto it = s_botStates.find(botGuid);
        if (it == s_botStates.end())
            return "{}";

        uint64 const nowMs = NowSteadyMs();
        BotHopState& state = it->second;
        PruneHistoryLocked(state, nowMs);
        PrunePenaltiesLocked(state, nowMs);

        if (state.history.empty())
            return "{}";

        NavHopSnapshot const& snap = state.history.back();
        if (snap.controlRevision != controlRevision || snap.mapId != mapId || snap.instanceId != instanceId ||
            nowMs >= snap.expiresAtMs)
            return "{}";

        uint64 const expiresInMs = snap.expiresAtMs - nowMs;
        std::ostringstream ss;
        ss << "{"
           << "\"nav_epoch\":" << snap.navEpoch << ","
           << "\"control_revision\":" << snap.controlRevision << ","
           << "\"expires_in_ms\":" << expiresInMs << ","
           << "\"candidates\":[";
        for (size_t i = 0; i < snap.candidates.size(); ++i)
        {
            NavHopCandidate const& c = snap.candidates[i];
            uint32 const rem = RemainingPenaltyLocked(state, c.sectorKey, nowMs);
            bool const blocked = (rem > 0);
            bool const canMove = c.reachable && !blocked;
            if (i > 0)
                ss << ',';
            float const safeDist = std::isfinite(c.distance) ? c.distance : 0.0f;
            ss << "{"
               << "\"candidate_id\":\"" << c.candidateId << "\","
               << "\"direction\":\"" << c.direction << "\","
               << "\"distance\":" << safeDist << ","
               << "\"reachable\":" << (c.reachable ? "true" : "false") << ","
               << "\"can_move\":" << (canMove ? "true" : "false") << ","
               << "\"temporarily_blocked\":" << (blocked ? "true" : "false") << ","
               << "\"penalty_remaining_ms\":" << rem
               << "}";
        }
        ss << "]}";
        return ss.str();
    }

    bool ResolveAndValidateForDispatch(
        Player* bot,
        Player* verifiedOwner,
        uint32 liveControlRevision,
        uint32 navEpoch,
        std::string const& candidateId,
        ResolvedHopTarget& outTarget,
        std::string& outOutcomeCode,
        std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)verifiedOwner;
        (void)liveControlRevision;
        (void)navEpoch;
        (void)candidateId;
        (void)outTarget;
        outOutcomeCode = "start_failed";
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !bot->GetMap() || !bot->GetTerrain() ||
            bot->IsTaxiFlying() || bot->IsBeingTeleported())
        {
            outOutcomeCode = "start_failed";
            outMessage = "move_hop rejected: bot is unavailable in world.";
            return false;
        }

        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(verifiedOwner, bot, denyReason))
        {
            outOutcomeCode = "hop_owner_mismatch";
            outMessage = denyReason.empty() ? "move_hop rejected: ownership verification failed." : denyReason;
            return false;
        }

        if (navEpoch == 0 || !IsValidCandidateId(candidateId))
        {
            outOutcomeCode = "rejected_invalid_params";
            outMessage = "move_hop requires positive nav_epoch and valid candidate_id.";
            return false;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        uint32 const masterGuid = verifiedOwner->GetObjectGuid().GetCounter();
        uint32 const mapId = bot->GetMapId();
        uint32 const instanceId = bot->GetMap()->GetInstanceId();
        uint64 const nowMs = NowSteadyMs();

        NavHopCandidate matched;
        bool foundEpoch = false;
        bool foundCandidate = false;
        {
            std::lock_guard<std::mutex> lock(s_navMutex);
            auto it = s_botStates.find(botGuid);
            if (it == s_botStates.end())
            {
                outOutcomeCode = "hop_unknown_epoch";
                outMessage = "move_hop rejected: no navigation candidates available for bot.";
                return false;
            }

            BotHopState& state = it->second;
            PrunePenaltiesLocked(state, nowMs);

            for (auto snapIt = state.history.rbegin(); snapIt != state.history.rend(); ++snapIt)
            {
                if (snapIt->navEpoch != navEpoch)
                    continue;
                foundEpoch = true;

                if (nowMs >= snapIt->expiresAtMs)
                {
                    outOutcomeCode = "hop_expired";
                    outMessage = "move_hop rejected: nav_epoch expired.";
                    return false;
                }
                if (snapIt->controlRevision != liveControlRevision)
                {
                    outOutcomeCode = "hop_stale_revision";
                    outMessage = "move_hop rejected: control_revision changed.";
                    return false;
                }
                if (snapIt->masterGuid != masterGuid)
                {
                    outOutcomeCode = "hop_owner_mismatch";
                    outMessage = "move_hop rejected: owner mismatch for nav_epoch.";
                    return false;
                }
                if (snapIt->mapId != mapId || snapIt->instanceId != instanceId)
                {
                    outOutcomeCode = "hop_map_mismatch";
                    outMessage = "move_hop rejected: bot changed map or instance.";
                    return false;
                }

                for (NavHopCandidate const& c : snapIt->candidates)
                {
                    if (c.candidateId == candidateId)
                    {
                        foundCandidate = true;
                        matched = c;
                        uint32 const rem = RemainingPenaltyLocked(state, c.sectorKey, nowMs);
                        if (rem > 0)
                        {
                            outOutcomeCode = "hop_penalized";
                            outMessage = "move_hop rejected: candidate direction is temporarily penalized.";
                            return false;
                        }
                        break;
                    }
                }
                break;
            }
        }

        if (!foundEpoch)
        {
            outOutcomeCode = "hop_unknown_epoch";
            outMessage = "move_hop rejected: unknown or pruned nav_epoch.";
            return false;
        }
        if (!foundCandidate || !matched.reachable)
        {
            outOutcomeCode = "hop_unknown_candidate";
            outMessage = "move_hop rejected: unknown or unreachable candidate_id.";
            return false;
        }

        // World-thread path revalidation right before dispatch.
        if (!std::isfinite(matched.x) || !std::isfinite(matched.y) || !std::isfinite(matched.z))
        {
            PenalizeSector(botGuid, matched.sectorKey, kFailPenaltyMs);
            outOutcomeCode = "hop_unreachable";
            outMessage = "move_hop rejected: candidate coordinates are not finite.";
            return false;
        }
        float const currentDist = bot->GetDistance(matched.x, matched.y, matched.z);
        if (currentDist > kHopArrivalRangeYards)
        {
            float revalX = 0.0f, revalY = 0.0f, revalZ = 0.0f, revalDist = 0.0f;
            if (!ProbeReachablePoint(bot, matched.x, matched.y, matched.z, revalX, revalY, revalZ, revalDist))
            {
                PenalizeSector(botGuid, matched.sectorKey, kFailPenaltyMs);
                outOutcomeCode = "hop_unreachable";
                outMessage = "move_hop rejected: candidate failed world-thread path revalidation.";
                return false;
            }
            matched.x = revalX;
            matched.y = revalY;
            matched.z = revalZ;
        }

        outTarget.navEpoch = navEpoch;
        outTarget.candidateId = matched.candidateId;
        outTarget.sectorKey = matched.sectorKey;
        outTarget.mapId = mapId;
        outTarget.instanceId = instanceId;
        outTarget.x = matched.x;
        outTarget.y = matched.y;
        outTarget.z = matched.z;
        outTarget.arrivalRange = kHopArrivalRangeYards;
        outOutcomeCode = "ok";
        outMessage.clear();
        return true;
#endif
    }

    void PenalizeSector(uint32 botGuid, std::string const& sectorKey, uint32 durationMs)
    {
        if (botGuid == 0 || sectorKey.empty() || durationMs == 0)
            return;
        std::lock_guard<std::mutex> lock(s_navMutex);
        PenalizeLocked(s_botStates[botGuid], sectorKey, NowSteadyMs(), durationMs);
    }

    void ClearSectorPenalty(uint32 botGuid, std::string const& sectorKey)
    {
        if (botGuid == 0 || sectorKey.empty())
            return;
        std::lock_guard<std::mutex> lock(s_navMutex);
        auto it = s_botStates.find(botGuid);
        if (it != s_botStates.end())
            it->second.sectorPenaltyExpiryMs.erase(sectorKey);
    }

    void ClearBot(uint32 botGuid)
    {
        if (botGuid == 0)
            return;
        std::lock_guard<std::mutex> lock(s_navMutex);
        s_botStates.erase(botGuid);
    }

    void ClearAll()
    {
        std::lock_guard<std::mutex> lock(s_navMutex);
        s_botStates.clear();
        s_probesRemainingThisTick = kMaxProbesPerTick;
    }
}
