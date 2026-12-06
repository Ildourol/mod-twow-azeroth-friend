#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendPlanClaim.h"
#include "AzerothFriendPlanSteps.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "Database/DatabaseEnv.h"
#include "Database/DatabaseImpl.h"
#include "Database/SqlOperations.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "ObjectAccessor.h"
#include "World.h"
#include <algorithm>

#include <cctype>
#include <cmath>
#include <ctime>
#include <limits>
#include <memory>
#include <random>
#include <regex>

namespace
{
#if HAVE_TORTOISEBOTS
    std::string ExtractJsonString(std::string const& json, std::string const& key)
    {
        std::regex pattern("\"" + key + "\"\\s*:\\s*\"([^\"]*)\"");
        std::smatch match;
        if (std::regex_search(json, match, pattern) && match.size() > 1)
            return match[1].str();
        return "";
    }

    bool TryExtractJsonFiniteFloat(std::string const& json, std::string const& key, float& outVal, bool& outPresent)
    {
        outPresent = false;
        std::regex keyPattern("\"" + key + "\"\\s*:\\s*");
        std::smatch keyMatch;
        if (!std::regex_search(json, keyMatch, keyPattern))
            return true;

        outPresent = true;
        auto it = keyMatch.suffix().first;
        auto const end = json.end();
        while (it != end && std::isspace(static_cast<unsigned char>(*it)))
            ++it;
        if (it == end)
            return false;

        auto const tokStart = it;
        while (it != end && *it != ',' && *it != '}' && *it != ']' &&
               !std::isspace(static_cast<unsigned char>(*it)))
        {
            ++it;
        }

        auto delimIt = it;
        while (delimIt != end && std::isspace(static_cast<unsigned char>(*delimIt)))
            ++delimIt;
        if (delimIt != end && *delimIt != ',' && *delimIt != '}' && *delimIt != ']')
            return false;

        std::string const token(tokStart, it);
        if (token.empty() || token.front() == '"' || token.front() == '\'')
            return false;
        if (token.size() >= 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X'))
            return false;
        for (unsigned char ch : token)
        {
            if (!std::isdigit(ch) && ch != '+' && ch != '-' && ch != '.' && ch != 'e' && ch != 'E')
                return false;
        }

        try
        {
            size_t pos = 0;
            float const val = std::stof(token, &pos);
            if (pos != token.size() || !std::isfinite(val))
                return false;
            outVal = val;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool TryExtractJsonBool(std::string const& json, std::string const& key, bool& outVal, bool& outPresent)
    {
        outPresent = false;
        std::regex keyPattern("\"" + key + "\"\\s*:\\s*");
        std::smatch keyMatch;
        if (!std::regex_search(json, keyMatch, keyPattern))
            return true;

        outPresent = true;
        auto it = keyMatch.suffix().first;
        auto const end = json.end();
        while (it != end && std::isspace(static_cast<unsigned char>(*it)))
            ++it;
        if (it == end)
            return false;

        auto const tokStart = it;
        while (it != end && *it != ',' && *it != '}' && *it != ']' &&
               !std::isspace(static_cast<unsigned char>(*it)))
        {
            ++it;
        }

        auto delimIt = it;
        while (delimIt != end && std::isspace(static_cast<unsigned char>(*delimIt)))
            ++delimIt;
        if (delimIt != end && *delimIt != ',' && *delimIt != '}' && *delimIt != ']')
            return false;

        std::string const token(tokStart, it);
        if (token == "true")
        {
            outVal = true;
            return true;
        }
        if (token == "false")
        {
            outVal = false;
            return true;
        }
        return false;
    }
#endif

    bool TryExtractJsonUint(std::string const& json, std::string const& key, uint32& outVal, bool& outPresent)
    {
        outPresent = false;
        std::regex keyPattern("\"" + key + "\"\\s*:\\s*");
        std::smatch keyMatch;
        if (!std::regex_search(json, keyMatch, keyPattern))
            return true;

        outPresent = true;
        auto it = keyMatch.suffix().first;
        auto const end = json.end();
        while (it != end && std::isspace(static_cast<unsigned char>(*it)))
            ++it;
        if (it == end)
            return false;

        auto const tokStart = it;
        while (it != end && *it != ',' && *it != '}' && *it != ']' &&
               !std::isspace(static_cast<unsigned char>(*it)))
        {
            ++it;
        }

        auto delimIt = it;
        while (delimIt != end && std::isspace(static_cast<unsigned char>(*delimIt)))
            ++delimIt;
        if (delimIt != end && *delimIt != ',' && *delimIt != '}' && *delimIt != ']')
            return false;

        std::string const token(tokStart, it);
        if (token.empty())
            return false;
        for (unsigned char ch : token)
        {
            if (!std::isdigit(ch))
                return false;
        }

        try
        {
            size_t pos = 0;
            unsigned long long const parsed = std::stoull(token, &pos, 10);
            if (pos != token.size() || parsed > std::numeric_limits<uint32>::max())
                return false;
            outVal = static_cast<uint32>(parsed);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }



    std::string EscapeJson(std::string const& input)
    {
        std::string out;
        out.reserve(input.size());
        for (unsigned char ch : input)
        {
            switch (ch)
            {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (ch >= 0x20)
                        out += static_cast<char>(ch);
                    break;
            }
        }
        return out;
    }

    bool IsAllowedQueuedAction(std::string const& actionType, std::string const& authority)
    {
        return AzerothFriendActionRegistry::IsQueuedSupported(actionType, authority);
    }

    constexpr size_t kMaxBotLifecycleEvents = 128;
    constexpr size_t kMaxEventDetailChars = 250;

    bool ValidateQueuedStepContext(uint32 botGuid, std::string const& actionType,
                                   std::string const& authority, uint32 originSourceGuid,
                                   uint32 controlRevision, Player*& outBot, Player*& outIssuer,
                                   AzerothFriend::BotControlRecord& outControl,
                                   std::string& outReason, std::string& outOutcomeCode)
    {
        outBot = nullptr;
        outIssuer = nullptr;

        if (!AzerothFriendActionDispatcher::IsActionQueueEligible())
        {
            outOutcomeCode = "rejected_queue_disabled";
            outReason = "Action queue disabled or unavailable.";
            return false;
        }

        if (authority != "owner_command" && authority != "autonomous")
        {
            outOutcomeCode = "rejected_authority";
            outReason = "Rejected: unsupported action authority.";
            return false;
        }

        if (!IsAllowedQueuedAction(actionType, authority))
        {
            outOutcomeCode = (authority == "autonomous" && AzerothFriendActionRegistry::FindQueued(actionType))
                ? "rejected_authority"
                : "rejected_allowlist";
            outReason = "Rejected: action is outside verified queue allowlist or authority.";
            return false;
        }

        if (!sAFLiveState || !sAFLiveState->GetBotControl(botGuid, outControl) ||
            !outControl.enabled || (!sAzerothFriendConfig->nativeModeEnable && !outControl.bridgeEnabled))
        {
            outOutcomeCode = "rejected_bridge_disabled";
            outReason = sAzerothFriendConfig->nativeModeEnable
                ? "Rejected: bot control is disabled or unavailable."
                : "Rejected: bot bridge control is disabled or unavailable.";
            return false;
        }

        if (outControl.masterGuid == 0 ||
            (authority == "owner_command" && outControl.masterGuid != originSourceGuid))
        {
            outOutcomeCode = "rejected_owner_mismatch";
            outReason = "Rejected: owner mismatch against live BotControlRecord.";
            return false;
        }

        if (outControl.controlRevision != controlRevision)
        {
            outOutcomeCode = "rejected_stale_revision";
            outReason = "Rejected: stale control_revision against live BotControlRecord.";
            return false;
        }

        if (authority == "autonomous" &&
            (!sAzerothFriendConfig->autonomyEnable || !outControl.autonomyEnabled))
        {
            outOutcomeCode = "rejected_autonomy_disabled";
            outReason = "Rejected: bot autonomy is disabled.";
            return false;
        }

        outBot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid));
        outIssuer = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, outControl.masterGuid));
        if (!outBot || !outBot->IsInWorld() || !outIssuer || !outIssuer->IsInWorld())
        {
            outOutcomeCode = "rejected_not_in_world";
            outReason = "Rejected: bot or issuing owner is not in world.";
            return false;
        }

        if (AzerothFriendBotController::IsBotClaimed(outBot))
        {
            outOutcomeCode = "rejected_bot_claimed";
            outReason = "Rejected: bot is currently claimed by owner.";
            return false;
        }

        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(outIssuer, outBot, denyReason))
        {
            outOutcomeCode = "rejected_ownership";
            outReason = denyReason.empty() ? "Rejected: ownership verification failed." : denyReason;
            return false;
        }

        if (!AzerothFriendActionRegistry::IsCurated(actionType) ||
            !AzerothFriendActionRegistry::IsAuthorized(actionType, authority, originSourceGuid, outControl.masterGuid) ||
            AzerothFriendPlayerbotActions::IsDeniedAction(actionType))
        {
            outOutcomeCode = "rejected_authority";
            outReason = "Rejected: action authorization or denylist check failed.";
            return false;
        }

