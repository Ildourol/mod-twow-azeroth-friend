#include "AzerothFriendMonitor.h"
#include "AzerothFriendAutopilot.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCommand.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendInspector.h"
#include "AzerothFriendProgress.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendUtilities.h"
#include "Camera.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    constexpr size_t kPieceBytes = 220;

    struct MonitorConfig
    {
        bool     enable      = true;
        uint32_t minSecurity = SEC_PLAYER;
    };
    MonitorConfig g_mc;

    struct Watch
    {
        uint64_t bot = 0;
    };

    std::mutex                          g_watchMutex;
    std::unordered_map<uint64_t, Watch> g_watches;
    std::atomic<bool>                   g_hasWatches{ false };
    uint32_t                            g_watchTimer = 0;
    std::mutex                          g_overviewTelemetryMutex;
    std::unordered_map<uint64_t, std::pair<uint64_t, std::chrono::steady_clock::time_point>> g_lastOverviewTelemetry;

    bool ParseStrictUInt64(std::string const& s, uint64_t& out)
    {
        if (s.empty())
            return false;
        uint64_t value = 0;
        for (unsigned char c : s)
        {
            if (c < '0' || c > '9')
                return false;
            uint64_t const digit = static_cast<uint64_t>(c - '0');
            if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10)
                return false;
            value = value * 10 + digit;
        }
        out = value;
        return true;
    }

    bool ParseStrictUInt32(std::string const& s, uint32_t& out)
    {
        uint64_t value = 0;
        if (!ParseStrictUInt64(s, value) || value > std::numeric_limits<uint32_t>::max())
            return false;
        out = static_cast<uint32_t>(value);
        return true;
    }

    bool ParseBotLowGuid(std::string const& s, uint32_t& outGuid)
    {
        return ParseStrictUInt32(s, outGuid) && outGuid != 0;
    }

    void Send(Player* to, std::string const& prefix, std::string const& body)
    {
        if (!to || !to->GetSession() || to->GetSession()->IsHeadless() || !to->GetSession()->HasNetworkTransport())
            return;

        to->SendAddonMessage(prefix, body, to);
    }

    std::string Clean(std::string s)
    {
        for (char& c : s)
        {
            if (c == '\t' || c == '\n' || c == '\r')
                c = ' ';
            else if (c == '|')
                c = '/';
        }
        return s;
    }

    bool CanInspect(Player* viewer, Player* bot)
    {
        if (!viewer || !viewer->GetSession() || !bot || !bot->IsInWorld())
            return false;
        return AzerothFriendShared::CanControl(viewer, bot);
    }

    void ReleaseView(Player* watcher)
    {
        if (!watcher || !watcher->IsInWorld())
            return;

        watcher->GetCamera().ResetView(true);
    }

    void StepWatch(uint64_t watcherGuid, Watch const& w, std::vector<uint64_t>& finished)
    {
        Player* watcher = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, static_cast<uint32>(watcherGuid)));
        if (!watcher || !watcher->IsInWorld())
        {
            finished.push_back(watcherGuid);
            return;
        }

        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, static_cast<uint32>(w.bot)));
        if (!bot || !bot->IsInWorld() || watcher->GetMap() != bot->GetMap() ||
            !watcher->GetSession() || watcher->GetSession()->GetSecurity() < SEC_DEVELOPER ||
            !CanInspect(watcher, bot))
        {
            ReleaseView(watcher);
            finished.push_back(watcherGuid);
        }
    }

    void SendPage(Player* to, std::string const& prefix, uint64_t guid, std::string const& page, std::vector<std::string> const& lines)
    {
        Send(to, prefix, SafeFormat("B\t{}\t{}", guid, page));
        std::string batch;
        batch.reserve(kPieceBytes);
        bool hasLineInBatch = false;
        auto flushBatch = [&]() {
            if (hasLineInBatch)
            {
                Send(to, prefix, std::string("P\te\t") + batch);
                batch.clear();
                hasLineInBatch = false;
            }
        };

        for (std::string const& raw : lines)
        {
            std::string const line = Clean(raw);
            if (line.size() <= kPieceBytes)
            {
                size_t const needed = (hasLineInBatch ? 1 : 0) + line.size();
                if (hasLineInBatch && batch.size() + needed > kPieceBytes)
                    flushBatch();
                if (hasLineInBatch)
                    batch.push_back('\n');
                batch += line;
                hasLineInBatch = true;
                continue;
            }

            flushBatch();
            size_t pos = 0;
            do
            {
                size_t len = std::min(kPieceBytes, line.size() - pos);
                while (len > 0 && pos + len < line.size() &&
                       (static_cast<unsigned char>(line[pos + len]) & 0xC0) == 0x80)
                    --len;
                if (len == 0)
                    len = std::min(kPieceBytes, line.size() - pos);
                bool const last = pos + len >= line.size();
                Send(to, prefix, std::string("P\t") + (last ? "e" : "c") + "\t" + line.substr(pos, len));
                pos += len;
            } while (pos < line.size());
        }
        flushBatch();
        Send(to, prefix, SafeFormat("Z\t{}\t{}", guid, page));
    }

    void HandleRequest(Player* player, std::string const& prefix, std::string const& payload)
    {
        std::vector<std::string> parts = SplitString(payload, '\t');
        if (parts.empty())
            return;

        std::string const& cmd = parts[0];

        if (cmd == "HELLO")
        {
            Send(player, prefix, Autopilot_IsActive() ? "H\t1\tactive" : "H\t1\tinactive");
        }
        else if (cmd == "LIST")
        {
            Send(player, prefix, "LB");
            auto enrolledList = Autopilot_MonitorList();
            std::unordered_map<uint32_t, AutopilotMonitorRow> enrolledByLow;
            for (auto const& row : enrolledList)
                enrolledByLow[static_cast<uint32_t>(row.guid)] = row;

            auto ownedBots = AzerothFriendBotAdapter::ListOwnedBots(player);
            size_t count = 0;
            for (auto const& owned : ownedBots)
            {
                Player* bot = sObjectAccessor.FindPlayer(owned.guid);
                if (!CanInspect(player, bot))
                    continue;

                uint32_t const lowGuid = bot->GetObjectGuid().GetCounter();
                auto it = enrolledByLow.find(lowGuid);
                bool const isEnrolled = (it != enrolledByLow.end());
                std::string const tier = isEnrolled ? "enrolled" : "owned";
                std::string const state = !bot->IsAlive() ? "dead" : (bot->IsInCombat() ? "fighting" : "idle");
                std::string const zone = AzerothFriendProgress::ZoneName(bot->GetZoneId());
                std::string const doing = isEnrolled ? it->second.doing : "";

                std::string const botName = SanitizeUTF8(bot->GetName() ? bot->GetName() : "");
                std::string const safeZone = SanitizeUTF8(zone.empty() ? "In World" : zone);
                std::string const safeDoing = SanitizeUTF8(doing);
                Send(player, prefix, SafeFormat("L\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}",
                                               lowGuid, Clean(botName), uint32_t(bot->GetLevel()),
                                               uint32_t(bot->GetClass()),
                                               Utf8Truncate(Clean(safeZone), 48),
                                               tier, state,
                                               Utf8Truncate(Clean(safeDoing), 80)));
                ++count;
            }
            Send(player, prefix, SafeFormat("LZ\t{}", count));
        }
        else if (cmd == "PAGE" && parts.size() >= 3)
        {
            uint32_t guid = 0;
            if (!ParseBotLowGuid(parts[1], guid))
                return;
            std::string const& pageName = parts[2];

            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, guid));
            if (!bot || !bot->IsInWorld())
            {
                Send(player, prefix, SafeFormat("G\t{}", guid));
                return;
            }
            if (!CanInspect(player, bot))
            {
                Send(player, prefix, "M\tCompanion unavailable or not owned by you.");
                return;
            }

            std::vector<std::string> lines;
            std::string denyReason;
            if (pageName == "planner")
            {
                if (!AzerothFriendInspector::BuildPlannerDiagnosticsLines(player, bot, lines, denyReason))
                {
                    Send(player, prefix, SafeFormat("M\t{}", Clean(denyReason.empty() ? "Companion unavailable or not owned by you." : denyReason)));
                    return;
                }
                SendPage(player, prefix, guid, pageName, lines);
                AzerothFriendInspector::BroadcastPlannerDiagnostics(bot, player, denyReason);
                return;
            }
            if (pageName == "gear")
            {
                if (!AzerothFriendInspector::BuildGearLines(player, bot, lines, denyReason))
                {
                    Send(player, prefix, SafeFormat("M\t{}", Clean(denyReason.empty() ? "Companion unavailable or not owned by you." : denyReason)));
                    return;
                }
                SendPage(player, prefix, guid, pageName, lines);
                AzerothFriendInspector::BroadcastGearTelemetry(bot, player, denyReason);
                return;
            }
            if (pageName == "bags")
            {
                uint32 reqPage = 1;
                uint32 reqPageSize = AzerothFriendInspector::kDefaultBagPageSize;
                if (parts.size() >= 4 && !ParseStrictUInt32(parts[3], reqPage))
                    reqPage = 1;
                if (parts.size() >= 5 && !ParseStrictUInt32(parts[4], reqPageSize))
                    reqPageSize = AzerothFriendInspector::kDefaultBagPageSize;
                if (!AzerothFriendInspector::BuildBagPageLines(player, bot, reqPage, reqPageSize, lines, denyReason))
                {
                    Send(player, prefix, SafeFormat("M\t{}", Clean(denyReason.empty() ? "Companion unavailable or not owned by you." : denyReason)));
                    return;
                }
                SendPage(player, prefix, guid, pageName, lines);
                AzerothFriendInspector::BroadcastBagsTelemetry(bot, player, reqPage, reqPageSize, denyReason);
                return;
            }
            if (pageName == "craft")
            {
                if (!AzerothFriendInspector::BuildCraftLines(player, bot, lines, denyReason))
                {
                    Send(player, prefix, SafeFormat("M\t{}", Clean(denyReason.empty() ? "Companion unavailable or not owned by you." : denyReason)));
                    return;
                }
                SendPage(player, prefix, guid, pageName, lines);
                AzerothFriendInspector::BroadcastCraftTelemetry(bot, player, denyReason);
                return;
            }
            if (pageName == "choices")
            {
                if (!AzerothFriendInspector::BuildChoicesLines(player, bot, lines, denyReason))
                {
                    Send(player, prefix, SafeFormat("M\t{}", Clean(denyReason.empty() ? "Companion unavailable or not owned by you." : denyReason)));
                    return;
                }
                SendPage(player, prefix, guid, pageName, lines);
                AzerothFriendInspector::BroadcastChoicesTelemetry(bot, player, denyReason);
                return;
            }

            if (Autopilot_MonitorPage(bot, pageName, lines))
                SendPage(player, prefix, guid, pageName, lines);
            if (pageName == "overview")
            {
                AzerothFriend::EnsureNativeCompanion(player, bot);
                uint64_t const viewerGuid = player->GetObjectGuid().GetCounter();
                auto const now = std::chrono::steady_clock::now();
                bool shouldBroadcast = false;
                {
                    std::lock_guard<std::mutex> lock(g_overviewTelemetryMutex);
                    auto it = g_lastOverviewTelemetry.find(viewerGuid);
                    if (it == g_lastOverviewTelemetry.end() ||
                        it->second.first != guid ||
                        (now - it->second.second) >= std::chrono::seconds(6))
                    {
                        g_lastOverviewTelemetry[viewerGuid] = { guid, now };
                        shouldBroadcast = true;
                    }
                }
                if (shouldBroadcast && sAFEnvironment)
                    sAFEnvironment->BroadcastTelemetry(bot, player);
            }
        }
        else if ((cmd == "DIAG" || cmd == "GEAR" || cmd == "BAGS" || cmd == "CRAFT" || cmd == "CHOICES") && parts.size() >= 2)
        {
            uint32_t guid = 0;
            if (!ParseBotLowGuid(parts[1], guid))
                return;

            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, guid));
            if (!bot || !bot->IsInWorld())
            {
                Send(player, prefix, SafeFormat("G\t{}", guid));
                return;
            }
            if (!CanInspect(player, bot))
            {
                Send(player, prefix, "M\tCompanion unavailable or not owned by you.");
                return;
            }

            std::string denyReason;
            bool ok = false;
            if (cmd == "DIAG")
                ok = AzerothFriendInspector::BroadcastPlannerDiagnostics(bot, player, denyReason);
            else if (cmd == "GEAR")
                ok = AzerothFriendInspector::BroadcastGearTelemetry(bot, player, denyReason);
            else if (cmd == "CRAFT")
                ok = AzerothFriendInspector::BroadcastCraftTelemetry(bot, player, denyReason);
            else if (cmd == "CHOICES")
                ok = AzerothFriendInspector::BroadcastChoicesTelemetry(bot, player, denyReason);
            else
            {
                uint32 reqPage = 1;
                uint32 reqPageSize = AzerothFriendInspector::kDefaultBagPageSize;
                if (parts.size() >= 3 && !ParseStrictUInt32(parts[2], reqPage))
                    reqPage = 1;
                if (parts.size() >= 4 && !ParseStrictUInt32(parts[3], reqPageSize))
                    reqPageSize = AzerothFriendInspector::kDefaultBagPageSize;
                ok = AzerothFriendInspector::BroadcastBagsTelemetry(bot, player, reqPage, reqPageSize, denyReason);
            }
            if (!ok)
                Send(player, prefix, SafeFormat("M\t{}", Clean(denyReason.empty() ? "Companion inspection denied." : denyReason)));
        }
        else if (cmd == "WATCH" && parts.size() >= 2)
        {
            uint32_t guid = 0;
            if (!ParseBotLowGuid(parts[1], guid))
                return;

            if (!player->GetSession() || player->GetSession()->GetSecurity() < SEC_DEVELOPER)
            {
                Send(player, prefix, "W\toff\t0\t-\tDeveloper permissions required for camera watch");
                return;
            }

            if (!player->IsInWorld() || !player->GetMap())
            {
                Send(player, prefix, "W\toff\t0\t-\tPlayer is not in world");
                return;
            }

            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, guid));
            if (!bot || !bot->IsInWorld())
            {
                Send(player, prefix, "W\toff\t0\t-\tBot not found");
                return;
            }

            if (!CanInspect(player, bot))
            {
                Send(player, prefix, "W\toff\t0\t-\tCompanion not owned by you");
                return;
            }

            if (player->GetMap() != bot->GetMap())
            {
                Send(player, prefix, "W\toff\t0\t-\tBot is on another map");
                return;
            }

            player->GetCamera().SetView(bot, true);
            {
                std::lock_guard<std::mutex> lock(g_watchMutex);
                Watch w;
                w.bot = guid;
                g_watches[player->GetObjectGuid().GetCounter()] = w;
                g_hasWatches.store(true, std::memory_order_release);
            }
            std::string const botName = Clean(SanitizeUTF8(bot->GetName() ? bot->GetName() : ""));
            Send(player, prefix, SafeFormat("W\ton\t{}\t{}\tWatching", guid, botName));
        }
        else if (cmd == "UNWATCH")
        {
            ReleaseView(player);
            {
                std::lock_guard<std::mutex> lock(g_watchMutex);
                g_watches.erase(player->GetObjectGuid().GetCounter());
                g_hasWatches.store(!g_watches.empty(), std::memory_order_release);
            }
            Send(player, prefix, "W\toff\t0\t-\tCamera returned");
        }
        else if (cmd == "GOTO" && parts.size() >= 2)
        {
            uint32_t guid = 0;
            if (!ParseBotLowGuid(parts[1], guid))
                return;

            if (!player->GetSession() || player->GetSession()->GetSecurity() < SEC_DEVELOPER)
            {
                Send(player, prefix, "M\tDeveloper permissions required for GOTO");
                return;
            }

            if (!player->IsInWorld())
                return;

            if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, guid)))
            {
                if (!CanInspect(player, bot) || !bot->GetMap())
                {
                    Send(player, prefix, "M\tCompanion not owned by you.");
                    return;
                }
                float const x = bot->GetPositionX();
                float const y = bot->GetPositionY();
                float const z = bot->GetPositionZ();
                float const o = bot->GetOrientation();
                if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(o))
                {
                    Send(player, prefix, "M\tBot coordinates are invalid.");
                    return;
                }
                player->TeleportTo(bot->GetMapId(), x, y, z, o);
                std::string const botName = Clean(SanitizeUTF8(bot->GetName() ? bot->GetName() : ""));
                Send(player, prefix, SafeFormat("M\tTeleported to {}", botName));
            }
        }
        else if (cmd == "CMD" && parts.size() >= 3)
        {
            std::string const& sub = parts[1];
            std::string const& name = parts[2];
            if ((sub == "on" || sub == "off") && !Autopilot_IsActive())
            {
                Send(player, prefix, "M\tAutopilot is disabled on the server.");
                return;
            }
            std::string denyReason;
            if (!AzerothFriendBotAdapter::FindOwnedBotByName(player, name, denyReason))
            {
                Send(player, prefix, SafeFormat("M\t{}", Clean(denyReason.empty() ? "Owned bot not found." : denyReason)));
                return;
            }
            if (!Autopilot_MonitorCommand(player, sub, name))
                Send(player, prefix, "M\tMonitor command rejected; see companion diagnostics.");
            else if (sub == "on" || sub == "off")
                HandleRequest(player, prefix, "LIST");
        }
    }
}

