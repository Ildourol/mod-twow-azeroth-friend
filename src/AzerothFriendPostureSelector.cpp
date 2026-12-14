#include "AzerothFriendPostureSelector.h"
#include "AzerothFriendNeeds.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include "Objects/Item.h"
#include "Objects/Player.h"
#include "QuestDef.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <list>

namespace AzerothFriend
{
namespace
{
    constexpr time_t kCombatExitCooldownSeconds = 6;
    constexpr time_t kPlannerPostureTtlSeconds = 45;
    constexpr float kTravelEnterDistance = 25.0f;
    constexpr float kTravelExitDistance = 14.0f;
    constexpr float kTownTetherRadius = 45.0f;
    constexpr float kCombatDropFollowDistance = 35.0f;
    constexpr uint8 kLowHealthEnterPct = 55;
    constexpr uint8 kLowHealthExitPct = 80;
    constexpr uint8 kLowManaEnterPct = 35;
    constexpr uint8 kLowManaExitPct = 65;

    enum class BotScenario : uint8
    {
        Town,
        Dungeon,
        Combat,
        Questing,
        Travel,
        Idle
    };

    struct BotScenarioState
    {
        BotScenario scenario = BotScenario::Idle;
        uint8 lastKnownLevel = 0;
        time_t recentlyLeveledUntil = 0;
        time_t lastTownDiscoveryAt = 0;
        time_t lastTrainerVisitAt = 0;
    };

    std::unordered_map<uint32, time_t> _lastAssistAt;
    std::unordered_map<uint32, BotScenarioState> _scenarioStates;

    struct PostureRangeCreatureCheck
    {
        Player const* bot;
        float range;
        bool operator()(Creature* c) const
        {
            return c && c->IsInWorld() && bot->IsWithinDistInMap(c, range);
        }
    };

    struct PostureRangeGameObjectCheck
    {
        Player const* bot;
        float range;
        bool operator()(GameObject* go) const
        {
            return go && go->IsInWorld() && go->isSpawned() && bot->IsWithinDistInMap(go, range);
        }
    };

    struct TownServiceScan
    {
        bool hasTownServiceNpc = false;
        Creature* nearestRepair = nullptr;
        Creature* nearestVendor = nullptr;
        Creature* nearestTrainer = nullptr;
    };

