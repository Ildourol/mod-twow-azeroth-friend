#include "AzerothFriendPostureSelector.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendLiveState.h"
#include "Maps/Map.h"
#include "Objects/Player.h"

#include <algorithm>
#include <cctype>

namespace AzerothFriend
{
namespace
{
    constexpr time_t kCombatExitCooldownSeconds = 6;
    constexpr time_t kPlannerPostureTtlSeconds = 45;
    constexpr float kTravelEnterDistance = 25.0f;
    constexpr float kTravelExitDistance = 14.0f;
    constexpr float kCombatDropFollowDistance = 35.0f;
    constexpr uint8 kLowHealthEnterPct = 55;
    constexpr uint8 kLowHealthExitPct = 80;
    constexpr uint8 kLowManaEnterPct = 35;
    constexpr uint8 kLowManaExitPct = 65;

    std::unordered_map<uint32, time_t> _lastAssistAt;

    std::string LowerTrim(std::string value)
    {
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
        value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return value;
    }

    bool IsRecoveringResources(uint8 healthPct, uint8 powerPct, bool usesMana, bool currentlyIdle)
    {
        if (currentlyIdle)
            return healthPct < kLowHealthExitPct || (usesMana && powerPct < kLowManaExitPct);
        return healthPct < kLowHealthEnterPct || (usesMana && powerPct < kLowManaEnterPct);
    }

