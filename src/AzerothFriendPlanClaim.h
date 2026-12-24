#ifndef MOD_AZEROTH_FRIEND_PLAN_CLAIM_H
#define MOD_AZEROTH_FRIEND_PLAN_CLAIM_H

#include "AzerothFriendActionRegistry.h"
#include "Common.h"
#include "AzerothFriendCompat.h"
#include <string>

namespace AzerothFriendPlanClaimSqlDetail
{
    inline std::string BuildOwnerJsonBindingPredicate(char const* actionAlias, char const* controlAlias)
    {
        return AzerothFriendCompat::FormatMessage(
            "JSON_VALID({0}.params_json) "
            "AND JSON_TYPE(JSON_EXTRACT({0}.params_json, '$._plan_owner_guid')) IN ('INTEGER', 'UNSIGNED INTEGER') "
            "AND CAST(JSON_UNQUOTE(JSON_EXTRACT({0}.params_json, '$._plan_owner_guid')) AS UNSIGNED) = {1}.master_guid",
            actionAlias, controlAlias);
    }

    inline std::string BuildAuthorityEligibilityPredicate(char const* actionAlias, char const* controlAlias,
                                                          bool autonomyEnable, bool includeActionAllowlist)
    {
        std::string const ownerJsonPred = BuildOwnerJsonBindingPredicate(actionAlias, controlAlias);
        std::string const autoActions = includeActionAllowlist
            ? AzerothFriendCompat::FormatMessage(" AND {0}.action_type IN ({1})", actionAlias, AzerothFriendActionRegistry::QueuedSqlInList("autonomous"))
            : "";
        std::string const ownerActions = includeActionAllowlist
            ? AzerothFriendCompat::FormatMessage(" AND {0}.action_type IN ({1})", actionAlias, AzerothFriendActionRegistry::QueuedSqlInList("owner_command"))
            : "";

        std::string const ownerBranch = AzerothFriendCompat::FormatMessage(
            "({0}.authority = 'owner_command' "
            "AND {0}.origin_source_guid IS NOT NULL AND {0}.origin_source_guid > 0 "
            "AND {0}.origin_source_guid = {1}.master_guid{2})",
            actionAlias, controlAlias, ownerActions);

        if (!autonomyEnable)
            return ownerBranch;

        return AzerothFriendCompat::FormatMessage(
            "(({0}.authority = 'autonomous' AND {1}.autonomy_enabled = 1{2} AND {3}) OR {4})",
            actionAlias, controlAlias, autoActions, ownerJsonPred, ownerBranch);
    }
}

inline std::string BuildAzerothFriendPlanCleanupSql(uint32 botGuid, bool autonomyEnable = true, uint32 maxPlanSteps = 0,
                                                    bool requireBridgeEnabled = true)
{
    std::string const memberEligibility = AzerothFriendPlanClaimSqlDetail::BuildAuthorityEligibilityPredicate(
        "member", "control", autonomyEnable, true);
    std::string const maxStepsClause = (maxPlanSteps > 0)
        ? AzerothFriendCompat::FormatMessage(" OR member.total_steps > {}", maxPlanSteps)
        : "";
    std::string const bridgeClause = requireBridgeEnabled
        ? "    OR control.bridge_enabled = 0 "
        : "";

    // Multi-table self-join (no target-table subquery in WHERE) for MySQL 8 compatibility.
    // Interrupts any pending step whose control/enrollment/revision is invalid, whose plan
    // has a failed/interrupted/missing predecessor or mismatched metadata, or whose tail
    // contains an expired, out-of-bounds, unauthorized, or owner-mismatched step.
    return AzerothFriendCompat::FormatMessage(
        "UPDATE azeroth_friend_actions pending "
        "LEFT JOIN azeroth_friend_actions member "
        "  ON pending.plan_id IS NOT NULL "
        " AND pending.plan_id <> '' "
        " AND pending.control_revision IS NOT NULL "
        " AND member.bot_guid = pending.bot_guid "
        " AND member.plan_id = pending.plan_id "
        " AND member.control_revision = pending.control_revision "
        "LEFT JOIN azeroth_friend_actions prev "
        "  ON pending.step_index > 0 "
        " AND pending.plan_id IS NOT NULL "
        " AND pending.plan_id <> '' "
        " AND pending.control_revision IS NOT NULL "
        " AND prev.bot_guid = pending.bot_guid "
        " AND prev.plan_id = pending.plan_id "
        " AND prev.control_revision = pending.control_revision "
        " AND prev.total_steps = pending.total_steps "
        " AND prev.authority = pending.authority "
        " AND prev.step_index = CAST(pending.step_index AS SIGNED) - 1 "
        "LEFT JOIN azeroth_friend_bots control "
        "  ON control.bot_guid = pending.bot_guid "
        "SET pending.status = 'interrupted', "
        "    pending.failure_reason = 'Plan expired, superseded, or unsupported', "
        "    pending.completed_at = NOW() "
        "WHERE pending.bot_guid = {0} "
        "  AND pending.status = 'pending' "
        "  AND ("
        "       control.bot_guid IS NULL "
        "    OR control.enabled = 0 "
        "{3}"
        "    OR control.master_guid IS NULL "
        "    OR control.master_guid = 0 "
        "    OR pending.plan_id IS NULL "
        "    OR pending.plan_id = '' "
        "    OR pending.control_revision IS NULL "
        "    OR pending.control_revision <> control.control_revision "
        "    OR pending.total_steps = 0 "
        "    OR pending.step_index >= pending.total_steps "
        "    OR (pending.step_index > 0 AND (prev.id IS NULL OR prev.status NOT IN ('pending','in_progress','completed'))) "
        "    OR member.id IS NULL "
        "    OR member.total_steps <> pending.total_steps "
        "    OR member.authority <> pending.authority "
        "    OR member.status IN ('failed','interrupted') "
        "    OR (member.status = 'pending' AND ("
        "          (member.expires_at IS NOT NULL AND member.expires_at <= NOW()) "
        "       OR member.total_steps = 0 "
        "       OR member.step_index >= member.total_steps"
        "{1} "
        "       OR NOT {2}"
        "       ))"
        "  )",
        botGuid, maxStepsClause, memberEligibility, bridgeClause);
}

