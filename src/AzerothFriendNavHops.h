#ifndef MOD_AZEROTH_FRIEND_NAV_HOPS_H
#define MOD_AZEROTH_FRIEND_NAV_HOPS_H

#include "Common.h"
#include <cstdint>
#include <string>
#include <vector>

class Player;

namespace AzerothFriendNavHops
{
    constexpr uint32 kMaxProbesPerTick = 8;
    constexpr uint32 kMaxProbesPerBotRefresh = 6;
    constexpr float kHopDistanceYards = 20.0f;
    constexpr float kHopArrivalRangeYards = 2.5f;
    constexpr float kMinHopProgressYards = 4.0f;
    constexpr uint64 kSnapshotTtlMs = 15000;
    constexpr uint64 kRefreshIntervalMs = 2000;
    constexpr uint32 kFailPenaltyMs = 15000;
    constexpr uint32 kMaxPenaltyMs = 45000;
    constexpr size_t kMaxEpochHistory = 4;
    constexpr size_t kMaxPenaltyEntries = 32;

    struct NavHopCandidate
    {
        std::string candidateId;
        std::string direction;
        std::string sectorKey;
        float distance = 0.0f;
        bool reachable = false;
        bool canMove = false;
        bool temporarilyBlocked = false;
        uint32 penaltyRemainingMs = 0;

        // Internal-only coordinates (never serialized to planner JSON).
        uint32 mapId = 0;
        uint32 instanceId = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    struct NavHopSnapshot
    {
        uint32 navEpoch = 0;
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 controlRevision = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint64 createdAtMs = 0;
        uint64 expiresAtMs = 0;
        std::vector<NavHopCandidate> candidates;
    };

    struct ResolvedHopTarget
    {
        uint32 navEpoch = 0;
        std::string candidateId;
        std::string sectorKey;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float arrivalRange = kHopArrivalRangeYards;
    };

    // Called once per world update tick to reset the global per-tick PathFinder probe budget.
    void BeginWorldTick();

    // Generate or refresh bounded reachable navigation candidates for an owned bot on the world thread.
    // Respects the per-tick and per-bot probe budgets and invalidates stale revisions/maps/owners.
    void RefreshForBot(Player* bot, Player* verifiedOwner, uint32 controlRevision);

    // Build planner-safe JSON (opaque candidate_id, nav_epoch, direction, distance, feasibility; no raw XYZ).
    // Returns "{}" if no valid, non-expired snapshot matches the bot's current revision/map/instance.
    std::string BuildPlannerNavJson(uint32 botGuid, uint32 controlRevision, uint32 mapId, uint32 instanceId);

    // Validate candidate_id format (non-empty, <= 32 chars, [A-Za-z0-9_-]).
    bool IsValidCandidateId(std::string const& candidateId);

    // Resolve and revalidate a candidate on the world thread before dispatch (owner/map/instance/revision/TTL/PathFinder).
    bool ResolveAndValidateForDispatch(
        Player* bot,
        Player* verifiedOwner,
        uint32 liveControlRevision,
        uint32 navEpoch,
        std::string const& candidateId,
        ResolvedHopTarget& outTarget,
        std::string& outOutcomeCode,
        std::string& outMessage);

    // Record a short-lived penalty on a failed/stalled/timed-out hop sector.
    void PenalizeSector(uint32 botGuid, std::string const& sectorKey, uint32 durationMs = kFailPenaltyMs);

    // Clear penalty on successful arrival.
    void ClearSectorPenalty(uint32 botGuid, std::string const& sectorKey);

    // Clear all cached candidates and penalties for a bot (logout, delete, unenroll, ownership change).
    void ClearBot(uint32 botGuid);

    // Clear all state on module shutdown.
    void ClearAll();
}

#endif // MOD_AZEROTH_FRIEND_NAV_HOPS_H
