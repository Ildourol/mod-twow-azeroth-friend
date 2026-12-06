#include "AzerothFriendProfessions.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendMovement.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendRoute.h"
#include "AzerothFriendWorldIndex.h"

#include "Chat/Chat.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "Maps/PathFinder.h"
#include "ObjectAccessor.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/Item.h"
#include "Objects/ItemPrototype.h"
#include "Objects/Player.h"
#include "Opcodes.h"
#include "QuestDef.h"
#include "Database/DBCStores.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#if HAVE_TORTOISEBOTS
#include "runtime/RunGivenItemRegistry.h"
#endif

#include <algorithm>
#include <chrono>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace AzerothFriendProfessions
{
namespace
{
    constexpr uint32 kFishingSpellId = 7731;
    constexpr uint32 kFishingSkillSpellId = 7620;

    uint64 NowSteadyMs()
    {
        auto const now = std::chrono::steady_clock::now().time_since_epoch();
        return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
    }

    void NotifyOwner(Player* owner, bool ok, std::string const& message)
    {
        if (!owner || message.empty())
            return;
        if (WorldSession* session = owner->GetSession())
        {
            if (!session->IsHeadless() && session->HasNetworkTransport())
                ChatHandler(session).PSendSysMessage("Azeroth Friend [%s]: %s", ok ? "OK" : "Denied", message.c_str());
        }
    }

    uint32 GetBotControlRevision(uint32 botGuid)
    {
        if (!sAFLiveState)
            return 0;
        AzerothFriend::BotControlRecord rec;
        if (sAFLiveState->GetBotControl(botGuid, rec))
            return rec.controlRevision;
        return 0;
    }

#if HAVE_TORTOISEBOTS
    struct FishingSession
    {
        bool active = false;
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint64 startedAtMs = 0;
        uint64 expiresAtMs = 0;
        uint64 nextCastAtMs = 0;
        uint32 durationSeconds = kDefaultFishingDurationSeconds;
        uint32 casts = 0;
        uint32 bobberUses = 0;
        uint32 maxCasts = kMaxFishingCasts;
        bool acquiredLease = false;
        bool hadFollowStrategy = false;
        bool hadStayStrategy = false;
        bool hadFishStrategy = false;
    };

    struct RepairTask
    {
        bool active = false;
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        float targetX = 0.0f;
        float targetY = 0.0f;
        float targetZ = 0.0f;
        std::string vendorName;
        uint32 budgetCopper = 0;
        bool hasBudget = false;
        uint64 expiresAtMs = 0;
        uint64 nextMoveAtMs = 0;
    };

    struct JunkPreviewSnapshot
    {
        std::string token;
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint32 controlRevision = 0;
        uint64 expiresAtMs = 0;
        uint32 expectedCopper = 0;
        std::vector<ObjectGuid> itemGuids;
    };

    struct SellTask
    {
        bool active = false;
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        float targetX = 0.0f;
        float targetY = 0.0f;
        float targetZ = 0.0f;
        std::string vendorName;
        std::vector<ObjectGuid> itemGuids;
        uint64 expiresAtMs = 0;
        uint64 nextMoveAtMs = 0;
    };

    std::unordered_map<uint32, FishingSession> g_fishingSessions;
    std::unordered_map<uint32, RepairTask> g_repairTasks;
    std::unordered_map<uint32, JunkPreviewSnapshot> g_junkPreviews;
    std::unordered_map<uint32, SellTask> g_sellTasks;
    uint32 g_previewSeq = 0;

    bool IsFishingSpell(Spell const* spell)
    {
        if (!spell || !spell->m_spellInfo)
            return false;
        if (spell->m_spellInfo->Id == kFishingSpellId || spell->m_spellInfo->Id == kFishingSkillSpellId)
            return true;
        return spell->m_spellInfo->SpellName[0].rfind("Fishing", 0) == 0;
    }

    Item* FindBestFishingPole(Player* bot, bool& alreadyEquipped)
    {
        alreadyEquipped = false;
        if (!bot)
            return nullptr;

        Item* mainHand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        if (mainHand && mainHand->GetProto() &&
            mainHand->GetProto()->Class == ITEM_CLASS_WEAPON &&
            mainHand->GetProto()->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE)
        {
            alreadyEquipped = true;
            return mainHand;
        }

        Item* best = nullptr;
        auto consider = [&](Item* candidate)
        {
            if (!candidate || !candidate->GetProto())
                return;
            if (candidate->GetProto()->Class != ITEM_CLASS_WEAPON ||
                candidate->GetProto()->SubClass != ITEM_SUBCLASS_WEAPON_FISHING_POLE)
                return;
            if (!best || candidate->GetProto()->ItemLevel > best->GetProto()->ItemLevel)
                best = candidate;
        };

        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            consider(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));

        for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bagSlot);
            Bag* bag = bagItem ? bagItem->ToBag() : nullptr;
            if (!bag)
                continue;
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                consider(bag->GetItemByPos(static_cast<uint8>(slot)));
        }
        return best;
    }

    void CleanupFishingSession(Player* bot, FishingSession const& session)
    {
        if (!bot)
            return;

        if (Spell* channeled = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        {
            if (IsFishingSpell(channeled))
                bot->InterruptSpell(CURRENT_CHANNELED_SPELL);
        }

        AzerothFriendPlayerbotActions::DoAction(bot, "equip upgrades");

        if (session.acquiredLease)
        {
            AzerothFriendAiControl::Release(bot, "fishing ended", false);
            return;
        }

        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
        {
            if (!session.hadFishStrategy && ai->HasStrategy("fish", BotState::BOT_STATE_NON_COMBAT))
                ai->ChangeStrategy("-fish", BotState::BOT_STATE_NON_COMBAT);

            if (session.hadFollowStrategy && !ai->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT))
                ai->ChangeStrategy("+follow", BotState::BOT_STATE_NON_COMBAT);
            else if (!session.hadFollowStrategy && ai->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT))
                ai->ChangeStrategy("-follow", BotState::BOT_STATE_NON_COMBAT);

            if (session.hadStayStrategy && !ai->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT))
                ai->ChangeStrategy("+stay", BotState::BOT_STATE_NON_COMBAT);
            else if (!session.hadStayStrategy && ai->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT))
                ai->ChangeStrategy("-stay", BotState::BOT_STATE_NON_COMBAT);
        }

    }

    Creature* FindInteractableServiceNpc(Player* bot, uint32 npcFlag)
    {
        if (!bot || !bot->IsInWorld())
            return nullptr;

        std::list<Creature*> nearby;
        MaNGOS::AnyUnitInObjectRangeCheck check(bot, INTERACTION_DISTANCE);
        MaNGOS::CreatureListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
        Cell::VisitGridObjects(bot, searcher, INTERACTION_DISTANCE);

        for (Creature* candidate : nearby)
        {
            if (!candidate)
                continue;
            if (Creature* valid = bot->GetNPCIfCanInteractWith(candidate->GetObjectGuid(), npcFlag))
                return valid;
        }
        return nullptr;
    }

    bool IsDestinationReachable(Player* bot, float x, float y, float z)
    {
        if (!bot || !bot->IsInWorld())
            return false;
        PathFinder path(bot);
        AzerothFriendRoute::Filter(bot, path);
        if (!path.calculate(x, y, z, false))
            return false;
        PathType const ptype = path.getPathType();
        if (ptype & PATHFIND_NOPATH)
            return false;
        return !path.getPath().empty();
    }

    uint64 ComputeMissingDurability(Player* bot)
    {
        if (!bot)
            return 0;
        uint64 missing = 0;
        auto addItem = [&](Item* item)
        {
            if (!item)
                return;
            uint32 const maxDur = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
            if (!maxDur)
                return;
            uint32 const curDur = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
            if (curDur < maxDur)
                missing += (maxDur - curDur);
        };

        for (int i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            addItem(bot->GetItemByPos(uint16((INVENTORY_SLOT_BAG_0 << 8) | i)));

        for (int bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            for (int slot = 0; slot < MAX_BAG_SIZE; ++slot)
                addItem(bot->GetItemByPos(uint16((bag << 8) | slot)));

        return missing;
    }

    uint32 EstimateRepairCost(Player* bot, float discountMod)
    {
        if (!bot)
            return 0;
        uint32 totalCost = 0;
        auto addCost = [&](Item* item)
        {
            if (!item)
                return;
            uint32 const maxDur = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
            if (!maxDur)
                return;
            uint32 const curDur = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
            if (curDur >= maxDur)
                return;
            uint32 const lost = maxDur - curDur;
            ItemPrototype const* proto = item->GetProto();
            if (!proto)
                return;
            DurabilityCostsEntry const* dcost = sDurabilityCostsStore.LookupEntry(proto->ItemLevel);
            if (!dcost)
                return;
            uint32 const dQualitymodEntryId = (proto->Quality + 1) * 2;
            DurabilityQualityEntry const* dQuality = sDurabilityQualityStore.LookupEntry(dQualitymodEntryId);
            if (!dQuality)
                return;
            uint32 const dmult = dcost->multiplier[ItemSubClassToDurabilityMultiplierId(proto->Class, proto->SubClass)];
            uint32 cost = uint32(lost * dmult * double(dQuality->quality_mod));
            cost = uint32(cost * discountMod);
            if (cost == 0)
                cost = 1;
            totalCost += cost;
        };

        for (int i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            addCost(bot->GetItemByPos(uint16((INVENTORY_SLOT_BAG_0 << 8) | i)));

        for (int bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
            for (int slot = 0; slot < MAX_BAG_SIZE; ++slot)
                addCost(bot->GetItemByPos(uint16((bag << 8) | slot)));

        return totalCost;
    }

    bool ExecuteRepairAtVendor(Player* bot, Creature* vendor, uint32 budgetCopper, bool hasBudget, std::string& outMessage)
    {
        uint64 const missingBefore = ComputeMissingDurability(bot);
        if (missingBefore == 0)
        {
            outMessage = std::string(bot->GetName()) + ": repair_errand complete (no items needed repair).";
            return true;
        }

        float const discountMod = bot->GetReputationPriceDiscount(vendor);
        uint32 const actualCost = EstimateRepairCost(bot, discountMod);
        uint32 const moneyBefore = bot->GetMoney();

        if (hasBudget && actualCost > budgetCopper)
        {
            std::ostringstream oss;
            oss << bot->GetName() << ": repair_errand rejected at " << vendor->GetName()
                << " (cost " << actualCost << "c exceeds budget " << budgetCopper << "c).";
            outMessage = oss.str();
            return false;
        }

        if (moneyBefore < actualCost)
        {
            std::ostringstream oss;
            oss << bot->GetName() << ": repair_errand rejected at " << vendor->GetName()
                << " (insufficient funds: need " << actualCost << "c, have " << moneyBefore << "c).";
            outMessage = oss.str();
            return false;
        }

        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "repair");
        uint32 const moneyAfter = bot->GetMoney();
        uint64 const missingAfter = ComputeMissingDurability(bot);
        uint32 const spent = (moneyBefore >= moneyAfter) ? (moneyBefore - moneyAfter) : 0;
        uint64 const repairedPoints = (missingBefore >= missingAfter) ? (missingBefore - missingAfter) : 0;

        std::ostringstream oss;
        if (ok && (spent > 0 || repairedPoints > 0))
        {
            oss << bot->GetName() << ": repair_errand repaired " << repairedPoints
                << " durability at " << vendor->GetName() << " for " << spent
                << "c (remaining " << moneyAfter << "c).";
            outMessage = oss.str();
            return true;
        }

        oss << bot->GetName() << ": repair_errand failed at " << vendor->GetName()
            << " (spent " << spent << "c, remaining durability deficit " << missingAfter << ").";
        outMessage = oss.str();
        return false;
    }

    bool IsActiveQuestRequiredItem(Player* bot, uint32 itemEntry)
    {
        if (!bot || itemEntry == 0)
            return false;
        for (auto const& kv : bot->getQuestStatusMap())
        {
            uint32 const questId = kv.first;
            if (!questId || !bot->IsCurrentQuest(questId))
                continue;
            Quest const* q = sObjectMgr.GetQuestTemplate(questId);
            if (!q)
                continue;
            if (q->GetSrcItemId() == itemEntry)
                return true;
            for (int i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
            {
                if (q->ReqItemId[i] == itemEntry)
                    return true;
            }
            for (int i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
            {
                if (q->ReqSourceId[i] == itemEntry)
                    return true;
            }
        }
        return false;
    }

    enum class JunkCheckResult : uint8
    {
        Eligible = 0,
        NotPoorOrZeroValue = 1,
        ProtectedEquipped = 2,
        ProtectedLocked = 3,
        ProtectedQuest = 4,
        ProtectedOther = 5
    };

    JunkCheckResult ClassifyJunkItem(Player* bot, Item* item)
    {
        if (!bot || !item)
            return JunkCheckResult::NotPoorOrZeroValue;

        if (item->IsEquipped() || bot->IsEquipmentPos(item->GetPos()))
            return JunkCheckResult::ProtectedEquipped;

        if (bot->IsBankPos(item->GetPos()))
            return JunkCheckResult::ProtectedOther;

        ItemPrototype const* proto = item->GetProto();
        if (!proto)
            return JunkCheckResult::NotPoorOrZeroValue;

        if (proto->LockID && !item->HasFlag(ITEM_FIELD_FLAGS, ITEM_DYNFLAG_UNLOCKED))
            return JunkCheckResult::ProtectedLocked;

        if (proto->Class == ITEM_CLASS_QUEST ||
            proto->Bonding == BIND_QUEST_ITEM ||
            proto->Bonding == BIND_QUEST_ITEM1 ||
            proto->StartQuest != 0 ||
            proto->IsQuestItem ||
            IsActiveQuestRequiredItem(bot, proto->ItemId))
        {
            return JunkCheckResult::ProtectedQuest;
        }

        if (TortoiseBots::RunGivenItems::Has(item->GetGUIDLow()))
            return JunkCheckResult::ProtectedOther;

        if (item->IsBag())
        {
            Bag const* bag = item->ToBag();
            if (!bag || !bag->IsEmpty())
                return JunkCheckResult::ProtectedOther;
        }

        if (proto->Quality != ITEM_QUALITY_POOR || proto->SellPrice == 0)
            return JunkCheckResult::NotPoorOrZeroValue;

        return JunkCheckResult::Eligible;
    }

    struct JunkScanSummary
    {
        std::vector<ObjectGuid> itemGuids;
        uint32 totalCount = 0;
        uint32 expectedCopper = 0;
        uint32 protectedQuest = 0;
        uint32 protectedEquipped = 0;
        uint32 protectedLocked = 0;
        uint32 protectedOther = 0;
        std::vector<std::string> sampleNames;
    };

    JunkScanSummary ScanBagJunk(Player* bot)
    {
        JunkScanSummary summary;
        if (!bot)
            return summary;

        auto inspectItem = [&](Item* item)
        {
            if (!item)
                return;
            switch (ClassifyJunkItem(bot, item))
            {
                case JunkCheckResult::Eligible:
                {
                    ItemPrototype const* proto = item->GetProto();
                    uint32 const count = item->GetCount();
                    summary.itemGuids.push_back(item->GetObjectGuid());
                    summary.totalCount += count;
                    summary.expectedCopper += proto->SellPrice * count;
                    if (summary.sampleNames.size() < 3)
                        summary.sampleNames.push_back(proto->Name1);
                    break;
                }
                case JunkCheckResult::ProtectedQuest:
                    ++summary.protectedQuest;
                    break;
                case JunkCheckResult::ProtectedEquipped:
                    ++summary.protectedEquipped;
                    break;
                case JunkCheckResult::ProtectedLocked:
                    ++summary.protectedLocked;
                    break;
                case JunkCheckResult::ProtectedOther:
                    ++summary.protectedOther;
                    break;
                case JunkCheckResult::NotPoorOrZeroValue:
                default:
                    break;
            }
        };

        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            inspectItem(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));

        for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bagSlot);
            Bag* bag = bagItem ? bagItem->ToBag() : nullptr;
            if (!bag)
                continue;
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                inspectItem(bag->GetItemByPos(static_cast<uint8>(slot)));
        }

        return summary;
    }

    bool ExecuteSellAtVendor(Player* bot, Creature* vendor, std::vector<ObjectGuid> const& itemGuids, std::string& outMessage)
    {
        uint32 soldStacks = 0;
        uint32 skippedProtectedOrMissing = 0;
        uint32 const moneyBefore = bot->GetMoney();

        for (ObjectGuid const& itemGuid : itemGuids)
        {
            Item* item = bot->GetItemByGuid(itemGuid);
            if (!item || ClassifyJunkItem(bot, item) != JunkCheckResult::Eligible)
            {
                ++skippedProtectedOrMissing;
                continue;
            }

            uint32 const count = std::min<uint32>(item->GetCount(), 255u);
            if (count == 0)
            {
                ++skippedProtectedOrMissing;
                continue;
            }

            WorldPacket pkt(CMSG_SELL_ITEM);
            pkt << vendor->GetObjectGuid() << itemGuid << static_cast<uint8>(count);
            bot->GetSession()->HandleSellItemOpcode(pkt);

            Item* remaining = bot->GetItemByGuid(itemGuid);
            if (!remaining || remaining->GetCount() < count)
                ++soldStacks;
            else
                ++skippedProtectedOrMissing;
        }

        uint32 const moneyAfter = bot->GetMoney();
        uint32 const earned = (moneyAfter >= moneyBefore) ? (moneyAfter - moneyBefore) : 0;

        std::ostringstream oss;
        oss << bot->GetName() << ": sell_junk sold " << soldStacks << " stack(s) at "
            << vendor->GetName() << " for " << earned << "c (balance " << moneyAfter << "c";
        if (skippedProtectedOrMissing > 0)
            oss << ", skipped " << skippedProtectedOrMissing << " on revalidation";
        oss << ").";
        outMessage = oss.str();
        return soldStacks > 0;
    }
#endif
} // namespace

bool StartFishing(Player* issuer, Player* bot, uint32 durationSeconds, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)durationSeconds;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    if (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported())
    {
        outMessage = std::string(bot->GetName()) + ": fish_start rejected (bot must be alive, out of combat, and not teleporting).";
        return false;
    }

    if (bot->IsInWater() || bot->IsUnderwater())
    {
        outMessage = std::string(bot->GetName()) + ": fish_start rejected (bot cannot fish while swimming).";
        return false;
    }

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    if (g_fishingSessions.find(botGuid) != g_fishingSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": fishing session already active (use fish_status or fish_cancel).";
        return false;
    }

    if (bot->GetSkillValue(SKILL_FISHING) == 0 && !bot->HasSpell(kFishingSkillSpellId) && !bot->HasSpell(kFishingSpellId))
    {
        outMessage = std::string(bot->GetName()) + ": fish_start rejected (bot does not know Fishing).";
        return false;
    }

    bool alreadyEquipped = false;
    Item* pole = FindBestFishingPole(bot, alreadyEquipped);
    if (!pole)
    {
        outMessage = std::string(bot->GetName()) + ": fish_start rejected (no fishing pole in bags or equipped).";
        return false;
    }

    if (!alreadyEquipped)
    {
        uint16 dest = 0;
        if (bot->CanEquipItem(EQUIPMENT_SLOT_MAINHAND, dest, pole, true) != EQUIP_ERR_OK)
        {
            outMessage = std::string(bot->GetName()) + ": fish_start rejected (unable to equip fishing pole).";
            return false;
        }
        bot->SwapItem(pole->GetPos(), dest);
    }

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        if (!alreadyEquipped)
            AzerothFriendPlayerbotActions::DoAction(bot, "equip upgrades");
        outMessage = "Target bot AI is unavailable.";
        return false;
    }

    if (!ai->CanCastSpell(kFishingSpellId, bot, 0, true))
    {
        if (!alreadyEquipped)
            AzerothFriendPlayerbotActions::DoAction(bot, "equip upgrades");
        outMessage = std::string(bot->GetName()) + ": fish_start rejected (cannot cast Fishing here; ensure bot faces fishable water).";
        return false;
    }

    uint32 const boundedDuration = std::clamp(
        durationSeconds == 0 ? kDefaultFishingDurationSeconds : durationSeconds,
        kMinFishingDurationSeconds,
        kMaxFishingDurationSeconds);

    FishingSession session;
    session.active = true;
    session.botGuid = botGuid;
    session.masterGuid = issuer->GetObjectGuid().GetCounter();
    session.mapId = bot->GetMapId();
    session.instanceId = bot->GetInstanceId();
    session.durationSeconds = boundedDuration;
    session.startedAtMs = NowSteadyMs();
    session.expiresAtMs = session.startedAtMs + static_cast<uint64>(boundedDuration) * 1000ULL;
    session.nextCastAtMs = session.startedAtMs + 2500ULL;
    session.hadFollowStrategy = ai->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT);
    session.hadStayStrategy = ai->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT);
    session.hadFishStrategy = ai->HasStrategy("fish", BotState::BOT_STATE_NON_COMBAT);

    if (!AzerothFriendAiControl::IsLeased(bot))
        session.acquiredLease = AzerothFriendAiControl::Acquire(bot, boundedDuration + 15);

    bot->StopMoving();
    ai->ChangeStrategy("+stay,-follow", BotState::BOT_STATE_NON_COMBAT);

    if (!ai->CastSpell(kFishingSpellId, bot))
    {
        CleanupFishingSession(bot, session);
        outMessage = std::string(bot->GetName()) + ": fish_start failed to cast Fishing.";
        return false;
    }

    session.casts = 1;
    g_fishingSessions[botGuid] = session;

    std::ostringstream oss;
    oss << bot->GetName() << ": fishing started (duration=" << boundedDuration
        << "s, max_casts=" << session.maxCasts << ").";
    outMessage = oss.str();
    return true;