        outOutcomeCode = "ok";
        return true;
    }

    void WriteTokenGuardedStatus(uint64 actionId, std::string const& claimToken, char const* status,
                                 std::string const& actionType, std::string const& outcomeCode,
                                 std::string const& detail)
    {
        std::string escapedToken = claimToken;
        CharacterDatabase.escape_string(escapedToken);

        bool const isCompleted = (std::string(status) == "completed");
        std::string const code = outcomeCode.empty() ? (isCompleted ? "ok" : status) : outcomeCode;
        std::string escapedResult = fmt::format(
            "{{\"ok\":{},\"verified\":{},\"action\":\"{}\",\"outcome_code\":\"{}\",\"message\":\"{}\"}}",
            isCompleted ? "true" : "false", (isCompleted && code == "ok") ? "true" : "false",
            EscapeJson(actionType), EscapeJson(code), EscapeJson(detail));
        CharacterDatabase.escape_string(escapedResult);

        std::string sql;
        if (isCompleted)
        {
            sql = fmt::format(
                "UPDATE azeroth_friend_actions "
                "SET status = 'completed', result_json = '{}', completed_at = NOW() "
                "WHERE id = {} AND status = 'in_progress' AND claim_token = '{}'",
                escapedResult, actionId, escapedToken);
        }
        else
        {
            std::string escapedReason = detail.substr(0, kMaxEventDetailChars);
            CharacterDatabase.escape_string(escapedReason);
            sql = fmt::format(
                "UPDATE azeroth_friend_actions current_step "
                "LEFT JOIN azeroth_friend_actions tail ON tail.bot_guid = current_step.bot_guid "
                "AND tail.plan_id = current_step.plan_id AND tail.control_revision = current_step.control_revision "
                "AND tail.step_index > current_step.step_index AND tail.status = 'pending' "
                "SET current_step.status = '{}', current_step.failure_reason = '{}', current_step.result_json = '{}', current_step.completed_at = NOW(), "
                "tail.status = 'interrupted', tail.failure_reason = 'Previous step did not complete', tail.completed_at = NOW() "
                "WHERE current_step.id = {} AND current_step.status = 'in_progress' AND current_step.claim_token = '{}'",
                status, escapedReason, escapedResult, actionId, escapedToken);
        }

        CharacterDatabase.Execute(sql.c_str());
    }

    void WriteTokenGuardedOutcome(uint64 actionId, std::string const& claimToken, bool ok,
                                  std::string const& actionType, std::string const& outcomeCode,
                                  std::string const& detail)
    {
        WriteTokenGuardedStatus(actionId, claimToken, ok ? "completed" : "failed", actionType, outcomeCode, detail);
    }
}

bool AzerothFriendActionDispatcher::IsActionQueueEligible()
{
    return AzerothFriendBotAdapter::IsBotSupportCompiled() &&
           sAzerothFriendConfig->enable &&
           sAzerothFriendConfig->botControlEnable &&
           sAzerothFriendConfig->botApiEnable &&
           sAzerothFriendConfig->botApiOwnerTierEnable &&
           sAzerothFriendConfig->actionQueueEnable;
}

AzerothFriendActionDispatcher* AzerothFriendActionDispatcher::instance()
{
    static AzerothFriendActionDispatcher inst;
    return &inst;
}

void AzerothFriendActionDispatcher::Initialize()
{
    std::random_device rd;
    uint64 const hi = static_cast<uint64>(rd());
    uint64 const lo = static_cast<uint64>(rd());
    _bootNonce = (hi << 32) ^ lo ^ static_cast<uint64>(std::time(nullptr));
    if (_bootNonce == 0)
        _bootNonce = 1;

    ++_generation;
    _pollTimer = 0;
    _pendingClaims.clear();
    {
        std::lock_guard<std::mutex> lock(_eventsMutex);
        _botEvents.clear();
    }
    _initialized = true;

    if (IsActionQueueEligible())
    {
        // Never replay leftover in_progress rows from a prior crash/restart.
        // Limited to eligible tokened rows; assumes a single worldserver process owns this character DB.
        std::string const cleanupSql = fmt::format(
            "UPDATE azeroth_friend_actions current_step "
            "LEFT JOIN azeroth_friend_actions tail ON tail.bot_guid = current_step.bot_guid "
            "AND tail.plan_id = current_step.plan_id AND tail.control_revision = current_step.control_revision "
            "AND tail.step_index > current_step.step_index AND tail.status = 'pending' "
            "SET current_step.status = 'interrupted', "
            "    current_step.failure_reason = 'module restart while step in progress', "
            "    current_step.completed_at = NOW(), "
            "    tail.status = 'interrupted', tail.failure_reason = 'Previous step interrupted by restart', tail.completed_at = NOW() "
            "WHERE current_step.status = 'in_progress' "
            "  AND current_step.claim_token IS NOT NULL "
            "  AND current_step.authority IN ('owner_command', 'autonomous') "
            "  AND current_step.action_type IN ({})",
            AzerothFriendActionRegistry::QueuedSqlInList("all"));
        CharacterDatabase.Execute(cleanupSql.c_str());
    }
}

void AzerothFriendActionDispatcher::Shutdown()
{
    ++_generation;
    // Keep _pendingClaims intact so in-flight DelayQueryHolderUnsafe callbacks that
    // already claimed a row before Shutdown() can still record a token-guarded 'interrupted'.
    InterruptAllActiveActions("Module shutdown while step in progress.");
    _unreachableCorpses.clear();
    {
        std::lock_guard<std::mutex> lock(_eventsMutex);
        _botEvents.clear();
    }
    AzerothFriendAiControl::ReleaseAll();
    _initialized = false;
}

void AzerothFriendActionDispatcher::Update(uint32 diff)
{
    if (!_initialized)
        return;

    if (!sAzerothFriendConfig->enable)
    {
        if (!_activeActions.empty())
            InterruptAllActiveActions("Module disabled while step in progress.");
        return;
    }

    _updateTimer += diff;
    if (_updateTimer >= sAzerothFriendConfig->tickIntervalMs)
    {
        _updateTimer = 0;

        AzerothFriendAiControl::ReleaseExpired();

        time_t const now = sWorld.GetGameTime();
        for (auto it = _unreachableCorpses.begin(); it != _unreachableCorpses.end();)
        {
            if (now >= it->second)
                it = _unreachableCorpses.erase(it);
            else
                ++it;
        }

        if (!_activeActions.empty())
            TickActiveActions();
    }

    if (IsActionQueueEligible())
        PollActionQueue(diff);
}

void AzerothFriendActionDispatcher::InterruptAllActiveActions(std::string const& reason)
{
    std::string const detail = reason.empty() ? "Step interrupted." : reason;
    for (auto& kv : _activeActions)
    {
        uint32 const botGuid = kv.first;
        BotActiveAction const& active = kv.second;
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
        {
            CancelAzerothFriendPlanStep(bot, active);
            AzerothFriendAiControl::Release(bot, detail);
        }
        if (!active.claimToken.empty())
        {
            WriteTokenGuardedStatus(active.actionId, active.claimToken, "interrupted",
                                    active.actionType, "interrupted_shutdown", detail);
        }
        RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                             active.totalSteps, active.actionType, active.authority,
                             active.controlRevision, "plan_interrupted",
                             "interrupted_shutdown", detail);
    }
    _activeActions.clear();
}

void AzerothFriendActionDispatcher::TickActiveActions()
{
    if (!IsActionQueueEligible())
    {
        InterruptAllActiveActions("Action queue disabled while step in progress.");
        return;
    }

    time_t const now = sWorld.GetGameTime();
    for (auto it = _activeActions.begin(); it != _activeActions.end();)
    {
        uint32 const botGuid = it->first;
        BotActiveAction const& active = it->second;

        if (active.generation != _generation)
        {
            std::string const detail = "Dispatcher generation changed while step in progress.";
            if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            {
                CancelAzerothFriendPlanStep(bot, active);
                if (active.leased)
                    AzerothFriendAiControl::Release(bot, detail);
            }
            if (!active.claimToken.empty())
            {
                WriteTokenGuardedStatus(active.actionId, active.claimToken, "interrupted",
                                        active.actionType, "interrupted_shutdown", detail);
            }
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_interrupted",
                                 "interrupted_shutdown", detail);
            it = _activeActions.erase(it);
            continue;
        }

        Player* bot = nullptr;
        Player* issuer = nullptr;
        AzerothFriend::BotControlRecord liveControl;
        std::string denyReason;
        std::string outcomeCode;
        if (!ValidateQueuedStepContext(botGuid, active.actionType, active.authority,
                                       active.originSourceGuid, active.controlRevision,
                                       bot, issuer, liveControl, denyReason, outcomeCode))
        {
            if (Player* staleBot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            {
                CancelAzerothFriendPlanStep(staleBot, active);
                if (active.leased)
                    AzerothFriendAiControl::Release(staleBot, denyReason);
            }
            if (!active.claimToken.empty())
            {
                WriteTokenGuardedStatus(active.actionId, active.claimToken, "interrupted",
                                        active.actionType, "interrupted_revalidation", denyReason);
            }
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_interrupted",
                                 "interrupted_revalidation", denyReason);
            it = _activeActions.erase(it);
            continue;
        }

        if (bot->GetMapId() != active.mapId)
        {
            std::string const detail = "Bot changed map while step in progress.";
            CancelAzerothFriendPlanStep(bot, active);
            if (active.leased)
                AzerothFriendAiControl::Release(bot, detail);
            if (!active.claimToken.empty())
            {
                WriteTokenGuardedStatus(active.actionId, active.claimToken, "interrupted",
                                        active.actionType, "interrupted_map_change", detail);
            }
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_interrupted",
                                 "interrupted_map_change", detail);
            it = _activeActions.erase(it);
            continue;
        }

        if (active.expiresAt > 0 && now >= active.expiresAt)
        {
            std::string const detail = "Step expired while in progress.";
            CancelAzerothFriendPlanStep(bot, active);
            if (active.leased)
                AzerothFriendAiControl::Release(bot, detail);
            if (!active.claimToken.empty())
            {
                WriteTokenGuardedStatus(active.actionId, active.claimToken, "interrupted",
                                        active.actionType, "interrupted_expired", detail);
            }
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_interrupted",
                                 "interrupted_expired", detail);
            AzerothFriendShared::RecordDiagnostic("warn", "action_dispatch", botGuid,
                                                  fmt::format("{}: {}", active.actionType, detail));
            it = _activeActions.erase(it);
            continue;
        }

        std::string stepMessage;
        AFQueuedStepResult const res = ObserveAzerothFriendPlanStep(bot, active, stepMessage);
        if (res == AFQueuedStepResult::Succeeded)
        {
            if (active.leased)
                AzerothFriendAiControl::Release(bot, "Step completed.");
            std::string const msg = stepMessage.empty() ? (active.actionType + " completed.") : stepMessage;
            WriteTokenGuardedOutcome(active.actionId, active.claimToken, true, active.actionType, "ok", msg);
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_step_completed", "ok", msg);
            if (sAFLiveState)
                sAFLiveState->SetLastAction(botGuid, msg);
            it = _activeActions.erase(it);
            continue;
        }

        if (res == AFQueuedStepResult::Failed)
        {
            CancelAzerothFriendPlanStep(bot, active);
            if (active.leased)
                AzerothFriendAiControl::Release(bot, "Step failed.");
            std::string const msg = stepMessage.empty() ? (active.actionType + " failed.") : stepMessage;
            std::string const failCode = active.outcomeCode.empty() ? "step_failed" : active.outcomeCode;
            WriteTokenGuardedOutcome(active.actionId, active.claimToken, false, active.actionType, failCode, msg);
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_step_failed", failCode, msg);
            AzerothFriendShared::RecordDiagnostic("warn", "action_dispatch", botGuid,
                                                  fmt::format("{}: {} ({})", active.actionType, msg, failCode));
            it = _activeActions.erase(it);
            continue;
        }

        if (active.kind != AFStepKind::Wait && active.deadline > 0 && now >= active.deadline)
        {
            std::string const msg = active.actionType + " timed out.";
            CancelAzerothFriendPlanStep(bot, active);
            if (active.leased)
                AzerothFriendAiControl::Release(bot, "Step timed out.");
            WriteTokenGuardedOutcome(active.actionId, active.claimToken, false, active.actionType, "timeout", msg);
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_step_failed", "timeout", msg);
            AzerothFriendShared::RecordDiagnostic("warn", "action_dispatch", botGuid,
                                                  fmt::format("{}: {}", active.actionType, msg));
            it = _activeActions.erase(it);
            continue;
        }

        ++it;
    }
}

