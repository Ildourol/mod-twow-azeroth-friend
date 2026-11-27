#include "AzerothFriendLiveState.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendShared.h"
#include "Database/DatabaseEnv.h"
#include "Database/DatabaseImpl.h"
#include <ace/INET_Addr.h>
#include <ace/SOCK_Acceptor.h>
#include <ace/SOCK_Stream.h>
#include <ace/Time_Value.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <memory>
#include <random>
#include <sstream>

namespace AzerothFriend
{
namespace
{
    constexpr uint32 AF_PROTOCOL_VERSION = 1;
    constexpr size_t LENGTH_PREFIX_BYTES = 4;

    bool IsLoopbackHost(std::string const& host)
    {
        return host == "127.0.0.1" || host == "::1" || host == "localhost";
    }

    std::string MakeSessionId()
    {
        std::random_device device;
        std::mt19937_64 generator(device());
        std::uniform_int_distribution<uint64> distribution;
        std::ostringstream ss;
        ss << std::hex << std::setw(16) << std::setfill('0') << distribution(generator);
        return ss.str();
    }

    std::string EncodeFrame(std::string const& body)
    {
        uint32 const len = static_cast<uint32>(body.size());
        std::string frame;
        frame.resize(LENGTH_PREFIX_BYTES + len);
        frame[0] = static_cast<char>((len >> 24) & 0xFF);
        frame[1] = static_cast<char>((len >> 16) & 0xFF);
        frame[2] = static_cast<char>((len >> 8) & 0xFF);
        frame[3] = static_cast<char>(len & 0xFF);
        std::memcpy(&frame[LENGTH_PREFIX_BYTES], body.data(), len);
        return frame;
    }

    bool SendFrame(ACE_SOCK_Stream& peer, std::string const& body, uint32 capBytes)
    {
        if (body.empty() || body.size() > capBytes)
            return false;
        std::string const frame = EncodeFrame(body);
        ACE_Time_Value timeout(0, 250000);
        ssize_t const sent = peer.send_n(frame.data(), frame.size(), &timeout);
        return sent == static_cast<ssize_t>(frame.size());
    }

    // Reads available bytes into rxBuf and pops one complete frame if ready.
    // Handles partial TCP reads and socket timeouts without dropping valid streams.
    bool TryPopFrame(ACE_SOCK_Stream& peer, std::vector<unsigned char>& rxBuf, std::string& outBody,
                     uint32 capBytes, bool& protocolError)
    {
        protocolError = false;
        auto readTo = [&](size_t size)
        {
            if (rxBuf.size() >= size)
                return true;
            unsigned char chunk[4096];
            ACE_Time_Value timeout(0, 50000);
            ssize_t const received = peer.recv(chunk, std::min(sizeof(chunk), size - rxBuf.size()), &timeout);
            if (received > 0)
                rxBuf.insert(rxBuf.end(), chunk, chunk + received);
            else if (received == 0)
                protocolError = true;
            else
            {
                int const error = ACE_OS::last_error();
                protocolError = error != ETIME && error != EWOULDBLOCK && error != EAGAIN && error != EINTR;
            }
            return rxBuf.size() >= size;
        };

        if (!readTo(LENGTH_PREFIX_BYTES))
            return false;

        uint32 const len = (static_cast<uint32>(rxBuf[0]) << 24) |
                           (static_cast<uint32>(rxBuf[1]) << 16) |
                           (static_cast<uint32>(rxBuf[2]) << 8) |
                           static_cast<uint32>(rxBuf[3]);
        if (len == 0 || len > capBytes)
        {
            protocolError = true;
            return false;
        }

        if (!readTo(LENGTH_PREFIX_BYTES + len))
            return false;

        outBody.assign(reinterpret_cast<char const*>(rxBuf.data() + LENGTH_PREFIX_BYTES), len);
        rxBuf.clear();
        return true;
    }

