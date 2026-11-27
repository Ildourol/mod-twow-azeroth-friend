#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendPlayerbotActions.h"
#include "Database/DatabaseEnv.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "World.h"

#ifndef CPPHTTPLIB_OPENSSL_SUPPORT
#define CPPHTTPLIB_OPENSSL_SUPPORT
#endif
#include "httplib.h"
#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <random>
#include <sstream>
#include <unordered_set>

namespace AzerothFriend
{
namespace
{
    using Json = nlohmann::json;

    constexpr size_t kMaxNativeQueue = 32;
    constexpr uint32 kMaxWaitSeconds = 300;
    constexpr float kMaxCoordAbs = 64000.0f;
    constexpr float kMaxMoveRange = 50.0f;

    std::mutex s_activeClientsMutex;
    std::unordered_set<httplib::Client*> s_activeClients;

    struct ScopedClient
    {
        httplib::Client* client = nullptr;
        explicit ScopedClient(httplib::Client* c) : client(c)
        {
            if (client)
            {
                std::lock_guard<std::mutex> lock(s_activeClientsMutex);
                s_activeClients.insert(client);
            }
        }
        ~ScopedClient()
        {
            if (client)
            {
                std::lock_guard<std::mutex> lock(s_activeClientsMutex);
                s_activeClients.erase(client);
            }
        }
    };

    std::string Trim(std::string value)
    {
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
        value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
        return value;
    }

    std::string Lower(std::string value)
    {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return value;
    }

    bool IsLoopbackHost(std::string host)
    {
        host = Lower(Trim(std::move(host)));
        return host == "127.0.0.1" || host == "localhost" || host == "::1";
    }

    bool IsAllowedHttpHost(std::string host, std::string const& allowedHosts)
    {
        host = Lower(Trim(std::move(host)));
        if (host.empty())
            return false;
        std::istringstream ss(allowedHosts);
        std::string entry;
        while (std::getline(ss, entry, ','))
        {
            if (Lower(Trim(entry)) == host)
                return true;
        }
        return false;
    }

    struct ParsedUrl
    {
        std::string base;
        std::string host;
        std::string path;
        bool isHttps = false;
    };

    bool ParseProviderUrl(std::string const& rawUrl, ParsedUrl& out)
    {
        std::string const url = Trim(rawUrl);
        size_t schemeEnd = url.find("://");
        if (schemeEnd == std::string::npos)
            return false;

        std::string const scheme = Lower(url.substr(0, schemeEnd));
        if (scheme != "https" && scheme != "http")
            return false;
        out.isHttps = (scheme == "https");

        size_t const authStart = schemeEnd + 3;
        size_t const pathStart = url.find('/', authStart);
        std::string const authority = (pathStart == std::string::npos)
            ? url.substr(authStart)
            : url.substr(authStart, pathStart - authStart);
        if (authority.empty())
            return false;

        out.base = scheme + "://" + authority;
        out.path = (pathStart == std::string::npos) ? "/" : url.substr(pathStart);

        if (authority.front() == '[')
        {
            size_t const close = authority.find(']');
            if (close == std::string::npos)
                return false;
            out.host = authority.substr(1, close - 1);
        }
        else
        {
            size_t const colon = authority.rfind(':');
            out.host = (colon == std::string::npos) ? authority : authority.substr(0, colon);
        }
        return !out.host.empty();
    }

    std::string ResolveApiKey(NativeProviderConfigSnapshot const& cfg)
    {
        std::string const configured = Trim(cfg.apiKey);
        static std::string const envPrefix = "env:";
        if (configured.compare(0, envPrefix.size(), envPrefix) == 0)
        {
            std::string const varName = Trim(configured.substr(envPrefix.size()));
            if (!varName.empty())
            {
                if (char const* val = std::getenv(varName.c_str()))
                {
                    std::string trimmed = Trim(val);
                    if (!trimmed.empty())
                        return trimmed;
                }
            }
            return "";
        }
        if (!configured.empty())
            return configured;
        if (char const* envKey = std::getenv("AZEROTH_FRIEND_API_KEY"))
        {
            std::string trimmed = Trim(envKey);
            if (!trimmed.empty())
                return trimmed;
        }
        if (char const* envOpenAi = std::getenv("OPENAI_API_KEY"))
        {
            std::string trimmed = Trim(envOpenAi);
            if (!trimmed.empty())
                return trimmed;
        }
        return "";
    }

    std::string RedactSecret(std::string text, std::string const& secret)
    {
        if (secret.empty())
            return text;
        size_t pos = 0;
        while ((pos = text.find(secret, pos)) != std::string::npos)
        {
            text.replace(pos, secret.size(), "[REDACTED]");
            pos += 10;
        }
        return text;
    }