#endif
}

bool FishingStatus(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto it = g_fishingSessions.find(botGuid);
    if (it == g_fishingSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": fishing status = inactive.";
        return true;
    }

    FishingSession const& session = it->second;
    uint64 const now = NowSteadyMs();
    uint64 const remainingSec = (session.expiresAtMs > now) ? ((session.expiresAtMs - now) / 1000ULL) : 0ULL;
    std::ostringstream oss;
    oss << bot->GetName() << ": fishing status = active (remaining=" << remainingSec
        << "s, casts=" << session.casts << "/" << session.maxCasts
        << ", bobber_uses=" << session.bobberUses << ").";
    outMessage = oss.str();
    return true;
#endif
}

bool CancelFishing(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto it = g_fishingSessions.find(botGuid);
    if (it == g_fishingSessions.end())
    {
        if (Spell* channeled = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        {
            if (IsFishingSpell(channeled))
                bot->InterruptSpell(CURRENT_CHANNELED_SPELL);
        }
        outMessage = std::string(bot->GetName()) + ": no active fishing session.";
        return true;
    }

    FishingSession const session = it->second;
    g_fishingSessions.erase(it);
    CleanupFishingSession(bot, session);

    std::ostringstream oss;
    oss << bot->GetName() << ": fishing cancelled (casts=" << session.casts
        << ", bobber_uses=" << session.bobberUses << ").";
    outMessage = oss.str();
    return true;
#endif
}

bool StartRepairErrand(Player* issuer, Player* bot, uint32 budgetCopper, bool hasBudget, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)budgetCopper;
    (void)hasBudget;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    if (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported())
    {
        outMessage = std::string(bot->GetName()) + ": repair_errand rejected (bot must be alive, out of combat, and not teleporting).";
        return false;
    }

    uint64 const missing = ComputeMissingDurability(bot);
    if (missing == 0)
    {
        outMessage = std::string(bot->GetName()) + ": repair_errand complete (no items need repair).";
        return true;
    }

    uint32 const estimatedCost = EstimateRepairCost(bot, 1.0f);
    if (hasBudget && estimatedCost > budgetCopper)
    {
        std::ostringstream oss;
        oss << bot->GetName() << ": repair_errand rejected (estimated cost " << estimatedCost
            << "c exceeds budget " << budgetCopper << "c).";
        outMessage = oss.str();
        return false;
    }

    if (bot->GetMoney() < estimatedCost)
    {
        std::ostringstream oss;
        oss << bot->GetName() << ": repair_errand rejected (insufficient funds: est. " << estimatedCost
            << "c, bot has " << bot->GetMoney() << "c).";
        outMessage = oss.str();
        return false;
    }

    if (Creature* vendor = FindInteractableServiceNpc(bot, UNIT_NPC_FLAG_REPAIR))
        return ExecuteRepairAtVendor(bot, vendor, budgetCopper, hasBudget, outMessage);

    AutopilotPlace place;
    if (!AzerothFriendWorldIndex::NearestService(bot, AutopilotService::Repair, place))
    {
        outMessage = std::string(bot->GetName()) + ": repair_errand rejected (no repair vendor found on current map).";
        return false;
    }

    if (!IsDestinationReachable(bot, place.x, place.y, place.z))
    {
        outMessage = std::string(bot->GetName()) + ": repair_errand rejected (nearest repair vendor '" + place.name + "' is unreachable).";
        return false;
    }

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    RepairTask task;
    task.active = true;
    task.botGuid = botGuid;
    task.masterGuid = issuer->GetObjectGuid().GetCounter();
    task.mapId = bot->GetMapId();
    task.instanceId = bot->GetInstanceId();
    task.targetX = place.x;
    task.targetY = place.y;
    task.targetZ = place.z;
    task.vendorName = place.name;
    task.budgetCopper = budgetCopper;
    task.hasBudget = hasBudget;
    task.expiresAtMs = NowSteadyMs() + static_cast<uint64>(kErrandTravelTimeoutSeconds) * 1000ULL;
    task.nextMoveAtMs = NowSteadyMs() + 2000ULL;

    if (!AzerothFriendBotController::MoveToNpcInteractRangeCoords(bot, place.x, place.y, place.z))
    {
        outMessage = std::string(bot->GetName()) + ": repair_errand failed to start movement to " + place.name + ".";
        return false;
    }

    g_repairTasks[botGuid] = task;
    std::ostringstream oss;
    oss << bot->GetName() << ": repair_errand travelling to " << place.name
        << " (est. cost " << estimatedCost << "c";
    if (hasBudget)
        oss << ", budget " << budgetCopper << "c";
    oss << ").";
    outMessage = oss.str();
    return true;
#endif
}

