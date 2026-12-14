#include "AzerothFriendInspector.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendUtilities.h"
#include "Objects/Bag.h"
#include "Objects/Item.h"
#include "Objects/ItemPrototype.h"
#include "Objects/Player.h"
#if HAVE_TORTOISEBOTS
#include "runtime/PlayerbotAIStorage.h"
#include "ai/playerbot/PlayerbotAI.h"
#include "ai/playerbot/strategy/generic/ClassChoicePolicy.h"
#include "ai/playerbot/strategy/paladin/PaladinBlessingOrderPolicy.h"
#include "ai/playerbot/strategy/shaman/ShamanTotemCommandPolicy.h"
#endif
#include <algorithm>
#include <array>
#include <sstream>
#include <tuple>

namespace AzerothFriendInspector
{
namespace
{
    std::string SanitizeField(std::string s, size_t maxLen = 140)
    {
        for (char& c : s)
        {
            if (c == '\t' || c == '\n' || c == '\r' || c == '|')
                c = ' ';
        }
        return Utf8Truncate(s, maxLen);
    }

    char const* EquipmentSlotLabel(uint8 slot)
    {
        switch (slot)
        {
            case EQUIPMENT_SLOT_HEAD:      return "Head";
            case EQUIPMENT_SLOT_NECK:      return "Neck";
            case EQUIPMENT_SLOT_SHOULDERS: return "Shoulders";
            case EQUIPMENT_SLOT_BODY:      return "Shirt";
            case EQUIPMENT_SLOT_CHEST:     return "Chest";
            case EQUIPMENT_SLOT_WAIST:     return "Waist";
            case EQUIPMENT_SLOT_LEGS:      return "Legs";
            case EQUIPMENT_SLOT_FEET:      return "Feet";
            case EQUIPMENT_SLOT_WRISTS:    return "Wrists";
            case EQUIPMENT_SLOT_HANDS:     return "Hands";
            case EQUIPMENT_SLOT_FINGER1:   return "Finger 1";
            case EQUIPMENT_SLOT_FINGER2:   return "Finger 2";
            case EQUIPMENT_SLOT_TRINKET1:  return "Trinket 1";
            case EQUIPMENT_SLOT_TRINKET2:  return "Trinket 2";
            case EQUIPMENT_SLOT_BACK:      return "Back";
            case EQUIPMENT_SLOT_MAINHAND:  return "Main Hand";
            case EQUIPMENT_SLOT_OFFHAND:   return "Off Hand";
            case EQUIPMENT_SLOT_RANGED:    return "Ranged";
            case EQUIPMENT_SLOT_TABARD:    return "Tabard";
            default:                       return "Slot";
        }
    }

    using GearRank = std::tuple<uint32, uint32, float, int32>;

    GearRank RankGear(ItemPrototype const& proto)
    {
        float dps = 0.0f;
        if (proto.Class == ITEM_CLASS_WEAPON && proto.Delay > 0)
        {
            for (auto const& damage : proto.Damage)
                dps += (damage.DamageMin + damage.DamageMax) * 500.0f / proto.Delay;
        }
        return { proto.ItemLevel, proto.Quality, dps, proto.Armor };
    }

    std::string DescribeGearUpgrade(GearRank const& candidate, GearRank const& equipped)
    {
        auto const& [level, quality, dps, armor] = candidate;
        auto const& [oldLevel, oldQuality, oldDps, oldArmor] = equipped;
        if (level != oldLevel)
            return SafeFormat("ilvl {} > {}", level, oldLevel);
        if (quality != oldQuality)
            return SafeFormat("quality {} > {}", quality, oldQuality);
        if (dps != oldDps)
            return SafeFormat("DPS {:.2f} > {:.2f}", dps, oldDps);
        return SafeFormat("armor {} > {}", armor, oldArmor);
    }

    std::string ItemBindLabel(Item const* item, ItemPrototype const* proto)
    {
        if (item && item->IsSoulBound())
            return "soulbound";
        if (!proto)
            return "none";
        switch (proto->Bonding)
        {
            case BIND_WHEN_PICKED_UP:  return "bop";
            case BIND_WHEN_EQUIPPED:   return "boe";
            case BIND_WHEN_USE:        return "bou";
            default:                   return "none";
        }
    }

    struct GearSlotEntry
    {
        uint8 slot = 0;
        std::string label;
        uint32 entry = 0;
        std::string name;
        uint32 quality = 0;
        uint32 itemLevel = 0;
        uint32 durability = 0;
        uint32 maxDurability = 0;
        std::string bind = "none";
    };

    struct GearSnapshot
    {
        uint32 equippedCount = 0;
        uint32 brokenCount = 0;
        uint8 durabilityPct = 100;
        std::vector<GearSlotEntry> slots;
    };

