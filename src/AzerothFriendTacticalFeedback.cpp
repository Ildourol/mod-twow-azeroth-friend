#include "AzerothFriendTacticalFeedback.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendUtilities.h"
#include "Group/Group.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "Objects/Creature.h"
#include "Objects/DynamicObject.h"
#include "Objects/Player.h"
#include "Spells/Spell.h"
#include "Spells/SpellAuras.h"
#include "Spells/SpellMgr.h"
#include "World.h"

#if HAVE_TORTOISEBOTS
    #include "ai/playerbot/WorldPosition.h"
    #include "ai/playerbot/strategy/values/HazardsValue.h"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <list>
#include <sstream>

namespace AzerothFriend
{
    namespace
    {
        constexpr float kTacticalScanRadius = 40.0f;
        constexpr uint32 kInterruptMinLeftMs = 350;
        constexpr uint64 kNativeHazardAssistBackoffMs = 2000;
        constexpr size_t kMaxFeedbackEntries = 8;

        uint64 NowSteadyMs()
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        std::string ToLowerCopy(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            });
            return value;
        }

        std::string NormalizeCategory(std::string const& category)
        {
            std::string out = ToLowerCopy(category);
            if (out == "food" || out == "drink" || out == "eat_drink")
                return "eat_drink";
            return out;
        }

        bool IsCrowdControlMechanic(uint32 mechanic)
        {
            switch (mechanic)
            {
                case MECHANIC_CHARM:
                case MECHANIC_FEAR:
                case MECHANIC_SLEEP:
                case MECHANIC_STUN:
                case MECHANIC_KNOCKOUT:
                case MECHANIC_POLYMORPH:
                case MECHANIC_HORROR:
                    return true;
                default:
                    return false;
            }
        }

        bool CanClassDispel(uint8 playerClass, uint32 dispelType)
        {
            switch (playerClass)
            {
                case CLASS_PRIEST:
                    return dispelType == DISPEL_MAGIC || dispelType == DISPEL_DISEASE;
                case CLASS_PALADIN:
                    return dispelType == DISPEL_MAGIC || dispelType == DISPEL_POISON || dispelType == DISPEL_DISEASE;
                case CLASS_DRUID:
                    return dispelType == DISPEL_CURSE || dispelType == DISPEL_POISON;
                case CLASS_SHAMAN:
                    return dispelType == DISPEL_POISON || dispelType == DISPEL_DISEASE;
                case CLASS_MAGE:
                    return dispelType == DISPEL_CURSE;
                default:
                    return false;
            }
        }

        std::string SafeSpellName(SpellEntry const* spell)
        {
            return spell ? SanitizeUTF8(spell->SpellName[0]) : std::string{};
        }

        uint8 RateInterruptPriority(Player* bot, Unit* caster, Spell* activeSpell, bool isChanneled, uint32& outEndsInMs)
        {
            if (!bot || !caster || !activeSpell)
                return 0;

            SpellEntry const* spellInfo = activeSpell->GetSpellInfo();
            if (!spellInfo)
                return 0;

            if (!isChanneled && (spellInfo->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT) == 0)
                return 0;

            // The core's GetCastedTime returns its countdown timer.
            uint32 const remainingMs = activeSpell->GetCastedTime();
            if (remainingMs < kInterruptMinLeftMs)
                return 0;

            outEndsInMs = remainingMs;

            if (spellInfo->IsHealSpell())
                return 3;

            if (IsCrowdControlMechanic(spellInfo->Mechanic))
                return 3;

            for (uint8 eff = 0; eff < MAX_EFFECT_INDEX; ++eff)
            {
                if (IsCrowdControlMechanic(spellInfo->EffectMechanic[eff]))
                    return 3;
            }

            ObjectGuid const targetGuid = activeSpell->m_targets.getUnitTargetGuid();
            bool targetsFriendlyOrParty = (targetGuid == bot->GetObjectGuid());
            if (!targetsFriendlyOrParty && !targetGuid.IsEmpty())
            {
                if (Group* group = bot->GetGroup())
                    targetsFriendlyOrParty = group->IsMember(targetGuid);
            }

            if (targetsFriendlyOrParty)
                return 2;

            // Boss/elite casts targeting someone in combat still merit awareness at priority 2.
            if (caster->ToCreature() && caster->ToCreature()->IsElite() && caster->IsInCombat())
                return 2;

            return 0;
        }

        struct TacticalHazardSurvey
        {
            Player* bot = nullptr;
            bool inHazard = false;
            uint16 hazardCount = 0;
            float nearestDist = 0.0f;
            uint32 nearestSpellId = 0;
            std::string nearestSpellName;
            float nearestPosX = 0.0f;
            float nearestPosY = 0.0f;
            float nearestPosZ = 0.0f;
            float nearestRadius = 0.0f;
            unsigned inspected = 0;

            void Visit(DynamicObjectMapType& objects)
            {
                for (auto& reference : objects)
                {
                    if (inspected >= 96)
                        break;
                    ++inspected;
                    DynamicObject* object = reference.getSource();
                    if (!object || !object->IsInWorld() || object->GetType() != DYNAMIC_OBJECT_AREA_SPELL ||
                        !bot->IsWithinDistInMap(object, kTacticalScanRadius) || object->GetRadius() <= 0.0f ||
                        !object->IsHostileTo(bot))
                        continue;

                    SpellEntry const* spell = sSpellMgr.GetSpellEntry(object->GetSpellId());
                    if (!spell || spell->IsPositiveEffect(object->GetEffIndex()))
                        continue;

                    float const dist = bot->GetDistance(object);
                    float const radius = object->GetRadius();
                    ++hazardCount;

                    bool const containsBot = dist <= radius + 0.5f;
                    if (nearestSpellId == 0 || (containsBot && !inHazard) ||
                        (containsBot == inHazard && dist < nearestDist))
                    {
                        nearestDist = dist;
                        nearestSpellId = object->GetSpellId();
                        nearestSpellName = SafeSpellName(spell);
                        nearestPosX = object->GetPositionX();
                        nearestPosY = object->GetPositionY();
                        nearestPosZ = object->GetPositionZ();
                        nearestRadius = radius;
                    }
                    inHazard = inHazard || containsBot;
                }
            }

            template<class T> void Visit(GridRefManager<T>&) {}
        };
    }

    TacticalFeedbackService* TacticalFeedbackService::instance()
    {
        static TacticalFeedbackService inst;
        return &inst;
    }

    void TacticalFeedbackService::UpdateBotTacticalSignals(Player* bot, Player* verifiedOwner)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap())
            return;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        uint64 const nowMs = NowSteadyMs();
        TacticalSignals sig;
        sig.botGuid = botGuid;
        sig.mapId = bot->GetMapId();
        sig.instanceId = bot->GetInstanceId();
        sig.updatedAt = sWorld.GetGameTime();

        sig.isMounted = bot->IsMounted();
        sig.isSeated = bot->GetStandState() == UNIT_STAND_STATE_SIT;
        sig.isCasting = bot->IsNonMeleeSpellCasted(false);
        sig.threatCount = static_cast<uint16>(std::min<size_t>(bot->GetAttackers().size(), 0xFFFFu));

        // Inspect bot auras for Food/Drink meals and harmful/dispellable debuffs.
        for (auto const& pair : bot->GetSpellAuraHolderMap())
        {
            SpellAuraHolder* holder = pair.second;
            if (!holder)
                continue;
            SpellEntry const* proto = holder->GetSpellProto();
            if (!proto)
                continue;

            if (holder->IsPositive())
            {
                for (uint8 effect = 0; sig.isSeated && !sig.isEatingOrDrinking && effect < MAX_EFFECT_INDEX; ++effect)
                    if (Aura* aura = holder->GetAuraByEffectIndex(SpellEffectIndex(effect)))
                        sig.isEatingOrDrinking = aura->GetModifier()->m_auraname == SPELL_AURA_MOD_REGEN ||
                            aura->GetModifier()->m_auraname == SPELL_AURA_MOD_POWER_REGEN;
            }
            else
            {
                ++sig.harmfulDebuffCount;
                if (CanClassDispel(bot->GetClass(), proto->Dispel))
                    sig.hasDispellableDebuff = true;
            }
        }

        // Recovery threshold check (out of combat, alive, not already eating/drinking).
        if (bot->IsAlive() && !bot->IsInCombat() && !sig.isEatingOrDrinking)
        {
            uint8 const hpPct = static_cast<uint8>(bot->GetHealthPercent());
            bool const usesMana = (bot->GetPowerType() == POWER_MANA);
            uint8 const pwrPct = static_cast<uint8>(bot->GetPowerPercent(bot->GetPowerType()));
            if (hpPct < 65 || (usesMana && pwrPct < 45))
                sig.needsRecovery = true;
        }

        // Check selected hostile target LOS.
        if (Unit* target = bot->GetSelectedUnit())
        {
            if (target->IsInWorld() && bot->IsInMap(target) && bot->IsValidAttackTarget(target) &&
                !bot->IsWithinLOSInMap(target))
            {
                sig.targetOutOfLos = true;
            }
        }

        // Count dead party members on the same map (for rez awareness).
        if (Group* group = bot->GetGroup())
        {
            for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
            {
                Player* member = itr->getSource();
                if (!member || member == bot || !member->IsInWorld() || !bot->IsInMap(member))
                    continue;
                if (member->IsDead() && !member->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST) &&
                    bot->IsWithinDistInMap(member, 60.0f))
                {
                    ++sig.deadPartyMemberCount;
                }
            }
        }

        // Survey nearby hostile ground hazards.
        TacticalHazardSurvey hazardSurvey;
        hazardSurvey.bot = bot;
        Cell::VisitGridObjects(bot, hazardSurvey, kTacticalScanRadius);
        sig.inHazard = hazardSurvey.inHazard;
        sig.nearbyHazardCount = hazardSurvey.hazardCount;
        sig.nearestHazardDist = hazardSurvey.nearestDist;
        sig.nearestHazardRadius = hazardSurvey.nearestRadius;
        sig.nearestHazardX = hazardSurvey.nearestPosX;
        sig.nearestHazardY = hazardSurvey.nearestPosY;
        sig.nearestHazardZ = hazardSurvey.nearestPosZ;
        sig.nearestHazardSpellId = hazardSurvey.nearestSpellId;
        sig.nearestHazardSpellName = hazardSurvey.nearestSpellName;

        // Survey nearby hostile creatures for active interruptible casts.
        std::list<Creature*> creatures;
        if (bot->IsInCombat() || (verifiedOwner && verifiedOwner->IsInCombat()))
        {
            unsigned inspected = 0;
            auto cCheck = [&](Creature* creature)
            {
                if (inspected >= 96 || creatures.size() >= 24)
                    return false;
                ++inspected;
                return creature &&
                    creature->IsInCombat() && bot->IsWithinDistInMap(creature, kTacticalScanRadius) &&
                    (creature->GetCurrentSpell(CURRENT_GENERIC_SPELL) || creature->GetCurrentSpell(CURRENT_CHANNELED_SPELL));
            };
            MaNGOS::CreatureListSearcher<decltype(cCheck)> cSearcher(creatures, cCheck);
            Cell::VisitGridObjects(bot, cSearcher, kTacticalScanRadius);
        }

        for (Creature* c : creatures)
        {
            if (!c || !c->IsInWorld() || c->IsDead() || !bot->IsValidAttackTarget(c))
                continue;

            bool isChanneled = false;
            Spell* activeSpell = c->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!activeSpell)
            {
                activeSpell = c->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
                isChanneled = (activeSpell != nullptr);
            }
            if (!activeSpell)
                continue;

            uint32 endsInMs = 0;
            uint8 const pri = RateInterruptPriority(bot, c, activeSpell, isChanneled, endsInMs);
            if (pri == 0)
                continue;

            ++sig.interruptibleCastCount;
            if (pri > sig.topInterruptPriority ||
                (pri == sig.topInterruptPriority && endsInMs < sig.topInterruptEndsInMs))
            {
                sig.topInterruptPriority = pri;
                sig.topInterruptTargetGuid = c->GetObjectGuid().GetCounter();
                sig.topInterruptEndsInMs = endsInMs;
                if (SpellEntry const* info = activeSpell->GetSpellInfo())
                {
                    sig.topInterruptSpellId = info->Id;
                    sig.topInterruptSpellName = SafeSpellName(info);
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(_mutex);
            _states[botGuid].signals = sig;
        }

        // Feed native TortoiseBots hazard awareness if standing in a hostile ground spell.
        if (sig.inHazard && hazardSurvey.nearestRadius > 0.0f)
        {
            TryApplyNativeTacticalAssist(bot, verifiedOwner, sig, nowMs);
        }
    }

    void TacticalFeedbackService::TryApplyNativeTacticalAssist(Player* bot, Player* verifiedOwner,
                                                               TacticalSignals const& signals, uint64 nowMs)
    {
#if HAVE_TORTOISEBOTS
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || AzerothFriendBotController::IsBotClaimed(bot))
            return;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (nowMs < _states[botGuid].nextHazardAssistMs)
                return;
        }

        PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
        if (!ai)
            return;

        Player* owner = verifiedOwner ? verifiedOwner : ai->GetLiveMaster();
        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason))
            return;

        if (ai::AiObjectContext* ctx = ai->GetAiObjectContext())
        {
            if (ai::Value<ai::Hazard>* addHazard = ctx->GetValue<ai::Hazard>("add hazard"))
            {
                float const radius = signals.nearestHazardRadius;
                ai::WorldPosition pos(bot->GetMapId(), signals.nearestHazardX, signals.nearestHazardY, signals.nearestHazardZ);
                ai::Hazard hazard(pos, 4, radius);
                addHazard->Set(std::move(hazard));
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    _states[botGuid].nextHazardAssistMs = nowMs + kNativeHazardAssistBackoffMs;
                }
            }
        }
