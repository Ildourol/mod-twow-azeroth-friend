#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEncounterRunner.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendPlanClaim.h"
#include "AzerothFriendPlanSteps.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "Database/DBCStores.h"
#include "Database/DBCStructure.h"
#include "Database/DatabaseEnv.h"
#include "Database/DatabaseImpl.h"
#include "Database/SqlOperations.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/Item.h"
#include "SharedDefines.h"
#include "World.h"
#if HAVE_TORTOISEBOTS
#include "Group/Group.h"
#include "ai/playerbot/ChatHelper.h"
#include "ai/playerbot/PlayerbotDbStore.h"
#include "ai/playerbot/strategy/generic/ClassChoicePolicy.h"
#include "ai/playerbot/strategy/paladin/PaladinBlessingOrderPolicy.h"
#include "ai/playerbot/strategy/shaman/ShamanTotemCommandPolicy.h"
#include "ai/playerbot/strategy/shaman/ShamanTotemGroupPolicy.h"
#endif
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

    std::string TrimDispatcherCopy(std::string const& input)
    {
        size_t start = 0;
        while (start < input.size() && std::isspace(static_cast<unsigned char>(input[start])))
            ++start;
        size_t end = input.size();
        while (end > start && std::isspace(static_cast<unsigned char>(input[end - 1])))
            --end;
        return input.substr(start, end - start);
    }

    std::string ToLowerDispatcherCopy(std::string input)
    {
        std::transform(input.begin(), input.end(), input.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return input;
    }

    std::string CleanAttackTargetName(std::string const& input)
    {
        std::string out = TrimDispatcherCopy(input);
        auto stripTrailingPunct = [&]() {
            while (!out.empty() &&
                   (out.back() == '.' || out.back() == '!' || out.back() == ',' ||
                    out.back() == ';' || out.back() == ':'))
            {
                out = TrimDispatcherCopy(out.substr(0, out.size() - 1));
            }
        };
        stripTrailingPunct();
        for (int pass = 0; pass < 2; ++pass)
        {
            std::string const lower = ToLowerDispatcherCopy(out);
            bool stripped = false;
            for (char const* article : { "the ", "a ", "an ", "some " })
            {
                size_t const len = std::char_traits<char>::length(article);
                if (lower.size() >= len && lower.compare(0, len, article) == 0)
                {
                    out = TrimDispatcherCopy(out.substr(len));
                    stripped = true;
                    break;
                }
            }
            if (!stripped)
                break;
        }
        stripTrailingPunct();
        return out;
    }

    std::string ExtractJsonOrRawParam(std::string const& paramsJson,
                                      std::initializer_list<char const*> keys)
    {
        std::string const trimmed = TrimDispatcherCopy(paramsJson);
        if (trimmed.empty())
            return "";
        if (trimmed.front() != '{')
            return trimmed;
        for (char const* key : keys)
        {
            std::string val = TrimDispatcherCopy(ExtractJsonString(trimmed, key));
            if (!val.empty())
                return val;
        }
        return "";
    }

    bool TryExtractJsonUint(std::string const& json, std::string const& key, uint32& outVal, bool& outPresent);

    bool TryExtractJsonOrRawUint(std::string const& paramsJson, char const* key, uint32& outVal)
    {
        std::string const trimmed = TrimDispatcherCopy(paramsJson);
        if (trimmed.empty())
            return false;
        if (trimmed.front() == '{')
        {
            bool present = false;
            return TryExtractJsonUint(trimmed, key, outVal, present) && present;
        }
        for (unsigned char ch : trimmed)
        {
            if (!std::isdigit(ch))
                return false;
        }
        try
        {
            size_t pos = 0;
            unsigned long long parsed = std::stoull(trimmed, &pos, 10);
            if (pos != trimmed.size() || parsed > std::numeric_limits<uint32>::max())
                return false;
            outVal = static_cast<uint32>(parsed);
            return true;
        }
        catch (...)
        {
            return false;
        }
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

        if (!sAFLiveState || !sAFLiveState->GetBotControl(botGuid, outControl) || !outControl.enabled)
        {
            outOutcomeCode = "rejected_control_disabled";
            outReason = "Rejected: bot control is disabled or unavailable.";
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
    AzerothFriendEncounterRunner::ClearAll();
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
        AzerothFriendEncounterRunner::ClearAll();
        return;
    }

    AzerothFriendEncounterRunner::Update(diff);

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
        BotActiveAction& active = it->second;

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

        if ((active.kind == AFStepKind::Move || active.kind == AFStepKind::Wait) &&
            AzerothFriendAiControl::IsInCombatSupremacy(bot))
        {
            std::string const detail = "Step preempted by combat.";
            CancelAzerothFriendPlanStep(bot, active);
            if (active.leased)
                AzerothFriendAiControl::Release(bot, detail);
            if (!active.claimToken.empty())
            {
                WriteTokenGuardedStatus(active.actionId, active.claimToken, "interrupted",
                                        active.actionType, "interrupted_combat", detail);
            }
            RecordLifecycleEvent(botGuid, active.actionId, active.planId, active.stepIndex,
                                 active.totalSteps, active.actionType, active.authority,
                                 active.controlRevision, "plan_interrupted",
                                 "interrupted_combat", detail);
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

        if (active.kind == AFStepKind::Move && (now - active.lastProgressCheck) >= 3)
        {
            float const prevDistToTarget = std::hypot(active.lastCheckX - active.targetX,
                                                      active.lastCheckY - active.targetY);
            float const currDistToTarget = std::hypot(bot->GetPositionX() - active.targetX,
                                                      bot->GetPositionY() - active.targetY);
            float const approachDist = prevDistToTarget - currDistToTarget;
            active.lastProgressCheck = now;
            if (approachDist >= 1.5f)
            {
                active.lastCheckX = bot->GetPositionX();
                active.lastCheckY = bot->GetPositionY();
                uint32 const maxTimeout = std::max<uint32>(1, sAzerothFriendConfig->actionStepTimeoutSeconds);
                uint32 const hardCapSeconds = std::max<uint32>(maxTimeout, std::min<uint32>(maxTimeout * 4, 60));
                time_t hardCap = active.startTime + static_cast<time_t>(hardCapSeconds);
                if (active.expiresAt > 0)
                    hardCap = std::min(hardCap, active.expiresAt);
                if (active.deadline > hardCap)
                    active.deadline = hardCap;
                time_t const extendedDeadline = std::min(hardCap, now + static_cast<time_t>(maxTimeout));
                if (extendedDeadline > active.deadline)
                {
                    active.deadline = extendedDeadline;
                    if (active.leased && active.deadline > now)
                    {
                        uint32 const remSeconds = static_cast<uint32>(active.deadline - now) + 2;
                        AzerothFriendAiControl::Acquire(bot, remSeconds);
                    }
                }
            }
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

        if (!rec.enabled || rec.masterGuid == 0)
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

        bool const requireBridge = false;
        std::string const cleanupSql = BuildAzerothFriendPlanCleanupSql(
            rec.botGuid, sAzerothFriendConfig->autonomyEnable,
            sAzerothFriendConfig->multiActionPlanMaxSteps, requireBridge);
        std::string const updateSql = BuildAzerothFriendPlanClaimSql(
            escapedToken, rec.botGuid, sAzerothFriendConfig->autonomyEnable,
            sAzerothFriendConfig->multiActionPlanMaxSteps, requireBridge);

        std::string const selectSql = fmt::format(
            "SELECT id, plan_id, step_index, total_steps, action_type, params_json, "
            "       control_revision, authority, origin_event_id, origin_source_guid, "
            "       COALESCE(UNIX_TIMESTAMP(expires_at), 0), claim_token "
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
    {
        if (res)
        {
            Field* staleFields = res->Fetch();
            uint64 const staleActionId = staleFields[0].GetUInt64();
            std::string const stalePlanId = staleFields[1].GetCppString();
            uint8 const staleStepIndex = staleFields[2].GetUInt8();
            uint8 const staleTotalSteps = staleFields[3].GetUInt8();
            std::string const staleActionType = staleFields[4].GetCppString();
            uint32 const staleRevision = staleFields[6].GetUInt32();
            std::string const staleAuthority = staleFields[7].GetCppString();
            std::string const staleClaimToken = staleFields[11].GetCppString();
            std::string const detail = "Action claim callback arrived after pending claim entry was removed.";
            WriteTokenGuardedStatus(staleActionId, staleClaimToken, "interrupted", staleActionType,
                                    "interrupted_stale_claim", detail);
            RecordLifecycleEvent(botGuid, staleActionId, stalePlanId, staleStepIndex, staleTotalSteps,
                                 staleActionType, staleAuthority, staleRevision, "plan_interrupted",
                                 "interrupted_stale_claim", detail);
        }
        return;
    }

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
        else if (actionType == "release" || actionType == "revive" ||
                 actionType == "self_res" || actionType == "corpse_run")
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
        else if (actionType == "ready" || actionType == "leave_group" ||
                 actionType == "give_leader" || actionType == "share_quest")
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
        else if (actionType == "follow" || actionType == "follow_target" || actionType == "stay" || actionType == "stop" ||
                 actionType == "come" || actionType == "guard" || actionType == "guard_set" ||
                 actionType == "position_reset" || actionType == "free" ||
                 actionType == "flee" || actionType == "runaway" || actionType == "go_to" ||
                 actionType == "roam_nearby" || actionType == "wander" || actionType == "travel_to" ||
                 actionType == "disperse" || actionType == "disperse_disable" ||
                 actionType == "grind" || actionType == "grind_nearby" || actionType == "hunt_start" ||
                 actionType == "formation" || actionType == "stance" ||
                 actionType == "attack" || actionType == "attack_my_target" || actionType == "attack_rti" ||
                 actionType == "stop_combat" || actionType == "interrupt" || actionType == "assist" ||
                 actionType == "focus_skull" || actionType == "mark_rti" || actionType == "pull" ||
                 actionType == "pull_back" || actionType == "pull_rti" || actionType == "end_pull" ||
                 actionType == "engage" || actionType == "spread" || actionType == "cc_mark" ||
                 actionType == "cc" || actionType == "sap" || actionType == "max_dps" ||
                 actionType == "combat_range" || actionType == "behind" || actionType == "tank_face" ||
                 actionType == "boost" || actionType == "cast" || actionType == "cast_on" ||
                 actionType == "pet_attack" || actionType == "use_trinket" || actionType == "racial" ||
                 actionType == "pet_summon" || actionType == "pet_stance" || actionType == "pet_autocast" ||
                 actionType == "soulstone" || actionType == "talk_to" || actionType == "interact" ||
                 actionType == "use_object" || actionType == "turn_in_quest" || actionType == "choose_reward" ||
                 actionType == "trainer" || actionType == "trainer_learn" ||
                 actionType == "loot" || actionType == "loot_all" || actionType == "loot_nearest" ||
                 actionType == "gather" || actionType == "open_loot" ||
                 actionType == "eat_drink" || actionType == "food" || actionType == "drink" ||
                 actionType == "buff" || actionType == "rebuff" || actionType == "cure" || actionType == "dispel" ||
                 actionType == "tavern_rest" || actionType == "campfire_cook" ||
                 actionType == "healing_potion" || actionType == "mana_potion" || actionType == "healthstone" ||
                 actionType == "set_home" || actionType == "hearthstone" || actionType == "mount" ||
                 actionType == "autogear" || actionType == "equip_upgrades" || actionType == "open_items" ||
                 actionType == "sell" || actionType == "buy" || actionType == "buy_back" ||
                 actionType == "repair" || actionType == "taxi" || actionType == "give_gold" ||
                 actionType == "outfit" || actionType == "maintenance" ||
                 actionType == "duel_start" || actionType == "attack_duel_opponent" ||
                 actionType == "trade" || actionType == "trade_start" || actionType == "use_item_on" ||
                 actionType == "greet")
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
                 actionType == "drink" || actionType == "buff" || actionType == "rebuff" ||
                 actionType == "wander" || actionType == "travel_to" || actionType == "pet_summon" ||
                 actionType == "talk_to" || actionType == "interact" || actionType == "use_object" ||
                 actionType == "turn_in_quest" || actionType == "choose_reward" ||
                 actionType == "trainer" || actionType == "trainer_learn" ||
                 actionType == "loot" || actionType == "loot_all" || actionType == "loot_nearest" ||
                 actionType == "gather" || actionType == "open_loot" ||
                 actionType == "tavern_rest" || actionType == "campfire_cook" ||
                 actionType == "set_home" || actionType == "hearthstone" ||
                 actionType == "autogear" || actionType == "equip_upgrades" || actionType == "open_items" ||
                 actionType == "sell" || actionType == "buy" || actionType == "buy_back" ||
                 actionType == "repair" || actionType == "taxi" || actionType == "give_gold" ||
                 actionType == "outfit" || actionType == "maintenance" ||
                 actionType == "duel_start" || actionType == "trade" || actionType == "trade_start" ||
                 actionType == "use_item_on") && bot->IsInCombat())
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
        else if (actionType == "craft" || actionType == "bank" || actionType == "bank_deposit" ||
                 actionType == "bank_withdraw" || actionType == "guild_bank" ||
                 actionType == "mail" || actionType == "mail_check" ||
                 actionType == "mail_send" || actionType == "send_mail" ||
                 actionType == "auction_sell" || actionType == "use_item" ||
                 actionType == "equip_item" || actionType == "equip" ||
                 actionType == "unequip" || actionType == "disenchant_item" ||
                 actionType == "destroy_item" || actionType == "trade_item")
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
#if HAVE_TORTOISEBOTS
            if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
            {
                if (auto* context = ai->GetAiObjectContext())
                {
                    if (auto* explicitTarget = context->GetValue<ObjectGuid>("explicit attack target"))
                        active.engagementTarget = explicitTarget->Get();
                }
            }
#endif
            if (!active.engagementTarget)
                active.engagementTarget = bot->GetSelectionGuid();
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
    AzerothFriendEncounterRunner::ClearBot(botGuid);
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
        AzerothFriendEncounterRunner::CancelRunnerForOrder(bot, "follow order", true);
        bool const ok = AzerothFriendBotController::Follow(bot, ai->GetLiveMaster());
        outMessage = ok ? "follow dispatched." : "follow failed.";
        return ok;
    }

    if (actionType == "stay" || actionType == "stop")
    {
        AzerothFriendHunt::CancelHuntForOrder(bot, actionType + " order", false);
        AzerothFriendEncounterRunner::CancelRunnerForOrder(bot, actionType + " order", true);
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

    if (actionType == "follow_target")
    {
        std::string const targetPlayer = ExtractJsonOrRawParam(paramsJson, { "player", "target", "name" });
        return AzerothFriendBotController::FollowTarget(bot, ai->GetLiveMaster(), targetPlayer, outMessage);
    }

    if (actionType == "guard_set")
    {
        std::string act = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "action" }));
        if (act.empty())
            act = "set";
        if (act != "set" && act != "reset" && act != "?")
        {
            outMessage = "guard_set action must be set, reset, or ?.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "position", "guard " + act);
        outMessage = ok ? ("guard_set (" + act + ") dispatched.") : "guard_set failed.";
        return ok;
    }

    if (actionType == "position_reset")
    {
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "position", "guard reset");
        outMessage = ok ? "position_reset dispatched." : "position_reset failed.";
        return ok;
    }

    if (actionType == "formation")
    {
        std::string const form = ExtractJsonOrRawParam(paramsJson, { "formation" });
        if (form.empty())
        {
            outMessage = "formation requires formation parameter.";
            return false;
        }
        return AzerothFriendBotController::SetFormation(bot, form, outMessage);
    }

    if (actionType == "stance")
    {
        std::string const stance = ExtractJsonOrRawParam(paramsJson, { "stance" });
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
        std::string targetName = CleanAttackTargetName(
            ExtractJsonOrRawParam(paramsJson, { "name", "target", "creature" }));
        if (!targetName.empty())
        {
            if (!bot->GetMap())
            {
                outMessage = "attack: bot has no map.";
                return false;
            }
            std::string const targetLower = ToLowerDispatcherCopy(targetName);
            constexpr float kAttackNameSearchRange = 100.0f;
            std::list<Unit*> nearby;
            MaNGOS::AnyUnitInObjectRangeCheck check(bot, kAttackNameSearchRange);
            MaNGOS::UnitListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
            Cell::VisitGridObjects(bot, searcher, kAttackNameSearchRange);
            Unit* best = nullptr;
            float bestDist = 9999.0f;
            for (Unit* u : nearby)
            {
                if (!u || u == bot || !u->IsInWorld() || u->GetMap() != bot->GetMap() ||
                    !u->IsAlive() || !bot->IsValidAttackTarget(u) || bot->IsFriendlyTo(u))
                    continue;
                if (u->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE))
                    continue;
                if (Creature* c = u->ToCreature())
                {
                    if (c->IsInEvadeMode() || c->IsEvadeBecauseTargetNotReachable())
                        continue;
                    if (CreatureInfo const* info = c->GetCreatureInfo())
                    {
                        if (info->type == CREATURE_TYPE_CRITTER)
                            continue;
                    }
                }
                std::string const uname = ToLowerDispatcherCopy(u->GetName());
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
        AzerothFriendEncounterRunner::CancelRunnerForOrder(bot, "stop_combat order", true);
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
        std::string const mark = ExtractJsonOrRawParam(paramsJson, { "mark" });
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

    if (actionType == "rti" || actionType == "rti_cc")
    {
        std::string mark = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "mark" }));
        if (mark == "clear")
            mark = "none";
        if (!mark.empty() && mark != "?" && mark != "none" && mark != "skull" && mark != "cross" &&
            mark != "square" && mark != "moon" && mark != "triangle" && mark != "diamond" &&
            mark != "circle" && mark != "star")
        {
            outMessage = actionType + " mark must be skull, cross, square, moon, triangle, diamond, circle, star, none, or ?.";
            return false;
        }
        std::string const param = (actionType == "rti_cc")
            ? ("cc " + (mark.empty() ? std::string("?") : mark))
            : (mark.empty() ? std::string("?") : mark);
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "rti", param);
        outMessage = ok ? (actionType + " (" + param + ") dispatched.") : (actionType + " failed.");
        return ok;
    }

    if (actionType == "mark_rti")
    {
        std::string const mode = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "mode" }));
        if (mode == "on" || mode == "off" || mode == "toggle")
            return AzerothFriendBotController::ToggleCombatBehavior(bot, actionType, mode, outMessage);
        if (!mode.empty() && mode != "now" && mode != "mark")
        {
            outMessage = "mark_rti mode must be on, off, toggle, or now.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "mark rti");
        outMessage = ok ? "mark_rti marked lowest health attacker." : "mark_rti: no unmarked attacker or not in group.";
        return ok;
    }

    if (actionType == "aoe" || actionType == "aoe_fear" || actionType == "auto_cc" ||
        actionType == "focus_fire" || actionType == "focus_heal" || actionType == "kite" ||
        actionType == "potions" || actionType == "mimic_consumables")
    {
        std::string const mode = ExtractJsonOrRawParam(paramsJson, { "mode" });
        return AzerothFriendBotController::ToggleCombatBehavior(bot, actionType, mode, outMessage);
    }

    if (actionType == "cure" || actionType == "dispel")
    {
        std::string const mode = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "mode" }));
        if (mode == "on" || mode == "off" || mode == "toggle")
            return AzerothFriendBotController::ToggleCombatBehavior(bot, actionType, mode, outMessage);
        if (!mode.empty() && mode != "now" && mode != "cast")
        {
            outMessage = actionType + " mode must be on, off, toggle, or now.";
            return false;
        }
        static char const* const kDispelActions[] = {
            "boss tactics dispel sweep",
            "dispel magic on party", "dispel magic",
            "cleanse magic on party", "cleanse magic",
            "cleanse poison on party", "cleanse disease on party",
            "remove curse on party", "remove curse",
            "abolish poison on party", "abolish poison",
            "cure poison on party", "cure poison",
            "cure disease on party", "cure disease",
            "purify poison on party", "purify disease on party"
        };
        for (char const* act : kDispelActions)
        {
            if (AzerothFriendPlayerbotActions::DoAction(bot, act))
            {
                outMessage = actionType + " dispatched (" + std::string(act) + ").";
                return true;
            }
        }
        if (ai->HasStrategy("cure", BotState::BOT_STATE_COMBAT) ||
            ai->HasStrategy("cure", BotState::BOT_STATE_NON_COMBAT))
        {
            outMessage = actionType + ": no active debuff needed dispelling; cure strategy active.";
            return true;
        }
        ai->ChangeStrategy("+cure", BotState::BOT_STATE_COMBAT);
        ai->ChangeStrategy("+cure", BotState::BOT_STATE_NON_COMBAT);
        if (ai->HasStrategy("cure", BotState::BOT_STATE_COMBAT) ||
            ai->HasStrategy("cure", BotState::BOT_STATE_NON_COMBAT))
        {
            outMessage = actionType + ": enabled automatic cure strategy.";
            return true;
        }
        outMessage = actionType + ": this companion cannot cure or dispel debuffs.";
        return false;
    }

    if (actionType == "wait_attack_time")
    {
        uint32 seconds = 0;
        if (!TryExtractJsonOrRawUint(paramsJson, "seconds", seconds) || seconds > 99)
        {
            outMessage = "wait_attack_time requires seconds between 0 and 99.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "wait for attack time", std::to_string(seconds));
        outMessage = ok ? ("wait_attack_time set to " + std::to_string(seconds) + "s.") : "wait_attack_time failed.";
        return ok;
    }

    if (actionType == "combat_range")
    {
        std::string rangeType = ToLowerDispatcherCopy(ExtractJsonString(paramsJson, "type"));
        float yards = 0.0f;
        bool hasYards = false;
        if (!TryExtractJsonFiniteFloat(paramsJson, "yards", yards, hasYards))
        {
            outMessage = "combat_range invalid yards parameter.";
            return false;
        }
        std::string param;
        std::string const raw = TrimDispatcherCopy(paramsJson);
        if (!hasYards && rangeType.empty() && !raw.empty() && raw.front() != '{')
        {
            if (raw == "?")
            {
                param = "?";
            }
            else if (raw.find(' ') != std::string::npos)
            {
                param = raw;
            }
            else
            {
                try
                {
                    float const parsed = std::stof(raw);
                    if (std::isfinite(parsed) && parsed >= 1.0f && parsed <= 100.0f)
                        param = "attack " + std::to_string(parsed);
                }
                catch (...)
                {
                }
                if (param.empty())
                    param = raw + " ?";
            }
        }
        else if (hasYards)
        {
            if (yards < 1.0f || yards > 100.0f)
            {
                outMessage = "combat_range yards must be between 1 and 100.";
                return false;
            }
            if (rangeType.empty())
                rangeType = "attack";
            param = rangeType + " " + std::to_string(yards);
        }
        else
        {
            param = rangeType.empty() ? "?" : (rangeType + " ?");
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "range", param);
        outMessage = ok ? ("combat_range (" + param + ") dispatched.") : "combat_range failed.";
        return ok;
    }

    if (actionType == "boost_target" || actionType == "buff_target" || actionType == "revive_target")
    {
        std::string targetPlayer = ExtractJsonOrRawParam(paramsJson, { "player", "target", "name" });
        if (targetPlayer.empty())
            targetPlayer = "?";
        char const* pbAction = (actionType == "boost_target") ? "boost targets"
                             : (actionType == "buff_target") ? "buff targets"
                             : "revive targets";
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, pbAction, targetPlayer);
        outMessage = ok ? (actionType + " (" + targetPlayer + ") dispatched.") : (actionType + " failed.");
        return ok;
    }

    if (actionType == "save_mana")
    {
        std::string level = TrimDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "level" }));
        if (level.empty())
            level = "?";
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "save mana", level);
        outMessage = ok ? ("save_mana (" + level + ") dispatched.") : "save_mana failed.";
        return ok;
    }

    if (actionType == "pet_stance")
    {
        std::string const stance = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "stance" }));
        if (stance != "aggressive" && stance != "defensive" && stance != "passive")
        {
            outMessage = "pet_stance requires aggressive, defensive, or passive.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "pet", stance);
        outMessage = ok ? ("pet_stance set to " + stance + ".") : "pet_stance failed (no active pet).";
        return ok;
    }

    if (actionType == "pet_autocast")
    {
        std::string const spell = TrimDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "spell" }));
        if (spell.empty())
        {
            outMessage = "pet_autocast requires a pet spell name.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "pet", "autocast " + spell);
        outMessage = ok ? ("pet_autocast toggled for " + spell + ".") : ("pet_autocast failed for " + spell + ".");
        return ok;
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

    if (actionType == "buff")
    {
        bool const listed = AzerothFriendPlayerbotActions::DoAction(bot, "buff");
        std::string rebuffMsg;
        bool rebuffed = false;
        if (!bot->IsInCombat())
            rebuffed = AzerothFriendBotController::Rebuff(bot, rebuffMsg);
        if (listed || rebuffed)
        {
            outMessage = !rebuffMsg.empty() ? rebuffMsg : "buff dispatched.";
            return true;
        }
        outMessage = "buff failed.";
        return false;
    }

    if (actionType == "rebuff")
        return AzerothFriendBotController::Rebuff(bot, outMessage);

    if (actionType == "ready")
        return AzerothFriendBotController::ReadyCheck(bot, outMessage);

    if (actionType == "release")
        return AzerothFriendBotController::ReleaseSpirit(bot, outMessage);

    if (actionType == "revive" || actionType == "corpse_run")
        return AzerothFriendBotController::CorpseRun(bot, outMessage);

    if (actionType == "buy_back")
    {
        std::string const item = ExtractJsonOrRawParam(paramsJson, { "item" });
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "buy back", item);
        outMessage = ok ? "buy_back dispatched." : "buy_back failed (no vendor or buyback item).";
        return ok;
    }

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

    if (actionType == "gather_start")
    {
        std::string kind = ExtractJsonString(paramsJson, "kind");
        if (kind.empty())
            kind = "all";
        uint32 durationSeconds = AzerothFriendProfessions::kDefaultFishingDurationSeconds;
        bool hasDuration = false;
        if (!TryExtractJsonUint(paramsJson, "duration_seconds", durationSeconds, hasDuration))
        {
            outMessage = "gather_start invalid duration_seconds parameter.";
            return false;
        }
        float radius = 45.0f;
        bool hasRadius = false;
        if (!TryExtractJsonFiniteFloat(paramsJson, "radius", radius, hasRadius))
        {
            outMessage = "gather_start invalid radius parameter.";
            return false;
        }
        return AzerothFriendProfessions::StartGather(
            ai->GetLiveMaster(), bot, kind,
            hasDuration ? durationSeconds : AzerothFriendProfessions::kDefaultFishingDurationSeconds,
            hasRadius ? radius : 45.0f, outMessage);
    }

    if (actionType == "gather_status")
        return AzerothFriendProfessions::GatherStatus(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "gather_cancel")
        return AzerothFriendProfessions::CancelGather(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "loot_sweep")
    {
        float radius = 40.0f;
        bool hasRadius = false;
        if (!TryExtractJsonFiniteFloat(paramsJson, "radius", radius, hasRadius))
        {
            outMessage = "loot_sweep invalid radius parameter.";
            return false;
        }
        return AzerothFriendProfessions::LootSweep(ai->GetLiveMaster(), bot, hasRadius ? radius : 40.0f, outMessage);
    }

    if (actionType == "go_to")
    {
        uint32 targetGuid = 0;
        bool hasGuid = false;
        if (!TryExtractJsonUint(paramsJson, "guid", targetGuid, hasGuid))
        {
            outMessage = "go_to invalid guid parameter.";
            return false;
        }
        float range = 2.5f;
        bool hasRange = false;
        if (!TryExtractJsonFiniteFloat(paramsJson, "range", range, hasRange))
        {
            outMessage = "go_to invalid range parameter.";
            return false;
        }
        range = std::clamp(range, 1.0f, 30.0f);
        if (hasGuid && targetGuid > 0 && bot->GetMap())
        {
            if (Unit* u = bot->GetMap()->GetUnit(ObjectGuid(HIGHGUID_UNIT, targetGuid)))
            {
                bool const ok = AzerothFriendPlayerbotActions::MoveToCoords(
                    bot, u->GetPositionX(), u->GetPositionY(), u->GetPositionZ(), range);
                outMessage = ok ? "go_to moving to unit." : "go_to could not path to unit.";
                return ok;
            }
            if (Player* p = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, targetGuid)))
            {
                if (p->GetMap() == bot->GetMap())
                {
                    bool const ok = AzerothFriendPlayerbotActions::MoveToCoords(
                        bot, p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), range);
                    outMessage = ok ? "go_to moving to player." : "go_to could not path to player.";
                    return ok;
                }
            }
        }
        std::string target = ExtractJsonString(paramsJson, "target");
        if (target.empty())
            target = ExtractJsonString(paramsJson, "name");
        if (target.empty())
        {
            outMessage = "go_to requires guid or target name.";
            return false;
        }
        return AzerothFriendBotController::TalkToNpc(bot, ai->GetLiveMaster(), target, "", outMessage);
    }

    if (actionType == "travel_to")
    {
        std::string dest = ExtractJsonOrRawParam(paramsJson, { "destination", "target", "name" });
        if (dest.empty())
        {
            outMessage = "travel_to requires a destination.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "go", "travel " + dest);
        if (ok)
            ai->ChangeStrategy("+travel once,-stay", BotState::BOT_STATE_NON_COMBAT);
        outMessage = ok ? ("travel_to requested: " + dest) : ("travel_to could not find destination: " + dest);
        return ok;
    }

    if (actionType == "roam_nearby")
    {
        float radius = 12.0f;
        bool hasRadius = false;
        std::string const trimmed = TrimDispatcherCopy(paramsJson);
        if (!trimmed.empty() && trimmed.front() != '{')
        {
            try
            {
                size_t pos = 0;
                float parsed = std::stof(trimmed, &pos);
                if (pos == trimmed.size() && std::isfinite(parsed))
                {
                    radius = parsed;
                    hasRadius = true;
                }
            }
            catch (...)
            {
                outMessage = "roam_nearby invalid radius parameter.";
                return false;
            }
        }
        else if (!TryExtractJsonFiniteFloat(paramsJson, "radius", radius, hasRadius))
        {
            outMessage = "roam_nearby invalid radius parameter.";
            return false;
        }

        ai->ChangeStrategy("+wander,-follow,-guard,-stay,-passive", BotState::BOT_STATE_NON_COMBAT);
        ai->ChangeStrategy("-follow,-guard,-stay,-passive", BotState::BOT_STATE_COMBAT);
        ai->ChangeStrategy("-follow,-guard,-stay,-passive", BotState::BOT_STATE_REACTION);
        return AzerothFriendBotController::RoamNearby(bot, radius, hasRadius, outMessage);
    }

    if (actionType == "behind")
    {
        ai->ChangeStrategy("+behind", BotState::BOT_STATE_COMBAT);
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "set behind");
        outMessage = ok ? "behind enabled and positioned." : "behind strategy enabled.";
        return true;
    }

    if (actionType == "tank_face")
    {
        ai->ChangeStrategy("+tank face", BotState::BOT_STATE_COMBAT);
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "tank face away");
        outMessage = ok ? "tank_face enabled and oriented." : "tank_face strategy enabled.";
        return true;
    }

    if (actionType == "disperse")
    {
        float dist = 8.0f;
        bool hasDist = false;
        if (!TryExtractJsonFiniteFloat(paramsJson, "distance", dist, hasDist))
        {
            outMessage = "disperse invalid distance parameter.";
            return false;
        }
        dist = hasDist ? std::clamp(dist, 2.0f, 25.0f) : 8.0f;
        ai->GetAiObjectContext()->GetValue<float>("spread distance")->Set(dist);
        ai->ChangeStrategy("+spread", BotState::BOT_STATE_COMBAT);
        outMessage = fmt::format("disperse set to {:.1f}y.", dist);
        return true;
    }

    if (actionType == "disperse_disable")
    {
        ai->GetAiObjectContext()->GetValue<float>("spread distance")->Set(-1.0f);
        ai->ChangeStrategy("-spread", BotState::BOT_STATE_COMBAT);
        outMessage = "disperse disabled.";
        return true;
    }

    if (actionType == "class_choice")
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, outMessage))
            return false;
        std::string kind = ExtractJsonString(paramsJson, "kind");
        std::string value = ExtractJsonString(paramsJson, "value");
        std::transform(kind.begin(), kind.end(), kind.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        int const kindIdx = ai::ChoiceKindIndex(kind);
        if (kindIdx < 0 || !ai::IsChoiceWord(kindIdx, value))
        {
            outMessage = "class_choice invalid kind or value.";
            return false;
        }
        if (bot->GetClass() != ai::ChoiceKindClassId(kindIdx))
        {
            outMessage = "class_choice kind does not match bot class.";
            return false;
        }
        ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::ChoiceOrderKey(kindIdx))->Set(value);
        sPlayerbotDbStore.Save(ai);
        outMessage = fmt::format("class_choice {}={} saved.", kind, value);
        return true;
    }

    if (actionType == "blessing_assign")
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, outMessage))
            return false;
        Group* group = bot->GetGroup();
        if (!group)
        {
            outMessage = "blessing_assign requires bot to be in a group.";
            return false;
        }
        if (bot->GetClass() != CLASS_PALADIN)
        {
            outMessage = "blessing_assign requires a Paladin bot.";
            return false;
        }
        std::string target = ExtractJsonString(paramsJson, "target");
        std::string blessing = ExtractJsonString(paramsJson, "blessing");
        std::transform(target.begin(), target.end(), target.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::transform(blessing.begin(), blessing.end(), blessing.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!ai::IsBlessingOrderWord(blessing))
        {
            outMessage = "blessing_assign invalid blessing.";
            return false;
        }
        int const classIdx = ai::BlessingOrderClassIndex(target);
        if (classIdx >= 0)
        {
            ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::BlessingOrderKey(classIdx))->Set(blessing);
            sPlayerbotDbStore.Save(ai);
            outMessage = fmt::format("blessing_assign {}={}.", target, blessing);
            return true;
        }
        bool inGroup = false;
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
        {
            if (ai::BlessingOrderNamesEqual(slot.name, target))
            {
                inGroup = true;
                break;
            }
        }
        if (!inGroup)
        {
            outMessage = "blessing_assign target is neither a valid class nor a group member.";
            return false;
        }
        std::string existing = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::BlessingOrderPlayersKey())->Get();
        std::string updated = ai::SetBlessingPlayerOrder(existing, target, blessing);
        ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::BlessingOrderPlayersKey())->Set(updated);
        sPlayerbotDbStore.Save(ai);
        outMessage = fmt::format("blessing_assign {}={}.", target, blessing);
        return true;
    }

    if (actionType == "totem_preset")
    {
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, outMessage))
            return false;
        if (!bot->GetGroup())
        {
            outMessage = "totem_preset requires bot to be in a group.";
            return false;
        }
        if (bot->GetClass() != CLASS_SHAMAN)
        {
            outMessage = "totem_preset requires a Shaman bot.";
            return false;
        }
        std::string slot = ExtractJsonString(paramsJson, "slot");
        std::string value = ExtractJsonString(paramsJson, "value");
        std::transform(slot.begin(), slot.end(), slot.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (slot == "drop")
        {
            auto resolveAutoTotem = [&](int slotIdx) -> std::string
            {
                ai::TotemGroupMember members[6]{};
                std::uint32_t count = 0;
                if (Group* group = bot->GetGroup())
                {
                    for (Group::MemberSlot const& memberSlot : group->GetMemberSlots())
                    {
                        Player* member = sObjectAccessor.FindPlayer(memberSlot.guid);
                        if (!member || member == bot || !member->IsInWorld())
                            continue;
                        if (!group->SameSubGroup(bot, member))
                            continue;
                        if (member->GetMapId() != bot->GetMapId() || bot->GetDistance(member) > 100.0f)
                            continue;
                        if (!member->IsAlive())
                            continue;
                        uint8 const cls = member->GetClass();
                        bool const melee = cls == CLASS_WARRIOR || cls == CLASS_ROGUE ||
                            cls == CLASS_HUNTER ||
                            (cls == CLASS_DRUID && PlayerbotAI::IsTank(member)) ||
                            (cls == CLASS_SHAMAN && ai->IsMelee(member));
                        bool const mana = member->GetMaxPower(POWER_MANA) > 0;
                        if (count < 6)
                            members[count++] = ai::TotemGroupMember{false, melee, mana};
                    }
                }
                ai::TotemSubgroupCensus const census = ai::CountTotemSubgroup(members, count);
                switch (slotIdx)
                {
                    case 0:
                        return ai::BestEarthTotemForSubgroup(census, ai->HasSpell("strength of earth totem"));
                    case 2:
                        return ai::BestWaterTotemForSubgroup(census,
                            ai->HasSpell("mana spring totem"), ai->HasSpell("healing stream totem"));
                    case 3:
                        return ai::BestAirTotemForSubgroup(census,
                            ai->HasSpell("windfury totem"), ai->HasSpell("grace of air totem"),
                            ai->HasSpell("tranquil air totem"));
                    default:
                        return "";
                }
            };

            bool ok = false;
            for (int s = 0; s < 4; ++s)
            {
                std::string const stored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::TotemOrderKey(s))->Get();
                std::string ordered = ai::OrderedTotemForSlot(stored);
                if (ordered.empty() && (stored.empty() || stored == "auto"))
                    ordered = resolveAutoTotem(s);
                if (ordered.empty())
                    continue;
                bool slotOk = AzerothFriendPlayerbotActions::DoAction(bot, ordered);
                if (!slotOk && ordered == "fire nova totem")
                    slotOk = AzerothFriendPlayerbotActions::DoAction(bot, "fire nova");
                if (!slotOk)
                {
                    if (uint32 const spellId = AzerothFriendBotController::ResolveSpellId(bot, ordered))
                        slotOk = AzerothFriendBotController::CastSpell(bot, spellId);
                }
                ok |= slotOk;
            }
            outMessage = ok ? "totem_preset dropped configured totems." : "totem_preset could not drop totems.";
            return ok;
        }
        if (slot == "mode")
        {
            ai::TotemDropMode const mode = ai::ParseTotemDropMode(value);
            ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::TotemModeKey())->Set(ai::TotemDropModeName(mode));
            sPlayerbotDbStore.Save(ai);
            outMessage = fmt::format("totem_preset mode={}.", ai::TotemDropModeName(mode));
            return true;
        }
        if (slot == "preset")
        {
            std::string presets[4];
            if (value == "melee")
            {
                presets[0] = "strength of earth totem";
                presets[1] = "searing totem";
                presets[2] = "healing stream totem";
                presets[3] = "windfury totem";
            }
            else if (value == "caster")
            {
                presets[0] = "stoneskin totem";
                presets[1] = "searing totem";
                presets[2] = "mana spring totem";
                presets[3] = "tranquil air totem";
            }
            else if (value == "heal")
            {
                presets[0] = "stoneskin totem";
                presets[1] = "auto";
                presets[2] = "mana spring totem";
                presets[3] = "tranquil air totem";
            }
            else if (value == "auto")
            {
                presets[0] = "auto";
                presets[1] = "auto";
                presets[2] = "auto";
                presets[3] = "auto";
            }
            else
            {
                outMessage = "totem_preset preset must be melee, caster, heal, or auto.";
                return false;
            }
            for (int s = 0; s < 4; ++s)
                ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::TotemOrderKey(s))->Set(presets[s]);
            sPlayerbotDbStore.Save(ai);
            outMessage = fmt::format("totem_preset preset={} saved.", value);
            return true;
        }
        int const slotIdx = ai::TotemSlotIndex(slot);
        if (slotIdx < 0 || value.empty())
        {
            outMessage = "totem_preset invalid slot or value.";
            return false;
        }
        bool validOrder = false;
        std::string const normalized = ai::NormalizeTotemOrder(slotIdx, value, validOrder);
        if (!validOrder)
        {
            outMessage = "totem_preset invalid totem for slot.";
            return false;
        }
        ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::TotemOrderKey(slotIdx))->Set(normalized);
        sPlayerbotDbStore.Save(ai);
        outMessage = fmt::format("totem_preset {}={}.", slot, normalized.empty() ? "none" : normalized);
        return true;
    }

    if (actionType == "dungeon_step" || actionType == "dungeon_run")
    {
        std::string const mode = ToLowerDispatcherCopy(
            ExtractJsonOrRawParam(paramsJson, { "phase", "mode", "command" }));
        if (actionType == "dungeon_step" &&
            mode != "start" && mode != "run" && mode != "status" &&
            mode != "stop" && mode != "cancel" && mode != "audit" &&
            mode != "list_plans" && mode != "plans")
        {
            std::string strat = ExtractJsonOrRawParam(paramsJson, { "strategy", "mode" });
            return AzerothFriendEncounterRunner::ApplyDungeonStrategy(ai->GetLiveMaster(), bot, strat, outMessage);
        }

        if (mode == "status")
            return AzerothFriendEncounterRunner::GetStatus(ai->GetLiveMaster(), bot, outMessage);
        if (mode == "stop" || mode == "cancel")
            return AzerothFriendEncounterRunner::StopRun(ai->GetLiveMaster(), bot, "stopped by owner", outMessage);
        if (mode == "audit")
            return AzerothFriendEncounterRunner::AuditReachability(ai->GetLiveMaster(), bot, outMessage);
        if (mode == "plans" || mode == "list_plans")
            return AzerothFriendEncounterRunner::ListPlans(ai->GetLiveMaster(), bot, actionType == "dungeon_run", outMessage);

        AzerothFriendEncounterRunner::RunnerStartRequest req;
        req.planName = ExtractJsonString(paramsJson, "plan");
        if (!TryExtractJsonUint(paramsJson, "leg", req.legIndex, req.hasLegIndex) ||
            !TryExtractJsonUint(paramsJson, "step", req.stepIndex, req.hasStepIndex) ||
            !TryExtractJsonUint(paramsJson, "max_steps", req.maxSteps, req.hasMaxSteps) ||
            !TryExtractJsonUint(paramsJson, "duration_seconds", req.durationSeconds, req.hasDuration) ||
            !TryExtractJsonUint(paramsJson, "step_timeout_seconds", req.stepTimeoutSeconds, req.hasStepTimeout))
        {
            outMessage = actionType + ": invalid numeric parameter (leg, step, max_steps, duration_seconds, step_timeout_seconds).";
            return false;
        }

        if (!paramsJson.empty() &&
            (paramsJson.find("\"kill_first\"") != std::string::npos ||
             paramsJson.find("\"never_target\"") != std::string::npos ||
             paramsJson.find("\"interrupt\"") != std::string::npos ||
             paramsJson.find("\"dispel\"") != std::string::npos ||
             paramsJson.find("\"move_out\"") != std::string::npos))
        {
            std::string err;
            if (!AzerothFriendEncounterRunner::ParseEncounterRules(paramsJson, req.encounter, err))
            {
                outMessage = actionType + " encounter rules error: " + err;
                return false;
            }
        }
        return AzerothFriendEncounterRunner::StartRun(ai->GetLiveMaster(), bot, req, outMessage);
    }

    if (actionType == "encounter_rules")
    {
        std::string const mode = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "mode", "command" }));
        if (mode == "clear" || mode == "reset" || mode == "off")
            return AzerothFriendEncounterRunner::ClearEncounterRules(ai->GetLiveMaster(), bot, outMessage);
        if (mode == "status")
            return AzerothFriendEncounterRunner::GetStatus(ai->GetLiveMaster(), bot, outMessage);

        AzerothFriendEncounterRunner::EncounterRuleSet rules;
        std::string err;
        if (!AzerothFriendEncounterRunner::ParseEncounterRules(paramsJson, rules, err))
        {
            outMessage = "encounter_rules error: " + err;
            return false;
        }
        return AzerothFriendEncounterRunner::SetEncounterRules(ai->GetLiveMaster(), bot, rules, outMessage);
    }

    if (actionType == "raid_tactic")
    {
        std::string const tactic = ExtractJsonOrRawParam(paramsJson, { "tactic", "strategy" });
        return AzerothFriendEncounterRunner::ExecuteRaidTactic(ai->GetLiveMaster(), bot, tactic, paramsJson, outMessage);
    }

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

    if (actionType == "craft")
    {
        std::string item = ExtractJsonString(paramsJson, "item");
        if (item.empty())
            item = ExtractJsonString(paramsJson, "recipe");
        if (item.empty())
            item = ExtractJsonString(paramsJson, "id");
        uint32 count = 1;
        bool hasCount = false;
        if (!TryExtractJsonUint(paramsJson, "count", count, hasCount) || (hasCount && count == 0))
        {
            outMessage = "craft invalid count parameter.";
            return false;
        }
        return AzerothFriendProfessions::StartCraft(ai->GetLiveMaster(), bot, item, hasCount ? count : 1u, outMessage);
    }

    if (actionType == "craft_status")
        return AzerothFriendProfessions::CraftStatus(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "craft_cancel")
        return AzerothFriendProfessions::CancelCraft(ai->GetLiveMaster(), bot, outMessage);

    if (actionType == "bank" || actionType == "bank_deposit" || actionType == "bank_withdraw")
    {
        std::string action = (actionType == "bank_deposit") ? "deposit"
                           : (actionType == "bank_withdraw") ? "withdraw"
                           : ExtractJsonString(paramsJson, "action");
        if (action.empty())
            action = "deposit";
        std::string const item = ExtractJsonString(paramsJson, "item");
        uint32 count = 1;
        bool hasCount = false;
        if (!TryExtractJsonUint(paramsJson, "count", count, hasCount) || (hasCount && count == 0))
        {
            outMessage = actionType + " invalid count parameter.";
            return false;
        }
        return AzerothFriendProfessions::StartBankErrand(ai->GetLiveMaster(), bot, action, item, outMessage);
    }

    if (actionType == "guild_bank")
    {
        std::string action = ExtractJsonString(paramsJson, "action");
        if (action.empty())
            action = "deposit";
        std::string const item = ExtractJsonString(paramsJson, "item");
        uint32 count = 1;
        bool hasCount = false;
        if (!TryExtractJsonUint(paramsJson, "count", count, hasCount) || (hasCount && count == 0))
        {
            outMessage = "guild_bank invalid count parameter.";
            return false;
        }
        uint32 tab = 0;
        bool hasTab = false;
        if (!TryExtractJsonUint(paramsJson, "tab", tab, hasTab))
        {
            outMessage = "guild_bank invalid tab parameter.";
            return false;
        }
        return AzerothFriendProfessions::StartGuildBankErrand(
            ai->GetLiveMaster(), bot, action, item, hasTab ? tab : 0u, outMessage);
    }

    if (actionType == "mail" || actionType == "mail_check")
    {
        bool take = false;
        bool hasTake = false;
        if (!TryExtractJsonBool(paramsJson, "take", take, hasTake))
        {
            outMessage = actionType + " invalid take parameter.";
            return false;
        }
        return AzerothFriendProfessions::StartMailErrand(
            ai->GetLiveMaster(), bot, (hasTake && take) ? "take" : "check", "", "", outMessage);
    }

    if (actionType == "mail_send" || actionType == "send_mail")
    {
        std::string const recipient = ExtractJsonString(paramsJson, "recipient");
        std::string const item = ExtractJsonString(paramsJson, "item");
        std::string const moneyStr = ExtractJsonString(paramsJson, "money");
        uint32 count = 1;
        bool hasCount = false;
        if (!TryExtractJsonUint(paramsJson, "count", count, hasCount) || (hasCount && count == 0))
        {
            outMessage = actionType + " invalid count parameter.";
            return false;
        }
        uint32 copper = 0;
        bool hasCopper = false;
        if (!TryExtractJsonUint(paramsJson, "copper", copper, hasCopper))
        {
            outMessage = actionType + " invalid copper parameter.";
            return false;
        }
        if (!hasCopper && !moneyStr.empty())
        {
            try
            {
                long long const parsed = std::stoll(moneyStr);
                if (parsed > 0)
                    copper = static_cast<uint32>(parsed);
            }
            catch (...) {}
        }
        std::string const itemOrMoney = !item.empty() ? item : (copper > 0 ? std::to_string(copper) + "c" : "");
        return AzerothFriendProfessions::StartMailErrand(
            ai->GetLiveMaster(), bot, "send", itemOrMoney, recipient, outMessage);
    }

    if (actionType == "auction_sell")
    {
        std::string const item = ExtractJsonString(paramsJson, "item");
        std::string const price = ExtractJsonString(paramsJson, "price");
        uint32 count = 1;
        bool hasCount = false;
        if (!TryExtractJsonUint(paramsJson, "count", count, hasCount) || (hasCount && count == 0))
        {
            outMessage = "auction_sell invalid count parameter.";
            return false;
        }
        return AzerothFriendProfessions::StartAuctionErrand(
            ai->GetLiveMaster(), bot, "sell", item, price, outMessage);
    }

    if (actionType == "use_item" || actionType == "equip_item" || actionType == "equip" ||
        actionType == "disenchant_item" || actionType == "destroy_item" || actionType == "trade_item")
    {
        std::string item = ExtractJsonString(paramsJson, "item");
        uint32 bag = 0;
        uint32 slot = 0;
        bool hasBag = false;
        bool hasSlot = false;
        if (!TryExtractJsonUint(paramsJson, "bag", bag, hasBag) ||
            !TryExtractJsonUint(paramsJson, "slot", slot, hasSlot))
        {
            outMessage = actionType + " invalid bag or slot parameter.";
            return false;
        }
        if (item.empty() && hasBag && hasSlot)
            item = std::to_string(bag) + ":" + std::to_string(slot);
        if (actionType == "use_item")
            return AzerothFriendBotController::UseItemOwner(bot, ai->GetLiveMaster(), item, outMessage);
        if (actionType == "equip_item" || actionType == "equip")
            return AzerothFriendBotController::EquipItemOwner(bot, ai->GetLiveMaster(), item, outMessage);
        if (actionType == "disenchant_item")
            return AzerothFriendBotController::DisenchantItemOwner(bot, ai->GetLiveMaster(), item, outMessage);

        uint32 count = 1;
        bool hasCount = false;
        if (!TryExtractJsonUint(paramsJson, "count", count, hasCount) || (hasCount && count == 0))
        {
            outMessage = actionType + " invalid count parameter.";
            return false;
        }
        if (actionType == "destroy_item")
            return AzerothFriendBotController::DestroyItemOwner(bot, ai->GetLiveMaster(), item, outMessage);
        return AzerothFriendBotController::TradeItemToOwner(bot, ai->GetLiveMaster(), item, hasCount ? count : 1u, outMessage);
    }

    if (actionType == "unequip")
    {
        std::string itemOrSlot = ExtractJsonString(paramsJson, "item");
        if (itemOrSlot.empty())
            itemOrSlot = ExtractJsonString(paramsJson, "slot");
        if (itemOrSlot.empty())
        {
            uint32 slotNum = 0;
            bool hasSlot = false;
            if (TryExtractJsonUint(paramsJson, "slot", slotNum, hasSlot) && hasSlot)
                itemOrSlot = std::to_string(slotNum);
        }
        return AzerothFriendBotController::UnequipItemOwner(bot, ai->GetLiveMaster(), itemOrSlot, outMessage);
    }

    if (actionType == "sell")
    {
        std::string item = ExtractJsonOrRawParam(paramsJson, { "item" });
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
        bool const ok = AzerothFriendBotController::Emote(bot, ExtractJsonOrRawParam(paramsJson, { "emote" }));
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
        AzerothFriendEncounterRunner::CancelRunnerForOrder(bot, "action mode changed", true);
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

    if (actionType == "assist")
    {
        std::string role = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "role" }));
        std::string assistAction = "dps assist";
        if (role == "tank")
            assistAction = "tank assist";
        else if (role == "aoe")
            assistAction = "dps aoe";
        else if (!role.empty() && role != "dps")
        {
            outMessage = "assist role must be dps, tank, or aoe.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, assistAction);
        outMessage = ok ? ("assist dispatched (" + assistAction + ").") : ("assist failed (" + assistAction + ").");
        return ok;
    }

    if (actionType == "focus" || actionType == "threat" || actionType == "boost" || actionType == "cc" ||
        actionType == "maintenance")
    {
        BotState const state = (actionType == "maintenance")
            ? BotState::BOT_STATE_NON_COMBAT
            : BotState::BOT_STATE_COMBAT;
        std::string const mode = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "mode" }));
        bool enable = true;
        if (mode == "off" || mode == "false" || mode == "0" || mode == "remove")
            enable = false;
        else if (mode == "toggle")
            enable = !ai->HasStrategy(actionType, state);
        else if (!mode.empty() && mode != "on" && mode != "true" && mode != "1" && mode != "add")
        {
            outMessage = actionType + " mode must be on, off, or toggle.";
            return false;
        }
        std::string const spec = (enable ? "+" : "-") + actionType;
        ai->ChangeStrategy(spec, state);
        bool const active = ai->HasStrategy(actionType, state);
        if (enable && !active)
        {
            outMessage = actionType + " strategy is not supported for this bot.";
            return false;
        }
        outMessage = actionType + (active ? " enabled." : " disabled.");
        return true;
    }

    if (actionType == "cast_on")
    {
        std::string spell = ExtractJsonString(paramsJson, "spell");
        std::string targetQuery = ExtractJsonString(paramsJson, "target");
        std::string const raw = TrimDispatcherCopy(paramsJson);
        if (spell.empty() && !raw.empty() && raw.front() != '{')
        {
            size_t const sp = raw.find_last_of(" ,");
            if (sp != std::string::npos)
            {
                spell = TrimDispatcherCopy(raw.substr(0, sp));
                targetQuery = TrimDispatcherCopy(raw.substr(sp + 1));
            }
            else
            {
                spell = raw;
            }
        }
        if (spell.empty())
        {
            outMessage = "cast_on requires spell and target.";
            return false;
        }
        Unit* resolvedTarget = nullptr;
        std::string const normTarget = ToLowerDispatcherCopy(targetQuery);
        if (normTarget.empty() || normTarget == "self")
            resolvedTarget = bot;
        else if (normTarget == "master")
            resolvedTarget = ai->GetLiveMaster();
        else if (Player* p = sObjectAccessor.FindPlayerByName(targetQuery.c_str()))
        {
            if (p->IsInWorld() && p->GetMap() == bot->GetMap())
                resolvedTarget = p;
        }
        else if (normTarget == "tank" || normTarget == "healer")
        {
            if (Group* group = bot->GetGroup())
            {
                for (Group::MemberSlot const& slot : group->GetMemberSlots())
                {
                    Player* member = sObjectAccessor.FindPlayer(slot.guid);
                    if (!member || !member->IsInWorld() || !member->IsAlive() || member->GetMap() != bot->GetMap())
                        continue;
                    if (normTarget == "tank" && PlayerbotAI::IsTank(member))
                    {
                        resolvedTarget = member;
                        break;
                    }
                    if (normTarget == "healer" && ai->IsHeal(member))
                    {
                        resolvedTarget = member;
                        break;
                    }
                }
            }
        }
        if (!resolvedTarget)
        {
            outMessage = "cast_on could not find target '" + targetQuery + "'.";
            return false;
        }
        uint32 spellId = 0;
        if (ToLowerDispatcherCopy(spell) == "__heal__")
        {
            static char const* const kHealSpells[] = {
                "Flash Heal", "Holy Light", "Healing Wave", "Healing Touch",
                "Greater Heal", "Heal", "Lesser Heal",
                "Flash of Light", "Lesser Healing Wave", "Regrowth",
                "Renew", "Rejuvenation"
            };
            uint32 firstKnown = 0;
            for (char const* healSpell : kHealSpells)
            {
                uint32 const candId = AzerothFriendBotController::ResolveSpellId(bot, healSpell);
                if (!candId)
                    continue;
                if (!firstKnown)
                    firstKnown = candId;
                if (ai->CanCastSpell(candId, resolvedTarget, 0, true))
                {
                    spellId = candId;
                    break;
                }
            }
            if (!spellId)
                spellId = firstKnown;
            if (!spellId)
            {
                outMessage = "cast_on: no healing spell known.";
                return false;
            }
        }
        else
        {
            spellId = AzerothFriendBotController::ResolveSpellId(bot, spell);
            if (!spellId)
            {
                outMessage = "cast_on could not resolve known spell '" + spell + "'.";
                return false;
            }
        }
        bool const ok = AzerothFriendBotController::CastSpell(bot, spellId, 0, resolvedTarget);
        outMessage = ok ? ("cast_on dispatched on " + std::string(resolvedTarget->GetName()) + ".") : "cast_on failed.";
        return ok;
    }

    if (actionType == "spell_exclude")
    {
        std::string act = ExtractJsonOrRawParam(paramsJson, { "action" });
        std::string spellId = ExtractJsonString(paramsJson, "spellid");
        if (spellId.empty())
            spellId = ExtractJsonString(paramsJson, "spell_id");
        std::string param = act;
        if (!spellId.empty())
            param = param.empty() ? spellId : (param + spellId);
        if (param.empty())
            param = "?";
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "ss", param);
        outMessage = ok ? ("spell_exclude dispatched (" + param + ").") : "spell_exclude failed.";
        return ok;
    }

    if (actionType == "pet_summon")
    {
        std::string petArg = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "pet" }));
        if (petArg == "aggressive" || petArg == "defensive" || petArg == "passive" ||
            petArg == "follow" || petArg == "stay" || petArg == "attack" || petArg == "dismiss" ||
            petArg.rfind("autocast ", 0) == 0)
        {
            bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "pet", petArg);
            outMessage = ok ? ("pet_summon pet command dispatched (" + petArg + ").") : "pet_summon pet command failed.";
            return ok;
        }
        if (bot->GetClass() == CLASS_HUNTER)
        {
            bool const ok = bot->GetPet()
                ? AzerothFriendPlayerbotActions::DoAction(bot, "pet", petArg.empty() ? "follow" : petArg)
                : AzerothFriendPlayerbotActions::DoAction(bot, "call pet");
            outMessage = ok ? "pet_summon hunter call pet dispatched." : "pet_summon hunter call pet failed.";
            return ok;
        }
        if (bot->GetClass() == CLASS_WARLOCK)
        {
            std::string summonAction = "summon imp";
            if (petArg.find("void") != std::string::npos)
                summonAction = "summon voidwalker";
            else if (petArg.find("succ") != std::string::npos)
                summonAction = "summon succubus";
            else if (petArg.find("fel") != std::string::npos)
                summonAction = "summon felhunter";
            else if (petArg.find("inferno") != std::string::npos)
                summonAction = "summon inferno";
            else if (petArg.empty() && !bot->GetPet())
                summonAction = ai->HasSpell("summon voidwalker") ? "summon voidwalker" : "summon imp";
            bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, summonAction);
            outMessage = ok ? ("pet_summon dispatched (" + summonAction + ").") : ("pet_summon failed (" + summonAction + ").");
            return ok;
        }
        outMessage = "pet_summon requires a Hunter or Warlock bot.";
        return false;
    }

    if (actionType == "soulstone")
    {
        if (bot->GetClass() != CLASS_WARLOCK)
        {
            outMessage = "soulstone requires a Warlock bot.";
            return false;
        }
        std::string const target = ExtractJsonOrRawParam(paramsJson, { "target" });
        bool ok = AzerothFriendPlayerbotActions::DoAction(bot, "soulstone", target);
        if (!ok)
            ok = AzerothFriendPlayerbotActions::DoAction(bot, "create soulstone");
        outMessage = ok ? "soulstone dispatched." : "soulstone failed (missing shard, cooldown, or target).";
        return ok;
    }

    if (actionType == "use_object")
    {
        uint32 targetGuid = 0;
        if (!TryExtractJsonOrRawUint(paramsJson, "guid", targetGuid) || targetGuid == 0)
        {
            std::string const goName = ExtractJsonOrRawParam(paramsJson, { "guid", "name", "target" });
            if (goName.empty())
            {
                outMessage = "use_object requires valid positive guid or gameobject name.";
                return false;
            }
            bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "use", goName);
            outMessage = ok ? ("use_object dispatched (" + goName + ").") : "use_object failed.";
            return ok;
        }
        return AzerothFriendBotController::OpenObject(bot, targetGuid, outMessage);
    }

    if (actionType == "choose_reward")
    {
        std::string const item = ExtractJsonOrRawParam(paramsJson, { "item" });
        if (item.empty())
        {
            outMessage = "choose_reward requires an item link or name.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "reward", item);
        outMessage = ok ? ("choose_reward dispatched (" + item + ").") : "choose_reward failed.";
        return ok;
    }

    if (actionType == "drop_quest")
    {
        std::string quest = ExtractJsonOrRawParam(paramsJson, { "id", "quest_id" });
        if (quest.empty())
        {
            uint32 qid = 0;
            if (TryExtractJsonOrRawUint(paramsJson, "id", qid) && qid > 0)
                quest = std::to_string(qid);
        }
        if (quest.empty())
        {
            outMessage = "drop_quest requires quest id or title.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "drop", quest);
        outMessage = ok ? ("drop_quest dispatched (" + quest + ").") : "drop_quest failed.";
        return ok;
    }

    if (actionType == "quest_summary")
    {
        std::string const filter = ExtractJsonOrRawParam(paramsJson, { "all", "filter" });
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "quests", filter);
        outMessage = ok ? "quest_summary dispatched." : "quest_summary failed.";
        return ok;
    }

    if (actionType == "trainer_learn")
    {
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "trainer", "learn");
        outMessage = ok ? "trainer_learn dispatched." : "trainer_learn failed (ensure master selects a valid trainer in range).";
        return ok;
    }

    if (actionType == "rpg_status")
    {
        std::string state = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "state", "status" }));
        if (state.empty() || state == "?" || state == "status")
        {
            outMessage = "rpg_status: rpg=" + std::string(ai->HasStrategy("rpg", BotState::BOT_STATE_NON_COMBAT) ? "on" : "off");
            return true;
        }
        if (state == "off" || state == "none" || state == "stop")
        {
            ai->ChangeStrategy("-rpg,-rpg quest,-rpg vendor,-rpg explore,-rpg maintenance,-rpg craft",
                               BotState::BOT_STATE_NON_COMBAT);
            outMessage = "rpg_status cleared.";
            return true;
        }
        std::string strat = (state.rfind("rpg", 0) == 0) ? state : ("rpg " + state);
        if (state == "on" || state == "rpg")
            strat = "rpg";
        std::string const spec = (strat == "rpg") ? "+rpg" : ("+rpg,+" + strat);
        ai->ChangeStrategy(spec, BotState::BOT_STATE_NON_COMBAT);
        outMessage = "rpg_status set to " + strat + ".";
        return true;
    }

    if (actionType == "rpg_do_quest")
    {
        uint32 questId = 0;
        if (!TryExtractJsonOrRawUint(paramsJson, "id", questId) &&
            !TryExtractJsonOrRawUint(paramsJson, "quest_id", questId))
        {
            outMessage = "rpg_do_quest requires valid positive quest id.";
            return false;
        }
        ai->ChangeStrategy("+rpg,+rpg quest", BotState::BOT_STATE_NON_COMBAT);
        return AzerothFriendBotController::QuestDo(bot, questId, outMessage);
    }

    if (actionType == "loot_filter")
    {
        std::string filter = ExtractJsonOrRawParam(paramsJson, { "filter" });
        std::string item = ExtractJsonString(paramsJson, "item");
        std::string param = filter;
        if (!item.empty())
            param = param.empty() ? item : (param + " " + item);
        if (param.empty())
            param = "?";
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "ll", param);
        outMessage = ok ? ("loot_filter dispatched (" + param + ").") : "loot_filter failed.";
        return ok;
    }

    if (actionType == "buy")
    {
        std::string item = ExtractJsonOrRawParam(paramsJson, { "item" });
        uint32 count = 1;
        bool hasCount = false;
        if (!TryExtractJsonUint(paramsJson, "count", count, hasCount))
        {
            outMessage = "buy invalid count parameter.";
            return false;
        }
        if (item.empty())
        {
            outMessage = "buy requires an item link, id, name, or 'vendor'.";
            return false;
        }
        std::string buyParam = item;
        if (ToLowerDispatcherCopy(item) != "vendor" && item.find("|Hitem:") == std::string::npos)
        {
            uint32 resolvedItemId = 0;
            std::string resolvedName;
            uint32 parsedId = 0;
            if (TryExtractJsonOrRawUint(item, "item", parsedId) && parsedId > 0)
            {
                if (ItemPrototype const* proto = sObjectMgr.GetItemPrototype(parsedId))
                {
                    resolvedItemId = parsedId;
                    resolvedName = proto->Name1;
                }
            }
            if (!resolvedItemId && bot->GetMap())
            {
                std::string const lowerQuery = ToLowerDispatcherCopy(item);
                std::list<Unit*> nearby;
                MaNGOS::AnyUnitInObjectRangeCheck check(bot, INTERACTION_DISTANCE * 2.0f);
                MaNGOS::UnitListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
                Cell::VisitGridObjects(bot, searcher, INTERACTION_DISTANCE * 2.0f);
                for (Unit* u : nearby)
                {
                    Creature* c = u ? u->ToCreature() : nullptr;
                    if (!c || !c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_VENDOR))
                        continue;
                    if (VendorItemData const* vData = c->GetVendorItems())
                    {
                        for (VendorItem const* vItem : vData->m_items)
                        {
                            if (!vItem)
                                continue;
                            if (ItemPrototype const* proto = sObjectMgr.GetItemPrototype(vItem->item))
                            {
                                if (ToLowerDispatcherCopy(proto->Name1).find(lowerQuery) != std::string::npos)
                                {
                                    resolvedItemId = proto->ItemId;
                                    resolvedName = proto->Name1;
                                    break;
                                }
                            }
                        }
                    }
                    if (resolvedItemId)
                        break;
                }
            }
            if (resolvedItemId)
            {
                uint32 const linkCount = (hasCount && count > 1) ? count : 1u;
                buyParam = "|cffffffff|Hitem:" + std::to_string(resolvedItemId) + ":0:0:0|h[" + resolvedName + "]|h|r";
                if (linkCount > 1)
                    buyParam += " " + std::to_string(linkCount);
            }
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "buy", buyParam);
        outMessage = ok ? ("buy dispatched (" + item + ").") : "buy failed.";
        return ok;
    }

    if (actionType == "taxi")
    {
        std::string dest = ExtractJsonOrRawParam(paramsJson, { "destination" });
        if (dest.empty())
        {
            outMessage = "taxi requires a destination, node index, 'clear', or '?'.";
            return false;
        }
        std::string const lowerDest = ToLowerDispatcherCopy(dest);
        std::string taxiParam = dest;
        if (lowerDest != "clear" && lowerDest != "?")
        {
            Creature* fm = nullptr;
            if (bot->GetMap())
            {
                std::list<Unit*> nearby;
                MaNGOS::AnyUnitInObjectRangeCheck check(bot, INTERACTION_DISTANCE * 2.0f);
                MaNGOS::UnitListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
                Cell::VisitGridObjects(bot, searcher, INTERACTION_DISTANCE * 2.0f);
                for (Unit* u : nearby)
                {
                    if (u && u->IsCreature() && bot->GetNPCIfCanInteractWith(u->GetObjectGuid(), UNIT_NPC_FLAG_FLIGHTMASTER))
                    {
                        fm = static_cast<Creature*>(u);
                        break;
                    }
                }
            }
            if (!fm)
            {
                outMessage = "taxi requires a flightmaster within interaction range.";
                return false;
            }
            uint32 const curloc = sObjectMgr.GetNearestTaxiNode(
                fm->GetPositionX(), fm->GetPositionY(), fm->GetPositionZ(), fm->GetMapId(), bot->GetTeam());
            std::vector<uint32> nodes;
            for (uint32 i = 0; i < sTaxiPathStore.GetNumRows(); ++i)
            {
                TaxiPathEntry const* entry = sTaxiPathStore.LookupEntry(i);
                if (entry && entry->from == curloc)
                {
                    uint8 const field = static_cast<uint8>((i - 1) / 32);
                    if (field < TaxiMaskSize)
                        nodes.push_back(i);
                }
            }
            uint32 numericChoice = 0;
            if (TryExtractJsonOrRawUint(dest, "destination", numericChoice))
            {
                if (numericChoice == 0 || numericChoice > nodes.size())
                {
                    outMessage = "taxi node index out of range.";
                    return false;
                }
                taxiParam = std::to_string(numericChoice);
            }
            else
            {
                size_t matchedIdx = 0;
                for (size_t idx = 0; idx < nodes.size(); ++idx)
                {
                    TaxiPathEntry const* entry = sTaxiPathStore.LookupEntry(nodes[idx]);
                    TaxiNodesEntry const* node = entry ? sObjectMgr.GetTaxiNodeEntry(entry->to) : nullptr;
                    if (!node)
                        continue;
                    if (ToLowerDispatcherCopy(node->name[LOCALE_enUS]).find(lowerDest) != std::string::npos)
                    {
                        matchedIdx = idx + 1;
                        break;
                    }
                }
                if (!matchedIdx)
                {
                    outMessage = "taxi could not match destination '" + dest + "'.";
                    return false;
                }
                taxiParam = std::to_string(matchedIdx);
            }
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "taxi", taxiParam);
        outMessage = ok ? ("taxi dispatched (" + dest + ").") : "taxi failed.";
        return ok;
    }

    if (actionType == "equip_upgrades" || actionType == "autogear")
    {
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "equip upgrades");
        outMessage = ok ? (actionType + " dispatched.") : (actionType + " failed (disabled or no eligible upgrades).");
        return ok;
    }

    if (actionType == "open_items")
    {
        std::string const filterLower = ToLowerDispatcherCopy(ExtractJsonOrRawParam(paramsJson, { "item" }));
        Item* matched = nullptr;
        auto matchesLootable = [&](Item* item) -> bool
        {
            if (!item)
                return false;
            ItemPrototype const* proto = item->GetProto();
            if (!proto || !(proto->Flags & ITEM_FLAG_HAS_LOOT))
                return false;
            if (!filterLower.empty() && ToLowerDispatcherCopy(proto->Name1).find(filterLower) == std::string::npos)
                return false;
            return true;
        };
        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END && !matched; ++i)
        {
            if (Item* cand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            {
                if (matchesLootable(cand))
                    matched = cand;
            }
        }
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END && !matched; ++b)
        {
            if (Bag* bag = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b) ? bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b)->ToBag() : nullptr)
            {
                for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                {
                    if (Item* cand = bag->GetItemByPos(static_cast<uint8>(s)))
                    {
                        if (matchesLootable(cand))
                        {
                            matched = cand;
                            break;
                        }
                    }
                }
            }
        }
        if (!matched)
        {
            outMessage = "open_items found no lootable container items in bags.";
            return false;
        }
        std::string const itemName = matched->GetProto()->Name1;
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "use", ai::ChatHelper::formatItem(matched));
        outMessage = ok ? ("open_items opened " + itemName + ".") : ("open_items failed to open " + itemName + ".");
        return ok;
    }

    if (actionType == "use_item_on")
    {
        std::string const item = ExtractJsonString(paramsJson, "item");
        std::string const target = ExtractJsonString(paramsJson, "target");
        if (item.empty())
        {
            std::string const raw = TrimDispatcherCopy(paramsJson);
            if (raw.empty() || raw.front() == '{')
            {
                outMessage = "use_item_on requires item and target.";
                return false;
            }
            bool const ok = AzerothFriendBotController::UseItemOwner(bot, ai->GetLiveMaster(), raw, outMessage);
            return ok;
        }
        Player* master = ai->GetLiveMaster();
        ObjectGuid const prevSel = master ? master->GetSelectionGuid() : ObjectGuid();
        if (master && !target.empty())
        {
            std::string const lowerTarget = ToLowerDispatcherCopy(target);
            if (lowerTarget == "self")
                master->SetSelectionGuid(bot->GetObjectGuid());
            else if (lowerTarget == "master")
                master->SetSelectionGuid(master->GetObjectGuid());
            else if (Player* p = sObjectAccessor.FindPlayerByName(target.c_str()))
                master->SetSelectionGuid(p->GetObjectGuid());
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "use", item);
        if (master && !target.empty())
            master->SetSelectionGuid(prevSel);
        outMessage = ok ? ("use_item_on dispatched (" + item + ").") : "use_item_on failed.";
        return ok;
    }

    if (actionType == "give_gold")
    {
        uint32 gold = 0;
        uint32 silver = 0;
        uint32 copper = 0;
        bool hasGold = false;
        bool hasSilver = false;
        bool hasCopper = false;
        std::string const trimmedGold = TrimDispatcherCopy(paramsJson);
        if (!trimmedGold.empty() && trimmedGold.front() == '{')
        {
            if (!TryExtractJsonUint(paramsJson, "gold", gold, hasGold) ||
                !TryExtractJsonUint(paramsJson, "silver", silver, hasSilver) ||
                !TryExtractJsonUint(paramsJson, "copper", copper, hasCopper))
            {
                outMessage = "give_gold invalid currency parameter.";
                return false;
            }
        }
        else if (!TryExtractJsonOrRawUint(paramsJson, "gold", gold))
        {
            outMessage = "give_gold requires gold amount.";
            return false;
        }
        uint64 const total = static_cast<uint64>(gold) * 10000ULL +
                             static_cast<uint64>(silver) * 100ULL +
                             static_cast<uint64>(copper);
        if (total == 0 || total > std::numeric_limits<uint32>::max())
        {
            outMessage = "give_gold amount must be positive.";
            return false;
        }
        if (!bot->GetTradeData() || bot->GetTrader() != ai->GetLiveMaster())
        {
            outMessage = "give_gold requires an active trade window with the owner.";
            return false;
        }
        uint32 actual = 0;
        bool const ok = AzerothFriendBotController::TradeSetGold(bot, static_cast<uint32>(total), &actual);
        outMessage = ok ? ("give_gold offered " + std::to_string(actual) + " copper.") : "give_gold failed.";
        return ok;
    }

    if (actionType == "outfit")
    {
        std::string name = ExtractJsonString(paramsJson, "name");
        std::string act = ExtractJsonString(paramsJson, "action");
        std::string item = ExtractJsonString(paramsJson, "item");
        std::string param = TrimDispatcherCopy(paramsJson);
        if (param.empty() || param.front() == '{')
        {
            param = name;
            if (!act.empty())
                param = param.empty() ? act : (param + " " + act);
            if (!item.empty())
                param = param.empty() ? item : (param + " " + item);
        }
        if (param.empty())
            param = "?";
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "outfit", param);
        outMessage = ok ? ("outfit dispatched (" + param + ").") : "outfit failed.";
        return ok;
    }

    if (actionType == "invite")
    {
        std::string const name = ExtractJsonOrRawParam(paramsJson, { "name", "player" });
        if (!name.empty())
            return AzerothFriendBotController::GroupInvite(bot, name, outMessage);
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "invite nearby");
        outMessage = ok ? "invite dispatched." : "invite failed (specify player name for mastered bots).";
        return ok;
    }

    if (actionType == "lfg")
    {
        std::string const size = ExtractJsonOrRawParam(paramsJson, { "size" });
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "lfg", size);
        outMessage = ok ? "lfg dispatched." : "lfg failed.";
        return ok;
    }

    if (actionType == "pvp")
    {
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "flag", "pvp toggle");
        outMessage = ok ? "pvp flag toggled." : "pvp failed.";
        return ok;
    }

    if (actionType == "roll")
    {
        std::string param = ExtractJsonOrRawParam(paramsJson, { "item" });
        if (param.empty())
            param = "auto";
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "roll", param);
        outMessage = ok ? ("roll dispatched (" + param + ").") : "roll failed (no active rolls or invalid roll argument).";
        return ok;
    }

    if (actionType == "target" || actionType == "inspect")
    {
        uint32 targetGuid = 0;
        std::string const query = ExtractJsonOrRawParam(paramsJson, { "name", "guid" });
        bool const hasGuid = TryExtractJsonOrRawUint(paramsJson, "guid", targetGuid) && targetGuid > 0;
        Unit* resolved = nullptr;
        std::string const lowerQuery = ToLowerDispatcherCopy(query);
        if (lowerQuery == "self")
            resolved = bot;
        else if (lowerQuery == "master" || (actionType == "inspect" && query.empty() && !hasGuid))
            resolved = ai->GetLiveMaster();
        else if (hasGuid && bot->GetMap())
        {
            resolved = bot->GetMap()->GetUnit(ObjectGuid(HIGHGUID_UNIT, targetGuid));
            if (!resolved)
                resolved = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, targetGuid));
        }
        else if (!query.empty())
        {
            if (Player* p = sObjectAccessor.FindPlayerByName(query.c_str()))
            {
                if (p->IsInWorld() && p->GetMap() == bot->GetMap())
                    resolved = p;
            }
            if (!resolved && bot->GetMap())
            {
                std::list<Unit*> nearby;
                MaNGOS::AnyUnitInObjectRangeCheck check(bot, 100.0f);
                MaNGOS::UnitListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
                Cell::VisitGridObjects(bot, searcher, 100.0f);
                float bestDist = 9999.0f;
                for (Unit* u : nearby)
                {
                    if (!u || !u->IsInWorld())
                        continue;
                    if (ToLowerDispatcherCopy(u->GetName()).find(lowerQuery) == std::string::npos)
                        continue;
                    float const d = bot->GetDistance(u);
                    if (d < bestDist)
                    {
                        bestDist = d;
                        resolved = u;
                    }
                }
            }
        }
        if (!resolved || !resolved->IsInWorld() || resolved->GetMap() != bot->GetMap())
        {
            outMessage = actionType + ": target not found.";
            return false;
        }
        bot->SetSelectionGuid(resolved->GetObjectGuid());
        if (auto* curTarget = ai->GetAiObjectContext()->GetValue<Unit*>("current target"))
            curTarget->Set(resolved);
        if (actionType == "inspect")
        {
            outMessage = fmt::format("inspect: {} (level {}, hp {}/{}).",
                resolved->GetName(), resolved->GetLevel(), resolved->GetHealth(), resolved->GetMaxHealth());
        }
        else
        {
            outMessage = std::string("target selected: ") + resolved->GetName() + ".";
        }
        return true;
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
