#include "AzerothFriendInspector.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendUtilities.h"
#include "Objects/Bag.h"
#include "Objects/Item.h"
#include "Objects/ItemPrototype.h"
#include "Objects/Player.h"
#include <algorithm>
#include <sstream>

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
    };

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
                {
                    slotEntry.entry = item->GetEntry();
                    slotEntry.count = std::max<uint32>(1, item->GetCount());
                    if (ItemPrototype const* proto = item->GetProto())
                    {
                        slotEntry.name = SanitizeField(proto->Name1, 64);
                        slotEntry.quality = proto->Quality;
                        slotEntry.itemLevel = proto->ItemLevel;
                    }
                    if (slotEntry.name.empty())
                        slotEntry.name = "Item #" + std::to_string(slotEntry.entry);
                }
                else
                {
                    ++bp.freeSlots;
                }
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
            Bag* bag = bagItem ? bagItem->ToBag() : nullptr;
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
                {
                    slotEntry.entry = item->GetEntry();
                    slotEntry.count = std::max<uint32>(1, item->GetCount());
                    if (ItemPrototype const* proto = item->GetProto())
                    {
                        slotEntry.name = SanitizeField(proto->Name1, 64);
                        slotEntry.quality = proto->Quality;
                        slotEntry.itemLevel = proto->ItemLevel;
                    }
                    if (slotEntry.name.empty())
                        slotEntry.name = "Item #" + std::to_string(slotEntry.entry);
                }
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
                << "|maxdur=" << slot.maxDurability;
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
                << "|ilvl=" << slot.itemLevel;
    }

    AzerothFriendShared::SendTelemetry(bot, "FRIEND_BAGS", payload.str(), targetPlayer);
    return true;
}
} // namespace AzerothFriendInspector
