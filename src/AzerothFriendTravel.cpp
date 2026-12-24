#include "AzerothFriendTravel.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendMovement.h"
#include "AzerothFriendRoute.h"
#include "AzerothFriendStrategy.h"
#include "Database/DBCStores.h"
#include "Database/DBCStructure.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "ObjectMgr.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include "Objects/Player.h"
#include "SharedDefines.h"
#include "Transports/Transport.h"
#include "vmap/GameObjectModel.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <deque>
#include <unordered_map>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace
{
    struct TravelConfig
    {
        bool     flights           = true;
        float    flightMinYards    = 700.0f;
        uint32_t boatWaitMin       = 20;
        uint32_t rideMaxMin        = 40;
        uint32_t stuckSeconds      = 45;
        uint32_t legTimeoutSeconds = 180;
    };
    constexpr uint32_t kMaxPlans = 8;
    TravelConfig g_tc;

    constexpr float kDirectWalk = 60.0f;
    constexpr float kDocked     = 40.0f;
    constexpr float kTouch      = 4.0f;

    struct Dock
    {
        uint32_t map = 0;
        float    x = 0.0f, y = 0.0f, z = 0.0f;
        float    lx = 0.0f, ly = 0.0f, lz = 0.0f;
        bool     hasLand = false;
        uint32_t allianceOnly = 0;
        uint32_t hordeOnly    = 0;
    };

    enum class CrossKind : uint8_t { Transport, Trigger, Portal };

    struct Crossing
    {
        CrossKind            kind  = CrossKind::Transport;
        uint32_t             entry = 0;
        std::string          name;
        size_t               from = 0, to = 0;
        AutopilotTravelPoint enter;
        AutopilotTravelPoint exit;
        bool                 alliance = true, horde = true;

        uint32_t FromMap() const;
        uint32_t ToMap() const;
    };

    std::vector<Dock>     g_docks;
    std::vector<Crossing> g_crossings;

    uint32_t Crossing::FromMap() const { return kind == CrossKind::Transport ? g_docks[from].map : enter.map; }
    uint32_t Crossing::ToMap() const   { return kind == CrossKind::Transport ? g_docks[to].map : exit.map; }

    bool IsContinent(uint32_t map) { return map == 0 || map == 1 || map == 530 || map == 571; }

    float Dist2D(float ax, float ay, float bx, float by) { return std::hypot(ax - bx, ay - by); }

    bool DockOk(Dock const& d, Team team)
    {
        if (!d.hasLand)
            return false;
        return team == ALLIANCE ? !(d.hordeOnly && !d.allianceOnly) : !(d.allianceOnly && !d.hordeOnly);
    }

    bool Usable(Crossing const& c, Team team)
    {
        if (c.kind == CrossKind::Transport)
            return DockOk(g_docks[c.from], team) && DockOk(g_docks[c.to], team);
        return team == ALLIANCE ? c.alliance : c.horde;
    }

    size_t AddDock(uint32_t map, float x, float y, float z, float landZOffset)
    {
        for (size_t i = 0; i < g_docks.size(); ++i)
        {
            if (g_docks[i].map == map && Dist2D(g_docks[i].x, g_docks[i].y, x, y) < 30.0f)
                return i;
        }
        Dock d;
        d.map     = map;
        d.x       = x;
        d.y       = y;
        d.z       = z;
        d.lx      = x;
        d.ly      = y;
        d.lz      = z + landZOffset;
        d.hasLand = true;
        g_docks.push_back(d);
        return g_docks.size() - 1;
    }

    AutopilotTravelPoint StartPoint(Crossing const& c)
    {
        if (c.kind == CrossKind::Transport)
        {
            Dock const& d = g_docks[c.from];
            return { d.map, d.lx, d.ly, d.lz };
        }
        return c.enter;
    }

    std::unordered_map<uint32_t, int> HopsTo(uint32_t target, Team team)
    {
        std::unordered_map<uint32_t, int> dist;
        dist[target] = 0;
        std::deque<uint32_t> queue{ target };
        while (!queue.empty())
        {
            uint32_t const map = queue.front();
            queue.pop_front();
            for (Crossing const& c : g_crossings)
            {
                if (c.ToMap() != map || dist.count(c.FromMap()) || !Usable(c, team))
                    continue;
                dist[c.FromMap()] = dist[map] + 1;
                queue.push_back(c.FromMap());
            }
        }
        return dist;
    }

    Crossing const* FirstHop(Player* bot, uint32_t targetMap, std::vector<size_t> const& avoid)
    {
        std::unordered_map<uint32_t, int> const hops = HopsTo(targetMap, bot->GetTeam());
        auto it = hops.find(bot->GetMapId());
        if (it == hops.end())
            return nullptr;

        int const targetDist = it->second;
        Crossing const* best = nullptr;
        float bestDist = 0.0f;
        for (size_t i = 0; i < g_crossings.size(); ++i)
        {
            Crossing const& c = g_crossings[i];
            if (c.FromMap() != bot->GetMapId() || !Usable(c, bot->GetTeam()))
                continue;
            if (std::find(avoid.begin(), avoid.end(), i) != avoid.end())
                continue;

            auto next = hops.find(c.ToMap());
            if (next == hops.end() || next->second >= targetDist)
                continue;

            AutopilotTravelPoint const s = StartPoint(c);
            float const d = Dist2D(bot->GetPositionX(), bot->GetPositionY(), s.x, s.y);
            if (!best || d < bestDist)
            {
                best     = &c;
                bestDist = d;
            }
        }
        return best;
    }

    GenericTransport* StandingOn(Player* bot, uint32_t entry)
    {
        if (!bot)
            return nullptr;
        GenericTransport* t = bot->GetTransport();
        return (t && t->GetEntry() == entry) ? t : nullptr;
    }

    GenericTransport* FindTransportOnMap(uint32_t mapId, uint32_t entry)
    {
        HashMapHolder<ShipTransport>::ReadGuard guard(HashMapHolder<ShipTransport>::GetLock());
        for (auto const& kv : HashMapHolder<ShipTransport>::GetContainer())
        {
            GenericTransport* t = kv.second;
            if (t && t->GetMapId() == mapId && t->GetEntry() == entry)
                return t;
        }
        return nullptr;
    }

    bool DockedAt(AutopilotTrip& trip, GenericTransport* t, AutopilotTravelPoint const& stop, uint32_t now)
    {
        if (!t || t->GetMapId() != stop.map ||
            Dist2D(t->GetPositionX(), t->GetPositionY(), stop.x, stop.y) > kDocked)
        {
            trip.tSampleAt = 0;
            return false;
        }

        float const x = t->GetPositionX();
        float const y = t->GetPositionY();
        bool const still = trip.tSampleAt && now > trip.tSampleAt && Dist2D(x, y, trip.tx, trip.ty) < 0.5f;
        if (!trip.tSampleAt || now > trip.tSampleAt)
        {
            trip.tx        = x;
            trip.ty        = y;
            trip.tSampleAt = now;
        }
        return still;
    }

    bool Deck(Player* bot, GenericTransport* t, float boardZ, AutopilotTravelPoint& out)
    {
        if (!bot || !t || !t->m_model)
            return false;

        float const top    = t->GetPositionZ() + 40.0f;
        float const bottom = t->GetPositionZ() - 20.0f;

        bool  found     = false;
        float bestScore = 0.0f;
        for (float r : { 0.0f, 3.0f, 6.0f, 9.0f, 12.0f, 16.0f })
        {
            for (int k = 0; k < (r == 0.0f ? 1 : 8); ++k)
            {
                float const a = static_cast<float>(k) * static_cast<float>(M_PI) / 4.0f;
                float const x = t->GetPositionX() + r * std::cos(a);
                float const y = t->GetPositionY() + r * std::sin(a);

                float from  = top;
                float above = FLT_MAX;
                for (int layer = 0; layer < 8 && from > bottom; ++layer)
                {
                    float dist = from - bottom;
                    G3D::Ray const ray(G3D::Vector3(x, y, from), G3D::Vector3(0.0f, 0.0f, -1.0f));
                    if (!t->m_model->intersectRay(ray, dist, false, false))
                        break;
                    float const z = from - dist;
                    float const headroom = above - z;
                    above = z;
                    from  = z - 0.5f;

                    if (headroom < 2.2f || std::fabs(z - boardZ) > 8.0f)
                        continue;

                    float const score = std::fabs(z - boardZ) * 10.0f + Dist2D(bot->GetPositionX(), bot->GetPositionY(), x, y);
                    if (!found || score < bestScore)
                    {
                        out       = { t->GetMapId(), x, y, z + 0.5f };
                        bestScore = score;
                        found     = true;
                    }
                }
            }
        }
        return found;
    }

    std::string MapName(uint32_t map)
    {
        if (MapEntry const* m = sMapStorage.LookupEntry<MapEntry>(map))
        {
            if (m->name && m->name[0])
                return m->name;
        }
        return std::to_string(map);
    }

    std::string TaxiNodeName(uint32_t node)
    {
        if (TaxiNodesEntry const* n = sObjectMgr.GetTaxiNodeEntry(node))
        {
            if (!n->name[0].empty())
                return n->name[0];
        }
        return "?";
    }

    float DistTo(Player* bot, AutopilotTravelPoint const& p)
    {
        return (bot && bot->GetMapId() == p.map) ? Dist2D(bot->GetPositionX(), bot->GetPositionY(), p.x, p.y) : FLT_MAX;
    }

    void ResetLeg(AutopilotTrip& trip, uint32_t now)
    {
        trip.legStartedAt = now;
        trip.routed       = false;
        trip.route        = AutopilotRoute();
        trip.issued       = SIZE_MAX;
        trip.best         = FLT_MAX;
        trip.lastReached  = 0;
        trip.bestAt       = now;
        trip.tookOff      = false;
        trip.boarded      = false;
        trip.stepping     = false;
        trip.deckProbed   = false;
        trip.deckFound    = false;
        trip.tSampleAt    = 0;
    }

    bool KnowsNode(Player* bot, uint32_t node)
    {
        return bot && (bot->IsTaxiCheater() || bot->GetTaxi().IsTaximaskNodeKnown(node));
    }

    Creature* FindNearbyCreatureByFlagOrEntry(Player* bot, uint32_t npcFlag, uint32_t entry, float range)
    {
        if (!bot || !bot->GetMap())
            return nullptr;
        struct Check
        {
            Player const* bot;
            float range;
            bool operator()(Creature* c) const
            {
                return c && c->IsAlive() && c->GetInstanceId() == bot->GetInstanceId() && bot->IsWithinDistInMap(c, range);
            }
        };
        std::list<Creature*> list;
        Check check{ bot, range };
        MaNGOS::CreatureListSearcher<Check> searcher(list, check);
        Cell::VisitGridObjects(bot, searcher, range);

        Creature* best = nullptr;
        float bestDist = range + 1.0f;
        for (Creature* c : list)
        {
            if (npcFlag != 0 && !c->HasFlag(UNIT_NPC_FLAGS, npcFlag))
                continue;
            if (entry != 0 && c->GetEntry() != entry)
                continue;
            float const d = bot->GetDistance(c);
            if (d < bestDist)
            {
                bestDist = d;
                best     = c;
            }
        }
        return best;
    }

    GameObject* FindNearbyGameObjectByEntry(Player* bot, uint32_t entry, float range)
    {
        if (!bot || !bot->GetMap() || entry == 0)
            return nullptr;
        struct Check
        {
            Player const* bot;
            uint32_t entry;
            float range;
            bool operator()(GameObject* go) const
            {
                return go && go->GetEntry() == entry && go->GetInstanceId() == bot->GetInstanceId() &&
                       bot->IsWithinDistInMap(go, range);
            }
        };
        std::list<GameObject*> list;
        Check check{ bot, entry, range };
        MaNGOS::GameObjectListSearcher<Check> searcher(list, check);
        Cell::VisitGridObjects(bot, searcher, range);

        GameObject* best = nullptr;
        float bestDist = range + 1.0f;
        for (GameObject* go : list)
        {
            float const d = bot->GetDistance(go);
            if (d < bestDist)
            {
                bestDist = d;
                best     = go;
            }
        }
        return best;
    }

    bool PlanFlight(Player* bot, AutopilotTravelPoint const& dest, AutopilotLeg& walk, AutopilotLeg& fly)
    {
        if (!bot || bot->GetMapId() != dest.map)
            return false;

        uint32_t const startNode = sObjectMgr.GetNearestTaxiNode(
            bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetMapId(), bot->GetTeam());
        if (!startNode || !KnowsNode(bot, startNode))
            return false;

        TaxiNodesEntry const* startEntry = sObjectMgr.GetTaxiNodeEntry(startNode);
        if (!startEntry || startEntry->map_id != bot->GetMapId())
            return false;

        float const total = DistTo(bot, dest);
        float const toFm  = Dist2D(bot->GetPositionX(), bot->GetPositionY(), startEntry->x, startEntry->y);

        uint32_t bestNode = 0;
        float    bestDist = 0.0f;
        uint32_t const maxNode = sObjectMgr.GetMaxTaxiNodeId();
        for (uint32_t i = 1; i < maxNode; ++i)
        {
            TaxiNodesEntry const* n = sObjectMgr.GetTaxiNodeEntry(i);
            if (!n || n->map_id != dest.map || !KnowsNode(bot, n->ID))
                continue;
            if (sObjectMgr.GetTaxiMountDisplayId(n->ID, bot->GetTeam()) == 0)
                continue;
            float const d = Dist2D(n->x, n->y, dest.x, dest.y);
            if (!bestNode || d < bestDist)
            {
                bestNode = n->ID;
                bestDist = d;
            }
        }

        if (!bestNode || bestNode == startNode || toFm + bestDist > total * 0.6f)
            return false;

        uint32_t pathId = 0;
        uint32_t cost   = 0;
        sObjectMgr.GetTaxiPath(startNode, bestNode, pathId, cost);
        if (!pathId)
            return false;

        walk.type   = AutopilotLegType::Walk;
        walk.to     = { startEntry->map_id, startEntry->x, startEntry->y, startEntry->z };
        walk.radius = kTouch;
        walk.label  = "the flight master";

        fly.type     = AutopilotLegType::Fly;
        fly.entry    = 0;
        fly.to       = walk.to;
        fly.taxiPath = { startNode, bestNode };
        fly.label    = TaxiNodeName(bestNode);
        return true;
    }

    std::string Plan(Player* bot, AutopilotTrip& trip, uint32_t now)
    {
        trip.legs.clear();
        trip.leg = 0;
        trip.crossing = SIZE_MAX;
        ResetLeg(trip, now);
        if (++trip.plans > kMaxPlans)
            return "too many changes of plan on the way";

        if (bot->GetMapId() != trip.dest.map)
        {
            Crossing const* c = FirstHop(bot, trip.dest.map, trip.avoid);
            if (!c)
            {
                return std::string("no boat, zeppelin or portal ") +
                       (bot->GetTeam() == ALLIANCE ? "the Alliance" : "the Horde") +
                       " can take leads from " + MapName(bot->GetMapId()) + " toward " + MapName(trip.dest.map);
            }

            size_t const crossingIndex = static_cast<size_t>(c - g_crossings.data());

            {
                AutopilotLeg walk, fly;
                AutopilotTravelPoint const start = StartPoint(*c);
                if (g_tc.flights && !trip.noFlight && !trip.flown && DistTo(bot, start) > g_tc.flightMinYards &&
                    PlanFlight(bot, start, walk, fly))
                {
                    trip.legs = { walk, fly };
                    return "";
                }
            }

            if (c->kind != CrossKind::Transport)
            {
                trip.crossing = crossingIndex;
                AutopilotLeg walk;
                walk.type   = AutopilotLegType::Walk;
                walk.to     = c->enter;
                walk.radius = c->kind == CrossKind::Trigger ? 3.0f : kTouch;
                walk.label  = c->name;

                AutopilotLeg go;
                go.type   = c->kind == CrossKind::Trigger ? AutopilotLegType::Trigger : AutopilotLegType::Portal;
                go.entry  = c->entry;
                go.to     = c->enter;
                go.arrive = c->exit;
                go.label  = c->name;

                trip.legs = { walk, go };
                return "";
            }

            Dock const& from = g_docks[c->from];
            Dock const& to   = g_docks[c->to];
            trip.crossing = crossingIndex;

            AutopilotLeg walk;
            walk.type   = AutopilotLegType::Walk;
            walk.to     = { from.map, from.lx, from.ly, from.lz };
            walk.radius = 6.0f;
            walk.label  = "the dock for " + c->name;

            AutopilotLeg board;
            board.type   = AutopilotLegType::Board;
            board.entry  = c->entry;
            board.to     = { from.map, from.x, from.y, from.z };
            board.label  = c->name;

            AutopilotLeg ride;
            ride.type   = AutopilotLegType::Ride;
            ride.entry  = c->entry;
            ride.arrive = { to.map, to.x, to.y, to.z };
            ride.land   = { to.map, to.lx, to.ly, to.lz };
            ride.label  = c->name;

            trip.legs = { walk, board, ride };
            return "";
        }

        // Same map.
        if (g_tc.flights && !trip.noFlight && !trip.flown && DistTo(bot, trip.dest) > g_tc.flightMinYards)
        {
            AutopilotLeg walk, fly;
            if (PlanFlight(bot, trip.dest, walk, fly))
            {
                trip.legs = { walk, fly };
                return "";
            }
        }

        AutopilotLeg walk;
        walk.type   = AutopilotLegType::Walk;
        walk.to     = trip.dest;
        walk.radius = trip.arriveRadius;
        walk.label  = "the destination";
        trip.legs.push_back(walk);

        if (trip.npcEntry)
        {
            AutopilotLeg touch;
            touch.type   = AutopilotLegType::Approach;
            touch.entry  = trip.npcEntry;
            touch.to     = trip.dest;
            touch.radius = kTouch;
            touch.label  = "talking distance";
            trip.legs.push_back(touch);
        }
        return "";
    }

    enum class Step { Going, Replan, Arrived, Failed };

    Step StepLeg(Player* bot, PlayerbotAI* ai, AutopilotTrip& trip, uint32_t now, std::string& note)
    {
        if (trip.leg >= trip.legs.size())
            return Step::Arrived;

        AutopilotLeg& leg = trip.legs[trip.leg];
        switch (leg.type)
        {
            case AutopilotLegType::Walk:
            {
                float const dist = DistTo(bot, leg.to);
                if (dist <= leg.radius)
                    return Step::Arrived;

                if (dist < trip.best - 1.0f)
                {
                    trip.best   = dist;
                    trip.bestAt = now;
                }
                else if (now - trip.bestAt > g_tc.stuckSeconds)
                {
                    if (trip.route.rebuilds < 2)
                    {
                        AzerothFriendRoute::Rebuild(bot, trip.route);
                        trip.issued = SIZE_MAX;
                        trip.bestAt = now;
                        note = "stuck: recalculating route";
                        return Step::Going;
                    }
                    note = "stuck";
                    return Step::Failed;
                }

                if (dist <= kDirectWalk)
                {
                    if (!AzerothFriendMovement::IsMoving(ai))
                        AzerothFriendMovement::MoveTo(ai, leg.to.x, leg.to.y, leg.to.z, true);
                    return Step::Going;
                }

                if (!trip.routed)
                {
                    AzerothFriendRoute::Begin(bot, leg.to.map, leg.to.x, leg.to.y, leg.to.z, trip.route);
                    trip.routed = true;
                }
                AzerothFriendRoute::Extend(bot, trip.route);
                if (trip.route.failed)
                {
                    note = trip.route.why;
                    return Step::Failed;
                }

                AutopilotRoutePoint next;
                size_t nodeIdx = 0;
                if (AzerothFriendRoute::Next(bot, trip.route, next, nodeIdx) && nodeIdx != trip.issued)
                {
                    if (AzerothFriendMovement::MoveTo(ai, next.x, next.y, next.z, true))
                        trip.issued = nodeIdx;
                }
                return Step::Going;
            }

            case AutopilotLegType::Approach:
            {
                Creature* c = FindNearbyCreatureByFlagOrEntry(bot, 0, leg.entry, 60.0f);
                if (!c)
                    return Step::Arrived;

                if (bot->GetDistance(c) <= kTouch)
                {
                    AzerothFriendMovement::Stop(ai);
                    return Step::Arrived;
                }

                if (!AzerothFriendMovement::IsMoving(ai))
                    AzerothFriendMovement::MoveTo(ai, c->GetPositionX(), c->GetPositionY(), c->GetPositionZ(), true);
                return Step::Going;
            }

            case AutopilotLegType::Fly:
            {
                if (bot->IsTaxiFlying())
                {
                    trip.tookOff = true;
                    return Step::Going;
                }
                if (trip.tookOff)
                {
                    note = "landed at " + leg.label;
                    trip.flown = true;
                    return Step::Replan;
                }

                if (now - trip.legStartedAt > 30)
                {
                    trip.noFlight = true;
                    note = "flight master unavailable; walking";
                    return Step::Replan;
                }

                Creature* fm = FindNearbyCreatureByFlagOrEntry(bot, UNIT_NPC_FLAG_FLIGHTMASTER, leg.entry, 20.0f);
                if (fm && bot->GetDistance(fm) <= kTouch)
                {
                    if (bot->ActivateTaxiPathTo(leg.taxiPath, fm))
                    {
                        trip.tookOff = true;
                        note = "flying to " + leg.label;
                        return Step::Going;
                    }
                }
                return Step::Going;
            }

            case AutopilotLegType::Board:
            {
                GenericTransport* t = StandingOn(bot, leg.entry);
                if (t)
                {
                    note = "boarded " + leg.label;
                    return Step::Arrived;
                }

                if (now - trip.legStartedAt > g_tc.boatWaitMin * 60)
                {
                    note = "tired of waiting for " + leg.label;
                    return Step::Failed;
                }

                GenericTransport* docked = FindTransportOnMap(bot->GetMapId(), leg.entry);
                if (!DockedAt(trip, docked, leg.to, now))
                {
                    AzerothFriendMovement::Hold(ai, 1500, false);
                    return Step::Going;
                }

                if (!trip.deckProbed)
                {
                    trip.deckProbed = true;
                    trip.deckFound  = Deck(bot, docked, bot->GetPositionZ(), trip.deck);
                }
                if (!trip.deckFound)
                {
                    AzerothFriendMovement::Hold(ai, 1500, false);
                    return Step::Going;
                }

                AzerothFriendMovement::MoveTo(ai, trip.deck.x, trip.deck.y, trip.deck.z, false);
                return Step::Going;
            }

            case AutopilotLegType::Ride:
            {
                GenericTransport* t = StandingOn(bot, leg.entry);
                if (!t)
                {
                    if (DistTo(bot, leg.land) <= 15.0f)
                    {
                        note = "arrived on " + leg.label;
                        return Step::Replan;
                    }
                    if (trip.boarded)
                    {
                        note = "fell off " + leg.label;
                        return Step::Replan;
                    }
                }
                else
                {
                    trip.boarded = true;
                }

                if (now - trip.legStartedAt > g_tc.rideMaxMin * 60)
                {
                    note = "ride on " + leg.label + " timed out";
                    return Step::Failed;
                }

                if (t && DockedAt(trip, t, leg.arrive, now))
                {
                    AzerothFriendMovement::MoveTo(ai, leg.land.x, leg.land.y, leg.land.z, false);
                    trip.stepping = true;
                    return Step::Going;
                }

                AzerothFriendMovement::Hold(ai, 2000, true);
                return Step::Going;
            }

            case AutopilotLegType::Trigger:
            {
                if (bot->GetMapId() == leg.arrive.map)
                {
                    note = "stepped through " + leg.label;
                    return Step::Replan;
                }
                if (now - trip.legStartedAt > 30)
                {
                    note = leg.label + " did not trigger teleport";
                    return Step::Failed;
                }
                return Step::Going;
            }

            case AutopilotLegType::Portal:
            {
                if (bot->GetMapId() == leg.arrive.map)
                {
                    note = "used portal " + leg.label;
                    return Step::Replan;
                }
                if (now - trip.legStartedAt > 30)
                {
                    note = "portal " + leg.label + " failed to transport";
                    return Step::Failed;
                }

                if (GameObject* go = FindNearbyGameObjectByEntry(bot, leg.entry, 20.0f))
                {
                    if (bot->GetDistance(go) <= kTouch)
                        go->Use(bot);
                }
                return Step::Going;
            }
        }
        return Step::Going;
    }
}

