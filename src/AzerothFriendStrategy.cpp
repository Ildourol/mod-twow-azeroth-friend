#include "AzerothFriendStrategy.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "Objects/Player.h"

#if HAVE_TORTOISEBOTS
#include "ai/playerbot/AiContextAugment.h"
#include "ai/playerbot/strategy/Action.h"
#include "ai/playerbot/strategy/AiObjectContext.h"
#include "ai/playerbot/strategy/Multiplier.h"
#include "ai/playerbot/strategy/NamedObjectContext.h"
#include "ai/playerbot/strategy/Strategy.h"
#include "ai/playerbot/LootObjectStack.h"
#include "Maps/Map.h"

#include <atomic>
#include <mutex>
#include <sstream>
#include <unordered_set>
#include <vector>

namespace
{
    std::atomic<bool> g_noHandouts{ true };
    std::atomic<bool> g_modelGroups{ true };

    std::mutex                   g_travelMutex;
    std::unordered_set<uint64_t> g_travelling;

    std::mutex                   g_enrolledMutex;
    std::unordered_set<uint64_t> g_enrolledBots;

    bool IsTravelling(Player* bot)
    {
        std::lock_guard<std::mutex> lock(g_travelMutex);
        return g_travelling.count(bot->GetObjectGuid().GetRawValue()) > 0;
    }

    bool IsBotEnrolledInternal(uint64_t botGuid)
    {
        std::lock_guard<std::mutex> lock(g_enrolledMutex);
        return g_enrolledBots.count(botGuid) > 0;
    }

    class AutopilotHoldMultiplier : public ai::Multiplier
    {
    public:
        explicit AutopilotHoldMultiplier(PlayerbotAI* botAI) : ai::Multiplier(botAI, "af hold") { }

        float GetValue(ai::Action* action) override
        {
            if (!action)
                return 1.0f;

            auto* selfVal = (ai && ai->GetAiObjectContext()) ? ai->GetAiObjectContext()->GetValue<Unit*>("self target") : nullptr;
            Unit* self = selfVal ? selfVal->Get() : nullptr;
            Player* bot = self ? self->ToPlayer() : nullptr;
            if (!bot)
                return 1.0f;

            if (!IsBotEnrolledInternal(bot->GetObjectGuid().GetRawValue()))
                return 1.0f;

            std::string const name = action->getName();

            if (name == "attack anything" || name == "move random")
                return IsTravelling(bot) ? 0.0f : 1.0f;

            if (g_modelGroups.load(std::memory_order_relaxed) &&
                (name == "accept invitation" || name == "invite nearby" || name == "invite guild" ||
                 name == "leave far away"))
                return 0.0f;

            if (!g_noHandouts.load(std::memory_order_relaxed))
                return 1.0f;

            if (name == "auto maintenance on levelup" || name == "random bot update" || name == "lfg accept")
                return 0.0f;

            if (name == "auto release" || name == "release" || name == "spirit healer")
            {
                if (!bot->GetGroup() && !bot->InBattleGround() && bot->GetMap() &&
                    !bot->GetMap()->Instanceable())
                    return 0.0f;
            }
            return 1.0f;
        }
    };

    class AutopilotMarkerStrategy : public ai::Strategy
    {
    public:
        explicit AutopilotMarkerStrategy(PlayerbotAI* botAI) : ai::Strategy(botAI) { }

        std::string getName() override { return AUTOPILOT_STRATEGY_NAME; }
        int GetType() override { return ai::STRATEGY_TYPE_NONCOMBAT; }

        void InitMultipliers(std::vector<ai::Multiplier*>& multipliers) override
        {
            multipliers.push_back(new AutopilotHoldMultiplier(ai));
        }
    };

    class AutopilotStrategyContext : public ai::NamedObjectContext<ai::Strategy>
    {
    public:
        AutopilotStrategyContext()
        {
            creators[AUTOPILOT_STRATEGY_NAME] = &AutopilotStrategyContext::autopilot;
        }

    private:
        static ai::Strategy* autopilot(PlayerbotAI* botAI) { return new AutopilotMarkerStrategy(botAI); }
    };

    std::atomic<bool> g_registered{ false };

    void AugmentBotContext(PlayerbotAI* /*ai*/, ai::AiObjectContext* context)
    {
        if (context)
            context->AddShared(new AutopilotStrategyContext());
    }
}
#endif