    std::string StripMarkdownFences(std::string raw)
    {
        raw = Trim(std::move(raw));
        if (raw.rfind("```", 0) == 0)
        {
            size_t const nl = raw.find('\n');
            if (nl != std::string::npos)
                raw = raw.substr(nl + 1);
            size_t const endFence = raw.rfind("```");
            if (endFence != std::string::npos)
                raw = raw.substr(0, endFence);
        }
        return Trim(std::move(raw));
    }

    NativeProviderConfigSnapshot CaptureConfigSnapshot()
    {
        NativeProviderConfigSnapshot cfg;
        cfg.enabled = sAzerothFriendConfig->nativeModeEnable;
        cfg.providerUrl = sAzerothFriendConfig->nativeModeProviderUrl;
        cfg.model = sAzerothFriendConfig->nativeModeModel;
        cfg.apiKey = sAzerothFriendConfig->nativeModeApiKey;
        cfg.caCertFile = sAzerothFriendConfig->nativeModeCaCertFile;
        cfg.allowInsecureLocalHttp = sAzerothFriendConfig->nativeModeAllowInsecureLocalHttp;
        cfg.allowedHttpHosts = sAzerothFriendConfig->nativeModeAllowedHttpHosts;
        cfg.connectTimeoutSeconds = sAzerothFriendConfig->nativeModeConnectTimeoutSeconds;
        cfg.requestTimeoutSeconds = sAzerothFriendConfig->nativeModeRequestTimeoutSeconds;
        cfg.maxResponseBytes = sAzerothFriendConfig->nativeModeMaxResponseBytes;
        cfg.planIntervalSeconds = sAzerothFriendConfig->nativeModePlanIntervalSeconds;
        cfg.maxPlanSteps = sAzerothFriendConfig->nativeModeMaxPlanSteps;
        return cfg;
    }

    std::string MakePlanId(uint32 botGuid)
    {
        std::random_device rd;
        uint32 const r = static_cast<uint32>(rd());
        return fmt::format("native-{}-{}-{:08x}", botGuid, static_cast<uint64>(std::time(nullptr)), r);
    }

    bool IsValidPosture(std::string const& posture)
    {
        return posture == "combat" || posture == "travel" || posture == "idle" || posture == "social";
    }

    bool IsRawProviderAction(std::string const& action)
    {
        return action == "playerbot_action" || action == "playerbot_command" || action == "strategy";
    }

    std::string BuildDynamicSystemPrompt(uint32 maxPlanSteps)
    {
        std::ostringstream ss;
        ss << "You are a World of Warcraft companion planner. Output ONLY valid JSON: "
           << "{\"thought\":\"short reason\",\"posture\":\"combat|travel|idle|social\","
           << "\"steps\":[{\"action\":\"<name>\",\"params\":{...}}]}. "
           << "Allowed postures (optional, uses TortoiseBots strategies): combat, travel, idle, social. "
           << "Allowed queued actions (from typed registry): ";
        bool first = true;
        for (AzerothFriendActionRegistry::QueuedActionSpec const& spec : AzerothFriendActionRegistry::QueuedCatalog())
        {
            if (spec.mode == AzerothFriendActionRegistry::AFQueuedMode::None || !spec.allowAutonomous)
                continue;
            if (IsRawProviderAction(spec.name))
                continue;
            if (!first)
                ss << "; ";
            first = false;
            ss << spec.name << " (params: " << spec.paramsContract << ")";
        }
        ss << ". Never invent actions outside this list. Max steps: " << maxPlanSteps << ".";
        return ss.str();
    }