bool PreviewSellJunk(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    JunkScanSummary const scan = ScanBagJunk(bot);
    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    if (scan.itemGuids.empty())
    {
        g_junkPreviews.erase(botGuid);
        std::ostringstream oss;
        oss << bot->GetName() << ": sell_junk_preview found 0 eligible poor-quality items"
            << " (protected: quest=" << scan.protectedQuest
            << ", equipped=" << scan.protectedEquipped
            << ", locked=" << scan.protectedLocked << ").";
        outMessage = oss.str();
        return true;
    }

    ++g_previewSeq;
    JunkPreviewSnapshot snap;
    snap.token = "jk_" + std::to_string(botGuid) + "_" + std::to_string(g_previewSeq);
    snap.botGuid = botGuid;
    snap.masterGuid = issuer->GetObjectGuid().GetCounter();
    snap.mapId = bot->GetMapId();
    snap.instanceId = bot->GetInstanceId();
    snap.controlRevision = GetBotControlRevision(botGuid);
    snap.expiresAtMs = NowSteadyMs() + kJunkPreviewTtlMs;
    snap.expectedCopper = scan.expectedCopper;
    snap.itemGuids = scan.itemGuids;
    g_junkPreviews[botGuid] = snap;

    std::ostringstream oss;
    oss << bot->GetName() << ": sell_junk_preview " << scan.itemGuids.size() << " stack(s) ("
        << scan.totalCount << " items, est. " << scan.expectedCopper << "c"
        << "; protected quest=" << scan.protectedQuest
        << ", equipped=" << scan.protectedEquipped
        << ", locked=" << scan.protectedLocked
        << "). Confirm with: .af run " << bot->GetName() << " sell_junk " << snap.token;
    outMessage = oss.str();
    return true;
#endif
}

