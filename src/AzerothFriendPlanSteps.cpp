#include "AzerothFriendPlanSteps.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendMovement.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendShared.h"
#if HAVE_TORTOISEBOTS
#include "ai/playerbot/PlayerbotAIConfig.h"
#endif
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "World.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <regex>
#include <string>
#include <unordered_map>

namespace
{
#if HAVE_TORTOISEBOTS
    constexpr uint32 MAX_WAIT_SECONDS = 300;
    constexpr float MAX_COORD_ABS = 64000.0f;
    constexpr float DEFAULT_MOVE_RANGE = 2.0f;
    constexpr float MAX_MOVE_RANGE = 50.0f;

    struct ActiveStepMeta
    {
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint32 hopBotGuid = 0;
        uint32 hopControlRevision = 0;
        std::string hopSectorKey;
        std::chrono::steady_clock::time_point waitUntil{};
        float lastCheckX = 0.0f;
        float lastCheckY = 0.0f;
        std::chrono::steady_clock::time_point lastProgressAt{};
        uint8 stuckTicks = 0;
    };

    std::mutex s_stepMetaMutex;
    std::unordered_map<uint64, ActiveStepMeta> s_stepMeta;

    uint64 MakeStepKey(Player const* bot, BotActiveAction const& step)
    {
        if (step.actionId != 0)
            return step.actionId;
        uint64 const counter = bot ? static_cast<uint64>(bot->GetObjectGuid().GetCounter()) : 0ULL;
        return 0x8000000000000000ULL | counter;
    }

    void SaveStepMeta(Player const* bot, BotActiveAction const& step, ActiveStepMeta const& meta)
    {
        std::lock_guard<std::mutex> lock(s_stepMetaMutex);
        s_stepMeta[MakeStepKey(bot, step)] = meta;
    }

    bool LoadStepMeta(Player const* bot, BotActiveAction const& step, ActiveStepMeta& outMeta)
    {
        std::lock_guard<std::mutex> lock(s_stepMetaMutex);
        auto it = s_stepMeta.find(MakeStepKey(bot, step));
        if (it == s_stepMeta.end())
            return false;
        outMeta = it->second;
        return true;
    }

    void EraseStepMeta(Player const* bot, BotActiveAction const& step)
    {
        std::lock_guard<std::mutex> lock(s_stepMetaMutex);
        s_stepMeta.erase(MakeStepKey(bot, step));
    }

    bool ExtractJsonValueToken(std::string const& json, std::string const& key, std::string& outToken, bool& outPresent)
    {
        outPresent = false;
        outToken.clear();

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

        outToken.assign(tokStart, it);
        return !outToken.empty();
    }

