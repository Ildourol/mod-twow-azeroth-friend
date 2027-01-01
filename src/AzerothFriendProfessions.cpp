#include "AzerothFriendProfessions.h"
#include "Server/Packets/Item.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendMovement.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendRoute.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendWorldIndex.h"

#include "Chat/Chat.h"
#include "Database/DBCStores.h"
#include "Guild/Guild.h"
#include "Guild/GuildBank.h"
#include "Guild/GuildMgr.h"
#include "Spells/Spell.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "Maps/PathFinder.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include "Objects/Item.h"
#include "Objects/ItemPrototype.h"
#include "Objects/Player.h"
#include "Opcodes.h"
#include "QuestDef.h"
#include "Spells/SpellMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#if HAVE_TORTOISEBOTS
#include "ai/playerbot/LootObjectStack.h"
#include "runtime/RunGivenItemRegistry.h"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <regex>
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

    enum class EconomyErrandKind : uint8
    {
        Bank,
        GuildBank,
        Mail,
        Auction
    };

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

    struct GatherSession
    {
        bool active = false;
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        std::string kind = "all";
        uint64 startedAtMs = 0;
        uint64 expiresAtMs = 0;
        uint64 nextStepAtMs = 0;
        uint32 durationSeconds = kDefaultFishingDurationSeconds;
        float radius = 45.0f;
        uint32 nodesLooted = 0;
        uint32 maxNodes = 25;
        bool acquiredLease = false;
        bool hadGatherStrategy = false;
        bool hadLootStrategy = false;
        bool hadStayStrategy = false;
    };

    std::unordered_map<uint32, GatherSession> g_gatherSessions;

    std::string NormalizeGatherKind(std::string raw)
    {
        std::transform(raw.begin(), raw.end(), raw.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (raw == "herb" || raw == "herbalism") return "herbalism";
        if (raw == "mine" || raw == "mining" || raw == "ore") return "mining";
        if (raw == "skin" || raw == "skinning") return "skinning";
        if (raw == "lock" || raw == "lockpicking" || raw == "chest") return "lockpicking";
        if (raw == "loot" || raw == "corpse" || raw == "corpses") return "loot";
        return "all";
    }

    bool GatherSkillMatches(std::string const& kind, uint32 skillId)
    {
        if (kind == "all")
            return true;
        if (kind == "herbalism")
            return skillId == SKILL_HERBALISM;
        if (kind == "mining")
            return skillId == SKILL_MINING;
        if (kind == "skinning")
            return skillId == SKILL_SKINNING;
        if (kind == "lockpicking")
            return skillId == SKILL_LOCKPICKING;
        if (kind == "loot")
            return skillId == 0;
        return true;
    }

    void CleanupGatherSession(Player* bot, GatherSession const& session)
    {
        if (!bot)
            return;

        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
        {
            if (!session.hadGatherStrategy)
                ai->ChangeStrategy("-gather", BotState::BOT_STATE_NON_COMBAT);
            if (!session.hadLootStrategy)
                ai->ChangeStrategy("-loot", BotState::BOT_STATE_NON_COMBAT);
            if (session.hadStayStrategy)
                ai->ChangeStrategy("+stay", BotState::BOT_STATE_NON_COMBAT);
            AzerothFriendMovement::Stop(ai);
        }
        else
        {
            bot->StopMoving();
        }

        if (session.acquiredLease && AzerothFriendAiControl::IsLeased(bot))
            AzerothFriendAiControl::Release(bot, "gather session ended", true);
    }
    std::unordered_map<uint32, RepairTask> g_repairTasks;
    std::unordered_map<uint32, JunkPreviewSnapshot> g_junkPreviews;
    std::unordered_map<uint32, SellTask> g_sellTasks;
    uint32 g_previewSeq = 0;

    struct CraftSession
    {
        bool active = false;
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint32 spellId = 0;
        std::string spellName;
        uint32 outputItemId = 0;
        uint32 requestedCount = 1;
        uint32 completedCount = 0;
        uint32 lastObservedItemCount = 0;
        uint32 requiresSpellFocus = 0;
        bool waitingFocus = false;
        float focusX = 0.0f;
        float focusY = 0.0f;
        float focusZ = 0.0f;
        std::string focusName;
        uint64 startedAtMs = 0;
        uint64 expiresAtMs = 0;
        uint64 nextStepAtMs = 0;
        uint32 castAttempts = 0;
        bool acquiredLease = false;
    };


    struct EconomyErrandTask
    {
        bool active = false;
        EconomyErrandKind kind = EconomyErrandKind::Bank;
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        float targetX = 0.0f;
        float targetY = 0.0f;
        float targetZ = 0.0f;
        std::string targetName;
        std::string action;
        std::string param1;
        std::string param2;
        uint32 tab = 1;
        uint64 expiresAtMs = 0;
        uint64 nextMoveAtMs = 0;
    };

    std::unordered_map<uint32, CraftSession> g_craftSessions;
    std::unordered_map<uint32, EconomyErrandTask> g_economyTasks;

    std::string LowerAscii(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    GameObject* FindNearbySpellFocus(Player* bot, uint32 focusId)
    {
        if (!bot || !bot->IsInWorld() || focusId == 0)
            return nullptr;
        std::list<GameObject*> objects;
        auto check = [bot](GameObject* go) { return bot->IsWithinDist(go, INTERACTION_DISTANCE, false); };
        MaNGOS::GameObjectListSearcher<decltype(check)> searcher(objects, check);
        Cell::VisitGridObjects(bot, searcher, INTERACTION_DISTANCE);
        for (GameObject* go : objects)
        {
            if (!go || !go->isSpawned())
                continue;
            GameObjectInfo const* info = go->GetGOInfo();
            if (info && info->type == GAMEOBJECT_TYPE_SPELL_FOCUS && info->spellFocus.focusId == focusId)
                return go;
        }
        return nullptr;
    }

    GameObject* FindNearbyMailbox(Player* bot)
    {
        if (!bot || !bot->IsInWorld())
            return nullptr;
        std::list<GameObject*> objects;
        auto check = [bot](GameObject* go) { return bot->IsWithinDist(go, INTERACTION_DISTANCE, false); };
        MaNGOS::GameObjectListSearcher<decltype(check)> searcher(objects, check);
        Cell::VisitGridObjects(bot, searcher, INTERACTION_DISTANCE);
        for (GameObject* go : objects)
        {
            if (!go || !go->isSpawned())
                continue;
            GameObjectInfo const* info = go->GetGOInfo();
            if (info && info->type == GAMEOBJECT_TYPE_MAILBOX)
                return go;
        }
        return nullptr;
    }

    uint32 ComputeMaxCraftable(Player* bot, SpellEntry const* spellInfo, bool& outMissingTools)
    {
        outMissingTools = false;
        if (!bot || !spellInfo)
            return 0;

        for (uint32 t = 0; t < MAX_SPELL_TOTEMS; ++t)
        {
            if (spellInfo->Totem[t] != 0 && !bot->HasItemCount(spellInfo->Totem[t], 1, false))
            {
                outMissingTools = true;
                break;
            }
        }

        uint32 maxMake = kMaxCraftCount;
        bool hasReagent = false;
        for (uint32 r = 0; r < MAX_SPELL_REAGENTS; ++r)
        {
            if (spellInfo->Reagent[r] > 0 && spellInfo->ReagentCount[r] > 0)
            {
                hasReagent = true;
                uint32 const have = bot->GetItemCount(static_cast<uint32>(spellInfo->Reagent[r]), false);
                uint32 const canMake = have / spellInfo->ReagentCount[r];
                maxMake = std::min(maxMake, canMake);
            }
        }

        return hasReagent ? maxMake : kMaxCraftCount;
    }

    void CleanupCraftSession(Player* bot, CraftSession const& session)
    {
        if (!bot)
            return;
        if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
            AzerothFriendMovement::Stop(ai);
        else
            bot->StopMoving();

        if (session.acquiredLease && AzerothFriendAiControl::IsLeased(bot))
            AzerothFriendAiControl::Release(bot, "craft session ended", false);
    }

    Item* FindBagItemByQueryForEconomy(Player* bot, std::string const& query, uint8& outClientBag, uint8& outClientSlot)
    {
        if (!bot || query.empty())
            return nullptr;

        uint32 targetItemId = 0;
        std::string cleanName = query;
        std::regex linkRegex(R"(\|Hitem:(\d+))");
        std::smatch linkMatch;
        if (std::regex_search(query, linkMatch, linkRegex) && linkMatch.size() > 1)
        {
            try { targetItemId = static_cast<uint32>(std::stoul(linkMatch[1].str())); }
            catch (...) { targetItemId = 0; }
        }
        else if (std::all_of(query.begin(), query.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        {
            try { targetItemId = static_cast<uint32>(std::stoul(query)); }
            catch (...) { targetItemId = 0; }
        }
        else
        {
            if (!cleanName.empty() && cleanName.front() == '[') cleanName.erase(0, 1);
            if (!cleanName.empty() && cleanName.back() == ']') cleanName.pop_back();
        }

        auto matches = [&](Item* item) -> bool
        {
            if (!item || !item->GetProto())
                return false;
            if (targetItemId != 0)
                return item->GetProto()->ItemId == targetItemId;
            return AzerothFriendShared::ContainsCaseInsensitive(item->GetProto()->Name1, cleanName);
        };

        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        {
            if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            {
                if (matches(item))
                {
                    outClientBag = 0;
                    outClientSlot = static_cast<uint8>(slot - INVENTORY_SLOT_ITEM_START + 1);
                    return item;
                }
            }
        }

        for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bagSlot);
            Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr;
            if (!bag)
                continue;
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
            {
                if (Item* item = bag->GetItemByPos(static_cast<uint8>(slot)))
                {
                    if (matches(item))
                    {
                        outClientBag = static_cast<uint8>(bagSlot - INVENTORY_SLOT_BAG_START + 1);
                        outClientSlot = static_cast<uint8>(slot + 1);
                        return item;
                    }
                }
            }
        }
        return nullptr;
    }

    char const* EconomyKindName(EconomyErrandKind kind)
    {
        switch (kind)
        {
            case EconomyErrandKind::Bank:      return "bank";
            case EconomyErrandKind::GuildBank: return "guildbank";
            case EconomyErrandKind::Mail:      return "mail";
            case EconomyErrandKind::Auction:   return "auction";
        }
        return "economy";
    }

    bool ExecuteEconomyErrand(Player* bot, EconomyErrandKind kind, std::string const& action,
                              std::string const& param1, std::string const& param2,
                              uint32 tab, Creature* npc, std::string& outMessage)
    {
        std::string const act = LowerAscii(action.empty() ? "list" : action);
        switch (kind)
        {
            case EconomyErrandKind::Bank:
            {
                std::string bankParam = "?";
                if (act == "deposit" || act == "put")
                {
                    if (param1.empty())
                    {
                        outMessage = std::string(bot->GetName()) + ": bank deposit requires an item query.";
                        return false;
                    }
                    bankParam = param1;
                }
                else if (act == "withdraw" || act == "take" || act == "get")
                {
                    if (param1.empty())
                    {
                        outMessage = std::string(bot->GetName()) + ": bank withdraw requires an item query.";
                        return false;
                    }
                    bankParam = "-" + param1;
                }
                bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "bank", bankParam);
                outMessage = AzerothFriendCompat::FormatMessage("{}: bank {} {}.", bot->GetName(), act, ok ? "executed" : "failed");
                return ok;
            }
            case EconomyErrandKind::GuildBank:
            {
                if (bot->GetGuildId() == 0)
                {
                    outMessage = std::string(bot->GetName()) + ": guildbank rejected (bot is not in a guild).";
                    return false;
                }
                Guild* guild = sGuildMgr.GetGuildById(bot->GetGuildId());
                bool const inferno = bot->IsHC60();
                GuildBank* bank = guild && (!bot->IsHardcore() || inferno) ? guild->GetBank(inferno) : nullptr;
                if (!bank)
                {
                    outMessage = std::string(bot->GetName()) + ": guildbank rejected (guild bank unavailable).";
                    return false;
                }
                if (!npc)
                {
                    outMessage = std::string(bot->GetName()) + ": guildbank rejected (no banker nearby).";
                    return false;
                }
                bot->SetSelectionGuid(npc->GetObjectGuid());
                uint32 const safeTab = (tab == 0) ? 1 : tab;

                if (act == "list" || act == "?" || act == "info")
                {
                    bank->HandleAddonMessages("GetBankInfo:", bot);
                    bank->HandleAddonMessages("GetTabItems:" + std::to_string(safeTab), bot);
                    outMessage = AzerothFriendCompat::FormatMessage("{}: guildbank queried tab {}.", bot->GetName(), safeTab);
                    return true;
                }
                if (act == "deposit" || act == "put")
                {
                    uint8 clientBag = 0;
                    uint8 clientSlot = 0;
                    Item* item = FindBagItemByQueryForEconomy(bot, param1, clientBag, clientSlot);
                    if (!item)
                    {
                        outMessage = AzerothFriendCompat::FormatMessage("{}: guildbank deposit item '{}' not found in bags.", bot->GetName(), param1);
                        return false;
                    }
                    std::string const msg = AzerothFriendCompat::FormatMessage("DepositItem:{}:{}:{}:0:{}",
                        clientBag, clientSlot, safeTab, item->GetCount());
                    bank->HandleAddonMessages(msg, bot);
                    outMessage = AzerothFriendCompat::FormatMessage("{}: guildbank deposited '{}' (x{}) to tab {}.",
                        bot->GetName(), item->GetProto()->Name1, item->GetCount(), safeTab);
                    return true;
                }
                if (act == "withdraw" || act == "take")
                {
                    uint32 bankSlot = 0;
                    uint32 count = 1;
                    std::istringstream iss(param1);
                    if (!(iss >> bankSlot) || bankSlot == 0)
                    {
                        outMessage = AzerothFriendCompat::FormatMessage("{}: guildbank withdraw requires '<slot> [count]'.", bot->GetName());
                        return false;
                    }
                    if (!(iss >> count) || count == 0)
                        count = 1;
                    std::string const msg = AzerothFriendCompat::FormatMessage("WithdrawItem:{}:{}:0:0:{}", safeTab, bankSlot, count);
                    bank->HandleAddonMessages(msg, bot);
                    outMessage = AzerothFriendCompat::FormatMessage("{}: guildbank withdraw requested (tab={}, slot={}, count={}).",
                        bot->GetName(), safeTab, bankSlot, count);
                    return true;
                }
                if (act == "deposit_money" || act == "depositgold")
                {
                    uint32 copper = 0;
                    try { copper = static_cast<uint32>(std::stoul(param1)); } catch (...) { copper = 0; }
                    if (copper == 0 || bot->GetMoney() < copper)
                    {
                        outMessage = std::string(bot->GetName()) + ": guildbank deposit_money invalid or insufficient funds.";
                        return false;
                    }
                    bank->HandleAddonMessages("DepositMoney:" + std::to_string(copper), bot);
                    outMessage = AzerothFriendCompat::FormatMessage("{}: guildbank deposited {}c.", bot->GetName(), copper);
                    return true;
                }
                if (act == "withdraw_money" || act == "withdrawgold")
                {
                    uint32 copper = 0;
                    try { copper = static_cast<uint32>(std::stoul(param1)); } catch (...) { copper = 0; }
                    if (copper == 0)
                    {
                        outMessage = std::string(bot->GetName()) + ": guildbank withdraw_money requires copper amount.";
                        return false;
                    }
                    bank->HandleAddonMessages("WithdrawMoney:" + std::to_string(copper), bot);
                    outMessage = AzerothFriendCompat::FormatMessage("{}: guildbank withdraw_money {}c requested.", bot->GetName(), copper);
                    return true;
                }
                outMessage = AzerothFriendCompat::FormatMessage("{}: unsupported guildbank action '{}'.", bot->GetName(), act);
                return false;
            }
            case EconomyErrandKind::Mail:
            {
                if (act == "send")
                {
                    if (param1.empty())
                    {
                        outMessage = std::string(bot->GetName()) + ": mail send requires an item or money amount.";
                        return false;
                    }
                    std::string const sendParam = param2.empty() ? param1 : (param1 + " " + param2);
                    bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "sendmail", sendParam);
                    outMessage = AzerothFriendCompat::FormatMessage("{}: sendmail '{}' {}.", bot->GetName(), sendParam, ok ? "sent" : "failed");
                    return ok;
                }
                std::string mailParam = "?";
                if (act == "take" || act == "read" || act == "delete")
                    mailParam = param1.empty() ? act : (act + " " + param1);
                bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "mail", mailParam);
                outMessage = AzerothFriendCompat::FormatMessage("{}: mail '{}' {}.", bot->GetName(), mailParam, ok ? "executed" : "failed");
                return ok;
            }
            case EconomyErrandKind::Auction:
            {
                if (act == "sell" || act == "post")
                    return AzerothFriendBotController::AhSell(bot, param1, param2, outMessage);
                if (act == "buy" || act == "bid")
                    return AzerothFriendBotController::AhBuy(bot, param1, param2, outMessage);
                outMessage = AzerothFriendCompat::FormatMessage("{}: unsupported auction action '{}' (use sell or buy).", bot->GetName(), act);
                return false;
            }
        }
        return false;
    }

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
            Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr;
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

            if (!sAzerothFriendConfig->autonomyFreeRoam)
            {
                if (session.hadFollowStrategy && !ai->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT))
                    ai->ChangeStrategy("+follow", BotState::BOT_STATE_NON_COMBAT);
                else if (!session.hadFollowStrategy && ai->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT))
                    ai->ChangeStrategy("-follow", BotState::BOT_STATE_NON_COMBAT);
            }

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
        for (auto const& kv : bot->GetQuestStatusMap())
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
            AzerothFriendWorldIndex::IsQuestLootItem(proto->ItemId) ||
            IsActiveQuestRequiredItem(bot, proto->ItemId))
        {
            return JunkCheckResult::ProtectedQuest;
        }

        if (TortoiseBots::RunGivenItems::Has(item->GetGUIDLow()))
            return JunkCheckResult::ProtectedOther;

        if (item->IsBag())
        {
            Bag const* bag = static_cast<Bag const*>(item);
            if (!bag->IsEmpty())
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
            Bag* bag = (bagItem && bagItem->IsBag()) ? static_cast<Bag*>(bagItem) : nullptr;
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

            WorldPackets::Item::SellItem pkt;
            pkt.vendorGuid = vendor->GetObjectGuid();
            pkt.itemGuid = itemGuid;
            pkt.count = static_cast<uint8>(count);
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

bool StartGather(Player* issuer, Player* bot, std::string const& kind,
                 uint32 durationSeconds, float radius, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)kind;
    (void)durationSeconds;
    (void)radius;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    if (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported())
    {
        outMessage = "Bot must be alive and out of combat to start gathering.";
        return false;
    }

    if (AzerothFriendBotController::IsBotClaimed(bot))
    {
        outMessage = "Bot is currently claimed by another owner action.";
        return false;
    }

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "PlayerbotAI is unavailable for this bot.";
        return false;
    }

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    if (g_gatherSessions.find(botGuid) != g_gatherSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": gather session already active.";
        return false;
    }

    uint32 const boundedDuration = durationSeconds == 0
        ? kDefaultFishingDurationSeconds
        : std::clamp(durationSeconds, kMinFishingDurationSeconds, kMaxFishingDurationSeconds);
    float const boundedRadius = radius <= 0.0f ? 45.0f : std::clamp(radius, 10.0f, 80.0f);
    std::string const normKind = NormalizeGatherKind(kind);

    std::string acquireReason;
    if (!AzerothFriendAiControl::Acquire(bot, boundedDuration + 15, &acquireReason))
    {
        outMessage = acquireReason.empty()
            ? "Failed to acquire AI control lease for gather."
            : acquireReason;
        return false;
    }

    GatherSession session;
    session.active = true;
    session.botGuid = botGuid;
    session.masterGuid = issuer->GetObjectGuid().GetCounter();
    session.mapId = bot->GetMapId();
    session.instanceId = bot->GetInstanceId();
    session.kind = normKind;
    session.startedAtMs = NowSteadyMs();
    session.expiresAtMs = session.startedAtMs + static_cast<uint64>(boundedDuration) * 1000ULL;
    session.nextStepAtMs = session.startedAtMs;
    session.durationSeconds = boundedDuration;
    session.radius = boundedRadius;
    session.acquiredLease = true;
    session.hadGatherStrategy = ai->HasStrategy("gather", BotState::BOT_STATE_NON_COMBAT);
    session.hadLootStrategy = ai->HasStrategy("loot", BotState::BOT_STATE_NON_COMBAT);
    session.hadStayStrategy = ai->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT);

    ai->ChangeStrategy("+gather,+loot,-stay", BotState::BOT_STATE_NON_COMBAT);
    g_gatherSessions[botGuid] = session;

    outMessage = AzerothFriendCompat::FormatMessage("{}: started bounded {} gather session ({}s, radius {:.0f}y).",
                             bot->GetName(), normKind, boundedDuration, boundedRadius);
    return true;