    GearSnapshot ReadGearSnapshot(Player const* bot)
    {
        GearSnapshot snap;
        if (!bot)
            return snap;

        uint64_t totalCur = 0;
        uint64_t totalMax = 0;
        snap.slots.reserve(EQUIPMENT_SLOT_END - EQUIPMENT_SLOT_START);

        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            GearSlotEntry row;
            row.slot = slot;
            row.label = EquipmentSlotLabel(slot);

            Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (item)
            {
                ++snap.equippedCount;
                row.entry = item->GetEntry();
                if (ItemPrototype const* proto = item->GetProto())
                {
                    row.name = SanitizeField(proto->Name1, 64);
                    row.quality = proto->Quality;
                    row.itemLevel = proto->ItemLevel;
                    row.bind = ItemBindLabel(item, proto);
                }
                else
                {
                    row.bind = ItemBindLabel(item, nullptr);
                }
                if (row.name.empty())
                    row.name = "Item #" + std::to_string(row.entry);

                row.durability = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
                row.maxDurability = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
                if (row.maxDurability > 0)
                {
                    totalCur += row.durability;
                    totalMax += row.maxDurability;
                    if (row.durability == 0)
                        ++snap.brokenCount;
                }
            }
            snap.slots.push_back(std::move(row));
        }

        snap.durabilityPct = (totalMax == 0)
            ? 100
            : static_cast<uint8>(std::min<uint64_t>(100, (totalCur * 100) / totalMax));
        return snap;
    }

    struct BagContainerSummary
    {
        uint8 bagIndex = 0;
        std::string name;
        uint32 totalSlots = 0;
        uint32 freeSlots = 0;
        bool equipped = false;
    };

    struct BagSlotEntry
    {
        uint8 bagIndex = 0;
        uint8 slotIndex = 0;
        uint32 entry = 0;
        std::string name;
        uint32 quality = 0;
        uint32 count = 0;
        uint32 itemLevel = 0;
        uint32 itemClass = 0;
        uint32 itemSubClass = 0;
        uint32 invType = 0;
        std::string bind = "none";
        bool disenchant = false;
        bool usable = false;
        bool equipable = false;
        uint32 sellPrice = 0;
    };

    void PopulateBagSlotItem(Player const* bot, Item* item, BagSlotEntry& slotEntry)
    {
        if (!item)
            return;
        slotEntry.entry = item->GetEntry();
        slotEntry.count = std::max<uint32>(1, item->GetCount());
        ItemPrototype const* proto = item->GetProto();
        slotEntry.bind = ItemBindLabel(item, proto);
        if (proto)
        {
            slotEntry.name = SanitizeField(proto->Name1, 64);
            slotEntry.quality = proto->Quality;
            slotEntry.itemLevel = proto->ItemLevel;
            slotEntry.itemClass = proto->Class;
            slotEntry.itemSubClass = proto->SubClass;
            slotEntry.invType = proto->InventoryType;
            slotEntry.disenchant = (proto->DisenchantID != 0);
            slotEntry.sellPrice = proto->SellPrice;
            if (bot)
            {
                slotEntry.usable = (bot->CanUseItem(item) == EQUIP_ERR_OK);
                slotEntry.equipable = (proto->InventoryType != INVTYPE_NON_EQUIP && proto->InventoryType != INVTYPE_BAG);
            }
        }
        if (slotEntry.name.empty())
            slotEntry.name = "Item #" + std::to_string(slotEntry.entry);
    }

    struct BagInventorySnapshot
    {
        uint32 totalSlots = 0;
        uint32 freeSlots = 0;
        std::vector<BagContainerSummary> containers;
        std::vector<BagSlotEntry> slots;
    };

