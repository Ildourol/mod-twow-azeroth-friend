#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendPlayerbot.h"
#if HAVE_TORTOISEBOTS
#include "ai/playerbot/strategy/values/PositionValue.h"
#endif
#include "Movement/MotionMaster.h"
#include "ObjectAccessor.h"
#include <cctype>
#include <cmath>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace AzerothFriendAiControl
{
    namespace
    {
        struct NpcHoldInfo
        {
            time_t expires = 0;
            bool hadStay = false;
            std::string previousMovement;
        };

        std::unordered_map<uint32, LeaseInfo> _leases;
        std::mutex _mutex;
        std::unordered_map<uint32, NpcHoldInfo> _npcHolds;
        std::mutex _npcHoldMutex;

        bool IsLeaseActive(LeaseInfo const& lease, time_t now)
        {
            return lease.leased && (lease.claimHeld || now < lease.expires);
        }

        PlayerbotAI* GetVerifiedAi(Player* bot)
        {
#if HAVE_TORTOISEBOTS
            if (!bot)
                return nullptr;
            PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
            if (!ai || !ai->GetAiObjectContext())
                return nullptr;
            Player* master = ai->GetLiveMaster();
            if (!master)
                master = ai->GetGroupMaster();
            std::string denyReason;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, denyReason))
                return nullptr;
            return ai;
#else
            (void)bot;
            return nullptr;
#endif
        }

#if HAVE_TORTOISEBOTS
        std::vector<std::string> CopyStrategies(PlayerbotAI* ai, BotState state)
        {
            std::vector<std::string> out;
            if (!ai)
                return out;
            for (std::string_view sv : ai->GetStrategies(state))
                out.emplace_back(sv);
            return out;
        }

        std::string JoinStrategies(std::vector<std::string> const& strategies, bool freeRoam)
        {
            std::ostringstream ss;
            for (std::string const& strategy : strategies)
            {
                if (strategy.empty() || (freeRoam && strategy == "follow"))
                    continue;

                if (ss.tellp() > 0)
                    ss << ",";

                ss << "+" << strategy;
            }
            return ss.str();
        }

        void SetStayPosition(PlayerbotAI* ai, Player* bot)
        {
            if (!ai || !bot || !bot->IsInWorld())
                return;
            float const x = bot->GetPositionX();
            float const y = bot->GetPositionY();
            float const z = bot->GetPositionZ();
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
                return;
            if (ai::AiObjectContext* ctx = ai->GetAiObjectContext())
            {
                if (auto* posVal = ctx->GetValue<ai::PositionMap&>("position"))
                {
                    ai::PositionMap& posMap = posVal->Get();
                    posMap["stay"].Set(x, y, z, bot->GetMapId());
                    posMap["return"].Set(x, y, z, bot->GetMapId());
                    posMap["random"].Reset();
                }
            }
        }

        void SuspendAutonomy(PlayerbotAI* ai, Player* bot, std::string const& strategyMode)
        {
            if (!ai)
                return;

            if (strategyMode == "clear")
            {
                ai->ClearStrategies(BotState::BOT_STATE_ALL);
                return;
            }

            if (strategyMode == "passive_stay")
            {
                ai->SetMovementStrategy("stay");
                SetStayPosition(ai, bot);
                ai->ChangeStrategy("+passive", BotState::BOT_STATE_ALL);
                return;
            }

            // Avoid heavy ResetStrategies(true) (DB reload + full 4-engine teardown) on every lease.
            // Suspend only non-combat autonomy and movement reactions; Release() restores the snapshot.
            ai->ClearStrategies(BotState::BOT_STATE_NON_COMBAT);
            ai->ChangeStrategy("-follow,-wander,-guard,-stay", BotState::BOT_STATE_REACTION);
        }

        void ApplyLeaseMode(PlayerbotAI* ai, Player* bot, std::string const& mode)
        {
            if (!ai)
                return;

            // Combat, travel, idle, social, and automatic posture modes no longer strip or
            // override TortoiseBots' default co/nc strategies; automation runs on AI defaults.
            if (mode == "combat" || mode == "grind" ||
                mode == "travel" || mode == "follow" ||
                mode == "idle" || mode == "social" || mode == "rpg" ||
                mode == "automatic" || mode == "auto")
                return;

            if (mode == "stay" || mode == "hold")
            {
                ai->SetMovementStrategy("stay");
                SetStayPosition(ai, bot);
                return;
            }

            if (mode == "guard")
            {
                ai->SetMovementStrategy("guard");
                return;
            }

            if (mode == "default")
            {
                ai->ResetStrategies(true);
                return;
            }

            SuspendAutonomy(ai, bot, sAzerothFriendConfig->leaseStrategyMode);
        }