    bool ValidateAndNormalizeStep(Json const& stepJson, NativeBotSnapshot const& snap, NativePlannedStep& outStep)
    {
        if (!stepJson.is_object())
            return false;
        if (!(stepJson.count("action") > 0) || !stepJson["action"].is_string())
            return false;

        std::string const action = Lower(Trim(stepJson["action"].get<std::string>()));
        if (action.empty() || IsRawProviderAction(action) || AzerothFriendPlayerbotActions::IsDeniedAction(action))
            return false;

        AzerothFriendActionRegistry::QueuedActionSpec const* spec = AzerothFriendActionRegistry::FindQueued(action);
        if (!spec || spec->mode == AzerothFriendActionRegistry::AFQueuedMode::None || !spec->allowAutonomous)
            return false;

        Json const params = (stepJson.count("params") > 0) && stepJson["params"].is_object()
            ? stepJson["params"] : Json::object();

        if (action == "wait")
        {
            if (!(params.count("seconds") > 0) || !params["seconds"].is_number_integer())
                return false;
            int64 const sec = params["seconds"].get<int64>();
            if (sec < 0 || sec > static_cast<int64>(kMaxWaitSeconds))
                return false;
            outStep.actionType = "wait";
            outStep.paramsJson = Json({{"seconds", static_cast<uint32>(sec)}}).dump();
            return true;
        }

        if (action == "move_to")
        {
            if (!(params.count("x") > 0) || !params["x"].is_number() ||
                !(params.count("y") > 0) || !params["y"].is_number() ||
                !(params.count("z") > 0) || !params["z"].is_number())
                return false;

            double const x = params["x"].get<double>();
            double const y = params["y"].get<double>();
            double const z = params["z"].get<double>();
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
                std::abs(x) > kMaxCoordAbs || std::abs(y) > kMaxCoordAbs || std::abs(z) > kMaxCoordAbs)
                return false;

            Json cleanParams = {{"x", x}, {"y", y}, {"z", z}};
            if ((params.count("range") > 0))
            {
                if (!params["range"].is_number())
                    return false;
                double const r = params["range"].get<double>();
                if (!std::isfinite(r) || r <= 0.0 || r > kMaxMoveRange)
                    return false;
                cleanParams["range"] = r;
            }
            if ((params.count("map_id") > 0) || (params.count("map") > 0))
            {
                Json const& mapField = (params.count("map_id") > 0) ? params["map_id"] : params["map"];
                if (!mapField.is_number_unsigned())
                    return false;
                uint32 const mapId = mapField.get<uint32>();
                if (mapId != snap.mapId)
                    return false;
                cleanParams["map_id"] = mapId;
            }

            outStep.actionType = "move_to";
            outStep.paramsJson = cleanParams.dump();
            return true;
        }

        if (action == "set_action_mode")
        {
            if (!(params.count("mode") > 0) || !params["mode"].is_string())
                return false;
            std::string const mode = Lower(Trim(params["mode"].get<std::string>()));
            if (!IsValidPosture(mode))
                return false;
            outStep.actionType = action;
            outStep.paramsJson = Json({{"mode", mode}}).dump();
            return true;
        }

        if (action == "assist")
        {
            Json cleanParams = Json::object();
            if ((params.count("role") > 0))
            {
                if (!params["role"].is_string())
                    return false;
                std::string const role = Lower(Trim(params["role"].get<std::string>()));
                if (role != "dps" && role != "tank" && role != "aoe")
                    return false;
                cleanParams["role"] = role;
            }
            outStep.actionType = action;
            outStep.paramsJson = cleanParams.dump();
            return true;
        }

        if (action == "attack" || action == "target")
        {
            Json cleanParams = Json::object();
            if ((params.count("guid") > 0) && params["guid"].is_number_unsigned())
            {
                uint32 const guid = params["guid"].get<uint32>();
                if (guid == 0)
                    return false;
                cleanParams["guid"] = guid;
            }
            else if ((params.count("target") > 0) && params["target"].is_string())
            {
                std::string const tgt = Trim(params["target"].get<std::string>());
                if (tgt.empty() || tgt.size() > 64)
                    return false;
                cleanParams["target"] = tgt;
            }
            else if ((params.count("name") > 0) && params["name"].is_string())
            {
                std::string const name = Trim(params["name"].get<std::string>());
                if (name.empty() || name.size() > 64)
                    return false;
                cleanParams["name"] = name;
            }
            else
            {
                return false;
            }
            outStep.actionType = action;
            outStep.paramsJson = cleanParams.dump();
            return true;
        }

        if (action == "emote")
        {
            if (params.size() > 1 || (params.size() == 1 && !(params.count("emote") > 0)))
                return false;
            std::string emote = "nod";
            if ((params.count("emote") > 0))
            {
                if (!params["emote"].is_string())
                    return false;
                emote = Lower(Trim(params["emote"].get<std::string>()));
                if (emote.empty() || emote.size() > 32)
                    return false;
            }
            outStep.actionType = "emote";
            outStep.paramsJson = Json({{"emote", emote}}).dump();
            return true;
        }

        if (action == "emote")
        {
            if (!(params.count("emote") > 0) || !params["emote"].is_string())
                return false;
            std::string const emote = Lower(Trim(params["emote"].get<std::string>()));
            if (emote.empty() || emote.size() > 32)
                return false;
            for (unsigned char ch : emote)
            {
                if (!std::isalnum(ch) && ch != '_' && ch != '-')
                    return false;
            }
            outStep.actionType = "emote";
            outStep.paramsJson = Json({{"emote", emote}}).dump();
            return true;
        }