    BagInventorySnapshot ReadBagInventorySnapshot(Player const* bot)
    {
        BagInventorySnapshot snap;
        if (!bot)
            return snap;

        // Bag 0: Backpack (INVENTORY_SLOT_ITEM_START .. INVENTORY_SLOT_ITEM_END - 1)
        {
            BagContainerSummary bp;
            bp.bagIndex = 0;
            bp.name = "Backpack";
            bp.equipped = true;
            bp.totalSlots = INVENTORY_SLOT_ITEM_END - INVENTORY_SLOT_ITEM_START;

            for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            {
                BagSlotEntry slotEntry;
                slotEntry.bagIndex = 0;
                slotEntry.slotIndex = static_cast<uint8>((i - INVENTORY_SLOT_ITEM_START) + 1);

                Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
                if (item)
                    PopulateBagSlotItem(bot, item, slotEntry);
                else
                    ++bp.freeSlots;
                snap.slots.push_back(std::move(slotEntry));
            }
            snap.totalSlots += bp.totalSlots;
            snap.freeSlots += bp.freeSlots;
            snap.containers.push_back(std::move(bp));
        }

        // Bags 1..4: Equipped bag slots (INVENTORY_SLOT_BAG_START .. INVENTORY_SLOT_BAG_END - 1)
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
        {
            uint8 const bagNum = static_cast<uint8>((b - INVENTORY_SLOT_BAG_START) + 1);
            BagContainerSummary cs;
            cs.bagIndex = bagNum;

            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr;
            if (!bag)
            {
                cs.name = "Empty Bag Slot";
                cs.equipped = false;
                cs.totalSlots = 0;
                cs.freeSlots = 0;
                snap.containers.push_back(std::move(cs));
                continue;
            }

            cs.equipped = true;
            if (ItemPrototype const* bagProto = bagItem->GetProto())
                cs.name = SanitizeField(bagProto->Name1, 48);
            if (cs.name.empty())
                cs.name = "Bag " + std::to_string(bagNum);

            uint32 const bagSize = std::min<uint32>(bag->GetBagSize(), kMaxBagContainerSlots);
            cs.totalSlots = bagSize;
            cs.freeSlots = std::min<uint32>(bag->GetFreeSlots(), bagSize);

            for (uint32 s = 0; s < bagSize; ++s)
            {
                BagSlotEntry slotEntry;
                slotEntry.bagIndex = bagNum;
                slotEntry.slotIndex = static_cast<uint8>(s + 1);

                Item* item = bag->GetItemByPos(static_cast<uint8>(s));
                if (item)
                    PopulateBagSlotItem(bot, item, slotEntry);
                snap.slots.push_back(std::move(slotEntry));
            }
            snap.totalSlots += cs.totalSlots;
            snap.freeSlots += cs.freeSlots;
            snap.containers.push_back(std::move(cs));
        }

        return snap;
    }

    uint32 ClampPageSize(uint32 requestedPageSize)
    {
        if (requestedPageSize == 0)
            return kDefaultBagPageSize;
        return std::min<uint32>(kMaxBagPageSize, std::max<uint32>(1, requestedPageSize));
    }

    bool VerifyViewerAndBot(Player* viewer, Player* bot, std::string& denyReason)
    {
        if (!sAzerothFriendConfig->enable)
        {
            denyReason = "Azeroth Friend is disabled.";
            return false;
        }
        return AzerothFriendBotAdapter::VerifyOwnedBot(viewer, bot, denyReason);
    }
} // namespace

std::string ClassifyLifecycleStage(std::string const& kind,
                                   std::string const& outcomeCode,
                                   std::string const& detail)
{
    if (kind == "plan_claimed")
        return "requested";
    if (kind == "plan_step_started")
        return "dispatched";
    if (kind == "plan_step_completed")
        return "completed";

    if (outcomeCode.rfind("rejected_", 0) == 0 || detail.rfind("Rejected:", 0) == 0)
        return "rejected";
    if (kind == "plan_step_failed")
        return "failed";
    if (kind == "plan_interrupted")
        return "interrupted";
    return "other";
}

bool BuildPlannerDiagnosticsLines(Player* viewer, Player* bot,
                                  std::vector<std::string>& outLines,
                                  std::string& denyReason)
{
    outLines.clear();
    if (!VerifyViewerAndBot(viewer, bot, denyReason))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto* native = sAFNativeProvider;
    bool const nativeRunning = native ? native->IsRunning() : false;
    auto const nativeDiag = native ? native->GetDiagnostics()
                                   : AzerothFriend::NativeProviderService::Diagnostics{};

    AFActionEventPage const page = sAFDispatcher
        ? sAFDispatcher->GetBotEvents(botGuid, 0, kMaxPlannerEvents)
        : AFActionEventPage{};

    uint32 requestedCount = 0;
    uint32 rejectedCount = 0;
    uint32 dispatchedCount = 0;
    uint32 completedCount = 0;
    uint32 failedCount = 0;
    uint32 interruptedCount = 0;

    for (AFActionLifecycleEvent const& ev : page.events)
    {
        std::string const stage = ClassifyLifecycleStage(ev.kind, ev.outcomeCode, ev.detail);
        if (stage == "requested")
            ++requestedCount;
        else if (stage == "rejected")
            ++rejectedCount;
        else if (stage == "dispatched")
            ++dispatchedCount;
        else if (stage == "completed")
            ++completedCount;
        else if (stage == "failed")
            ++failedCount;
        else if (stage == "interrupted")
            ++interruptedCount;
    }

    outLines.push_back(SafeFormat("# Planner Diagnostics: {} (GUID {})", bot->GetName(), botGuid));
    outLines.push_back(SafeFormat(
        "native_provider: {} | eligible_bots: {} | scheduled: {} | valid: {} | failed: {}",
        nativeRunning ? "running" : "stopped",
        nativeDiag.eligibleBots,
        static_cast<unsigned long long>(nativeDiag.requestsScheduled),
        static_cast<unsigned long long>(nativeDiag.validResponses),
        static_cast<unsigned long long>(nativeDiag.failedResponses)));
    outLines.push_back(SafeFormat(
        "action_window: {} events | requested: {} | rejected: {} | dispatched: {} | completed: {} | failed: {} | interrupted: {}",
        static_cast<unsigned>(page.events.size()),
        requestedCount, rejectedCount, dispatchedCount, completedCount, failedCount, interruptedCount));

    if (page.events.empty())
    {
        outLines.push_back("No action lifecycle events recorded yet for this companion.");
        return true;
    }

    for (auto it = page.events.rbegin(); it != page.events.rend(); ++it)
    {
        AFActionLifecycleEvent const& ev = *it;
        std::string const stage = ClassifyLifecycleStage(ev.kind, ev.outcomeCode, ev.detail);
        std::string reason = SanitizeField(ev.detail, 120);
        if (reason.empty())
            reason = SanitizeField(ev.outcomeCode.empty() ? ev.kind : ev.outcomeCode, 64);

        outLines.push_back(SafeFormat(
            "#{} [{}] {} (plan={} step={}/{} rev={} code={}) - {}",
            static_cast<unsigned long long>(ev.seq),
            stage,
            ev.actionType.empty() ? "none" : SanitizeField(ev.actionType, 40),
            ev.planId.empty() ? "-" : SanitizeField(ev.planId, 32),
            static_cast<unsigned>(ev.stepIndex),
            static_cast<unsigned>(ev.totalSteps),
            ev.controlRevision,
            ev.outcomeCode.empty() ? "-" : SanitizeField(ev.outcomeCode, 40),
            reason));
    }

    return true;
}

