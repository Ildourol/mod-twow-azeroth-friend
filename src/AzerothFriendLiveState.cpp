#include "AzerothFriendLiveState.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendShared.h"
#include "Database/DatabaseEnv.h"
#include "Database/DatabaseImpl.h"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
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
    constexpr size_t MAX_PAST_COMMANDS = 8;

    std::string CompactSnippet(std::string s, size_t maxLen)
    {
        for (char& ch : s)
        {
            if (ch == '\r' || ch == '\n' || ch == '\t')
                ch = ' ';
        }
        size_t start = s.find_first_not_of(' ');
        if (start == std::string::npos)
            return "";
        size_t end = s.find_last_not_of(' ');
        s = s.substr(start, end - start + 1);
        if (s.size() > maxLen)
        {
            s.resize(maxLen > 3 ? maxLen - 3 : maxLen);
            if (maxLen > 3)
                s += "...";
        }
        return s;
    }

    std::string FormatPastCommandEntry(std::string const& commandText)
    {
        std::string const clean = CompactSnippet(commandText, 200);
        if (clean.empty())
            return "";
        time_t const now = std::time(nullptr);
        std::tm tmBuf{};
#ifdef _WIN32
        localtime_s(&tmBuf, &now);
#else
        localtime_r(&now, &tmBuf);
#endif
        char timeBuf[16]{};
        if (std::strftime(timeBuf, sizeof(timeBuf), "%H:%M:%S", &tmBuf) == 0)
            return clean;
        return std::string("[") + timeBuf + "] " + clean;
    }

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

    using Clock = std::chrono::steady_clock;

#ifdef _WIN32
    using SocketHandle = SOCKET;
    constexpr SocketHandle InvalidSocket = INVALID_SOCKET;

    struct SocketRuntime
    {
        WSADATA data{};
        bool const ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        ~SocketRuntime() { if (ready) WSACleanup(); }
    };
#else
    using SocketHandle = int;
    constexpr SocketHandle InvalidSocket = -1;
