#include "AzerothFriendMonitor.h"
#include "AzerothFriendAutopilot.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendUtilities.h"
#include "Camera.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "WorldSession.h"
#include <algorithm>
#include <ctime>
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
    uint32_t                            g_watchTimer = 0;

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
        for (std::string const& raw : lines)
        {
            std::string const line = Clean(raw);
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
            auto list = Autopilot_MonitorList();
            size_t count = 0;
            for (auto const& row : list)
            {
                Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, static_cast<uint32>(row.guid)));
                if (!CanInspect(player, bot))
                    continue;
                Send(player, prefix, SafeFormat("L\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}",
                                               row.guid, Clean(row.name), uint32_t(row.level), uint32_t(row.cls),
                                               Utf8Truncate(Clean(row.zone), 48), Clean(row.tier), Clean(row.state),
                                               Utf8Truncate(Clean(row.doing), 80)));
                ++count;
            }
            Send(player, prefix, SafeFormat("LZ\t{}", count));
        }
        else if (cmd == "PAGE" && parts.size() >= 3)
        {
            uint64_t guid = 0;
            try { guid = std::stoull(parts[1]); } catch (...) { return; }
            std::string const& pageName = parts[2];

            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, static_cast<uint32>(guid)));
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
            if (Autopilot_MonitorPage(bot, pageName, lines))
                SendPage(player, prefix, guid, pageName, lines);
            if (pageName == "overview")
                AzerothFriendEnvironment::instance()->BroadcastTelemetry(bot, player);
        }
        else if (cmd == "WATCH" && parts.size() >= 2)
        {
            uint64_t guid = 0;
            try { guid = std::stoull(parts[1]); } catch (...) { return; }

            if (player->GetSession()->GetSecurity() < SEC_DEVELOPER)
            {
                Send(player, prefix, "W\toff\t0\t-\tDeveloper permissions required for camera watch");
                return;
            }

            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, static_cast<uint32>(guid)));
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
            }
            Send(player, prefix, SafeFormat("W\ton\t{}\t{}\tWatching", guid, bot->GetName()));
        }
        else if (cmd == "UNWATCH")
        {
            ReleaseView(player);
            {
                std::lock_guard<std::mutex> lock(g_watchMutex);
                g_watches.erase(player->GetObjectGuid().GetCounter());
            }
            Send(player, prefix, "W\toff\t0\t-\tCamera returned");
        }
        else if (cmd == "GOTO" && parts.size() >= 2)
        {
            uint64_t guid = 0;
            try { guid = std::stoull(parts[1]); } catch (...) { return; }

            if (player->GetSession()->GetSecurity() < SEC_DEVELOPER)
            {
                Send(player, prefix, "M\tDeveloper permissions required for GOTO");
                return;
            }

            if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, static_cast<uint32>(guid))))
            {
                if (!CanInspect(player, bot))
                {
                    Send(player, prefix, "M\tCompanion not owned by you.");
                    return;
                }
                player->TeleportTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetOrientation());
                Send(player, prefix, SafeFormat("M\tTeleported to {}", bot->GetName()));
            }
        }
        else if (cmd == "CMD" && parts.size() >= 3)
        {
            std::string const& sub = parts[1];
            std::string const& name = parts[2];
            if (!Autopilot_MonitorCommand(player, sub, name))
                Send(player, prefix, "M\tMonitor command rejected; see companion diagnostics.");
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
    g_watchTimer += diff;
    if (g_watchTimer < 1000)
        return;
    g_watchTimer = 0;

    std::vector<std::pair<uint64_t, Watch>> watches;
    {
        std::lock_guard<std::mutex> lock(g_watchMutex);
        if (g_watches.empty())
            return;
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
    }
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
    if (!player || !player->GetSession() || !sAzerothFriendConfig->enable)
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
    }
}

void AzerothFriendMonitorScript::OnLogout(Player* player)
{
    if (!player)
        return;

    uint64_t const guid = player->GetObjectGuid().GetCounter();
    std::lock_guard<std::mutex> lock(g_watchMutex);
    g_watches.erase(guid);
}