bool BroadcastPlannerDiagnostics(Player* bot, Player* targetPlayer, std::string& denyReason)
{
    if (!VerifyViewerAndBot(targetPlayer, bot, denyReason))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto* native = sAFNativeProvider;
    bool const nativeRunning = native ? native->IsRunning() : false;
    auto const nativeDiag = native ? native->GetDiagnostics()
                                   : AzerothFriend::NativeProviderService::Diagnostics{};

    AFActionEventPage const page = sAFDispatcher
        ? sAFDispatcher->GetBotEvents(botGuid, 0, kMaxPlannerEvents)
        : AFActionEventPage{};

    uint32 requestedCount = 0;
    uint32 rejectedCount = 0;
    uint32 dispatchedCount = 0;
    uint32 completedCount = 0;
    uint32 failedCount = 0;
    uint32 interruptedCount = 0;

    std::vector<std::string> eventLines;
    eventLines.reserve(page.events.size());
    for (AFActionLifecycleEvent const& ev : page.events)
    {
        std::string const stage = ClassifyLifecycleStage(ev.kind, ev.outcomeCode, ev.detail);
        if (stage == "requested")
            ++requestedCount;
        else if (stage == "rejected")
            ++rejectedCount;
        else if (stage == "dispatched")
            ++dispatchedCount;
        else if (stage == "completed")
            ++completedCount;
        else if (stage == "failed")
            ++failedCount;
        else if (stage == "interrupted")
            ++interruptedCount;

        std::string reason = SanitizeField(ev.detail, 140);
        if (reason.empty())
            reason = SanitizeField(ev.outcomeCode.empty() ? ev.kind : ev.outcomeCode, 64);

        std::ostringstream evLine;
        evLine << "EVENT"
               << "|seq=" << ev.seq
               << "|ts=" << static_cast<long long>(ev.timestamp)
               << "|stage=" << stage
               << "|kind=" << SanitizeField(ev.kind, 32)
               << "|action=" << SanitizeField(ev.actionType, 40)
               << "|plan=" << SanitizeField(ev.planId, 36)
               << "|step=" << static_cast<unsigned>(ev.stepIndex)
               << "|total=" << static_cast<unsigned>(ev.totalSteps)
               << "|rev=" << ev.controlRevision
               << "|code=" << SanitizeField(ev.outcomeCode, 40)
               << "|reason=" << reason;
        eventLines.push_back(evLine.str());
    }

    std::ostringstream payload;
    payload << "HEADER"
            << "|bot=" << SanitizeField(bot->GetName(), 32)
            << "|guid=" << botGuid
            << "|running=" << (nativeRunning ? "1" : "0")
            << "|eligible=" << nativeDiag.eligibleBots
            << "|scheduled=" << nativeDiag.requestsScheduled
            << "|valid=" << nativeDiag.validResponses
            << "|failed=" << nativeDiag.failedResponses
            << "|requested=" << requestedCount
            << "|rejected=" << rejectedCount
            << "|dispatched=" << dispatchedCount
            << "|completed=" << completedCount
            << "|exec_failed=" << failedCount
            << "|interrupted=" << interruptedCount;

    for (std::string const& line : eventLines)
        payload << "\n" << line;

    AzerothFriendShared::SendTelemetry(bot, "FRIEND_PLANNER_DIAG", payload.str(), targetPlayer);
    return true;
}

