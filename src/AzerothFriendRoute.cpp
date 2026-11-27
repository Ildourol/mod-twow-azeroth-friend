#include "AzerothFriendRoute.h"
#include "AzerothFriendCompat.h"
#include "Maps/Map.h"
#include "Maps/PathFinder.h"
#include "Objects/Player.h"

#include <algorithm>
#include <cmath>

namespace
{
    struct RouteConfig
    {
        uint32_t queriesPerVisit = 6;
        float    nodeSpacing     = 28.0f;
        float    waterCost       = 20.0f;
    };

    RouteConfig g_rc;

    constexpr float ARRIVAL      = 6.0f;
    constexpr float MIN_PROGRESS = 2.5f;
    constexpr float LEG_MAX      = 120.0f;
    constexpr float LEG_MIN      = 6.0f;
    constexpr float TURN_COSINE  = 0.94f;
    constexpr float NODE_REACHED = 8.0f;
    constexpr float HAND_AHEAD   = 55.0f;

    float D2(AutopilotRoutePoint const& a, AutopilotRoutePoint const& b)
    {
        return std::hypot(a.x - b.x, a.y - b.y);
    }

    AutopilotRoutePoint At(Player* bot)
    {
        return { bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ() };
    }

    void AddDense(AutopilotRoute& r, AutopilotRoutePoint const& p)
    {
        float const travelled = D2(r.lastKept, p);
        if (travelled < 0.01f)
            return;

        float const fx = (p.x - r.lastKept.x) / travelled;
        float const fy = (p.y - r.lastKept.y) / travelled;
        bool const turned = r.haveHeading && (fx * r.headingX + fy * r.headingY) < TURN_COSINE;

        if (travelled >= g_rc.nodeSpacing || (turned && travelled >= 8.0f))
        {
            r.nodes.push_back(p);
            r.lastKept    = p;
            r.headingX    = fx;
            r.headingY    = fy;
            r.haveHeading = true;
        }
    }
}

namespace AzerothFriendRoute
{
    void LoadConfig()
    {
        g_rc.queriesPerVisit = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Autopilot.Route.QueriesPerVisit", 6);
        g_rc.nodeSpacing     = AzerothFriendCompat::GetConfigFloat("AzerothFriend.Autopilot.Route.NodeSpacing", 28.0f);
        g_rc.waterCost       = AzerothFriendCompat::GetConfigFloat("AzerothFriend.Autopilot.Route.WaterCost", 20.0f);
    }

    void Filter(Player* /*bot*/, PathFinder& /*generator*/)
    {
        // PathFinder in tortoise-wow uses default terrain/poly filter configuration.
    }

    bool ClimbsOnlyWhereWet(Player* bot, Movement::PointsArray const& points)
    {
        if (!bot || !bot->GetMap())
            return false;
        Map* map = bot->GetMap();
        for (size_t i = 1; i < points.size(); ++i)
        {
            float const dz = std::fabs(points[i].z - points[i - 1].z);
            float const dxy = std::hypot(points[i].x - points[i - 1].x, points[i].y - points[i - 1].y);
            if (dxy > 0.1f && dz / dxy > 0.8f)
            {
                if (!map || !map->GetTerrain() || !map->GetTerrain()->IsInWater(points[i].x, points[i].y, points[i].z))
                    return false;
            }
        }
        return true;
    }

    bool WalkableNear(Player* bot, float x, float y, AutopilotRoutePoint& out)
    {
        if (!bot || !bot->GetMap())
            return false;
        float const z = bot->GetMap()->GetHeight(x, y, bot->GetPositionZ() + 6.0f, true);
        if (z <= INVALID_HEIGHT)
            return false;
        out = { x, y, z };
        return true;
    }

    void Begin(Player* bot, uint32_t map, float x, float y, float z, AutopilotRoute& route)
    {
        route = AutopilotRoute();
        route.map = map;
        route.dest = { x, y, z };
        if (bot)
        {
            route.cursor = At(bot);
            route.lastKept = route.cursor;
        }
    }

    void Rebuild(Player* bot, AutopilotRoute& route)
    {
        uint32_t const prevRebuilds = route.rebuilds;
        AutopilotRoutePoint const dest = route.dest;
        uint32_t const map = route.map;
        Begin(bot, map, dest.x, dest.y, dest.z, route);
        route.rebuilds = prevRebuilds + 1;
    }

    void Extend(Player* bot, AutopilotRoute& route)
    {
        if (!bot || route.complete || route.failed)
            return;

        route.waiting = false;
        uint32_t spent = 0;
        while (spent < g_rc.queriesPerVisit && !route.complete && !route.failed)
        {
            ++spent;
            ++route.queries;

            float const toDest = D2(route.cursor, route.dest);
            if (toDest <= ARRIVAL)
            {
                route.nodes.push_back(route.dest);
                route.complete = true;
                return;
            }

            float const step = std::min(LEG_MAX, toDest);
            float const t = step / toDest;
            AutopilotRoutePoint aim{
                route.cursor.x + (route.dest.x - route.cursor.x) * t,
                route.cursor.y + (route.dest.y - route.cursor.y) * t,
                route.cursor.z + (route.dest.z - route.cursor.z) * t
            };

            PathFinder path(bot);
            Filter(bot, path);
            if (!path.calculate(aim.x, aim.y, aim.z, false) ||
                (path.getPathType() & (PATHFIND_NOPATH | PATHFIND_NOT_USING_PATH)) ||
                path.getPath().size() < 2)
            {
                if (step > LEG_MIN * 2.0f)
                {
                    route.reach = step * 0.5f;
                    continue;
                }
                route.failed = true;
                route.why = "no path";
                return;
            }

            Movement::PointsArray const& pts = path.getPath();
            AutopilotRoutePoint const reached{ pts.back().x, pts.back().y, pts.back().z };
            if (D2(route.cursor, reached) < MIN_PROGRESS)
            {
                route.failed = true;
                route.why = "stalled";
                return;
            }

            for (size_t i = 1; i < pts.size(); ++i)
                AddDense(route, { pts[i].x, pts[i].y, pts[i].z });

            route.cursor = reached;
            if (D2(route.cursor, route.dest) <= ARRIVAL)
            {
                if (D2(route.lastKept, route.dest) > 1.0f)
                    route.nodes.push_back(route.dest);
                route.complete = true;
                return;
            }
        }
    }

    bool Next(Player* bot, AutopilotRoute& route, AutopilotRoutePoint& out, size_t& index)
    {
        if (!bot || route.nodes.empty())
            return false;

        AutopilotRoutePoint const me = At(bot);
        while (route.next < route.nodes.size() && D2(me, route.nodes[route.next]) <= NODE_REACHED)
            ++route.next;

        if (route.next >= route.nodes.size())
            return false;

        size_t pick = route.next;
        for (size_t i = route.next + 1; i < route.nodes.size(); ++i)
        {
            if (D2(me, route.nodes[i]) <= HAND_AHEAD)
                pick = i;
            else
                break;
        }

        out = route.nodes[pick];
        index = pick;
        return true;
    }
}
