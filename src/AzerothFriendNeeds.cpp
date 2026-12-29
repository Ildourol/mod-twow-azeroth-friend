#include "AzerothFriendNeeds.h"
#include "AzerothFriendMindIntegrity.h"
#include "Group/Group.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/Item.h"
#include "Objects/Pet.h"
#include "Objects/Player.h"
#include "SharedDefines.h"

#include <algorithm>
#include <list>

namespace
{
    bool IsHealerOrRezClass(uint8 cls)
    {
        return cls == CLASS_PALADIN || cls == CLASS_PRIEST || cls == CLASS_SHAMAN || cls == CLASS_DRUID;
    }

    struct NeedsRangeCreatureCheck
    {
        Player const* bot;
        float range;
        bool operator()(Creature* c) const
        {
            return c && c->IsInWorld() && bot->IsWithinDistInMap(c, range);
        }
    };

    bool IsNearTownServiceNpc(Player const* bot, float radius = 45.0f)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap())
            return false;

        constexpr uint32 kTownFlags =
            UNIT_NPC_FLAG_VENDOR | UNIT_NPC_FLAG_REPAIR | UNIT_NPC_FLAG_TRAINER | UNIT_NPC_FLAG_INNKEEPER;
        std::list<Creature*> nearby;
        NeedsRangeCreatureCheck check{ bot, radius };
        MaNGOS::CreatureListSearcher<NeedsRangeCreatureCheck> searcher(nearby, check);
        Cell::VisitGridObjects(bot, searcher, radius);
        for (Creature* c : nearby)
        {
            if (!c || !c->IsAlive() || bot->IsHostileTo(c) || c->GetInstanceId() != bot->GetInstanceId())
                continue;
            if (c->HasFlag(UNIT_NPC_FLAGS, kTownFlags))
                return true;
        }
        return false;
    }

    bool IsInTownContext(Player const* bot)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap())
            return false;
        if (bot->GetMap()->IsDungeon())
            return false;
        return bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING) || IsNearTownServiceNpc(bot, 45.0f);
    }

    uint32 CountGrayItems(Player const* bot)
    {
        if (!bot)
            return 0;

        uint32 grayCount = 0;
        auto checkItem = [&](Item const* item)
        {
            if (!item)
                return;
            ItemPrototype const* proto = item->GetProto();
            if (proto && proto->Quality == ITEM_QUALITY_POOR)
                ++grayCount;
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
        return grayCount;
    }
}

std::string BotNeedAssessment::KindName() const
{
    switch (kind)
    {
        case BotNeedKind::Health: return "health";
        case BotNeedKind::Mana: return "mana";
        case BotNeedKind::Survival: return "survival";
        case BotNeedKind::PartyResurrect: return "party_resurrect";
        case BotNeedKind::PartyHeal: return "party_heal";
        case BotNeedKind::PetCare: return "pet_care";
        case BotNeedKind::BagFull: return "bag_full";
        case BotNeedKind::GearRepair: return "gear_repair";
        case BotNeedKind::None: default: return "none";
    }
}