std::vector<std::string> CollectBagUpgradeSummary(Player* bot)
{
    std::vector<std::string> lines;
    if (!bot || !bot->IsInWorld() || !bot->IsAlive())
        return lines;

    struct Candidate
    {
        Item* item;
        GearRank rank;
    };
    std::vector<Candidate> candidates;
    auto consider = [&](Item* item)
    {
        ItemPrototype const* proto = item ? item->GetProto() : nullptr;
        if (!proto || item->IsBroken() || item->IsInTrade() ||
            (proto->Class != ITEM_CLASS_ARMOR && proto->Class != ITEM_CLASS_WEAPON) ||
            (proto->Class == ITEM_CLASS_WEAPON && proto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE) ||
            bot->CanUseItem(proto) != EQUIP_ERR_OK)
            return;
        candidates.push_back({ item, RankGear(*proto) });
    };

    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        consider(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));

    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
    {
        Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr)
        {
            for (uint32 index = 0; index < bag->GetBagSize(); ++index)
                consider(bag->GetItemByPos(static_cast<uint8>(index)));
        }
    }

    std::stable_sort(candidates.begin(), candidates.end(), [](Candidate const& left, Candidate const& right)
    {
        return left.rank > right.rank;
    });

    std::array<ItemPrototype const*, EQUIPMENT_SLOT_END> equipped{};
    std::array<GearRank, EQUIPMENT_SLOT_END> equippedRanks{};
    std::array<bool, EQUIPMENT_SLOT_END> suggested{};
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
        {
            equipped[slot] = item->GetProto();
            if (equipped[slot])
                equippedRanks[slot] = RankGear(*equipped[slot]);
        }
    }

    for (Candidate const& candidate : candidates)
    {
        ItemPrototype const* proto = candidate.item->GetProto();
        uint8 bestSlot = NULL_SLOT;
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            if (suggested[slot] || slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD ||
                (equipped[slot] && candidate.rank <= equippedRanks[slot]) ||
                (bestSlot != NULL_SLOT && equippedRanks[slot] >= equippedRanks[bestSlot]) ||
                bot->FindEquipSlot(proto, slot, true) != slot)
                continue;

            if (slot == EQUIPMENT_SLOT_OFFHAND && proto->InventoryType == INVTYPE_WEAPON && !bot->CanDualWield())
                continue;
            bestSlot = slot;
        }
        if (bestSlot == NULL_SLOT)
            continue;

        suggested[bestSlot] = true;
        std::string const comparison = equipped[bestSlot]
            ? DescribeGearUpgrade(candidate.rank, equippedRanks[bestSlot])
            : SafeFormat("empty slot, ilvl {}", proto->ItemLevel);
        lines.push_back(SafeFormat("{}: [{}] ({})", EquipmentSlotLabel(bestSlot),
                                   SanitizeField(proto->Name1, 64), comparison));
    }

    return lines;
}

bool BuildGearLines(Player* viewer, Player* bot,
                    std::vector<std::string>& outLines,
                    std::string& denyReason)
{
    outLines.clear();
    if (!VerifyViewerAndBot(viewer, bot, denyReason))
        return false;

    GearSnapshot const snap = ReadGearSnapshot(bot);
    uint32 const botGuid = bot->GetObjectGuid().GetCounter();

    outLines.push_back(SafeFormat(
        "# Equipped Gear: {} (GUID {}) | {}/19 equipped | durability {}% | broken {}",
        bot->GetName(), botGuid, snap.equippedCount,
        static_cast<unsigned>(snap.durabilityPct), snap.brokenCount));

    for (GearSlotEntry const& slot : snap.slots)
    {
        if (slot.entry == 0)
        {
            outLines.push_back(SafeFormat("{}: (empty)", slot.label));
            continue;
        }
        std::string durStr;
        if (slot.maxDurability > 0)
            durStr = SafeFormat(" dur {}/{}", slot.durability, slot.maxDurability);
        outLines.push_back(SafeFormat(
            "{}: {} [id={} q={} ilvl={}{}]",
            slot.label, slot.name, slot.entry, slot.quality, slot.itemLevel, durStr));
    }

    std::vector<std::string> const upgrades = CollectBagUpgradeSummary(bot);
    if (!upgrades.empty())
    {
        outLines.push_back("Upgrades:");
        outLines.insert(outLines.end(), upgrades.begin(), upgrades.end());
    }

    return true;
}