bool StartSellJunk(Player* issuer, Player* bot, std::string const& token, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)token;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    if (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported())
    {
        outMessage = std::string(bot->GetName()) + ": sell_junk rejected (bot must be alive, out of combat, and not teleporting).";
        return false;
    }

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    auto it = g_junkPreviews.find(botGuid);
    if (it == g_junkPreviews.end())
    {
        outMessage = std::string(bot->GetName()) + ": sell_junk rejected (no preview found; run sell_junk_preview first).";
        return false;
    }

    JunkPreviewSnapshot const snap = it->second;
    uint64 const now = NowSteadyMs();
    if (token.empty() || snap.token != token ||
        snap.masterGuid != issuer->GetObjectGuid().GetCounter() ||
        snap.mapId != bot->GetMapId() ||
        snap.instanceId != bot->GetInstanceId() ||
        snap.controlRevision != GetBotControlRevision(botGuid) ||
        now > snap.expiresAtMs)
    {
        g_junkPreviews.erase(it);
        outMessage = std::string(bot->GetName()) + ": sell_junk rejected (invalid, stale, or expired preview token; run sell_junk_preview again).";
        return false;
    }

    // Consume single-use preview token before vendor interaction.
    g_junkPreviews.erase(it);

    if (Creature* vendor = FindInteractableServiceNpc(bot, UNIT_NPC_FLAG_VENDOR))
        return ExecuteSellAtVendor(bot, vendor, snap.itemGuids, outMessage);

    AutopilotPlace place;
    if (!AzerothFriendWorldIndex::NearestService(bot, AutopilotService::Vendor, place))
    {
        outMessage = std::string(bot->GetName()) + ": sell_junk rejected (no vendor found on current map).";
        return false;
    }

    if (!IsDestinationReachable(bot, place.x, place.y, place.z))
    {
        outMessage = std::string(bot->GetName()) + ": sell_junk rejected (nearest vendor '" + place.name + "' is unreachable).";
        return false;
    }

    SellTask task;
    task.active = true;
    task.botGuid = botGuid;
    task.masterGuid = issuer->GetObjectGuid().GetCounter();
    task.mapId = bot->GetMapId();
    task.instanceId = bot->GetInstanceId();
    task.targetX = place.x;
    task.targetY = place.y;
    task.targetZ = place.z;
    task.vendorName = place.name;
    task.itemGuids = snap.itemGuids;
    task.expiresAtMs = now + static_cast<uint64>(kErrandTravelTimeoutSeconds) * 1000ULL;
    task.nextMoveAtMs = now + 2000ULL;

    if (!AzerothFriendBotController::MoveToNpcInteractRangeCoords(bot, place.x, place.y, place.z))
    {
        outMessage = std::string(bot->GetName()) + ": sell_junk failed to start movement to " + place.name + ".";
        return false;
    }

    g_sellTasks[botGuid] = task;
    outMessage = std::string(bot->GetName()) + ": sell_junk travelling to " + place.name + " (" +
        std::to_string(snap.itemGuids.size()) + " stack(s) queued for revalidation).";
    return true;