void AzerothFriendActionDispatcher::PollActionQueue(uint32 diff)
{
    if (!IsActionQueueEligible())
        return;

    _pollTimer += diff;
    if (_pollTimer < sAzerothFriendConfig->actionQueuePollMs)
        return;
    _pollTimer = 0;

    if (!sAFLiveState)
        return;

    if (_pendingClaims.size() + _activeActions.size() >= sAzerothFriendConfig->actionQueueMaxInFlight)
        return;

    auto bots = sAFLiveState->GetControlledBots();
    std::sort(bots.begin(), bots.end(), [](auto const& left, auto const& right) {
        return left.botGuid < right.botGuid;
    });
    auto const next = std::upper_bound(bots.begin(), bots.end(), _lastPolledBotGuid,
        [](uint32 guid, auto const& record) { return guid < record.botGuid; });
    std::rotate(bots.begin(), next, bots.end());

    for (auto const& rec : bots)
    {
        if (_pendingClaims.size() + _activeActions.size() >= sAzerothFriendConfig->actionQueueMaxInFlight)
            break;

        // Resume after the last examined companion when this poll fills the available slots.
        _lastPolledBotGuid = rec.botGuid;

        if (!rec.enabled || (!sAzerothFriendConfig->nativeModeEnable && !rec.bridgeEnabled) || rec.masterGuid == 0)
            continue;

        if (_pendingClaims.find(rec.botGuid) != _pendingClaims.end() ||
            _activeActions.find(rec.botGuid) != _activeActions.end())
            continue;

        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.botGuid));
        if (!bot || !bot->IsInWorld())
            continue;

        if (AzerothFriendBotController::IsBotClaimed(bot))
            continue;

        std::string const claimToken = fmt::format("{:016x}-{}-{}", _bootNonce, rec.botGuid, ++_claimSeq);
        std::string escapedToken = claimToken;
        CharacterDatabase.escape_string(escapedToken);

        bool const requireBridge = !sAzerothFriendConfig->nativeModeEnable;
        std::string const cleanupSql = BuildAzerothFriendPlanCleanupSql(
            rec.botGuid, sAzerothFriendConfig->autonomyEnable,
            sAzerothFriendConfig->multiActionPlanMaxSteps, requireBridge);
        std::string const updateSql = BuildAzerothFriendPlanClaimSql(
            escapedToken, rec.botGuid, sAzerothFriendConfig->autonomyEnable,
            sAzerothFriendConfig->multiActionPlanMaxSteps, requireBridge);

        std::string const selectSql = fmt::format(
            "SELECT id, plan_id, step_index, total_steps, action_type, params_json, "
            "       control_revision, authority, origin_event_id, origin_source_guid, "
            "       COALESCE(UNIX_TIMESTAMP(expires_at), 0) "
            "FROM azeroth_friend_actions "
            "WHERE bot_guid = {} "
            "  AND status = 'in_progress' "
            "  AND claim_token = '{}' "
            "LIMIT 1",
            rec.botGuid, escapedToken);

        SqlQueryHolder* holder = new SqlQueryHolder(rec.botGuid);
        holder->SetSize(3);
        if (!holder->SetQuery(0, cleanupSql.c_str()) ||
            !holder->SetQuery(1, updateSql.c_str()) ||
            !holder->SetQuery(2, selectSql.c_str()))
        {
            AF_LOG_ERROR("[AzerothFriend] Could not prepare action claim for bot {}.", rec.botGuid);
            delete holder;
            continue;
        }

        _pendingClaims[rec.botGuid] = PendingActionClaim{ _generation, claimToken };
        if (!CharacterDatabase.DelayQueryHolderUnsafe(&AzerothFriendActionDispatcher::OnActionClaimed, holder, rec.botGuid))
        {
            AF_LOG_ERROR("[AzerothFriend] Could not submit action claim for bot {}.", rec.botGuid);
            _pendingClaims.erase(rec.botGuid);
            delete holder;
        }
        else if (sAzerothFriendConfig->debug)
            AF_LOG_DEBUG("[AzerothFriend] Action claim submitted for bot {}.", rec.botGuid);
    }
}

void AzerothFriendActionDispatcher::OnActionClaimed(QueryResult* /*result*/, SqlQueryHolder* rawHolder, uint32 botGuid)
{
    sAFDispatcher->HandleActionClaimed(rawHolder, botGuid);
}

