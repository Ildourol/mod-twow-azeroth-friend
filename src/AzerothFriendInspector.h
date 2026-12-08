#ifndef MOD_AZEROTH_FRIEND_INSPECTOR_H
#define MOD_AZEROTH_FRIEND_INSPECTOR_H

#include "Common.h"
#include <cstdint>
#include <string>
#include <vector>

class Player;

namespace AzerothFriendInspector
{
    constexpr uint32 kDefaultBagPageSize = 16;
    constexpr uint32 kMaxBagPageSize = 24;
    constexpr uint32 kMaxBagContainerSlots = 36;
    constexpr uint32 kMaxPlannerEvents = 16;

    // Classify an AFActionLifecycleEvent into:
    // "requested", "rejected", "dispatched", "completed", "failed", "interrupted", or "other".
    std::string ClassifyLifecycleStage(std::string const& kind,
                                       std::string const& outcomeCode,
                                       std::string const& detail);

    // AF-B02: Build human-readable planner diagnostics & recent action results lines
    // for an owner-verified companion. Never exposes secrets (no URLs, keys, or raw prompts).
    bool BuildPlannerDiagnosticsLines(Player* viewer, Player* bot,
                                      std::vector<std::string>& outLines,
                                      std::string& denyReason);

    // AF-B02: Broadcast structured [FRIEND_PLANNER_DIAG] telemetry via [AF1] to an owner-verified viewer.
    bool BroadcastPlannerDiagnostics(Player* bot, Player* targetPlayer, std::string& denyReason);

    // AF-B03: Build human-readable read-only equipped gear lines (19 slots) for an owner-verified companion.
    bool BuildGearLines(Player* viewer, Player* bot,
                        std::vector<std::string>& outLines,
                        std::string& denyReason);

    // AF-B03: Broadcast structured [FRIEND_GEAR] telemetry via [AF1] to an owner-verified viewer.
    bool BroadcastGearTelemetry(Player* bot, Player* targetPlayer, std::string& denyReason);

    // Compare usable bag items to equipped gear on the world thread.
    std::vector<std::string> CollectBagUpgradeSummary(Player* bot);

    // AF-B03: Build human-readable read-only paginated bag lines for an owner-verified companion.
    bool BuildBagPageLines(Player* viewer, Player* bot,
                           uint32 requestedPage, uint32 requestedPageSize,
                           std::vector<std::string>& outLines,
                           std::string& denyReason);

    // AF-B03: Broadcast structured [FRIEND_BAGS] telemetry via [AF1] to an owner-verified viewer.
    bool BroadcastBagsTelemetry(Player* bot, Player* targetPlayer,
                                uint32 requestedPage, uint32 requestedPageSize,
                                std::string& denyReason);

    // Build human-readable craftable recipes & active craft lines for an owner-verified companion.
    bool BuildCraftLines(Player* viewer, Player* bot,
                         std::vector<std::string>& outLines,
                         std::string& denyReason);

    // Broadcast structured [FRIEND_CRAFT] telemetry via [AF1] to an owner-verified viewer.
    bool BroadcastCraftTelemetry(Player* bot, Player* targetPlayer, std::string& denyReason);

    // Build human-readable class choices, blessing orders, and totem presets for an owner-verified companion.
    bool BuildChoicesLines(Player* viewer, Player* bot,
                           std::vector<std::string>& outLines,
                           std::string& denyReason);

    // Broadcast structured [FRIEND_CHOICES] telemetry via [AF1] to an owner-verified viewer.
    bool BroadcastChoicesTelemetry(Player* bot, Player* targetPlayer, std::string& denyReason);
}

#endif // MOD_AZEROTH_FRIEND_INSPECTOR_H
