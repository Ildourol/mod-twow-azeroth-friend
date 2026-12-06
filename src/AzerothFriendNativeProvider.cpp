#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCommand.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendExpression.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendPostureSelector.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "Chat/Chat.h"
#include "Database/DatabaseEnv.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/Item.h"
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
#include <limits>
#include <list>
#include <random>
#include <sstream>
#include <unordered_set>

namespace AzerothFriend
{
namespace
{
    using Json = nlohmann::json;

    std::string FormatProviderTokenUsage(Json const& response)
    {
        auto const usage = response.find("usage");
        if (usage == response.end() || !usage->is_object())
            return {};

        auto readCount = [](Json const& object, char const* key) -> int64
        {
            auto const value = object.find(key);
            if (value == object.end() || !value->is_number_integer())
                return -1;
            if (*value < 0 || *value > 2147483647)
                return -1;
            return value->get<int64>();
        };
        auto const input = readCount(*usage, "input_tokens");
        auto const output = readCount(*usage, "output_tokens");
        auto const prompt = input >= 0 ? input : readCount(*usage, "prompt_tokens");
        auto const completion = output >= 0 ? output : readCount(*usage, "completion_tokens");
        auto total = readCount(*usage, "total_tokens");
        if (total < 0 && prompt >= 0 && completion >= 0)
            total = prompt + completion;
        if (total < 0)
            return {};

        auto const details = usage->find(output >= 0 ? "output_tokens_details" : "completion_tokens_details");
        auto const reasoning = details != usage->end() && details->is_object()
            ? readCount(*details, "reasoning_tokens") : -1;
        return fmt::format("Total={} P={} C={} R={}", total,
                           std::max<int64>(0, prompt), std::max<int64>(0, completion), std::max<int64>(0, reasoning));
    }

    constexpr size_t kMaxNativeQueue = 32;
    constexpr size_t kMaxHostileNpcs = 6;
    constexpr uint32 kMaxWaitSeconds = 300;
    constexpr float kMaxCoordAbs = 64000.0f;
    constexpr float kMaxMoveRange = 50.0f;

    struct HostileCreatureCheck
    {
        Player const* bot;
        float range;
        bool operator()(Creature* c) const
        {
            return c && c->IsInWorld() && c->IsAlive() &&
                   c->GetObjectGuid().GetHigh() == HIGHGUID_UNIT &&
                   bot->IsWithinDistInMap(c, range);
        }
    };

    std::vector<NativeHostileNpc> CollectBoundedHostileNpcs(Player* bot, Player* owner)
    {
        std::vector<NativeHostileNpc> result;
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !bot->GetMap())
            return result;

        float const scanDist = std::max(10.0f, std::min(60.0f, sAzerothFriendConfig->scanRadius));
        Unit* const masterSelected = (owner && owner->IsInWorld() && owner->GetMap() == bot->GetMap())
            ? owner->GetSelectedUnit() : nullptr;

        std::list<Creature*> creatures;
        HostileCreatureCheck check{ bot, scanDist };
        MaNGOS::CreatureListSearcher<HostileCreatureCheck> searcher(creatures, check);
        Cell::VisitGridObjects(bot, searcher, scanDist);

        int32 const botLevel = static_cast<int32>(bot->GetLevel());
        for (Creature* c : creatures)
        {
            if (!c)
                continue;
            CreatureInfo const* info = c->GetCreatureInfo();
            if (info && info->type == CREATURE_TYPE_CRITTER)
                continue;
            if (c->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE))
                continue;
            if (!bot->IsValidAttackTarget(c) || bot->IsFriendlyTo(c))
                continue;
            if (sAzerothFriendConfig->snapshotLineOfSight && !bot->IsWithinLOSInMap(c))
                continue;

            uint32 const guid = c->GetObjectGuid().GetCounter();
            if (guid == 0)
                continue;

            NativeHostileNpc npc;
            npc.guid = guid;
            npc.guidEntry = c->GetObjectGuid().GetEntry();
            char const* rawName = c->GetName();
            npc.name = rawName ? std::string(rawName).substr(0, 48) : std::string();
            npc.level = static_cast<uint32>(c->GetLevel());
            npc.levelDiff = static_cast<int32>(c->GetLevel()) - botLevel;
            npc.dist = std::round(bot->GetDistance(c) * 10.0f) / 10.0f;
            npc.inCombat = c->IsInCombat();
            npc.elite = c->IsElite();
            npc.isMasterTarget = (masterSelected && masterSelected == c);
            npc.viable = npc.isMasterTarget || npc.inCombat ||
                         (!npc.elite && npc.levelDiff <= 3 && npc.dist <= 40.0f);
            result.push_back(std::move(npc));
        }

        std::sort(result.begin(), result.end(), [](NativeHostileNpc const& a, NativeHostileNpc const& b)
        {
            if (a.isMasterTarget != b.isMasterTarget)
                return a.isMasterTarget > b.isMasterTarget;
            if (a.inCombat != b.inCombat)
                return a.inCombat > b.inCombat;
            if (a.viable != b.viable)
                return a.viable > b.viable;
            return a.dist < b.dist;
        });

        if (result.size() > kMaxHostileNpcs)
            result.resize(kMaxHostileNpcs);