    std::string ExtractJsonField(std::string const& json, char const* key)
    {
        std::string needle = std::string("\"") + key + "\"";
        size_t pos = json.find(needle);
        if (pos == std::string::npos)
            return {};
        pos = json.find(':', pos + needle.size());
        if (pos == std::string::npos)
            return {};
        pos = json.find('"', pos + 1);
        if (pos == std::string::npos)
            return {};
        size_t end = json.find('"', pos + 1);
        if (end == std::string::npos)
            return {};
        return json.substr(pos + 1, end - pos - 1);
    }
}

LiveStateService* LiveStateService::instance()
{
    static LiveStateService inst;
    return &inst;
}

LiveStateService::~LiveStateService()
{
    Stop();
}

void LiveStateService::Start()
{
    Stop();

    LiveStateConfigSnapshot cfg;
    cfg.enabled = sAzerothFriendConfig->liveStateEnable;
    cfg.host = sAzerothFriendConfig->liveStateHost;
    if (cfg.host.empty() || cfg.host == "localhost")
        cfg.host = "127.0.0.1";
    auto const configuredPort = sAzerothFriendConfig->liveStatePort;
    cfg.port = configuredPort <= 65535 ? static_cast<uint16>(configuredPort) : 0;
    cfg.secret = sAzerothFriendConfig->liveStateSecret;
    cfg.heartbeatSeconds = std::max<uint32>(1, sAzerothFriendConfig->liveStateHeartbeatSeconds);
    cfg.frameCapBytes = std::max<uint32>(4096, std::min<uint32>(256 * 1024, sAzerothFriendConfig->liveStateFrameCapBytes));
    cfg.publishIntervalMs = std::max<uint32>(50, sAzerothFriendConfig->liveStatePublishIntervalMs);

    {
        std::lock_guard<std::mutex> lock(_mutex);
        _status.running = sAzerothFriendConfig->enable;
        _status.sessionId.clear();
        _status.bridgeConnected = false;
        _status.bridgeAuthorized = false;
        _stopWorker.store(false, std::memory_order_release);
    }
    RefreshBotControlAsync();

    // Fail-closed: only bind when explicitly enabled, secret is non-empty, and host is loopback.
    if (sAzerothFriendConfig->enable && cfg.enabled && cfg.port && !cfg.secret.empty() && IsLoopbackHost(cfg.host))
        _workerThread = std::thread(&LiveStateService::WorkerLoop, this, cfg);
    else if (sAzerothFriendConfig->enable && cfg.enabled && (!cfg.port || !IsLoopbackHost(cfg.host)))
        AF_LOG_ERROR("[AzerothFriend] LiveState refused invalid loopback endpoint '{}:{}'", cfg.host, configuredPort);
}

void LiveStateService::Stop()
{
    _stopWorker.store(true, std::memory_order_release);
    if (_workerThread.joinable())
        _workerThread.join();

    std::lock_guard<std::mutex> lock(_mutex);
    _status.running = false;
    _status.bridgeConnected = false;
    _status.bridgeAuthorized = false;
    _pending.clear();
    _status.queuedSections = 0;
}

void LiveStateService::WorkerLoop(LiveStateConfigSnapshot cfg)
{
    ACE_INET_Addr listenAddr;
    ACE_SOCK_Acceptor acceptor;
    if (listenAddr.set(cfg.port, cfg.host.c_str()) == -1 || acceptor.open(listenAddr, 1) == -1)
    {
        AF_LOG_ERROR("[AzerothFriend] LiveState loopback listener failed to bind {}:{}", cfg.host, cfg.port);
        return;
    }

    while (!_stopWorker.load(std::memory_order_acquire))
    {
        ACE_SOCK_Stream peer;
        ACE_Time_Value acceptTimeout(0, 200000); // 200ms bounded shutdown poll
        if (acceptor.accept(peer, nullptr, &acceptTimeout) == -1)
            continue;

        std::string const sessionId = MakeSessionId();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _status.bridgeConnected = true;
            _status.bridgeAuthorized = false;
            _status.sessionId = sessionId;
        }

        std::vector<unsigned char> rxBuf;
        bool authed = false;
        auto const authDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        // Auth-first handshake: wait up to 5s for {"v":1,"type":"auth","secret":"..."}
        while (!_stopWorker.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < authDeadline)
        {
            std::string rx;
            bool protoErr = false;
            if (TryPopFrame(peer, rxBuf, rx, cfg.frameCapBytes, protoErr))
            {
                if (ExtractJsonField(rx, "type") == "auth")
                {
                    std::string const secret = ExtractJsonField(rx, "secret");
                    if (secret == cfg.secret)
                    {
                        authed = true;
                        std::lock_guard<std::mutex> lock(_mutex);
                        _status.bridgeAuthorized = true;
                        _status.lastClientActivity = std::time(nullptr);
                    }
                    else
                    {
                        {
                            std::lock_guard<std::mutex> lock(_mutex);
                            ++_status.framesRejected;
                        }
                        SendFrame(peer, "{\"v\":1,\"type\":\"error\",\"reason\":\"unauthorized\"}", cfg.frameCapBytes);
                    }
                    break;
                }
            }
            else if (protoErr)
            {
                break;
            }
        }

        if (!authed)
        {
            peer.close();
            std::lock_guard<std::mutex> lock(_mutex);
            _status.bridgeConnected = false;
            _status.bridgeAuthorized = false;
            continue;
        }

        // Send hello frame matching friend_livestate.py (_handshake & validate_frame)
        uint64 globalSeq = 1;
        std::unordered_map<uint32, uint64> perBotSeq;
        {
            std::ostringstream hello;
            hello << "{\"v\":" << AF_PROTOCOL_VERSION
                  << ",\"type\":\"hello\""
                  << ",\"session\":\"" << sessionId << "\""
                  << ",\"server_session\":\"" << sessionId << "\""
                  << ",\"seq\":" << (globalSeq++) << "}";
            if (!SendFrame(peer, hello.str(), cfg.frameCapBytes))
            {
                peer.close();
                std::lock_guard<std::mutex> lock(_mutex);
                _status.bridgeConnected = false;
                _status.bridgeAuthorized = false;
                continue;
            }
        }

        time_t lastHeartbeat = std::time(nullptr);
        while (!_stopWorker.load(std::memory_order_acquire))
        {
            std::string rx;
            bool protoErr = false;
            if (TryPopFrame(peer, rxBuf, rx, cfg.frameCapBytes, protoErr))
            {
                std::string const type = ExtractJsonField(rx, "type");
                if (type == "refresh")
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    ++_status.refreshesRequested;
                    _status.lastClientActivity = std::time(nullptr);
                }
                else if (type == "diag")
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    _diagnostics.lastDiagnostic = ExtractJsonField(rx, "diagnostic");
                    _diagnostics.receivedAt = std::time(nullptr);
                    _status.lastDiagnostics = _diagnostics.receivedAt;
                }
            }
            else if (protoErr)
            {
                break;
            }