void AzerothFriendActionDispatcher::HandleActionClaimed(SqlQueryHolder* rawHolder, uint32 botGuid)
{
    std::unique_ptr<SqlQueryHolder> holder(rawHolder);
    if (!holder)
    {
        _pendingClaims.erase(botGuid);
        return;
    }

    std::unique_ptr<QueryResult> slot0(holder->GetResult(0));
    std::unique_ptr<QueryResult> slot1(holder->GetResult(1));
    std::unique_ptr<QueryResult> res(holder->GetResult(2));

    if (sAzerothFriendConfig->debug)
        AF_LOG_DEBUG("[AzerothFriend] Action claim callback for bot {}: {}.", botGuid,
                     res ? "row returned" : "no row returned");

    auto it = _pendingClaims.find(botGuid);
    if (it == _pendingClaims.end())
        return;

    PendingActionClaim const pending = std::move(it->second);
    _pendingClaims.erase(it);

    if (!_initialized || pending.generation != _generation || !IsActionQueueEligible() || pending.cancelled)
    {
        if (res)
        {
            Field* interruptedFields = res->Fetch();
            uint64 const interruptedActionId = interruptedFields[0].GetUInt64();
            std::string const interruptedPlanId = interruptedFields[1].GetCppString();
            uint8 const interruptedStepIndex = interruptedFields[2].GetUInt8();
            uint8 const interruptedTotalSteps = interruptedFields[3].GetUInt8();
            std::string const interruptedActionType = interruptedFields[4].GetCppString();
            uint32 const interruptedRevision = interruptedFields[6].GetUInt32();
            std::string const interruptedAuthority = interruptedFields[7].GetCppString();
            char const* const outcomeCode = pending.cancelled ? "cancelled_by_owner" : "interrupted_shutdown";
            std::string const detail = pending.cancelled
                ? (pending.cancelReason.empty() ? "Cancelled by owner." : pending.cancelReason)
                : "Action queue disabled or stopped while step in progress.";
            WriteTokenGuardedStatus(interruptedActionId, pending.claimToken, "interrupted",
                                    interruptedActionType, outcomeCode, detail);
            RecordLifecycleEvent(botGuid, interruptedActionId, interruptedPlanId,
                                 interruptedStepIndex, interruptedTotalSteps,
                                 interruptedActionType, interruptedAuthority,
                                 interruptedRevision, "plan_interrupted",
                                 outcomeCode, detail);
        }
        return;
    }

    if (!res)
        return;

    Field* f = res->Fetch();
    uint64 const actionId = f[0].GetUInt64();
    std::string const planId = f[1].GetCppString();
    uint8 const stepIndex = f[2].GetUInt8();
    uint8 const totalSteps = f[3].GetUInt8();
    std::string const actionType = f[4].GetCppString();
    std::string const paramsJson = f[5].GetCppString();
    uint32 const controlRevision = f[6].GetUInt32();
    std::string const authority = f[7].GetCppString();
    uint32 const originSourceGuid = f[9].GetUInt32();
    time_t const expiresAt = static_cast<time_t>(f[10].GetUInt64());

    RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                         authority, controlRevision, "plan_claimed", "claimed",
                         "Action claimed for execution.");

    if (expiresAt > 0 && sWorld.GetGameTime() >= expiresAt)
    {
        std::string const detail = "Rejected: action expired before execution.";
        WriteTokenGuardedStatus(actionId, pending.claimToken, "interrupted", actionType,
                                "rejected_expired", detail);
        RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                             authority, controlRevision, "plan_interrupted",
                             "rejected_expired", detail);
        AzerothFriendShared::RecordDiagnostic("warn", "action_claim", botGuid,
                                              fmt::format("{}: {}", actionType, detail));
        return;
    }

    if (totalSteps == 0 || stepIndex >= totalSteps)
    {
        std::string const detail = "Rejected: invalid plan step_index or total_steps.";
        WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                 "rejected_invalid_step", detail);
        RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                             authority, controlRevision, "plan_step_failed",
                             "rejected_invalid_step", detail);
        AzerothFriendShared::RecordDiagnostic("error", "action_claim", botGuid,
                                              fmt::format("{}: {}", actionType, detail));
        return;
    }

    if (_activeActions.find(botGuid) != _activeActions.end())
    {
        std::string const detail = "Rejected: bot already has an active step in progress.";
        WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                 "rejected_busy", detail);
        RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                             authority, controlRevision, "plan_step_failed",
                             "rejected_busy", detail);
        AzerothFriendShared::RecordDiagnostic("warn", "action_claim", botGuid,
                                              fmt::format("{}: {}", actionType, detail));
        return;
    }

    Player* bot = nullptr;
    Player* issuer = nullptr;
    AzerothFriend::BotControlRecord liveControl;
    std::string denyReason;
    std::string outcomeCode;
    if (!ValidateQueuedStepContext(botGuid, actionType, authority, originSourceGuid,
                                   controlRevision, bot, issuer, liveControl, denyReason, outcomeCode))
    {
        WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType, outcomeCode, denyReason);
        RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                             authority, controlRevision, "plan_step_failed",
                             outcomeCode, denyReason);
        AzerothFriendShared::RecordDiagnostic("warn", "action_claim", botGuid,
                                              fmt::format("{}: {} ({})", actionType, denyReason, outcomeCode));
        return;
    }

    AzerothFriendActionRegistry::QueuedActionSpec const* queuedSpec =
        AzerothFriendActionRegistry::FindQueued(actionType);
    if (!queuedSpec || !AzerothFriendActionRegistry::IsQueuedSupported(actionType, authority))
    {
        std::string const detail = "Rejected: action is outside verified queue allowlist.";
        WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType, "rejected_allowlist", detail);
        RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                             authority, controlRevision, "plan_step_failed", "rejected_allowlist", detail);
        AzerothFriendShared::RecordDiagnostic("warn", "action_claim", botGuid,
                                              fmt::format("{}: {}", actionType, detail));
        return;
    }

    if (queuedSpec->mode == AzerothFriendActionRegistry::AFQueuedMode::Immediate)
    {
        if (actionType == "trade_set_item" || actionType == "trade_clear_item" ||
            actionType == "trade_set_gold" || actionType == "trade_accept" ||
            actionType == "trade_cancel")
        {
            if (!bot->GetTradeData() || bot->GetTrader() != issuer)
            {
                std::string const detail = "Rejected: no active trade with issuing owner.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_trade", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_trade", detail);
                return;
            }
        }
        else if (actionType == "duel_accept" || actionType == "duel_decline")
        {
            if (!bot->m_duel || bot->m_duel->finished || bot->m_duel->opponent != issuer->GetObjectGuid())
            {
                std::string const detail = "Rejected: no active duel with issuing owner.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_duel", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_duel", detail);
                return;
            }
        }
        else if (actionType == "release" || actionType == "revive")
        {
            if (bot->IsAlive())
            {
                std::string const detail = "Rejected: bot is currently alive.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_alive", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_alive", detail);
                return;
            }
        }
        else if (actionType == "ready")
        {
            if (!bot->GetGroup())
            {
                std::string const detail = "Rejected: bot is not in a group.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_group", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_group", detail);
                return;
            }
        }
        else if (actionType == "follow" || actionType == "stay" || actionType == "stop" ||
                 actionType == "come" || actionType == "guard" || actionType == "free" ||
                 actionType == "flee" || actionType == "formation" || actionType == "stance" ||
                 actionType == "attack" || actionType == "attack_my_target" ||
                 actionType == "stop_combat" || actionType == "interrupt" ||
                 actionType == "focus_skull" || actionType == "pull" || actionType == "pull_back" ||
                 actionType == "end_pull" || actionType == "engage" || actionType == "spread" ||
                 actionType == "cc_mark" || actionType == "eat_drink" || actionType == "food" ||
                 actionType == "drink" || actionType == "rebuff" || actionType == "mount")
        {
            if (!bot->IsAlive())
            {
                std::string const detail = "Rejected: bot is dead.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_dead", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_dead", detail);
                return;
            }
            if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
            {
                std::string const detail = "Rejected: bot is flying or teleporting.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_flying", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_flying", detail);
                return;
            }
            if ((actionType == "mount" || actionType == "eat_drink" || actionType == "food" ||
                 actionType == "drink" || actionType == "rebuff") && bot->IsInCombat())
            {
                std::string const detail = "Rejected: bot is currently in combat.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_combat", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_combat", detail);
                return;
            }
        }
        else if (actionType == "dismount")
        {
            if (!bot->IsMounted())
            {
                std::string const detail = "Rejected: bot is not mounted.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_not_mounted", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_not_mounted", detail);
                return;
            }
        }
        else if (actionType == "group_accept" || actionType == "group_decline")
        {
            Group* invite = bot->GetGroupInvite();
            if (!invite || invite->GetLeaderGuid() != issuer->GetObjectGuid())
            {
                std::string const detail = "Rejected: no pending group invite from issuing owner.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_group_invite", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_group_invite", detail);
                return;
            }
        }
        else if (actionType == "group_share")
        {
            if (!bot->GetGroup())
            {
                std::string const detail = "Rejected: bot is not in a group.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_group", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_group", detail);
                return;
            }
        }
        else if (actionType == "disenchant" || actionType == "ah_sell" || actionType == "ah_buy")
        {
            if (bot->IsInCombat())
            {
                std::string const detail = "Rejected: bot is currently in combat.";
                WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType,
                                         "rejected_precondition_combat", detail);
                RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                     authority, controlRevision, "plan_step_failed",
                                     "rejected_precondition_combat", detail);
                return;
            }
        }

        std::string execMessage;
        bool ok = ExecuteManualAction(bot, actionType, paramsJson, execMessage);
        if (ok)
        {
            if (actionType == "mount" && !bot->IsMounted())
            {
                ok = false;
                execMessage = "mount did not result in mounted state.";
            }
            else if (actionType == "dismount" && bot->IsMounted())
            {
                ok = false;
                execMessage = "dismount did not clear mounted state.";
            }
            else if (actionType == "trade_cancel" && bot->GetTradeData())
            {
                ok = false;
                execMessage = "trade_cancel did not close active trade.";
            }
            else if ((actionType == "stay" || actionType == "stop") && !bot->IsStopped())
            {
                ok = false;
                execMessage = actionType + " did not stop bot movement.";
            }
        }
        bool const observed = actionType == "mount" || actionType == "dismount" ||
            actionType == "trade_cancel" || actionType == "stay" || actionType == "stop" ||
            actionType == "nearby_quests" || actionType == "accept_quest" || actionType == "accept_all_quests" ||
            actionType == "turn_in_quest" || actionType == "engage";
        std::string code = "step_failed";
        if (ok)
        {
            auto const* info = AzerothFriendActionRegistry::Find(actionType);
            code = "dispatched";
            if (observed)
                code = "ok";
            else if (info && info->completionPolicy == "playerbot_handoff")
                code = "handed_off";
        }
        WriteTokenGuardedOutcome(actionId, pending.claimToken, ok, actionType, code, execMessage);
        RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                             authority, controlRevision,
                             ok ? "plan_step_completed" : "plan_step_failed", code, execMessage);
        if (!ok)
        {
            AzerothFriendShared::RecordDiagnostic("warn", "action_dispatch", botGuid,
                                                  fmt::format("{}: {}", actionType, execMessage));
        }
        if (ok && sAFLiveState)
            sAFLiveState->SetLastAction(botGuid, execMessage);
        return;
    }

    if (queuedSpec->mode == AzerothFriendActionRegistry::AFQueuedMode::Deferred)
    {
        time_t const now = sWorld.GetGameTime();
        uint32 const maxTimeout = std::max<uint32>(1, sAzerothFriendConfig->actionStepTimeoutSeconds);

        BotActiveAction active;
        active.actionId = actionId;
        active.planId = planId;
        active.stepIndex = stepIndex;
        active.totalSteps = totalSteps;
        active.actionType = actionType;
        active.paramsJson = paramsJson;
        bool const attack = actionType == "attack" || actionType == "attack_my_target";
        active.kind = attack ? AFStepKind::AttackEngagement :
            (actionType == "wait" ? AFStepKind::Wait : AFStepKind::Move);
        active.startTime = now;
        active.deadline = (active.kind == AFStepKind::Wait) ? now : (now + static_cast<time_t>(maxTimeout));
        active.lastProgressCheck = now;
        active.lastCheckX = bot->GetPositionX();
        active.lastCheckY = bot->GetPositionY();
        active.authority = authority;
        active.claimToken = pending.claimToken;
        active.controlRevision = controlRevision;
        active.originSourceGuid = originSourceGuid;
        active.generation = _generation;
        active.mapId = bot->GetMapId();
        active.expiresAt = expiresAt;

        if (active.kind == AFStepKind::Move)
            active.leased = AzerothFriendAiControl::Acquire(bot, maxTimeout + 2);

        std::string startMessage;
        bool const started = attack
            ? ExecuteManualAction(bot, actionType, paramsJson, startMessage)
            : StartAzerothFriendPlanStep(bot, active, startMessage);
        if (attack && started)
        {
            active.engagementTarget = bot->GetSelectionGuid();
#if HAVE_TORTOISEBOTS
            if (!active.engagementTarget)
            {
                if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
                {
                    if (auto* context = ai->GetAiObjectContext())
                    {
                        if (auto* explicitTarget = context->GetValue<ObjectGuid>("explicit attack target"))
                            active.engagementTarget = explicitTarget->Get();
                    }
                }
            }
#endif
        }
        if (!started || (attack && !active.engagementTarget))
        {
            if (active.leased)
                AzerothFriendAiControl::Release(bot, "Step failed to start.");
            std::string const detail = startMessage.empty() ? (actionType + " failed to start.") : startMessage;
            std::string const startCode = active.outcomeCode.empty() ? "start_failed" : active.outcomeCode;
            WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType, startCode, detail);
            RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                                 authority, controlRevision, "plan_step_failed", startCode, detail);
            AzerothFriendShared::RecordDiagnostic("error", "action_dispatch", botGuid,
                                                  fmt::format("{}: {} ({})", actionType, detail, startCode));
            return;
        }

        time_t const maxDeadline = now + static_cast<time_t>(maxTimeout);
        if (active.kind != AFStepKind::Wait && (active.deadline <= now || active.deadline > maxDeadline))
            active.deadline = maxDeadline;

        RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                             authority, controlRevision, "plan_step_started", "started",
                             startMessage.empty() ? (actionType + " started.") : startMessage);
        _activeActions[botGuid] = std::move(active);
        return;
    }

    std::string const detail = "Rejected: action is outside verified queue allowlist.";
    WriteTokenGuardedOutcome(actionId, pending.claimToken, false, actionType, "rejected_allowlist", detail);
    RecordLifecycleEvent(botGuid, actionId, planId, stepIndex, totalSteps, actionType,
                         authority, controlRevision, "plan_step_failed", "rejected_allowlist", detail);
    AzerothFriendShared::RecordDiagnostic("warn", "action_claim", botGuid,
                                          fmt::format("{}: {}", actionType, detail));
}

