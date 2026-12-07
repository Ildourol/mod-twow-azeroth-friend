#include "AzerothFriendRoute.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendPlayerbot.h"
#include "Maps/Map.h"
#include "Maps/MoveMap.h"
#include "Maps/MoveMapSharedDefines.h"
#include "Maps/PathFinder.h"
#include "Objects/Player.h"

#if HAVE_TORTOISEBOTS
#include "ai/playerbot/TravelNode.h"
#include "ai/playerbot/WorldPosition.h"
#endif

#include <algorithm>
#include <cmath>
#include <mutex>
#include <shared_mutex>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace
{
    struct RouteConfig
    {
        uint32_t queriesPerVisit = 6;
        float    nodeSpacing     = 28.0f;
        float    waterCost       = 20.0f;
    };

    RouteConfig g_rc;

    constexpr float    ARRIVAL       = 6.0f;
    constexpr float    MIN_PROGRESS  = 2.5f;
    constexpr float    LEG_MAX       = 120.0f;
    constexpr float    LEG_MIN       = 6.0f;
    constexpr float    LOOP_RADIUS   = 18.0f;
    constexpr float    TURN_COSINE   = 0.94f;
    constexpr float    NODE_REACHED  = 8.0f;
    constexpr float    TILES_LOADED  = 90.0f;
    constexpr uint32_t MAX_STEP_OFFS = 4;
    constexpr float    HAND_AHEAD    = 55.0f;
    constexpr float    CORRIDOR_MAX  = 250.0f;
    constexpr float    CORRIDOR_MIN  = 40.0f;

    float D2(AutopilotRoutePoint const& a, AutopilotRoutePoint const& b)
    {
        return std::hypot(a.x - b.x, a.y - b.y);
    }

    AutopilotRoutePoint At(Player* bot)
    {
        return { bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ() };
    }

    bool TileLoaded(Map* map, float x, float y)
    {
        if (!map)
            return false;
        MMAP::MMapManager* mmap = MMAP::MMapFactory::createOrGetMMapManager();
        dtNavMesh const* mesh = mmap ? mmap->GetNavMesh(map->GetId()) : nullptr;
        if (!mesh)
            return false;
        float const point[3] = { y, 0.0f, x };
        int tx = -1, ty = -1;
        mesh->calcTileLoc(point, &tx, &ty);
        return tx >= 0 && ty >= 0 && mesh->getTileAt(tx, ty, 0) != nullptr;
    }

    bool SnapToMesh(Map* map, AutopilotRoutePoint& p, float horizontal, float vertical)
    {
        if (!map)
            return false;
        MMAP::MMapManager* mmap = MMAP::MMapFactory::createOrGetMMapManager();
        dtNavMeshQuery const* query = mmap ? mmap->GetNavMeshQuery(map->GetId()) : nullptr;
        if (!query || !TileLoaded(map, p.x, p.y))
            return false;
        dtQueryFilter filter;
        filter.setIncludeFlags(NAV_GROUND | NAV_WATER);
        filter.setExcludeFlags(NAV_MAGMA | NAV_SLIME | NAV_STEEP_SLOPES);
        float const center[3]  = { p.y, p.z, p.x };
        float const extents[3] = { horizontal, vertical, horizontal };
        dtPolyRef ref = 0;
        float nearest[3] = { 0.0f, 0.0f, 0.0f };
        if (dtStatusFailed(query->findNearestPoly(center, extents, &filter, &ref, nearest)) || !ref)
            return false;
        p = { nearest[2], nearest[0], nearest[1] };
        return true;
    }

    AutopilotRoutePoint Reseat(Map* map, AutopilotRoutePoint const& p, float walkingZ)
    {
        if (map)
        {
            float const ground = map->GetHeight(p.x, p.y, walkingZ + 6.0f, true, 80.0f);
            if (ground > INVALID_HEIGHT)
                return { p.x, p.y, ground };
        }
        return { p.x, p.y, walkingZ };
    }

    void RemoveLoops(std::vector<AutopilotRoutePoint>& points)
    {
        for (size_t i = 0; i + 2 < points.size(); ++i)
        {
            for (size_t j = points.size() - 1; j > i + 1; --j)
            {
                if (D2(points[i], points[j]) <= LOOP_RADIUS)
                {
                    points.erase(points.begin() + i + 1, points.begin() + j + 1);
                    break;
                }
            }
        }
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

    void Anchor(Player* bot, AutopilotRoute& r)
    {
        if (!bot)
            return;
        if (D2(r.cursor, r.dest) < 150.0f)
        {
            r.anchorNote = "short walk: no road needed";
            return;
        }

#if HAVE_TORTOISEBOTS
        ai::TravelNodeMap& nodeMap = sTravelNodeMap;
        std::shared_lock<std::shared_timed_mutex> lock(nodeMap.m_nMapMtx, std::try_to_lock);
        if (!lock.owns_lock())
        {
            r.anchorNote = "road network busy";
            return;
        }

        WorldPosition const from(bot);
        WorldPosition const to(r.map, r.dest.x, r.dest.y, r.dest.z, 0.0f);
        std::vector<ai::TravelNode*> starts = nodeMap.getNodes(from, 600.0f);
        std::vector<ai::TravelNode*> ends   = nodeMap.getNodes(to, 600.0f);
        if (starts.empty() || ends.empty())
        {
            r.anchorNote = starts.empty() ? "no road node within 600 yd of the bot"
                                          : "no road node within 600 yd of the destination";
            return;
        }
        if (starts.size() > 3) starts.resize(3);
        if (ends.size() > 3)   ends.resize(3);

        std::vector<ai::TravelNode*> nodes;
        for (ai::TravelNode* s : starts)
        {
            for (ai::TravelNode* e : ends)
            {
                if (s == e)
                    continue;
                ai::TravelNodeRoute found = nodeMap.getRoute(s, e, nullptr);
                if (!found.isEmpty())
                {
                    nodes = found.getNodes();
                    break;
                }
            }
            if (!nodes.empty())
                break;
        }
        if (nodes.size() < 2)
        {
            r.anchorNote = "no road route between the nearest nodes";
            return;
        }

        std::vector<AutopilotRoutePoint> points;
        auto keep = [&](WorldPosition const& w)
        {
            AutopilotRoutePoint const q{ w.getX(), w.getY(), w.getZ() };
            if (points.empty() || D2(points.back(), q) >= 120.0f)
                points.push_back(q);
        };

        for (size_t i = 0; i + 1 < nodes.size(); ++i)
        {
            if (nodes[i]->getMapId() != r.map || nodes[i + 1]->getMapId() != r.map)
                break;
            auto* links = nodes[i]->getLinks();
            auto link = links ? links->find(nodes[i + 1]) : links->end();
            if (!links || link == links->end() || link->second->getPathType() != TravelNodePathType::walk)
                break;
            keep(*nodes[i]->getPosition());
            for (WorldPosition const& w : link->second->getPath())
                keep(w);
            if (i + 2 == nodes.size())
                keep(*nodes.back()->getPosition());
        }
        if (points.size() < 2)
        {
            r.anchorNote = "the road route is not a walk from here";
            return;
        }
        r.anchorNote = "following the road: " + std::to_string(nodes.size()) + " nodes";
        r.anchors = std::move(points);
        r.anchor  = 0;
#else
        r.anchorNote = "road network unavailable";
#endif
    }

    enum class Step { Progress, Exhausted, Done, Fail };

    bool StepOff(Player* bot, AutopilotRoute& r)
    {
        if (!bot || r.stepOffs >= MAX_STEP_OFFS)
            return false;
        Map* map = bot->GetMap();
        if (!map)
            return false;

        for (float radius : { 4.0f, 7.0f })
        {
            for (int i = 0; i < 8; ++i)
            {
                float const angle = static_cast<float>(i) * static_cast<float>(M_PI) / 4.0f;
                AutopilotRoutePoint const c = Reseat(map, { r.cursor.x + std::cos(angle) * radius,
                                                            r.cursor.y + std::sin(angle) * radius, r.cursor.z },
                                                     r.cursor.z);
                if (std::fabs(c.z - r.cursor.z) > 3.0f ||
                    !map->isInLineOfSight(r.cursor.x, r.cursor.y, r.cursor.z + 2.0f, c.x, c.y, c.z + 2.0f, true))
                    continue;

                ++r.queries;
                PathFinder probe(bot);
                AzerothFriendRoute::Filter(bot, probe);
                probe.calculate(G3D::Vector3(c.x, c.y, c.z), G3D::Vector3(c.x + 2.0f, c.y, c.z), false);
                if (probe.getPathType() & (PATHFIND_NOT_USING_PATH | PATHFIND_NOPATH))
                    continue;

                ++r.stepOffs;
                r.nodes.push_back(c);
                r.lastKept      = c;
                r.haveHeading   = false;
                r.cursor        = c;
                r.retryCorridor = true;
                return true;
            }
        }
        return false;
    }

    Step CorridorLeg(Player* bot, AutopilotRoute& r)
    {
        if (!bot || !bot->GetMap())
        {
            r.why = "bot has no map";
            return Step::Fail;
        }

        ++r.queries;
        PathFinder generator(bot);
        generator.setUseStrightPath(true);
        AzerothFriendRoute::Filter(bot, generator);

        r.corridor.clear();
        r.corner = 0;

        while (r.anchor < r.anchors.size() &&
               (D2(r.cursor, r.anchors[r.anchor]) < 25.0f ||
                (r.anchor + 1 < r.anchors.size() &&
                 D2(r.cursor, r.anchors[r.anchor + 1]) < D2(r.cursor, r.anchors[r.anchor]))))
            ++r.anchor;

        bool const viaAnchor = r.anchor < r.anchors.size();
        AutopilotRoutePoint const goal = viaAnchor ? r.anchors[r.anchor] : r.dest;
        r.goal      = goal;
        r.goalIsEnd = !viaAnchor;

        AutopilotRoutePoint target = goal;
        float const toGoal = D2(r.cursor, goal);
        r.corridorToDest = !viaAnchor && toGoal <= r.corridorReach;
        if (toGoal > r.corridorReach && toGoal > 0.01f)
        {
            float const t = r.corridorReach / toGoal;
            target = Reseat(bot->GetMap(), { r.cursor.x + (goal.x - r.cursor.x) * t,
                                             r.cursor.y + (goal.y - r.cursor.y) * t, r.cursor.z }, r.cursor.z);
        }

        SnapToMesh(bot->GetMap(), target, 20.0f, 30.0f);

        if (!generator.calculate(G3D::Vector3(r.cursor.x, r.cursor.y, r.cursor.z),
                                 G3D::Vector3(target.x, target.y, target.z), false))
        {
            r.why = "invalid coordinates";
            return Step::Fail;
        }

        PathType const type = generator.getPathType();
        if (type & PATHFIND_NOT_USING_PATH)
        {
            PathFinder probe(bot);
            probe.calculate(G3D::Vector3(r.cursor.x, r.cursor.y, r.cursor.z),
                            G3D::Vector3(r.cursor.x + 2.0f, r.cursor.y, r.cursor.z), false);
            ++r.queries;
            if (probe.getPathType() & PATHFIND_NOT_USING_PATH)
            {
                r.why = "no navmesh for this map";
                return Step::Fail;
            }

            if (r.corridorReach > CORRIDOR_MIN)
            {
                r.corridorReach = std::max(CORRIDOR_MIN, r.corridorReach * 0.5f);
                return Step::Progress;
            }
            if (D2(At(bot), r.cursor) >= TILES_LOADED)
            {
                r.waiting = true;
                return Step::Done;
            }
            r.why = "navmesh tile not loaded";
            return Step::Fail;
        }
        if (type & PATHFIND_NOPATH)
        {
            if (StepOff(bot, r))
                return Step::Progress;
            r.why = "no path from current position";
            return Step::Fail;
        }

        Movement::PointsArray const& points = generator.getPath();
        if (points.size() < 2)
            return Step::Exhausted;

        for (size_t i = 1; i < points.size(); ++i)
        {
            G3D::Vector3 const& p = points[i];
            r.corridor.push_back({ p.x, p.y, p.z });
        }
        RemoveLoops(r.corridor);
        r.legStart      = r.cursor;
        r.legOpen       = true;
        r.reach         = LEG_MAX;
        r.corridorReach = CORRIDOR_MAX;
        return Step::Progress;
    }

    Step SmoothLeg(Player* bot, AutopilotRoute& r)
    {
        if (!bot || !bot->GetMap())
        {
            r.why = "bot has no map";
            return Step::Fail;
        }
        if (r.corner >= r.corridor.size())
            return Step::Exhausted;

        AutopilotRoutePoint const& corner = r.corridor[r.corner];
        float const toCorner = D2(r.cursor, corner);
        if (toCorner <= ARRIVAL)
        {
            ++r.corner;
            r.reach = LEG_MAX;
            return Step::Progress;
        }

        float const reach = r.reach > 0.0f ? r.reach : LEG_MAX;
        float const step  = std::min(reach, toCorner);
        AutopilotRoutePoint aim = corner;
        if (step < toCorner && toCorner > 0.01f)
        {
            float const t = step / toCorner;
            aim = { r.cursor.x + (corner.x - r.cursor.x) * t,
                    r.cursor.y + (corner.y - r.cursor.y) * t,
                    r.cursor.z + (corner.z - r.cursor.z) * t };
        }
        aim = Reseat(bot->GetMap(), aim, r.cursor.z);

        ++r.queries;
        PathFinder generator(bot);
        AzerothFriendRoute::Filter(bot, generator);
        if (!generator.calculate(G3D::Vector3(r.cursor.x, r.cursor.y, r.cursor.z),
                                 G3D::Vector3(aim.x, aim.y, aim.z), false))
        {
            r.why = "cannot compute walk path";
            return Step::Fail;
        }

        PathType const type = generator.getPathType();
        if ((type & (PATHFIND_NOT_USING_PATH | PATHFIND_NOPATH)) ||
            ((type & PATHFIND_INCOMPLETE) && generator.getPath().size() < 2))
        {
            if (step > LEG_MIN * 2.0f)
            {
                r.reach = step * 0.5f;
                return Step::Progress;
            }
            if (StepOff(bot, r))
                return Step::Progress;
            r.why = "path blocked or terrain steep";
            return Step::Fail;
        }

        Movement::PointsArray const& points = generator.getPath();
        if (points.size() < 2)
        {
            if (step > LEG_MIN * 2.0f)
            {
                r.reach = step * 0.5f;
                return Step::Progress;
            }
            return Step::Exhausted;
        }

        G3D::Vector3 const& end = points.back();
        AutopilotRoutePoint const reached{ end.x, end.y, end.z };
        if (D2(r.cursor, reached) < MIN_PROGRESS)
        {
            if (step > LEG_MIN * 2.0f)
            {
                r.reach = step * 0.5f;
                return Step::Progress;
            }
            return Step::Exhausted;
        }

        for (size_t i = 1; i < points.size(); ++i)
            AddDense(r, { points[i].x, points[i].y, points[i].z });

        r.cursor = reached;
        if (D2(r.cursor, corner) <= ARRIVAL)
        {
            ++r.corner;
            r.reach = LEG_MAX;
        }
        else
        {
            r.reach = std::min(LEG_MAX, step * 1.5f);
        }

        if (r.corridorToDest && D2(r.cursor, r.dest) <= ARRIVAL)
        {
            if (D2(r.lastKept, r.dest) > 1.0f)
                r.nodes.push_back(r.dest);
            r.complete = true;
            return Step::Done;
        }
        return Step::Progress;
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

    void Filter(Player* /*bot*/, PathFinder& generator)
    {
        generator.ExcludeSteepSlopes();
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
                if (!map->GetTerrain() || !map->GetTerrain()->IsInWater(points[i].x, points[i].y, points[i].z))
                    return false;
            }
        }
        return true;
    }

    bool WalkableNear(Player* bot, float x, float y, AutopilotRoutePoint& out)
    {
        if (!bot || !bot->GetMap())
            return false;
        AutopilotRoutePoint p{ x, y, bot->GetPositionZ() };
        if (SnapToMesh(bot->GetMap(), p, 15.0f, 25.0f))
        {
            out = p;
            return true;
        }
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
        route.reach = LEG_MAX;
        if (bot)
        {
            route.cursor = At(bot);
            route.lastKept = route.cursor;
            Anchor(bot, route);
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
        while (spent < g_rc.queriesPerVisit && !route.complete && !route.failed && !route.waiting)
        {
            if (route.retryCorridor || !route.legOpen || route.corner >= route.corridor.size())
            {
                route.retryCorridor = false;
                Step const s = CorridorLeg(bot, route);
                ++spent;
                if (s == Step::Fail)
                {
                    route.failed = true;
                    return;
                }
                if (s == Step::Done)
                    return;
                continue;
            }

            Step const s = SmoothLeg(bot, route);
            ++spent;
            if (s == Step::Fail)
            {
                route.failed = true;
                return;
            }
            if (s == Step::Done)
                return;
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