#endif
    }

    bool Acquire(Player* bot, uint32 durationSeconds, std::string* reason)
    {
        if (!bot || !bot->IsInWorld())
        {
            if (reason)
                *reason = "bot_not_in_world";
            return false;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        time_t const now = time(nullptr);

        bool hasExistingLease = false;
        LeaseInfo existingLease;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _leases.find(botGuid);
            if (it != _leases.end() && it->second.leased)
            {
                // Claim-held leases are persistent and must not be downgraded to a
                // timed expiry by ordinary refresh callers.
                if (it->second.claimHeld)
                    return true;

                if (now < it->second.expires)
                {
                    it->second.expires = now + durationSeconds;
                    it->second.durationSeconds = durationSeconds;
                    return true;
                }
                // Preserve the original pre-lease strategy snapshot if an expired lease was not yet swept.
                hasExistingLease = true;
                existingLease = it->second;
            }
        }

        if (!sAzerothFriendConfig->leaseEnable)
        {
            if (reason)
                *reason = "lease_disabled";
            return false;
        }

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
        {
            if (reason)
                *reason = "no_owned_playerbot_ai";
            return false;
        }

        LeaseInfo lease = hasExistingLease ? existingLease : LeaseInfo{};
        lease.leased = true;
        lease.expires = now + durationSeconds;
        lease.durationSeconds = durationSeconds;
        if (!hasExistingLease)
        {
            lease.mode = "hold";
            lease.nonCombat = CopyStrategies(ai, BotState::BOT_STATE_NON_COMBAT);
            lease.combat = CopyStrategies(ai, BotState::BOT_STATE_COMBAT);
            lease.dead = CopyStrategies(ai, BotState::BOT_STATE_DEAD);
            lease.reaction = CopyStrategies(ai, BotState::BOT_STATE_REACTION);
        }

        {
            std::lock_guard<std::mutex> lock(_mutex);
            _leases[botGuid] = lease;
        }

        SuspendAutonomy(ai, bot, sAzerothFriendConfig->leaseStrategyMode);

        if (bot->GetMotionMaster())
        {
            bot->GetMotionMaster()->Clear(false);
            bot->StopMoving();
        }

        if (sAzerothFriendConfig->debug)
        {
            AF_LOG_DEBUG("[AzerothFriend] Lease acquired for {} ({}s, mode: {}, snapshot: {} NC / {} CBT strategies)",
                         bot->GetName() ? bot->GetName() : "", durationSeconds, sAzerothFriendConfig->leaseStrategyMode,
                         lease.nonCombat.size(), lease.combat.size());
        }
        return true;
#else
        if (reason)
            *reason = "playerbots_not_compiled";
        return false;
#endif
    }

    bool AcquireClaim(Player* bot, std::string* reason)
    {
        if (!bot || !bot->IsInWorld())
        {
            if (reason)
                *reason = "bot_not_in_world";
            return false;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        time_t const now = time(nullptr);

        bool hasExistingLease = false;
        bool upgradedExistingLease = false;
        LeaseInfo existingLease;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _leases.find(botGuid);
            if (it != _leases.end() && it->second.leased)
            {
                if (it->second.claimHeld)
                    return true;

                if (now < it->second.expires)
                {
                    // Upgrade an ordinary timed lease into the persistent claim lease
                    // while keeping its original strategy snapshot for final release.
                    existingLease = it->second;
                    it->second.claimHeld = true;
                    it->second.expires = 0;
                    it->second.durationSeconds = 0;
                    upgradedExistingLease = true;
                }
                else
                {
                    // Preserve the original pre-lease strategy snapshot if an expired lease was not yet swept.
                    hasExistingLease = true;
                    existingLease = it->second;
                }
            }
        }

        if (upgradedExistingLease)
        {
            if (sAzerothFriendConfig->debug)
            {
                AF_LOG_DEBUG("[AzerothFriend] Claim lease acquired for {} (upgraded existing lease, mode: {})",
                             bot->GetName() ? bot->GetName() : "", existingLease.mode);
            }
            return true;
        }

        if (!sAzerothFriendConfig->leaseEnable)
        {
            if (reason)
                *reason = "lease_disabled";
            return false;
        }

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
        {
            if (reason)
                *reason = "no_owned_playerbot_ai";
            return false;
        }

        LeaseInfo lease = hasExistingLease ? existingLease : LeaseInfo{};
        lease.leased = true;
        lease.claimHeld = true;
        lease.expires = 0;
        lease.durationSeconds = 0;
        if (!hasExistingLease)
        {
            lease.mode = "hold";
            lease.nonCombat = CopyStrategies(ai, BotState::BOT_STATE_NON_COMBAT);
            lease.combat = CopyStrategies(ai, BotState::BOT_STATE_COMBAT);
            lease.dead = CopyStrategies(ai, BotState::BOT_STATE_DEAD);
            lease.reaction = CopyStrategies(ai, BotState::BOT_STATE_REACTION);
        }

        {
            std::lock_guard<std::mutex> lock(_mutex);
            _leases[botGuid] = lease;
        }

        SuspendAutonomy(ai, bot, sAzerothFriendConfig->leaseStrategyMode);

        if (bot->GetMotionMaster())
        {
            bot->GetMotionMaster()->Clear(false);
            bot->StopMoving();
        }

        if (sAzerothFriendConfig->debug)
        {
            AF_LOG_DEBUG("[AzerothFriend] Claim lease acquired for {} (persistent, mode: {}, snapshot: {} NC / {} CBT strategies)",
                         bot->GetName() ? bot->GetName() : "", lease.mode,
                         lease.nonCombat.size(), lease.combat.size());
        }
        return true;
#else
        (void)hasExistingLease;
        (void)existingLease;
        if (reason)
            *reason = "playerbots_not_compiled";
        return false;
#endif
    }

    bool NormalizeOwnerActionMode(std::string const& rawMode, std::string& outCanonicalMode)
    {
        size_t start = 0;
        size_t end = rawMode.size();
        while (start < end && std::isspace(static_cast<unsigned char>(rawMode[start])))
            ++start;
        while (end > start && std::isspace(static_cast<unsigned char>(rawMode[end - 1])))
            --end;

        std::string normalized;
        normalized.reserve(end - start);
        for (size_t i = start; i < end; ++i)
            normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(rawMode[i]))));

        if (normalized == "auto")
            normalized = "automatic";

        if (normalized != "combat" &&
            normalized != "travel" &&
            normalized != "idle" &&
            normalized != "social" &&
            normalized != "automatic")
        {
            outCanonicalMode.clear();
            return false;
        }

        outCanonicalMode = std::move(normalized);
        return true;
    }

    bool IsSupportedOwnerActionMode(std::string const& mode)
    {
        std::string canonical;
        return NormalizeOwnerActionMode(mode, canonical);
    }

    bool ApplyMode(Player* bot, std::string const& mode, std::string* reason)
    {
        if (!bot)
        {
            if (reason)
                *reason = "no_bot";
            return false;
        }

        if (!Acquire(bot, sAzerothFriendConfig->leaseRefreshSeconds, reason))
            return false;

        std::string effectiveMode = mode;
        std::string canonicalMode;
        if (NormalizeOwnerActionMode(mode, canonicalMode))
            effectiveMode = canonicalMode;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _leases.find(botGuid);
            if (it != _leases.end())
                it->second.mode = effectiveMode;
        }