namespace AzerothFriendStrategy
{
    bool Register()
    {
#if HAVE_TORTOISEBOTS
        if (!g_registered.exchange(true))
        {
            RegisterAiContextAugmenter(&AugmentBotContext);
            AF_LOG_INFO("Registered the '{}' TortoiseBots strategy augmenter.", AUTOPILOT_STRATEGY_NAME);
        }
        return true;
#else
        return false;
#endif
    }

    bool IsRegistered()
    {
#if HAVE_TORTOISEBOTS
        return g_registered.load(std::memory_order_relaxed);
#else
        return false;
#endif
    }

    void SetNoHandouts(bool on)
    {
#if HAVE_TORTOISEBOTS
        g_noHandouts.store(on, std::memory_order_relaxed);
#else
        (void)on;
#endif
    }

    bool NoHandouts()
    {
#if HAVE_TORTOISEBOTS
        return g_noHandouts.load(std::memory_order_relaxed);
#else
        return true;
#endif
    }

    void SetModelGroups(bool on)
    {
#if HAVE_TORTOISEBOTS
        g_modelGroups.store(on, std::memory_order_relaxed);
#else
        (void)on;
#endif
    }

    bool ModelGroups()
    {
#if HAVE_TORTOISEBOTS
        return g_modelGroups.load(std::memory_order_relaxed);
#else
        return true;
#endif
    }

    void SetTravelling(uint64_t botGuid, bool on)
    {
#if HAVE_TORTOISEBOTS
        std::lock_guard<std::mutex> lock(g_travelMutex);
        if (on)
            g_travelling.insert(botGuid);
        else
            g_travelling.erase(botGuid);
#else
        (void)botGuid;
        (void)on;
#endif
    }

    void SetQuestTarget(PlayerbotAI* ai, uint64_t targetGuid)
    {
#if HAVE_TORTOISEBOTS
        if (ai && ai->GetAiObjectContext())
        {
            auto* context = ai->GetAiObjectContext();
            if (auto* val = context->GetValue<Unit*>("pull target"))
            {
                auto* selfValue = context->GetValue<Unit*>("self target");
                Unit* self = selfValue ? selfValue->Get() : nullptr;
                Map* map = self ? self->GetMap() : nullptr;
                val->Set(map && targetGuid ? map->GetUnit(ObjectGuid(targetGuid)) : nullptr);
            }
        }
#else
        (void)ai;
        (void)targetGuid;
#endif
    }

    void ClearQuestTarget(PlayerbotAI* ai)
    {
#if HAVE_TORTOISEBOTS
        if (ai && ai->GetAiObjectContext())
        {
            if (auto* val = ai->GetAiObjectContext()->GetValue<Unit*>("pull target"))
                val->Set(nullptr);
        }
#else
        (void)ai;
#endif
    }

    bool EngageQuestTarget(PlayerbotAI* ai)
    {
#if HAVE_TORTOISEBOTS
        return ai && ai->DoSpecificAction("attack anything", ai::Event(), true);
#else
        (void)ai;
        return false;
#endif
    }

    void LootObject(PlayerbotAI* ai, uint64_t objectGuid)
    {
#if HAVE_TORTOISEBOTS
        if (!ai || !ai->GetAiObjectContext())
            return;
        auto* lootVal = ai->GetAiObjectContext()->GetValue<ai::LootObjectStack*>("available loot");
        if (ai::LootObjectStack* stack = lootVal ? lootVal->Get() : nullptr)
            stack->Add(ObjectGuid(objectGuid));
        if (!ai->HasStrategy("loot", BotState::BOT_STATE_NON_COMBAT))
        {
            ai->DoSpecificAction("loot", ai::Event(), true);
            ai->DoSpecificAction("open loot", ai::Event(), true);
        }
#else
        (void)ai;
        (void)objectGuid;
#endif
    }

    bool OpenObject(PlayerbotAI* ai, uint64_t objectGuid)
    {
#if HAVE_TORTOISEBOTS
        if (!ai || !ai->GetAiObjectContext())
            return false;
        auto* lootVal = ai->GetAiObjectContext()->GetValue<ai::LootObjectStack*>("available loot");
        if (ai::LootObjectStack* stack = lootVal ? lootVal->Get() : nullptr)
            stack->Add(ObjectGuid(objectGuid));
        return ai->DoSpecificAction("open loot", ai::Event(), true);
#else
        (void)ai;
        (void)objectGuid;
        return false;
#endif
    }