    TownServiceScan ScanTownServices(Player* bot, Player* owner, float radius)
    {
        TownServiceScan scan;
        if (!bot || !bot->IsInWorld() || !bot->GetMap())
            return scan;

        constexpr uint32 kTownFlags =
            UNIT_NPC_FLAG_VENDOR | UNIT_NPC_FLAG_REPAIR | UNIT_NPC_FLAG_TRAINER | UNIT_NPC_FLAG_INNKEEPER;
        std::list<Creature*> nearby;
        PostureRangeCreatureCheck check{ bot, radius };
        MaNGOS::CreatureListSearcher<PostureRangeCreatureCheck> searcher(nearby, check);
        Cell::VisitGridObjects(bot, searcher, radius);

        float bestRepairDist = radius + 1.0f;
        float bestVendorDist = radius + 1.0f;
        float bestTrainerDist = radius + 1.0f;
        for (Creature* c : nearby)
        {
            if (!c || !c->IsAlive() || bot->IsHostileTo(c) || c->GetInstanceId() != bot->GetInstanceId())
                continue;
            if (!c->HasFlag(UNIT_NPC_FLAGS, kTownFlags))
                continue;

            scan.hasTownServiceNpc = true;
            if (!sAzerothFriendConfig->autonomyFreeRoam && owner && owner->IsInWorld() &&
                owner->GetMap() == c->GetMap() && owner->GetDistance(c) > radius)
                continue;

            float const d = bot->GetDistance(c);
            if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_REPAIR) && d < bestRepairDist)
            {
                bestRepairDist = d;
                scan.nearestRepair = c;
            }
            if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_VENDOR) && d < bestVendorDist)
            {
                bestVendorDist = d;
                scan.nearestVendor = c;
            }
            if (c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_TRAINER) && d < bestTrainerDist)
            {
                bestTrainerDist = d;
                scan.nearestTrainer = c;
            }
        }
        return scan;
    }

    bool HasNearbyGatherNode(Player* bot, float radius)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap())
            return false;

        std::list<GameObject*> nearby;
        PostureRangeGameObjectCheck check{ bot, radius };
        MaNGOS::GameObjectListSearcher<PostureRangeGameObjectCheck> searcher(nearby, check);
        Cell::VisitGridObjects(bot, searcher, radius);
        for (GameObject* go : nearby)
        {
            if (!go || go->GetInstanceId() != bot->GetInstanceId())
                continue;
            if (go->GetGoType() == GAMEOBJECT_TYPE_CHEST)
                return true;
        }
        return false;
    }

    bool HasActiveQuests(Player const* bot)
    {
        if (!bot)
            return false;
        for (auto const& pair : const_cast<Player*>(bot)->GetQuestStatusMap())
        {
            QuestStatusData const& qStatus = pair.second;
            if (!qStatus.m_rewarded &&
                (qStatus.m_status == QUEST_STATUS_INCOMPLETE || qStatus.m_status == QUEST_STATUS_COMPLETE))
            {
                return true;
            }
        }
        return false;
    }

    uint8 GetLowestDurabilityPct(Player const* bot)
    {
        if (!bot)
            return 100;
        uint8 lowest = 100;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item const* eq = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!eq)
                continue;
            uint32 const maxDur = eq->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
            if (maxDur == 0)
                continue;
            uint32 const curDur = eq->GetUInt32Value(ITEM_FIELD_DURABILITY);
            uint8 const pct = static_cast<uint8>((curDur * 100ULL) / maxDur);
            lowest = std::min(lowest, pct);
        }
        return lowest;
    }

    uint32 CountGrayItems(Player const* bot)
    {
        if (!bot)
            return 0;
        uint32 count = 0;
        auto checkItem = [&](Item const* item)
        {
            if (!item)
                return;
            ItemPrototype const* proto = item->GetProto();
            if (proto && proto->Quality == ITEM_QUALITY_POOR)
                ++count;
        };
        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            checkItem(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i));
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
        {
            Item const* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            if (Bag const* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag const*>(bagItem) : nullptr)
            {
                for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                    checkItem(bag->GetItemByPos(static_cast<uint8>(s)));
            }
        }
        return count;
    }

    std::string ExtractSellJunkToken(std::string const& previewMessage)
    {
        std::string const marker = "sell_junk ";
        size_t const pos = previewMessage.rfind(marker);
        if (pos == std::string::npos)
            return "";
        size_t const start = pos + marker.size();
        size_t end = start;
        while (end < previewMessage.size() && !std::isspace(static_cast<unsigned char>(previewMessage[end])))
            ++end;
        return previewMessage.substr(start, end - start);
    }

    BotScenario DetectBotScenario(Player* bot, PostureContext const& ctx, bool hasTownServiceNpc)
    {
        if (ctx.botInCombat || ctx.ownerInCombat)
            return BotScenario::Combat;
        if (bot && bot->GetMap() && bot->GetMap()->IsDungeon())
            return BotScenario::Dungeon;
        if (ctx.isResting || hasTownServiceNpc)
            return BotScenario::Town;
        if (!ctx.sameMap || (!sAzerothFriendConfig->autonomyFreeRoam && ctx.ownerDistance >= kTravelEnterDistance) ||
            (bot && (bot->IsTaxiFlying() || bot->IsMounted())))
            return BotScenario::Travel;
        if (HasActiveQuests(bot))
            return BotScenario::Questing;
        return BotScenario::Idle;
    }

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
        float const maxDist = ctx.isResting ? kTownTetherRadius : kTravelExitDistance;
        return !ctx.botInCombat && !ctx.ownerInCombat && ctx.sameMap &&
               (sAzerothFriendConfig->autonomyFreeRoam || ctx.ownerDistance <= maxDist) &&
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
        bool const freeRoam = sAzerothFriendConfig->autonomyFreeRoam;
        bool const nearOwnerInTown = ctx.isResting && ctx.sameMap && ctx.ownerDistance <= kTownTetherRadius;
        state.catchingUp = !freeRoam && !nearOwnerInTown &&
            (!ctx.sameMap || ctx.ownerDistance >= kTravelEnterDistance ||
             (state.catchingUp && ctx.ownerDistance > kTravelExitDistance));

        if (fallbackEffective == "combat" && ctx.now < state.combatHoldUntil &&
            ctx.sameMap && (freeRoam || ctx.ownerDistance < kCombatDropFollowDistance))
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
            if (ctx.isResting && ctx.sameMap && (freeRoam || ctx.ownerDistance <= kTravelExitDistance))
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
    if (!bot || AzerothFriendBotAdapter::HasNativeDungeonRun(bot))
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
        float const rawHpPct = bot->GetHealthPercent();
        ctx.healthPct = std::isfinite(rawHpPct)
            ? static_cast<uint8>(std::clamp(rawHpPct, 0.0f, 100.0f))
            : 100;
        ctx.usesMana = (bot->GetPowerType() == POWER_MANA);
        float const rawPowerPct = ctx.usesMana ? bot->GetPowerPercent(POWER_MANA) : 100.0f;
        ctx.powerPct = std::isfinite(rawPowerPct)
            ? static_cast<uint8>(std::clamp(rawPowerPct, 0.0f, 100.0f))
            : 100;
        ctx.isResting = bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
        ctx.isOutdoors = (bot->GetMap() && bot->GetMap()->GetTerrain())
            ? bot->GetMap()->GetTerrain()->IsOutdoors(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ())
            : true;
    }

    if (ctx.ownerOnline)
    {
        ctx.sameMap = bot->GetMap() && bot->GetMap() == owner->GetMap();
        ctx.ownerInCombat = ctx.sameMap && owner->IsInCombat();
        float const dist = ctx.sameMap ? bot->GetDistance(owner) : kTravelEnterDistance;
        ctx.ownerDistance = std::isfinite(dist) ? dist : kTravelEnterDistance;
    }

    if (ctx.botOnline && AzerothFriendAiControl::HasActiveNpcHold(botGuid))
    {
        if (ctx.botInCombat || ctx.ownerInCombat)
            AzerothFriendAiControl::ClearNpcHold(bot, "combat_preemption");
        else if (!sAzerothFriendConfig->autonomyFreeRoam)
            AzerothFriendAiControl::CheckOwnerTether(bot, ctx.isResting ? kTownTetherRadius : 35.0f);
    }

    ctx.actionInProgress = sAFNativeProvider->HasCommittedPlan(botGuid, now) ||
        sAFDispatcher->HasActivePlanStep(botGuid) ||
        AzerothFriendProfessions::HasActiveFishing(botGuid) ||
        AzerothFriendProfessions::HasActiveErrand(botGuid) ||
        AzerothFriendHunt::HasActiveHunt(botGuid) ||
        AzerothFriendAiControl::HasActiveNpcHold(botGuid) ||
        AzerothFriendBotController::HasPendingNpcInteraction(botGuid);

    auto const previous = GetCurrentDisplayState(botGuid, ctx.configuredMode);
    PostureDecision decision = EvaluateContext(ctx);
    if (IsAutomaticMode(ctx.configuredMode) && !control.standingDirectiveKind.empty())
    {
        if ((control.standingDirectiveKind == "grind" || control.standingDirectiveKind == "attack_en_route") &&
            decision.modeReason != "owner_distant_travel" && !ctx.botInCombat && !ctx.ownerInCombat)
        {
            decision.effectiveMode = "combat";
            decision.modeReason = "directive:" + control.standingDirectiveKind;
        }
        else if (decision.modeReason == "automatic_pending" || decision.modeReason == "idle_standby" ||
                 decision.modeReason == "travel_default")
        {
            decision.modeReason = "directive:" + control.standingDirectiveKind;
        }
        std::lock_guard<std::mutex> lock(_mutex);
        auto& state = _states[botGuid];
        state.lastEffectiveMode = decision.effectiveMode;
        state.lastModeReason = decision.modeReason;
    }
    BotNeedArbitration arb;
    if (IsAutomaticMode(ctx.configuredMode) && ctx.owned && !ctx.claimed && !ctx.leased && ctx.alive &&
        !ctx.botInCombat && !ctx.ownerInCombat && !ctx.actionInProgress &&
        decision.modeReason != "owner_distant_travel")
    {
        arb = ArbitrateBotNeeds(bot);
        if (arb.takeControl && !arb.posture.empty() && arb.posture != decision.effectiveMode)
        {
            decision.effectiveMode = arb.posture;
            decision.modeReason = arb.need.reason;
            decision.shouldApplyToAi = true;
            std::lock_guard<std::mutex> lock(_mutex);
            auto& state = _states[botGuid];
            state.lastEffectiveMode = arb.posture;
            state.lastModeReason = arb.need.reason;
            state.lastAppliedMode = arb.posture;
            state.hasAppliedForRevision = true;
            state.lastSwitchAt = now;
        }
    }
    // Posture stances no longer override TortoiseBots' default co/nc strategies;
    // automation runs with normal AI reset defaults unless the mindset/owner explicitly adjusts co/nc.
    (void)previous;

    // Scenario Detection & Free Town Discovery (Full Automation)
    if (ctx.botOnline)
    {
        TownServiceScan const townScan = (!ctx.botInCombat && !ctx.ownerInCombat &&
                                          !(bot->GetMap() && bot->GetMap()->IsDungeon()))
            ? ScanTownServices(bot, owner, kTownTetherRadius)
            : TownServiceScan{};
        BotScenario const scenario = DetectBotScenario(bot, ctx, townScan.hasTownServiceNpc);

        bool recentlyLeveled = false;
        bool townCooldownReady = false;
        bool trainerCooldownReady = false;
        auto const& profile = sAzerothFriendConfig->GetThinkingProfile();
        time_t const townCooldown = std::max<uint32>(5, profile.townDiscoveryCooldownSeconds);
        time_t const trainerCooldown = std::max<time_t>(townCooldown * 4, 120);

        {
            std::lock_guard<std::mutex> lock(_mutex);
            BotScenarioState& sc = _scenarioStates[botGuid];
            sc.scenario = scenario;
            uint8 const curLevel = bot->GetLevel();
            if (sc.lastKnownLevel > 0 && curLevel > sc.lastKnownLevel)
                sc.recentlyLeveledUntil = now + 300;
            sc.lastKnownLevel = curLevel;
            recentlyLeveled = (sc.recentlyLeveledUntil > 0 && now <= sc.recentlyLeveledUntil);
            townCooldownReady = (sc.lastTownDiscoveryAt == 0 || now - sc.lastTownDiscoveryAt >= townCooldown);
            trainerCooldownReady = (sc.lastTrainerVisitAt == 0 || now - sc.lastTrainerVisitAt >= trainerCooldown);
        }

        bool const fullAutomation = sAzerothFriendConfig->autonomyEnable &&
                                    control.enabled &&
                                    control.autonomyEnabled &&
                                    IsAutomaticMode(ctx.configuredMode);
        if (scenario == BotScenario::Town && fullAutomation && townCooldownReady &&
            ctx.owned && ctx.ownerOnline && ctx.alive && !ctx.claimed && !ctx.leased &&
            !AzerothFriendAiControl::HasActiveNpcHold(botGuid) &&
            !ctx.botInCombat && !ctx.ownerInCombat && !ctx.actionInProgress &&
            !bot->IsTaxiFlying() && !bot->IsBeingTeleported() &&
            ctx.sameMap && (sAzerothFriendConfig->autonomyFreeRoam || ctx.ownerDistance <= kTownTetherRadius))
        {
            bool dispatched = false;
            std::string msg;

            // a) Repair gear when GearRepair need or durability < 85% near a repair NPC.
            if (!dispatched && sAzerothFriendConfig->autoRepairSell && townScan.nearestRepair &&
                (arb.need.kind == BotNeedKind::GearRepair || GetLowestDurabilityPct(bot) < 85))
            {
                if (AzerothFriendProfessions::StartRepairErrand(owner, bot, 0, false, msg))
                {
                    dispatched = true;
                }
                else if (bot->GetDistance(townScan.nearestRepair) <= INTERACTION_DISTANCE)
                {
                    AzerothFriendBotController::AutoRepairAll(bot);
                    AzerothFriendAiControl::AcquireNpcHold(bot);
                    dispatched = true;
                }
                else
                {
                    dispatched = AzerothFriendBotController::MoveToNpcInteractRange(bot, townScan.nearestRepair);
                }
            }

            // b) Sell junk when BagFull or gray items >= 3 near a vendor.
            if (!dispatched && sAzerothFriendConfig->autoRepairSell && townScan.nearestVendor &&
                (arb.need.kind == BotNeedKind::BagFull || CountGrayItems(bot) >= 3))
            {
                std::string previewMsg;
                if (AzerothFriendProfessions::PreviewSellJunk(owner, bot, previewMsg))
                {
                    std::string const token = ExtractSellJunkToken(previewMsg);
                    if (!token.empty() && AzerothFriendProfessions::StartSellJunk(owner, bot, token, msg))
                        dispatched = true;
                }
                if (!dispatched)
                {
                    if (bot->GetDistance(townScan.nearestVendor) <= INTERACTION_DISTANCE)
                    {
                        if (AzerothFriendBotController::AutoSellJunk(bot) > 0)
                        {
                            AzerothFriendAiControl::AcquireNpcHold(bot);
                            dispatched = true;
                        }
                    }
                    else
                    {
                        dispatched = AzerothFriendBotController::MoveToNpcInteractRange(bot, townScan.nearestVendor);
                    }
                }
            }

            // c) Visit a nearby class or profession trainer when recently leveled or trainable NPC is nearby.
            if (!dispatched && townScan.nearestTrainer && (recentlyLeveled || trainerCooldownReady))
            {
                std::string const trainerQuery = std::to_string(townScan.nearestTrainer->GetObjectGuid().GetCounter());
                if (AzerothFriendBotController::TalkToNpc(bot, owner, trainerQuery, "trainer", msg))
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    BotScenarioState& sc = _scenarioStates[botGuid];
                    sc.lastTrainerVisitAt = now;
                    sc.recentlyLeveledUntil = 0;
                    dispatched = true;
                }
            }

            // d) Questgivers or profession nodes near the bot.
            if (!dispatched)
            {
                if (AzerothFriendBotController::AcceptNearbyEligibleQuests(bot, owner, msg))
                    dispatched = true;
                else if (HasNearbyGatherNode(bot, 35.0f) &&
                         AzerothFriendProfessions::StartGather(owner, bot, "all", 30, 35.0f, msg))
                    dispatched = true;
            }

            if (dispatched)
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _scenarioStates[botGuid].lastTownDiscoveryAt = now;
            }
        }
    }

    // Lightweight owner-defense/assist: when in automatic/combat, idle with no active hold/lease,
    // and owner is in combat with a valid hostile target within react distance, assist the owner.
    if (ctx.owned && !ctx.claimed && !ctx.leased && ctx.alive &&
        !ctx.botInCombat && !ctx.actionInProgress && ctx.ownerInCombat &&
        decision.effectiveMode == "combat")
    {
        bool aiAllowsAssist = true;
#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
        {
            if (ai->HasPullWindow() ||
                ai->HasStrategy("stay", BotState::BOT_STATE_COMBAT) ||
                ai->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT) ||
                ai->HasStrategy("passive", BotState::BOT_STATE_COMBAT) ||
                ai->HasStrategy("passive", BotState::BOT_STATE_NON_COMBAT) ||
                ai->HasStrategy("wait for attack", BotState::BOT_STATE_COMBAT))
            {
                aiAllowsAssist = false;
            }
            else if (ai::AiObjectContext* aiCtx = ai->GetAiObjectContext())
            {
                if (auto* explicitVal = aiCtx->GetValue<ObjectGuid>("explicit attack target"))
                {
                    if (!explicitVal->Get().IsEmpty())
                        aiAllowsAssist = false;
                }
            }
        }