#if HAVE_TORTOISEBOTS
        ApplyLeaseMode(GetVerifiedAi(bot), bot, effectiveMode);
#endif
        return true;
    }

    bool ApplyOwnerMode(Player* bot, std::string const& mode)
    {
#if HAVE_TORTOISEBOTS
        std::string canonicalMode;
        if (!NormalizeOwnerActionMode(mode, canonicalMode))
            return false;
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;
        ClearNpcHold(bot, "set_action_mode");
        // Owner action-mode changes replace any active lease, including a claim lease,
        // matching the pre-claim-lease handoff semantics.
        ReleaseClaim(bot, "owner changed action mode");
        Release(bot, "owner changed action mode", false);
        ApplyLeaseMode(ai, bot, canonicalMode);
        return true;
#else
        (void)bot;
        (void)mode;
        return false;
#endif
    }

    namespace
    {
        enum class LeaseReleaseScope
        {
            OrdinaryOnly,
            ClaimOnly,
            Any
        };

        bool ReleaseLeaseInternal(Player* bot, std::string const& reason,
                                  bool retainStrategies, LeaseReleaseScope scope)
        {
            if (!bot)
                return false;

            uint32 const botGuid = bot->GetObjectGuid().GetCounter();
            LeaseInfo lease;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                auto it = _leases.find(botGuid);
                if (it == _leases.end())
                    return false;

                bool const claimHeld = it->second.claimHeld;
                if (scope == LeaseReleaseScope::OrdinaryOnly && claimHeld)
                    return false;
                if (scope == LeaseReleaseScope::ClaimOnly && !claimHeld)
                    return false;

                lease = it->second;
                _leases.erase(it);
            }

#if HAVE_TORTOISEBOTS
            PlayerbotAI* ai = bot->IsInWorld() ? PlayerbotAIStorage::Instance().GetAI(bot) : nullptr;
            if (ai && lease.leased)
            {
                bool const isModeHandoff = retainStrategies;
                if (!isModeHandoff)
                {
                    BotState const states[4] = {
                        BotState::BOT_STATE_COMBAT,
                        BotState::BOT_STATE_NON_COMBAT,
                        BotState::BOT_STATE_DEAD,
                        BotState::BOT_STATE_REACTION
                    };
                    std::vector<std::string> const* snapshots[4] = {
                        &lease.combat,
                        &lease.nonCombat,
                        &lease.dead,
                        &lease.reaction
                    };

                    // A finished lease must not restore the owner's tether in free roam.
                    bool const freeRoam = sAzerothFriendConfig->autonomyFreeRoam;
                    for (size_t i = 0; i < 4; ++i)
                    {
                        ai->ClearStrategies(states[i]);
                        std::string const spec = JoinStrategies(*snapshots[i], freeRoam);
                        if (!spec.empty())
                            ai->ChangeStrategy(spec, states[i]);
                    }
                }

                if (sAzerothFriendConfig->debug)
                {
                    AF_LOG_DEBUG("[AzerothFriend] Lease released for {} ({}) - strategies {}",
                                 bot->GetName() ? bot->GetName() : "", reason.empty() ? "plan finished" : reason,
                                 isModeHandoff ? "retained" : "restored");
                }
            }
#else
            (void)lease;
            (void)reason;
            (void)retainStrategies;
#endif
            return true;
        }
    }

    void Release(Player* bot, std::string const& reason, bool retainStrategies)
    {
        // Ordinary timed-lease releases must not tear down a live manual claim.
        ReleaseLeaseInternal(bot, reason, retainStrategies, LeaseReleaseScope::OrdinaryOnly);
    }

    bool ReleaseClaim(Player* bot, std::string const& reason)
    {
        return ReleaseLeaseInternal(bot, reason, false, LeaseReleaseScope::ClaimOnly);
    }

    bool ReleaseClaimGuid(uint32 botGuid)
    {
        if (!botGuid)
            return false;

        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _leases.find(botGuid);
        if (it == _leases.end() || !it->second.claimHeld)
            return false;

        _leases.erase(it);
        return true;
    }

    bool IsLeased(Player* bot)
    {
        if (!bot)
            return false;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        time_t const now = time(nullptr);
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _leases.find(botGuid);
        if (it == _leases.end())
            return false;

        return IsLeaseActive(it->second, now);
    }

    bool IsLeasedGuid(uint32 botGuid)
    {
        time_t const now = time(nullptr);
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _leases.find(botGuid);
        return it != _leases.end() && IsLeaseActive(it->second, now);
    }

    std::string GetMode(Player* bot)
    {
        if (!bot)
            return "none";

        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _leases.find(bot->GetObjectGuid().GetCounter());
        if (it == _leases.end())
            return "none";

        return it->second.mode;
    }

    std::string Describe(Player* bot)
    {
        if (!bot)
            return "no bot";

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        time_t const now = time(nullptr);

        std::ostringstream ss;
        ss << "bot=" << bot->GetName() << " guid=" << botGuid;

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        ss << " | playerbot_ai=" << (ai ? "yes" : "no");
        if (ai)
        {
            std::set<std::string> supportedActions;
            if (ai->GetAiObjectContext())
                ai->GetAiObjectContext()->GetSupportedActions(supportedActions);

            ss << " | strategies NC=" << ai->GetStrategies(BotState::BOT_STATE_NON_COMBAT).size()
               << " CBT=" << ai->GetStrategies(BotState::BOT_STATE_COMBAT).size()
               << " | supported_actions=" << supportedActions.size();
        }
#else
        ss << " | playerbot_ai=not_compiled";
#endif

        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _leases.find(botGuid);
            if (it != _leases.end() && IsLeaseActive(it->second, now))
            {
                ss << " | lease=MODE:" << it->second.mode;
                if (it->second.claimHeld)
                    ss << " remaining=claim-held";
                else
                {
                    uint32 const remaining = static_cast<uint32>(now < it->second.expires ? (it->second.expires - now) : 0);
                    ss << " remaining=" << remaining << "s";
                }
                ss << " snapshot(NC=" << it->second.nonCombat.size()
                   << ",CBT=" << it->second.combat.size() << ")";
            }
            else
            {
                ss << " | lease=none";
            }
        }

        return ss.str();
    }

    bool IsInCombatSupremacy(Player* bot)
    {
        if (!bot || !bot->IsInWorld())
            return false;

        if (bot->IsInCombat())
            return true;

#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = GetVerifiedAi(bot))
        {
            if (Player* master = ai->GetLiveMaster())
            {
                if (master->IsInWorld() && master->IsInCombat())
                    return true;
            }
        }
#endif
        return false;
    }

    bool CheckOwnerTether(Player* bot, float maxDistance)
    {
        if (sAzerothFriendConfig->autonomyFreeRoam || !bot || !bot->IsInWorld())
            return true;

#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = GetVerifiedAi(bot))
        {
            if (Player* master = ai->GetLiveMaster())
            {
                if (!master->IsInWorld())
                    return true;

                if (master->IsMounted())
                {
                    ClearNpcHold(bot, "owner_mounted");
                    return false;
                }

                if (master->GetMap() != bot->GetMap())
                {
                    ClearNpcHold(bot, "owner_map_changed");
                    return false;
                }

                if (bot->GetDistance(master) > maxDistance)
                {
                    ClearNpcHold(bot, "owner_tether_exceeded");
                    return false;
                }
            }
        }
#else
        (void)maxDistance;
#endif
        return true;
    }

    namespace
    {
        struct MasterIdleState
        {
            float lastX = 0.0f;
            float lastY = 0.0f;
            time_t stationarySince = 0;
            time_t lastRoutineTrigger = 0;
        };

        std::unordered_map<uint32, MasterIdleState> _masterIdleStates;
        std::mutex _idleMutex;
    }

    void NotifyMasterMoved(uint32 masterGuid)
    {
        if (!masterGuid)
            return;
        std::lock_guard<std::mutex> lock(_idleMutex);
        _masterIdleStates.erase(masterGuid);
    }

    uint8 GetDowntimeRoutine(Player* bot)
    {
        if (!bot || !bot->IsInWorld())
            return 0;

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return 0;

        Player* master = ai->GetLiveMaster();
        if (!master || !master->IsInWorld() || master->IsInCombat() || bot->IsInCombat())
            return 0;

        uint32 const masterGuid = master->GetObjectGuid().GetCounter();
        time_t const now = time(nullptr);

        {
            std::lock_guard<std::mutex> lock(_idleMutex);
            auto& state = _masterIdleStates[masterGuid];
            float const dx = master->GetPositionX() - state.lastX;
            float const dy = master->GetPositionY() - state.lastY;
            float const moved = std::sqrt(dx * dx + dy * dy);

            if (moved > 3.0f || state.stationarySince == 0)
            {
                state.lastX = master->GetPositionX();
                state.lastY = master->GetPositionY();
                state.stationarySince = now;
                return 0;
            }

            if (now - state.stationarySince < 30)
                return 0;

            if (state.lastRoutineTrigger != 0 && (now - state.lastRoutineTrigger < 300))
                return 0;

            if (master->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING))
            {
                state.lastRoutineTrigger = now;
                return 1;
            }

            if (now - state.stationarySince >= 45)
            {
                state.lastRoutineTrigger = now;
                return 2;
            }
        }