void AzerothFriendActionDispatcher::InterruptBotPlan(uint32 botGuid, std::string const& reason, bool emitEvent)
{
    std::string const detail = reason.empty() ? "Plan interrupted." : reason;
    auto const claim = _pendingClaims.find(botGuid);
    if (claim != _pendingClaims.end())
    {
        claim->second.cancelled = true;
        claim->second.cancelReason = detail;
    }
    auto it = _activeActions.find(botGuid);
    if (it != _activeActions.end())
    {
        BotActiveAction const& active = it->second;
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            CancelAzerothFriendPlanStep(bot, active);
        if (!active.claimToken.empty())
        {
            WriteTokenGuardedStatus(active.actionId, active.claimToken, "interrupted",
                                    active.actionType, "interrupted_plan", detail);
        }
        if (emitEvent)
        {
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_interrupted",
                                 "interrupted_plan", detail);
        }
        _activeActions.erase(it);
    }
    else if (emitEvent)
    {
        RecordLifecycleEvent(botGuid, 0, "", 0, 1, "", "system", 0,
                             "plan_interrupted", "interrupted_plan", detail);
    }
    if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
        AzerothFriendAiControl::Release(bot, reason);
}

bool AzerothFriendActionDispatcher::HasActiveOrPendingPlan(uint32 botGuid) const
{
    if (!botGuid)
        return false;
    return HasActivePlanStep(botGuid) ||
           _pendingClaims.find(botGuid) != _pendingClaims.end();
}

bool AzerothFriendActionDispatcher::HasActivePlanStep(uint32 botGuid) const
{
    return _activeActions.find(botGuid) != _activeActions.end();
}

bool AzerothFriendActionDispatcher::CancelOwnerPlan(Player* issuer, Player* bot,
                                                    std::string const& reason, std::string& outDetail)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)reason;
    outDetail = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outDetail))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    uint32 const ownerGuid = issuer->GetObjectGuid().GetCounter();
    std::string const detail = reason.empty() ? "Cancelled by owner." : reason;

    bool hadPendingClaim = false;
    auto claimIt = _pendingClaims.find(botGuid);
    if (claimIt != _pendingClaims.end())
    {
        claimIt->second.cancelled = true;
        claimIt->second.cancelReason = detail;
        hadPendingClaim = true;
    }

    bool const hadActiveAction = _activeActions.find(botGuid) != _activeActions.end();

    if (hadActiveAction)
        InterruptBotPlan(botGuid, detail, true);

    bool queuedSqlCancellation = false;
    if (sAzerothFriendConfig->actionQueueEnable)
    {
        std::string escapedReason = detail;
        CharacterDatabase.escape_string(escapedReason);
        queuedSqlCancellation = CharacterDatabase.PExecute(
            "UPDATE azeroth_friend_bots b LEFT JOIN azeroth_friend_actions a "
            "ON a.bot_guid = b.bot_guid AND a.control_revision = b.control_revision AND a.status = 'pending' "
            "AND ((a.authority = 'owner_command' AND a.origin_source_guid = b.master_guid) "
            "OR (a.authority = 'autonomous' AND JSON_VALID(a.params_json) "
            "AND JSON_TYPE(JSON_EXTRACT(a.params_json, '$._plan_owner_guid')) IN ('INTEGER', 'UNSIGNED INTEGER') "
            "AND CAST(JSON_UNQUOTE(JSON_EXTRACT(a.params_json, '$._plan_owner_guid')) AS UNSIGNED) = b.master_guid)) "
            "SET b.control_revision = b.control_revision + 1, "
            "a.status = 'interrupted', a.failure_reason = '%s', a.completed_at = NOW() "
            "WHERE b.bot_guid = %u AND b.master_guid = %u",
            escapedReason.c_str(), botGuid, ownerGuid);
        if (queuedSqlCancellation)
            AzerothFriendShared::InvalidateControl(bot, false);
    }

    if (!hadPendingClaim && !hadActiveAction && !queuedSqlCancellation)
    {
        outDetail = "no active or pending module plan";
        return false;
    }

    outDetail = queuedSqlCancellation ? "plan cancellation requested" : "module plan/claim cancelled";
    return true;
#endif
}