bool BroadcastGearTelemetry(Player* bot, Player* targetPlayer, std::string& denyReason)
{
    if (!VerifyViewerAndBot(targetPlayer, bot, denyReason))
        return false;

    GearSnapshot const snap = ReadGearSnapshot(bot);
    uint32 const botGuid = bot->GetObjectGuid().GetCounter();

    std::ostringstream payload;
    payload << "HEADER"
            << "|bot=" << SanitizeField(bot->GetName(), 32)
            << "|guid=" << botGuid
            << "|equipped=" << snap.equippedCount
            << "|broken=" << snap.brokenCount
            << "|durability=" << static_cast<unsigned>(snap.durabilityPct);

    for (GearSlotEntry const& slot : snap.slots)
    {
        payload << "\nSLOT"
                << "|slot=" << static_cast<unsigned>(slot.slot)
                << "|label=" << slot.label
                << "|entry=" << slot.entry
                << "|name=" << slot.name
                << "|quality=" << slot.quality
                << "|ilvl=" << slot.itemLevel
                << "|dur=" << slot.durability
                << "|maxdur=" << slot.maxDurability
                << "|bind=" << slot.bind;
    }

    std::vector<std::string> const upgrades = CollectBagUpgradeSummary(bot);
    if (!upgrades.empty())
    {
        payload << "\nUpgrades:";
        for (std::string const& upgrade : upgrades)
            payload << "\nUPGRADE|summary=" << upgrade;
    }

    AzerothFriendShared::SendTelemetry(bot, "FRIEND_GEAR", payload.str(), targetPlayer);
    return true;
}

bool BuildBagPageLines(Player* viewer, Player* bot,
                       uint32 requestedPage, uint32 requestedPageSize,
                       std::vector<std::string>& outLines,
                       std::string& denyReason)
{
    outLines.clear();
    if (!VerifyViewerAndBot(viewer, bot, denyReason))
        return false;

    BagInventorySnapshot const snap = ReadBagInventorySnapshot(bot);
    uint32 const pageSize = ClampPageSize(requestedPageSize);
    uint32 const totalItems = static_cast<uint32>(snap.slots.size());
    uint32 const totalPages = std::max<uint32>(1, (totalItems + pageSize - 1) / pageSize);
    uint32 const page = std::min<uint32>(totalPages, std::max<uint32>(1, requestedPage));

    uint32 const startIdx = (page - 1) * pageSize;
    uint32 const endIdx = std::min<uint32>(totalItems, startIdx + pageSize);

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    outLines.push_back(SafeFormat(
        "# Bags: {} (GUID {}) | Page {}/{} | Free {}/{} slots",
        bot->GetName(), botGuid, page, totalPages, snap.freeSlots, snap.totalSlots));

    std::ostringstream bagSummary;
    bagSummary << "Containers:";
    for (size_t i = 0; i < snap.containers.size(); ++i)
    {
        BagContainerSummary const& cs = snap.containers[i];
        bagSummary << " [" << static_cast<unsigned>(cs.bagIndex) << "] " << cs.name;
        if (cs.equipped)
            bagSummary << " (" << cs.freeSlots << "/" << cs.totalSlots << " free)";
    }
    outLines.push_back(bagSummary.str());

    for (uint32 i = startIdx; i < endIdx; ++i)
    {
        BagSlotEntry const& slot = snap.slots[i];
        if (slot.entry == 0)
        {
            outLines.push_back(SafeFormat(
                "Bag {} Slot {}: (empty)",
                static_cast<unsigned>(slot.bagIndex),
                static_cast<unsigned>(slot.slotIndex)));
        }
        else
        {
            outLines.push_back(SafeFormat(
                "Bag {} Slot {}: {} x{} [id={} q={} ilvl={}]",
                static_cast<unsigned>(slot.bagIndex),
                static_cast<unsigned>(slot.slotIndex),
                slot.name, slot.count, slot.entry, slot.quality, slot.itemLevel));
        }
    }

    return true;
}

bool BroadcastBagsTelemetry(Player* bot, Player* targetPlayer,
                            uint32 requestedPage, uint32 requestedPageSize,
                            std::string& denyReason)
{
    if (!VerifyViewerAndBot(targetPlayer, bot, denyReason))
        return false;

    BagInventorySnapshot const snap = ReadBagInventorySnapshot(bot);
    uint32 const pageSize = ClampPageSize(requestedPageSize);
    uint32 const totalItems = static_cast<uint32>(snap.slots.size());
    uint32 const totalPages = std::max<uint32>(1, (totalItems + pageSize - 1) / pageSize);
    uint32 const page = std::min<uint32>(totalPages, std::max<uint32>(1, requestedPage));

    uint32 const startIdx = (page - 1) * pageSize;
    uint32 const endIdx = std::min<uint32>(totalItems, startIdx + pageSize);

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    std::ostringstream payload;
    payload << "HEADER"
            << "|bot=" << SanitizeField(bot->GetName(), 32)
            << "|guid=" << botGuid
            << "|page=" << page
            << "|pages=" << totalPages
            << "|page_size=" << pageSize
            << "|total_slots=" << snap.totalSlots
            << "|free_slots=" << snap.freeSlots;

    for (BagContainerSummary const& cs : snap.containers)
    {
        payload << "\nBAG"
                << "|index=" << static_cast<unsigned>(cs.bagIndex)
                << "|name=" << cs.name
                << "|equipped=" << (cs.equipped ? "1" : "0")
                << "|total=" << cs.totalSlots
                << "|free=" << cs.freeSlots;
    }

    for (uint32 i = startIdx; i < endIdx; ++i)
    {
        BagSlotEntry const& slot = snap.slots[i];
        payload << "\nITEM"
                << "|bag=" << static_cast<unsigned>(slot.bagIndex)
                << "|slot=" << static_cast<unsigned>(slot.slotIndex)
                << "|entry=" << slot.entry
                << "|name=" << slot.name
                << "|quality=" << slot.quality
                << "|count=" << slot.count
                << "|ilvl=" << slot.itemLevel
                << "|class=" << slot.itemClass
                << "|subclass=" << slot.itemSubClass
                << "|invtype=" << slot.invType
                << "|bind=" << slot.bind
                << "|disenchant=" << (slot.disenchant ? "1" : "0")
                << "|usable=" << (slot.usable ? "1" : "0")
                << "|equipable=" << (slot.equipable ? "1" : "0")
                << "|sell=" << slot.sellPrice;
    }

    AzerothFriendShared::SendTelemetry(bot, "FRIEND_BAGS", payload.str(), targetPlayer);
    return true;
}