        return result;
    }

    bool IsValidHostileUnit(Player const* bot, Unit const* target)
    {
        if (!bot || !target || !bot->IsInWorld() || !target->IsInWorld() ||
            !bot->GetMap() || target->GetMap() != bot->GetMap() ||
            target->GetInstanceId() != bot->GetInstanceId() ||
            !target->IsAlive())
            return false;
        if (target->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE))
            return false;
        if (!bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
            return false;
        if (Creature const* c = target->ToCreature())
        {
            if (CreatureInfo const* info = c->GetCreatureInfo())
            {
                if (info->type == CREATURE_TYPE_CRITTER)
                    return false;
            }
        }
        return true;
    }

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

    bool HasConcreteMoveIntent(NativeBotSnapshot const& snap)
    {
        if (!Trim(snap.memorySummary).empty())
            return true;
        if (!snap.activeQuestsJson.empty() && snap.activeQuestsJson != "[]")
            return true;
        if (!snap.hostileNpcs.empty() || snap.masterInCombat || snap.masterHasHostileTarget)
            return true;
        if (snap.masterDist > 15.0f)
            return true;
        for (NativeChatMessage const& msg : snap.recentChat)
        {
            if (msg.isCommand)
                return true;
        }
        return false;
    }

    bool HasRecentMoveHopWithoutIntent(NativeBotSnapshot const& snap)
    {
        if (HasConcreteMoveIntent(snap) || snap.correlatedOutcomes.empty())
            return false;
        NativeStepCorrelation const& last = snap.correlatedOutcomes.back();
        return last.actionType == "move_hop" || last.actionType == "move_to";
    }

    std::string Lower(std::string value)
    {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return value;
    }

    bool StartsWith(std::string const& value, std::string const& prefix)
    {
        return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
    }

    std::string ModelLeaf(std::string model)
    {
        model = Lower(Trim(std::move(model)));
        size_t const slash = model.rfind('/');
        if (slash != std::string::npos)
            model.erase(0, slash + 1);
        return model;
    }

    bool UsesModernCompletionLimit(std::string const& model)
    {
        std::string const leaf = ModelLeaf(model);
        return StartsWith(leaf, "gpt-5") ||
               StartsWith(leaf, "o1") ||
               StartsWith(leaf, "o3") ||
               StartsWith(leaf, "o4");
    }

    bool IsResponsesEndpointPath(std::string const& path)
    {
        std::string lower = Lower(path);
        size_t const query = lower.find('?');
        if (query != std::string::npos)
            lower.erase(query);
        while (lower.size() > 1 && lower.back() == '/')
            lower.pop_back();
        return lower.size() >= 10 &&
               lower.compare(lower.size() - 10, 10, "/responses") == 0;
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
        if (out.path == "/" || out.path == "/v1" || out.path == "/v1/")
            out.path = "/v1/chat/completions";

        std::string portStr;
        if (authority.front() == '[')
        {
            size_t const close = authority.find(']');
            if (close == std::string::npos)
                return false;
            out.host = authority.substr(1, close - 1);
            if (close + 1 < authority.size())
            {
                if (authority[close + 1] != ':')
                    return false;
                portStr = authority.substr(close + 2);
            }
        }
        else
        {
            size_t const colon = authority.rfind(':');
            if (colon != std::string::npos)
            {
                out.host = authority.substr(0, colon);
                portStr = authority.substr(colon + 1);
            }
            else
            {
                out.host = authority;
            }
        }

        if (!portStr.empty())
        {
            if (portStr.size() > 5 ||
                !std::all_of(portStr.begin(), portStr.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                return false;
            unsigned long const portVal = std::strtoul(portStr.c_str(), nullptr, 10);
            if (portVal == 0 || portVal > 65535)
                return false;
        }

        return !out.host.empty();
    }

    std::string ResolveApiKey(NativeProviderConfigSnapshot const& cfg)
    {
        std::string configured = Trim(cfg.apiKey);
        if (Lower(configured) == "your_api_key_here")
            configured.clear();

        if (configured.size() >= 4 && Lower(configured.substr(0, 4)) == "env:")
        {
            std::string const varName = Trim(configured.substr(4));
            if (!varName.empty())
            {
                if (char const* val = std::getenv(varName.c_str()))
                {
                    std::string trimmed = Trim(val);
                    if (!trimmed.empty())
                        return trimmed;
                }
            }
            if (varName != "OPENAI_API_KEY")
                return "";
            configured.clear();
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
        // Strip leading <think>...</think> blocks emitted by some reasoning models.
        while (StartsWith(Lower(raw), "<think>"))
        {
            size_t const endThink = Lower(raw).find("</think>");
            if (endThink == std::string::npos)
                break;
            raw = Trim(raw.substr(endThink + 8));
        }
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

    std::string ExtractProviderContent(Json const& root)
    {
        if (root.is_object() && root.count("choices") > 0 && root["choices"].is_array() && !root["choices"].empty())
        {
            Json const& choice = root["choices"][0];
            if (choice.is_object() && choice.count("message") > 0 && choice["message"].is_object())
            {
                Json const& message = choice["message"];
                if (message.count("content") > 0)
                {
                    Json const& content = message["content"];
                    if (content.is_string())
                        return content.get<std::string>();
                    if (content.is_array())
                    {
                        std::string combined;
                        for (Json const& part : content)
                        {
                            if (part.is_object() && part.count("text") > 0 && part["text"].is_string())
                            {
                                if (!combined.empty())
                                    combined += '\n';
                                combined += part["text"].get<std::string>();
                            }
                        }
                        if (!combined.empty())
                            return combined;
                    }
                }
            }
            if (choice.is_object() && choice.count("text") > 0 && choice["text"].is_string())
                return choice["text"].get<std::string>();
        }

        if (root.is_object() && root.count("output_text") > 0 && root["output_text"].is_string())
            return root["output_text"].get<std::string>();
        if (root.is_object() && root.count("response") > 0 && root["response"].is_string())
            return root["response"].get<std::string>();
        if (root.is_object() && root.count("content") > 0 && root["content"].is_string())
            return root["content"].get<std::string>();

        // Ollama native /api/chat shape: {"message":{"role":"assistant","content":"..."}}
        if (root.is_object() && root.count("message") > 0 && root["message"].is_object() &&
            root["message"].count("content") > 0 && root["message"]["content"].is_string())
            return root["message"]["content"].get<std::string>();

        if (root.is_object() && root.count("output") > 0 && root["output"].is_array())
        {
            std::string combined;
            for (Json const& output : root["output"])
            {
                if (!output.is_object() || output.count("content") == 0 || !output["content"].is_array())
                    continue;
                for (Json const& part : output["content"])
                {
                    if (part.is_object() && part.count("text") > 0 && part["text"].is_string())
                    {
                        if (!combined.empty())
                            combined += '\n';
                        combined += part["text"].get<std::string>();
                    }
                }
            }
            if (!combined.empty())
                return combined;
        }

        if (root.is_object() && root.count("candidates") > 0 && root["candidates"].is_array() && !root["candidates"].empty())
        {
            Json const& candidate = root["candidates"][0];
            if (candidate.is_object() && candidate.count("content") > 0 && candidate["content"].is_object())
            {
                Json const& content = candidate["content"];
                if (content.count("parts") > 0 && content["parts"].is_array() && !content["parts"].empty())
                {
                    std::string combined;
                    for (Json const& part : content["parts"])
                    {
                        if (part.is_object() && part.count("text") > 0 && part["text"].is_string())
                        {
                            if (part.count("thought") > 0 && part["thought"].is_boolean() && part["thought"].get<bool>())
                                continue;
                            if (!combined.empty())
                                combined += '\n';
                            combined += part["text"].get<std::string>();
                        }
                    }
                    if (!combined.empty())
                        return combined;
                }
            }
        }

        return "";
    }

    std::string DescribeEmptyContent(Json const& root)
    {
        if (root.is_object() && root.count("choices") > 0 && root["choices"].is_array() && !root["choices"].empty())
        {
            Json const& choice = root["choices"][0];
            if (choice.is_object() && choice.count("message") > 0 && choice["message"].is_object())
            {
                std::ostringstream detail;
                detail << "Missing assistant content in provider response";
                if (choice.count("finish_reason") > 0 && choice["finish_reason"].is_string())
                    detail << "; finish_reason=" << choice["finish_reason"].get<std::string>();
                if (root.count("usage") > 0 && root["usage"].is_object())
                {
                    Json const& usage = root["usage"];
                    if (usage.count("completion_tokens") > 0 && usage["completion_tokens"].is_number_integer())
                        detail << "; completion_tokens=" << usage["completion_tokens"].get<int64>();
                    if (usage.count("completion_tokens_details") > 0 && usage["completion_tokens_details"].is_object())
                    {
                        Json const& details = usage["completion_tokens_details"];
                        if (details.count("reasoning_tokens") > 0 && details["reasoning_tokens"].is_number_integer())
                            detail << "; reasoning_tokens=" << details["reasoning_tokens"].get<int64>();
                    }
                }
                return detail.str() + ".";
            }
        }
        if (root.is_object() && root.count("output") > 0 && root["output"].is_array())
        {
            std::ostringstream detail;
            detail << "Missing assistant content in provider response";
            if (root.count("status") > 0 && root["status"].is_string())
                detail << "; status=" << root["status"].get<std::string>();
            return detail.str() + ".";
        }
        return "Missing assistant content in provider response.";
    }

    Json ParsePlanJsonObject(std::string const& rawContent)
    {
        std::string const cleaned = StripMarkdownFences(rawContent);
        Json parsed = Json::parse(cleaned, nullptr, false);
        if (!parsed.is_discarded() && parsed.is_object())
            return parsed;

        // Fallback: extract first balanced JSON object if model emitted prose around JSON.
        size_t searchPos = 0;
        while (searchPos < cleaned.size())
        {
            size_t const start = cleaned.find('{', searchPos);
            if (start == std::string::npos)
                return Json();

            int depth = 0;
            bool inString = false;
            bool escaped = false;
            bool closed = false;
            for (size_t i = start; i < cleaned.size(); ++i)
            {
                char const ch = cleaned[i];
                if (inString)
                {
                    if (escaped)
                        escaped = false;
                    else if (ch == '\\')
                        escaped = true;
                    else if (ch == '"')
                        inString = false;
                    continue;
                }
                if (ch == '"')
                {
                    inString = true;
                }
                else if (ch == '{')
                {
                    ++depth;
                }
                else if (ch == '}')
                {
                    --depth;
                    if (depth == 0)
                    {
                        Json candidate = Json::parse(cleaned.substr(start, i - start + 1), nullptr, false);
                        if (!candidate.is_discarded() && candidate.is_object())
                            return candidate;
                        searchPos = i + 1;
                        closed = true;
                        break;
                    }
                }
            }
            if (!closed)
                break;
        }
        return Json();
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
        cfg.maxPlanSteps = std::min(sAzerothFriendConfig->nativeModeMaxPlanSteps,
                                    sAzerothFriendConfig->multiActionPlanMaxSteps);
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

    bool IsForbiddenAutonomousAction(std::string const& action)
    {
        if (IsRawProviderAction(action) || action == "say")
            return true;

        static std::unordered_set<std::string> const kForbidden = {
            "trade", "trade_start", "trade_accept", "trade_cancel",
            "trade_set_item", "trade_clear_item", "trade_set_gold",
            "give_gold", "send_mail", "mail",
            "sell", "sell_junk", "sell_junk_preview", "buy",
            "repair_errand", "ah_look", "ah_sell", "ah_buy",
            "disenchant", "destroy_item", "bank", "guild_bank"
        };
        return kForbidden.count(action) > 0;
    }

    bool HasSafeStringParam(std::string const& value, size_t maxLen)
    {
        if (value.empty() || value.size() > maxLen)
            return false;
        if (value.front() == '.' || value.front() == '/')
            return false;
        for (unsigned char ch : value)
        {
            if (ch < 0x20 || ch == ';')
                return false;
        }
        return true;
    }

    bool HasViableHostileTarget(NativeBotSnapshot const& snap)
    {
        if (snap.masterHasHostileTarget)
            return true;
        for (NativeHostileNpc const& npc : snap.hostileNpcs)
        {
            if (npc.viable)
                return true;
        }
        return false;
    }

    bool ShouldBlockMovementLoop(NativeBotSnapshot const& snap, bool planHasAttackStep)
    {
        if (HasRecentMoveHopWithoutIntent(snap))
            return true;
        if (planHasAttackStep || snap.correlatedOutcomes.empty())
            return false;
        if (snap.masterDist > 25.0f || !HasViableHostileTarget(snap))
            return false;
        NativeStepCorrelation const& last = snap.correlatedOutcomes.back();
        return last.actionType == "move_hop" || last.actionType == "move_to";
    }

    std::string BuildDynamicSystemPrompt(uint32 maxPlanSteps)
    {
        std::ostringstream ss;
        ss << "You are a World of Warcraft companion planner. Output ONLY valid JSON: "
           << "{\"thought\":\"short reason\","
           << "\"posture\":\"combat|travel|idle|social (optional, ONLY honored when action_mode is automatic)\","
           << "\"steps\":[{\"action\":\"<name>\",\"params\":{...}}]}. "
           << "Respect the companion's owner-selected action_mode; only recommend posture changes when action_mode is automatic. "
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
        ss << ". Never invent actions outside this list. Max steps: " << maxPlanSteps << ". "
           << "Check bot vitals, combat/mount state, hostile_npcs, active_quests, and recent_outcomes before choosing actions; "
           << "When action_mode is automatic, prioritize: (1) self-defense (combat/attack when in_combat, master_in_combat, or immediate threat), "
           << "(2) recover (idle/eat_drink/wait when effective_mode is idle or vitals are low), "
           << "(3) follow (travel when effective_mode is travel or master_dist > 15), "
           << "(4) grounded objective progress (memory_summary, active_quests via quest_do, or grounded hostile_npcs/move_hop). "
           << "Use memory_summary (unified memory of talks, owner commands, and recent autonomous thinking/actions) to behave like a real player and continue with a coherent sequence of steps. Keep the effective posture unless a concrete change in the situation warrants a new one. "
           << "Always include at least one step in steps unless action_mode is automatic and only a posture change is needed. "
           << "Summarize the immediate action in the thought. Avoid announcing a different objective from the steps. "
           << "do not repeat failed actions or pick actions whose preconditions fail (e.g. eat_drink/mount in combat, dismount when not mounted). "
           << "When hostile_npcs is present and engagement is appropriate, use attack(guid) with an exact guid from hostile_npcs (never invent guids or use nearby_friendly_npcs guids). Only use attack(master_target=true) when master_has_hostile_target is true; otherwise pick an exact guid from hostile_npcs. "
           << "For grind, hunt, or attack intent (from memory_summary, recent_chat, or combat posture): prefer attack(master_target=true) when master_has_hostile_target is true, or attack(guid) on a viable=true target in hostile_npcs over move_hop, move_to, or goto_hunt; only use goto_hunt when hostile_npcs has no viable target, effective_mode is not idle, and not catching up to owner. "
           << "Never emit raw chat/GM commands (.bot, /, ;), playerbot_action/playerbot_command/strategy, or trade/item/currency transfers (trade*, give_gold, send_mail, sell*, buy, ah_*, destroy_item). "
           << "In idle action_mode without active combat or master_has_hostile_target, do not initiate attack or goto_hunt. "
           << "When active_quests is present, use quest_do(quest_id) to progress incomplete item/kill/object objectives or move to turn in complete quests (when needs_reward_choice is false). "
           << "Only use move_hop(nav_epoch, candidate_id) or move_to when advancing a concrete intent (memory_summary, active_quests, approaching hostile_npcs, or closing master_dist > 15) with nav.nav_epoch and a candidate where can_move is true and temporarily_blocked is false; when idle with no concrete intent, use wait instead of repeating move_hop. "
           << "Use personality (when provided) for tone/thought style only; never override safety, ownership, or action preconditions. "
           << "correlated_outcomes distinguishes dispatch/handoff (stage=handed_off/dispatched) from step outcome (stage=step_completed/step_failed/step_interrupted) and objective_completed (always false for mere step dispatch or completion). "
           << "Selecting or dispatching an action does not mean the owner's high-level objective is completed.";
        return ss.str();
    }

    bool ValidateAndNormalizeStep(Json const& stepJson, NativeBotSnapshot const& snap, NativePlannedStep& outStep)
    {
        if (!stepJson.is_object())
            return false;
        if (!(stepJson.count("action") > 0) || !stepJson["action"].is_string())
            return false;

        std::string const action = Lower(Trim(stepJson["action"].get<std::string>()));
        if (action.empty() || IsForbiddenAutonomousAction(action) || AzerothFriendPlayerbotActions::IsDeniedAction(action))
            return false;

        AzerothFriendActionRegistry::QueuedActionSpec const* spec = AzerothFriendActionRegistry::FindQueued(action);
        if (!spec || spec->mode == AzerothFriendActionRegistry::AFQueuedMode::None || !spec->allowAutonomous)
            return false;

        Json const params = (stepJson.count("params") > 0) && stepJson["params"].is_object()
            ? stepJson["params"] : Json::object();

        if (action == "wait")
        {
            if (params.size() != 1 || !(params.count("seconds") > 0) || !params["seconds"].is_number_integer())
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
            for (auto it = params.begin(); it != params.end(); ++it)
            {
                std::string const& k = it.key();
                if (k != "x" && k != "y" && k != "z" && k != "range" && k != "map" && k != "map_id")
                    return false;
            }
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

            if (HasRecentMoveHopWithoutIntent(snap))
                return false;

            outStep.actionType = "move_to";
            outStep.paramsJson = cleanParams.dump();
            return true;
        }

        if (action == "move_hop")
        {
            if (params.size() != 2 ||
                !(params.count("nav_epoch") > 0) || !params["nav_epoch"].is_number_unsigned() ||
                !(params.count("candidate_id") > 0) || !params["candidate_id"].is_string())
                return false;

            uint32 const navEpoch = params["nav_epoch"].get<uint32>();
            std::string const candidateId = Trim(params["candidate_id"].get<std::string>());
            if (navEpoch == 0 || !AzerothFriendNavHops::IsValidCandidateId(candidateId))
                return false;

            if (!snap.navJson.empty() && snap.navJson != "{}")
            {
                Json const navObj = Json::parse(snap.navJson, nullptr, false);
                if (navObj.is_object() && navObj.count("nav_epoch") > 0 && navObj["nav_epoch"].is_number_unsigned())
                {
                    if (navObj["nav_epoch"].get<uint32>() != navEpoch)
                        return false;
                    bool matched = false;
                    if (navObj.count("candidates") > 0 && navObj["candidates"].is_array())
                    {
                        for (Json const& c : navObj["candidates"])
                        {
                            if (c.is_object() && c.value("candidate_id", "") == candidateId &&
                                c.value("can_move", false) && !c.value("temporarily_blocked", false))
                            {
                                matched = true;
                                break;
                            }
                        }
                    }
                    if (!matched)
                        return false;
                }
            }

            if (HasRecentMoveHopWithoutIntent(snap))
                return false;

            outStep.actionType = "move_hop";
            outStep.paramsJson = Json({{"nav_epoch", navEpoch}, {"candidate_id", candidateId}}).dump();
            return true;
        }

        if (action == "formation")
        {
            if (params.size() != 1 || !(params.count("formation") > 0) || !params["formation"].is_string())
                return false;
            std::string const form = Lower(Trim(params["formation"].get<std::string>()));
            static std::unordered_set<std::string> const kAllowedFormations = {
                "near", "queue", "chaos", "circle", "line", "shield", "arrow", "melee", "far", "default", "reset"
            };
            if (!kAllowedFormations.count(form))
                return false;
            outStep.actionType = "formation";
            outStep.paramsJson = Json({{"formation", form}}).dump();
            return true;
        }

        if (action == "stance")
        {
            if (params.size() != 1 || !(params.count("stance") > 0) || !params["stance"].is_string())
                return false;
            std::string const stance = Lower(Trim(params["stance"].get<std::string>()));
            static std::unordered_set<std::string> const kAllowedStances = {
                "near", "tank", "turnback", "behind"
            };
            if (!kAllowedStances.count(stance))
                return false;
            outStep.actionType = "stance";
            outStep.paramsJson = Json({{"stance", stance}}).dump();
            return true;
        }

        bool const ownerIdleLock = (Lower(Trim(snap.actionMode)) == "idle") &&
            !snap.inCombat && !snap.masterInCombat && !snap.masterHasHostileTarget;
        if (ownerIdleLock && (action == "attack" || action == "attack_my_target" || action == "goto_hunt"))
            return false;

        if (action == "goto_hunt")
        {
            if (!params.empty())
                return false;
            if (HasViableHostileTarget(snap) && snap.masterDist <= 25.0f)
                return false;
            outStep.actionType = "goto_hunt";
            outStep.paramsJson = "{}";
            return true;
        }

        if (action == "attack_my_target" && !snap.masterHasHostileTarget)
            return false;

        if (action == "attack")
        {
            for (auto it = params.begin(); it != params.end(); ++it)
            {
                if (it.key() != "guid" && it.key() != "master_target")
                    return false;
            }
            Json cleanParams = Json::object();
            bool hasGuid = false;
            bool hasMasterTarget = false;
            if (params.count("guid") > 0)
            {
                if (!params["guid"].is_number_unsigned())
                    return false;
                uint64 const guid64 = params["guid"].get<uint64>();
                if (guid64 > std::numeric_limits<uint32>::max())
                    return false;
                uint32 const guid = static_cast<uint32>(guid64);
                hasGuid = guid != 0;
                if (hasGuid)
                    cleanParams["guid"] = guid;
            }
            if (params.count("master_target") > 0)
            {
                if (!params["master_target"].is_boolean())
                    return false;
                bool const mt = params["master_target"].get<bool>();
                cleanParams["master_target"] = mt;
                hasMasterTarget = mt;
            }
            if (!hasGuid && !hasMasterTarget)
                return false;
            if (hasGuid)
            {
                uint32 const guid = cleanParams["guid"].get<uint32>();
                auto const knownHostile = std::find_if(
                    snap.hostileNpcs.begin(), snap.hostileNpcs.end(),
                    [guid](NativeHostileNpc const& npc) { return npc.guid == guid; });
                if (knownHostile == snap.hostileNpcs.end())
                    return false;
                cleanParams["creature_entry"] = knownHostile->guidEntry;
            }
            else if (hasMasterTarget && !snap.masterHasHostileTarget)
            {
                return false;
            }
            outStep.actionType = "attack";
            outStep.paramsJson = cleanParams.dump();
            return true;
        }

        if (action == "interrupt")
        {
            if (params.size() > 1)
                return false;
            Json cleanParams = Json::object();
            if (params.count("guid") > 0)
            {
                if (!params["guid"].is_number_unsigned())
                    return false;
                uint32 const guid = params["guid"].get<uint32>();
                if (guid == 0)
                    return false;
                cleanParams["guid"] = guid;
            }
            outStep.actionType = "interrupt";
            outStep.paramsJson = cleanParams.dump();
            return true;
        }

        if (action == "emote")
        {
            if (params.size() != 1 || !(params.count("emote") > 0) || !params["emote"].is_string())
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
            if (params.size() != 1 || !(params.count("guid") > 0) || !params["guid"].is_number_unsigned())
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
            if (params.size() != 1 || !(params.count("service") > 0) || !params["service"].is_string())
                return false;
            std::string const svc = Lower(Trim(params["service"].get<std::string>()));
            if (!HasSafeStringParam(svc, 32))
                return false;
            outStep.actionType = "goto_service";
            outStep.paramsJson = Json({{"service", svc}}).dump();
            return true;
        }

        if (action == "goto_npc" || action == "goto_player")
        {
            if (params.size() != 1 || !(params.count("name") > 0) || !params["name"].is_string())
                return false;
            std::string const name = Trim(params["name"].get<std::string>());
            if (!HasSafeStringParam(name, 64))
                return false;
            outStep.actionType = action;
            outStep.paramsJson = Json({{"name", name}}).dump();
            return true;
        }

        if (action == "goto_zone")
        {
            if (params.size() != 1 || !(params.count("zone") > 0) || !params["zone"].is_string())
                return false;
            std::string const zone = Trim(params["zone"].get<std::string>());
            if (!HasSafeStringParam(zone, 64))
                return false;
            outStep.actionType = "goto_zone";
            outStep.paramsJson = Json({{"zone", zone}}).dump();
            return true;
        }

        if (action == "quest_do")
        {
            if (params.size() != 1 || !(params.count("quest_id") > 0) || !params["quest_id"].is_number_unsigned())
                return false;
            uint32 const qid = params["quest_id"].get<uint32>();
            if (qid == 0)
                return false;

            if (snap.activeQuestsJson.empty() || snap.activeQuestsJson == "[]")
                return false;
            Json const questsArr = Json::parse(snap.activeQuestsJson, nullptr, false);
            if (!questsArr.is_array() || questsArr.empty())
                return false;

            bool matchedQuest = false;
            for (Json const& q : questsArr)
            {
                if (!q.is_object())
                    continue;
                uint32 const entryId = q.count("id") > 0 && q["id"].is_number_unsigned()
                    ? q["id"].get<uint32>()
                    : (q.count("quest_id") > 0 && q["quest_id"].is_number_unsigned() ? q["quest_id"].get<uint32>() : 0u);
                if (entryId == qid)
                {
                    if (q.value("complete", false) && q.value("needs_reward_choice", false))
                        return false;
                    matchedQuest = true;
                    break;
                }
            }
            if (!matchedQuest)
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
    constexpr size_t workerCount = 2;
    try
    {
        for (size_t i = 0; i < workerCount; ++i)
            _workers.emplace_back(&NativeProviderService::WorkerLoop, this);
    }
    catch (std::system_error const&)
    {
        if (_workers.empty())
        {
            _running.store(false);
            AF_LOG_ERROR("[AzerothFriend] Could not start native planner worker.");
            return;
        }
        AF_LOG_WARN("[AzerothFriend] Native planner is running with one worker.");
    }
    AF_LOG_INFO("[AzerothFriend] Native provider worker started.");
}

void NativeProviderService::Stop()
{
    if (!_running.load() && _workers.empty())
        return;

    _stopping.store(true);
    ++_generation;
    CancelAllHttp();
    _cv.notify_all();
    for (auto& worker : _workers)
        worker.join();
    _workers.clear();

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

        std::string stage = "dispatched";
        bool verifiedStep = false;
        if (ev.kind == "plan_step_completed")
        {
            if (ev.outcomeCode == "handed_off")
            {
                stage = "handed_off";
            }
            else if (ev.outcomeCode == "ok")
            {
                stage = "step_completed";
                verifiedStep = true;
            }
        }
        else if (ev.kind == "plan_step_failed")
        {
            stage = "step_failed";
            verifiedStep = true;
        }
        else if (ev.kind == "plan_interrupted")
        {
            stage = "step_interrupted";
        }

        NativeStepCorrelation corr;
        corr.seq = ev.seq;
        corr.actionId = ev.actionId;
        corr.planId = ev.planId;
        corr.stepIndex = ev.stepIndex;
        corr.totalSteps = ev.totalSteps;
        corr.actionType = ev.actionType;
        corr.stage = stage;
        corr.outcomeCode = ev.outcomeCode;
        corr.detail = ev.detail.substr(0, 80);
        corr.verifiedStepOutcome = verifiedStep;
        corr.objectiveCompleted = false;

        bool updatedExisting = false;
        for (auto& existing : state.correlatedOutcomes)
        {
            bool const sameActionId = (ev.actionId != 0 && existing.actionId == ev.actionId);
            bool const samePlanStep = (!ev.planId.empty() && existing.planId == ev.planId && existing.stepIndex == ev.stepIndex);
            if (sameActionId || samePlanStep)
            {
                existing = corr;
                updatedExisting = true;
                break;
            }
        }
        if (!updatedExisting)
        {
            state.correlatedOutcomes.push_back(std::move(corr));
            if (state.correlatedOutcomes.size() > 6)
                state.correlatedOutcomes.erase(state.correlatedOutcomes.begin());
        }

        std::string summary = fmt::format(
            "#{} [{}:{}/{}] {} stage={} code={} obj_done=false",
            ev.seq, ev.planId.empty() ? "-" : ev.planId,
            static_cast<uint32>(ev.stepIndex) + 1, static_cast<uint32>(ev.totalSteps),
            ev.actionType, stage, ev.outcomeCode);
        if (!ev.detail.empty())
            summary += " (" + ev.detail.substr(0, 80) + ")";
        state.recentOutcomes.push_back(std::move(summary));
        if (state.recentOutcomes.size() > 5)
            state.recentOutcomes.erase(state.recentOutcomes.begin());

        if (state.activePlanId.empty() || ev.planId != state.activePlanId)
            continue;

        if (ev.kind == "plan_step_started")
        {
            state.planInProgress = true;
        }
        else if (ev.kind == "plan_step_completed" && ev.stepIndex + 1 >= ev.totalSteps)
        {
            state.consecutiveFailures = 0;
            state.planInProgress = false;
            state.activePlanId.clear();
        }
        else if (ev.kind == "plan_step_failed" || ev.kind == "plan_interrupted")
        {
            state.planInProgress = false;
            state.activePlanId.clear();
            ++state.consecutiveFailures;
            uint32 const intervalSec = std::max<uint32>(5, sAzerothFriendConfig->nativeModePlanIntervalSeconds);
            uint32 const backoffSec = std::min<uint32>(
                intervalSec, 3u * std::min<uint32>(4, 1u << std::min<uint32>(2, state.consecutiveFailures - 1)));
            state.nextAllowedPlanAt = now + static_cast<time_t>(backoffSec);
        }
    }
}

bool NativeProviderService::HasCommittedPlan(uint32 botGuid, time_t now) const
{
    std::lock_guard<std::mutex> lock(_botStatesMutex);
    auto const it = _botStates.find(botGuid);
    return it != _botStates.end() && it->second.planInProgress && now < it->second.planInProgressUntil;
}

void NativeProviderService::NotifyChatHeard(uint32 botGuid, std::string const& channel, std::string const& speaker,
                                            std::string const& text, bool isCommand)
{
    if (!botGuid || text.empty())
        return;

    {
        std::lock_guard<std::mutex> lock(_botStatesMutex);
        BotNativeState& state = _botStates[botGuid];
        NativeChatMessage entry;
        entry.channel = channel;
        entry.speaker = speaker;
        entry.text = text.substr(0, 240);
        entry.isCommand = isCommand;
        entry.timestamp = time(nullptr);
        state.recentChat.push_back(std::move(entry));
        if (state.recentChat.size() > 8)
            state.recentChat.erase(state.recentChat.begin());
        if (isCommand)
            state.nextAllowedPlanAt = 0;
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
        "WHERE bot_guid = {} AND status IN ('pending', 'in_progress') AND plan_id LIKE 'native-%'",
        escapedReason, botGuid).c_str());

    if (bot && AzerothFriendAiControl::IsLeased(bot))
        AzerothFriendAiControl::Release(bot, reason, false);

    AzerothFriendNavHops::ClearBot(botGuid);
    sAFPostureSelector->ClearPlannerRecommendation(botGuid);
    state.activeInNative = false;
    state.planInProgress = false;
    state.planInProgressUntil = 0;
    state.lastSkipReason.clear();
    state.activePlanId.clear();
}

void NativeProviderService::HandoffAllTrackedBots(std::string const& reason)
{
    std::lock_guard<std::mutex> lock(_botStatesMutex);
    _diagnostics.eligibleBots = 0;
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
    if (!sAzerothFriendConfig->enable)
    {
        if (_running.load())
            Stop();
        return;
    }

    if (!sAzerothFriendConfig->nativeModeEnable)
    {
        if (_running.load())
            Stop();
        EvaluateFallbackPostures(diffMs);
        return;
    }

    if (!_running.load())
        Start();

    EvaluateFallbackPostures(diffMs);
    DrainResponses();
    ScheduleNextPlans(diffMs);
}

void NativeProviderService::EvaluateFallbackPostures(uint32 diffMs)
{
    if (!sAFLiveState)
        return;

    _postureFallbackTimerMs += diffMs;
    if (_postureFallbackTimerMs < 1000)
        return;
    _postureFallbackTimerMs = 0;

    time_t const now = sWorld.GetGameTime();
    bool const nativeOwned = sAzerothFriendConfig->nativeModeEnable && !sAzerothFriendConfig->sqlCompatibilityMode;
    bool const bridgeTick = sAzerothFriendConfig->sqlCompatibilityMode ||
        sAFLiveState->GetStatus().bridgeAuthorized;
    for (BotControlRecord const& rec : sAFLiveState->GetControlledBots())
    {
        if (!rec.enabled || !rec.masterGuid)
            continue;
        if (!nativeOwned && bridgeTick && rec.bridgeEnabled)
            continue;
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.botGuid));
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.masterGuid));
        if (!bot || !bot->IsInWorld() || !owner || !owner->IsInWorld())
            continue;

        sAFPostureSelector->EvaluateAndApplyWorldTick(bot, owner, rec, now);
    }
}