#endif
}

bool GatherStatus(Player* issuer, Player* bot, std::string& outMessage)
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
    auto it = g_gatherSessions.find(botGuid);
    if (it == g_gatherSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": no active gather session.";
        return true;
    }

    uint64 const now = NowSteadyMs();
    uint64 const remSec = it->second.expiresAtMs > now ? (it->second.expiresAtMs - now) / 1000ULL : 0ULL;
    outMessage = AzerothFriendCompat::FormatMessage("{}: gather active (kind={}, nodes_looted={}, remaining={}s).",
                             bot->GetName(), it->second.kind, it->second.nodesLooted, remSec);
    return true;
#endif
}

bool CancelGather(Player* issuer, Player* bot, std::string& outMessage)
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
    auto it = g_gatherSessions.find(botGuid);
    if (it == g_gatherSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": no active gather session.";
        return true;
    }

    GatherSession const session = it->second;
    g_gatherSessions.erase(it);
    CleanupGatherSession(bot, session);

    outMessage = AzerothFriendCompat::FormatMessage("{}: gather cancelled (nodes_looted={}).", bot->GetName(), session.nodesLooted);
    return true;
#endif
}

bool LootSweep(Player* issuer, Player* bot, float radius, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)radius;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    if (!bot->IsAlive() || bot->IsInCombat())
    {
        outMessage = "Bot must be alive and out of combat to loot.";
        return false;
    }

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "PlayerbotAI is unavailable for this bot.";
        return false;
    }

    float const boundedRadius = radius <= 0.0f ? 40.0f : std::clamp(radius, 5.0f, 60.0f);
    AzerothFriendPlayerbotActions::DoAction(bot, "add all loot");
    AzerothFriendPlayerbotActions::DoAction(bot, "add gathering loot");

    if (ai::LootObjectStack* stack = ai->GetAiObjectContext()->GetValue<ai::LootObjectStack*>("available loot")->Get())
    {
        ai::LootObject loot = stack->GetLoot(boundedRadius);
        if (!loot.IsEmpty())
        {
            ai->GetAiObjectContext()->GetValue<ai::LootObject>("loot target")->Set(loot);
            bool const ok = loot.IsInLootRange(bot)
                ? AzerothFriendPlayerbotActions::DoAction(bot, "open loot")
                : AzerothFriendPlayerbotActions::DoAction(bot, "move to loot");
            outMessage = ok
                ? AzerothFriendCompat::FormatMessage("{}: loot sweep dispatched ({}).", bot->GetName(),
                              loot.IsInLootRange(bot) ? "open loot" : "move to loot")
                : AzerothFriendCompat::FormatMessage("{}: loot target found but action returned false.", bot->GetName());
            return ok;
        }
    }

    bool const fallback = AzerothFriendPlayerbotActions::DoAction(bot, "loot");
    outMessage = fallback
        ? AzerothFriendCompat::FormatMessage("{}: loot sweep executed.", bot->GetName())
        : AzerothFriendCompat::FormatMessage("{}: no reachable loot or gathering nodes within {:.0f}y.", bot->GetName(), boundedRadius);
    return fallback;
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