            std::vector<PendingPublish> batch;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                batch.swap(_pending);
                _status.queuedSections = 0;
            }

            bool sendFailed = false;
            for (PendingPublish const& item : batch)
            {
                if (_stopWorker.load(std::memory_order_acquire))
                    break;
                if (!IsBotBridgeEnabled(item.botGuid))
                    continue;
                uint64 const botSeq = ++perBotSeq[item.botGuid];
                std::ostringstream frame;
                frame << "{\"v\":" << AF_PROTOCOL_VERSION
                      << ",\"type\":\"state\""
                      << ",\"session\":\"" << sessionId << "\""
                      << ",\"seq\":" << botSeq
                      << ",\"bot\":" << item.botGuid
                      << ",\"revision\":" << item.controlRevision
                      << ",\"ts\":" << item.observationTs
                      << ",\"section\":\"" << LiveSectionName(item.section) << "\""
                      << ",\"payload\":" << (item.payloadJson.empty() ? "{}" : item.payloadJson) << "}";
                if (!SendFrame(peer, frame.str(), cfg.frameCapBytes))
                {
                    sendFailed = true;
                    break;
                }
                std::lock_guard<std::mutex> lock(_mutex);
                ++_status.framesSent;
            }
            if (sendFailed)
                break;

            time_t const now = std::time(nullptr);
            if (now - lastHeartbeat >= static_cast<time_t>(cfg.heartbeatSeconds))
            {
                lastHeartbeat = now;
                std::ostringstream hb;
                hb << "{\"v\":" << AF_PROTOCOL_VERSION
                   << ",\"type\":\"heartbeat\""
                   << ",\"session\":\"" << sessionId << "\""
                   << ",\"seq\":" << (globalSeq++)
                   << ",\"ts\":" << static_cast<int64>(now) << "}";
                if (!SendFrame(peer, hb.str(), cfg.frameCapBytes))
                    break;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32>(cfg.publishIntervalMs, 250)));
        }

        peer.close();
        std::lock_guard<std::mutex> lock(_mutex);
        _status.bridgeConnected = false;
        _status.bridgeAuthorized = false;
    }

    acceptor.close();
}

void LiveStateService::Update(uint32 diffMs)
{
    _refreshTimerMs += diffMs;
    uint32 const intervalMs = std::max<uint32>(1000, sAzerothFriendConfig->cacheBotRefreshSeconds * 1000);
    if (_refreshTimerMs >= intervalMs)
    {
        _refreshTimerMs = 0;
        RefreshBotControlAsync();
    }
}

void LiveStateService::PublishSection(uint32 botGuid, uint32 controlRevision, LiveSection section, std::string const& payloadJson)
{
    if (!botGuid)
        return;

    std::lock_guard<std::mutex> lock(_mutex);
    if (!_status.bridgeAuthorized)
        return;
    auto const limit = std::max<uint32>(1, sAzerothFriendConfig->liveStateQueueLimit);
    if (_pending.size() >= limit)
        _pending.erase(_pending.begin(), _pending.begin() + (_pending.size() - limit + 1));

    _pending.push_back(PendingPublish{
        botGuid,
        controlRevision,
        static_cast<int64>(std::time(nullptr)),
        section,
        payloadJson
    });
    _status.queuedSections = static_cast<uint32>(_pending.size());
}