bool AzerothFriendActionDispatcher::ExecuteManualAction(Player* bot, std::string const& actionType,
                                                        std::string const& paramsJson, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)bot;
    (void)actionType;
    (void)paramsJson;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!bot || !bot->IsInWorld())
    {
        outMessage = "Target bot is not in world.";
        return false;
    }

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "Target bot has no PlayerbotAI.";
        return false;
    }

    std::string denyReason;
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
    {
        outMessage = denyReason;
        return false;
    }

    if (!AzerothFriendActionRegistry::IsCurated(actionType))
    {
        outMessage = "Unknown action type.";
        return false;
    }

    if (actionType == "wait")
    {
        uint32 seconds = 0;
        bool present = false;
        if (!TryExtractJsonUint(paramsJson, "seconds", seconds, present) || !present || seconds > 300)
        {
            outMessage = "wait requires seconds in 0..300.";
            return false;
        }
        if (seconds != 0)
            ai->SetActionDuration(seconds * 1000u);
        outMessage = "wait: bot action delay accepted.";
        return true;
    }

    if (actionType == "move_to")
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float r = 2.0f;
        bool hasX = false;
        bool hasY = false;
        bool hasZ = false;
        bool hasR = false;
        if (!TryExtractJsonFiniteFloat(paramsJson, "x", x, hasX) || !hasX ||
            !TryExtractJsonFiniteFloat(paramsJson, "y", y, hasY) || !hasY ||
            !TryExtractJsonFiniteFloat(paramsJson, "z", z, hasZ) || !hasZ ||
            !TryExtractJsonFiniteFloat(paramsJson, "range", r, hasR) || (hasR && r <= 0.0f))
        {
            outMessage = "move_to requires finite x, y, z and positive range.";
            return false;
        }
        bool const ok = AzerothFriendBotController::MoveTo(bot, x, y, z, r);
        outMessage = ok ? "move_to dispatched." : "move_to failed.";
        return ok;
    }

    if (actionType == "follow")
    {
        AzerothFriendHunt::CancelHuntForOrder(bot, "follow order", false);
        bool const ok = AzerothFriendBotController::Follow(bot, ai->GetLiveMaster());
        outMessage = ok ? "follow dispatched." : "follow failed.";
        return ok;
    }

    if (actionType == "stay" || actionType == "stop")
    {
        AzerothFriendHunt::CancelHuntForOrder(bot, actionType + " order", false);
        bool const ok = AzerothFriendBotController::Stop(bot);
        outMessage = ok ? "stay dispatched." : "stay failed.";
        return ok;
    }

    if (actionType == "come")
        return AzerothFriendBotController::Come(bot, ai->GetLiveMaster(), outMessage);

    if (actionType == "guard")
        return AzerothFriendBotController::Guard(bot, outMessage);

    if (actionType == "free")
        return AzerothFriendBotController::Free(bot, outMessage);

    if (actionType == "flee")
        return AzerothFriendBotController::Flee(bot, ai->GetLiveMaster(), outMessage);

    if (actionType == "formation")
    {
        std::string const form = ExtractJsonString(paramsJson, "formation");
        if (form.empty())
        {
            outMessage = "formation requires formation parameter.";
            return false;
        }
        return AzerothFriendBotController::SetFormation(bot, form, outMessage);
    }

    if (actionType == "stance")
    {
        std::string const stance = ExtractJsonString(paramsJson, "stance");
        if (stance.empty())
        {
            outMessage = "stance requires stance parameter.";
            return false;
        }
        return AzerothFriendBotController::SetStance(bot, stance, outMessage);
    }

    if (actionType == "attack")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid))
        {
            outMessage = "attack invalid guid parameter.";
            return false;
        }
        bool masterTarget = false;
        bool hasMasterTarget = false;
        if (!TryExtractJsonBool(paramsJson, "master_target", masterTarget, hasMasterTarget))
        {
            outMessage = "attack invalid master_target parameter.";
            return false;
        }
        if (hasGuid && targetGuid > 0)
        {
            uint32 creatureEntry = 0;
            bool hasCreatureEntry = false;
            if (!TryExtractJsonUint(paramsJson, "creature_entry", creatureEntry, hasCreatureEntry) ||
                creatureEntry > 0xFFFFFFu || (hasCreatureEntry && targetGuid > 0xFFFFFFu))
            {
                outMessage = "attack invalid creature identity.";
                return false;
            }
            bool const ok = hasCreatureEntry
                ? AzerothFriendBotController::AttackCreature(bot, bot->GetMap()->GetCreature(
                    ObjectGuid(HIGHGUID_UNIT, creatureEntry, targetGuid)))
                : AzerothFriendBotController::Attack(bot, targetGuid);
            outMessage = ok ? "attack dispatched." : "attack failed.";
            return ok;
        }
        if (hasMasterTarget && masterTarget)
            return AzerothFriendBotController::AttackMyTarget(bot, ai->GetLiveMaster(), outMessage);
        std::string targetName = ExtractJsonString(paramsJson, "name");
        if (targetName.empty())
            targetName = ExtractJsonString(paramsJson, "target");
        if (targetName.empty())
            targetName = ExtractJsonString(paramsJson, "creature");
        if (!targetName.empty())
        {
            std::string targetLower = targetName;
            for (char& ch : targetLower)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            std::list<Unit*> nearby;
            MaNGOS::AnyUnitInObjectRangeCheck check(bot, 60.0f);
            MaNGOS::UnitListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
            Cell::VisitGridObjects(bot, searcher, 60.0f);
            Unit* best = nullptr;
            float bestDist = 9999.0f;
            for (Unit* u : nearby)
            {
                if (!u || u == bot || !u->IsAlive() || !bot->IsValidAttackTarget(u) || bot->IsFriendlyTo(u))
                    continue;
                std::string uname = u->GetName();
                for (char& ch : uname)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (uname.find(targetLower) == std::string::npos)
                    continue;
                float const d = bot->GetDistance(u);
                if (d < bestDist)
                {
                    bestDist = d;
                    best = u;
                }
            }
            if (best)
            {
                bool const ok = best->IsCreature()
                    ? AzerothFriendBotController::AttackCreature(bot, static_cast<Creature*>(best))
                    : AzerothFriendBotController::Attack(bot, best->GetObjectGuid().GetCounter());
                outMessage = ok ? ("attack dispatched on " + std::string(best->GetName()) + ".") : "attack failed.";
                return ok;
            }
            outMessage = "no matching attackable target found nearby for '" + targetName + "'.";
            return false;
        }
        outMessage = "attack requires valid positive guid, master_target=true, or target name.";
        return false;
    }

    if (actionType == "attack_my_target")
        return AzerothFriendBotController::AttackMyTarget(bot, ai->GetLiveMaster(), outMessage);

    if (actionType == "stop_combat")
    {
        AzerothFriendHunt::CancelHuntForOrder(bot, "stop_combat order", false);
        return AzerothFriendBotController::StopCombat(bot, outMessage);
    }

    if (actionType == "interrupt")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid) || (hasGuid && targetGuid == 0))
        {
            outMessage = "interrupt invalid guid parameter.";
            return false;
        }
        return AzerothFriendBotController::Interrupt(bot, ai->GetLiveMaster(), targetGuid, outMessage);
    }

    if (actionType == "pull" || actionType == "pull_back")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid) || (hasGuid && targetGuid == 0))
        {
            outMessage = actionType + " invalid guid parameter.";
            return false;
        }
        uint32 seconds = 0;
        bool hasSeconds = false;
        if (!TryExtractJsonUint(paramsJson, "seconds", seconds, hasSeconds))
        {
            outMessage = actionType + " invalid seconds parameter.";
            return false;
        }
        std::string const mode = ExtractJsonString(paramsJson, "mode");
        return AzerothFriendBotController::Pull(bot, ai->GetLiveMaster(), targetGuid, seconds, mode,
                                                actionType == "pull_back", outMessage);
    }

    if (actionType == "end_pull")
        return AzerothFriendBotController::EndPull(bot, outMessage);

    if (actionType == "engage")
        return AzerothFriendBotController::Engage(bot, ai->GetLiveMaster(), outMessage);

    if (actionType == "spread")
    {
        float distance = 0.0f;
        bool hasDistance = false;
        if (!TryExtractJsonFiniteFloat(paramsJson, "distance", distance, hasDistance))
        {
            outMessage = "spread invalid distance parameter.";
            return false;
        }
        std::string const mode = ExtractJsonString(paramsJson, "mode");
        return AzerothFriendBotController::ControlledSpread(bot, ai->GetLiveMaster(), distance, hasDistance, mode, outMessage);
    }

    if (actionType == "spread_reset")
        return AzerothFriendBotController::ResetSpread(bot, ai->GetLiveMaster(), outMessage);

    if (actionType == "cc_mark")
    {
        std::string const mark = ExtractJsonString(paramsJson, "mark");
        return AzerothFriendBotController::CrowdControlMark(bot, ai->GetLiveMaster(), mark, outMessage);
    }

    if (actionType == "focus_skull")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid) || (hasGuid && targetGuid == 0))
        {
            outMessage = "focus_skull invalid guid parameter.";
            return false;
        }
        return AzerothFriendBotController::FocusSkull(bot, ai->GetLiveMaster(), targetGuid, outMessage);
    }

    if (actionType == "aoe" || actionType == "auto_cc" ||
        actionType == "focus_fire" || actionType == "kite")
    {
        std::string const mode = ExtractJsonString(paramsJson, "mode");
        return AzerothFriendBotController::ToggleCombatBehavior(bot, actionType, mode, outMessage);
    }

    if (actionType == "cast")
    {
        uint32 spellId = 0;
        bool hasSpellId = false;
        if (!TryExtractJsonUint(paramsJson, "spellid", spellId, hasSpellId))
        {
            outMessage = "cast invalid spellid parameter.";
            return false;
        }
        if (!hasSpellId)
        {
            if (!TryExtractJsonUint(paramsJson, "spell_id", spellId, hasSpellId))
            {
                outMessage = "cast invalid spell_id parameter.";
                return false;
            }
        }
        if (!spellId)
            spellId = AzerothFriendBotController::ResolveSpellId(bot, ExtractJsonString(paramsJson, "spell"));
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid))
        {
            outMessage = "cast invalid guid parameter.";
            return false;
        }
        bool const ok = spellId && AzerothFriendBotController::CastSpell(bot, spellId, targetGuid);
        outMessage = ok ? "cast dispatched." : "cast failed.";
        return ok;
    }

    if (actionType == "talk_to")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid))
        {
            outMessage = "talk_to invalid guid parameter.";
            return false;
        }
        std::string target = ExtractJsonString(paramsJson, "target");
        if (target.empty())
            target = ExtractJsonString(paramsJson, "name");
        if (hasGuid)
        {
            if (targetGuid == 0)
            {
                outMessage = "talk_to requires valid positive guid.";
                return false;
            }
            target = std::to_string(targetGuid);
        }
        std::string const kind = ExtractJsonString(paramsJson, "kind");
        return AzerothFriendBotController::TalkToNpc(bot, ai->GetLiveMaster(), target, kind, outMessage);
    }

    if (actionType == "interact")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid) || !hasGuid || targetGuid == 0)
        {
            outMessage = "interact requires valid positive guid.";
            return false;
        }
        bool const ok = AzerothFriendBotController::Interact(bot, targetGuid);
        outMessage = ok ? "interact dispatched." : "interact failed.";
        return ok;
    }

    if (actionType == "nearby_quests")
    {
        float radius = 30.0f;
        bool hasRadius = false;
        if (!TryExtractJsonFiniteFloat(paramsJson, "radius", radius, hasRadius))
        {
            outMessage = "nearby_quests invalid radius parameter.";
            return false;
        }
        if (hasRadius && (radius < 5.0f || radius > 60.0f))
        {
            outMessage = "nearby_quests radius must be in 5..60.";
            return false;
        }
        return AzerothFriendBotController::ListNearbyEligibleQuests(bot, ai->GetLiveMaster(), radius, outMessage);
    }

    if (actionType == "accept_quest")
    {
        uint32 questId = 0;
        bool hasId = false;
        if (!TryExtractJsonUint(paramsJson, "id", questId, hasId))
        {
            outMessage = "accept_quest requires valid positive id.";
            return false;
        }
        if (hasId)
        {
            if (questId == 0)
            {
                outMessage = "accept_quest requires valid positive id.";
                return false;
            }
            return AzerothFriendBotController::AcceptQuest(bot, questId, outMessage, ai->GetLiveMaster());
        }
        std::string const query = ExtractJsonString(paramsJson, "query");
        bool selected = false;
        bool hasSelected = false;
        TryExtractJsonBool(paramsJson, "selected", selected, hasSelected);
        if (!query.empty() || (hasSelected && selected))
            return AzerothFriendBotController::AcceptQuestByQuery(bot, ai->GetLiveMaster(), query, outMessage);

        outMessage = "accept_quest requires valid positive id.";
        return false;
    }

    if (actionType == "accept_all_quests")
        return AzerothFriendBotController::AcceptNearbyEligibleQuests(bot, ai->GetLiveMaster(), outMessage);

    if (actionType == "turn_in_quest")
    {
        uint32 questId = 0;
        bool hasId = false;
        if (!TryExtractJsonUint(paramsJson, "id", questId, hasId) || !hasId || questId == 0)
        {
            outMessage = "turn_in_quest requires valid positive id.";
            return false;
        }
        return AzerothFriendBotController::TurnInQuest(bot, questId, outMessage);
    }

    if (actionType == "mount")
    {
        bool const ok = AzerothFriendBotController::Mount(bot);
        outMessage = ok ? "mount dispatched." : "mount failed.";
        return ok;
    }

    if (actionType == "dismount")
    {
        bool const ok = AzerothFriendBotController::Dismount(bot);
        outMessage = ok ? "dismount dispatched." : "dismount failed.";
        return ok;
    }

    if (actionType == "eat_drink")
        return AzerothFriendBotController::RestRecovery(bot, outMessage);

    if (actionType == "food")
        return AzerothFriendBotController::EatFood(bot, outMessage);

    if (actionType == "drink")
        return AzerothFriendBotController::DrinkWater(bot, outMessage);

    if (actionType == "rebuff")
        return AzerothFriendBotController::Rebuff(bot, outMessage);

    if (actionType == "ready")
        return AzerothFriendBotController::ReadyCheck(bot, outMessage);

    if (actionType == "release")
        return AzerothFriendBotController::ReleaseSpirit(bot, outMessage);

    if (actionType == "revive")
        return AzerothFriendBotController::CorpseRun(bot, outMessage);

    if (actionType == "campfire_cook")
    {
        bool const ok = AzerothFriendBotController::CampfireCook(bot);
        outMessage = ok ? "campfire_cook dispatched." : "campfire_cook failed.";
        return ok;
    }

    if (actionType == "racial")
    {
        bool const ok = AzerothFriendBotController::UseRacial(bot);
        outMessage = ok ? "racial dispatched." : "racial failed.";
        return ok;
    }

    if (actionType == "goto_service")
        return AzerothFriendBotController::GotoService(bot, ExtractJsonString(paramsJson, "service"), outMessage);
    if (actionType == "goto_npc")
        return AzerothFriendBotController::GotoNpc(bot, ExtractJsonString(paramsJson, "name"), outMessage);
    if (actionType == "goto_player")
        return AzerothFriendBotController::GotoPlayer(bot, ExtractJsonString(paramsJson, "name"), outMessage);
    if (actionType == "goto_zone")
        return AzerothFriendBotController::GotoZone(bot, ExtractJsonString(paramsJson, "zone"), outMessage);
    if (actionType == "goto_hunt")
        return AzerothFriendBotController::GotoHunt(bot, outMessage);
    if (actionType == "goto_mailbox")
        return AzerothFriendBotController::GotoMailbox(bot, outMessage);
    if (actionType == "quest_do")
    {
        uint32 questId = 0;
        bool hasId = false;
        if (!TryExtractJsonUint(paramsJson, "quest_id", questId, hasId) || !hasId || questId == 0)
        {
            outMessage = "quest_do requires valid positive quest_id.";
            return false;
        }
        return AzerothFriendBotController::QuestDo(bot, questId, outMessage);
    }
    if (actionType == "group_invite")
        return AzerothFriendBotController::GroupInvite(bot, ExtractJsonString(paramsJson, "player"), outMessage);
    if (actionType == "group_accept")
        return AzerothFriendBotController::GroupAccept(bot, ai->GetLiveMaster(), outMessage);
    if (actionType == "group_decline")
        return AzerothFriendBotController::GroupDecline(bot, ai->GetLiveMaster(), outMessage);
    if (actionType == "group_share" || actionType == "share_quest" || actionType == "bot_share_quest")
    {
        uint32 questId = 0;
        bool hasId = false;
        if (!TryExtractJsonUint(paramsJson, "quest_id", questId, hasId))
        {
            outMessage = actionType + " invalid quest_id parameter.";
            return false;
        }
        if (!hasId || questId == 0)
        {
            bool hasAltId = false;
            if (!TryExtractJsonUint(paramsJson, "id", questId, hasAltId))
            {
                outMessage = actionType + " invalid id parameter.";
                return false;
            }
        }
        return AzerothFriendBotController::GroupShare(bot, questId, outMessage);
    }
    if (actionType == "open")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid) || !hasGuid || targetGuid == 0)
        {
            outMessage = "open requires valid positive guid.";
            return false;
        }
        return AzerothFriendBotController::OpenObject(bot, targetGuid, outMessage);
    }
    if (actionType == "disenchant")
        return AzerothFriendBotController::DisenchantItem(bot, ExtractJsonString(paramsJson, "item"), outMessage);
    if (actionType == "ah_sell")
        return AzerothFriendBotController::AhSell(bot, ExtractJsonString(paramsJson, "item"), ExtractJsonString(paramsJson, "price"), outMessage);
    if (actionType == "ah_buy")
        return AzerothFriendBotController::AhBuy(bot, ExtractJsonString(paramsJson, "item"), ExtractJsonString(paramsJson, "price"), outMessage);
    if (actionType == "ah_look")
    {
        outMessage = "ah_look is disabled: TortoiseBots AhAction does not support auction house queries.";
        return false;
    }

    if (actionType == "fish_start")
    {
        uint32 durationSeconds = AzerothFriendProfessions::kDefaultFishingDurationSeconds;
        bool hasDuration = false;
        if (!TryExtractJsonUint(paramsJson, "duration_seconds", durationSeconds, hasDuration))
        {
            outMessage = "fish_start invalid duration_seconds parameter.";
            return false;
        }
        return AzerothFriendProfessions::StartFishing(ai->GetLiveMaster(), bot,
            hasDuration ? durationSeconds : AzerothFriendProfessions::kDefaultFishingDurationSeconds, outMessage);
    }

    if (actionType == "fish_status")
        return AzerothFriendProfessions::FishingStatus(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "fish_cancel")
        return AzerothFriendProfessions::CancelFishing(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "grind" || actionType == "grind_nearby" || actionType == "hunt_start")
    {
        uint32 durationSeconds = AzerothFriendHunt::kDefaultHuntDurationSeconds;
        bool hasDuration = false;
        float radiusYards = sAzerothFriendConfig->grindSearchRadius;
        bool hasRadius = false;
        uint32 maxKills = AzerothFriendHunt::kDefaultHuntMaxKills;
        bool hasMaxKills = false;

        if (!TryExtractJsonUint(paramsJson, "duration_seconds", durationSeconds, hasDuration) ||
            (hasDuration && (durationSeconds < AzerothFriendHunt::kMinHuntDurationSeconds ||
                             durationSeconds > AzerothFriendHunt::kMaxHuntDurationSeconds)))
        {
            outMessage = actionType + " requires duration_seconds in 15..600.";
            return false;
        }
        if (!TryExtractJsonFiniteFloat(paramsJson, "radius", radiusYards, hasRadius) ||
            (hasRadius && (radiusYards < AzerothFriendHunt::kMinHuntRadiusYards ||
                           radiusYards > AzerothFriendHunt::kMaxHuntRadiusYards)))
        {
            outMessage = actionType + " requires radius in 10..100.";
            return false;
        }
        if (!TryExtractJsonUint(paramsJson, "max_kills", maxKills, hasMaxKills) ||
            (hasMaxKills && (maxKills < AzerothFriendHunt::kMinHuntMaxKills ||
                             maxKills > AzerothFriendHunt::kMaxHuntMaxKills)))
        {
            outMessage = actionType + " requires max_kills in 1..50.";
            return false;
        }
        std::string targetName = ExtractJsonString(paramsJson, "target");
        if (targetName.empty())
            targetName = ExtractJsonString(paramsJson, "name");
        if (targetName.empty())
            targetName = ExtractJsonString(paramsJson, "creature");
        return AzerothFriendHunt::StartHunt(
            ai->GetLiveMaster(), bot,
            durationSeconds, hasDuration,
            radiusYards, hasRadius,
            maxKills, hasMaxKills,
            outMessage,
            targetName);
    }

    if (actionType == "hunt_status")
        return AzerothFriendHunt::HuntStatus(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "hunt_cancel")
        return AzerothFriendHunt::CancelHunt(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "repair_errand")
    {
        uint32 budgetCopper = 0;
        bool hasBudget = false;
        if (!TryExtractJsonUint(paramsJson, "budget_copper", budgetCopper, hasBudget))
        {
            outMessage = "repair_errand invalid budget_copper parameter.";
            return false;
        }
        return AzerothFriendProfessions::StartRepairErrand(ai->GetLiveMaster(), bot, budgetCopper, hasBudget, outMessage);
    }

    if (actionType == "sell_junk_preview")
        return AzerothFriendProfessions::PreviewSellJunk(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "sell_junk")
        return AzerothFriendProfessions::StartSellJunk(ai->GetLiveMaster(), bot, ExtractJsonString(paramsJson, "token"), outMessage);

    if (actionType == "sell")
    {
        std::string item = ExtractJsonString(paramsJson, "item");
        if (item.empty() || item == "all_junk" || item == "all" || item == "junk")
            item = "*";
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "sell", item);
        outMessage = ok ? ("sell dispatched (" + item + ").") : "sell failed.";
        return ok;
    }

    if (actionType == "repair")
        return AzerothFriendProfessions::StartRepairErrand(ai->GetLiveMaster(), bot, 0, false, outMessage);

    if (actionType == "emote")
    {
        bool const ok = AzerothFriendBotController::Emote(bot, ExtractJsonString(paramsJson, "emote"));
        outMessage = ok ? "emote dispatched." : "emote failed.";
        return ok;
    }

    if (actionType == "say")
    {
        if (!sAzerothFriendConfig->sayFallback)
        {
            outMessage = "sayFallback is disabled.";
            return false;
        }
        bool const ok = AzerothFriendBotController::Say(bot, ExtractJsonString(paramsJson, "text"),
                                                        ExtractJsonString(paramsJson, "channel"));
        outMessage = ok ? "say dispatched." : "say failed.";
        return ok;
    }

    if (actionType == "duel_accept")
    {
        bool const ok = AzerothFriendBotController::AcceptDuel(bot);
        outMessage = ok ? "duel_accept dispatched." : "duel_accept failed.";
        return ok;
    }

    if (actionType == "duel_decline")
    {
        bool const ok = AzerothFriendBotController::DeclineDuel(bot);
        outMessage = ok ? "duel_decline dispatched." : "duel_decline failed.";
        return ok;
    }

    if (actionType == "duel_start")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid) || !hasGuid || targetGuid == 0)
        {
            outMessage = "duel_start requires valid positive guid.";
            return false;
        }
        bool const ok = AzerothFriendBotController::InitiateDuel(bot, targetGuid);
        outMessage = ok ? "duel_start dispatched." : "duel_start failed.";
        return ok;
    }

    if (actionType == "trade" || actionType == "trade_start")
    {
        bool const ok = AzerothFriendBotController::InitiateTrade(bot, ai->GetLiveMaster());
        outMessage = ok ? "trade_start dispatched." : "trade_start failed.";
        return ok;
    }

    if (actionType == "trade_accept")
    {
        bool const ok = AzerothFriendBotController::AcceptTrade(bot);
        outMessage = ok ? "trade_accept dispatched." : "trade_accept failed.";
        return ok;
    }

    if (actionType == "trade_cancel")
    {
        bool const ok = AzerothFriendBotController::CancelTrade(bot);
        outMessage = ok ? "trade_cancel dispatched." : "trade_cancel failed.";
        return ok;
    }

    if (actionType == "trade_set_item")
    {
        std::string link;
        uint32 cnt = 1;
        bool cntPresent = false;
        if (!TryExtractJsonUint(paramsJson, "count", cnt, cntPresent) || (cntPresent && cnt == 0))
        {
            outMessage = "trade_set_item invalid count.";
            return false;
        }
        bool const ok = AzerothFriendBotController::TradeSetItem(bot, ExtractJsonString(paramsJson, "item"), cnt, -1, &link);
        outMessage = ok ? ("trade_set_item: " + link) : "trade_set_item failed.";
        return ok;
    }

    if (actionType == "trade_clear_item")
    {
        uint32 slot = 0;
        bool slotPresent = false;
        if (!TryExtractJsonUint(paramsJson, "slot", slot, slotPresent) ||
            (slotPresent && slot >= TRADE_SLOT_TRADED_COUNT))
        {
            outMessage = "trade_clear_item invalid slot.";
            return false;
        }
        bool const ok = AzerothFriendBotController::TradeClearItem(
            bot, ExtractJsonString(paramsJson, "item"), slotPresent ? static_cast<int8>(slot) : -1);
        outMessage = ok ? "trade_clear_item dispatched." : "trade_clear_item failed.";
        return ok;
    }

    if (actionType == "trade_set_gold")
    {
        uint32 goldVal = 0;
        uint32 copperVal = 0;
        bool goldPresent = false;
        bool copperPresent = false;
        if (!TryExtractJsonUint(paramsJson, "gold", goldVal, goldPresent) ||
            !TryExtractJsonUint(paramsJson, "copper", copperVal, copperPresent))
        {
            outMessage = "trade_set_gold amount overflow.";
            return false;
        }
        uint64 const totalCopper64 = static_cast<uint64>(goldVal) * 10000ULL + static_cast<uint64>(copperVal);
        if (totalCopper64 > std::numeric_limits<uint32>::max())
        {
            outMessage = "trade_set_gold amount overflow.";
            return false;
        }
        uint32 const copper = static_cast<uint32>(totalCopper64);
        uint32 actual = 0;
        bool const ok = AzerothFriendBotController::TradeSetGold(bot, copper, &actual);
        outMessage = ok ? ("trade_set_gold: " + std::to_string(actual) + "c") : "trade_set_gold failed.";
        return ok;
    }

    if (actionType == "trade_link_items")
    {
        std::string const res = AzerothFriendBotController::LinkItemsInChat(bot, ai->GetLiveMaster(),
            ExtractJsonString(paramsJson, "category"));
        outMessage = res.empty() ? "No tradeable items." : res;
        return !res.empty();
    }

    if (actionType == "strategy")
    {
        std::string const spec = ExtractJsonString(paramsJson, "spec");
        if (spec.empty() || spec.size() > 64)
        {
            outMessage = "Invalid strategy argument.";
            return false;
        }
        for (unsigned char ch : spec)
        {
            if (!std::isalnum(ch) && ch != '_' && ch != ' ' && ch != '+' && ch != '-' && ch != ',' && ch != '~')
            {
                outMessage = "Invalid strategy argument.";
                return false;
            }
        }
        bool const combat = (ExtractJsonString(paramsJson, "state") == "combat");
        bool const ok = AzerothFriendPlayerbotActions::ChangeStrategies(bot, spec, combat);
        outMessage = ok ? "strategy updated." : "strategy failed.";
        return ok;
    }

    if (actionType == "set_action_mode")
    {
        std::string mode;
        if (!AzerothFriendAiControl::NormalizeOwnerActionMode(ExtractJsonString(paramsJson, "mode"), mode))
        {
            outMessage = "set_action_mode requires combat, travel, idle, social, or automatic.";
            return false;
        }
        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        AzerothFriend::BotControlRecord control;
        if (!sAFLiveState || !sAFLiveState->GetBotControl(botGuid, control) || !control.masterGuid)
        {
            outMessage = "No companion control record. Set the initial mode with .af mode <bot> <mode>.";
            return false;
        }
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, control.masterGuid));
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, outMessage))
            return false;

        AzerothFriendHunt::CancelHuntForOrder(bot, "action mode changed", false);
        InterruptBotPlan(botGuid, "owner changed action mode", false);
        CharacterDatabase.DirectPExecute(
            "UPDATE azeroth_friend_bots SET action_mode='%s', control_revision=control_revision+1 "
            "WHERE bot_guid=%u AND master_guid=%u",
            mode.c_str(), botGuid, control.masterGuid);
        bool const ok = AzerothFriendAiControl::ApplyOwnerMode(bot, mode);
        control.actionMode = mode;
        sAFLiveState->UpsertBotControl(control);
        AzerothFriendShared::InvalidateControl(bot, false);
        if (sAFEnvironment)
            sAFEnvironment->BroadcastTelemetry(bot);
        outMessage = ok ? ("action mode updated to " + mode + ".") : "mode saved, but live bot AI is unavailable.";
        if (ok)
        {
            RecordLifecycleEvent(botGuid, 0, "", 0, 1,
                                 actionType, "manual", 0, "mode_changed",
                                 "mode_updated", "mode=" + mode);
        }
        return ok;
    }

    if (actionType == "playerbot_action")
    {
        if (!sAzerothFriendConfig->rawPassthroughEnable)
        {
            outMessage = "Raw playerbot passthrough is disabled.";
            return false;
        }
        std::string const name = ExtractJsonString(paramsJson, "action");
        std::string const param = ExtractJsonString(paramsJson, "param");
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, name, param);
        outMessage = ok ? "playerbot_action dispatched." : "playerbot_action failed.";
        return ok;
    }

    if (actionType == "playerbot_command")
    {
        if (!sAzerothFriendConfig->rawPassthroughEnable)
        {
            outMessage = "Raw playerbot passthrough is disabled.";
            return false;
        }
        std::string const cmd = ExtractJsonString(paramsJson, "command");
        bool const ok = AzerothFriendPlayerbotActions::DoCommand(bot, cmd, ai->GetLiveMaster());
        outMessage = ok ? "playerbot_command dispatched." : "playerbot_command failed.";
        return ok;
    }

    if (AzerothFriendActionRegistry::ActionInfo const* info = AzerothFriendActionRegistry::Find(actionType))
    {
        if (!info->playerbotAction.empty())
        {
            bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, info->playerbotAction);
            outMessage = ok ? (actionType + " dispatched.") : (actionType + " failed.");
            return ok;
        }
    }

    outMessage = "Action not implemented in current slice.";
    return false;