        if (action == "open")
        {
            if (!(params.count("guid") > 0) || !params["guid"].is_number_unsigned())
                return false;
            uint32 const guid = params["guid"].get<uint32>();
            if (guid == 0)
                return false;
            outStep.actionType = "open";
            outStep.paramsJson = Json({{"guid", guid}}).dump();
            return true;
        }

        if (action == "goto_service")
        {
            if (!(params.count("service") > 0) || !params["service"].is_string())
                return false;
            std::string const svc = Lower(Trim(params["service"].get<std::string>()));
            if (svc.empty() || svc.size() > 32)
                return false;
            outStep.actionType = "goto_service";
            outStep.paramsJson = Json({{"service", svc}}).dump();
            return true;
        }

        if (action == "goto_npc" || action == "goto_player")
        {
            if (!(params.count("name") > 0) || !params["name"].is_string())
                return false;
            std::string const name = Trim(params["name"].get<std::string>());
            if (name.empty() || name.size() > 64)
                return false;
            outStep.actionType = action;
            outStep.paramsJson = Json({{"name", name}}).dump();
            return true;
        }

        if (action == "goto_zone")
        {
            if (!(params.count("zone") > 0) || !params["zone"].is_string())
                return false;
            std::string const zone = Trim(params["zone"].get<std::string>());
            if (zone.empty() || zone.size() > 64)
                return false;
            outStep.actionType = "goto_zone";
            outStep.paramsJson = Json({{"zone", zone}}).dump();
            return true;
        }

        if (action == "quest_do")
        {
            if (!(params.count("quest_id") > 0) || !params["quest_id"].is_number_unsigned())
                return false;
            uint32 const qid = params["quest_id"].get<uint32>();
            if (qid == 0)
                return false;
            outStep.actionType = "quest_do";
            outStep.paramsJson = Json({{"quest_id", qid}}).dump();
            return true;
        }

        if (spec->paramsContract == "{}" || spec->paramsContract.empty())
        {
            if (!params.empty())
                return false;
            outStep.actionType = action;
            outStep.paramsJson = "{}";
            return true;
        }

        return false;
    }
}

NativeProviderService* NativeProviderService::instance()
{
    static NativeProviderService inst;
    return &inst;
}

NativeProviderService::~NativeProviderService()
{
    Stop();
}

void NativeProviderService::CancelAllHttp()
{
    std::lock_guard<std::mutex> lock(s_activeClientsMutex);
    for (httplib::Client* c : s_activeClients)
    {
        if (c)
            c->stop();
    }
}

void NativeProviderService::Start()
{
    if (!sAzerothFriendConfig->enable || !sAzerothFriendConfig->nativeModeEnable)
        return;

    if (_running.load())
        return;

    _stopping.store(false);
    ++_generation;
    _scheduleTimerMs = 0;
    _running.store(true);
    _worker = std::thread(&NativeProviderService::WorkerLoop, this);
    AF_LOG_INFO("[AzerothFriend] Native provider worker started.");
}

void NativeProviderService::Stop()
{
    if (!_running.load() && !_worker.joinable())
        return;

    _stopping.store(true);
    ++_generation;
    CancelAllHttp();
    _cv.notify_all();
    if (_worker.joinable())
        _worker.join();

    {
        std::lock_guard<std::mutex> lock(_mutex);
        _requests.clear();
        _responses.clear();
        _inFlightBots.clear();
    }
    _running.store(false);
    HandoffAllTrackedBots("Native provider stopped");
    AF_LOG_INFO("[AzerothFriend] Native provider worker stopped.");
}

void NativeProviderService::ObserveBotOutcomes(uint32 botGuid, BotNativeState& state)
{
    if (!sAFDispatcher)
        return;
    AFActionEventPage const page = sAFDispatcher->GetBotEvents(botGuid, state.lastObservedSeq, 16);
    if (page.events.empty())
        return;

    time_t const now = sWorld.GetGameTime();
    for (AFActionLifecycleEvent const& ev : page.events)
    {
        if (ev.seq > state.lastObservedSeq)
            state.lastObservedSeq = ev.seq;

        std::string summary = fmt::format("#{}:{}:{}:{}", ev.seq, ev.kind, ev.actionType, ev.outcomeCode);
        if (!ev.detail.empty())
            summary += " (" + ev.detail.substr(0, 80) + ")";
        state.recentOutcomes.push_back(std::move(summary));
        if (state.recentOutcomes.size() > 5)
            state.recentOutcomes.erase(state.recentOutcomes.begin());

        if (ev.kind == "plan_step_started")
        {
            state.planInProgress = true;
            state.planInProgressUntil = now + 60;
        }
        else if (ev.kind == "plan_step_completed")
        {
            state.consecutiveFailures = 0;
            if (ev.stepIndex + 1 >= ev.totalSteps)
                state.planInProgress = false;
        }
        else if (ev.kind == "plan_step_failed" || ev.kind == "plan_interrupted")
        {
            state.planInProgress = false;
            if (state.nextAllowedPlanAt > now + 2)
                state.nextAllowedPlanAt = now + 2;
        }
    }
}