uint64 FindCompanionJunkToSell(Player* bot)
{
#if HAVE_TORTOISEBOTS
    if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || bot->GetTradeData())
        return 0;

    JunkScanSummary const scan = ScanBagJunk(bot);
    for (ObjectGuid guid : scan.itemGuids)
    {
        Item* item = bot->GetItemByGuid(guid);
        if (item && !item->IsSoulBound() && !item->IsInTrade() && !item->IsBag() &&
            ClassifyJunkItem(bot, item) == JunkCheckResult::Eligible)
            return guid.GetRawValue();
    }
#else
    (void)bot;
#endif
    return 0;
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

std::vector<CraftableRecipe> ScanCraftableRecipes(Player* bot, uint32 maxResults)
{
    std::vector<CraftableRecipe> results;
#if !HAVE_TORTOISEBOTS
    (void)bot;
    (void)maxResults;
    return results;
#else
    if (!bot || !bot->IsInWorld())
        return results;

    for (auto const& [spellId, playerSpell] : bot->GetSpellMap())
    {
        if (playerSpell.state == PLAYERSPELL_REMOVED || playerSpell.disabled)
            continue;

        SpellEntry const* spellInfo = sSpellMgr.GetSpellEntry(spellId);
        if (!spellInfo)
            continue;

        uint32 outputItemId = 0;
        for (uint32 i = 0; i < MAX_EFFECT_INDEX; ++i)
        {
            if (spellInfo->Effect[i] == SPELL_EFFECT_CREATE_ITEM && spellInfo->EffectItemType[i] != 0)
            {
                outputItemId = spellInfo->EffectItemType[i];
                break;
            }
        }
        if (outputItemId == 0)
            continue;

        bool missingTools = false;
        uint32 const maxCraftable = ComputeMaxCraftable(bot, spellInfo, missingTools);
        if (maxCraftable == 0)
            continue;

        ItemPrototype const* outProto = sObjectMgr.GetItemPrototype(outputItemId);

        CraftableRecipe rec;
        rec.spellId = spellId;
        rec.spellName = spellInfo->SpellName[0];
        rec.outputItemId = outputItemId;
        rec.outputItemName = outProto ? outProto->Name1 : ("Item#" + std::to_string(outputItemId));
        rec.maxCraftable = maxCraftable;
        rec.requiresSpellFocus = spellInfo->RequiresSpellFocus;
        rec.missingTools = missingTools;
        results.push_back(std::move(rec));

        if (maxResults > 0 && results.size() >= maxResults)
            break;
    }

    return results;
#endif
}