#endif
}

std::string AzerothFriendActionDispatcher::ExportCatalog(Player* bot)
{
#if !HAVE_TORTOISEBOTS
    (void)bot;
    return "TortoiseBots support not compiled.";
#else
    if (!bot)
        return "No bot.";
    return AzerothFriendPlayerbotActions::Describe(bot);
#endif
}

bool AzerothFriendActionDispatcher::IsCorpseUnreachable(uint32 corpseGuid) const
{
    auto it = _unreachableCorpses.find(corpseGuid);
    return it != _unreachableCorpses.end() && sWorld.GetGameTime() < it->second;
}

void AzerothFriendActionDispatcher::MarkCorpseUnreachable(uint32 corpseGuid, uint32 cooldownSeconds)
{
    _unreachableCorpses[corpseGuid] = sWorld.GetGameTime() + cooldownSeconds;
}

void AzerothFriendActionDispatcher::RecordLifecycleEvent(
    uint32 botGuid, uint64 actionId, std::string const& planId,
    uint8 stepIndex, uint8 totalSteps, std::string const& actionType,
    std::string const& authority, uint32 controlRevision,
    std::string const& kind, std::string const& outcomeCode,
    std::string const& detail)
{
    if (botGuid == 0)
        return;

    AFActionLifecycleEvent ev;
    ev.timestamp = sWorld.GetGameTime();
    ev.botGuid = botGuid;
    ev.actionId = actionId;
    ev.planId = planId;
    ev.stepIndex = stepIndex;
    ev.totalSteps = totalSteps;
    ev.actionType = actionType;
    ev.authority = authority;
    ev.controlRevision = controlRevision;
    ev.kind = kind;
    ev.outcomeCode = outcomeCode;
    ev.detail = detail.size() > kMaxEventDetailChars ? detail.substr(0, kMaxEventDetailChars) : detail;

    {
        std::lock_guard<std::mutex> lock(_eventsMutex);
        BotEventRing& ring = _botEvents[botGuid];
        ev.seq = ring.nextSeq++;
        if (ring.events.size() >= kMaxBotLifecycleEvents)
            ring.events.pop_front();
        ring.events.push_back(ev);
    }

    AzerothFriend::BotControlRecord control;
    if (!sAFLiveState->GetBotControl(botGuid, control) || !control.masterGuid)
        return;
    Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid));
    Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, control.masterGuid));
    std::string denyReason;
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason))
        return;

    for (char& ch : ev.detail)
        if (ch == '|' || ch == '\r' || ch == '\n')
            ch = ' ';
    AzerothFriendShared::SendTelemetry(bot, "FRIEND_EVENT",
        fmt::format("Bot: {}|Seq: {}|Kind: {}|Outcome_Code: {}|Action_Type: {}|Plan_Id: {}|Step_Index: {}|Control_Revision: {}|Detail: {}",
            bot->GetName(), ev.seq, ev.kind, ev.outcomeCode, ev.actionType, ev.planId,
            ev.stepIndex, ev.controlRevision, ev.detail), owner);
}