bool BuildCraftLines(Player* viewer, Player* bot,
                     std::vector<std::string>& outLines,
                     std::string& denyReason)
{
    outLines.clear();
    if (!VerifyViewerAndBot(viewer, bot, denyReason))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto const summary = AzerothFriendProfessions::GetActiveCraftSummary(botGuid);
    std::string const active = summary.active
        ? SafeFormat("{} ({}/{})", summary.spellName, summary.completedCount, summary.requestedCount)
        : std::string();
    auto const recipes = AzerothFriendProfessions::ScanCraftableRecipes(bot);

    outLines.push_back(SafeFormat(
        "# Craftable Recipes: {} (GUID {}) | {} recipes",
        bot->GetName(), botGuid, static_cast<unsigned>(recipes.size())));
    outLines.push_back(SafeFormat("Active Craft: {}", active.empty() ? "none" : active));

    if (recipes.empty())
    {
        outLines.push_back("No craftable recipes found.");
        return true;
    }

    for (auto const& r : recipes)
    {
        std::string const& displayName = !r.outputItemName.empty() ? r.outputItemName : r.spellName;
        outLines.push_back(SafeFormat(
            "[{}] {} (spell={} item={} craftable={})",
            r.spellName, displayName, r.spellId, r.outputItemId, r.maxCraftable));
    }
    return true;
}

bool BroadcastCraftTelemetry(Player* bot, Player* targetPlayer, std::string& denyReason)
{
    if (!VerifyViewerAndBot(targetPlayer, bot, denyReason))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto const summary = AzerothFriendProfessions::GetActiveCraftSummary(botGuid);
    std::string const active = summary.active
        ? SafeFormat("{} ({}/{})", summary.spellName, summary.completedCount, summary.requestedCount)
        : std::string();
    auto const recipes = AzerothFriendProfessions::ScanCraftableRecipes(bot);

    std::ostringstream payload;
    payload << "HEADER"
            << "|bot=" << SanitizeField(bot->GetName(), 32)
            << "|guid=" << botGuid
            << "|active=" << SanitizeField(active.empty() ? "none" : active, 80)
            << "|count=" << recipes.size();

    for (auto const& r : recipes)
    {
        std::string const& displayName = !r.outputItemName.empty() ? r.outputItemName : r.spellName;
        std::string const flags = r.missingTools ? "missing_tools"
                                : (r.requiresSpellFocus ? SafeFormat("focus:{}", r.requiresSpellFocus) : "ready");
        payload << "\nRECIPE"
                << "|spell=" << r.spellId
                << "|name=" << SanitizeField(displayName, 64)
                << "|skill=" << SanitizeField(r.spellName, 32)
                << "|craftable=" << r.maxCraftable
                << "|reagents=" << SanitizeField(flags, 96);
    }

    AzerothFriendShared::SendTelemetry(bot, "FRIEND_CRAFT", payload.str(), targetPlayer);
    return true;
}