#endif
        return 0;
    }

    void ReleaseExpired()
    {
        time_t const now = time(nullptr);
        std::vector<uint32> expired;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            for (auto const& pair : _leases)
            {
                if (pair.second.leased && !pair.second.claimHeld && now >= pair.second.expires)
                    expired.push_back(pair.first);
            }
        }

        for (uint32 botGuid : expired)
        {
            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid));
            if (bot)
                Release(bot, "lease expired");
            else
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _leases.erase(botGuid);
            }
        }

        std::vector<uint32> expiredHolds;
        {
            std::lock_guard<std::mutex> lock(_npcHoldMutex);
            for (auto const& pair : _npcHolds)
            {
                if (now >= pair.second.expires)
                    expiredHolds.push_back(pair.first);
            }
        }

        for (uint32 botGuid : expiredHolds)
        {
            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid));
            if (bot)
                ClearNpcHold(bot, "npc hold expired");
            else
            {
                std::lock_guard<std::mutex> lock(_npcHoldMutex);
                _npcHolds.erase(botGuid);
            }
        }
    }

    bool AcquireNpcHold(Player* bot, uint32 durationSeconds)
    {
        if (!bot || !bot->IsInWorld())
            return false;

        uint32 const effectiveDuration = durationSeconds > 0 ? durationSeconds : sAzerothFriendConfig->npcInteractHoldSeconds;
        if (effectiveDuration == 0)
            return false;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        time_t const now = time(nullptr);
        time_t const expires = now + static_cast<time_t>(effectiveDuration);

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        NpcHoldInfo hold;
        hold.expires = expires;
        {
            std::lock_guard<std::mutex> lock(_npcHoldMutex);
            auto it = _npcHolds.find(botGuid);
            if (it != _npcHolds.end())
            {
                // Preserve the original pre-hold snapshot until ClearNpcHold actually restores it,
                // even if the previous hold timer expired before ReleaseExpired() swept it.
                it->second.expires = expires;
            }
            else
            {
                if (ai)
                {
                    hold.hadStay = ai->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT) ||
                                   ai->HasStrategy("stay", BotState::BOT_STATE_REACTION);
                    if (ai->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT))
                        hold.previousMovement = "follow";
                    else if (ai->HasStrategy("wander", BotState::BOT_STATE_NON_COMBAT))
                        hold.previousMovement = "wander";
                    else if (ai->HasStrategy("guard", BotState::BOT_STATE_NON_COMBAT))
                        hold.previousMovement = "guard";
                    else if (hold.hadStay)
                        hold.previousMovement = "stay";
                    else
                        hold.previousMovement = ai->GetDefaultMovementStrategy();
                }
                _npcHolds[botGuid] = hold;
            }
        }

        if (ai)
        {
            ai->SetMovementStrategy("stay");
            SetStayPosition(ai, bot);
            ai->ChangeStrategy("+stay,-follow,-wander,-guard", BotState::BOT_STATE_NON_COMBAT);
            ai->ChangeStrategy("+stay,-follow,-wander,-guard", BotState::BOT_STATE_REACTION);
        }