void NativeProviderService::CancelAndHandoffBot(uint32 botGuid, Player* bot, BotNativeState& state, std::string const& reason)
{
    if (!state.activeInNative && !state.planInProgress && state.activePlanId.empty())
        return;

    if (sAFDispatcher)
        sAFDispatcher->InterruptBotPlan(botGuid, reason, true);

    std::string escapedReason = reason.substr(0, 200);
    CharacterDatabase.escape_string(escapedReason);
    CharacterDatabase.Execute(fmt::format(
        "UPDATE azeroth_friend_actions SET status = 'interrupted', failure_reason = '{}' "
        "WHERE bot_guid = {} AND status IN ('pending', 'claimed') AND plan_id LIKE 'native-%'",
        escapedReason, botGuid).c_str());

    if (bot && AzerothFriendAiControl::IsLeased(bot))
        AzerothFriendAiControl::Release(bot, reason, false);

    state.activeInNative = false;
    state.planInProgress = false;
    state.planInProgressUntil = 0;
    state.activePlanId.clear();
}

void NativeProviderService::HandoffAllTrackedBots(std::string const& reason)
{
    for (auto& kv : _botStates)
    {
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, kv.first));
        CancelAndHandoffBot(kv.first, bot, kv.second, reason);
    }
    _botStates.clear();
}

void NativeProviderService::Reload()
{
    Stop();
    Start();
}

void NativeProviderService::Update(uint32 diffMs)
{
    if (!sAzerothFriendConfig->enable || !sAzerothFriendConfig->nativeModeEnable)
    {
        if (_running.load())
            Stop();
        return;
    }

    if (!_running.load())
        Start();

    DrainResponses();
    ScheduleNextPlans(diffMs);
}

