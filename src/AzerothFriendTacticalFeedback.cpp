#include "AzerothFriendTacticalFeedback.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendUtilities.h"
#include "Group/Group.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "Objects/Creature.h"
#include "Objects/DynamicObject.h"
#include "Objects/Player.h"
#include "Spells/SpellAuras.h"
#include "Spells/SpellMgr.h"
#include "World.h"

#if HAVE_TORTOISEBOTS
    #include "ai/playerbot/AvoidAoePolicy.h"
    #include "ai/playerbot/LootObjectStack.h"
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
        constexpr uint32 kFastBrainTickMs = 200;
        constexpr uint64 kFastBrainDispatchCooldownMs = 1000;
        constexpr float kFastBrainAttackRange = 30.0f;
        constexpr size_t kMaxHoldEntriesPerBot = 32;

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

        std::string TrimCopy(std::string const& value)
        {
            size_t const start = value.find_first_not_of(" \t\r\n");
            if (start == std::string::npos)
                return {};
            size_t const end = value.find_last_not_of(" \t\r\n");
            return value.substr(start, end - start + 1);
        }

        std::string NormalizeActionToken(std::string const& action)
        {
            return ToLowerCopy(TrimCopy(action));
        }

        std::string SanitizeTelemetryValue(std::string value, size_t maxLen = 120)
        {
            value = Utf8Truncate(SanitizeUTF8(value), maxLen);
            std::replace(value.begin(), value.end(), '|', ' ');
            std::replace(value.begin(), value.end(), '\r', ' ');
            std::replace(value.begin(), value.end(), '\n', ' ');
            return TrimCopy(value);
        }

        uint32 ComputeHoldDurationSeconds(std::string const& reason)
        {
            std::string const lower = ToLowerCopy(reason);
            if (lower.find("immune") != std::string::npos)
                return 5u;
            if (lower.find("not_ready") != std::string::npos ||
                lower.find("not ready") != std::string::npos ||
                lower.find("not_infront") != std::string::npos ||
                lower.find("not in front") != std::string::npos ||
                lower.find("interrupted") != std::string::npos ||
                lower.find("moving") != std::string::npos)
                return 1u;
            if (lower.find("self_bad_targets") != std::string::npos ||
                lower.find("self bad targets") != std::string::npos)
                return 10u;
            if (lower.find("dispel_retry") != std::string::npos ||
                lower.find("dispel retry") != std::string::npos)
                return 4u;
            if (lower.find("interrupt_retry") != std::string::npos ||
                lower.find("interrupt retry") != std::string::npos)
                return 3u;
            if (lower.find("no_los") != std::string::npos ||
                lower.find("line_of_sight") != std::string::npos ||
                lower.find("line of sight") != std::string::npos ||
                lower.find("los") != std::string::npos)
                return 5u;
            if (lower.find("out_of_range") != std::string::npos ||
                lower.find("range") != std::string::npos)
                return 2u;
            if (lower.find("no_power") != std::string::npos ||
                lower.find("mana") != std::string::npos ||
                lower.find("energy") != std::string::npos ||
                lower.find("rage") != std::string::npos)
                return 3u;
            if (lower.find("missing_reagent") != std::string::npos ||
                lower.find("reagent") != std::string::npos)
                return 30u;
            if (lower.find("target_dead") != std::string::npos ||
                lower.find("invalid") != std::string::npos ||
                lower.find("unavailable") != std::string::npos ||
                lower.find("no matching") != std::string::npos ||
                lower.find("no_matching") != std::string::npos)
                return 4u;
            return 8u;
        }

        MindIntegrity::CastFailReason ClassifyHoldFailReason(std::string const& reason)
        {
            std::string const lower = ToLowerCopy(reason);
            if (lower.find("immune") != std::string::npos)
                return MindIntegrity::CastFailReason::Immune;
            if (lower.find("not_ready") != std::string::npos || lower.find("not ready") != std::string::npos)
                return MindIntegrity::CastFailReason::NotReady;
            if (lower.find("not_infront") != std::string::npos || lower.find("not in front") != std::string::npos)
                return MindIntegrity::CastFailReason::NotInFront;
            if (lower.find("interrupted") != std::string::npos)
                return MindIntegrity::CastFailReason::Interrupted;
            if (lower.find("moving") != std::string::npos)
                return MindIntegrity::CastFailReason::Moving;
            if (lower.find("self_bad_targets") != std::string::npos || lower.find("self bad targets") != std::string::npos)
                return MindIntegrity::CastFailReason::SelfBadTargets;
            if (lower.find("dispel_retry") != std::string::npos || lower.find("dispel retry") != std::string::npos)
                return MindIntegrity::CastFailReason::DispelRetry;
            if (lower.find("interrupt_retry") != std::string::npos || lower.find("interrupt retry") != std::string::npos)
                return MindIntegrity::CastFailReason::InterruptRetry;
            if (lower.find("no_los") != std::string::npos || lower.find("line_of_sight") != std::string::npos ||
                lower.find("line of sight") != std::string::npos || lower.find("los") != std::string::npos)
                return MindIntegrity::CastFailReason::LineOfSight;
            return MindIntegrity::CastFailReason::None;
        }

        uint32 HashActionToken(std::string const& action)
        {
            uint32 h = 2166136261u;
            for (unsigned char c : action)
            {
                h ^= c;
                h *= 16777619u;
            }
            return h;
        }

        char const* BrainOwnerName(AFBrainOwner owner)
        {
            switch (owner)
            {
                case AFBrainOwner::ManualClaim: return "ManualClaim";
                case AFBrainOwner::DungeonRun:  return "DungeonRun";
                case AFBrainOwner::ActiveOrder: return "ActiveOrder";
                case AFBrainOwner::LLMPlan:     return "LLMPlan";
                case AFBrainOwner::FastBrain:   return "FastBrain";
                case AFBrainOwner::None:
                default:                        return "None";
            }
        }

        char const* BrainBandName(AFRelevanceBand band)
        {
            switch (band)
            {
                case AFRelevanceBand::Critical:  return "Critical";
                case AFRelevanceBand::Dispel:    return "Dispel";
                case AFRelevanceBand::Interrupt: return "Interrupt";
                case AFRelevanceBand::Movement:  return "Movement";
                case AFRelevanceBand::High:      return "High";
                case AFRelevanceBand::Normal:    return "Normal";
                case AFRelevanceBand::Default:   return "Default";
                case AFRelevanceBand::Idle:
                default:                         return "Idle";
            }
        }

        void PruneExpiredHoldsLocked(std::vector<AFActionHoldEntry>& holds, time_t now)
        {
            holds.erase(
                std::remove_if(holds.begin(), holds.end(), [now](AFActionHoldEntry const& entry)
                {
                    return entry.expiresAt <= now;
                }),
                holds.end());
            for (AFActionHoldEntry& entry : holds)
                entry.remainingSeconds = static_cast<uint32>(entry.expiresAt - now);
        }

        bool IsActionOnHoldLocked(std::vector<AFActionHoldEntry>& holds, std::string const& normAction,
                                  uint32 targetGuid, time_t now)
        {
            PruneExpiredHoldsLocked(holds, now);
            for (AFActionHoldEntry const& entry : holds)
            {
                if (entry.action == normAction && (entry.targetGuid == targetGuid || entry.targetGuid == 0))
                    return true;
            }
            return false;
        }

        struct FastBrainHostileCheck
        {
            Player const* bot = nullptr;
            float range = kFastBrainAttackRange;
            bool operator()(Creature* c) const
            {
                return c && c->IsInWorld() && c->IsAlive() &&
                       c->GetObjectGuid().GetHigh() == HIGHGUID_UNIT &&
                       bot->IsWithinDistInMap(c, range);
            }
        };

        bool IsValidHostileAttackTarget(Player const* bot, Unit const* target)
        {
            if (!bot || !target || !bot->IsInWorld() || !target->IsInWorld() ||
                !bot->GetMap() || target->GetMap() != bot->GetMap() ||
                target->GetInstanceId() != bot->GetInstanceId() || !target->IsAlive())
                return false;
            if (target->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE))
                return false;
            if (!bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
                return false;
            if (Creature const* c = target->ToCreature())
            {
                if (CreatureInfo const* info = c->GetCreatureInfo())
                {
                    if (info->type == CREATURE_TYPE_CRITTER)
                        return false;
                }
            }
            return true;
        }

        bool CanClassDispel(uint8 playerClass, uint32 dispelType);

        void PopulateLiveAuraSignals(Player* bot, TacticalSignals& sig, std::unordered_set<uint32> const& noDispelBlacklist)
        {
            if (!bot)
                return;
            sig.isMounted = bot->IsMounted();
            sig.isSeated = bot->GetStandState() == UNIT_STAND_STATE_SIT;
            sig.isCasting = bot->IsNonMeleeSpellCasted(false);
            sig.isEatingOrDrinking = false;
            sig.harmfulDebuffCount = 0;
            sig.hasDispellableDebuff = false;

            for (auto const& pair : bot->GetSpellAuraHolderMap())
            {
                SpellAuraHolder* holder = pair.second;
                if (!holder || holder->IsPassive())
                    continue;
                SpellEntry const* proto = holder->GetSpellProto();
                if (!proto)
                    continue;

                if (holder->IsPositive())
                {
                    for (uint8 effect = 0; sig.isSeated && !sig.isEatingOrDrinking && effect < MAX_EFFECT_INDEX; ++effect)
                    {
                        if (Aura* aura = holder->GetAuraByEffectIndex(SpellEffectIndex(effect)))
                        {
                            sig.isEatingOrDrinking = aura->GetModifier()->m_auraname == SPELL_AURA_MOD_REGEN ||
                                aura->GetModifier()->m_auraname == SPELL_AURA_MOD_POWER_REGEN;
                        }
                    }
                }
                else
                {
                    ++sig.harmfulDebuffCount;
                    if (noDispelBlacklist.count(proto->Id) == 0 && CanClassDispel(bot->GetClass(), proto->Dispel))
                        sig.hasDispellableDebuff = true;
                }
            }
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

        uint8 RateInterruptPriority(Player* bot, Player* verifiedOwner, Unit* caster, Spell* activeSpell, bool isChanneled, uint32& outEndsInMs)
        {
            if (!bot || !caster || !activeSpell)
                return 0;

            SpellEntry const* spellInfo = activeSpell->m_spellInfo;
            if (!spellInfo)
                return 0;

            if (!isChanneled && (spellInfo->InterruptFlags & SPELL_INTERRUPT_FLAG_STUN) == 0)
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
            bool targetsFriendlyOrParty = (targetGuid == bot->GetObjectGuid()) ||
                (verifiedOwner && targetGuid == verifiedOwner->GetObjectGuid());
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
            uint32 nearestDurationMs = 0;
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
                        static_cast<int32>(object->GetDuration()) <= 0)
                        continue;

                    WorldObject* caster = object->GetCaster();
                    if (!caster)
                        continue;
                    Unit* casterUnit = object->GetUnitCaster();
                    bool const casterPlayerControlled = casterUnit && casterUnit->GetCharmerOrOwnerPlayerOrPlayerItself() != nullptr;
                    if (casterPlayerControlled && caster->IsFriendlyTo(bot))
                        continue;

                    if (object->GetEffIndex() >= MAX_EFFECT_INDEX)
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
                        nearestDurationMs = static_cast<uint32>(object->GetDuration());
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
        sig.threatCount = static_cast<uint16>((std::min<size_t>)(bot->GetAttackers().size(), 0xFFFFu));

        // Inspect bot auras for Food/Drink meals and harmful/dispellable debuffs.
        for (auto const& pair : bot->GetSpellAuraHolderMap())
        {
            SpellAuraHolder* holder = pair.second;
            if (!holder || holder->IsPassive())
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
                if (!IsDispelBlacklisted(proto->Id) && CanClassDispel(bot->GetClass(), proto->Dispel))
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
                RecordTargetLosBlocked(botGuid, target->GetObjectGuid().GetCounter(),
                    bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), nowMs);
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
        sig.nearestHazardDurationMs = hazardSurvey.nearestDurationMs;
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
                return creature && creature->IsInWorld() &&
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
            uint8 const pri = RateInterruptPriority(bot, verifiedOwner, c, activeSpell, isChanneled, endsInMs);
            if (pri == 0)
                continue;

            ++sig.interruptibleCastCount;
            if (pri > sig.topInterruptPriority ||
                (pri == sig.topInterruptPriority && endsInMs < sig.topInterruptEndsInMs))
            {
                sig.topInterruptPriority = pri;
                sig.topInterruptTargetGuid = c->GetObjectGuid().GetCounter();
                sig.topInterruptEndsInMs = endsInMs;
                if (SpellEntry const* info = activeSpell->m_spellInfo)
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
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || AzerothFriendBotController::IsBotClaimed(bot) ||
            AzerothFriendBotAdapter::HasNativeDungeonRun(bot))
            return;

        if (signals.nearestHazardRadius <= 0.0f || signals.nearestHazardRadius > ai::kMaxAoeAvoidRadiusYd ||
            signals.nearestHazardDurationMs == 0)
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
                uint64 const remainingSec = std::clamp<uint64>(
                    (static_cast<uint64>(signals.nearestHazardDurationMs) + 999ULL) / 1000ULL, 1ULL, 30ULL);
                ai::WorldPosition pos(bot->GetMapId(), signals.nearestHazardX, signals.nearestHazardY, signals.nearestHazardZ);
                ai::Hazard hazard(pos, remainingSec, radius);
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

    void TacticalFeedbackService::RecordActionFailureHold(uint32 botGuid, std::string const& action,
                                                          uint32 targetGuid, std::string const& reason)
    {
        if (botGuid == 0 || action.empty())
            return;

        std::string const normAction = NormalizeActionToken(action);
        if (normAction.empty())
            return;

        uint32 const durationSec = ComputeHoldDurationSeconds(reason);
        time_t const now = sWorld.GetGameTime();
        time_t const expiresAt = now + static_cast<time_t>(durationSec);
        std::string const cleanReason = SanitizeTelemetryValue(reason.empty() ? std::string("failed") : reason, 120);

        std::lock_guard<std::mutex> lock(_mutex);
        auto& holds = _states[botGuid].holds;
        PruneExpiredHoldsLocked(holds, now);

        MindIntegrity::CastFailReason const failReason = ClassifyHoldFailReason(reason);
        if (failReason != MindIntegrity::CastFailReason::None)
        {
            m_spellHolds.RecordFailure(botGuid, HashActionToken(normAction), targetGuid, failReason,
                NowSteadyMs(), static_cast<uint64>(durationSec) * 1000ULL);
        }

        for (AFActionHoldEntry& entry : holds)
        {
            if (entry.action == normAction && entry.targetGuid == targetGuid)
            {
                entry.reason = cleanReason;
                entry.expiresAt = expiresAt;
                entry.remainingSeconds = durationSec;
                return;
            }
        }

        if (holds.size() >= kMaxHoldEntriesPerBot)
            holds.erase(holds.begin());

        AFActionHoldEntry entry;
        entry.action = normAction;
        entry.targetGuid = targetGuid;
        entry.reason = cleanReason;
        entry.expiresAt = expiresAt;
        entry.remainingSeconds = durationSec;
        holds.push_back(std::move(entry));
    }

    void TacticalFeedbackService::ClearActionHold(uint32 botGuid, std::string const& action, uint32 targetGuid)
    {
        if (botGuid == 0)
            return;

        std::string const normAction = NormalizeActionToken(action);
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(botGuid);
        if (it == _states.end())
            return;

        auto& holds = it->second.holds;
        holds.erase(
            std::remove_if(holds.begin(), holds.end(), [&](AFActionHoldEntry const& entry)
            {
                bool const actionMatch = normAction.empty() || entry.action == normAction;
                bool const targetMatch = (targetGuid == 0) || (entry.targetGuid == targetGuid);
                return actionMatch && targetMatch;
            }),
            holds.end());
    }

    bool TacticalFeedbackService::IsActionOnHold(uint32 botGuid, std::string const& action, uint32 targetGuid) const
    {
        if (botGuid == 0 || action.empty())
            return false;

        std::string const normAction = NormalizeActionToken(action);
        if (normAction.empty())
            return false;

        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(botGuid);
        if (it == _states.end())
            return false;

        return IsActionOnHoldLocked(it->second.holds, normAction, targetGuid, sWorld.GetGameTime());
    }

    std::vector<AFActionHoldEntry> TacticalFeedbackService::GetActiveHolds(uint32 botGuid) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(botGuid);
        if (it == _states.end())
            return {};

        PruneExpiredHoldsLocked(it->second.holds, sWorld.GetGameTime());
        return it->second.holds;
    }

    AFBrainStatusSnapshot TacticalFeedbackService::GetBrainStatusSnapshot(uint32 botGuid) const
    {
        AFBrainStatusSnapshot snap;
        snap.ownerName = BrainOwnerName(AFBrainOwner::None);
        snap.ownerReason = "none";
        snap.lastBandName = BrainBandName(AFRelevanceBand::Idle);
        snap.lastAction = "none";
        snap.lastOutcome = "none";
        snap.lastReason = "none";

        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(botGuid);
        if (it == _states.end())
            return snap;

        PruneExpiredHoldsLocked(it->second.holds, sWorld.GetGameTime());
        snap = it->second.brain;
        if (snap.ownerName.empty())
            snap.ownerName = BrainOwnerName(snap.owner);
        if (snap.ownerReason.empty())
            snap.ownerReason = "none";
        if (snap.lastBandName.empty())
            snap.lastBandName = BrainBandName(snap.lastBand);
        if (snap.lastAction.empty())
            snap.lastAction = "none";
        if (snap.lastOutcome.empty())
            snap.lastOutcome = "none";
        if (snap.lastReason.empty())
            snap.lastReason = "none";
        snap.activeHolds = it->second.holds;
        return snap;
    }

    std::string TacticalFeedbackService::FormatBrainTelemetry(uint32 botGuid) const
    {
        AFBrainStatusSnapshot const snap = GetBrainStatusSnapshot(botGuid);
        std::string holdsSummary = "none";
        if (!snap.activeHolds.empty())
        {
            std::ostringstream hs;
            size_t const shown = (std::min<size_t>)(snap.activeHolds.size(), 4);
            for (size_t i = 0; i < shown; ++i)
            {
                AFActionHoldEntry const& h = snap.activeHolds[i];
                if (i > 0)
                    hs << ", ";
                hs << SanitizeTelemetryValue(h.action, 32);
                if (h.targetGuid != 0)
                    hs << "#" << h.targetGuid;
                hs << "(" << h.remainingSeconds << "s)";
            }
            if (snap.activeHolds.size() > shown)
                hs << ", +" << (snap.activeHolds.size() - shown);
            holdsSummary = hs.str();
        }

        std::ostringstream ss;
        ss << "Owner: " << SanitizeTelemetryValue(snap.ownerName, 32)
           << "|OwnerReason: " << SanitizeTelemetryValue(snap.ownerReason, 64)
           << "|Ticks: " << snap.ticks
           << "|Actions: " << snap.actionsTriggered
           << "|NoMove: " << (snap.noMove ? 1 : 0)
           << "|LastBand: " << SanitizeTelemetryValue(snap.lastBandName, 24)
           << "(" << static_cast<uint32>(snap.lastBand) << ")"
           << "|LastAction: " << SanitizeTelemetryValue(snap.lastAction, 48)
           << "|LastOutcome: " << SanitizeTelemetryValue(snap.lastOutcome, 32)
           << "|LastReason: " << SanitizeTelemetryValue(snap.lastReason, 96)
           << "|Holds: " << holdsSummary;
        return ss.str();
    }

    void TacticalFeedbackService::UpdateFastBrain(uint32 diffMs)
    {
        if (!sAzerothFriendConfig->enable || !sAzerothFriendConfig->autonomyEnable || !sAFLiveState)
        {
            _fastBrainElapsedMs = 0;
            return;
        }

        _fastBrainElapsedMs += diffMs;
        if (_fastBrainElapsedMs < kFastBrainTickMs)
            return;
        _fastBrainElapsedMs %= kFastBrainTickMs;

        time_t const now = sWorld.GetGameTime();
        uint64 const nowMs = NowSteadyMs();
        std::vector<BotControlRecord> const controls = sAFLiveState->GetControlledBots();

        for (BotControlRecord const& rec : controls)
        {
            if (!rec.enabled || !rec.autonomyEnabled || rec.masterGuid == 0 || rec.botGuid == 0)
                continue;

            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.botGuid));
            Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.masterGuid));
            if (!bot || !owner || !bot->IsInWorld() || !owner->IsInWorld() || !bot->IsAlive())
                continue;

            std::string denyReason;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason))
                continue;

            AFBrainOwner ownerKind = AFBrainOwner::FastBrain;
            std::string ownerReason = "deterministic_tick";
            if (AzerothFriendBotController::IsBotClaimed(bot))
            {
                ownerKind = AFBrainOwner::ManualClaim;
                ownerReason = "manual_claim";
            }
            else if (AzerothFriendBotAdapter::HasNativeDungeonRun(bot))
            {
                ownerKind = AFBrainOwner::DungeonRun;
                ownerReason = "native_dungeon_run";
            }
            else if (AzerothFriendProfessions::HasActiveFishing(rec.botGuid))
            {
                ownerKind = AFBrainOwner::ActiveOrder;
                ownerReason = "fishing";
            }
            else if (AzerothFriendProfessions::HasActiveErrand(rec.botGuid))
            {
                ownerKind = AFBrainOwner::ActiveOrder;
                ownerReason = "errand";
            }
            else if (AzerothFriendHunt::HasActiveHunt(rec.botGuid))
            {
                ownerKind = AFBrainOwner::ActiveOrder;
                ownerReason = "hunt";
            }
            else if (AzerothFriendBotController::HasPendingNpcInteraction(rec.botGuid))
            {
                ownerKind = AFBrainOwner::ActiveOrder;
                ownerReason = "npc_interaction";
            }
            else if (sAFDispatcher && sAFDispatcher->HasActivePlanStep(rec.botGuid))
            {
                ownerKind = AFBrainOwner::LLMPlan;
                ownerReason = "active_plan_step";
            }
            else if (sAFNativeProvider && sAFNativeProvider->HasCommittedPlan(rec.botGuid, now))
            {
                ownerKind = AFBrainOwner::LLMPlan;
                ownerReason = "committed_plan";
            }

            bool const noMove = (rec.standingDirectiveKind == "stay" || rec.actionMode == "idle");
            bool canEvaluate = false;
            bool cooldownReady = false;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                BotTacticalState& state = _states[rec.botGuid];
                state.brain.owner = ownerKind;
                state.brain.ownerName = BrainOwnerName(ownerKind);
                state.brain.ownerReason = ownerReason;
                state.brain.noMove = noMove;
                ++state.brain.ticks;
                cooldownReady = (nowMs >= state.nextFastDispatchMs);
                canEvaluate = (ownerKind == AFBrainOwner::FastBrain &&
                               !bot->IsTaxiFlying() &&
                               !bot->IsBeingTeleported());
            }

            if (!canEvaluate)
                continue;

            TacticalSignals tac;
            if (!GetSignalsSnapshot(bot, tac))
                PopulateLiveAuraSignals(bot, tac, m_noDispelBlacklist);

            float const rawHpPct = bot->GetHealthPercent();
            uint8 const hpPct = std::isfinite(rawHpPct)
                ? static_cast<uint8>(std::clamp(rawHpPct, 0.0f, 100.0f))
                : 100;
            bool const usesMana = (bot->GetPowerType() == POWER_MANA);
            float const rawPwrPct = usesMana ? bot->GetPowerPercent(POWER_MANA) : 100.0f;
            uint8 const pwrPct = std::isfinite(rawPwrPct)
                ? static_cast<uint8>(std::clamp(rawPwrPct, 0.0f, 100.0f))
                : 100;
            bool const inCombat = bot->IsInCombat();
            bool const sameMap = bot->GetMap() && owner->GetMap() &&
                bot->GetMap() == owner->GetMap() &&
                bot->GetInstanceId() == owner->GetInstanceId();
            bool const useOwnerTether = sameMap && !sAzerothFriendConfig->autonomyFreeRoam;
            float const masterDist = useOwnerTether ? bot->GetDistance(owner) : 0.0f;
            bool const ownerInCombat = sameMap && owner->IsInCombat();

            bool ownerHasHostileTarget = false;
            uint32 ownerTargetGuid = 0;
            if (sameMap)
            {
                if (Unit* ownerTarget = owner->GetSelectedUnit())
                {
                    if (IsValidHostileAttackTarget(bot, ownerTarget))
                    {
                        ownerHasHostileTarget = true;
                        ownerTargetGuid = ownerTarget->GetObjectGuid().GetCounter();
                    }
                }
            }

            AFRelevanceBand chosenBand = AFRelevanceBand::Idle;
            std::string chosenAction;
            uint32 chosenTargetGuid = 0;
            std::string chosenReason;
            Creature* chosenCreature = nullptr;

            // Band 60: Critical survival in combat
            if (inCombat && hpPct < 25 && !IsActionOnHold(rec.botGuid, "healing_potion", 0))
            {
                chosenBand = AFRelevanceBand::Critical;
                chosenAction = "healing_potion";
                chosenReason = "critical_hp";
            }
            // Band 50: Harmful debuff dispel in combat (respects no_dispel blacklist)
            else if (inCombat && tac.hasDispellableDebuff &&
                     !IsActionOnHold(rec.botGuid, "cure", 0) &&
                     !IsActionOnHold(rec.botGuid, "dispel", 0))
            {
                chosenBand = AFRelevanceBand::Dispel;
                chosenAction = "cure";
                chosenReason = "harmful_debuff";
            }
            // Band 40: Combat vitals recovery
            else if (inCombat && hpPct < 35 && !IsActionOnHold(rec.botGuid, "healing_potion", 0))
            {
                chosenBand = AFRelevanceBand::Interrupt;
                chosenAction = "healing_potion";
                chosenReason = "low_hp_combat";
            }
            else if (inCombat && usesMana && pwrPct < 20 && !IsActionOnHold(rec.botGuid, "mana_potion", 0))
            {
                chosenBand = AFRelevanceBand::Interrupt;
                chosenAction = "mana_potion";
                chosenReason = "low_mana_combat";
            }
            // Out-of-combat casting guard for lower-priority movement/recovery/combat/loot bands
            else if (!inCombat && bot->IsNonMeleeSpellCasted(false))
            {
                // Keep Idle on this tick while finishing a cast (e.g. resurrection/hearthstone/mount).
            }
            // Band 30: Long-range catch-up follow
            else if (useOwnerTether && masterDist > 35.0f && !noMove && !inCombat &&
                     !IsMoveLocked(rec.botGuid, static_cast<uint8>(AFRelevanceBand::Movement)) &&
                     !IsActionOnHold(rec.botGuid, "follow", 0) &&
                     !IsActionOnHold(rec.botGuid, "follow_target", 0))
            {
                chosenBand = AFRelevanceBand::Movement;
                chosenAction = "follow";
                chosenReason = "owner_far";
            }
            // Critical, Dispel, Interrupt, and Movement bands bypass the non-critical dispatch cooldown
            // so the bot reacts instantly on first trigger, while still enforcing a short per-(band, action)
            // throttle after a successful dispatch to avoid 200 ms action spam during GCD or movement.
            auto isRepeatThrottled = [&](AFRelevanceBand band, std::string const& action, uint64 minGapMs) -> bool
            {
                std::lock_guard<std::mutex> lock(_mutex);
                auto it = _states.find(rec.botGuid);
                if (it == _states.end())
                    return false;
                auto const& b = it->second.brain;
                if (b.lastBand != band || b.lastAction != action || b.lastOutcome != "ok")
                    return false;
                return it->second.lastFastDispatchMs > 0 &&
                       nowMs >= it->second.lastFastDispatchMs &&
                       (nowMs - it->second.lastFastDispatchMs) < minGapMs;
            };
            if (chosenBand == AFRelevanceBand::Movement &&
                isRepeatThrottled(chosenBand, chosenAction, 1500))
            {
                chosenBand = AFRelevanceBand::Idle;
                chosenAction.clear();
                chosenReason.clear();
            }
            else if ((chosenBand == AFRelevanceBand::Critical ||
                      chosenBand == AFRelevanceBand::Dispel ||
                      chosenBand == AFRelevanceBand::Interrupt) &&
                     isRepeatThrottled(chosenBand, chosenAction, 1000))
            {
                chosenBand = AFRelevanceBand::Idle;
                chosenAction.clear();
                chosenReason.clear();
            }

            bool const nativePlannerActive = (sAFNativeProvider && sAFNativeProvider->IsRunning() && sAzerothFriendConfig->nativeModeEnable);
            bool const allowNonUrgent = cooldownReady && !nativePlannerActive;
            // Band 20: Out-of-combat eat/drink or assist owner combat/target
            if (allowNonUrgent && chosenBand == AFRelevanceBand::Idle &&
                !inCombat && (hpPct < 45 || (usesMana && pwrPct < 35)) && !tac.isEatingOrDrinking &&
                     !IsActionOnHold(rec.botGuid, "eat_drink", 0))
            {
                chosenBand = AFRelevanceBand::High;
                chosenAction = "eat_drink";
                chosenReason = "recovery";
            }
            else if (allowNonUrgent && chosenBand == AFRelevanceBand::Idle && !inCombat && (ownerInCombat || ownerHasHostileTarget) &&
                     !IsMoveLocked(rec.botGuid, static_cast<uint8>(AFRelevanceBand::High)))
            {
                if (ownerHasHostileTarget && !IsActionOnHold(rec.botGuid, "attack_my_target", ownerTargetGuid))
                {
                    chosenBand = AFRelevanceBand::High;
                    chosenAction = "attack_my_target";
                    chosenTargetGuid = ownerTargetGuid;
                    chosenReason = "assist_owner_target";
                }
                else if (ownerInCombat)
                {
                    Unit* bestAttacker = nullptr;
                    float bestAttackerDist = 60.0f;
                    for (Unit* attacker : owner->GetAttackers())
                    {
                        if (!IsValidHostileAttackTarget(bot, attacker))
                            continue;
                        uint32 const attackerGuid = attacker->GetObjectGuid().GetCounter();
                        if (attackerGuid == 0 || IsActionOnHold(rec.botGuid, "attack", attackerGuid))
                            continue;
                        float const d = bot->GetDistance(attacker);
                        if (d < bestAttackerDist)
                        {
                            bestAttackerDist = d;
                            bestAttacker = attacker;
                        }
                    }
                    if (bestAttacker)
                    {
                        chosenBand = AFRelevanceBand::High;
                        chosenAction = "attack";
                        chosenTargetGuid = bestAttacker->GetObjectGuid().GetCounter();
                        chosenCreature = bestAttacker->ToCreature();
                        chosenReason = "assist_owner_combat";
                    }
                }
            }

            // Band 10: Standing grind/attack_en_route or safe loot sweep
            if (allowNonUrgent && chosenBand == AFRelevanceBand::Idle && !inCombat && !bot->IsNonMeleeSpellCasted(false) &&
                !IsMoveLocked(rec.botGuid, static_cast<uint8>(AFRelevanceBand::Normal)))
            {
                if (!noMove && (rec.standingDirectiveKind == "grind" || rec.standingDirectiveKind == "attack_en_route"))
                {
                    std::list<Creature*> creatures;
                    FastBrainHostileCheck check{ bot, kFastBrainAttackRange };
                    MaNGOS::CreatureListSearcher<FastBrainHostileCheck> searcher(creatures, check);
                    Cell::VisitGridObjects(bot, searcher, kFastBrainAttackRange);

                    int32 const botLevel = static_cast<int32>(bot->GetLevel());
                    float bestDist = kFastBrainAttackRange + 0.1f;
                    for (Creature* c : creatures)
                    {
                        if (!IsValidHostileAttackTarget(bot, c))
                            continue;
                        if (sAzerothFriendConfig->snapshotLineOfSight && !bot->IsWithinLOSInMap(c))
                            continue;
                        int32 const levelDiff = static_cast<int32>(c->GetLevel()) - botLevel;
                        bool const viable = c->IsInCombat() || (!c->IsElite() && levelDiff <= 3);
                        if (!viable)
                            continue;
                        uint32 const targetGuid = c->GetObjectGuid().GetCounter();
                        if (targetGuid == 0 || IsActionOnHold(rec.botGuid, "attack", targetGuid))
                            continue;
                        float const dist = bot->GetDistance(c);
                        if (dist < bestDist)
                        {
                            bestDist = dist;
                            chosenCreature = c;
                            chosenTargetGuid = targetGuid;
                        }
                    }
                    if (chosenCreature)
                    {
                        chosenBand = AFRelevanceBand::Normal;
                        chosenAction = "attack";
                        chosenReason = "grind_hostile";
                    }
                }

                if (chosenBand == AFRelevanceBand::Idle && !tac.inHazard && !ownerInCombat &&
                    !ownerHasHostileTarget && hpPct >= 50 && !IsActionOnHold(rec.botGuid, "loot_sweep", 0))
                {
                    bool hasLootTarget = false;
#if HAVE_TORTOISEBOTS
                    if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
                    {
                        if (ai->GetAiObjectContext())
                        {
                            if (auto* lootVal = ai->GetAiObjectContext()->GetValue<ai::LootObjectStack*>("available loot"))
                            {
                                if (ai::LootObjectStack* stack = lootVal->Get())
                                {
                                    ai::LootObject loot = stack->GetLoot(kFastBrainAttackRange);
                                    hasLootTarget = !loot.IsEmpty();
                                }
                            }
                        }
                    }
#endif
                    if (hasLootTarget)
                    {
                        chosenBand = AFRelevanceBand::Normal;
                        chosenAction = "loot_sweep";
                        chosenReason = "loot_available";
                    }
                }
            }

            // Band 5: Normal follow tether
            if (allowNonUrgent && chosenBand == AFRelevanceBand::Idle && useOwnerTether && masterDist > 15.0f &&
                !noMove && !inCombat && rec.actionMode != "idle" &&
                !tac.isEatingOrDrinking && !bot->IsNonMeleeSpellCasted(false) &&
                !IsMoveLocked(rec.botGuid, static_cast<uint8>(AFRelevanceBand::Default)) &&
                !IsActionOnHold(rec.botGuid, "follow", 0) &&
                !IsActionOnHold(rec.botGuid, "follow_target", 0))
            {
                chosenBand = AFRelevanceBand::Default;
                chosenAction = "follow";
                chosenReason = "follow_owner";
            }

            if (chosenBand == AFRelevanceBand::Idle)
            {
                std::lock_guard<std::mutex> lock(_mutex);
                BotTacticalState& state = _states[rec.botGuid];
                state.brain.lastBand = AFRelevanceBand::Idle;
                state.brain.lastBandName = BrainBandName(AFRelevanceBand::Idle);
                state.brain.lastAction = "none";
                state.brain.lastOutcome = "idle";
                state.brain.lastReason = "no_candidate";
                state.brain.lastDecisionAt = now;
                continue;
            }

            bool ok = false;
            std::string execMsg;
            if (chosenAction == "healing_potion" || chosenAction == "mana_potion" ||
                chosenAction == "cure" || chosenAction == "attack_my_target")
            {
                ok = sAFDispatcher && sAFDispatcher->ExecuteManualAction(bot, chosenAction, "{}", execMsg);
            }
            else if (chosenAction == "eat_drink")
            {
                ok = AzerothFriendBotController::RestRecovery(bot, execMsg);
            }
            else if (chosenAction == "follow")
            {
                ok = AzerothFriendBotController::Follow(bot, owner);
                execMsg = ok ? "follow dispatched." : "follow failed.";
            }
            else if (chosenAction == "attack")
            {
                if (chosenCreature)
                    ok = AzerothFriendBotController::AttackCreature(bot, chosenCreature);
                else if (chosenTargetGuid != 0)
                    ok = AzerothFriendBotController::Attack(bot, chosenTargetGuid);
                execMsg = ok ? "attack dispatched." : "attack failed.";
            }
            else if (chosenAction == "loot_sweep")
            {
                ok = AzerothFriendProfessions::LootSweep(owner, bot, kFastBrainAttackRange, execMsg);
            }

            bool holdCureNoDebuff = false;
            if (ok && chosenAction == "cure" && execMsg.find("no active debuff") != std::string::npos)
                holdCureNoDebuff = true;

            std::string const outcomeStr = ok ? "ok" : "failed";
            std::string const detailStr = ok
                ? chosenReason
                : (execMsg.empty() ? std::string("failed") : SanitizeTelemetryValue(execMsg, 120));

            {
                std::lock_guard<std::mutex> lock(_mutex);
                BotTacticalState& state = _states[rec.botGuid];
                state.lastFastDispatchMs = nowMs;
                state.nextFastDispatchMs = nowMs + kFastBrainDispatchCooldownMs;
                state.brain.lastBand = chosenBand;
                state.brain.lastBandName = BrainBandName(chosenBand);
                state.brain.lastAction = chosenAction;
                state.brain.lastOutcome = outcomeStr;
                state.brain.lastReason = detailStr;
                state.brain.lastDecisionAt = now;
                if (ok)
                    ++state.brain.actionsTriggered;
            }

            if (!ok)
            {
                std::string holdReason = execMsg.empty() ? std::string("failed") : execMsg;
                if (chosenAction == "mana_potion" && holdReason == "mana_potion failed.")
                    holdReason = "failed";
                RecordActionFailureHold(rec.botGuid, chosenAction, chosenTargetGuid, holdReason);
            }
            else if (holdCureNoDebuff)
            {
                RecordActionFailureHold(rec.botGuid, "cure", 0, "unavailable");
            }

            RecordActionFeedback(rec.botGuid, chosenAction, ok, detailStr);
        }
    }

    void TacticalFeedbackService::RecordTargetLosBlocked(uint32 botGuid, uint32 targetGuid, float x, float y, float z, uint64 nowMs)
    {
        if (botGuid == 0 || targetGuid == 0)
            return;
        std::lock_guard<std::mutex> lock(_mutex);
        m_losCache.RecordBlocked(botGuid, targetGuid, MindIntegrity::Vec3{ x, y, z }, nowMs);
    }

    bool TacticalFeedbackService::IsTargetLosBlockedNear(uint32 botGuid, uint32 targetGuid, float x, float y, float z, uint64 nowMs) const
    {
        if (botGuid == 0 || targetGuid == 0)
            return false;
        std::lock_guard<std::mutex> lock(_mutex);
        return m_losCache.IsBlockedNear(botGuid, targetGuid, MindIntegrity::Vec3{ x, y, z }, nowMs);
    }

    bool TacticalFeedbackService::NeedsLosReposition(uint32 botGuid, uint32 targetGuid, float x, float y, float z, uint64 nowMs) const
    {
        if (botGuid == 0 || targetGuid == 0)
            return false;
        std::lock_guard<std::mutex> lock(_mutex);
        return m_losCache.NeedsReposition(botGuid, targetGuid, MindIntegrity::Vec3{ x, y, z }, nowMs);
    }

    void TacticalFeedbackService::AcquireMoveLock(uint32 botGuid, uint8 priority, std::string const& reason, uint64 durationMs)
    {
        if (botGuid == 0 || durationMs == 0)
            return;
        std::lock_guard<std::mutex> lock(_mutex);
        m_moveLock.Acquire(botGuid, priority, reason, NowSteadyMs() + durationMs);
    }

    void TacticalFeedbackService::ReleaseMoveLock(uint32 botGuid, uint8 priority)
    {
        if (botGuid == 0)
            return;
        std::lock_guard<std::mutex> lock(_mutex);
        m_moveLock.Release(botGuid, priority);
    }

    bool TacticalFeedbackService::IsMoveLocked(uint32 botGuid, uint8 requesterPriority) const
    {
        if (botGuid == 0)
            return false;
        std::lock_guard<std::mutex> lock(_mutex);
        return m_moveLock.IsLocked(botGuid, requesterPriority, NowSteadyMs());
    }

    bool TacticalFeedbackService::IsDispelBlacklisted(uint32 auraSpellId) const
    {
        if (auraSpellId == 0)
            return false;
        std::lock_guard<std::mutex> lock(_mutex);
        return m_noDispelBlacklist.count(auraSpellId) > 0;
    }

    void TacticalFeedbackService::RecordRezDecline(uint32 botGuid, uint32 targetGuid)
    {
        (void)botGuid;
        if (targetGuid == 0)
            return;
        std::lock_guard<std::mutex> lock(_mutex);
        m_restAndTriage.RecordRezDecline(targetGuid, NowSteadyMs());
    }

    bool TacticalFeedbackService::IsRezSkipped(uint32 botGuid, uint32 targetGuid) const
    {
        (void)botGuid;
        if (targetGuid == 0)
            return false;
        std::lock_guard<std::mutex> lock(_mutex);
        return m_restAndTriage.IsRezSkipped(targetGuid, NowSteadyMs());
    }

    void TacticalFeedbackService::ClearBot(uint32 botGuid)
    {
        uint64 const nowMs = NowSteadyMs();
        std::lock_guard<std::mutex> lock(_mutex);
        _states.erase(botGuid);
        m_spellHolds.ClearBot(botGuid);
        m_spellHolds.PruneExpired(nowMs);
        m_losCache.ClearBot(botGuid);
        m_losCache.PruneExpired(nowMs);
        m_moveLock.ClearBot(botGuid);
        m_restAndTriage.ClearRezDeclines(botGuid);
    }
}