std::string NativeProviderService::DescribeCompanion(Player* bot, Player* owner)
{
    if (!sAzerothFriendConfig->nativeModeEnable)
        return "Native mode is disabled on the server.";
    if (!sAzerothFriendConfig->autonomyEnable)
        return "Autonomy is disabled on the server.";
    if (!AzerothFriendActionDispatcher::IsActionQueueEligible())
        return "The action queue is unavailable.";
    if (!IsRunning())
        return "The native planner is stopped.";

    uint32 const guid = bot->GetObjectGuid().GetCounter();
    BotControlRecord control;
    if (!sAFLiveState || !sAFLiveState->GetBotControl(guid, control) ||
        control.masterGuid != owner->GetObjectGuid().GetCounter())
        return "This companion is not enrolled for this owner.";
    if (!control.enabled || !control.autonomyEnabled)
        return "Autonomy is off for this companion.";
    if (AzerothFriendBotController::IsBotClaimed(bot))
        return "Manual control is active. Release the companion before enabling autonomy.";
    if (!bot->IsAlive())
        return "Waiting for the companion to be alive.";
    if (bot->IsInCombat())
        return "Waiting for combat to end.";
    if (AzerothFriendHunt::HasActiveHunt(guid) || AzerothFriendProfessions::HasActiveFishing(guid) ||
        AzerothFriendProfessions::HasActiveErrand(guid))
        return "Waiting for the current hunt, fishing session, or errand to finish.";

    time_t const now = sWorld.GetGameTime();
    if (HasCommittedPlan(guid, now) || sAFDispatcher->HasActivePlanStep(guid))
        return "An action plan is in progress.";
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_inFlightBots.count(guid))
            return "Waiting for a planner response.";
        if (_requests.size() >= kMaxNativeQueue)
            return "Waiting for room in the planner queue.";
    }

    std::lock_guard<std::mutex> botStatesLock(_botStatesMutex);
    auto const state = _botStates.find(guid);
    if (state != _botStates.end() && state->second.lastControlRevision == control.controlRevision)
    {
        if (!state->second.lastSkipReason.empty())
            return state->second.lastSkipReason;
        if (state->second.nextAllowedPlanAt > now)
            return fmt::format("Next planning attempt in {} seconds.", state->second.nextAllowedPlanAt - now);
    }
    return "Eligible for the next planning attempt.";
}