AFActionEventPage AzerothFriendActionDispatcher::GetBotEvents(uint32 botGuid, uint64 sinceSeq, uint32 limit) const
{
    AFActionEventPage page;
    page.botGuid = botGuid;
    page.nextSeq = sinceSeq;

    uint32 const boundedLimit = std::max<uint32>(1, std::min<uint32>(256, limit));
    std::lock_guard<std::mutex> lock(_eventsMutex);
    auto it = _botEvents.find(botGuid);
    if (it == _botEvents.end())
        return page;

    BotEventRing const& ring = it->second;
    uint64 const lastSeq = ring.nextSeq > 1 ? (ring.nextSeq - 1) : 0;
    page.lastSeq = lastSeq;
    page.oldestSeq = ring.events.empty() ? (lastSeq + 1) : ring.events.front().seq;

    if (sinceSeq > lastSeq)
    {
        page.nextSeq = lastSeq;
        return page;
    }

    page.dropped = (sinceSeq + 1) < page.oldestSeq;
    for (AFActionLifecycleEvent const& ev : ring.events)
    {
        if (ev.seq <= sinceSeq)
            continue;
        if (page.events.size() >= boundedLimit)
        {
            page.more = true;
            break;
        }
        page.nextSeq = ev.seq;
        page.events.push_back(ev);
    }
    return page;
}

std::string AzerothFriendActionDispatcher::GetBotEventsJson(uint32 botGuid, uint64 sinceSeq, uint32 limit) const
{
    AFActionEventPage const page = GetBotEvents(botGuid, sinceSeq, limit);
    std::string out = fmt::format(
        "{{\"bot_guid\":{},\"since\":{},\"next\":{},\"oldest\":{},\"last\":{},\"dropped\":{},\"more\":{},\"events\":[",
        page.botGuid, sinceSeq, page.nextSeq, page.oldestSeq, page.lastSeq,
        page.dropped ? "true" : "false", page.more ? "true" : "false");

    for (size_t i = 0; i < page.events.size(); ++i)
    {
        AFActionLifecycleEvent const& ev = page.events[i];
        if (i > 0)
            out += ',';
        out += fmt::format(
            "{{\"seq\":{},\"ts\":{},\"bot_guid\":{},\"action_id\":{},\"plan_id\":\"{}\","
            "\"step_index\":{},\"total_steps\":{},\"action\":\"{}\",\"authority\":\"{}\","
            "\"control_revision\":{},\"kind\":\"{}\",\"outcome_code\":\"{}\",\"detail\":\"{}\"}}",
            ev.seq, static_cast<int64>(ev.timestamp), ev.botGuid, ev.actionId,
            EscapeJson(ev.planId), static_cast<uint32>(ev.stepIndex), static_cast<uint32>(ev.totalSteps),
            EscapeJson(ev.actionType), EscapeJson(ev.authority), ev.controlRevision,
            EscapeJson(ev.kind), EscapeJson(ev.outcomeCode), EscapeJson(ev.detail));
    }
    out += "]}";
    return out;
}