    bool IsSafeForSocial(PostureContext const& ctx)
    {
        return !ctx.botInCombat && !ctx.ownerInCombat && ctx.sameMap &&
               ctx.ownerDistance <= kTravelExitDistance &&
               ctx.healthPct >= kLowHealthExitPct &&
               (!ctx.usesMana || ctx.powerPct >= kLowManaExitPct);
    }
} // namespace

PostureSelector* PostureSelector::instance()
{
    static PostureSelector inst;
    return &inst;
}

bool PostureSelector::IsValidConcretePosture(std::string const& mode)
{
    std::string const m = LowerTrim(mode);
    return m == "combat" || m == "travel" || m == "idle" || m == "social";
}

bool PostureSelector::IsAutomaticMode(std::string const& mode)
{
    return LowerTrim(mode) == "automatic";
}

std::string PostureSelector::NormalizeConfiguredMode(std::string const& mode)
{
    std::string const m = LowerTrim(mode);
    if (m == "automatic" || IsValidConcretePosture(m))
        return m;
    return "travel";
}

PostureDecision PostureSelector::EvaluateContext(PostureContext const& ctx)
{
    std::string const configured = NormalizeConfiguredMode(ctx.configuredMode);
    std::lock_guard<std::mutex> lock(_mutex);
    BotPostureState& state = _states[ctx.botGuid];

    if (state.lastControlRevision != ctx.controlRevision)
    {
        state.lastControlRevision = ctx.controlRevision;
        state.hasAppliedForRevision = false;
        state.lastAppliedMode.clear();
        state.lastSwitchAt = 0;
        state.catchingUp = false;
        state.combatHoldUntil = 0;
        if (state.plannerControlRevision != ctx.controlRevision)
        {
            state.hasPlannerRecommendation = false;
            state.plannerPosture.clear();
            state.plannerRecommendedAt = 0;
        }
    }

    if (!IsAutomaticMode(configured))
    {
        state.hasPlannerRecommendation = false;
        state.plannerPosture.clear();
        state.plannerRecommendedAt = 0;
        state.combatHoldUntil = 0;
        state.lastEffectiveMode = configured;
        state.lastModeReason = "explicit";
        bool const apply = ctx.owned && ctx.botOnline && ctx.ownerOnline && ctx.alive &&
            !ctx.claimed && !ctx.leased && !ctx.botInCombat && !ctx.actionInProgress &&
            (!state.hasAppliedForRevision || state.lastAppliedMode != configured);
        if (apply)
        {
            state.hasAppliedForRevision = true;
            state.lastAppliedMode = configured;
        }
        return PostureDecision{ configured, configured, "explicit", apply };
    }

    std::string const fallbackEffective = IsValidConcretePosture(state.lastAppliedMode)
        ? state.lastAppliedMode : "travel";

    if (!ctx.owned || !ctx.botOnline || !ctx.ownerOnline || ctx.claimed ||
        !ctx.alive || ctx.leased || (ctx.actionInProgress && !ctx.botInCombat && !ctx.ownerInCombat))
        state.catchingUp = false;

    if (!ctx.owned || !ctx.botOnline || !ctx.ownerOnline)
    {
        state.lastEffectiveMode = fallbackEffective;
        state.lastModeReason = "unavailable";
        return PostureDecision{ configured, fallbackEffective, "unavailable", false };
    }

    if (ctx.claimed)
    {
        state.lastEffectiveMode = fallbackEffective;
        state.lastModeReason = "bot_claimed";
        return PostureDecision{ configured, fallbackEffective, "bot_claimed", false };
    }

    if (!ctx.alive)
    {
        state.lastEffectiveMode = fallbackEffective;
        state.lastModeReason = "bot_dead";
        return PostureDecision{ configured, fallbackEffective, "bot_dead", false };
    }

    if (ctx.leased)
    {
        std::string const leaseEff = IsValidConcretePosture(ctx.leasedMode)
            ? LowerTrim(ctx.leasedMode) : fallbackEffective;
        state.lastEffectiveMode = leaseEff;
        state.lastModeReason = "lease_active";
        return PostureDecision{ configured, leaseEff, "lease_active", false };
    }

    time_t const dwell = std::max<uint32>(8, sAzerothFriendConfig->mindsetCommitmentSeconds);
    bool const canSwitch = !state.hasAppliedForRevision || state.lastSwitchAt == 0 ||
        ctx.now - state.lastSwitchAt >= dwell;

    std::string desired = fallbackEffective;
    std::string reason = "hysteresis_hold";
    bool urgentOverride = false;

    if (ctx.botInCombat || ctx.ownerInCombat)
    {
        // Self-defense and owner defense take priority even over an in-progress native plan.
        desired = "combat";
        reason = ctx.botInCombat ? "combat_engaged" : "owner_combat";
        state.combatHoldUntil = ctx.now + kCombatExitCooldownSeconds;
        urgentOverride = true;
    }
    else if (ctx.actionInProgress)
    {
        // Active non-combat orders own their strategy until the dispatcher or profession releases it.
        state.lastEffectiveMode = IsValidConcretePosture(state.lastAppliedMode) ? state.lastAppliedMode : fallbackEffective;
        state.lastModeReason = "action_in_progress";
        return PostureDecision{ configured, state.lastEffectiveMode, state.lastModeReason, false };
    }
    else
    {
        state.catchingUp = !ctx.sameMap || ctx.ownerDistance >= kTravelEnterDistance ||
            (state.catchingUp && ctx.ownerDistance > kTravelExitDistance);

        if (fallbackEffective == "combat" && ctx.now < state.combatHoldUntil &&
            ctx.sameMap && ctx.ownerDistance < kCombatDropFollowDistance)
        {
            desired = "combat";
            reason = "combat_hysteresis";
        }
        else if (state.catchingUp)
        {
            desired = "travel";
            reason = "owner_distant_travel";
            urgentOverride = true;
        }
        else if (IsRecoveringResources(ctx.healthPct, ctx.powerPct, ctx.usesMana, fallbackEffective == "idle"))
        {
            desired = "idle";
            reason = (fallbackEffective == "idle") ? "recovery_hysteresis" : "low_resources_recover";
        }
        else if (state.hasPlannerRecommendation &&
                 state.plannerControlRevision == ctx.controlRevision &&
                 state.plannerRecommendedAt > 0 &&
                 ctx.now >= state.plannerRecommendedAt &&
                 (ctx.now - state.plannerRecommendedAt) <= kPlannerPostureTtlSeconds &&
                 IsValidConcretePosture(state.plannerPosture) &&
                 (state.plannerPosture != "social" || IsSafeForSocial(ctx)))
        {
            if (state.plannerPosture == fallbackEffective || canSwitch)
            {
                desired = state.plannerPosture;
                reason = "planner_posture";
            }
            else
            {
                desired = fallbackEffective;
                reason = "hysteresis_hold";
            }
        }
        else
        {
            std::string safeTarget = "travel";
            std::string safeReason = "safe_context_travel";
            if (ctx.isResting && ctx.sameMap && ctx.ownerDistance <= kTravelExitDistance)
            {
                safeTarget = "social";
                safeReason = "safe_context_social";
            }

            if (safeTarget == fallbackEffective || canSwitch)
            {
                desired = safeTarget;
                reason = safeReason;
            }
            else
            {
                desired = fallbackEffective;
                reason = "hysteresis_hold";
            }
        }
    }

    bool const changed = !state.hasAppliedForRevision || (desired != state.lastAppliedMode);
    if (changed)
    {
        if (desired != state.lastEffectiveMode || !state.hasAppliedForRevision)
            state.lastSwitchAt = ctx.now;
        state.lastAppliedMode = desired;
        state.hasAppliedForRevision = true;
    }
    else if (urgentOverride && state.lastSwitchAt == 0)
    {
        state.lastSwitchAt = ctx.now;
    }

    state.lastEffectiveMode = desired;
    state.lastModeReason = reason;
    return PostureDecision{ configured, desired, reason, changed };
}

void PostureSelector::EvaluateAndApplyWorldTick(Player* bot, Player* owner, BotControlRecord const& control, time_t now)
{
    if (!bot)
        return;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    PostureContext ctx;
    ctx.botGuid = botGuid;
    ctx.controlRevision = control.controlRevision;
    ctx.configuredMode = control.actionMode.empty() ? "travel" : control.actionMode;
    ctx.botOnline = bot->IsInWorld();
    ctx.ownerOnline = owner && owner->IsInWorld();
    ctx.alive = bot->IsAlive();
    ctx.now = now;

    if (ctx.botOnline && ctx.ownerOnline && control.enabled && control.masterGuid != 0)
    {
        std::string denyReason;
        ctx.owned = AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason);
    }

