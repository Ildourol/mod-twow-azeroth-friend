#ifndef MOD_AZEROTH_FRIEND_MIND_INTEGRITY_H
#define MOD_AZEROTH_FRIEND_MIND_INTEGRITY_H

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace AzerothFriend
{
    namespace MindIntegrity
    {
        // =========================================================================
        // 1. Per-Reason Spell Hold Policy & 5s LOS Override Cache
        // =========================================================================
        enum class CastFailReason : uint8_t
        {
            None = 0,
            Immune,
            NotReady,
            NotInFront,
            Interrupted,
            Moving,
            SelfBadTargets,
            DispelRetry,
            InterruptRetry,
            LineOfSight
        };

        class SpellHoldPolicy
        {
        public:
            static uint64_t DefaultHoldMs(CastFailReason reason);

            void RecordFailure(uint32_t botGuid, uint32_t spellOrAuraId, uint32_t targetGuid,
                               CastFailReason reason, uint64_t nowMs, uint64_t overrideHoldMs = 0);
            bool IsHeld(uint32_t botGuid, uint32_t spellOrAuraId, uint32_t targetGuid, uint64_t nowMs) const;
            void ClearBot(uint32_t botGuid);
            void PruneExpired(uint64_t nowMs);

        private:
            struct HoldKey
            {
                uint32_t botGuid = 0;
                uint32_t actionId = 0;
                uint32_t targetGuid = 0;
                bool operator==(HoldKey const& o) const
                {
                    return botGuid == o.botGuid && actionId == o.actionId && targetGuid == o.targetGuid;
                }
            };
            struct HoldKeyHash
            {
                std::size_t operator()(HoldKey const& k) const
                {
                    uint64_t h = (static_cast<uint64_t>(k.botGuid) << 32) ^ k.actionId;
                    h ^= static_cast<uint64_t>(k.targetGuid) * 0x9e3779b97f4a7c15ULL;
                    return static_cast<std::size_t>(h ^ (h >> 29));
                }
            };
            std::unordered_map<HoldKey, uint64_t, HoldKeyHash> m_holds;
        };

        struct Vec3
        {
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
        };

        class LosOverrideCache
        {
        public:
            static constexpr uint64_t kDefaultBlockMs = 5000;
            static constexpr float kBucketRadiusYd = 3.0f;
            static constexpr float kMinRepositionYd = 4.0f;

            void RecordBlocked(uint32_t botGuid, uint32_t targetGuid, Vec3 const& fromPos,
                               uint64_t nowMs, uint64_t ttlMs = kDefaultBlockMs);
            bool IsBlockedNear(uint32_t botGuid, uint32_t targetGuid, Vec3 const& fromPos, uint64_t nowMs) const;
            bool NeedsReposition(uint32_t botGuid, uint32_t targetGuid, Vec3 const& candidatePos, uint64_t nowMs) const;
            void ClearBot(uint32_t botGuid);
            void PruneExpired(uint64_t nowMs);

        private:
            struct Entry
            {
                uint32_t botGuid = 0;
                uint32_t targetGuid = 0;
                Vec3 fromPos{};
                uint64_t expiresAtMs = 0;
            };
            std::vector<Entry> m_entries;
        };

        // =========================================================================
        // 2. Nested MoveLock Guard (Prevents Lower-Priority Tick Preemption)
        // =========================================================================
        class MoveLock
        {
        public:
            void Acquire(uint32_t botGuid, uint8_t priority, std::string const& reason, uint64_t expiresAtMs);
            void Release(uint32_t botGuid, uint8_t priority);
            bool IsLocked(uint32_t botGuid, uint8_t requesterPriority, uint64_t nowMs) const;
            void ClearBot(uint32_t botGuid);

        private:
            struct LockState
            {
                uint8_t priority = 0;
                uint32_t depth = 0;
                uint64_t expiresAtMs = 0;
                std::string reason;
            };
            std::unordered_map<uint32_t, LockState> m_locks;
        };

        // =========================================================================
        // 3. Clean-Room 4-Stage Aggro Ring Estimator
        // =========================================================================
        struct AggroMob
        {
            uint32_t guid = 0;
            uint32_t faction = 0;
            uint32_t packId = 0;
            int32_t level = 1;
            float detectionYd = 20.0f;
            bool noAggro = false;
            bool noAssist = false;
            Vec3 pos{};
        };

        enum class JoinReason : uint8_t
        {
            Target = 0,
            Pack,
            Walk,
            TankWalk,
            Stand,
            Fight,
            Ring1,
            Ring2,
            Drag
        };

        struct PullEstimateMember
        {
            uint32_t guid = 0;
            JoinReason reason = JoinReason::Target;
        };

        struct PullEstimateInput
        {
            uint32_t targetGuid = 0;
            int32_t partyLevel = 60;
            float aggroRate = 1.0f;
            bool isRaid = false;
            Vec3 standPos{};
            bool hasFightPos = false;
            Vec3 fightPos{};
            std::vector<Vec3> walkPath;
            std::vector<Vec3> tankWalkPath;
            std::vector<Vec3> dragPath;
            std::vector<AggroMob> mobs;
        };

        class AggroRingEstimator
        {
        public:
            static constexpr float kRingYd = 20.0f;
            static constexpr float kAssistFloorYd = 10.0f;
            static constexpr float kFloorDzYd = 12.0f;
            static constexpr float kWalkSpreadYd = 3.0f;
            static constexpr float kTankSpreadYd = 1.5f;
            static constexpr float kStandSpreadPartyYd = 3.0f;
            static constexpr float kStandSpreadRaidYd = 10.0f;
            static constexpr float kWalkSampleYd = 2.0f;
            static constexpr float kDragSampleYd = 4.0f;
            static constexpr std::size_t kMaxPullBodies = 80;

            static float ComputeAggroReach(float detectionYd, int32_t mobLevel, int32_t partyLevel, float aggroRate);
            static std::vector<PullEstimateMember> Estimate(PullEstimateInput const& input);
        };

        // =========================================================================
        // 4. AoE Loose-Mob Veto, Pre-Pull CC & Tank-First Safety Gates
        // =========================================================================
        struct NearbyMobState
        {
            uint32_t guid = 0;
            Vec3 pos{};
            bool engaged = false;
            bool hostile = true;
            bool isBoss = false;
            bool isPullTarget = false;
            bool isTankTarget = false;
            bool noCc = false;
            bool killFirst = false;
            bool ccAlways = false;
            float hpPct = 100.0f;
        };

        class CombatSafetyGate
        {
        public:
            static constexpr std::size_t kBigPackThreshold = 5;
            static constexpr float kCcLowHpPct = 30.0f;
            static constexpr float kLooseGraceS = 3.0f;
            static constexpr float kStickThreatSharePct = 50.0f;
            static constexpr float kSwitchThreatLead = 25.0f;

            // Returns false if any unengaged hostile lies within spellRadiusYd of center.
            static bool CanUseAoeOrFear(Vec3 const& center, float spellRadiusYd,
                                        std::vector<NearbyMobState> const& mobs,
                                        uint32_t* outBlockingMobGuid = nullptr);

            // Returns true when pack size >= 5 or any mob has ccAlways.
            static bool ShouldPrePullCc(std::vector<NearbyMobState> const& pack);

            // Returns true if the mob is eligible for reactive or pre-pull CC.
            static bool CanCrowdControl(NearbyMobState const& mob);

            // Tank target switch hysteresis: keep current target if threat share >= 50%,
            // else require challenger lead >= 25 points (unless healer is attacked).
            static bool ShouldTankSwitchTarget(float currentThreatSharePct, float challengerLead,
                                               bool challengerHittingHealer);
        };

        // =========================================================================
        // 5. Role-Aware Rest, Healer Triage, Dispel & Rez-Decline Policies
        // =========================================================================
        struct TriageCandidate
        {
            uint32_t guid = 0;
            float hpPct = 100.0f;
            float distYd = 0.0f;
            float incomingHealPct = 0.0f;
            float hpLostLast3sPct = 0.0f;
            bool isTank = false;
        };

        class RestAndTriagePolicy
        {
        public:
            static constexpr float kOocEatPct = 85.0f;
            static constexpr float kOocDrinkPct = 65.0f;
            static constexpr float kOocHealerDrinkPct = 80.0f;
            static constexpr float kCombatPotionHpPct = 25.0f;
            static constexpr float kCombatBandageHpPct = 45.0f;
            static constexpr float kBandageQuietSeconds = 4.0f;
            static constexpr float kBurstDamage3sPct = 25.0f;
            static constexpr float kDispelUrgentManaPct = 20.0f;
            static constexpr float kDispelPlainManaPct = 40.0f;
            static constexpr uint32_t kMaxRezDeclines = 3;
            static constexpr uint64_t kRezSkipMs = 300000; // 5 minutes

            static bool ShouldEatOoc(float hpPct);
            static bool ShouldDrinkOoc(float manaPct, bool isHealer);
            static bool ShouldUseBandage(float hpPct, float secondsSinceDamage);
            static bool ShouldUseCombatPotion(float hpPct);
            static bool IsBurstDamage(float hpLostLast3sPct);
            static float ScoreHealTarget(TriageCandidate const& candidate);
            static bool CanDispelAura(uint32_t auraSpellId, bool isUrgentCc, float manaPct,
                                      std::unordered_set<uint32_t> const& noDispelBlacklist);

            void RecordRezDecline(uint32_t targetGuid, uint64_t nowMs);
            void ClearRezDeclines(uint32_t targetGuid);
            bool IsRezSkipped(uint32_t targetGuid, uint64_t nowMs) const;

        private:
            struct RezState
            {
                uint32_t declines = 0;
                uint64_t skipUntilMs = 0;
            };
            std::unordered_map<uint32_t, RezState> m_rezStates;
        };
    } // namespace MindIntegrity
} // namespace AzerothFriend

#endif // MOD_AZEROTH_FRIEND_MIND_INTEGRITY_H