    bool TryExtractJsonUint32(std::string const& json, std::string const& key, uint32& outVal, bool& outPresent)
    {
        std::string token;
        if (!ExtractJsonValueToken(json, key, token, outPresent))
            return false;
        if (!outPresent)
            return true;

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

    bool TryExtractJsonFiniteFloat(std::string const& json, std::string const& key, float& outVal, bool& outPresent)
    {
        std::string token;
        if (!ExtractJsonValueToken(json, key, token, outPresent))
            return false;
        if (!outPresent)
            return true;

        // Reject quoted strings, hex literals, or non-finite literals (NaN/Inf).
        if (token.front() == '"' || token.front() == '\'')
            return false;
        if (token.size() >= 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X'))
            return false;
        for (unsigned char ch : token)
        {
            if (!std::isdigit(ch) && ch != '+' && ch != '-' && ch != '.' && ch != 'e' && ch != 'E')
                return false;
        }

        errno = 0;
        char* endPtr = nullptr;
        double const parsed = std::strtod(token.c_str(), &endPtr);
        if (errno == ERANGE || endPtr != token.c_str() + token.size() || !std::isfinite(parsed))
            return false;

        if (std::abs(parsed) > static_cast<double>(std::numeric_limits<float>::max()))
            return false;

        float const f = static_cast<float>(parsed);
        if (!std::isfinite(f))
            return false;

        outVal = f;
        return true;
    }

    bool TryExtractJsonString(std::string const& json, std::string const& key, std::string& outVal, bool& outPresent)
    {
        outPresent = false;
        outVal.clear();

        std::regex keyPattern("\"" + key + "\"\\s*:\\s*");
        std::smatch keyMatch;
        if (!std::regex_search(json, keyMatch, keyPattern))
            return true;

        outPresent = true;
        auto it = keyMatch.suffix().first;
        auto const end = json.end();
        while (it != end && std::isspace(static_cast<unsigned char>(*it)))
            ++it;
        if (it == end || *it != '"')
            return false;

        ++it;
        auto const strStart = it;
        while (it != end && *it != '"')
        {
            if (*it == '\\')
                return false;
            ++it;
        }
        if (it == end)
            return false;

        outVal.assign(strStart, it);
        ++it;
        while (it != end && std::isspace(static_cast<unsigned char>(*it)))
            ++it;
        if (it != end && *it != ',' && *it != '}' && *it != ']')
            return false;

        return true;
    }

    bool ValidateOptionalMapMatch(Player* bot, std::string const& paramsJson, std::string& outMessage)
    {
        uint32 mapId = 0;
        uint32 mapIdAlt = 0;
        bool hasMap = false;
        bool hasMapAlt = false;
        if (!TryExtractJsonUint32(paramsJson, "map", mapId, hasMap))
        {
            outMessage = "move_to invalid map parameter.";
            return false;
        }
        if (!TryExtractJsonUint32(paramsJson, "map_id", mapIdAlt, hasMapAlt))
        {
            outMessage = "move_to invalid map_id parameter.";
            return false;
        }
        if (hasMap && hasMapAlt && mapId != mapIdAlt)
        {
            outMessage = "move_to conflicting map and map_id parameters.";
            return false;
        }
        if (hasMap || hasMapAlt)
        {
            uint32 const expected = hasMap ? mapId : mapIdAlt;
            if (bot->GetMapId() != expected)
            {
                outMessage = AzerothFriendCompat::FormatMessage("move_to map mismatch (bot on {}, expected {}).", bot->GetMapId(), expected);
                return false;
            }
        }
        return true;
    }
#endif
}

bool StartAzerothFriendPlanStepImpl(Player* bot, BotActiveAction& step, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)bot;
    (void)step;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!bot || !bot->IsInWorld() || !bot->GetMap())
    {
        outMessage = "Target bot is not in world.";
        return false;
    }
    if (!bot->IsAlive())
    {
        outMessage = "Target bot is dead.";
        return false;
    }
    if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
    {
        outMessage = "Target bot is flying or teleporting.";
        return false;
    }

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "Target bot has no PlayerbotAI.";
        return false;
    }

    if (step.actionType == "wait")
    {
        uint32 seconds = 0;
        bool hasSeconds = false;
        if (!TryExtractJsonUint32(step.paramsJson, "seconds", seconds, hasSeconds) ||
            !hasSeconds || seconds > MAX_WAIT_SECONDS)
        {
            outMessage = "wait requires finite integer seconds in [0, 300].";
            return false;
        }

        time_t const now = sWorld.GetGameTime();
        step.kind = AFStepKind::Wait;
        step.startTime = now;
        // Add 1s slack to sWorld.GetGameTime() (1s resolution) so steady_clock exact wait
        // duration never collides with the dispatcher's `now >= active.deadline` timeout check.
        step.deadline = now + static_cast<time_t>(seconds) + 1;
        step.lastCheckX = bot->GetPositionX();
        step.lastCheckY = bot->GetPositionY();
        step.attempts = 1;
        step.verified = false;

        ActiveStepMeta meta;
        meta.mapId = bot->GetMapId();
        meta.instanceId = bot->GetMap()->GetInstanceId();
        meta.waitUntil = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        SaveStepMeta(bot, step, meta);

        AzerothFriendMovement::Stop(ai);
        outMessage = AzerothFriendCompat::FormatMessage("wait started ({}s).", seconds);
        return true;
    }

    if (step.actionType == "move_to")
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float range = DEFAULT_MOVE_RANGE;
        bool hasX = false;
        bool hasY = false;
        bool hasZ = false;
        bool hasRange = false;

        if (!TryExtractJsonFiniteFloat(step.paramsJson, "x", x, hasX) || !hasX ||
            !TryExtractJsonFiniteFloat(step.paramsJson, "y", y, hasY) || !hasY ||
            !TryExtractJsonFiniteFloat(step.paramsJson, "z", z, hasZ) || !hasZ)
        {
            outMessage = "move_to requires finite numeric x, y, z parameters.";
            return false;
        }

        if (std::fabs(x) > MAX_COORD_ABS || std::fabs(y) > MAX_COORD_ABS || std::fabs(z) > MAX_COORD_ABS)
        {
            outMessage = "move_to coordinates exceed world bounds.";
            return false;
        }

        if (!TryExtractJsonFiniteFloat(step.paramsJson, "range", range, hasRange))
        {
            outMessage = "move_to invalid range parameter.";
            return false;
        }
        if (hasRange && (range <= 0.0f || range > MAX_MOVE_RANGE))
        {
            outMessage = "move_to range must be in (0, 50].";
            return false;
        }

        if (!ValidateOptionalMapMatch(bot, step.paramsJson, outMessage))
            return false;

        time_t const now = sWorld.GetGameTime();
        step.kind = AFStepKind::Move;
        step.targetX = x;
        step.targetY = y;
        step.targetZ = z;
        step.targetRange = range;
        step.startTime = now;
        step.lastProgressCheck = now;
        step.lastCheckX = bot->GetPositionX();
        step.lastCheckY = bot->GetPositionY();
        step.attempts = 1;
        step.verified = false;

        ActiveStepMeta meta;
        meta.mapId = bot->GetMapId();
        meta.instanceId = bot->GetMap()->GetInstanceId();
        SaveStepMeta(bot, step, meta);

        if (bot->GetDistance(x, y, z) <= range)
        {
            AzerothFriendMovement::Stop(ai);
            step.verified = true;
            outMessage = "move_to already within arrival range.";
            return true;
        }

        if (!AzerothFriendMovement::MoveTo(ai, x, y, z, true))
        {
            EraseStepMeta(bot, step);
            outMessage = "move_to failed: no valid path or bot cannot move.";
            return false;
        }

        outMessage = "move_to started.";
        return true;
    }

    if (step.actionType == "move_hop")
    {
        uint32 navEpoch = 0;
        bool hasEpoch = false;
        std::string candidateId;
        bool hasCandidate = false;
        uint32 planOwnerGuid = 0;
        bool hasPlanOwner = false;

        if (!TryExtractJsonUint32(step.paramsJson, "nav_epoch", navEpoch, hasEpoch) || !hasEpoch || navEpoch == 0 ||
            !TryExtractJsonString(step.paramsJson, "candidate_id", candidateId, hasCandidate) || !hasCandidate ||
            !AzerothFriendNavHops::IsValidCandidateId(candidateId))
        {
            step.outcomeCode = "rejected_invalid_params";
            outMessage = "move_hop requires positive nav_epoch and valid candidate_id.";
            return false;
        }

        if (!TryExtractJsonUint32(step.paramsJson, "_plan_owner_guid", planOwnerGuid, hasPlanOwner))
        {
            step.outcomeCode = "hop_owner_mismatch";
            outMessage = "move_hop invalid _plan_owner_guid parameter.";
            return false;
        }

        if (!sAFLiveState)
        {
            step.outcomeCode = "hop_owner_mismatch";
            outMessage = "move_hop unavailable: LiveState service missing.";
            return false;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        AzerothFriend::BotControlRecord liveControl;
        if (!sAFLiveState->GetBotControl(botGuid, liveControl) || !liveControl.enabled || liveControl.masterGuid == 0)
        {
            step.outcomeCode = "hop_owner_mismatch";
            outMessage = "move_hop rejected: bot has no active owner control record.";
            return false;
        }

        if (hasPlanOwner && planOwnerGuid != liveControl.masterGuid)
        {
            step.outcomeCode = "hop_owner_mismatch";
            outMessage = "move_hop rejected: plan owner does not match current bot master.";
            return false;
        }

        if (step.controlRevision != 0 && step.controlRevision != liveControl.controlRevision)
        {
            step.outcomeCode = "hop_stale_revision";
            outMessage = "move_hop rejected: step control_revision is stale.";
            return false;
        }

        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, liveControl.masterGuid));
        AzerothFriendNavHops::ResolvedHopTarget resolved;
        std::string outcomeCode;
        if (!AzerothFriendNavHops::ResolveAndValidateForDispatch(
                bot, owner, liveControl.controlRevision, navEpoch, candidateId, resolved, outcomeCode, outMessage))
        {
            step.outcomeCode = outcomeCode.empty() ? "start_failed" : outcomeCode;
            return false;
        }

        time_t const now = sWorld.GetGameTime();
        step.kind = AFStepKind::Move;
        step.targetX = resolved.x;
        step.targetY = resolved.y;
        step.targetZ = resolved.z;
        step.targetRange = resolved.arrivalRange;
        step.startTime = now;
        step.lastProgressCheck = now;
        step.lastCheckX = bot->GetPositionX();
        step.lastCheckY = bot->GetPositionY();
        step.attempts = 1;
        step.verified = false;

        ActiveStepMeta meta;
        meta.mapId = resolved.mapId;
        meta.instanceId = resolved.instanceId;
        meta.hopBotGuid = botGuid;
        meta.hopControlRevision = liveControl.controlRevision;
        meta.hopSectorKey = resolved.sectorKey;
        SaveStepMeta(bot, step, meta);

        if (bot->GetDistance(resolved.x, resolved.y, resolved.z) <= resolved.arrivalRange)
        {
            AzerothFriendMovement::Stop(ai);
            AzerothFriendNavHops::ClearSectorPenalty(botGuid, resolved.sectorKey);
            step.verified = true;
            outMessage = "move_hop already within arrival range.";
            return true;
        }

        if (!AzerothFriendMovement::MoveTo(ai, resolved.x, resolved.y, resolved.z, true))
        {
            EraseStepMeta(bot, step);
            AzerothFriendNavHops::PenalizeSector(botGuid, resolved.sectorKey);
            step.outcomeCode = "start_failed";
            outMessage = "move_hop failed: no valid path or bot cannot move.";
            return false;
        }

        outMessage = "move_hop started.";
        return true;
    }

    outMessage = "Unsupported queued step action.";
    return false;