namespace AzerothFriendTravel
{
    void LoadConfig()
    {
        g_tc.flights           = AzerothFriendCompat::GetConfigBool("AzerothFriend.Autopilot.Travel.Flights", true);
        g_tc.flightMinYards    = AzerothFriendCompat::GetConfigFloat("AzerothFriend.Autopilot.Travel.FlightMinYards", 700.0f);
        g_tc.boatWaitMin       = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Autopilot.Travel.BoatWaitMinutes", 20);
        g_tc.rideMaxMin        = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Autopilot.Travel.RideMaxMinutes", 40);
        g_tc.stuckSeconds      = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Autopilot.Travel.StuckSeconds", 45);
        g_tc.legTimeoutSeconds = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Autopilot.Travel.LegTimeoutSeconds", 180);
    }

    void Build()
    {
        g_docks.clear();
        g_crossings.clear();

        std::vector<uint32_t> transportEntries;
        for (auto const& [entry, info] : sObjectMgr.GetGameObjectInfoMap())
            if (info->type == GAMEOBJECT_TYPE_MO_TRANSPORT)
                transportEntries.push_back(entry);
        std::sort(transportEntries.begin(), transportEntries.end());
        for (uint32_t entry : transportEntries)
        {
            GameObjectInfo const* goInfo = sObjectMgr.GetGameObjectTemplate(entry);
            if (goInfo->displayId == 808)
                continue;

            uint32_t const pathId = goInfo->moTransport.taxiPathId;
            if (pathId >= sTaxiPathNodesByPath.size())
                continue;

            TaxiPathNodeList const& path = sTaxiPathNodesByPath[pathId];
            if (path.empty())
                continue;

            float landOffset = 0.0f;
            if (goInfo->displayId == 3015)
                landOffset = 6.0f;
            else if (goInfo->displayId == 3031)
                landOffset = -17.0f;
            else if (goInfo->displayId == 7087)
                landOffset = 4.88f;

            std::vector<size_t> stops;
            for (size_t idx = 0; idx < path.size(); ++idx)
            {
                TaxiPathNodeEntry const& node = path[idx];
                if ((node.delay > 0 || node.actionFlag == 2) && IsContinent(node.mapid))
                {
                    size_t const d = AddDock(node.mapid, node.x, node.y, node.z, landOffset);
                    stops.push_back(d);
                }
            }

            for (size_t i = 0; i < stops.size(); ++i)
            {
                size_t const next = (i + 1) % stops.size();
                if (g_docks[stops[i]].map != g_docks[stops[next]].map)
                {
                    Crossing c;
                    c.kind  = CrossKind::Transport;
                    c.entry = entry;
                    c.name  = goInfo->name.empty() ? "Transport" : goInfo->name;
                    c.from  = stops[i];
                    c.to    = stops[next];
                    g_crossings.push_back(std::move(c));
                }
            }
        }

        std::vector<uint32_t> triggerIds;
        for (auto const& [id, trigger] : sObjectMgr.GetAreaTriggersMap())
            if (IsContinent(trigger.map_id))
                triggerIds.push_back(id);
        std::sort(triggerIds.begin(), triggerIds.end());
        for (uint32_t i : triggerIds)
        {
            AreaTriggerEntry const* atEntry = sObjectMgr.GetAreaTrigger(i);
            if (!atEntry)
                continue;

            AreaTriggerTeleport const* at = sObjectMgr.GetAreaTriggerTeleport(i);
            if (!at || !IsContinent(at->destination.mapId) || atEntry->map_id == at->destination.mapId)
                continue;

            Crossing c;
            c.kind     = CrossKind::Trigger;
            c.entry    = i;
            c.name     = "portal trigger";
            c.enter    = { atEntry->map_id, atEntry->x, atEntry->y, atEntry->z };
            c.exit     = { at->destination.mapId, at->destination.x, at->destination.y, at->destination.z };
            c.alliance = true;
            c.horde    = true;
            g_crossings.push_back(std::move(c));
        }

        AF_LOG_INFO("Autopilot Travel: indexed {} intercontinental crossings and {} docks.",
                    g_crossings.size(), g_docks.size());
    }