void NativeProviderService::ScheduleNextPlans(uint32 diffMs)
{
    if (!sAzerothFriendConfig->autonomyEnable || !sAzerothFriendConfig->actionQueueEnable)
    {
        HandoffAllTrackedBots("Autonomy or action queue disabled");
        return;
    }
    if (!sAFLiveState)
        return;

    _scheduleTimerMs += diffMs;
    if (_scheduleTimerMs < 1000)
        return;
    _scheduleTimerMs = 0;

    NativeProviderConfigSnapshot const cfg = CaptureConfigSnapshot();
    if (!cfg.enabled || cfg.providerUrl.empty() || cfg.model.empty())
        return;

    time_t const now = sWorld.GetGameTime();
    uint64 const gen = _generation.load();
    std::vector<BotControlRecord> const controlled = sAFLiveState->GetControlledBots();
    std::unordered_set<uint32> eligibleGuids;

    for (BotControlRecord const& rec : controlled)
    {
        BotNativeState& state = _botStates[rec.botGuid];
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.botGuid));
        Player* owner = rec.masterGuid ? sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.masterGuid)) : nullptr;
        std::string denyReason;

        bool const claimed = bot && AzerothFriendBotController::IsBotClaimed(bot);
        bool const ownedOnline = bot && bot->IsInWorld() && bot->IsAlive() && owner && owner->IsInWorld() &&
                                 AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason);

        if (!rec.enabled || !rec.autonomyEnabled || rec.masterGuid == 0 || claimed || !ownedOnline)
        {
            CancelAndHandoffBot(rec.botGuid, bot, state,
                                claimed ? "Bot claimed by owner"
                                        : (!rec.autonomyEnabled ? "Autonomy disabled" : "Bot unavailable for native mode"));
            state.lastControlRevision = rec.controlRevision;
            continue;
        }

        if (state.activeInNative && state.lastControlRevision != 0 && state.lastControlRevision != rec.controlRevision)
            CancelAndHandoffBot(rec.botGuid, bot, state, "Control revision changed");

        state.activeInNative = true;
        state.lastControlRevision = rec.controlRevision;
        eligibleGuids.insert(rec.botGuid);

        ObserveBotOutcomes(rec.botGuid, state);

        if (state.planInProgress && now < state.planInProgressUntil)
            continue;
        if (state.planInProgress && now >= state.planInProgressUntil)
            state.planInProgress = false;

        if (now < state.nextAllowedPlanAt)
            continue;
        if (bot->IsInCombat())
            continue;

        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_inFlightBots.find(rec.botGuid) != _inFlightBots.end() || _requests.size() >= kMaxNativeQueue)
                continue;

            NativeBotSnapshot snap;
            snap.botGuid = rec.botGuid;
            snap.botName = rec.botName;
            snap.masterGuid = rec.masterGuid;
            snap.controlRevision = rec.controlRevision;
            snap.mapId = bot->GetMapId();
            snap.zoneId = bot->GetZoneId();
            snap.x = bot->GetPositionX();
            snap.y = bot->GetPositionY();
            snap.z = bot->GetPositionZ();
            snap.healthPct = static_cast<uint8>(bot->GetHealthPercent());
            snap.powerPct = static_cast<uint8>(bot->GetPowerPercent(bot->GetPowerType()));
            snap.inCombat = bot->IsInCombat();
            snap.isAlive = bot->IsAlive();
            snap.autonomyEnabled = rec.autonomyEnabled;
            snap.generation = gen;
            snap.masterDist = bot->GetDistance(owner);
            snap.masterInCombat = owner->IsInCombat();
            snap.actionMode = rec.actionMode.empty() ? "travel" : rec.actionMode;
            snap.currentGoal = rec.currentGoal;
            snap.longTermGoal = rec.longTermGoal;
            snap.recentOutcomes = state.recentOutcomes;

            _inFlightBots[rec.botGuid] = gen;
            _requests.push_back(NativePlanRequest{cfg, std::move(snap)});
        }
        _cv.notify_one();
    }

    for (auto it = _botStates.begin(); it != _botStates.end();)
    {
        if (eligibleGuids.find(it->first) == eligibleGuids.end())
        {
            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, it->first));
            CancelAndHandoffBot(it->first, bot, it->second, "Bot unenrolled from native mode");
            it = _botStates.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void NativeProviderService::DrainResponses()
{
    std::deque<NativePlanResponse> ready;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_responses.empty())
            return;
        ready.swap(_responses);
    }

    time_t const now = sWorld.GetGameTime();
    uint64 const currentGen = _generation.load();
    uint32 const intervalSec = std::max<uint32>(5, sAzerothFriendConfig->nativeModePlanIntervalSeconds);

    for (NativePlanResponse const& resp : ready)
    {
        if (resp.generation != currentGen)
            continue;

        BotNativeState& state = _botStates[resp.botGuid];
        if (!resp.ok || (resp.steps.empty() && resp.posture.empty()))
        {
            ++state.consecutiveFailures;
            uint32 const mult = std::min<uint32>(4, 1u << std::min<uint32>(2, state.consecutiveFailures));
            state.nextAllowedPlanAt = now + static_cast<time_t>(std::min<uint32>(120, intervalSec * mult));
            if (!resp.error.empty() && sAzerothFriendConfig->debug)
                AF_LOG_DEBUG("[AzerothFriend] Native plan error for bot {}: {}", resp.botGuid, resp.error);
            continue;
        }
        if (!sAzerothFriendConfig->enable || !sAzerothFriendConfig->nativeModeEnable ||
            !sAzerothFriendConfig->autonomyEnable || !sAzerothFriendConfig->actionQueueEnable)
            continue;
        if (!sAFLiveState)
            continue;

        BotControlRecord liveControl;
        if (!sAFLiveState->GetBotControl(resp.botGuid, liveControl) ||
            !liveControl.enabled || !liveControl.autonomyEnabled ||
            liveControl.masterGuid == 0 || liveControl.controlRevision != resp.controlRevision)
            continue;

        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, resp.botGuid));
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, liveControl.masterGuid));
        std::string denyReason;
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !owner || !owner->IsInWorld())
            continue;
        if (bot->GetMapId() != resp.mapId || AzerothFriendBotController::IsBotClaimed(bot))
            continue;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason))
            continue;

        bool allStepsValid = true;
        for (NativePlannedStep const& step : resp.steps)
        {
            if (IsRawProviderAction(step.actionType) ||
                !AzerothFriendActionRegistry::IsQueuedSupported(step.actionType, "autonomous") ||
                AzerothFriendPlayerbotActions::IsDeniedAction(step.actionType))
            {
                allStepsValid = false;
                break;
            }
        }
        if (!allStepsValid)
        {
            ++state.consecutiveFailures;
            state.nextAllowedPlanAt = now + static_cast<time_t>(intervalSec);
            continue;
        }

        if (!resp.posture.empty() && IsValidPosture(resp.posture))
        {
            std::string applyReason;
            if (AzerothFriendAiControl::ApplyMode(bot, resp.posture, &applyReason))
            {
                liveControl.actionMode = resp.posture;
                sAFLiveState->UpsertBotControl(liveControl);
            }
        }

        state.consecutiveFailures = 0;
        state.nextAllowedPlanAt = now + static_cast<time_t>(intervalSec);

        if (resp.steps.empty())
            continue;

        std::string const planId = MakePlanId(resp.botGuid);
        uint8 const totalSteps = static_cast<uint8>(resp.steps.size());
        std::string escapedThought = resp.thought.substr(0, 250);
        CharacterDatabase.escape_string(escapedThought);

        for (uint8 idx = 0; idx < totalSteps; ++idx)
        {
            Json boundParams = Json::parse(resp.steps[idx].paramsJson, nullptr, false);
            if (!boundParams.is_object())
                boundParams = Json::object();
            boundParams["_plan_owner_guid"] = liveControl.masterGuid;

            std::string escapedAction = resp.steps[idx].actionType;
            std::string escapedParams = boundParams.dump();
            CharacterDatabase.escape_string(escapedAction);
            CharacterDatabase.escape_string(escapedParams);

            std::string const sql = fmt::format(
                "INSERT INTO azeroth_friend_actions "
                "(bot_guid, plan_id, step_index, total_steps, action_type, params_json, thought, "
                " control_revision, authority, origin_source_guid, expires_at, status) "
                "VALUES ({}, '{}', {}, {}, '{}', '{}', '{}', {}, 'autonomous', {}, DATE_ADD(NOW(), INTERVAL 60 SECOND), 'pending')",
                resp.botGuid, planId, static_cast<uint32>(idx), static_cast<uint32>(totalSteps),
                escapedAction, escapedParams, escapedThought,
                liveControl.controlRevision, liveControl.masterGuid);
            CharacterDatabase.Execute(sql.c_str());
        }

        state.planInProgress = true;
        state.planInProgressUntil = now + 60;
        state.activePlanId = planId;
    }
}