    if (ctx.botOnline)
    {
        ctx.claimed = AzerothFriendBotController::IsBotClaimed(bot);
        ctx.leased = AzerothFriendAiControl::IsLeased(bot);
        if (ctx.leased)
            ctx.leasedMode = AzerothFriendAiControl::GetMode(bot);
        ctx.botInCombat = bot->IsInCombat();
        ctx.healthPct = static_cast<uint8>(bot->GetHealthPercent());
        ctx.usesMana = (bot->GetPowerType() == POWER_MANA);
        ctx.powerPct = ctx.usesMana ? static_cast<uint8>(bot->GetPowerPercent(POWER_MANA)) : 100;
        ctx.isResting = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
        ctx.isOutdoors = (bot->GetMap() && bot->GetMap()->GetTerrain())
            ? bot->GetMap()->GetTerrain()->IsOutdoors(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ())
            : true;
    }

    if (ctx.ownerOnline)
    {
        ctx.sameMap = bot->GetMap() && bot->GetMap() == owner->GetMap();
        ctx.ownerInCombat = ctx.sameMap && owner->IsInCombat();
        ctx.ownerDistance = ctx.sameMap ? bot->GetDistance(owner) : kTravelEnterDistance;
    }

    if (ctx.botOnline && AzerothFriendAiControl::HasActiveNpcHold(botGuid))
        AzerothFriendAiControl::CheckOwnerTether(bot, 35.0f);

    ctx.actionInProgress = sAFNativeProvider->HasCommittedPlan(botGuid, now) ||
        sAFDispatcher->HasActivePlanStep(botGuid) ||
        AzerothFriendProfessions::HasActiveFishing(botGuid) ||
        AzerothFriendProfessions::HasActiveErrand(botGuid) ||
        AzerothFriendHunt::HasActiveHunt(botGuid) ||
        AzerothFriendAiControl::HasActiveNpcHold(botGuid) ||
        AzerothFriendBotController::HasPendingNpcInteraction(botGuid);