#endif
}

bool StartAzerothFriendPlanStep(Player* bot, BotActiveAction& step, std::string& outMessage)
{
    bool const ok = StartAzerothFriendPlanStepImpl(bot, step, outMessage);
    if (!ok)
    {
        uint32 const botGuid = bot ? bot->GetObjectGuid().GetCounter() : 0;
        AzerothFriendShared::RecordDiagnostic("warn", "plan_step", botGuid,
                                              step.actionType + ": " + outMessage);
    }
    return ok;
}

AFQueuedStepResult ObserveAzerothFriendPlanStepImpl(Player* bot, BotActiveAction const& step, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)bot;
    (void)step;
    outMessage = "TortoiseBots support not compiled.";
    return AFQueuedStepResult::Failed;
#else
    if (!bot || !bot->IsInWorld() || !bot->GetMap())
    {
        EraseStepMeta(bot, step);
        outMessage = "Target bot is not in world.";
        return AFQueuedStepResult::Failed;
    }
    if (!bot->IsAlive())
    {
        EraseStepMeta(bot, step);
        outMessage = "Target bot died during step.";
        return AFQueuedStepResult::Failed;
    }
    if (bot->IsTaxiFlying() || bot->IsBeingTeleported())
    {
        EraseStepMeta(bot, step);
        outMessage = "Target bot is flying or teleporting.";
        return AFQueuedStepResult::Failed;
    }

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        EraseStepMeta(bot, step);
        outMessage = "Target bot has no PlayerbotAI.";
        return AFQueuedStepResult::Failed;
    }

    if (step.kind == AFStepKind::CompanionPartyJoin)
    {
        Player const* owner = ai->GetLiveMaster();
        if (!owner || !owner->IsInWorld() || owner->GetGUIDLow() != step.originSourceGuid || owner->GetMap() != bot->GetMap())
        {
            outMessage = "The issuing owner is unavailable for the party join.";
            return AFQueuedStepResult::Failed;
        }
        if (!bot->IsInSameGroupWith(owner))
            return AFQueuedStepResult::Pending;
        outMessage = "Observed the bot in its owner's party.";
        return AFQueuedStepResult::Succeeded;
    }

    if (step.kind == AFStepKind::CompanionHealthRecovery || step.kind == AFStepKind::CompanionManaRecovery)
    {
        bool const observeMana = step.kind == AFStepKind::CompanionManaRecovery;
        uint32 const current = observeMana ? bot->GetPower(POWER_MANA) : bot->GetHealth();
        uint32 const maximum = observeMana ? bot->GetMaxPower(POWER_MANA) : bot->GetMaxHealth();
        if (maximum != step.recoveryMaximum || (observeMana && bot->GetPowerType() != POWER_MANA))
        {
            outMessage = "The bot's resource changed during recovery.";
            return AFQueuedStepResult::Failed;
        }
        uint32 const gain = (maximum / 20) + (maximum % 20 != 0);
        uint32 const target = step.recoveryStart + std::min(gain, maximum - step.recoveryStart);
        if (current < target)
            return AFQueuedStepResult::Pending;
        outMessage = observeMana ? "Observed mana recovery after dispatch." : "Observed health recovery after dispatch.";
        return AFQueuedStepResult::Succeeded;
    }

    if (step.kind == AFStepKind::AttackEngagement)
    {
        Unit* target = bot->GetMap()->GetUnit(step.engagementTarget);
        if (target && !target->IsAlive())
        {
            outMessage = "Ordered target died during engagement.";
            return AFQueuedStepResult::Succeeded;
        }
        if (!target || !bot->IsValidAttackTarget(target))
        {
            outMessage = "Ordered target became unavailable before engagement.";
            return AFQueuedStepResult::Failed;
        }
        bool const ranged = ai->HasStrategy("ranged", BotState::BOT_STATE_COMBAT) &&
            !ai->HasStrategy("close", BotState::BOT_STATE_COMBAT);
        bool const inRange = ranged ? bot->IsWithinDistInMap(target, sPlayerbotAIConfig.spellDistance)
                                    : bot->IsWithinDistInMap(target, sPlayerbotAIConfig.meleeDistance);
        if (bot->GetVictim() == target && bot->IsInCombat() && inRange && bot->IsWithinLOSInMap(target))
        {
            outMessage = "Engaged the ordered target in range.";
            return AFQueuedStepResult::Succeeded;
        }
        outMessage = "Waiting to engage the ordered target in range.";
        return AFQueuedStepResult::Pending;
    }

    ActiveStepMeta meta;
    bool const hasMeta = LoadStepMeta(bot, step, meta);

    if (step.kind == AFStepKind::Wait)
    {
        if (hasMeta)
        {
            if (std::chrono::steady_clock::now() >= meta.waitUntil)
            {
                EraseStepMeta(bot, step);
                outMessage = "wait completed.";
                return AFQueuedStepResult::Succeeded;
            }
            outMessage = "wait pending.";
            return AFQueuedStepResult::Pending;
        }

        time_t const now = sWorld.GetGameTime();
        if (now >= step.deadline)
        {
            outMessage = "wait completed.";
            return AFQueuedStepResult::Succeeded;
        }

        outMessage = "wait pending.";
        return AFQueuedStepResult::Pending;
    }

    if (step.kind == AFStepKind::Move)
    {
        bool const isHop = (step.actionType == "move_hop");
        if (hasMeta && (bot->GetMapId() != meta.mapId || bot->GetMap()->GetInstanceId() != meta.instanceId))
        {
            EraseStepMeta(bot, step);
            outMessage = isHop ? "Bot changed map or instance during move_hop."
                               : "Bot changed map or instance during move_to.";
            return AFQueuedStepResult::Failed;
        }

        if (isHop)
        {
            if (!sAFLiveState)
            {
                EraseStepMeta(bot, step);
                outMessage = "move_hop aborted: LiveState unavailable.";
                return AFQueuedStepResult::Failed;
            }
            uint32 const botGuid = bot->GetObjectGuid().GetCounter();
            AzerothFriend::BotControlRecord liveControl;
            std::string denyReason;
            Player* owner = nullptr;
            if (!sAFLiveState->GetBotControl(botGuid, liveControl) || !liveControl.enabled || liveControl.masterGuid == 0 ||
                (hasMeta && meta.hopControlRevision != 0 && liveControl.controlRevision != meta.hopControlRevision) ||
                !(owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, liveControl.masterGuid))) ||
                !AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason))
            {
                EraseStepMeta(bot, step);
                outMessage = "move_hop aborted: owner or control revision changed.";
                return AFQueuedStepResult::Failed;
            }
        }
        else if (!ValidateOptionalMapMatch(bot, step.paramsJson, outMessage))
        {
            EraseStepMeta(bot, step);
            return AFQueuedStepResult::Failed;
        }

        if (bot->GetDistance(step.targetX, step.targetY, step.targetZ) <= step.targetRange)
        {
            if (isHop && hasMeta && !meta.hopSectorKey.empty())
                AzerothFriendNavHops::ClearSectorPenalty(bot->GetObjectGuid().GetCounter(), meta.hopSectorKey);
            EraseStepMeta(bot, step);
            AzerothFriendMovement::Stop(ai);
            outMessage = isHop ? "move_hop arrived within range." : "move_to arrived within range.";
            return AFQueuedStepResult::Succeeded;
        }

        if (!AzerothFriendMovement::IsMoving(ai))
        {
            if (isHop && hasMeta && !meta.hopSectorKey.empty())
                AzerothFriendNavHops::PenalizeSector(bot->GetObjectGuid().GetCounter(), meta.hopSectorKey);
            EraseStepMeta(bot, step);
            outMessage = isHop ? "move_hop stopped before reaching arrival range."
                               : "move_to stopped before reaching arrival range.";
            return AFQueuedStepResult::Failed;
        }

        auto const nowSteady = std::chrono::steady_clock::now();
        if (!hasMeta || meta.lastProgressAt.time_since_epoch().count() == 0)
        {
            if (!hasMeta)
            {
                meta.mapId = bot->GetMapId();
                meta.instanceId = bot->GetMap()->GetInstanceId();
            }
            bool const hasStepCheck = (step.lastCheckX != 0.0f || step.lastCheckY != 0.0f);
            meta.lastCheckX = hasStepCheck ? step.lastCheckX : bot->GetPositionX();
            meta.lastCheckY = hasStepCheck ? step.lastCheckY : bot->GetPositionY();
            meta.lastProgressAt = nowSteady;
            SaveStepMeta(bot, step, meta);
        }
        else if (std::chrono::duration_cast<std::chrono::milliseconds>(nowSteady - meta.lastProgressAt).count() >= 3000)
        {
            float const movedDist = std::hypot(bot->GetPositionX() - meta.lastCheckX,
                                               bot->GetPositionY() - meta.lastCheckY);
            meta.lastProgressAt = nowSteady;
            if (movedDist < 1.0f)
            {
                ++meta.stuckTicks;
                if (meta.stuckTicks >= 3)
                {
                    if (isHop && !meta.hopSectorKey.empty())
                        AzerothFriendNavHops::PenalizeSector(bot->GetObjectGuid().GetCounter(), meta.hopSectorKey);
                    EraseStepMeta(bot, step);
                    AzerothFriendMovement::Stop(ai);
                    outMessage = isHop ? "move_hop stuck without progress." : "move_to stuck without progress.";
                    return AFQueuedStepResult::Failed;
                }
                SaveStepMeta(bot, step, meta);
                AzerothFriendBotController::TriggerStuckRecovery(bot, step.targetX, step.targetY, step.targetZ);
            }
            else
            {
                meta.lastCheckX = bot->GetPositionX();
                meta.lastCheckY = bot->GetPositionY();
                meta.stuckTicks = 0;
                SaveStepMeta(bot, step, meta);
            }
        }

        outMessage = isHop ? "move_hop in progress." : "move_to in progress.";
        return AFQueuedStepResult::Pending;
    }

    EraseStepMeta(bot, step);
    outMessage = "Unsupported active step kind.";
    return AFQueuedStepResult::Failed;