ActiveCraftSummary GetActiveCraftSummary(uint32 botGuid)
{
    ActiveCraftSummary summary;
#if HAVE_TORTOISEBOTS
    auto it = g_craftSessions.find(botGuid);
    if (it != g_craftSessions.end())
    {
        summary.active = it->second.active;
        summary.spellId = it->second.spellId;
        summary.spellName = it->second.spellName;
        summary.outputItemId = it->second.outputItemId;
        summary.requestedCount = it->second.requestedCount;
        summary.completedCount = it->second.completedCount;
        summary.waitingFocus = it->second.waitingFocus;
    }
#else
    (void)botGuid;
#endif
    return summary;
}

std::string DescribeCraftable(Player* bot)
{
    std::vector<CraftableRecipe> const recipes = ScanCraftableRecipes(bot, 15);
    if (recipes.empty())
        return "";

    std::ostringstream oss;
    oss << "Craftable: ";
    for (size_t i = 0; i < recipes.size(); ++i)
    {
        if (i > 0)
            oss << ", ";
        oss << recipes[i].spellName << " (x" << recipes[i].maxCraftable;
        if (recipes[i].missingTools)
            oss << ", needs tool";
        if (recipes[i].requiresSpellFocus != 0)
            oss << ", needs focus";
        oss << ")";
    }
    return oss.str();
}