void NativeProviderService::ScheduleNextPlans(uint32 diffMs)
{
    if (!sAzerothFriendConfig->autonomyEnable || !AzerothFriendActionDispatcher::IsActionQueueEligible())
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
    {
        HandoffAllTrackedBots("Native LLM endpoint or model missing");
        return;
    }

    time_t const now = sWorld.GetGameTime();
    uint64 const gen = _generation.load();
    std::vector<BotControlRecord> const controlled = sAFLiveState->GetControlledBots();
    std::unordered_set<uint32> eligibleGuids;
    std::unordered_set<uint32> enrolledGuids;

    std::lock_guard<std::mutex> botStatesLock(_botStatesMutex);
    for (BotControlRecord const& rec : controlled)
    {
        if (!rec.enabled || !rec.autonomyEnabled || !rec.masterGuid)
            continue;
        enrolledGuids.insert(rec.botGuid);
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

        // A claim poll can be in flight even when the database queue is empty.
        // An empty database poll can overlap every scheduler tick.
        if (sAFDispatcher->HasActivePlanStep(rec.botGuid) ||
            AzerothFriendProfessions::HasActiveFishing(rec.botGuid) ||
            AzerothFriendProfessions::HasActiveErrand(rec.botGuid) ||
            AzerothFriendHunt::HasActiveHunt(rec.botGuid))
            continue;

        if (now < state.nextAllowedPlanAt)
            continue;
        if (bot->IsInCombat())
            continue;

        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_inFlightBots.find(rec.botGuid) != _inFlightBots.end() || _requests.size() >= kMaxNativeQueue)
                continue;

            AzerothFriendNavHops::RefreshForBot(bot, owner, rec.controlRevision);
            uint32 const instanceId = bot->GetMap() ? bot->GetMap()->GetInstanceId() : 0;

            NativeBotSnapshot snap;
            snap.botGuid = rec.botGuid;
            snap.botName = rec.botName;
            snap.masterGuid = rec.masterGuid;
            snap.controlRevision = rec.controlRevision;
            snap.mapId = bot->GetMapId();
            snap.instanceId = instanceId;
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
            Unit* const masterSelected = owner->GetSelectedUnit();
            if (IsValidHostileUnit(bot, masterSelected))
            {
                snap.masterHasHostileTarget = true;
                if (masterSelected->GetObjectGuid().GetHigh() == HIGHGUID_UNIT)
                    snap.masterTargetGuid = masterSelected->GetObjectGuid().GetCounter();
            }
            snap.actionMode = rec.actionMode.empty() ? "travel" : rec.actionMode;
            PostureDecision const postureState = sAFPostureSelector->GetCurrentDisplayState(rec.botGuid, snap.actionMode);
            snap.effectiveMode = postureState.effectiveMode;
            snap.modeReason = postureState.modeReason;
            snap.personality = rec.personality;
            snap.memorySummary = sAFLiveState->GetMemorySummary(rec.botGuid);
            snap.recentOutcomes = state.recentOutcomes;
            snap.correlatedOutcomes = state.correlatedOutcomes;
            snap.recentChat = state.recentChat;
            snap.hostileNpcs = CollectBoundedHostileNpcs(bot, owner);
            {
                std::list<Creature*> nearby;
                MaNGOS::AnyUnitInObjectRangeCheck check(bot, 60.0f);
                MaNGOS::CreatureListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
                Cell::VisitGridObjects(bot, searcher, 60.0f);
                for (Creature* c : nearby)
                {
                    if (!c || !c->IsAlive() || bot->IsHostileTo(c))
                        continue;
                    std::string role;
                    if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_VENDOR)) role = "vendor";
                    else if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_REPAIR)) role = "repair";
                    else if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_QUESTGIVER)) role = "questgiver";
                    else if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_TRAINER)) role = "trainer";
                    else if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_INNKEEPER)) role = "innkeeper";
                    else if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_FLIGHTMASTER)) role = "flightmaster";
                    else if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_AUCTIONEER)) role = "auctioneer";
                    if (role.empty())
                        continue;
                    snap.nearbyFriendlyNpcs.push_back({
                        c->GetObjectGuid().GetCounter(),
                        c->GetName(),
                        std::move(role),
                        bot->GetDistance(c)
                    });
                    if (snap.nearbyFriendlyNpcs.size() >= 8)
                        break;
                }
            }
            snap.navJson = AzerothFriendNavHops::BuildPlannerNavJson(
                rec.botGuid, rec.controlRevision, bot->GetMapId(), instanceId);
            snap.activeQuestsJson = AzerothFriendBotController::BuildBoundedActiveQuestsJson(bot, 6);

            {
                uint32 freeSlots = 0;
                uint32 grayItems = 0;
                auto countItem = [&](Item* item)
                {
                    if (!item)
                    {
                        ++freeSlots;
                        return;
                    }
                    ItemPrototype const* proto = item->GetProto();
                    if (proto && proto->Quality == ITEM_QUALITY_POOR && proto->SellPrice > 0)
                        ++grayItems;
                };
                for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
                    countItem(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i));
                for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
                {
                    Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
                    if (Bag* bag = bagItem ? bagItem->ToBag() : nullptr)
                    {
                        for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                            countItem(bag->GetItemByPos(static_cast<uint8>(s)));
                    }
                }
                uint8 lowestDur = 100;
                for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
                {
                    Item* eq = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
                    if (!eq)
                        continue;
                    uint32 const maxDur = eq->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
                    if (maxDur == 0)
                        continue;
                    uint32 const curDur = eq->GetUInt32Value(ITEM_FIELD_DURABILITY);
                    uint8 const pct = static_cast<uint8>((curDur * 100ULL) / maxDur);
                    lowestDur = std::min(lowestDur, pct);
                }
                snap.freeBagSlots = static_cast<uint16>(std::min<uint32>(freeSlots, 0xFFFFu));
                snap.grayItemCount = static_cast<uint16>(std::min<uint32>(grayItems, 0xFFFFu));
                snap.lowestDurabilityPct = lowestDur;
            }

            _inFlightBots[rec.botGuid] = gen;
            _requests.push_back(NativePlanRequest{cfg, std::move(snap)});
            ++_diagnostics.requestsScheduled;
        }
        _cv.notify_one();
    }

    _diagnostics.eligibleBots = static_cast<uint32>(eligibleGuids.size());
    for (auto it = _botStates.begin(); it != _botStates.end();)
    {
        if (enrolledGuids.find(it->first) == enrolledGuids.end())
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

    std::lock_guard<std::mutex> botStatesLock(_botStatesMutex);
    for (NativePlanResponse const& resp : ready)
    {
        if (resp.generation != currentGen)
            continue;

        auto const tracked = _botStates.find(resp.botGuid);
        if (tracked == _botStates.end() || tracked->second.lastControlRevision != resp.controlRevision)
            continue;
        BotNativeState& state = tracked->second;
        if (!sAzerothFriendConfig->enable || !sAzerothFriendConfig->nativeModeEnable ||
            !sAzerothFriendConfig->autonomyEnable || !AzerothFriendActionDispatcher::IsActionQueueEligible())
            continue;
        if (!sAFLiveState)
            continue;

        BotControlRecord liveControl;
        if (!sAFLiveState->GetBotControl(resp.botGuid, liveControl) ||
            !liveControl.enabled || !liveControl.autonomyEnabled ||
            liveControl.masterGuid == 0 || liveControl.masterGuid != resp.masterGuid ||
            liveControl.controlRevision != resp.controlRevision)
            continue;

        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, resp.botGuid));
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, liveControl.masterGuid));
        std::string denyReason;
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !owner || !owner->IsInWorld())
            continue;
        if (!bot->GetMap() || bot->GetMapId() != resp.mapId || bot->GetMap()->GetInstanceId() != resp.instanceId ||
            AzerothFriendBotController::IsBotClaimed(bot))
            continue;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason))
            continue;

        auto publishThought = [&](bool accepted, std::string const& planId = {})
        {
            if (!accepted && resp.tokenUsage.empty())
                return;
            std::string cleanThought = resp.thought.substr(0, 220);
            std::replace(cleanThought.begin(), cleanThought.end(), '|', ' ');
            std::replace(cleanThought.begin(), cleanThought.end(), '\n', ' ');
            std::replace(cleanThought.begin(), cleanThought.end(), '\r', ' ');
            std::string mindsetUpper = resp.posture.empty()
                ? (bot->IsInCombat() ? "COMBAT" : "FOLLOWING")
                : resp.posture;
            for (char& ch : mindsetUpper)
                ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            std::ostringstream thoughtPayload;
            thoughtPayload << "Bot: " << bot->GetName()
                           << "|Mindset: " << mindsetUpper
                           << "|Model: " << sAzerothFriendConfig->nativeModeModel
                           << "|Source: LLM";
            if (accepted || !cleanThought.empty())
                thoughtPayload << "|Thought: " << (cleanThought.empty() ? "Evaluating next step." : cleanThought);
            thoughtPayload << "|Tokens: " << (resp.tokenUsage.empty() ? "Unavailable" : resp.tokenUsage);
            if (!planId.empty())
            {
                thoughtPayload << "|Plan_Id: " << planId
                               << "|Control_Revision: " << liveControl.controlRevision
                               << "|Steps: " << resp.steps.size()
                               << "|Actions: ";
                char const* separator = "";
                for (auto const& step : resp.steps)
                {
                    thoughtPayload << separator << step.actionType;
                    separator = ", ";
                }
            }
            if (accepted && !cleanThought.empty())
                sAFLiveState->AppendMemoryEntry(resp.botGuid, "thought", bot->GetName(), cleanThought);
            AzerothFriendShared::SendTelemetry(bot, "FRIEND_THOUGHT", thoughtPayload.str(), owner);
        };
        auto reportSkipped = [&](char const* reason)
        {
            state.lastSkipReason = reason;
            publishThought(false);
            AzerothFriendShared::SendTelemetry(bot, "FRIEND_ERROR",
                fmt::format("Bot: {}|Error: {}", bot->GetName(), reason), owner);
        };

        if (!resp.ok || (resp.steps.empty() && resp.posture.empty()))
        {
            ++_diagnostics.failedResponses;
            ++state.consecutiveFailures;
            uint32 const mult = std::min<uint32>(4, 1u << std::min<uint32>(2, state.consecutiveFailures));
            state.nextAllowedPlanAt = now + static_cast<time_t>(std::min<uint32>(120, intervalSec * mult));
            if (!resp.error.empty() && sAzerothFriendConfig->debug)
                AF_LOG_DEBUG("[AzerothFriend] Native plan error for bot {}: {}", resp.botGuid, resp.error);
            std::string summary = "Native planner did not return a usable plan.";
            if (resp.error.rfind("Provider returned HTTP ", 0) == 0)
                summary = resp.error.substr(0, 26);
            else if (resp.error.rfind("HTTP transport error:", 0) == 0)
                summary = "Native planner could not reach the provider.";
            else if (resp.error == "Provider request exceeded deadline.")
                summary = resp.error;
            else if (resp.error.rfind("Native provider API key is missing", 0) == 0)
                summary = "Native planner API key is missing.";
            else if (resp.error.rfind("Plan step ", 0) == 0)
                summary = resp.error;
            AzerothFriendShared::RecordDiagnostic("error", "native_plan", resp.botGuid,
                                                  resp.error.empty() ? summary : resp.error);
            reportSkipped(summary.c_str());
            continue;
        }
        if (bot->IsInCombat() || state.planInProgress || sAFDispatcher->HasActivePlanStep(resp.botGuid) ||
            AzerothFriendProfessions::HasActiveFishing(resp.botGuid) ||
            AzerothFriendProfessions::HasActiveErrand(resp.botGuid) ||
            AzerothFriendHunt::HasActiveHunt(resp.botGuid))
        {
            state.nextAllowedPlanAt = now + static_cast<time_t>(std::min<uint32>(3, intervalSec));
            reportSkipped("Native plan skipped because the bot became busy.");
            continue;
        }
        bool allStepsValid = resp.steps.size() <= std::min(sAzerothFriendConfig->nativeModeMaxPlanSteps,
                                                           sAzerothFriendConfig->multiActionPlanMaxSteps);
        char const* rejectReason = "Native plan rejected by the action allowlist.";
        PostureDecision const currentPosture = sAFPostureSelector->GetCurrentDisplayState(resp.botGuid, liveControl.actionMode);
        bool const autoCatchingUp = PostureSelector::IsAutomaticMode(liveControl.actionMode) &&
            currentPosture.modeReason == "owner_distant_travel";
        bool const autoRecovering = PostureSelector::IsAutomaticMode(liveControl.actionMode) &&
            (currentPosture.modeReason == "low_resources_recover" || currentPosture.modeReason == "recovery_hysteresis");
        bool const ownerIdleLocked = (Lower(Trim(liveControl.actionMode)) == "idle") &&
            !bot->IsInCombat() && !owner->IsInCombat() && !IsValidHostileUnit(bot, owner->GetSelectedUnit());
        for (NativePlannedStep const& step : resp.steps)
        {
            if (!allStepsValid)
                break;
            if (autoCatchingUp && (step.actionType == "attack" || step.actionType == "attack_my_target" ||
                                   step.actionType == "quest_do" || step.actionType == "goto_hunt"))
            {
                allStepsValid = false;
                rejectReason = "Native plan skipped while catching up to owner in automatic mode.";
                break;
            }
            if (autoRecovering && (step.actionType == "attack" || step.actionType == "attack_my_target" ||
                                   step.actionType == "goto_hunt"))
            {
                allStepsValid = false;
                rejectReason = "Native plan attack skipped while recovering resources in automatic mode.";
                break;
            }
            if (ownerIdleLocked && (step.actionType == "attack" || step.actionType == "attack_my_target" ||
                                    step.actionType == "goto_hunt"))
            {
                allStepsValid = false;
                rejectReason = "Native plan skipped to preserve owner-selected idle mode.";
                break;
            }
            if (IsForbiddenAutonomousAction(step.actionType) ||
                !AzerothFriendActionRegistry::IsQueuedSupported(step.actionType, "autonomous") ||
                AzerothFriendPlayerbotActions::IsDeniedAction(step.actionType))
            {
                allStepsValid = false;
                break;
            }
            if (step.actionType == "attack_my_target" && !IsValidHostileUnit(bot, owner->GetSelectedUnit()))
            {
                allStepsValid = false;
                rejectReason = "Native plan owner-selected attack target is not valid.";
                break;
            }
            if (step.actionType == "attack")
            {
                Json const attackParams = Json::parse(step.paramsJson, nullptr, false);
                if (!attackParams.is_object())
                {
                    allStepsValid = false;
                    rejectReason = "Native plan attack parameters were invalid.";
                    break;
                }
                uint32 targetGuid = 0;
                if (attackParams.count("guid") > 0)
                {
                    if (!attackParams["guid"].is_number_unsigned())
                    {
                        allStepsValid = false;
                        rejectReason = "Native plan attack guid parameter was invalid.";
                        break;
                    }
                    uint64 const guid64 = attackParams["guid"].get<uint64>();
                    if (guid64 == 0 || guid64 > std::numeric_limits<uint32>::max())
                    {
                        allStepsValid = false;
                        rejectReason = "Native plan attack guid parameter was out of bounds.";
                        break;
                    }
                    targetGuid = static_cast<uint32>(guid64);
                }
                bool const masterTarget = attackParams.count("master_target") > 0 &&
                    attackParams["master_target"].is_boolean() &&
                    attackParams["master_target"].get<bool>();
                if (targetGuid != 0)
                {
                    uint32 const creatureEntry = attackParams.value("creature_entry", 0u);
                    Creature* target = creatureEntry != 0
                        ? bot->GetMap()->GetCreature(ObjectGuid(HIGHGUID_UNIT, creatureEntry, targetGuid))
                        : AzerothFriendShared::FindCreatureByCounter(bot, targetGuid);
                    if (!IsValidHostileUnit(bot, target))
                    {
                        allStepsValid = false;
                        rejectReason = "Native plan attack target NPC GUID is no longer valid.";
                        break;
                    }
                }
                else if (masterTarget)
                {
                    if (!IsValidHostileUnit(bot, owner->GetSelectedUnit()))
                    {
                        allStepsValid = false;
                        rejectReason = "Native plan owner-selected attack target is not valid.";
                        break;
                    }
                }
                else
                {
                    allStepsValid = false;
                    rejectReason = "Native plan attack step missing valid target.";
                    break;
                }
            }
        }
        if (!allStepsValid)
        {
            ++_diagnostics.failedResponses;
            ++state.consecutiveFailures;
            state.nextAllowedPlanAt = now + static_cast<time_t>(intervalSec);
            AzerothFriendShared::RecordDiagnostic("warn", "native_plan", resp.botGuid, rejectReason);
            reportSkipped(rejectReason);
            continue;
        }

        bool const acceptedPosture = !resp.posture.empty() &&
            PostureSelector::IsValidConcretePosture(resp.posture) &&
            PostureSelector::IsAutomaticMode(liveControl.actionMode);
        if (resp.steps.empty() && !acceptedPosture)
        {
            ++_diagnostics.failedResponses;
            ++state.consecutiveFailures;
            uint32 const mult = std::min<uint32>(4, 1u << std::min<uint32>(2, state.consecutiveFailures));
            state.nextAllowedPlanAt = now + static_cast<time_t>(std::min<uint32>(120, intervalSec * mult));
            AzerothFriendShared::RecordDiagnostic("warn", "native_plan", resp.botGuid,
                                                  "Native plan contained no steps for the selected mode.");
            reportSkipped("Native plan contained no steps for the selected mode.");
            continue;
        }

        ++_diagnostics.validResponses;
        state.lastSkipReason.clear();
        state.consecutiveFailures = 0;
        state.nextAllowedPlanAt = now + static_cast<time_t>(intervalSec);

        if (acceptedPosture)
        {
            sAFPostureSelector->SubmitPlannerRecommendation(resp.botGuid, liveControl.controlRevision, resp.posture, now);
            sAFPostureSelector->EvaluateAndApplyWorldTick(bot, owner, liveControl, now);
        }

        if (!resp.thought.empty())
        {
            std::string thoughtCopy = resp.thought;
            uint32_t const emoteId = ExtractEmoteTag(thoughtCopy);
            if (emoteId != 0)
                ScheduleBotExpression(bot, owner->GetObjectGuid(), emoteId, 400);
        }

        if (resp.steps.empty())
        {
            publishThought(true);
            continue;
        }

        std::string const planId = MakePlanId(resp.botGuid);
        uint8 const totalSteps = static_cast<uint8>(resp.steps.size());
        uint64 planBudget = 15;
        for (auto const& step : resp.steps)
        {
            if (step.actionType == "wait")
            {
                Json const waitParams = Json::parse(step.paramsJson, nullptr, false);
                uint32 const waitSec = waitParams.is_object() ? waitParams.value("seconds", 0u) : 0u;
                planBudget += waitSec + 1;
            }
            else
            {
                planBudget += sAzerothFriendConfig->actionStepTimeoutSeconds;
            }
        }
        planBudget = std::max<uint64>(60, planBudget);
        std::string escapedThought = resp.thought.substr(0, 250);
        CharacterDatabase.escape_string(escapedThought);

        std::string sql =
            "INSERT INTO azeroth_friend_actions "
            "(bot_guid, plan_id, step_index, total_steps, action_type, params_json, thought, "
            "control_revision, authority, origin_source_guid, expires_at, status) VALUES ";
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

            if (idx)
                sql += ',';
            sql += fmt::format(
                "({}, '{}', {}, {}, '{}', '{}', '{}', {}, 'autonomous', {}, DATE_ADD(NOW(), INTERVAL {} SECOND), 'pending')",
                resp.botGuid, planId, static_cast<uint32>(idx), static_cast<uint32>(totalSteps),
                escapedAction, escapedParams, escapedThought,
                liveControl.controlRevision, liveControl.masterGuid, planBudget);
        }
        if (!CharacterDatabase.Execute(sql.c_str()))
        {
            AzerothFriendShared::RecordDiagnostic("error", "native_plan", resp.botGuid,
                                                  "Native plan could not be queued.");
            reportSkipped("Native plan could not be queued.");
            continue;
        }

        publishThought(true, planId);
        state.planInProgress = true;
        state.planInProgressUntil = now + static_cast<time_t>(planBudget);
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
        resp.masterGuid = req.snapshot.masterGuid;
        resp.instanceId = req.snapshot.instanceId;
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

    bool const trustedHttpHost = !parsed.isHttps &&
        ((cfg.allowInsecureLocalHttp && IsLoopbackHost(parsed.host)) ||
         IsAllowedHttpHost(parsed.host, cfg.allowedHttpHosts));

    std::string const apiKey = ResolveApiKey(cfg);
    if (apiKey.empty() && !trustedHttpHost)
    {
        resp.error = "Native provider API key is missing (configure AzerothFriend.LLM.ApiKey, AiPlayerbot.LLMApiKey, or env:OPENAI_API_KEY).";
        return resp;
    }

    std::string const model = Trim(cfg.model);
    if (model.empty())
    {
        resp.error = "Native provider model is missing (configure AzerothFriend.LLM.Model or AzerothVoices.Model).";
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
        {"master_has_hostile_target", snap.masterHasHostileTarget},
        {"action_mode", snap.actionMode},
        {"effective_mode", snap.effectiveMode},
        {"mode_reason", snap.modeReason},
        {"memory_summary", snap.memorySummary},
        {"free_bag_slots", snap.freeBagSlots},
        {"gray_item_count", snap.grayItemCount},
        {"lowest_durability_pct", snap.lowestDurabilityPct},
        {"recent_outcomes", snap.recentOutcomes}
    };
    if (snap.masterTargetGuid != 0)
        userState["master_target_guid"] = snap.masterTargetGuid;
    if (!snap.recentChat.empty())
    {
        Json chatArr = Json::array();
        int sentimentScore = 0;
        std::unordered_map<std::string, int> topicWeights;
        for (NativeChatMessage const& c : snap.recentChat)
        {
            chatArr.push_back({
                {"channel", c.channel},
                {"speaker", c.speaker},
                {"text", c.text},
                {"is_command", c.isCommand}
            });
            std::string const lower = Lower(c.text);
            if (lower.find("good") != std::string::npos || lower.find("great") != std::string::npos ||
                lower.find("thanks") != std::string::npos || lower.find("nice") != std::string::npos ||
                lower.find("gz") != std::string::npos || lower.find("grats") != std::string::npos)
                ++sentimentScore;
            if (lower.find("bad") != std::string::npos || lower.find("wipe") != std::string::npos ||
                lower.find("dead") != std::string::npos || lower.find("help") != std::string::npos ||
                lower.find("oom") != std::string::npos || lower.find("sorry") != std::string::npos)
                --sentimentScore;

            if (lower.find("kill") != std::string::npos || lower.find("attack") != std::string::npos ||
                lower.find("pull") != std::string::npos || lower.find("boss") != std::string::npos)
                topicWeights["combat"] += 2;
            if (lower.find("loot") != std::string::npos || lower.find("drop") != std::string::npos ||
                lower.find("gear") != std::string::npos || lower.find("gold") != std::string::npos)
                topicWeights["loot"] += 2;
            if (lower.find("quest") != std::string::npos || lower.find("turn in") != std::string::npos)
                topicWeights["quest"] += 2;
            if (lower.find("follow") != std::string::npos || lower.find("move") != std::string::npos ||
                lower.find("go") != std::string::npos || lower.find("travel") != std::string::npos)
                topicWeights["travel"] += 1;
        }
        userState["recent_chat"] = std::move(chatArr);
        userState["sentiment"] = {
            {"label", sentimentScore > 0 ? "positive" : (sentimentScore < 0 ? "negative" : "neutral")},
            {"score", sentimentScore}
        };
        if (!topicWeights.empty())
            userState["topics"] = topicWeights;
    }
    if (!snap.nearbyFriendlyNpcs.empty())
    {
        Json friendlyArr = Json::array();
        for (NativeFriendlyNpc const& npc : snap.nearbyFriendlyNpcs)
        {
            friendlyArr.push_back({
                {"guid", npc.guid},
                {"name", npc.name},
                {"role", npc.role},
                {"dist", npc.dist}
            });
        }
        userState["nearby_friendly_npcs"] = std::move(friendlyArr);
    }
    if (!snap.correlatedOutcomes.empty())
    {
        Json corrArr = Json::array();
        for (NativeStepCorrelation const& c : snap.correlatedOutcomes)
        {
            corrArr.push_back({
                {"seq", c.seq},
                {"action_id", c.actionId},
                {"plan_id", c.planId},
                {"step_index", c.stepIndex},
                {"total_steps", c.totalSteps},
                {"action", c.actionType},
                {"stage", c.stage},
                {"outcome_code", c.outcomeCode},
                {"verified_step_outcome", c.verifiedStepOutcome},
                {"objective_completed", c.objectiveCompleted},
                {"detail", c.detail}
            });
        }
        userState["correlated_outcomes"] = std::move(corrArr);
    }
    if (!snap.personality.empty())
        userState["personality"] = snap.personality;
    if (!snap.hostileNpcs.empty())
    {
        Json hostileArr = Json::array();
        for (NativeHostileNpc const& npc : snap.hostileNpcs)
        {
            hostileArr.push_back({
                {"guid", npc.guid},
                {"name", npc.name},
                {"level", npc.level},
                {"level_diff", npc.levelDiff},
                {"dist", npc.dist},
                {"in_combat", npc.inCombat},
                {"elite", npc.elite},
                {"master_target", npc.isMasterTarget},
                {"viable", npc.viable}
            });
        }
        userState["hostile_npcs"] = std::move(hostileArr);
    }
    if (!snap.navJson.empty() && snap.navJson != "{}")
    {
        Json navObj = Json::parse(snap.navJson, nullptr, false);
        if (navObj.is_object() && navObj.count("nav_epoch") > 0)
            userState["nav"] = std::move(navObj);
    }
    if (!snap.activeQuestsJson.empty() && snap.activeQuestsJson != "[]")
    {
        Json questsArr = Json::parse(snap.activeQuestsJson, nullptr, false);
        if (questsArr.is_array() && !questsArr.empty())
            userState["active_quests"] = std::move(questsArr);
    }

    bool const modernModel = UsesModernCompletionLimit(model);
    uint32 const tokenLimit = modernModel ? 1024u : 512u;

    Json payload;
    if (IsResponsesEndpointPath(parsed.path))
    {
        payload = {
            {"model", model},
            {"instructions", systemPrompt},
            {"input", userState.dump()},
            {"max_output_tokens", tokenLimit}
        };
    }
    else
    {
        payload = {
            {"model", model},
            {"response_format", {{"type", "json_object"}}},
            {"messages", Json::array({
                {{"role", "system"}, {"content", systemPrompt}},
                {{"role", "user"}, {"content", userState.dump()}}
            })}
        };
        if (modernModel)
        {
            payload["max_completion_tokens"] = tokenLimit;
        }
        else
        {
            payload["max_tokens"] = tokenLimit;
            payload["temperature"] = 0.2;
        }
    }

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

        httplib::Headers headers = {
            {"Accept", "application/json"},
            {"Content-Type", "application/json"}
        };
        if (!apiKey.empty())
            headers.emplace("Authorization", "Bearer " + apiKey);

        std::string responseBody;
        bool exceededMaxBytes = false;
        bool deadlineExceeded = false;
        auto const deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(std::max<uint32>(1, cfg.requestTimeoutSeconds));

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
        req.progress = [&](uint64_t, uint64_t) -> bool {
            if (std::chrono::steady_clock::now() > deadline)
            {
                deadlineExceeded = true;
                return false;
            }
            return true;
        };

        auto res = client.send(req);
        if (exceededMaxBytes || deadlineExceeded || !res || res->status < 200 || res->status >= 300)
        {
            if (exceededMaxBytes)
                resp.error = "Provider response exceeded MaxResponseBytes.";
            else if (deadlineExceeded)
                resp.error = "Provider request exceeded deadline.";
            else if (!res)
            {
                resp.error = std::string("HTTP transport error: ") + httplib::to_string(res.error());
                if (res.error() == httplib::Error::Connection)
                    resp.error += "; check provider DNS, port and listening address from the mangosd network environment";
            }
            else
            {
                resp.error = "Provider returned HTTP " + std::to_string(res->status);
            }
            resp.error = RedactSecret(resp.error, apiKey);
            return resp;
        }

        Json parsedResp = Json::parse(responseBody, nullptr, false);
        if (parsedResp.is_discarded() || !parsedResp.is_object())
        {
            resp.error = "Malformed provider JSON response.";
            return resp;
        }

        resp.tokenUsage = FormatProviderTokenUsage(parsedResp);
        std::string const content = ExtractProviderContent(parsedResp);
        if (content.empty())
        {
            resp.error = DescribeEmptyContent(parsedResp);
            return resp;
        }

        Json planJson = ParsePlanJsonObject(content);
        if (planJson.is_discarded() || !planJson.is_object() ||
            !(planJson.count("steps") > 0) || !planJson["steps"].is_array())
        {
            resp.error = "Provider content is not a valid structured plan.";
            return resp;
        }

        if ((planJson.count("thought") > 0) && planJson["thought"].is_string())
            resp.thought = planJson["thought"].get<std::string>();

        if (planJson.count("posture") > 0 && !planJson["posture"].is_null())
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
        bool const automaticMode = PostureSelector::IsAutomaticMode(snap.actionMode);
        if (stepsArr.size() > cfg.maxPlanSteps ||
            (stepsArr.empty() && (resp.posture.empty() || !automaticMode)))
        {
            resp.error = stepsArr.empty() && !resp.posture.empty() && !automaticMode
                ? "Plan contained no steps for non-automatic mode."
                : "Plan step count out of bounds.";
            return resp;
        }

        bool planHasMove = false;
        bool planHasAttack = false;
        for (Json const& s : stepsArr)
        {
            NativePlannedStep step;
            if (!ValidateAndNormalizeStep(s, snap, step))
            {
                resp.error = fmt::format("Plan step {} has an unsupported action or invalid parameters.", resp.steps.size() + 1);
                resp.steps.clear();
                return resp;
            }
            if (step.actionType == "move_hop" || step.actionType == "move_to")
                planHasMove = true;
            if (step.actionType == "attack" || step.actionType == "attack_my_target")
                planHasAttack = true;
            resp.steps.push_back(std::move(step));
        }

        if (planHasMove && !planHasAttack && ShouldBlockMovementLoop(snap, planHasAttack))
        {
            resp.error = "Plan rejected: viable hostile target available; avoid movement loop.";
            resp.steps.clear();
            return resp;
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

AzerothFriendEventScript::AzerothFriendEventScript()
    : PlayerScript("AzerothFriendEventScript", {
        PLAYERHOOK_ON_CREATURE_KILL,
        PLAYERHOOK_ON_LEVEL_CHANGED
    })
{
}

void AzerothFriendEventScript::OnCreatureKill(Player* killer, Creature* killed)
{
    if (!killer || !killed || !sAzerothFriendConfig->enable || !sAzerothFriendConfig->nativeModeEnable)
        return;

    if (sAFLiveState && sAFLiveState->IsBotBridgeEnabled(killer->GetGUIDLow()))
    {
        sAFNativeProvider->NotifyChatHeard(
            killer->GetGUIDLow(), "event", killer->GetName(),
            fmt::format("Slain {}", killed->GetName()), false);
    }
}

void AzerothFriendEventScript::OnLevelChanged(Player* player, uint8 oldLevel)
{
    if (!player || !sAzerothFriendConfig->enable || !sAzerothFriendConfig->nativeModeEnable)
        return;

    if (sAFLiveState && sAFLiveState->IsBotBridgeEnabled(player->GetGUIDLow()))
    {
        sAFNativeProvider->NotifyChatHeard(
            player->GetGUIDLow(), "event", player->GetName(),
            fmt::format("Reached level {} (was {})", static_cast<uint32>(player->GetLevel()), static_cast<uint32>(oldLevel)),
            false);
    }
}
