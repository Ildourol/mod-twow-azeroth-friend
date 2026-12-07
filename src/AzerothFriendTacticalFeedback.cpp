#include "AzerothFriendTacticalFeedback.h"
#include "AzerothFriendBotAdapter.h"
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
#include <cmath>
#include <list>
#include <sstream>

namespace AzerothFriend
{
    namespace
    {
        constexpr float kTacticalScanRadius = 40.0f;
        constexpr uint32 kInterruptMinLeftMs = 350;
        constexpr uint64 kDefaultFailureBackoffMs = 3000;
        constexpr uint64 kNativeHazardAssistBackoffMs = 2000;
        constexpr size_t kMaxFeedbackEntries = 8;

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
            if (out == "flee" || out == "avoid_aoe" || out == "move_hop")
                return out;
            return out;
        }

        bool IsCrowdControlMechanic(uint32 mechanic)
        {
            // Match Turtle/vMaNGOS Mechanics: charm(1), fear(5), sleep(10), stun(12),
            // knockout/incapacitate(14), polymorph(17), horror(24).
            switch (mechanic)
            {
                case 1:
                case 5:
                case 10:
                case 12:
                case 14:
                case 17:
                case 24:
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
            if (!spell || !spell->SpellName[0])
                return "";
            return AzerothFriendShared::SanitizeUtf8(spell->SpellName[0]);
        }

        uint8 RateInterruptPriority(Player* bot, Unit* caster, Spell const* activeSpell, bool isChanneled, uint32& outEndsInMs)
        {
            if (!bot || !caster || !activeSpell)
                return 0;

            SpellEntry const* spellInfo = activeSpell->GetSpellInfo();
            if (!spellInfo)
                return 0;

            if (!isChanneled && (spellInfo->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT) == 0)
                return 0;

            int32 const castTime = const_cast<Spell*>(activeSpell)->GetCastTime();
            uint32 const castedTime = const_cast<Spell*>(activeSpell)->GetCastedTime();
            uint32 remainingMs = 0;
            if (castTime > 0 && static_cast<uint32>(castTime) > castedTime)
                remainingMs = static_cast<uint32>(castTime) - castedTime;

            if (!isChanneled && castTime > 0 && remainingMs < kInterruptMinLeftMs)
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

            void Visit(DynamicObjectMapType& objects)
            {
                for (auto& reference : objects)
                {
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

                    if (dist <= radius + 0.5f)
                        inHazard = true;

                    if (nearestSpellId == 0 || dist < nearestDist)
                    {
                        nearestDist = dist;
                        nearestSpellId = object->GetSpellId();
                        nearestSpellName = SafeSpellName(spell);
                        nearestPosX = object->GetPositionX();
                        nearestPosY = object->GetPositionY();
                        nearestPosZ = object->GetPositionZ();
                        nearestRadius = radius;
                    }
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
        uint64 const nowMs = AzerothFriendUtilities::NowSteadyMs();
        TacticalSignals sig;
        sig.botGuid = botGuid;
        sig.updatedAt = sWorld.GetGameTime();

        sig.isMounted = bot->IsMounted();
        sig.isSeated = (bot->GetStandState() != UNIT_STAND_STATE_STAND);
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
                std::string const lowerName = ToLowerCopy(SafeSpellName(proto));
                if (lowerName == "food" || lowerName == "drink" ||
                    lowerName.find("refreshment") != std::string::npos)
                {
                    sig.isEatingOrDrinking = true;
                }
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
        MaNGOS::AnyUnitInObjectRangeCheck cCheck(bot, kTacticalScanRadius);
        MaNGOS::CreatureListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> cSearcher(creatures, cCheck);
        Cell::VisitGridObjects(bot, cSearcher, kTacticalScanRadius);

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
        if (!bot || !bot->IsInWorld() || !bot->IsAlive())
            return;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        if (IsInBackoff(botGuid, "native_hazard_assist"))
            return;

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
                float const radius = std::min(15.0f, std::max(2.0f, signals.nearestHazardRadius));
                ai::WorldPosition pos(signals.nearestHazardX, signals.nearestHazardY, signals.nearestHazardZ, bot->GetMapId());
                ai::Hazard hazard(pos, static_cast<uint64>(sWorld.GetGameTime() + 4), radius);
                addHazard->Set(std::move(hazard));
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    _states[botGuid].backoffUntilMs["native_hazard_assist"] = nowMs + kNativeHazardAssistBackoffMs;
                }
                RecordActionFeedback(botGuid, "avoid_aoe", true,
                    signals.nearestHazardSpellName.empty() ? "Registered ground hazard with native AI"
                                                           : ("Registered hazard: " + signals.nearestHazardSpellName));
            }
        }
#else
        (void)bot;
        (void)verifiedOwner;
        (void)signals;
        (void)nowMs;
#endif
    }

    bool TacticalFeedbackService::GetSignalsSnapshot(uint32 botGuid, TacticalSignals& outSignals) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(botGuid);
        if (it == _states.end() || it->second.signals.botGuid == 0)
            return false;
        outSignals = it->second.signals;
        return true;
    }

    void TacticalFeedbackService::RecordActionFeedback(uint32 botGuid, std::string const& category, bool ok,
                                                       std::string const& detail)
    {
        if (botGuid == 0 || category.empty())
            return;

        std::string const norm = NormalizeCategory(category);
        uint64 const nowMs = AzerothFriendUtilities::NowSteadyMs();
        TacticalFeedbackEntry entry;
        entry.timestamp = sWorld.GetGameTime();
        entry.category = norm;
        entry.ok = ok;
        entry.detail = AzerothFriendShared::Utf8Truncate(AzerothFriendShared::SanitizeUtf8(detail), 180);

        std::lock_guard<std::mutex> lock(_mutex);
        BotTacticalState& state = _states[botGuid];
        state.feedback.push_back(std::move(entry));
        while (state.feedback.size() > kMaxFeedbackEntries)
            state.feedback.pop_front();

        if (!ok)
            state.backoffUntilMs[norm] = nowMs + kDefaultFailureBackoffMs;
        else
            state.backoffUntilMs.erase(norm);
    }

    bool TacticalFeedbackService::IsInBackoff(uint32 botGuid, std::string const& category) const
    {
        std::string const norm = NormalizeCategory(category);
        uint64 const nowMs = AzerothFriendUtilities::NowSteadyMs();
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _states.find(botGuid);
        if (it == _states.end())
            return false;
        auto bIt = it->second.backoffUntilMs.find(norm);
        return bIt != it->second.backoffUntilMs.end() && nowMs < bIt->second;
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

    std::string TacticalFeedbackService::BuildTacticalJson(uint32 botGuid) const
    {
        TacticalSignals sig;
        if (!GetSignalsSnapshot(botGuid, sig))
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