#endif

    class Socket
    {
    public:
        explicit Socket(SocketHandle handle) : _handle(handle) {}
        ~Socket() { Close(); }
        Socket(Socket const&) = delete;
        Socket& operator=(Socket const&) = delete;

        SocketHandle Get() const { return _handle; }
        bool IsOpen() const { return _handle != InvalidSocket; }

        void Close()
        {
            if (!IsOpen())
                return;
#ifdef _WIN32
            closesocket(_handle);
#else
            close(_handle);
#endif
            _handle = InvalidSocket;
        }

        bool SetNonBlocking() const
        {
#ifdef _WIN32
            u_long enabled = 1;
            return ioctlsocket(_handle, FIONBIO, &enabled) == 0;
#else
            int const flags = fcntl(_handle, F_GETFL);
            return flags >= 0 && fcntl(_handle, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
        }

        int Wait(bool writing, std::chrono::milliseconds timeout) const
        {
#ifdef _WIN32
            WSAPOLLFD fd{_handle, static_cast<short>(writing ? POLLWRNORM : POLLRDNORM), 0};
            int const ready = WSAPoll(&fd, 1, static_cast<int>(timeout.count()));
            return ready < 0 && WSAGetLastError() == WSAEINTR ? 0 : ready;
#else
            pollfd fd{_handle, static_cast<short>(writing ? POLLOUT : POLLIN), 0};
            int const ready = poll(&fd, 1, static_cast<int>(timeout.count()));
            return ready < 0 && errno == EINTR ? 0 : ready;
#endif
        }

        static bool CanRetry()
        {
#ifdef _WIN32
            int const error = WSAGetLastError();
            return error == WSAEWOULDBLOCK || error == WSAEINTR;
#else
            return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
        }

    private:
        SocketHandle _handle;
    };

    bool BindLoopback(Socket const& listener, LiveStateConfigSnapshot const& cfg)
    {
        if (!listener.IsOpen() || !listener.SetNonBlocking())
            return false;
#ifndef _WIN32
        int reuse = 1;
        if (setsockopt(listener.Get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) != 0)
            return false;
#endif
        if (cfg.host == "::1")
        {
            sockaddr_in6 addr{};
            addr.sin6_family = AF_INET6;
            addr.sin6_port = htons(cfg.port);
            addr.sin6_addr = in6addr_loopback;
            return bind(listener.Get(), reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) == 0 &&
                   listen(listener.Get(), SOMAXCONN) == 0;
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(cfg.port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        return bind(listener.Get(), reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) == 0 &&
               listen(listener.Get(), SOMAXCONN) == 0;
    }

    bool SendFrame(Socket const& peer, std::string const& body, uint32 capBytes)
    {
        if (body.empty() || body.size() > capBytes)
            return false;
        std::string const frame = EncodeFrame(body);
        auto const deadline = Clock::now() + std::chrono::milliseconds(250);
        size_t offset = 0;
        while (offset < frame.size())
        {
            auto const remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0 || peer.Wait(true, remaining) <= 0)
                return false;
#ifdef MSG_NOSIGNAL
            constexpr int flags = MSG_NOSIGNAL;
#else
            constexpr int flags = 0;
#endif
            auto const sent = send(peer.Get(), frame.data() + offset, static_cast<int>(frame.size() - offset), flags);
            if (sent > 0)
                offset += sent;
            else if (sent == 0 || !Socket::CanRetry())
                return false;
        }
        return true;
    }

    // Reads available bytes into rxBuf and pops one complete frame if ready.
    // Handles partial TCP reads and socket timeouts without dropping valid streams.
    bool TryPopFrame(Socket const& peer, std::vector<unsigned char>& rxBuf, std::string& outBody,
                     uint32 capBytes, bool& protocolError)
    {
        protocolError = false;
        auto readTo = [&](size_t size)
        {
            if (rxBuf.size() >= size)
                return true;
            int const ready = peer.Wait(false, std::chrono::milliseconds(50));
            if (ready <= 0)
            {
                protocolError = ready < 0;
                return false;
            }
            unsigned char chunk[4096];
            auto const received = recv(peer.Get(), reinterpret_cast<char*>(chunk),
                                       static_cast<int>(std::min(sizeof(chunk), size - rxBuf.size())), 0);
            if (received > 0)
                rxBuf.insert(rxBuf.end(), chunk, chunk + received);
            else if (received == 0)
                protocolError = true;
            else
                protocolError = !Socket::CanRetry();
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
        _refreshTimerMs = 0;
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
    try
    {
#ifdef _WIN32
    SocketRuntime runtime;
    if (!runtime.ready)
    {
        AF_LOG_ERROR("[AzerothFriend] LiveState could not initialize Winsock.");
        return;
    }
#endif
    Socket acceptor(socket(cfg.host == "::1" ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (!BindLoopback(acceptor, cfg))
    {
        AF_LOG_ERROR("[AzerothFriend] LiveState loopback listener failed to bind {}:{}", cfg.host, cfg.port);
        return;
    }

    while (!_stopWorker.load(std::memory_order_acquire))
    {
        int const ready = acceptor.Wait(false, std::chrono::milliseconds(200));
        if (ready < 0)
            break;
        if (ready == 0)
            continue;
        Socket peer(accept(acceptor.Get(), nullptr, nullptr));
        if (!peer.IsOpen() || !peer.SetNonBlocking())
            continue;
#ifdef SO_NOSIGPIPE
        int noSignal = 1;
        if (setsockopt(peer.Get(), SOL_SOCKET, SO_NOSIGPIPE, &noSignal, sizeof(noSignal)) != 0)
            continue;
#endif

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

        std::lock_guard<std::mutex> lock(_mutex);
        _status.bridgeConnected = false;
        _status.bridgeAuthorized = false;
    }

    }
    catch (std::exception const& ex)
    {
        AF_LOG_ERROR("[AzerothFriend] LiveState worker exception: {}", ex.what());
    }
    catch (...)
    {
        AF_LOG_ERROR("[AzerothFriend] Unknown LiveState worker exception.");
    }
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
    if (!sAzerothFriendConfig->enable)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _botControl.clear();
        _ramBotEpochs.clear();
        _standingDirectives.clear();
        _pastCommands.clear();
        _initialControlLoaded = true;
        return;
    }

    if (_controlRefreshPending)
        return;

    {
        std::lock_guard<std::mutex> lock(_mutex);
        _refreshStartEpoch = _ramMutationEpoch;
    }

    _controlRefreshPending = CharacterDatabase.AsyncQueryUnsafe(this, &LiveStateService::OnBotControlLoaded,
        "SELECT b.bot_guid, b.bot_name, b.mode, b.action_mode, b.personality, b.affinity, b.current_goal, b.long_term_goal, "
        "b.autonomy_enabled, b.goal_status, b.goal_progress, b.goal_result, b.control_revision, b.master_guid, b.enabled, b.bridge_enabled, "
        "COALESCE(s.suggested_actions, ''), COALESCE(s.action_summary, '') "
        "FROM azeroth_friend_bots b "
        "LEFT JOIN azeroth_friend_suggestion_result s "
        "ON s.bot_guid = b.bot_guid AND s.owner_guid = b.master_guid AND s.control_revision = b.control_revision");
}

bool LiveStateService::HasInitialControlLoaded() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _initialControlLoaded;
}

void LiveStateService::OnBotControlLoaded(std::unique_ptr<QueryResult> res)
{
    _controlRefreshPending = false;
    if (!sAzerothFriendConfig->enable)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _botControl.clear();
        _ramBotEpochs.clear();
        _standingDirectives.clear();
        _pastCommands.clear();
        _initialControlLoaded = true;
        return;
    }

    std::unordered_map<uint32, BotControlRecord> loaded;
    time_t const now = std::time(nullptr);
    if (res)
    {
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
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _initialControlLoaded = true;
    for (auto& entry : loaded)
    {
        auto const current = _botControl.find(entry.first);
        if (current == _botControl.end())
            continue;
        auto const epochIt = _ramBotEpochs.find(entry.first);
        bool const newerRamWrite = (epochIt != _ramBotEpochs.end() && epochIt->second > _refreshStartEpoch);
        bool const sameOwner = (current->second.masterGuid == entry.second.masterGuid);
        if (newerRamWrite || (sameOwner && current->second.controlRevision > entry.second.controlRevision))
            entry.second = current->second;
    }
    for (auto const& kv : _botControl)
    {
        if (loaded.find(kv.first) != loaded.end())
            continue;
        auto const epochIt = _ramBotEpochs.find(kv.first);
        if (epochIt != _ramBotEpochs.end() && epochIt->second > _refreshStartEpoch)
            loaded[kv.first] = kv.second;
    }
    for (auto it = _ramBotEpochs.begin(); it != _ramBotEpochs.end();)
    {
        if (loaded.find(it->first) == loaded.end())
            it = _ramBotEpochs.erase(it);
        else
            ++it;
    }
    for (auto& kv : loaded)
        ApplyRuntimeStateLocked(kv.second);
    _botControl.swap(loaded);
}

void LiveStateService::ApplyRuntimeStateLocked(BotControlRecord& rec) const
{
    auto dirIt = _standingDirectives.find(rec.botGuid);
    if (dirIt != _standingDirectives.end())
    {
        rec.standingDirectiveKind = dirIt->second.kind;
        rec.standingDirective = dirIt->second.directive;
        rec.standingDirectiveAt = dirIt->second.at;
    }
    else
    {
        rec.standingDirectiveKind.clear();
        rec.standingDirective.clear();
        rec.standingDirectiveAt = 0;
    }

    auto cmdIt = _pastCommands.find(rec.botGuid);
    if (cmdIt != _pastCommands.end())
        rec.pastCommands.assign(cmdIt->second.begin(), cmdIt->second.end());
    else
        rec.pastCommands.clear();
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
    ApplyRuntimeStateLocked(_botControl[rec.botGuid]);
    _ramBotEpochs[rec.botGuid] = ++_ramMutationEpoch;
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
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _lastActions[botGuid] = BotActionSummary{ text, std::time(nullptr) };
    }
    if (!text.empty())
        AppendMemoryEntry(botGuid, "action", "", text);
}

namespace
{
    std::string BuildUnifiedMemorySummary(std::deque<AzerothFriend::CompanionMemoryEntry> const& log)
    {
        if (log.empty())
            return "";

        std::string latestTalk;
        std::string latestCommand;
        std::string latestThought;
        std::string latestAction;
        std::vector<std::string> timeline;

        for (auto const& e : log)
        {
            std::string snippet = CompactSnippet(e.text, 96);
            if (snippet.empty())
                continue;

            std::string prefix = e.kind;
            if (!e.speaker.empty() && (e.kind == "talk" || e.kind == "command"))
                prefix = e.kind + "(" + e.speaker + ")";

            if (e.kind == "talk")
                latestTalk = (e.speaker.empty() ? "" : e.speaker + ": ") + snippet;
            else if (e.kind == "command")
                latestCommand = (e.speaker.empty() ? "" : e.speaker + ": ") + snippet;
            else if (e.kind == "thought")
                latestThought = snippet;
            else if (e.kind == "action")
                latestAction = snippet;

            timeline.push_back("[" + prefix + "] " + snippet);
        }

        std::ostringstream ss;
        bool first = true;
        auto addPart = [&](char const* label, std::string const& val)
        {
            if (val.empty())
                return;
            if (!first)
                ss << " | ";
            first = false;
            ss << label << ": " << val;
        };

        addPart("Talk", latestTalk);
        addPart("Command", latestCommand);
        addPart("Thought", latestThought);
        addPart("Action", latestAction);

        if (timeline.size() > 1)
        {
            std::ostringstream recent;
            size_t startIdx = timeline.size() > 4 ? timeline.size() - 4 : 0;
            for (size_t i = startIdx; i < timeline.size(); ++i)
            {
                if (i > startIdx)
                    recent << "; ";
                recent << timeline[i];
            }
            addPart("Log", recent.str());
        }

        std::string out = ss.str();
        if (out.size() > 640)
            out = out.substr(0, 637) + "...";
        return out;
    }
}

void LiveStateService::AppendMemoryEntry(uint32 botGuid, std::string const& kind, std::string const& speaker, std::string const& text)
{
    if (!botGuid)
        return;

    std::string cleanText = CompactSnippet(text, 200);
    if (cleanText.empty())
        return;

    std::string cleanKind = kind.empty() ? "talk" : kind;
    std::lock_guard<std::mutex> lock(_mutex);
    auto& log = _memoryLogs[botGuid];
    if (!log.empty() && log.back().kind == cleanKind && log.back().speaker == speaker && log.back().text == cleanText)
    {
        log.back().timestamp = std::time(nullptr);
    }
    else
    {
        log.push_back(CompanionMemoryEntry{ std::time(nullptr), cleanKind, speaker, cleanText });
        while (log.size() > 16)
            log.pop_front();
    }
    _memorySummaries[botGuid] = BuildUnifiedMemorySummary(log);
}

std::string LiveStateService::GetMemorySummary(uint32 botGuid) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _memorySummaries.find(botGuid);
    return it != _memorySummaries.end() ? it->second : "";
}

std::vector<CompanionMemoryEntry> LiveStateService::GetMemoryEntries(uint32 botGuid, uint32 limit) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<CompanionMemoryEntry> out;
    auto it = _memoryLogs.find(botGuid);
    if (it == _memoryLogs.end() || limit == 0)
        return out;
    size_t start = it->second.size() > limit ? it->second.size() - limit : 0;
    for (size_t i = start; i < it->second.size(); ++i)
        out.push_back(it->second[i]);
    return out;
}