void NativeProviderService::WorkerLoop()
{
    while (!_stopping.load())
    {
        NativePlanRequest req;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            _cv.wait(lock, [this]() { return _stopping.load() || !_requests.empty(); });
            if (_stopping.load())
                break;
            req = std::move(_requests.front());
            _requests.pop_front();
        }

        NativePlanResponse resp = ExecuteRequest(req.config, req.snapshot);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _inFlightBots.erase(req.snapshot.botGuid);
            if (!_stopping.load())
                _responses.push_back(std::move(resp));
        }
    }
}

NativePlanResponse NativeProviderService::ExecuteRequest(NativeProviderConfigSnapshot const& cfg,
                                                         NativeBotSnapshot const& snap)
{
    NativePlanResponse resp;
    resp.botGuid = snap.botGuid;
    resp.controlRevision = snap.controlRevision;
    resp.mapId = snap.mapId;
    resp.generation = snap.generation;

    ParsedUrl parsed;
    if (!ParseProviderUrl(cfg.providerUrl, parsed))
    {
        resp.error = "Invalid native provider URL.";
        return resp;
    }

    if (!parsed.isHttps &&
        !(cfg.allowInsecureLocalHttp && IsLoopbackHost(parsed.host)) &&
        !IsAllowedHttpHost(parsed.host, cfg.allowedHttpHosts))
    {
        resp.error = "Plaintext HTTP blocked by TLS policy for host.";
        return resp;
    }

    std::string const apiKey = ResolveApiKey(cfg);
    if (apiKey.empty() && !IsLoopbackHost(parsed.host))
    {
        resp.error = "Native provider API key is missing (configure AiPlayerbot.LLMApiKey or env:OPENAI_API_KEY).";
        return resp;
    }
    std::string const systemPrompt = BuildDynamicSystemPrompt(cfg.maxPlanSteps);

    Json userState = {
        {"bot", snap.botName},
        {"map_id", snap.mapId},
        {"zone_id", snap.zoneId},
        {"pos", {{"x", snap.x}, {"y", snap.y}, {"z", snap.z}}},
        {"health_pct", snap.healthPct},
        {"power_pct", snap.powerPct},
        {"in_combat", snap.inCombat},
        {"master_dist", snap.masterDist},
        {"master_in_combat", snap.masterInCombat},
        {"action_mode", snap.actionMode},
        {"current_goal", snap.currentGoal},
        {"long_term_goal", snap.longTermGoal},
        {"recent_outcomes", snap.recentOutcomes}
    };

    Json payload = {
        {"model", cfg.model},
        {"temperature", 0.2},
        {"max_tokens", 256},
        {"messages", Json::array({
            {{"role", "system"}, {"content", systemPrompt}},
            {{"role", "user"}, {"content", userState.dump()}}
        })}
    };

    try
    {
        httplib::Client client(parsed.base);
        ScopedClient scoped(&client);
        client.set_connection_timeout(static_cast<time_t>(cfg.connectTimeoutSeconds), 0);
        client.set_read_timeout(static_cast<time_t>(cfg.requestTimeoutSeconds), 0);
        client.set_write_timeout(static_cast<time_t>(cfg.requestTimeoutSeconds), 0);
        if (parsed.isHttps)
        {
            if (!cfg.caCertFile.empty())
                client.set_ca_cert_path(cfg.caCertFile);
            client.enable_server_certificate_verification(true);
        }

        httplib::Headers headers = {{"Content-Type", "application/json"}};
        if (!apiKey.empty())
            headers.emplace("Authorization", "Bearer " + apiKey);

        std::string responseBody;
        bool exceededMaxBytes = false;
        bool deadlineExceeded = false;
        auto const deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(cfg.requestTimeoutSeconds);

        httplib::Request req;
        req.method = "POST";
        req.path = parsed.path;
        req.headers = std::move(headers);
        req.body = payload.dump();
        req.response_handler = [&](httplib::Response const& res) -> bool {
            if (res.has_header("Content-Length") &&
                res.get_header_value_u64("Content-Length") > cfg.maxResponseBytes)
            {
                exceededMaxBytes = true;
                return false;
            }
            return true;
        };
        req.content_receiver = [&](char const* data, size_t len, uint64_t, uint64_t) -> bool {
            if (std::chrono::steady_clock::now() > deadline)
            {
                deadlineExceeded = true;
                return false;
            }
            if (responseBody.size() + len > cfg.maxResponseBytes)
            {
                exceededMaxBytes = true;
                return false;
            }
            responseBody.append(data, len);
            return true;
        };

        auto res = client.send(req);
        if (exceededMaxBytes || deadlineExceeded || !res || res->status < 200 || res->status >= 300)
        {
            resp.error = exceededMaxBytes ? "Provider response exceeded MaxResponseBytes."
                       : deadlineExceeded ? "Provider request exceeded deadline."
                       : !res ? (std::string("HTTP transport error: ") + httplib::to_string(res.error()))
                       : ("Provider returned HTTP " + std::to_string(res->status));
            resp.error = RedactSecret(resp.error, apiKey);
            return resp;
        }

        Json parsedResp = Json::parse(responseBody, nullptr, false);
        if (parsedResp.is_discarded() || !(parsedResp.count("choices") > 0) ||
            !parsedResp["choices"].is_array() || parsedResp["choices"].empty())
        {
            resp.error = "Malformed provider JSON response.";
            return resp;
        }

        Json const& msg = parsedResp["choices"][0];
        if (!(msg.count("message") > 0) || !(msg["message"].count("content") > 0) ||
            !msg["message"]["content"].is_string())
        {
            resp.error = "Missing assistant content in provider response.";
            return resp;
        }

        std::string const content = StripMarkdownFences(msg["message"]["content"].get<std::string>());
        Json planJson = Json::parse(content, nullptr, false);
        if (planJson.is_discarded() || !planJson.is_object() ||
            !(planJson.count("steps") > 0) || !planJson["steps"].is_array())
        {
            resp.error = "Provider content is not a valid structured plan.";
            return resp;
        }

        if ((planJson.count("thought") > 0) && planJson["thought"].is_string())
            resp.thought = planJson["thought"].get<std::string>();

        if ((planJson.count("posture") > 0))
        {
            if (!planJson["posture"].is_string())
            {
                resp.error = "Invalid posture field type.";
                return resp;
            }
            std::string const posture = Lower(Trim(planJson["posture"].get<std::string>()));
            if (!posture.empty() && !IsValidPosture(posture))
            {
                resp.error = "Unsupported posture value.";
                return resp;
            }
            resp.posture = posture;
        }

        Json const& stepsArr = planJson["steps"];
        if (stepsArr.size() > cfg.maxPlanSteps || (stepsArr.empty() && resp.posture.empty()))
        {
            resp.error = "Plan step count out of bounds.";
            return resp;
        }

        for (Json const& s : stepsArr)
        {
            NativePlannedStep step;
            if (!ValidateAndNormalizeStep(s, snap, step))
            {
                resp.steps.clear();
                resp.error = "Plan contained unsupported or invalid step.";
                return resp;
            }
            resp.steps.push_back(std::move(step));
        }

        resp.ok = !resp.steps.empty() || !resp.posture.empty();
        return resp;
    }
    catch (std::exception const& ex)
    {
        resp.error = RedactSecret(std::string("Native provider exception: ") + ex.what(), apiKey);
        return resp;
    }
    catch (...)
    {
        resp.error = "Unknown native provider exception.";
        return resp;
    }
}
}