#endif
        bool canAssist = false;
        if (aiAllowsAssist)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            time_t& last = _lastAssistAt[botGuid];
            if (now - last >= 2)
            {
                last = now;
                canAssist = true;
            }
        }
        if (canAssist && owner && owner->IsInWorld() && bot->IsInWorld())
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
    _scenarioStates.erase(botGuid);
}

void PostureSelector::ClearAll()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _states.clear();
    _lastAssistAt.clear();
    _scenarioStates.clear();
}

PostureDecision PostureSelector::GetCurrentDisplayState(uint32 botGuid, std::string const& configuredMode) const
{
    std::string const normalized = NormalizeConfiguredMode(configuredMode);
    if (!IsAutomaticMode(normalized))
        return PostureDecision{ normalized, normalized, "explicit", false };

    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(botGuid);
        if (it != _states.end() && it->second.lastModeReason != "explicit" &&
            IsValidConcretePosture(it->second.lastEffectiveMode))
        {
            return PostureDecision{
                "automatic",
                it->second.lastEffectiveMode,
                it->second.lastModeReason.empty() ? "automatic_pending" : it->second.lastModeReason,
                false
            };
        }
    }

    if (sAFLiveState)
    {
        BotControlRecord ctrl;
        if (sAFLiveState->GetBotControl(botGuid, ctrl) && !ctrl.standingDirectiveKind.empty())
        {
            std::string const eff = (ctrl.standingDirectiveKind == "grind" || ctrl.standingDirectiveKind == "attack_en_route")
                ? "combat"
                : "travel";
            return PostureDecision{ "automatic", eff, "directive:" + ctrl.standingDirectiveKind, false };
        }
    }
    return PostureDecision{ "automatic", "travel", "automatic_pending", false };
}
}