bool StartCraft(Player* issuer, Player* bot, std::string const& recipeOrItem,
                uint32 count, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)recipeOrItem;
    (void)count;
    outMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    if (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported())
    {
        outMessage = "Bot must be alive and out of combat to craft.";
        return false;
    }

    if (AzerothFriendBotController::IsBotClaimed(bot))
    {
        outMessage = "Bot is currently claimed by another owner action.";
        return false;
    }

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "PlayerbotAI is unavailable for this bot.";
        return false;
    }

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    if (g_craftSessions.find(botGuid) != g_craftSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": craft session already active.";
        return false;
    }

    if (recipeOrItem.empty())
    {
        outMessage = "craft: recipe or item name is required.";
        return false;
    }

    uint32 queryId = 0;
    std::string cleanQuery = recipeOrItem;
    std::regex linkRegex(R"(\|Hitem:(\d+))");
    std::smatch linkMatch;
    if (std::regex_search(recipeOrItem, linkMatch, linkRegex) && linkMatch.size() > 1)
    {
        try { queryId = static_cast<uint32>(std::stoul(linkMatch[1].str())); }
        catch (...) { queryId = 0; }
    }
    else if (std::all_of(recipeOrItem.begin(), recipeOrItem.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
    {
        try { queryId = static_cast<uint32>(std::stoul(recipeOrItem)); }
        catch (...) { queryId = 0; }
    }
    else
    {
        if (!cleanQuery.empty() && cleanQuery.front() == '[') cleanQuery.erase(0, 1);
        if (!cleanQuery.empty() && cleanQuery.back() == ']') cleanQuery.pop_back();
    }

    SpellEntry const* matchedSpell = nullptr;
    uint32 matchedOutputItemId = 0;
    for (auto const& [spellId, playerSpell] : bot->GetSpellMap())
    {
        if (playerSpell.state == PLAYERSPELL_REMOVED || playerSpell.disabled)
            continue;
        SpellEntry const* spellInfo = sSpellMgr.GetSpellEntry(spellId);
        if (!spellInfo)
            continue;

        uint32 outItem = 0;
        for (uint32 i = 0; i < MAX_EFFECT_INDEX; ++i)
        {
            if (spellInfo->Effect[i] == SPELL_EFFECT_CREATE_ITEM && spellInfo->EffectItemType[i] != 0)
            {
                outItem = spellInfo->EffectItemType[i];
                break;
            }
        }
        if (outItem == 0)
            continue;

        ItemPrototype const* outProto = sObjectMgr.GetItemPrototype(outItem);
        bool match = false;
        if (queryId != 0)
            match = (spellId == queryId || outItem == queryId);
        else
            match = AzerothFriendShared::ContainsCaseInsensitive(spellInfo->SpellName[0], cleanQuery) ||
                    (outProto && AzerothFriendShared::ContainsCaseInsensitive(outProto->Name1, cleanQuery));

        if (match)
        {
            matchedSpell = spellInfo;
            matchedOutputItemId = outItem;
            break;
        }
    }

    if (!matchedSpell)
    {
        outMessage = AzerothFriendCompat::FormatMessage("{}: no known crafting recipe matching '{}'.", bot->GetName(), recipeOrItem);
        return false;
    }

    bool missingTools = false;
    uint32 const maxCraftable = ComputeMaxCraftable(bot, matchedSpell, missingTools);
    if (missingTools)
    {
        outMessage = AzerothFriendCompat::FormatMessage("{}: missing required crafting tool for '{}'.", bot->GetName(), matchedSpell->SpellName[0]);
        return false;
    }
    if (maxCraftable == 0)
    {
        outMessage = AzerothFriendCompat::FormatMessage("{}: insufficient reagents for '{}'.", bot->GetName(), matchedSpell->SpellName[0]);
        return false;
    }

    uint32 const clampedCount = std::clamp(count == 0 ? 1u : count, 1u, std::min(kMaxCraftCount, maxCraftable));
    uint32 const durationSec = std::min(300u, 30u + clampedCount * 6u + (matchedSpell->RequiresSpellFocus ? kErrandTravelTimeoutSeconds : 0u));

    CraftSession session;
    session.active = true;
    session.botGuid = botGuid;
    session.masterGuid = issuer->GetObjectGuid().GetCounter();
    session.mapId = bot->GetMapId();
    session.instanceId = bot->GetInstanceId();
    session.spellId = matchedSpell->Id;
    session.spellName = matchedSpell->SpellName[0];
    session.outputItemId = matchedOutputItemId;
    session.requestedCount = clampedCount;
    session.completedCount = 0;
    session.lastObservedItemCount = bot->GetItemCount(matchedOutputItemId, false);
    session.requiresSpellFocus = matchedSpell->RequiresSpellFocus;
    session.startedAtMs = NowSteadyMs();
    session.expiresAtMs = session.startedAtMs + static_cast<uint64>(durationSec) * 1000ULL;
    session.nextStepAtMs = session.startedAtMs;

    if (matchedSpell->RequiresSpellFocus != 0 && !FindNearbySpellFocus(bot, matchedSpell->RequiresSpellFocus))
    {
        AutopilotPlace focusPlace;
        if (!AzerothFriendWorldIndex::NearestSpellFocus(bot, matchedSpell->RequiresSpellFocus, focusPlace))
        {
            outMessage = AzerothFriendCompat::FormatMessage("{}: '{}' requires spell focus ({}), none found on current map.",
                                     bot->GetName(), session.spellName,
                                     AzerothFriendWorldIndex::SpellFocusName(matchedSpell->RequiresSpellFocus));
            return false;
        }
        if (!IsDestinationReachable(bot, focusPlace.x, focusPlace.y, focusPlace.z))
        {
            outMessage = AzerothFriendCompat::FormatMessage("{}: nearest spell focus '{}' is unreachable.", bot->GetName(), focusPlace.name);
            return false;
        }
        session.waitingFocus = true;
        session.focusX = focusPlace.x;
        session.focusY = focusPlace.y;
        session.focusZ = focusPlace.z;
        session.focusName = focusPlace.name;
        if (!AzerothFriendBotController::MoveToNpcInteractRangeCoords(bot, focusPlace.x, focusPlace.y, focusPlace.z))
        {
            outMessage = AzerothFriendCompat::FormatMessage("{}: failed to start movement to '{}'.", bot->GetName(), focusPlace.name);
            return false;
        }
        session.nextStepAtMs = session.startedAtMs + 2000ULL;
    }

    std::string acquireReason;
    if (!AzerothFriendAiControl::Acquire(bot, durationSec, &acquireReason))
    {
        outMessage = acquireReason.empty() ? "Failed to acquire AI control lease for crafting." : acquireReason;
        return false;
    }
    session.acquiredLease = true;

    g_craftSessions[botGuid] = session;
    outMessage = AzerothFriendCompat::FormatMessage("{}: crafting '{}' x{}{}.",
                             bot->GetName(), session.spellName, session.requestedCount,
                             session.waitingFocus ? (" (travelling to " + session.focusName + ")") : "");
    return true;
#endif
}

bool CraftStatus(Player* issuer, Player* bot, std::string& outMessage)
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
    auto it = g_craftSessions.find(botGuid);
    if (it == g_craftSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": no active craft session.";
        return true;
    }

    CraftSession const& s = it->second;
    outMessage = AzerothFriendCompat::FormatMessage("{}: crafting '{}' ({}/{}{}).",
                             bot->GetName(), s.spellName, s.completedCount, s.requestedCount,
                             s.waitingFocus ? ", moving to spell focus" : "");
    return true;
#endif
}