void Monitor_LoadConfig()
{
    g_mc.enable      = AzerothFriendCompat::GetConfigBool("AzerothFriend.Monitor.Enable", true);
    g_mc.minSecurity = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Monitor.MinSecurity", SEC_PLAYER);
}

void Monitor_Update(uint32_t diff)
{
    if (!g_hasWatches.load(std::memory_order_acquire))
    {
        g_watchTimer = 0;
        return;
    }

    g_watchTimer += diff;
    if (g_watchTimer < 1000)
        return;
    g_watchTimer = 0;

    std::vector<std::pair<uint64_t, Watch>> watches;
    {
        std::lock_guard<std::mutex> lock(g_watchMutex);
        if (g_watches.empty())
        {
            g_hasWatches.store(false, std::memory_order_release);
            return;
        }
        watches.assign(g_watches.begin(), g_watches.end());
    }

    std::vector<uint64_t> finished;
    for (auto const& [watcher, w] : watches)
        StepWatch(watcher, w, finished);

    if (!finished.empty())
    {
        std::lock_guard<std::mutex> lock(g_watchMutex);
        for (uint64_t w : finished)
            g_watches.erase(w);
        g_hasWatches.store(!g_watches.empty(), std::memory_order_release);
    }
}

void Monitor_HandleCommand(Player* player, std::string const& payload)
{
    if (!player || !player->GetSession() || !sAzerothFriendConfig || !sAzerothFriendConfig->enable)
        return;

    if (!g_mc.enable || player->GetSession()->GetSecurity() < g_mc.minSecurity)
    {
        Send(player, "AFUI", "H\t0");
        Send(player, "AFUI", "M\tMonitor disabled or insufficient privileges.");
        return;
    }

    HandleRequest(player, "AFUI", payload);
}

