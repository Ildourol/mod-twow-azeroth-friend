#include "AzerothFriendMovement.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendRoute.h"
#include "Maps/PathFinder.h"
#include "Movement/MotionMaster.h"
#include "Movement/spline/MoveSpline.h"
#include "Objects/Creature.h"
#include "Objects/Player.h"

#if HAVE_TORTOISEBOTS
#include "ai/playerbot/PlayerbotAI.h"
#include "ai/playerbot/strategy/AiObjectContext.h"
#include "ai/playerbot/strategy/values/LastMovementValue.h"

namespace
{
    constexpr float SHORT_STEP       = 8.0f;
    constexpr float SHORT_STEP_CLIMB = 3.0f;

    void SetLastMoveShort(PlayerbotAI* ai, Player* bot, float x, float y, float z)
    {
        if (!ai || !ai->GetAiObjectContext() || !bot)
            return;
        if (auto* val = ai->GetAiObjectContext()->GetValue<ai::LastMovement&>("last movement"))
            val->Get().lastMoveShort = WorldPosition(bot->GetMapId(), x, y, z, bot->GetOrientation());
    }

    Player* ResolveBotPlayer(PlayerbotAI* ai)
    {
        if (!ai || !ai->GetAiObjectContext())
            return nullptr;
        auto* selfValue = ai->GetAiObjectContext()->GetValue<Unit*>("self target");
        Unit* self = selfValue ? selfValue->Get() : nullptr;
        return self ? self->ToPlayer() : nullptr;
    }
}
#endif

namespace AzerothFriendMovement
{
    bool MoveTo(PlayerbotAI* ai, float x, float y, float z, bool generatePath)
    {
#if HAVE_TORTOISEBOTS
        Player* bot = ResolveBotPlayer(ai);
        if (!bot || !bot->IsInWorld() || bot->IsTaxiFlying() || bot->IsBeingTeleported())
            return false;

        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
            return false;

        if (bot->GetStandState() != UNIT_STAND_STATE_STAND)
            bot->SetStandState(UNIT_STAND_STATE_STAND);

        MotionMaster* mm = bot->GetMotionMaster();
        if (!mm)
            return false;

        float length = bot->GetDistance(x, y, z);
        if (!generatePath || length < 3.0f)
        {
            mm->MovePoint(0, x, y, z, MOVE_NONE);
        }
        else
        {
            auto usable = [&](PathFinder& p, bool built)
            {
                if (!built || (p.getPathType() & (PATHFIND_NOPATH | PATHFIND_SHORTCUT | PATHFIND_NOT_USING_PATH)) ||
                    p.getPath().size() < 2)
                    return false;
                const float reach = (p.getPath().back() - p.getPath().front()).length();
                return reach >= std::min(3.0f, length * 0.5f);
            };

            PathFinder checked(bot);
            AzerothFriendRoute::Filter(bot, checked);
            bool built = checked.calculate(x, y, z, false);
            PathFinder plain(bot);
            PathFinder* chosen = &checked;
            if (!usable(checked, built))
            {
                AzerothFriendRoute::Filter(bot, plain);
                const bool plainBuilt = plain.calculate(x, y, z, false);
                if (usable(plain, plainBuilt) && AzerothFriendRoute::ClimbsOnlyWhereWet(bot, plain.getPath()))
                {
                    built  = true;
                    chosen = &plain;
                }
            }
            PathFinder& path = *chosen;
            if (!usable(path, built))
            {
                if (!built || length > SHORT_STEP || std::fabs(z - bot->GetPositionZ()) > SHORT_STEP_CLIMB ||
                    !bot->IsWithinLOS(x, y, z))
                    return false;
                mm->MovePoint(0, x, y, z, MOVE_NONE);
            }
            else
            {
                Movement::PointsArray points = path.getPath();
                if (points.size() == 2)
                    points.insert(points.begin() + 1, (points[0] + points[1]) * 0.5f);
                length = 0.0f;
                for (size_t i = 1; i < points.size(); ++i)
                    length += (points[i] - points[i - 1]).length();
                G3D::Vector3 const& end = points.back();
                x = end.x;
                y = end.y;
                z = end.z;
                if (mm->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
                    mm->Clear(false);
                mm->MovePath(points, MOVE_NONE, false);
            }
        }

        SetLastMoveShort(ai, bot, x, y, z);
        return true;
#else
        (void)ai;
        (void)x;
        (void)y;
        (void)z;
        (void)generatePath;
        return false;
#endif
    }

    void Hold(PlayerbotAI* ai, uint32_t ms, bool overCombat)
    {
#if HAVE_TORTOISEBOTS
        Player* bot = ResolveBotPlayer(ai);
        if (!bot)
            return;
        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
            return;
        (void)ms;
        (void)overCombat;
        if (!bot->IsTaxiFlying())
        {
            if (MotionMaster* mm = bot->GetMotionMaster())
            {
                if (mm->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
                    mm->Clear(false);
            }
            bool const splineActive = bot->movespline && !bot->movespline->Finalized();
            if (!bot->IsStopped() || splineActive)
                bot->StopMoving();
        }
        SetLastMoveShort(ai, bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
#else
        (void)ai;
        (void)ms;
        (void)overCombat;
#endif
    }

    bool IsMoving(PlayerbotAI* ai)
    {
#if HAVE_TORTOISEBOTS
        Player* bot = ResolveBotPlayer(ai);
        if (!bot)
            return false;
        bool const splineActive = bot->movespline && !bot->movespline->Finalized();
        return !bot->IsStopped() || splineActive;
#else
        (void)ai;
        return false;
#endif
    }

    void Stop(PlayerbotAI* ai)
    {
#if HAVE_TORTOISEBOTS
        if (Player* bot = ResolveBotPlayer(ai))
        {
            std::string denyReason;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
                return;
            if (!bot->IsTaxiFlying())
            {
                if (MotionMaster* mm = bot->GetMotionMaster())
                {
                    if (mm->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
                        mm->Clear(false);
                }
                bool const splineActive = bot->movespline && !bot->movespline->Finalized();
                if (!bot->IsStopped() || splineActive)
                    bot->StopMoving();
            }
        }
#else
        (void)ai;
#endif
    }

    bool YieldEscort(PlayerbotAI* ai)
    {
#if HAVE_TORTOISEBOTS
        Player* bot = ResolveBotPlayer(ai);
        if (!bot || bot->IsTaxiFlying())
            return false;

        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
            return false;

        MotionMaster* mm = bot->GetMotionMaster();
        if (!mm || mm->GetCurrentMovementGeneratorType() != POINT_MOTION_TYPE)
            return false;

        mm->Clear();
        bot->StopMoving();
        SetLastMoveShort(ai, bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        return true;
#else
        (void)ai;
        return false;
#endif
    }

    bool TalkTo(PlayerbotAI* ai, Creature* npc)
    {
#if HAVE_TORTOISEBOTS
        Player* bot = ResolveBotPlayer(ai);
        if (!bot || !npc)
            return false;
        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
            return false;
        bot->SetTargetGuid(npc->GetObjectGuid());
        return ai->DoSpecificAction("talk to quest giver", ai::Event(), true);
#else
        (void)ai;
        (void)npc;
        return false;
#endif
    }
}