#else
        (void)bot;
        (void)verifiedOwner;
        (void)signals;
        (void)nowMs;
#endif
    }

    bool TacticalFeedbackService::GetSignalsSnapshot(Player const* bot, TacticalSignals& outSignals) const
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap())
            return false;
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(bot->GetObjectGuid().GetCounter());
        if (it == _states.end())
            return false;
        TacticalSignals const& signals = it->second.signals;
        if (!signals.botGuid || signals.mapId != bot->GetMapId() || signals.instanceId != bot->GetInstanceId() ||
            sWorld.GetGameTime() - signals.updatedAt > 3)
            return false;
        outSignals = signals;
        return true;
    }

    void TacticalFeedbackService::RecordActionFeedback(uint32 botGuid, std::string const& category, bool ok,
                                                       std::string const& detail)
    {
        if (botGuid == 0 || category.empty())
            return;

        std::string const norm = NormalizeCategory(category);
        TacticalFeedbackEntry entry;
        entry.timestamp = sWorld.GetGameTime();
        entry.category = norm;
        entry.ok = ok;
        entry.detail = Utf8Truncate(SanitizeUTF8(detail), 180);

        std::lock_guard<std::mutex> lock(_mutex);
        BotTacticalState& state = _states[botGuid];
        state.feedback.push_back(std::move(entry));
        while (state.feedback.size() > kMaxFeedbackEntries)
            state.feedback.pop_front();

    }

    std::vector<TacticalFeedbackEntry> TacticalFeedbackService::GetRecentFeedback(uint32 botGuid, size_t maxCount) const
    {
        std::vector<TacticalFeedbackEntry> out;
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(botGuid);
        if (it == _states.end())
            return out;
        auto const& q = it->second.feedback;
        size_t const start = (q.size() > maxCount) ? (q.size() - maxCount) : 0;
        for (size_t i = start; i < q.size(); ++i)
            out.push_back(q[i]);
        return out;
    }

    std::string TacticalFeedbackService::BuildTacticalJson(Player const* bot) const
    {
        TacticalSignals sig;
        if (!GetSignalsSnapshot(bot, sig))
            return "{}";

        std::ostringstream ss;
        ss << "{"
           << "\"in_hazard\":" << (sig.inHazard ? "true" : "false") << ","
           << "\"hazard_count\":" << sig.nearbyHazardCount << ","
           << "\"interruptible_casts\":" << sig.interruptibleCastCount << ","
           << "\"is_seated\":" << (sig.isSeated ? "true" : "false") << ","
           << "\"is_eating_or_drinking\":" << (sig.isEatingOrDrinking ? "true" : "false") << ","
           << "\"needs_recovery\":" << (sig.needsRecovery ? "true" : "false") << ","
           << "\"harmful_debuff_count\":" << sig.harmfulDebuffCount << ","
           << "\"has_dispellable_debuff\":" << (sig.hasDispellableDebuff ? "true" : "false") << ","
           << "\"dead_party_members\":" << sig.deadPartyMemberCount << ","
           << "\"target_out_of_los\":" << (sig.targetOutOfLos ? "true" : "false");
        if (sig.topInterruptTargetGuid != 0)
        {
            ss << ",\"top_interrupt\":{"
               << "\"target_guid\":" << sig.topInterruptTargetGuid << ","
               << "\"spell_id\":" << sig.topInterruptSpellId << ","
               << "\"spell_name\":\"" << AzerothFriendShared::EscapeJsonString(sig.topInterruptSpellName) << "\","
               << "\"ends_in_ms\":" << sig.topInterruptEndsInMs << ","
               << "\"priority\":" << uint32(sig.topInterruptPriority)
               << "}";
        }
        ss << "}";
        return ss.str();
    }

    void TacticalFeedbackService::ClearBot(uint32 botGuid)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _states.erase(botGuid);
    }
}