    std::string Start(Player* bot, AutopilotTravelPoint const& dest, float arriveRadius,
                      uint32_t npcEntry, AutopilotTrip& trip, uint32_t now, bool allowFlights)
    {
        trip = AutopilotTrip();

#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)dest;
        (void)arriveRadius;
        (void)npcEntry;
        (void)now;
        (void)allowFlights;
        return "TortoiseBots support not compiled.";
#else
        if (!bot || !bot->IsInWorld())
            return "Bot is not in world.";

        PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
        if (!ai)
            return "Bot has no PlayerbotAI.";

        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
            return denyReason;

        trip.active       = true;
        trip.dest         = dest;
        trip.arriveRadius = arriveRadius;
        trip.npcEntry     = npcEntry;
        trip.noFlight     = !allowFlights;

        std::string const err = Plan(bot, trip, now);
        if (!err.empty())
        {
            trip.active = false;
            return err;
        }

        AzerothFriendStrategy::SetTravelling(bot->GetObjectGuid().GetRawValue(), true);
        return "";
#endif
    }

    AutopilotTripState Update(Player* bot, PlayerbotAI* ai, AutopilotTrip& trip, uint32_t now,
                              std::string& note)
    {
        if (!trip.active || !bot || !ai)
            return AutopilotTripState::Failed;

#if !HAVE_TORTOISEBOTS
        (void)now;
        note = "TortoiseBots support not compiled.";
        trip.active = false;
        return AutopilotTripState::Failed;
#else
        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
        {
            note = denyReason;
            Stop(ai, trip);
            return AutopilotTripState::Failed;
        }

        Step const s = StepLeg(bot, ai, trip, now, note);
        if (s == Step::Arrived)
        {
            ++trip.leg;
            if (trip.leg >= trip.legs.size())
            {
                note = "Arrived at destination.";
                Stop(ai, trip);
                return AutopilotTripState::Arrived;
            }
            ResetLeg(trip, now);
            return AutopilotTripState::Going;
        }

        if (s == Step::Replan)
        {
            std::string const err = Plan(bot, trip, now);
            if (!err.empty())
            {
                note = err;
                Stop(ai, trip);
                return AutopilotTripState::Failed;
            }
            return AutopilotTripState::Going;
        }

        if (s == Step::Failed)
        {
            if (trip.crossing != SIZE_MAX)
            {
                trip.avoid.push_back(trip.crossing);
                std::string const err = Plan(bot, trip, now);
                if (err.empty())
                {
                    note = "crossing unavailable; trying alternate route";
                    return AutopilotTripState::Going;
                }
            }
            Stop(ai, trip);
            return AutopilotTripState::Failed;
        }

        if (note.empty())
            note = Describe(bot, trip);
        return AutopilotTripState::Going;
#endif
    }