inline std::string BuildAzerothFriendPlanClaimSql(std::string const& escapedToken, uint32 botGuid,
                                                  bool autonomyEnable = true, uint32 maxPlanSteps = 0,
                                                  bool requireBridgeEnabled = true)
{
    std::string const candidateEligibility = AzerothFriendPlanClaimSqlDetail::BuildAuthorityEligibilityPredicate(
        "p", "b", autonomyEnable, true);
    std::string const outerEligibility = AzerothFriendPlanClaimSqlDetail::BuildAuthorityEligibilityPredicate(
        "a", "control", autonomyEnable, false);
    std::string const maxStepsClause = (maxPlanSteps > 0)
        ? AzerothFriendCompat::FormatMessage("AND p.total_steps <= {} ", maxPlanSteps)
        : "";
    std::string const innerBridgeClause = requireBridgeEnabled
        ? "    AND b.bridge_enabled = 1 "
        : "";
    std::string const outerBridgeClause = requireBridgeEnabled
        ? "  AND control.bridge_enabled = 1 "
        : "";

    // The ORDER BY + LIMIT 1 materializes the derived table `candidate` in MySQL 8
    // (preventing Error 1093). The outer UPDATE claims only while the row is still
    // pending and its persistent control/enrollment/revision/owner record still agrees.
    return AzerothFriendCompat::FormatMessage(
        "UPDATE azeroth_friend_actions a "
        "JOIN ("
        "  SELECT p.id "
        "  FROM azeroth_friend_actions p "
        "  JOIN azeroth_friend_bots b ON b.bot_guid = p.bot_guid "
        "  WHERE p.bot_guid = {0} "
        "    AND p.status = 'pending' "
        "    AND (p.expires_at IS NULL OR p.expires_at > NOW()) "
        "    AND b.enabled = 1 "
        "{5}"
        "    AND b.master_guid IS NOT NULL "
        "    AND b.master_guid > 0 "
        "    AND p.control_revision IS NOT NULL "
        "    AND p.control_revision = b.control_revision "
        "    AND p.plan_id IS NOT NULL "
        "    AND p.plan_id <> '' "
        "    AND p.total_steps > 0 "
        "    AND p.step_index < p.total_steps "
        "    {2}"
        "    AND {3} "
        "    AND NOT EXISTS ("
        "      SELECT 1 FROM azeroth_friend_actions running "
        "      WHERE running.bot_guid = p.bot_guid "
        "        AND running.status = 'in_progress'"
        "    ) "
        "    AND ("
        "      p.step_index = 0 "
        "      OR ("
        "        SELECT COUNT(DISTINCT predecessor.step_index) "
        "        FROM azeroth_friend_actions predecessor "
        "        WHERE predecessor.bot_guid = p.bot_guid "
        "          AND predecessor.status = 'completed' "
        "          AND predecessor.plan_id = p.plan_id "
        "          AND predecessor.control_revision = p.control_revision "
        "          AND predecessor.total_steps = p.total_steps "
        "          AND predecessor.authority = p.authority "
        "          AND predecessor.step_index < p.step_index "
        "          AND predecessor.id < p.id "
        "      ) = p.step_index"
        "    ) "
        "  ORDER BY p.id ASC "
        "  LIMIT 1"
        ") candidate ON candidate.id = a.id "
        "JOIN azeroth_friend_bots control ON control.bot_guid = a.bot_guid "
        "SET a.status = 'in_progress', "
        "    a.claim_token = '{1}', "
        "    a.claimed_at = NOW(), "
        "    a.started_at = NOW() "
        "WHERE a.status = 'pending' "
        "  AND (a.expires_at IS NULL OR a.expires_at > NOW()) "
        "  AND control.enabled = 1 "
        "{6}"
        "  AND control.master_guid IS NOT NULL "
        "  AND control.master_guid > 0 "
        "  AND a.control_revision IS NOT NULL "
        "  AND control.control_revision = a.control_revision "
        "  AND a.plan_id IS NOT NULL "
        "  AND a.plan_id <> '' "
        "  AND {4}",
        botGuid, escapedToken, maxStepsClause, candidateEligibility, outerEligibility, innerBridgeClause, outerBridgeClause);
}

#endif