void LiveStateService::ClearMemoryLog(uint32 botGuid)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _memoryLogs.erase(botGuid);
    _memorySummaries.erase(botGuid);
}

void LiveStateService::SetStandingDirective(uint32 botGuid, std::string const& kind, std::string const& directive)
{
    if (!botGuid)
        return;

    std::string const cleanKind = CompactSnippet(kind, 64);
    std::string const cleanDirective = CompactSnippet(directive, 200);
    if (cleanKind.empty() && cleanDirective.empty())
    {
        ClearStandingDirective(botGuid);
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _standingDirectives[botGuid] = StandingDirectiveState{ cleanKind, cleanDirective, std::time(nullptr) };
    auto it = _botControl.find(botGuid);
    if (it != _botControl.end())
        ApplyRuntimeStateLocked(it->second);
}

void LiveStateService::ClearStandingDirective(uint32 botGuid)
{
    if (!botGuid)
        return;

    std::lock_guard<std::mutex> lock(_mutex);
    _standingDirectives.erase(botGuid);
    auto it = _botControl.find(botGuid);
    if (it != _botControl.end())
        ApplyRuntimeStateLocked(it->second);
}

void LiveStateService::RecordPastCommand(uint32 botGuid, std::string const& commandText)
{
    if (!botGuid)
        return;

    std::string const formatted = FormatPastCommandEntry(commandText);
    if (formatted.empty())
        return;

    std::lock_guard<std::mutex> lock(_mutex);
    auto& ring = _pastCommands[botGuid];
    ring.push_back(formatted);
    while (ring.size() > MAX_PAST_COMMANDS)
        ring.pop_front();
    auto it = _botControl.find(botGuid);
    if (it != _botControl.end())
        ApplyRuntimeStateLocked(it->second);
}

std::vector<std::string> LiveStateService::GetPastCommands(uint32 botGuid, size_t maxCount) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<std::string> out;
    if (!botGuid || maxCount == 0)
        return out;
    auto it = _pastCommands.find(botGuid);
    if (it == _pastCommands.end() || it->second.empty())
        return out;
    size_t const cap = std::min(maxCount, it->second.size());
    size_t const start = it->second.size() - cap;
    out.reserve(cap);
    for (size_t i = start; i < it->second.size(); ++i)
        out.push_back(it->second[i]);
    return out;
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