    void Stop(PlayerbotAI* ai, AutopilotTrip& trip)
    {
        trip.active = false;
        if (ai)
        {
            AzerothFriendMovement::Stop(ai);
#if HAVE_TORTOISEBOTS
            auto* selfVal = ai->GetAiObjectContext() ? ai->GetAiObjectContext()->GetValue<Unit*>("self target") : nullptr;
            Unit* self = selfVal ? selfVal->Get() : nullptr;
            if (Player* bot = self ? self->ToPlayer() : nullptr)
                AzerothFriendStrategy::SetTravelling(bot->GetObjectGuid().GetRawValue(), false);
#endif
        }
    }

    std::string Describe(Player* bot, AutopilotTrip const& trip)
    {
        if (!trip.active || trip.leg >= trip.legs.size() || !bot)
            return "idle";

        AutopilotLeg const& l = trip.legs[trip.leg];
        switch (l.type)
        {
            case AutopilotLegType::Walk:     return "walking to " + l.label;
            case AutopilotLegType::Approach: return "stepping up to " + l.label;
            case AutopilotLegType::Fly:      return (bot->IsTaxiFlying() ? "flying to " : "taking flight to ") + l.label;
            case AutopilotLegType::Board:    return "waiting to board " + l.label;
            case AutopilotLegType::Ride:     return "riding " + l.label;
            case AutopilotLegType::Trigger:  return "stepping through " + l.label;
            case AutopilotLegType::Portal:   return "taking portal " + l.label;
        }
        return "travelling";
    }

    bool NeedsFrequentStep(AutopilotTrip const& trip)
    {
        if (!trip.active || trip.leg >= trip.legs.size())
            return false;
        AutopilotLegType const t = trip.legs[trip.leg].type;
        return t == AutopilotLegType::Board || t == AutopilotLegType::Ride;
    }
}