#endif
}

void Update(uint32 /*diffMs*/)
{
#if !HAVE_TORTOISEBOTS
    return;
#else
    uint64 const now = NowSteadyMs();

    for (auto it = g_fishingSessions.begin(); it != g_fishingSessions.end();)
    {
        FishingSession& session = it->second;
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.botGuid));
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.masterGuid));

        std::string denyReason;
        bool invalid = !bot || !owner || !AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason);
        if (!invalid && (bot->GetMapId() != session.mapId || bot->GetInstanceId() != session.instanceId))
        {
            invalid = true;
            denyReason = "bot changed map or instance";
        }
        if (!invalid && (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported() || bot->IsInWater() || bot->IsUnderwater()))
        {
            invalid = true;
            denyReason = "bot entered combat, died, or moved into water";
        }

        if (invalid || now >= session.expiresAtMs)
        {
            std::string const reason = invalid
                ? (denyReason.empty() ? "ownership or state changed" : denyReason)
                : "duration limit reached";
            FishingSession const copy = session;
            it = g_fishingSessions.erase(it);
            if (bot)
                CleanupFishingSession(bot, copy);
            if (owner && bot)
            {
                std::ostringstream oss;
                oss << bot->GetName() << ": fishing ended (" << reason
                    << "; casts=" << copy.casts << ", bobber_uses=" << copy.bobberUses << ").";
                NotifyOwner(owner, !invalid, oss.str());
            }
            continue;
        }

        if (Spell* channeled = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        {
            if (IsFishingSpell(channeled))
            {
                if (AzerothFriendPlayerbotActions::DoAction(bot, "use fishing bobber"))
                {
                    ++session.bobberUses;
                    session.nextCastAtMs = now + 1500ULL;
                }
            }
        }
        else if (now >= session.nextCastAtMs)
        {
            if (session.casts >= session.maxCasts)
            {
                FishingSession const copy = session;
                it = g_fishingSessions.erase(it);
                CleanupFishingSession(bot, copy);
                std::ostringstream oss;
                oss << bot->GetName() << ": fishing ended (max_casts=" << copy.maxCasts
                    << " reached; bobber_uses=" << copy.bobberUses << ").";
                NotifyOwner(owner, true, oss.str());
                continue;
            }

            PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
            bool alreadyEquipped = false;
            Item* pole = FindBestFishingPole(bot, alreadyEquipped);
            if (pole && !alreadyEquipped)
            {
                uint16 dest = 0;
                if (bot->CanEquipItem(EQUIPMENT_SLOT_MAINHAND, dest, pole, true) == EQUIP_ERR_OK)
                    bot->SwapItem(pole->GetPos(), dest);
            }

            if (ai && pole && ai->CanCastSpell(kFishingSpellId, bot, 0, true) && ai->CastSpell(kFishingSpellId, bot))
            {
                ++session.casts;
                session.nextCastAtMs = now + 2500ULL;
            }
            else
            {
                FishingSession const copy = session;
                it = g_fishingSessions.erase(it);
                CleanupFishingSession(bot, copy);
                NotifyOwner(owner, false, std::string(bot->GetName()) + ": fishing stopped (cannot recast Fishing here).");
                continue;
            }
        }

        ++it;
    }

    for (auto it = g_repairTasks.begin(); it != g_repairTasks.end();)
    {
        RepairTask& task = it->second;
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, task.botGuid));
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, task.masterGuid));

        std::string denyReason;
        bool invalid = !bot || !owner || !AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason);
        if (!invalid && (bot->GetMapId() != task.mapId || bot->GetInstanceId() != task.instanceId))
        {
            invalid = true;
            denyReason = "bot changed map or instance";
        }
        if (!invalid && (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported()))
        {
            invalid = true;
            denyReason = "bot entered combat, died, or is teleporting";
        }

        if (invalid || now >= task.expiresAtMs)
        {
            std::string const reason = invalid ? denyReason : "travel timeout";
            if (bot)
                bot->StopMoving();
            if (owner && bot)
                NotifyOwner(owner, false, std::string(bot->GetName()) + ": repair_errand cancelled (" + reason + ").");
            it = g_repairTasks.erase(it);
            continue;
        }

        if (Creature* vendor = FindInteractableServiceNpc(bot, UNIT_NPC_FLAG_REPAIR))
        {
            std::string resultMsg;
            bool const ok = ExecuteRepairAtVendor(bot, vendor, task.budgetCopper, task.hasBudget, resultMsg);
            if (ok)
                AzerothFriendAiControl::AcquireNpcHold(bot);
            NotifyOwner(owner, ok, resultMsg);
            it = g_repairTasks.erase(it);
            continue;
        }

        if (now >= task.nextMoveAtMs)
        {
            if (!bot->IsMoving())
                AzerothFriendBotController::MoveToNpcInteractRangeCoords(bot, task.targetX, task.targetY, task.targetZ);
            task.nextMoveAtMs = now + 2000ULL;
        }
        ++it;
    }

    for (auto it = g_sellTasks.begin(); it != g_sellTasks.end();)
    {
        SellTask& task = it->second;
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, task.botGuid));
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, task.masterGuid));

        std::string denyReason;
        bool invalid = !bot || !owner || !AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason);
        if (!invalid && (bot->GetMapId() != task.mapId || bot->GetInstanceId() != task.instanceId))
        {
            invalid = true;
            denyReason = "bot changed map or instance";
        }
        if (!invalid && (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported()))
        {
            invalid = true;
            denyReason = "bot entered combat, died, or is teleporting";
        }

        if (invalid || now >= task.expiresAtMs)
        {
            std::string const reason = invalid ? denyReason : "travel timeout";
            if (bot)
                bot->StopMoving();
            if (owner && bot)
                NotifyOwner(owner, false, std::string(bot->GetName()) + ": sell_junk cancelled (" + reason + ").");
            it = g_sellTasks.erase(it);
            continue;
        }

        if (Creature* vendor = FindInteractableServiceNpc(bot, UNIT_NPC_FLAG_VENDOR))
        {
            std::string resultMsg;
            bool const ok = ExecuteSellAtVendor(bot, vendor, task.itemGuids, resultMsg);
            if (ok)
                AzerothFriendAiControl::AcquireNpcHold(bot);
            NotifyOwner(owner, ok, resultMsg);
            it = g_sellTasks.erase(it);
            continue;
        }

        if (now >= task.nextMoveAtMs)
        {
            if (!bot->IsMoving())
                AzerothFriendBotController::MoveToNpcInteractRangeCoords(bot, task.targetX, task.targetY, task.targetZ);
            task.nextMoveAtMs = now + 2000ULL;
        }
        ++it;
    }