BotNeedAssessment AssessBotNeeds(Player const* bot)
{
    BotNeedAssessment out;
    if (!bot || !bot->IsAlive())
    {
        out.kind = BotNeedKind::Survival;
        out.urgent = true;
        out.score = 1000;
        out.reason = "dead_or_unavailable";
        return out;
    }

    float hpPct = 100.0f;
    if (bot->GetMaxHealth() > 0)
        hpPct = static_cast<float>(bot->GetHealth()) * 100.0f / static_cast<float>(bot->GetMaxHealth());

    if (bot->IsInCombat() && hpPct <= 30.0f)
    {
        out.kind = BotNeedKind::Survival;
        out.urgent = true;
        out.score = static_cast<uint16>(900 + (std::min)(99.0f, 30.0f - hpPct));
        out.reason = "critical_health_in_combat";
        return out;
    }

    // Party resurrection & healing triage for healer/hybrid classes.
    if (Group* group = bot->IsInWorld() ? const_cast<Group*>(bot->GetGroup()) : nullptr)
    {
        if (IsHealerOrRezClass(bot->GetClass()))
        {
            bool foundDeadMember = false;
            bool hasHealCandidate = false;
            float bestHealScore = 1000.0f;
            float lowestMemberHp = 100.0f;
            ObjectGuid const mainTankGuid = group->GetMainTankGuid();
            for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
            {
                Player const* member = itr->getSource();
                if (!member || member == bot || !member->IsInWorld() || member->GetMap() != bot->GetMap())
                    continue;
                float const distYd = bot->GetDistance(member);
                if (distYd > 40.0f)
                    continue;
                if (!member->IsAlive())
                {
                    foundDeadMember = true;
                    break;
                }
                if (member->GetMaxHealth() > 0)
                {
                    float const mHp = static_cast<float>(member->GetHealth()) * 100.0f /
                                      static_cast<float>(member->GetMaxHealth());
                    if (mHp <= 45.0f)
                    {
                        AzerothFriend::MindIntegrity::TriageCandidate candidate;
                        candidate.guid = member->GetGUIDLow();
                        candidate.hpPct = mHp;
                        candidate.distYd = distYd;
                        candidate.incomingHealPct = 0.0f;
                        candidate.hpLostLast3sPct = 0.0f;
                        candidate.isTank = !mainTankGuid.IsEmpty() && member->GetObjectGuid() == mainTankGuid;
                        float const triageScore =
                            AzerothFriend::MindIntegrity::RestAndTriagePolicy::ScoreHealTarget(candidate);
                        if (!hasHealCandidate || triageScore < bestHealScore)
                        {
                            hasHealCandidate = true;
                            bestHealScore = triageScore;
                            lowestMemberHp = mHp;
                        }
                    }
                }
            }

            if (!bot->IsInCombat() && foundDeadMember)
            {
                out.kind = BotNeedKind::PartyResurrect;
                out.urgent = true;
                out.score = 850;
                out.reason = "party_member_dead";
                return out;
            }

            if (hasHealCandidate)
            {
                out.kind = BotNeedKind::PartyHeal;
                out.urgent = lowestMemberHp <= 25.0f;
                out.score = static_cast<uint16>(800 + (std::min)(45.0f, (std::max)(0.0f, 45.0f - bestHealScore)));
                out.reason = out.urgent ? "party_member_critical_health" : "party_member_low_health";
                return out;
            }
        }
    }

    using AzerothFriend::MindIntegrity::RestAndTriagePolicy;
    BotNeedAssessment topOff;

    if (!bot->IsInCombat() && RestAndTriagePolicy::ShouldEatOoc(hpPct))
    {
        if (hpPct <= 45.0f)
        {
            out.kind = BotNeedKind::Health;
            out.urgent = hpPct <= 25.0f;
            out.score = static_cast<uint16>(700 + (std::min)(99.0f, 45.0f - hpPct));
            out.reason = out.urgent ? "critical_health_recovery" : "health_recovery";
            return out;
        }
        topOff.kind = BotNeedKind::Health;
        topOff.urgent = false;
        topOff.score = static_cast<uint16>(320 + (RestAndTriagePolicy::kOocEatPct - hpPct));
        topOff.reason = "health_top_off";
    }

    uint32 const maxMana = bot->GetMaxPower(POWER_MANA);
    if (!bot->IsInCombat() && maxMana > 0)
    {
        float const manaPct = static_cast<float>(bot->GetPower(POWER_MANA)) * 100.0f / static_cast<float>(maxMana);
        bool const isHealer = IsHealerOrRezClass(bot->GetClass());
        if (RestAndTriagePolicy::ShouldDrinkOoc(manaPct, isHealer))
        {
            if (manaPct <= 30.0f)
            {
                out.kind = BotNeedKind::Mana;
                out.urgent = manaPct <= 12.0f;
                out.score = static_cast<uint16>(500 + (std::min)(99.0f, 30.0f - manaPct));
                out.reason = out.urgent ? "critical_mana_recovery" : "mana_recovery";
                return out;
            }
            float const drinkThreshold =
                isHealer ? RestAndTriagePolicy::kOocHealerDrinkPct : RestAndTriagePolicy::kOocDrinkPct;
            uint16 const topOffScore = static_cast<uint16>(310 + (drinkThreshold - manaPct));
            if (topOff.kind == BotNeedKind::None || topOffScore > topOff.score)
            {
                topOff.kind = BotNeedKind::Mana;
                topOff.urgent = false;
                topOff.score = topOffScore;
                topOff.reason = "mana_top_off";
            }
        }
    }

    if (!bot->IsInCombat())
    {
        if (Pet const* pet = bot->GetPet())
        {
            float petHpPct = 100.0f;
            if (pet->GetMaxHealth() > 0)
                petHpPct = static_cast<float>(pet->GetHealth()) * 100.0f / static_cast<float>(pet->GetMaxHealth());
            bool const unhappy = (bot->GetClass() == CLASS_HUNTER && pet->GetHappinessState() == UNHAPPY);
            if (!pet->IsAlive() || petHpPct <= 45.0f || unhappy)
            {
                out.kind = BotNeedKind::PetCare;
                out.urgent = !pet->IsAlive();
                out.score = out.urgent ? 440 : 410;
                out.reason = !pet->IsAlive() ? "pet_dead" : (unhappy ? "pet_unhappy" : "pet_low_health");
                return out;
            }
        }
        else if (bot->GetClass() == CLASS_HUNTER && bot->HasSpell(883))
        {
            out.kind = BotNeedKind::PetCare;
            out.urgent = false;
            out.score = 400;
            out.reason = "pet_missing";
            return out;
        }

        if (topOff.kind != BotNeedKind::None)
            return topOff;

        bool const inDungeon = bot->GetMap() && bot->GetMap()->IsDungeon();
        bool const inTown = !inDungeon && IsInTownContext(bot);

        uint8 lowestDur = 100;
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
            lowestDur = (std::min)(lowestDur, pct);
        }
        uint8 const repairThreshold = inTown ? 85 : (inDungeon ? 10 : 20);
        if (lowestDur < repairThreshold || (!inTown && lowestDur <= repairThreshold))
        {
            out.kind = BotNeedKind::GearRepair;
            out.urgent = (lowestDur <= 5) || (!inTown && lowestDur <= 10);
            out.score = lowestDur <= 20
                ? static_cast<uint16>(320 + (20 - lowestDur))
                : static_cast<uint16>(280 + (85 - lowestDur) / 2);
            out.reason = (lowestDur <= 5) ? "gear_broken"
                : (lowestDur <= 20 ? "gear_durability_low" : "town_gear_repair");
            return out;
        }

        uint32 freeSlots = 0;
        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        {
            if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                ++freeSlots;
        }
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
        {
            Item const* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            if (Bag const* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag const*>(bagItem) : nullptr)
            {
                for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                {
                    if (!bag->GetItemByPos(static_cast<uint8>(s)))
                        ++freeSlots;
                }
            }
        }
        uint32 const grayCount = inTown ? CountGrayItems(bot) : 0;
        uint32 const bagThreshold = inDungeon ? 0u : 2u;
        if (freeSlots <= bagThreshold || (inTown && grayCount >= 3))
        {
            out.kind = BotNeedKind::BagFull;
            out.urgent = (freeSlots == 0);
            out.score = static_cast<uint16>(250 + (freeSlots <= 2 ? (2 - freeSlots) * 10 : 0) +
                                            (std::min)<uint32>(grayCount, 10));
            out.reason = out.urgent ? "bags_full"
                : (freeSlots <= 2 ? "bags_nearly_full" : "town_sell_junk");
            return out;
        }
    }

    return out;
}

BotNeedArbitration ArbitrateBotNeeds(Player const* bot)
{
    BotNeedArbitration arb;
    arb.need = AssessBotNeeds(bot);
    if (arb.need.kind == BotNeedKind::None)
        return arb;

    bool const inDungeon = bot && bot->GetMap() && bot->GetMap()->IsDungeon();
    bool const inTown = bot && !inDungeon && IsInTownContext(bot);

    if (arb.need.kind == BotNeedKind::GearRepair || arb.need.kind == BotNeedKind::BagFull)
    {
        if (inDungeon && !arb.need.urgent)
            return arb;

        arb.takeControl = true;
        arb.posture = inTown ? "social" : "idle";
        return arb;
    }

    arb.takeControl = true;
    if (arb.need.kind == BotNeedKind::Survival ||
        (arb.need.kind == BotNeedKind::PartyHeal && bot && bot->IsInCombat()))
    {
        arb.posture = "combat";
    }
    else
    {
        arb.posture = "idle";
    }
    return arb;
}