void Monitor_SendRoster(Player* player)
{
    Monitor_HandleCommand(player, "LIST");
}

AzerothFriendMonitorScript::AzerothFriendMonitorScript()
    : PlayerScript("AzerothFriendMonitorScript", {
        PLAYERHOOK_ON_ADDON_MESSAGE,
        PLAYERHOOK_ON_LOGOUT,
        PLAYERHOOK_ON_BEFORE_TELEPORT
    })
{
}

bool AzerothFriendMonitorScript::OnAddonMessage(Player* player, std::string const& msg)
{
    if (!player || !player->GetSession() || !sAzerothFriendConfig || !sAzerothFriendConfig->enable)
        return false;

    std::string prefix;
    if (msg.compare(0, 5, "AFUI\t") == 0)
        prefix = "AFUI";
    else if (msg.compare(0, 5, "OAPM\t") == 0)
        prefix = "OAPM";
    else
        return false;

    if (!g_mc.enable || player->GetSession()->GetSecurity() < g_mc.minSecurity)
    {
        Send(player, prefix, "H\t0");
        Send(player, prefix, "M\tMonitor disabled or insufficient privileges.");
        return true;
    }

    HandleRequest(player, prefix, msg.substr(5));
    return true;
}

void AzerothFriendMonitorScript::OnBeforeTeleport(Player* player, uint32 /*mapId*/, float /*x*/, float /*y*/, float /*z*/, float /*orientation*/)
{
    if (!player)
        return;

    uint64_t const guid = player->GetObjectGuid().GetCounter();
    std::lock_guard<std::mutex> lock(g_watchMutex);
    if (g_watches.count(guid))
    {
        ReleaseView(player);
        g_watches.erase(guid);
        g_hasWatches.store(!g_watches.empty(), std::memory_order_release);
    }
}

void AzerothFriendMonitorScript::OnLogout(Player* player)
{
    if (!player)
        return;

    uint64_t const guid = player->GetObjectGuid().GetCounter();
    {
        std::lock_guard<std::mutex> lock(g_overviewTelemetryMutex);
        g_lastOverviewTelemetry.erase(guid);
    }
    std::lock_guard<std::mutex> lock(g_watchMutex);
    g_watches.erase(guid);
    g_hasWatches.store(!g_watches.empty(), std::memory_order_release);
}