#endif
}

bool HasActiveFishing(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
    return false;
#else
    return g_fishingSessions.find(botGuid) != g_fishingSessions.end();
#endif
}

bool HasActiveErrand(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
    return false;
#else
    return g_repairTasks.find(botGuid) != g_repairTasks.end() ||
           g_sellTasks.find(botGuid) != g_sellTasks.end() ||
           g_junkPreviews.find(botGuid) != g_junkPreviews.end();
#endif
}

bool CancelErrands(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    uint32 const issuerGuid = issuer->GetObjectGuid().GetCounter();
    bool cancelledAny = false;
    bool stoppedMovement = false;

    auto repairIt = g_repairTasks.find(botGuid);
    if (repairIt != g_repairTasks.end())
    {
        if (repairIt->second.masterGuid != issuerGuid)
        {
            outMessage = "Active repair errand belongs to another master.";
            return false;
        }
        g_repairTasks.erase(repairIt);
        cancelledAny = true;
        stoppedMovement = true;
    }

    auto sellIt = g_sellTasks.find(botGuid);
    if (sellIt != g_sellTasks.end())
    {
        if (sellIt->second.masterGuid != issuerGuid)
        {
            outMessage = "Active sell_junk errand belongs to another master.";
            return false;
        }
        g_sellTasks.erase(sellIt);
        cancelledAny = true;
        stoppedMovement = true;
    }

    auto previewIt = g_junkPreviews.find(botGuid);
    if (previewIt != g_junkPreviews.end())
    {
        if (previewIt->second.masterGuid != issuerGuid)
        {
            outMessage = "Pending sell_junk preview belongs to another master.";
            return false;
        }
        g_junkPreviews.erase(previewIt);
        cancelledAny = true;
    }

    if (stoppedMovement)
    {
        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
            AzerothFriendMovement::Stop(ai);
        else
            bot->StopMoving();
    }

    if (!cancelledAny)
    {
        outMessage = std::string(bot->GetName()) + ": no active or pending errands.";
        return false;
    }

    outMessage = std::string(bot->GetName()) + ": errands and junk previews cancelled.";
    return true;
#endif
}

void ClearBot(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
#else
    auto it = g_fishingSessions.find(botGuid);
    if (it != g_fishingSessions.end())
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            CleanupFishingSession(bot, it->second);
        g_fishingSessions.erase(it);
    }
    g_repairTasks.erase(botGuid);
    g_junkPreviews.erase(botGuid);
    g_sellTasks.erase(botGuid);
#endif
}

void ClearAll()
{
#if !HAVE_TORTOISEBOTS
    return;
#else
    for (auto const& pair : g_fishingSessions)
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, pair.first)))
            CleanupFishingSession(bot, pair.second);
    }
    g_fishingSessions.clear();
    g_repairTasks.clear();
    g_junkPreviews.clear();
    g_sellTasks.clear();
#endif
}

} // namespace AzerothFriendProfessions