bool BuildChoicesLines(Player* viewer, Player* bot,
                       std::vector<std::string>& outLines,
                       std::string& denyReason)
{
    outLines.clear();
    if (!VerifyViewerAndBot(viewer, bot, denyReason))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    outLines.push_back(SafeFormat("# Choices & Orders: {} (GUID {})", bot->GetName(), botGuid));

#if !HAVE_TORTOISEBOTS
    outLines.push_back("TortoiseBots support not compiled.");
    return true;
#else
    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outLines.push_back("Bot AI unavailable.");
        return true;
    }

    std::vector<int> const kinds = ai::ChoiceKindsForClass(bot->GetClass());
    for (int kind : kinds)
    {
        std::string stored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::ChoiceOrderKey(kind))->Get();
        if (stored.empty())
            stored = "auto";
        std::string opts;
        for (int i = 0; i < ai::ChoiceWordCount(kind); ++i)
        {
            if (i > 0)
                opts += ", ";
            opts += ai::ChoiceWord(kind, i);
        }
        outLines.push_back(SafeFormat("Choice {}: {} [options: auto, {}]", ai::ChoiceKindWord(kind), stored, opts));
    }

    if (bot->GetClass() == CLASS_PALADIN)
    {
        for (int i = 0; i < ai::kBlessingOrderClassCount; ++i)
        {
            std::string stored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::BlessingOrderKey(i))->Get();
            if (stored.empty())
                stored = "auto";
            outLines.push_back(SafeFormat("Blessing {}: {}", ai::BlessingOrderClassWord(i), stored));
        }
        std::string const playersStored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::BlessingOrderPlayersKey())->Get();
        for (ai::BlessingPlayerOrder const& entry : ai::ParseBlessingPlayerOrders(playersStored))
            outLines.push_back(SafeFormat("Blessing Player {}: {}", entry.name, entry.word));
    }

    if (bot->GetClass() == CLASS_SHAMAN)
    {
        std::string mode = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::TotemModeKey())->Get();
        if (mode.empty())
            mode = "auto";
        outLines.push_back(SafeFormat("Totem Mode: {}", mode));
        for (int slot = 0; slot < 4; ++slot)
        {
            std::string stored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::TotemOrderKey(slot))->Get();
            if (stored.empty())
                stored = "none";
            std::uint32_t count = 0;
            char const* const* choices = ai::TotemChoicesForSlot(slot, count);
            std::string opts;
            for (std::uint32_t i = 0; i < count; ++i)
            {
                if (!opts.empty())
                    opts += ", ";
                opts += choices[i];
            }
            outLines.push_back(SafeFormat("Totem {}: {} [options: {}]", ai::TotemSlotName(slot), stored, opts));
        }
    }

    return true;
#endif
}

bool BroadcastChoicesTelemetry(Player* bot, Player* targetPlayer, std::string& denyReason)
{
    if (!VerifyViewerAndBot(targetPlayer, bot, denyReason))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    std::ostringstream payload;
    payload << "HEADER"
            << "|bot=" << SanitizeField(bot->GetName(), 32)
            << "|guid=" << botGuid
            << "|class=" << static_cast<unsigned>(bot->GetClass());

#if HAVE_TORTOISEBOTS
    if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
    {
        std::vector<int> const kinds = ai::ChoiceKindsForClass(bot->GetClass());
        for (int kind : kinds)
        {
            std::string stored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::ChoiceOrderKey(kind))->Get();
            if (stored.empty())
                stored = "auto";
            std::string opts;
            for (int i = 0; i < ai::ChoiceWordCount(kind); ++i)
            {
                if (i > 0)
                    opts += ',';
                opts += ai::ChoiceWord(kind, i);
            }
            payload << "\nCHOICE"
                    << "|kind=" << ai::ChoiceKindWord(kind)
                    << "|current=" << SanitizeField(stored, 32)
                    << "|options=" << opts;
        }

        if (bot->GetClass() == CLASS_PALADIN)
        {
            for (int i = 0; i < ai::kBlessingOrderClassCount; ++i)
            {
                std::string stored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::BlessingOrderKey(i))->Get();
                if (stored.empty())
                    stored = "auto";
                payload << "\nBLESSING"
                        << "|target=" << ai::BlessingOrderClassWord(i)
                        << "|current=" << SanitizeField(stored, 32);
            }
            std::string const playersStored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::BlessingOrderPlayersKey())->Get();
            for (ai::BlessingPlayerOrder const& entry : ai::ParseBlessingPlayerOrders(playersStored))
            {
                payload << "\nBLESSING_PLAYER"
                        << "|target=" << SanitizeField(entry.name, 32)
                        << "|current=" << SanitizeField(entry.word, 32);
            }
        }

        if (bot->GetClass() == CLASS_SHAMAN)
        {
            std::string mode = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::TotemModeKey())->Get();
            if (mode.empty())
                mode = "auto";
            payload << "\nTOTEM_MODE|current=" << SanitizeField(mode, 32);

            for (int slot = 0; slot < 4; ++slot)
            {
                std::string stored = ai->GetAiObjectContext()->GetValue<std::string>("manual saved string", ai::TotemOrderKey(slot))->Get();
                if (stored.empty())
                    stored = "none";
                std::uint32_t count = 0;
                char const* const* choices = ai::TotemChoicesForSlot(slot, count);
                std::string opts;
                for (std::uint32_t i = 0; i < count; ++i)
                {
                    if (i > 0)
                        opts += ',';
                    opts += choices[i];
                }
                payload << "\nTOTEM"
                        << "|slot=" << ai::TotemSlotName(slot)
                        << "|current=" << SanitizeField(stored, 40)
                        << "|options=" << opts;
            }
        }
    }
#endif

    AzerothFriendShared::SendTelemetry(bot, "FRIEND_CHOICES", payload.str(), targetPlayer);
    return true;
}
} // namespace AzerothFriendInspector