    void ClearDeathCount(PlayerbotAI* ai)
    {
#if HAVE_TORTOISEBOTS
        if (!ai || !ai->GetAiObjectContext())
            return;
        auto* deaths = ai->GetAiObjectContext()->GetValue<uint32>("death count");
        if (deaths && deaths->Get())
            deaths->Set(0);
#else
        (void)ai;
#endif
    }

    void AutopilotStrategy_Apply(Player* bot)
    {
#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
        {
            std::string denyReason;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
                return;
            for (BotState state : { BotState::BOT_STATE_NON_COMBAT, BotState::BOT_STATE_COMBAT, BotState::BOT_STATE_DEAD })
            {
                if (!ai->HasStrategy(AUTOPILOT_STRATEGY_NAME, state))
                    ai->ChangeStrategy(std::string("+") + AUTOPILOT_STRATEGY_NAME, state);
            }
        }
#else
        (void)bot;
#endif
    }

    void AutopilotStrategy_Remove(Player* bot)
    {
#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
        {
            for (BotState state : { BotState::BOT_STATE_NON_COMBAT, BotState::BOT_STATE_COMBAT, BotState::BOT_STATE_DEAD })
            {
                if (ai->HasStrategy(AUTOPILOT_STRATEGY_NAME, state))
                    ai->ChangeStrategy(std::string("-") + AUTOPILOT_STRATEGY_NAME, state);
            }
        }
#else
        (void)bot;
#endif
    }

    bool IsBotEnrolled(uint64_t botGuid)
    {
#if HAVE_TORTOISEBOTS
        return IsBotEnrolledInternal(botGuid);
#else
        (void)botGuid;
        return false;
#endif
    }

    void SetBotEnrolled(uint64_t botGuid, bool enrolled)
    {
#if HAVE_TORTOISEBOTS
        std::lock_guard<std::mutex> lock(g_enrolledMutex);
        if (enrolled)
            g_enrolledBots.insert(botGuid);
        else
            g_enrolledBots.erase(botGuid);
#else
        (void)botGuid;
        (void)enrolled;
#endif
    }

    void ClearEnrolledBots()
    {
#if HAVE_TORTOISEBOTS
        std::lock_guard<std::mutex> lock(g_enrolledMutex);
        g_enrolledBots.clear();
#endif
    }

    std::string CaptureStrategies(PlayerbotAI* ai)
    {
#if HAVE_TORTOISEBOTS
        if (!ai)
            return "";
        auto join = [](std::list<std::string_view> const& v)
        {
            std::string s;
            for (std::string_view n : v)
            {
                if (n != AUTOPILOT_STRATEGY_NAME)
                {
                    if (!s.empty())
                        s += ",";
                    s.append(n.data(), n.size());
                }
            }
            return s;
        };
        return "nc:" + join(ai->GetStrategies(BotState::BOT_STATE_NON_COMBAT)) + ";co:" +
               join(ai->GetStrategies(BotState::BOT_STATE_COMBAT));
#else
        (void)ai;
        return "";
#endif
    }

    void RestoreEngine(PlayerbotAI* ai, std::string const& baseline, BotState state)
    {
#if HAVE_TORTOISEBOTS
        if (!ai)
            return;
        std::string const prefix = (state == BotState::BOT_STATE_COMBAT) ? "co:" : "nc:";
        std::unordered_set<std::string> want;
        bool found = false;

        std::stringstream ss(baseline);
        std::string part;
        while (std::getline(ss, part, ';'))
        {
            if (part.rfind(prefix, 0) == 0)
            {
                found = true;
                std::stringstream partStream(part.substr(3));
                std::string n;
                while (std::getline(partStream, n, ','))
                {
                    if (!n.empty())
                        want.insert(n);
                }
            }
        }
        if (!found)
            return;

        std::vector<std::string> current;
        for (std::string_view sv : ai->GetStrategies(state))
            current.emplace_back(sv);

        for (std::string const& n : current)
        {
            if (n != AUTOPILOT_STRATEGY_NAME && !want.count(n))
                ai->ChangeStrategy("-" + n, state);
        }
        for (std::string const& n : want)
        {
            if (!ai->HasStrategy(n, state))
                ai->ChangeStrategy("+" + n, state);
        }
#else
        (void)ai;
        (void)baseline;
        (void)state;
#endif
    }
}