#else
        {
            std::lock_guard<std::mutex> lock(_npcHoldMutex);
            _npcHolds[botGuid].expires = expires;
        }
#endif
        if (sAzerothFriendConfig->debug)
        {
            AF_LOG_DEBUG("[AzerothFriend] NPC dwell hold acquired for {} ({}s)",
                         bot->GetName() ? bot->GetName() : "", effectiveDuration);
        }
        return true;
    }

    bool HasActiveNpcHold(uint32 botGuid)
    {
        if (!botGuid)
            return false;
        time_t const now = time(nullptr);
        std::lock_guard<std::mutex> lock(_npcHoldMutex);
        auto it = _npcHolds.find(botGuid);
        return it != _npcHolds.end() && now < it->second.expires;
    }

    void ClearNpcHold(Player* bot, std::string const& reason)
    {
        if (!bot)
            return;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        NpcHoldInfo hold;
        bool existed = false;
        {
            std::lock_guard<std::mutex> lock(_npcHoldMutex);
            auto it = _npcHolds.find(botGuid);
            if (it != _npcHolds.end())
            {
                hold = it->second;
                _npcHolds.erase(it);
                existed = true;
            }
        }
        if (!existed)
            return;

#if HAVE_TORTOISEBOTS
        if (bot->IsInWorld() && !hold.hadStay)
        {
            if (PlayerbotAI* ai = GetVerifiedAi(bot))
            {
                ai->ChangeStrategy("-stay", BotState::BOT_STATE_NON_COMBAT);
                ai->ChangeStrategy("-stay", BotState::BOT_STATE_REACTION);
                ai->ChangeStrategy("-stay", BotState::BOT_STATE_COMBAT);
                if (!IsLeased(bot))
                {
                    std::string const restore = !hold.previousMovement.empty()
                        ? hold.previousMovement
                        : ai->GetDefaultMovementStrategy();
                    if (!restore.empty() && (!sAzerothFriendConfig->autonomyFreeRoam || restore != "follow"))
                        ai->SetMovementStrategy(restore);
                }
            }
        }
#else
        (void)hold;
#endif
        if (sAzerothFriendConfig->debug)
        {
            AF_LOG_DEBUG("[AzerothFriend] NPC dwell hold cleared for {} ({})",
                         bot->GetName() ? bot->GetName() : "", reason.empty() ? "cleared" : reason);
        }
    }

    void ClearNpcHoldGuid(uint32 botGuid)
    {
        if (!botGuid)
            return;
        std::lock_guard<std::mutex> lock(_npcHoldMutex);
        _npcHolds.erase(botGuid);
    }

    void ReleaseAll()
    {
        std::vector<uint32> guids;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            for (auto const& pair : _leases)
                guids.push_back(pair.first);
        }

        for (uint32 botGuid : guids)
        {
            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid));
            if (bot)
                ReleaseLeaseInternal(bot, "module shutdown", false, LeaseReleaseScope::Any);
        }

        {
            std::lock_guard<std::mutex> lock(_mutex);
            _leases.clear();
        }
        {
            std::lock_guard<std::mutex> lock(_npcHoldMutex);
            _npcHolds.clear();
        }
    }
}