    auto const previous = GetCurrentDisplayState(botGuid, ctx.configuredMode);
    PostureDecision const decision = EvaluateContext(ctx);
    if (decision.shouldApplyToAi && ctx.owned && !ctx.claimed && !ctx.leased && ctx.alive &&
        !AzerothFriendAiControl::ApplyOwnerMode(bot, decision.effectiveMode))
    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto& state = _states.at(botGuid);
        state.hasAppliedForRevision = false;
        state.lastAppliedMode.clear();
        state.lastEffectiveMode = previous.effectiveMode;
        state.lastModeReason = "posture_apply_failed";
    }

    // Lightweight owner-defense/assist: when in automatic/combat, idle with no active hold/lease,
    // and owner is in combat with a valid hostile target within react distance, assist the owner.
    if (ctx.owned && !ctx.claimed && !ctx.leased && ctx.alive &&
        !ctx.botInCombat && !ctx.actionInProgress && ctx.ownerInCombat &&
        decision.effectiveMode == "combat")
    {
        bool canAssist = false;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            time_t& last = _lastAssistAt[botGuid];
            if (now - last >= 2)
            {
                last = now;
                canAssist = true;
            }
        }
        if (canAssist && owner)
        {
            Unit* assistTarget = owner->GetVictim();
            if (!assistTarget && !owner->GetAttackers().empty())
                assistTarget = *owner->GetAttackers().begin();
            if (!assistTarget)
                assistTarget = owner->GetSelectedUnit();

            constexpr float kAssistReactDistance = 40.0f;
            if (assistTarget && assistTarget->IsInWorld() && assistTarget->IsAlive() &&
                assistTarget->GetMap() == bot->GetMap() && assistTarget->GetInstanceId() == bot->GetInstanceId() &&
                bot->IsValidAttackTarget(assistTarget) && !bot->IsFriendlyTo(assistTarget) &&
                bot->GetDistance(assistTarget) <= kAssistReactDistance)
            {
                if (Creature* c = assistTarget->ToCreature())
                    AzerothFriendBotController::AttackCreature(bot, c);
                else
                    AzerothFriendBotController::Attack(bot, assistTarget->GetObjectGuid().GetCounter());
            }
        }
    }
}

void PostureSelector::SubmitPlannerRecommendation(uint32 botGuid, uint32 controlRevision, std::string const& posture, time_t now)
{
    std::string const normalized = LowerTrim(posture);
    if (!IsValidConcretePosture(normalized))
        return;

    std::lock_guard<std::mutex> lock(_mutex);
    BotPostureState& state = _states[botGuid];
    state.hasPlannerRecommendation = true;
    state.plannerControlRevision = controlRevision;
    state.plannerPosture = normalized;
    state.plannerRecommendedAt = now;
}

void PostureSelector::ClearPlannerRecommendation(uint32 botGuid)
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _states.find(botGuid);
    if (it == _states.end())
        return;
    it->second.hasPlannerRecommendation = false;
    it->second.plannerPosture.clear();
    it->second.plannerRecommendedAt = 0;
}

void PostureSelector::ClearBot(uint32 botGuid)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _states.erase(botGuid);
    _lastAssistAt.erase(botGuid);
}

void PostureSelector::ClearAll()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _states.clear();
    _lastAssistAt.clear();
}

PostureDecision PostureSelector::GetCurrentDisplayState(uint32 botGuid, std::string const& configuredMode) const
{
    std::string const normalized = NormalizeConfiguredMode(configuredMode);
    if (!IsAutomaticMode(normalized))
        return PostureDecision{ normalized, normalized, "explicit", false };

    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _states.find(botGuid);
    if (it == _states.end() || it->second.lastModeReason == "explicit" ||
        !IsValidConcretePosture(it->second.lastEffectiveMode))
        return PostureDecision{ "automatic", "travel", "automatic_pending", false };

    return PostureDecision{
        "automatic",
        it->second.lastEffectiveMode,
        it->second.lastModeReason.empty() ? "automatic_pending" : it->second.lastModeReason,
        false
    };
}
}