#endif
}

AFQueuedStepResult ObserveAzerothFriendPlanStep(Player* bot, BotActiveAction const& step, std::string& outMessage)
{
    AFQueuedStepResult const res = ObserveAzerothFriendPlanStepImpl(bot, step, outMessage);
    if (res == AFQueuedStepResult::Failed)
    {
        uint32 const botGuid = bot ? bot->GetObjectGuid().GetCounter() : 0;
        AzerothFriendShared::RecordDiagnostic("warn", "plan_step", botGuid,
                                              step.actionType + ": " + outMessage);
    }
    return res;
}

void CancelAzerothFriendPlanStep(Player* bot, BotActiveAction const& step)
{
#if HAVE_TORTOISEBOTS
    ActiveStepMeta meta;
    if (step.actionType == "move_hop" && LoadStepMeta(bot, step, meta) &&
        meta.hopBotGuid != 0 && !meta.hopSectorKey.empty())
    {
        AzerothFriendNavHops::PenalizeSector(meta.hopBotGuid, meta.hopSectorKey);
    }
    EraseStepMeta(bot, step);
    if (!bot || !bot->IsInWorld())
        return;

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
        return;

    if (step.kind == AFStepKind::Move || step.kind == AFStepKind::Approach)
        AzerothFriendMovement::Stop(ai);
#else
    (void)bot;
    (void)step;
#endif
}