void LiveStateService::RequestFullRefresh(uint32 botGuid)
{
    (void)botGuid;
    std::lock_guard<std::mutex> lock(_mutex);
    ++_status.refreshesRequested;
}

void LiveStateService::RefreshBotControlAsync()
{
    if (_controlRefreshPending || !sAzerothFriendConfig->enable)
        return;

    _controlRefreshPending = CharacterDatabase.AsyncQueryUnsafe(this, &LiveStateService::OnBotControlLoaded,
        "SELECT b.bot_guid, b.bot_name, b.mode, b.action_mode, b.personality, b.affinity, b.current_goal, b.long_term_goal, "
        "b.autonomy_enabled, b.goal_status, b.goal_progress, b.goal_result, b.control_revision, b.master_guid, b.enabled, b.bridge_enabled, "
        "COALESCE(s.suggested_actions, ''), COALESCE(s.action_summary, '') "
        "FROM azeroth_friend_bots b "
        "LEFT JOIN azeroth_friend_suggestion_result s "
        "ON s.bot_guid = b.bot_guid AND s.owner_guid = b.master_guid AND s.control_revision = b.control_revision");
}

void LiveStateService::OnBotControlLoaded(QueryResult* result)
{
    _controlRefreshPending = false;
    std::unique_ptr<QueryResult> res(result);
    if (!res || !sAzerothFriendConfig->enable)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _botControl.clear();
        return;
    }

    std::unordered_map<uint32, BotControlRecord> loaded;
    time_t const now = std::time(nullptr);
    do
    {
        Field* f = res->Fetch();
        BotControlRecord rec;
        rec.botGuid = f[0].GetUInt32();
        rec.botName = f[1].GetCppString();
        rec.mode = f[2].GetCppString();
        rec.actionMode = f[3].GetCppString();
        rec.personality = f[4].GetCppString();
        rec.affinity = f[5].GetInt32();
        rec.currentGoal = f[6].GetCppString();
        rec.longTermGoal = f[7].GetCppString();
        rec.autonomyEnabled = f[8].GetBool();
        rec.goalStatus = f[9].GetCppString();
        rec.goalProgress = f[10].GetCppString();
        rec.goalResult = f[11].GetCppString();
        rec.controlRevision = f[12].GetUInt32();
        rec.masterGuid = f[13].GetUInt32();
        rec.enabled = f[14].GetBool();
        rec.bridgeEnabled = f[15].GetBool();
        rec.suggestedActions = f[16].GetCppString();
        rec.actionSummary = f[17].GetCppString();
        rec.refreshedAt = now;
        loaded[rec.botGuid] = std::move(rec);
    } while (res->NextRow());

    std::lock_guard<std::mutex> lock(_mutex);
    for (auto& entry : loaded)
    {
        auto const current = _botControl.find(entry.first);
        if (current != _botControl.end() && current->second.controlRevision > entry.second.controlRevision)
            entry.second = current->second;
    }
    _botControl.swap(loaded);
}

bool LiveStateService::GetBotControl(uint32 botGuid, BotControlRecord& out) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _botControl.find(botGuid);
    if (it == _botControl.end())
        return false;
    out = it->second;
    return true;
}

void LiveStateService::UpsertBotControl(BotControlRecord const& rec)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _botControl[rec.botGuid] = rec;
}

std::vector<BotControlRecord> LiveStateService::GetControlledBots() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<BotControlRecord> out;
    out.reserve(_botControl.size());
    for (auto const& kv : _botControl)
        out.push_back(kv.second);
    return out;
}

bool LiveStateService::IsBotBridgeEnabled(uint32 botGuid) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _botControl.find(botGuid);
    return it != _botControl.end() && it->second.enabled && it->second.bridgeEnabled;
}

void LiveStateService::SetLastAction(uint32 botGuid, std::string const& text)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _lastActions[botGuid] = BotActionSummary{ text, std::time(nullptr) };
}

bool LiveStateService::GetLastAction(uint32 botGuid, BotActionSummary& out) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _lastActions.find(botGuid);
    if (it == _lastActions.end())
        return false;
    out = it->second;
    return true;
}

TelemetryCounters LiveStateService::GetTelemetry() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _telemetry;
}

BridgeDiagnostics LiveStateService::GetDiagnostics() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _diagnostics;
}

LiveStateStatus LiveStateService::GetStatus() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _status;
}

} // namespace AzerothFriend
