#include "AzerothFriendPlanSteps.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendMovement.h"
#include "AzerothFriendPlayerbot.h"
#include "Maps/Map.h"
#include "Objects/Player.h"
#include "World.h"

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
        std::chrono::steady_clock::time_point waitUntil{};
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
                outMessage = fmt::format("move_to map mismatch (bot on {}, expected {}).", bot->GetMapId(), expected);
                return false;
            }
        }
        return true;
    }
#endif
}

bool StartAzerothFriendPlanStep(Player* bot, BotActiveAction& step, std::string& outMessage)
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
        outMessage = fmt::format("wait started ({}s).", seconds);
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

    outMessage = "Unsupported queued step action.";
    return false;
#endif
}

AFQueuedStepResult ObserveAzerothFriendPlanStep(Player* bot, BotActiveAction const& step, std::string& outMessage)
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
        if (hasMeta && (bot->GetMapId() != meta.mapId || bot->GetMap()->GetInstanceId() != meta.instanceId))
        {
            EraseStepMeta(bot, step);
            outMessage = "Bot changed map or instance during move_to.";
            return AFQueuedStepResult::Failed;
        }

        if (!ValidateOptionalMapMatch(bot, step.paramsJson, outMessage))
        {
            EraseStepMeta(bot, step);
            return AFQueuedStepResult::Failed;
        }

        if (bot->GetDistance(step.targetX, step.targetY, step.targetZ) <= step.targetRange)
        {
            EraseStepMeta(bot, step);
            AzerothFriendMovement::Stop(ai);
            outMessage = "move_to arrived within range.";
            return AFQueuedStepResult::Succeeded;
        }

        if (!AzerothFriendMovement::IsMoving(ai))
        {
            EraseStepMeta(bot, step);
            outMessage = "move_to stopped before reaching arrival range.";
            return AFQueuedStepResult::Failed;
        }

        outMessage = "move_to in progress.";
        return AFQueuedStepResult::Pending;
    }

    EraseStepMeta(bot, step);
    outMessage = "Unsupported active step kind.";
    return AFQueuedStepResult::Failed;
#endif
}

void CancelAzerothFriendPlanStep(Player* bot, BotActiveAction const& step)
{
#if HAVE_TORTOISEBOTS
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
