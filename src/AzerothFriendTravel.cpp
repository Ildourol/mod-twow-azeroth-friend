#include "AzerothFriendTravel.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendMovement.h"
#include "AzerothFriendStrategy.h"
#include "Objects/Player.h"

#include <cmath>

namespace
{
    struct TravelConfig
    {
        uint32_t legTimeoutSeconds = 180;
    };
    TravelConfig g_tc;
}

namespace AzerothFriendTravel
{
    void LoadConfig()
    {
        g_tc.legTimeoutSeconds = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Autopilot.Travel.LegTimeoutSeconds", 180);
    }

    void Build()
    {
    }

    std::string Start(Player* bot, AutopilotTravelPoint const& dest, float arriveRadius,
                      uint32_t npcEntry, AutopilotTrip& trip, uint32_t now, bool allowFlights)
    {
        (void)allowFlights;
        trip = AutopilotTrip();

#if !HAVE_TORTOISEBOTS
        (void)bot;
        (void)dest;
        (void)arriveRadius;
        (void)npcEntry;
        (void)now;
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

        if (bot->GetMapId() != dest.map)
            return "Cross-map travel is not supported in this slice.";

        trip.active       = true;
        trip.dest         = dest;
        trip.arriveRadius = arriveRadius;
        trip.npcEntry     = npcEntry;
        trip.legStartedAt = now;

        AutopilotLeg walkLeg;
        walkLeg.type   = AutopilotLegType::Walk;
        walkLeg.to     = dest;
        walkLeg.radius = arriveRadius;
        walkLeg.label  = "walk";
        trip.legs.push_back(std::move(walkLeg));

        AzerothFriendRoute::Begin(bot, dest.map, dest.x, dest.y, dest.z, trip.route);
        trip.routed = true;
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

        if (bot->GetMapId() != trip.dest.map)
        {
            note = "Map mismatch during travel.";
            Stop(ai, trip);
            return AutopilotTripState::Failed;
        }

        float const dist = bot->GetDistance(trip.dest.x, trip.dest.y, trip.dest.z);
        if (dist <= trip.arriveRadius)
        {
            note = "Arrived at destination.";
            Stop(ai, trip);
            return AutopilotTripState::Arrived;
        }

        if (trip.legStartedAt && (now - trip.legStartedAt) > g_tc.legTimeoutSeconds)
        {
            note = "Travel leg timed out.";
            Stop(ai, trip);
            return AutopilotTripState::Failed;
        }

        AzerothFriendRoute::Extend(bot, trip.route);
        if (trip.route.failed)
        {
            note = trip.route.why.empty() ? "Route failed." : trip.route.why;
            Stop(ai, trip);
            return AutopilotTripState::Failed;
        }

        AutopilotRoutePoint nextPt;
        size_t nextIdx = 0;
        if (AzerothFriendRoute::Next(bot, trip.route, nextPt, nextIdx))
        {
            if (trip.issued != nextIdx || !AzerothFriendMovement::IsMoving(ai))
            {
                trip.issued = nextIdx;
                AzerothFriendMovement::MoveTo(ai, nextPt.x, nextPt.y, nextPt.z, true);
            }
        }
        else if (!AzerothFriendMovement::IsMoving(ai))
        {
            AzerothFriendMovement::MoveTo(ai, trip.dest.x, trip.dest.y, trip.dest.z, true);
        }

        note = "Travelling.";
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
        if (!trip.active || !bot)
            return "idle";
        float const dist = bot->GetDistance(trip.dest.x, trip.dest.y, trip.dest.z);
        return fmt::format("map={} dist={:.1f}yd", trip.dest.map, dist);
    }

    bool NeedsFrequentStep(AutopilotTrip const& trip)
    {
        return trip.active;
    }
}
