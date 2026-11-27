#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendPlayerbot.h"
#include "Movement/MotionMaster.h"
#include "ObjectAccessor.h"
#include <cmath>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace AzerothFriendAiControl
{
    namespace
    {
        std::unordered_map<uint32, LeaseInfo> _leases;
        std::mutex _mutex;

        PlayerbotAI* GetVerifiedAi(Player* bot)
        {
#if HAVE_TORTOISEBOTS
            if (!bot)
                return nullptr;
            PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
            if (!ai)
                return nullptr;
            std::string denyReason;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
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

        std::string JoinStrategies(std::vector<std::string> const& strategies)
        {
            std::ostringstream ss;
            for (size_t i = 0; i < strategies.size(); ++i)
            {
                if (strategies[i].empty())
                    continue;

                if (ss.tellp() > 0)
                    ss << ",";

                ss << "+" << strategies[i];
            }
            return ss.str();
        }

        void SuspendAutonomy(PlayerbotAI* ai, std::string const& strategyMode)
        {
            if (!ai)
                return;

            if (strategyMode == "clear")
            {
                for (BotState state : { BotState::BOT_STATE_COMBAT, BotState::BOT_STATE_NON_COMBAT, BotState::BOT_STATE_DEAD })
                    ai->ClearStrategies(state);
                return;
            }

            if (strategyMode == "passive_stay")
            {
                for (BotState state : { BotState::BOT_STATE_COMBAT, BotState::BOT_STATE_NON_COMBAT, BotState::BOT_STATE_DEAD })
                    ai->ChangeStrategy("+passive,+stay", state);
                return;
            }

            ai->ClearStrategies(BotState::BOT_STATE_NON_COMBAT);
            ai->ResetStrategies(true);
        }

        void ApplyLeaseMode(PlayerbotAI* ai, std::string const& mode)
        {
            if (!ai)
                return;

            if (mode == "combat" || mode == "grind")
            {
                ai->ClearStrategies(BotState::BOT_STATE_NON_COMBAT);
                ai->ChangeStrategy("+follow,+grind,+loot,+gather,-stay", BotState::BOT_STATE_NON_COMBAT);
                return;
            }

            if (mode == "travel" || mode == "follow")
            {
                ai->ClearStrategies(BotState::BOT_STATE_NON_COMBAT);
                ai->ChangeStrategy("+travel,+follow,-stay,-emote", BotState::BOT_STATE_NON_COMBAT);
                return;
            }

            if (mode == "idle" || mode == "stay" || mode == "hold")
            {
                ai->ClearStrategies(BotState::BOT_STATE_NON_COMBAT);
                ai->ChangeStrategy("+stay,-follow", BotState::BOT_STATE_NON_COMBAT);
                return;
            }

            if (mode == "social" || mode == "rpg")
            {
                ai->ClearStrategies(BotState::BOT_STATE_NON_COMBAT);
                ai->ChangeStrategy("+rpg,-grind", BotState::BOT_STATE_NON_COMBAT);
                return;
            }

            if (mode == "guard")
            {
                ai->ClearStrategies(BotState::BOT_STATE_NON_COMBAT);
                ai->ChangeStrategy("+guard", BotState::BOT_STATE_NON_COMBAT);
                return;
            }

            if (mode == "default")
            {
                ai->ResetStrategies(true);
                return;
            }

            SuspendAutonomy(ai, sAzerothFriendConfig->leaseStrategyMode);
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

        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _leases.find(botGuid);
            if (it != _leases.end() && it->second.leased && now < it->second.expires)
            {
                it->second.expires = now + durationSeconds;
                it->second.durationSeconds = durationSeconds;
                return true;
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

        LeaseInfo lease;
        lease.leased = true;
        lease.expires = now + durationSeconds;
        lease.durationSeconds = durationSeconds;
        lease.mode = "hold";
        lease.nonCombat = CopyStrategies(ai, BotState::BOT_STATE_NON_COMBAT);
        lease.combat = CopyStrategies(ai, BotState::BOT_STATE_COMBAT);
        lease.dead = CopyStrategies(ai, BotState::BOT_STATE_DEAD);

        {
            std::lock_guard<std::mutex> lock(_mutex);
            _leases[botGuid] = lease;
        }

        SuspendAutonomy(ai, sAzerothFriendConfig->leaseStrategyMode);

        if (bot->GetMotionMaster())
        {
            bot->GetMotionMaster()->Clear(false);
            bot->StopMoving();
        }

        if (sAzerothFriendConfig->debug)
        {
            AF_LOG_DEBUG("[AzerothFriend] Lease acquired for {} ({}s, mode: {}, snapshot: {} NC / {} CBT strategies)",
                         bot->GetName(), durationSeconds, sAzerothFriendConfig->leaseStrategyMode,
                         lease.nonCombat.size(), lease.combat.size());
        }
        return true;
#else
        if (reason)
            *reason = "playerbots_not_compiled";
        return false;
#endif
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

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _leases.find(botGuid);
            if (it != _leases.end())
                it->second.mode = mode;
        }

#if HAVE_TORTOISEBOTS
        ApplyLeaseMode(GetVerifiedAi(bot), mode);
#endif
        return true;
    }

    void Release(Player* bot, std::string const& reason, bool retainStrategies)
    {
        if (!bot)
            return;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        LeaseInfo lease;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _leases.find(botGuid);
            if (it == _leases.end())
                return;

            lease = it->second;
            _leases.erase(it);
        }

#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (ai && lease.leased)
        {
            bool const isModeHandoff = retainStrategies;
            if (!isModeHandoff)
            {
                BotState const states[3] = { BotState::BOT_STATE_COMBAT, BotState::BOT_STATE_NON_COMBAT, BotState::BOT_STATE_DEAD };
                std::vector<std::string> const* snapshots[3] = { &lease.combat, &lease.nonCombat, &lease.dead };

                for (size_t i = 0; i < 3; ++i)
                {
                    ai->ClearStrategies(states[i]);
                    std::string const spec = JoinStrategies(*snapshots[i]);
                    if (!spec.empty())
                        ai->ChangeStrategy(spec, states[i]);
                }
            }

            if (sAzerothFriendConfig->debug)
            {
                AF_LOG_DEBUG("[AzerothFriend] Lease released for {} ({}) - strategies {}",
                             bot->GetName(), reason.empty() ? "plan finished" : reason,
                             isModeHandoff ? "retained" : "restored");
            }
        }
#else
        (void)lease;
        (void)reason;
        (void)retainStrategies;
#endif
    }

    bool IsLeased(Player* bot)
    {
        if (!bot)
            return false;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        time_t const now = time(nullptr);
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _leases.find(botGuid);
        if (it == _leases.end() || !it->second.leased)
            return false;

        return now < it->second.expires;
    }

    bool IsLeasedGuid(uint32 botGuid)
    {
        time_t const now = time(nullptr);
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _leases.find(botGuid);
        return it != _leases.end() && it->second.leased && now < it->second.expires;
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
            if (it != _leases.end() && it->second.leased)
            {
                uint32 const remaining = static_cast<uint32>(now < it->second.expires ? (it->second.expires - now) : 0);
                ss << " | lease=MODE:" << it->second.mode
                   << " remaining=" << remaining << "s"
                   << " snapshot(NC=" << it->second.nonCombat.size()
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
        if (!bot || !bot->IsInWorld())
            return true;

#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = GetVerifiedAi(bot))
        {
            if (Player* master = ai->GetLiveMaster())
            {
                if (!master->IsInWorld())
                    return true;

                if (master->IsMounted())
                    return false;

                if (master->GetMap() != bot->GetMap())
                    return false;

                if (bot->GetDistance(master) > maxDistance)
                    return false;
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
                if (pair.second.leased && now >= pair.second.expires)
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
                Release(bot, "module shutdown");
        }

        std::lock_guard<std::mutex> lock(_mutex);
        _leases.clear();
    }
}