bool CancelCraft(Player* issuer, Player* bot, std::string& outMessage)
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
    auto it = g_craftSessions.find(botGuid);
    if (it == g_craftSessions.end())
    {
        outMessage = std::string(bot->GetName()) + ": no active craft session.";
        return true;
    }

    CraftSession const copy = it->second;
    g_craftSessions.erase(it);
    CleanupCraftSession(bot, copy);
    outMessage = AzerothFriendCompat::FormatMessage("{}: craft '{}' cancelled ({}/{} completed).",
                             bot->GetName(), copy.spellName, copy.completedCount, copy.requestedCount);
    return true;
#endif
}

bool HasActiveCraft(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
    return false;
#else
    return g_craftSessions.find(botGuid) != g_craftSessions.end();
#endif
}

namespace
{
    bool StartEconomyErrandInternal(Player* issuer, Player* bot, EconomyErrandKind kind,
                                    std::string const& action, std::string const& param1,
                                    std::string const& param2, uint32 tab, std::string& outMessage)
    {
#if !HAVE_TORTOISEBOTS
        (void)issuer; (void)bot; (void)kind; (void)action; (void)param1; (void)param2; (void)tab;
        outMessage = "TortoiseBots support not compiled.";
        return false;
#else
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
            return false;

        if (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported())
        {
            outMessage = AzerothFriendCompat::FormatMessage("{}: {} errand rejected (bot must be alive, out of combat, and not teleporting).",
                                     bot->GetName(), EconomyKindName(kind));
            return false;
        }

        if (kind == EconomyErrandKind::GuildBank)
        {
            if (bot->GetGuildId() == 0)
            {
                outMessage = std::string(bot->GetName()) + ": guildbank rejected (bot is not in a guild).";
                return false;
            }
            Guild* guild = sGuildMgr.GetGuildById(bot->GetGuildId());
            if (!guild || (bot->IsHardcore() && !bot->IsHC60()))
            {
                outMessage = std::string(bot->GetName()) + ": guildbank rejected (guild bank unavailable).";
                return false;
            }
        }

        if (kind == EconomyErrandKind::Mail)
        {
            if (FindNearbyMailbox(bot))
            {
                bool const ok = ExecuteEconomyErrand(bot, kind, action, param1, param2, tab, nullptr, outMessage);
                if (ok)
                    AzerothFriendAiControl::AcquireNpcHold(bot);
                return ok;
            }
        }
        else
        {
            uint32 const npcFlag = (kind == EconomyErrandKind::Auction) ? UNIT_NPC_FLAG_AUCTIONEER : UNIT_NPC_FLAG_BANKER;
            if (Creature* npc = FindInteractableServiceNpc(bot, npcFlag))
            {
                bool const ok = ExecuteEconomyErrand(bot, kind, action, param1, param2, tab, npc, outMessage);
                if (ok)
                    AzerothFriendAiControl::AcquireNpcHold(bot);
                return ok;
            }
        }

        AutopilotPlace place;
        bool found = false;
        if (kind == EconomyErrandKind::Mail)
            found = AzerothFriendWorldIndex::NearestMailbox(bot, place);
        else if (kind == EconomyErrandKind::Auction)
            found = AzerothFriendWorldIndex::NearestService(bot, AutopilotService::Auction, place);
        else
            found = AzerothFriendWorldIndex::NearestService(bot, AutopilotService::Bank, place);

        if (!found)
        {
            outMessage = AzerothFriendCompat::FormatMessage("{}: {} errand rejected (no service found on current map).",
                                     bot->GetName(), EconomyKindName(kind));
            return false;
        }

        if (!IsDestinationReachable(bot, place.x, place.y, place.z))
        {
            outMessage = AzerothFriendCompat::FormatMessage("{}: {} errand rejected (nearest '{}' is unreachable).",
                                     bot->GetName(), EconomyKindName(kind), place.name);
            return false;
        }

        if (!AzerothFriendBotController::MoveToNpcInteractRangeCoords(bot, place.x, place.y, place.z))
        {
            outMessage = AzerothFriendCompat::FormatMessage("{}: {} errand failed to start movement to {}.",
                                     bot->GetName(), EconomyKindName(kind), place.name);
            return false;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        uint64 const now = NowSteadyMs();
        EconomyErrandTask task;
        task.active = true;
        task.kind = kind;
        task.botGuid = botGuid;
        task.masterGuid = issuer->GetObjectGuid().GetCounter();
        task.mapId = bot->GetMapId();
        task.instanceId = bot->GetInstanceId();
        task.targetX = place.x;
        task.targetY = place.y;
        task.targetZ = place.z;
        task.targetName = place.name;
        task.action = action;
        task.param1 = param1;
        task.param2 = param2;
        task.tab = (tab == 0) ? 1 : tab;
        task.expiresAtMs = now + static_cast<uint64>(kErrandTravelTimeoutSeconds) * 1000ULL;
        task.nextMoveAtMs = now + 2000ULL;

        g_economyTasks[botGuid] = task;
        outMessage = AzerothFriendCompat::FormatMessage("{}: {} errand travelling to {}.",
                                 bot->GetName(), EconomyKindName(kind), place.name);
        return true;
#endif
    }
}

bool StartBankErrand(Player* issuer, Player* bot, std::string const& action,
                     std::string const& itemQuery, std::string& outMessage)
{
    return StartEconomyErrandInternal(issuer, bot, EconomyErrandKind::Bank, action, itemQuery, "", 1, outMessage);
}

bool StartGuildBankErrand(Player* issuer, Player* bot, std::string const& action,
                          std::string const& itemQuery, uint32 tab, std::string& outMessage)
{
    return StartEconomyErrandInternal(issuer, bot, EconomyErrandKind::GuildBank, action, itemQuery, "", tab, outMessage);
}

bool StartMailErrand(Player* issuer, Player* bot, std::string const& action,
                     std::string const& itemOrMoney, std::string const& recipient,
                     std::string& outMessage)
{
    return StartEconomyErrandInternal(issuer, bot, EconomyErrandKind::Mail, action, itemOrMoney, recipient, 1, outMessage);
}

bool StartAuctionErrand(Player* issuer, Player* bot, std::string const& action,
                        std::string const& itemQuery, std::string const& priceStr,
                        std::string& outMessage)
{
    return StartEconomyErrandInternal(issuer, bot, EconomyErrandKind::Auction, action, itemQuery, priceStr, 1, outMessage);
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

    for (auto it = g_gatherSessions.begin(); it != g_gatherSessions.end();)
    {
        GatherSession& session = it->second;
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.botGuid));
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.masterGuid));

        std::string denyReason;
        bool invalid = !bot || !owner || !AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason);
        if (!invalid && (bot->GetMapId() != session.mapId || bot->GetInstanceId() != session.instanceId))
        {
            invalid = true;
            denyReason = "bot changed map or instance";
        }
        if (!invalid && (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported()))
        {
            invalid = true;
            denyReason = "bot entered combat, died, or teleported";
        }

        if (invalid || now >= session.expiresAtMs || session.nodesLooted >= session.maxNodes)
        {
            std::string const reason = invalid
                ? (denyReason.empty() ? "ownership or state changed" : denyReason)
                : (session.nodesLooted >= session.maxNodes ? "max nodes reached" : "duration limit reached");
            GatherSession const copy = session;
            it = g_gatherSessions.erase(it);
            if (bot)
                CleanupGatherSession(bot, copy);
            if (owner && bot)
                NotifyOwner(owner, !invalid, AzerothFriendCompat::FormatMessage("{}: gather ended ({}; nodes_looted={}).",
                                                         bot->GetName(), reason, copy.nodesLooted));
            continue;
        }

        if (!bot->IsNonMeleeSpellCasted(false, true, true) && now >= session.nextStepAtMs)
        {
            session.nextStepAtMs = now + 1000ULL;
            if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
            {
                if (session.kind == "all" || session.kind == "loot")
                    AzerothFriendPlayerbotActions::DoAction(bot, "add all loot");
                if (session.kind != "loot")
                    AzerothFriendPlayerbotActions::DoAction(bot, "add gathering loot");

                if (ai::LootObjectStack* stack = ai->GetAiObjectContext()->GetValue<ai::LootObjectStack*>("available loot")->Get())
                {
                    std::vector<ai::LootObject> ordered = stack->OrderByDistance(session.radius);
                    for (ai::LootObject& cand : ordered)
                    {
                        if (!GatherSkillMatches(session.kind, cand.skillId))
                            continue;
                        ai->GetAiObjectContext()->GetValue<ai::LootObject>("loot target")->Set(cand);
                        if (cand.IsInLootRange(bot))
                        {
                            if (AzerothFriendPlayerbotActions::DoAction(bot, "open loot"))
                                ++session.nodesLooted;
                        }
                        else
                        {
                            AzerothFriendPlayerbotActions::DoAction(bot, "move to loot");
                        }
                        break;
                    }
                }
            }
        }
        ++it;
    }

    for (auto it = g_craftSessions.begin(); it != g_craftSessions.end();)
    {
        CraftSession& session = it->second;
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.botGuid));
        Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.masterGuid));

        std::string denyReason;
        bool invalid = !bot || !owner || !AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, denyReason);
        if (!invalid && (bot->GetMapId() != session.mapId || bot->GetInstanceId() != session.instanceId))
        {
            invalid = true;
            denyReason = "bot changed map or instance";
        }
        if (!invalid && (!bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported()))
        {
            invalid = true;
            denyReason = "bot entered combat, died, or is teleporting";
        }

        if (!invalid)
        {
            uint32 const curCount = bot->GetItemCount(session.outputItemId, false);
            if (curCount > session.lastObservedItemCount)
            {
                session.completedCount += (curCount - session.lastObservedItemCount);
                session.lastObservedItemCount = curCount;
            }
        }

        uint32 const maxAttempts = session.requestedCount * 3 + 5;
        if (invalid || now >= session.expiresAtMs ||
            session.completedCount >= session.requestedCount ||
            session.castAttempts >= maxAttempts)
        {
            bool const completed = !invalid && session.completedCount >= session.requestedCount;
            std::string const reason = invalid
                ? (denyReason.empty() ? "ownership or state changed" : denyReason)
                : (completed ? "completed" : (now >= session.expiresAtMs ? "duration limit reached" : "max cast attempts reached"));
            CraftSession const copy = session;
            it = g_craftSessions.erase(it);
            if (bot)
                CleanupCraftSession(bot, copy);
            if (owner && bot)
            {
                NotifyOwner(owner, completed,
                            AzerothFriendCompat::FormatMessage("{}: craft '{}' ended ({}; {}/{}).",
                                        bot->GetName(), copy.spellName, reason,
                                        copy.completedCount, copy.requestedCount));
            }
            continue;
        }

        if (bot->IsNonMeleeSpellCasted(false, true, true))
        {
            ++it;
            continue;
        }

        if (session.waitingFocus)
        {
            GameObject* focusGo = FindNearbySpellFocus(bot, session.requiresSpellFocus);
            if (focusGo || bot->GetDistance(session.focusX, session.focusY, session.focusZ) <= INTERACTION_DISTANCE)
            {
                session.waitingFocus = false;
                bot->StopMoving();
                session.nextStepAtMs = now;
            }
            else if (now >= session.nextStepAtMs)
            {
                if (!bot->IsMoving())
                    AzerothFriendBotController::MoveToNpcInteractRangeCoords(bot, session.focusX, session.focusY, session.focusZ);
                session.nextStepAtMs = now + 2000ULL;
            }
            ++it;
            continue;
        }

        if (now >= session.nextStepAtMs)
        {
            SpellEntry const* spellInfo = sSpellMgr.GetSpellEntry(session.spellId);
            bool missingTools = false;
            uint32 const canMake = ComputeMaxCraftable(bot, spellInfo, missingTools);
            if (!spellInfo || missingTools || canMake == 0)
            {
                CraftSession const copy = session;
                it = g_craftSessions.erase(it);
                CleanupCraftSession(bot, copy);
                NotifyOwner(owner, copy.completedCount > 0,
                            AzerothFriendCompat::FormatMessage("{}: craft '{}' stopped (reagents/tools exhausted; {}/{}).",
                                        bot->GetName(), copy.spellName, copy.completedCount, copy.requestedCount));
                continue;
            }

            PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
            GameObject* focusGo = session.requiresSpellFocus ? FindNearbySpellFocus(bot, session.requiresSpellFocus) : nullptr;
            if (session.requiresSpellFocus && !focusGo)
            {
                session.waitingFocus = true;
                session.nextStepAtMs = now;
                ++it;
                continue;
            }

            bool const castOk = ai && (focusGo
                ? ai->CastSpell(session.spellId, focusGo)
                : ai->CastSpell(session.spellId, bot));
            ++session.castAttempts;
            session.nextStepAtMs = now + (castOk ? 1500ULL : 2000ULL);
        }

        ++it;
    }

    for (auto it = g_economyTasks.begin(); it != g_economyTasks.end();)
    {
        EconomyErrandTask& task = it->second;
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
                NotifyOwner(owner, false, AzerothFriendCompat::FormatMessage("{}: {} errand cancelled ({}).",
                                                      bot->GetName(), EconomyKindName(task.kind), reason));
            it = g_economyTasks.erase(it);
            continue;
        }

        bool arrived = false;
        Creature* arrivedNpc = nullptr;
        if (task.kind == EconomyErrandKind::Mail)
        {
            arrived = (FindNearbyMailbox(bot) != nullptr);
        }
        else
        {
            uint32 const npcFlag = (task.kind == EconomyErrandKind::Auction) ? UNIT_NPC_FLAG_AUCTIONEER : UNIT_NPC_FLAG_BANKER;
            arrivedNpc = FindInteractableServiceNpc(bot, npcFlag);
            arrived = (arrivedNpc != nullptr);
        }

        if (arrived)
        {
            std::string resultMsg;
            bool const ok = ExecuteEconomyErrand(bot, task.kind, task.action, task.param1, task.param2, task.tab, arrivedNpc, resultMsg);
            if (ok)
                AzerothFriendAiControl::AcquireNpcHold(bot);
            NotifyOwner(owner, ok, resultMsg);
            it = g_economyTasks.erase(it);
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

bool HasActiveGather(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
    return false;
#else
    return g_gatherSessions.find(botGuid) != g_gatherSessions.end();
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
           g_junkPreviews.find(botGuid) != g_junkPreviews.end() ||
           g_gatherSessions.find(botGuid) != g_gatherSessions.end() ||
           g_craftSessions.find(botGuid) != g_craftSessions.end() ||
           g_economyTasks.find(botGuid) != g_economyTasks.end();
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

    auto econIt = g_economyTasks.find(botGuid);
    if (econIt != g_economyTasks.end())
    {
        if (econIt->second.masterGuid != issuerGuid)
        {
            outMessage = "Active economy errand belongs to another master.";
            return false;
        }
        g_economyTasks.erase(econIt);
        cancelledAny = true;
        stoppedMovement = true;
    }

    auto craftIt = g_craftSessions.find(botGuid);
    if (craftIt != g_craftSessions.end())
    {
        if (craftIt->second.masterGuid != issuerGuid)
        {
            outMessage = "Active craft session belongs to another master.";
            return false;
        }
        CraftSession const copy = craftIt->second;
        g_craftSessions.erase(craftIt);
        CleanupCraftSession(bot, copy);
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
    auto git = g_gatherSessions.find(botGuid);
    if (git != g_gatherSessions.end())
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            CleanupGatherSession(bot, git->second);
        g_gatherSessions.erase(git);
    }
    auto cit = g_craftSessions.find(botGuid);
    if (cit != g_craftSessions.end())
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            CleanupCraftSession(bot, cit->second);
        g_craftSessions.erase(cit);
    }
    g_repairTasks.erase(botGuid);
    g_junkPreviews.erase(botGuid);
    g_sellTasks.erase(botGuid);
    g_economyTasks.erase(botGuid);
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
    for (auto const& pair : g_gatherSessions)
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, pair.first)))
            CleanupGatherSession(bot, pair.second);
    }
    g_gatherSessions.clear();
    for (auto const& pair : g_craftSessions)
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, pair.first)))
            CleanupCraftSession(bot, pair.second);
    }
    g_craftSessions.clear();
    g_repairTasks.clear();
    g_junkPreviews.clear();
    g_sellTasks.clear();
    g_economyTasks.clear();
#endif
}

} // namespace AzerothFriendProfessions
