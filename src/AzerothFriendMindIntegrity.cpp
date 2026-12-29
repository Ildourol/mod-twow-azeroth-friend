#include "AzerothFriendMindIntegrity.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace AzerothFriend
{
    namespace MindIntegrity
    {
        namespace
        {
            float Dist2DSq(Vec3 const& a, Vec3 const& b)
            {
                float const dx = a.x - b.x;
                float const dy = a.y - b.y;
                return dx * dx + dy * dy;
            }

            float Dist3DSq(Vec3 const& a, Vec3 const& b)
            {
                float const dx = a.x - b.x;
                float const dy = a.y - b.y;
                float const dz = a.z - b.z;
                return dx * dx + dy * dy + dz * dz;
            }

            std::vector<Vec3> SamplePolyline(std::vector<Vec3> const& path, float stepYd, std::size_t maxSamples)
            {
                std::vector<Vec3> out;
                if (path.empty() || maxSamples == 0)
                    return out;

                out.push_back(path.front());
                if (path.size() == 1 || stepYd <= 0.0f)
                    return out;

                for (std::size_t i = 1; i < path.size() && out.size() < maxSamples; ++i)
                {
                    Vec3 const& a = path[i - 1];
                    Vec3 const& b = path[i];
                    float const segLen = std::sqrt(Dist3DSq(a, b));
                    if (segLen <= stepYd)
                    {
                        out.push_back(b);
                        continue;
                    }
                    int const steps = (std::max)(1, static_cast<int>(std::ceil(segLen / stepYd)));
                    for (int s = 1; s <= steps && out.size() < maxSamples; ++s)
                    {
                        float const t = static_cast<float>(s) / static_cast<float>(steps);
                        out.push_back(Vec3{
                            a.x + (b.x - a.x) * t,
                            a.y + (b.y - a.y) * t,
                            a.z + (b.z - a.z) * t
                        });
                    }
                }
                return out;
            }
        } // namespace

        // =========================================================================
        // 1. SpellHoldPolicy & LosOverrideCache
        // =========================================================================
        uint64_t SpellHoldPolicy::DefaultHoldMs(CastFailReason reason)
        {
            switch (reason)
            {
                case CastFailReason::Immune:         return 5000;
                case CastFailReason::NotReady:       return 500;
                case CastFailReason::NotInFront:     return 400;
                case CastFailReason::Interrupted:    return 300;
                case CastFailReason::Moving:         return 500;
                case CastFailReason::SelfBadTargets: return 10000;
                case CastFailReason::DispelRetry:    return 4000;
                case CastFailReason::InterruptRetry: return 3000;
                case CastFailReason::LineOfSight:    return 5000;
                case CastFailReason::None:
                default:                             return 0;
            }
        }

        void SpellHoldPolicy::RecordFailure(uint32_t botGuid, uint32_t spellOrAuraId, uint32_t targetGuid,
                                            CastFailReason reason, uint64_t nowMs, uint64_t overrideHoldMs)
        {
            uint64_t const holdMs = (overrideHoldMs > 0) ? overrideHoldMs : DefaultHoldMs(reason);
            if (holdMs == 0)
                return;
            HoldKey const key{botGuid, spellOrAuraId, targetGuid};
            uint64_t const expiresAt = nowMs + holdMs;
            auto it = m_holds.find(key);
            if (it == m_holds.end() || it->second < expiresAt)
                m_holds[key] = expiresAt;
        }

        bool SpellHoldPolicy::IsHeld(uint32_t botGuid, uint32_t spellOrAuraId, uint32_t targetGuid, uint64_t nowMs) const
        {
            HoldKey const key{botGuid, spellOrAuraId, targetGuid};
            auto it = m_holds.find(key);
            if (it == m_holds.end())
                return false;
            return nowMs < it->second;
        }

        void SpellHoldPolicy::ClearBot(uint32_t botGuid)
        {
            for (auto it = m_holds.begin(); it != m_holds.end(); )
            {
                if (it->first.botGuid == botGuid)
                    it = m_holds.erase(it);
                else
                    ++it;
            }
        }

        void SpellHoldPolicy::PruneExpired(uint64_t nowMs)
        {
            for (auto it = m_holds.begin(); it != m_holds.end(); )
            {
                if (nowMs >= it->second)
                    it = m_holds.erase(it);
                else
                    ++it;
            }
        }

        void LosOverrideCache::RecordBlocked(uint32_t botGuid, uint32_t targetGuid, Vec3 const& fromPos,
                                             uint64_t nowMs, uint64_t ttlMs)
        {
            uint64_t const expiresAt = nowMs + ttlMs;
            for (auto& e : m_entries)
            {
                if (e.botGuid == botGuid && e.targetGuid == targetGuid &&
                    Dist2DSq(e.fromPos, fromPos) <= (kBucketRadiusYd * kBucketRadiusYd))
                {
                    e.fromPos = fromPos;
                    e.expiresAtMs = (std::max)(e.expiresAtMs, expiresAt);
                    return;
                }
            }
            m_entries.push_back(Entry{botGuid, targetGuid, fromPos, expiresAt});
        }

        bool LosOverrideCache::IsBlockedNear(uint32_t botGuid, uint32_t targetGuid, Vec3 const& fromPos, uint64_t nowMs) const
        {
            float const rSq = kBucketRadiusYd * kBucketRadiusYd;
            for (auto const& e : m_entries)
            {
                if (e.botGuid == botGuid && e.targetGuid == targetGuid && nowMs < e.expiresAtMs &&
                    Dist2DSq(e.fromPos, fromPos) <= rSq)
                {
                    return true;
                }
            }
            return false;
        }

        bool LosOverrideCache::NeedsReposition(uint32_t botGuid, uint32_t targetGuid, Vec3 const& candidatePos, uint64_t nowMs) const
        {
            float const minSq = kMinRepositionYd * kMinRepositionYd;
            for (auto const& e : m_entries)
            {
                if (e.botGuid == botGuid && e.targetGuid == targetGuid && nowMs < e.expiresAtMs &&
                    Dist2DSq(e.fromPos, candidatePos) < minSq)
                {
                    return true;
                }
            }
            return false;
        }

        void LosOverrideCache::ClearBot(uint32_t botGuid)
        {
            m_entries.erase(
                std::remove_if(m_entries.begin(), m_entries.end(),
                               [botGuid](Entry const& e) { return e.botGuid == botGuid; }),
                m_entries.end());
        }

        void LosOverrideCache::PruneExpired(uint64_t nowMs)
        {
            m_entries.erase(
                std::remove_if(m_entries.begin(), m_entries.end(),
                               [nowMs](Entry const& e) { return nowMs >= e.expiresAtMs; }),
                m_entries.end());
        }

        // =========================================================================
        // 2. MoveLock
        // =========================================================================
        void MoveLock::Acquire(uint32_t botGuid, uint8_t priority, std::string const& reason, uint64_t expiresAtMs)
        {
            auto& lock = m_locks[botGuid];
            if (lock.depth == 0 || priority > lock.priority)
            {
                lock.priority = priority;
                lock.depth = 1;
                lock.expiresAtMs = expiresAtMs;
                lock.reason = reason;
            }
            else if (priority == lock.priority)
            {
                ++lock.depth;
                lock.expiresAtMs = (std::max)(lock.expiresAtMs, expiresAtMs);
            }
        }

        void MoveLock::Release(uint32_t botGuid, uint8_t priority)
        {
            auto it = m_locks.find(botGuid);
            if (it == m_locks.end())
                return;
            if (priority >= it->second.priority && it->second.depth > 0)
            {
                --it->second.depth;
                if (it->second.depth == 0)
                    m_locks.erase(it);
            }
        }

        bool MoveLock::IsLocked(uint32_t botGuid, uint8_t requesterPriority, uint64_t nowMs) const
        {
            auto it = m_locks.find(botGuid);
            if (it == m_locks.end())
                return false;
            if (it->second.depth == 0 || nowMs >= it->second.expiresAtMs)
                return false;
            return requesterPriority < it->second.priority;
        }

        void MoveLock::ClearBot(uint32_t botGuid)
        {
            m_locks.erase(botGuid);
        }

        // =========================================================================
        // 3. AggroRingEstimator (4-Stage Clean-Room Policy)
        // =========================================================================
        float AggroRingEstimator::ComputeAggroReach(float detectionYd, int32_t mobLevel, int32_t partyLevel, float aggroRate)
        {
            if (detectionYd < 1.0f || aggroRate <= 0.0f)
                return 0.0f;
            int32_t const diff = (std::max)(partyLevel - mobLevel, -25);
            float const rawReach = detectionYd - static_cast<float>(diff);
            float const minFloor = (std::min)(detectionYd, 5.0f);
            return (std::max)(rawReach, minFloor) * aggroRate;
        }

        std::vector<PullEstimateMember> AggroRingEstimator::Estimate(PullEstimateInput const& input)
        {
            std::vector<PullEstimateMember> result;
            std::unordered_set<uint32_t> added;
            std::unordered_map<uint32_t, std::size_t> byGuid;

            for (std::size_t i = 0; i < input.mobs.size(); ++i)
                byGuid[input.mobs[i].guid] = i;

            auto tryAdd = [&](uint32_t guid, JoinReason reason) -> bool {
                if (added.size() >= kMaxPullBodies)
                    return false;
                if (!added.insert(guid).second)
                    return false;
                result.push_back(PullEstimateMember{guid, reason});
                return true;
            };

            auto closePack = [&](uint32_t seedGuid) {
                auto it = byGuid.find(seedGuid);
                if (it == byGuid.end())
                    return;
                uint32_t const packId = input.mobs[it->second].packId;
                if (packId == 0)
                    return;
                for (auto const& mob : input.mobs)
                {
                    if (mob.packId == packId)
                        tryAdd(mob.guid, JoinReason::Pack);
                }
            };

            // Stage 1: Seed target & pack closure
            uint32_t targetFaction = 0;
            bool hasTarget = false;
            if (input.targetGuid != 0)
            {
                auto it = byGuid.find(input.targetGuid);
                if (it != byGuid.end())
                {
                    hasTarget = true;
                    targetFaction = input.mobs[it->second].faction;
                    tryAdd(input.targetGuid, JoinReason::Target);
                    closePack(input.targetGuid);
                }
            }

            // Stage 2: Proximity along walk, tank-walk, stand, fight points
            auto checkPoint = [&](Vec3 const& pt, float spreadYd, JoinReason reason) {
                for (auto const& mob : input.mobs)
                {
                    if (mob.noAggro || added.count(mob.guid) > 0)
                        continue;
                    if (std::fabs(mob.pos.z - pt.z) > kFloorDzYd)
                        continue;
                    float const reach = ComputeAggroReach(mob.detectionYd, mob.level, input.partyLevel, input.aggroRate) + spreadYd;
                    if (Dist3DSq(mob.pos, pt) <= (reach * reach))
                    {
                        if (tryAdd(mob.guid, reason))
                            closePack(mob.guid);
                    }
                }
            };

            auto const walkSamples = SamplePolyline(input.walkPath, kWalkSampleYd, 64);
            for (auto const& pt : walkSamples)
                checkPoint(pt, kWalkSpreadYd, JoinReason::Walk);

            auto const tankSamples = SamplePolyline(input.tankWalkPath, kWalkSampleYd, 64);
            for (auto const& pt : tankSamples)
                checkPoint(pt, kTankSpreadYd, JoinReason::TankWalk);

            float const standSpread = input.isRaid ? kStandSpreadRaidYd : kStandSpreadPartyYd;
            checkPoint(input.standPos, standSpread, JoinReason::Stand);
            if (input.hasFightPos)
                checkPoint(input.fightPos, standSpread, JoinReason::Fight);

            // Stage 3: Two-hop call-for-help ring
            float const ringDist = (std::max)(kRingYd, kAssistFloorYd);
            float const ringDistSq = ringDist * ringDist;
            std::vector<uint32_t> frontier;
            for (auto const& m : result)
                frontier.push_back(m.guid);

            for (int hop = 0; hop < 2 && !frontier.empty(); ++hop)
            {
                std::vector<uint32_t> nextFrontier;
                JoinReason const reason = (hop == 0) ? JoinReason::Ring1 : JoinReason::Ring2;
                for (uint32_t callerGuid : frontier)
                {
                    auto cit = byGuid.find(callerGuid);
                    if (cit == byGuid.end())
                        continue;
                    AggroMob const& caller = input.mobs[cit->second];
                    for (auto const& mob : input.mobs)
                    {
                        if (mob.noAggro || mob.noAssist || mob.faction != caller.faction)
                            continue;
                        if (added.count(mob.guid) > 0)
                            continue;
                        if (std::fabs(mob.pos.z - caller.pos.z) > kFloorDzYd)
                            continue;
                        if (Dist3DSq(mob.pos, caller.pos) <= ringDistSq)
                        {
                            std::size_t const before = result.size();
                            if (tryAdd(mob.guid, reason))
                            {
                                closePack(mob.guid);
                                for (std::size_t idx = before; idx < result.size(); ++idx)
                                    nextFrontier.push_back(result[idx].guid);
                            }
                        }
                    }
                }
                frontier.swap(nextFrontier);
            }

            // Stage 4: Drag sweep along pullback polyline (target faction only)
            if (hasTarget && !input.dragPath.empty())
            {
                auto const dragSamples = SamplePolyline(input.dragPath, kDragSampleYd, 64);
                for (auto const& pt : dragSamples)
                {
                    for (auto const& mob : input.mobs)
                    {
                        if (mob.noAggro || mob.faction != targetFaction || added.count(mob.guid) > 0)
                            continue;
                        if (std::fabs(mob.pos.z - pt.z) > kFloorDzYd)
                            continue;
                        if (Dist3DSq(mob.pos, pt) <= ringDistSq)
                        {
                            if (tryAdd(mob.guid, JoinReason::Drag))
                                closePack(mob.guid);
                        }
                    }
                }
            }

            return result;
        }

        // =========================================================================
        // 4. CombatSafetyGate
        // =========================================================================
        bool CombatSafetyGate::CanUseAoeOrFear(Vec3 const& center, float spellRadiusYd,
                                               std::vector<NearbyMobState> const& mobs,
                                               uint32_t* outBlockingMobGuid)
        {
            float const rSq = spellRadiusYd * spellRadiusYd;
            for (auto const& mob : mobs)
            {
                if (!mob.hostile || mob.engaged)
                    continue;
                if (std::fabs(mob.pos.z - center.z) > AggroRingEstimator::kFloorDzYd)
                    continue;
                if (Dist3DSq(mob.pos, center) <= rSq)
                {
                    if (outBlockingMobGuid)
                        *outBlockingMobGuid = mob.guid;
                    return false;
                }
            }
            return true;
        }

        bool CombatSafetyGate::ShouldPrePullCc(std::vector<NearbyMobState> const& pack)
        {
            if (pack.size() >= kBigPackThreshold)
                return true;
            for (auto const& mob : pack)
            {
                if (mob.ccAlways)
                    return true;
            }
            return false;
        }

        bool CombatSafetyGate::CanCrowdControl(NearbyMobState const& mob)
        {
            if (!mob.hostile || mob.isBoss || mob.isPullTarget || mob.isTankTarget || mob.noCc)
                return false;
            if (mob.killFirst && !mob.ccAlways)
                return false;
            if (mob.hpPct <= kCcLowHpPct)
                return false;
            return true;
        }

        bool CombatSafetyGate::ShouldTankSwitchTarget(float currentThreatSharePct, float challengerLead,
                                                      bool challengerHittingHealer)
        {
            if (challengerHittingHealer)
                return true;
            if (currentThreatSharePct >= kStickThreatSharePct)
                return false;
            return challengerLead >= kSwitchThreatLead;
        }

        // =========================================================================
        // 5. RestAndTriagePolicy
        // =========================================================================
        bool RestAndTriagePolicy::ShouldEatOoc(float hpPct)
        {
            return hpPct < kOocEatPct;
        }

        bool RestAndTriagePolicy::ShouldDrinkOoc(float manaPct, bool isHealer)
        {
            return manaPct < (isHealer ? kOocHealerDrinkPct : kOocDrinkPct);
        }

        bool RestAndTriagePolicy::ShouldUseBandage(float hpPct, float secondsSinceDamage)
        {
            return hpPct < kCombatBandageHpPct && secondsSinceDamage >= kBandageQuietSeconds;
        }

        bool RestAndTriagePolicy::ShouldUseCombatPotion(float hpPct)
        {
            return hpPct < kCombatPotionHpPct;
        }

        bool RestAndTriagePolicy::IsBurstDamage(float hpLostLast3sPct)
        {
            return hpLostLast3sPct >= kBurstDamage3sPct;
        }

        float RestAndTriagePolicy::ScoreHealTarget(TriageCandidate const& candidate)
        {
            float const effectiveHp = (std::max)(0.0f, candidate.hpPct - candidate.incomingHealPct);
            float const tankBonus = candidate.isTank ? 8.0f : 0.0f;
            return effectiveHp + (candidate.distYd / 10.0f) - tankBonus;
        }

        bool RestAndTriagePolicy::CanDispelAura(uint32_t auraSpellId, bool isUrgentCc, float manaPct,
                                                std::unordered_set<uint32_t> const& noDispelBlacklist)
        {
            if (noDispelBlacklist.count(auraSpellId) > 0)
                return false;
            float const minMana = isUrgentCc ? kDispelUrgentManaPct : kDispelPlainManaPct;
            return manaPct >= minMana;
        }

        void RestAndTriagePolicy::RecordRezDecline(uint32_t targetGuid, uint64_t nowMs)
        {
            auto& st = m_rezStates[targetGuid];
            ++st.declines;
            if (st.declines >= kMaxRezDeclines)
                st.skipUntilMs = nowMs + kRezSkipMs;
        }

        void RestAndTriagePolicy::ClearRezDeclines(uint32_t targetGuid)
        {
            m_rezStates.erase(targetGuid);
        }

        bool RestAndTriagePolicy::IsRezSkipped(uint32_t targetGuid, uint64_t nowMs) const
        {
            auto it = m_rezStates.find(targetGuid);
            if (it == m_rezStates.end())
                return false;
            return nowMs < it->second.skipUntilMs;
        }
    } // namespace MindIntegrity
} // namespace AzerothFriend
