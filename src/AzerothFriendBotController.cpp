#include "AzerothFriendBotController.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendWorldIndex.h"
#include "Chat/Chat.h"
#include "Group/Group.h"
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "Objects/Bag.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include "Objects/Item.h"
#include "ObjectMgr.h"
#include "QuestDef.h"
#include "SharedDefines.h"
#include "Spells/SpellMgr.h"
#include "World.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <mutex>
#include <regex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace AzerothFriendBotController
{
    namespace
    {
        std::string EscapeJson(std::string const& input)
        {
            std::string out;
            out.reserve(input.size());
            for (char c : input)
            {
                switch (c)
                {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default: out += c; break;
                }
            }
            return out;
        }

        bool ContainsCi(std::string const& haystack, std::string const& needle)
        {
            if (needle.empty())
                return true;
            auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
            return it != haystack.end();
        }

        bool TryParseUint32(std::string const& raw, uint32& outVal)
        {
            if (raw.empty())
                return false;
            for (unsigned char ch : raw)
            {
                if (!std::isdigit(ch))
                    return false;
            }
            try
            {
                size_t pos = 0;
                unsigned long long const parsed = std::stoull(raw, &pos, 10);
                if (pos != raw.size() || parsed > std::numeric_limits<uint32>::max())
                    return false;
                outVal = static_cast<uint32>(parsed);
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        Player* FindPlayerByCounter(uint32 lowGuid)
        {
            if (!lowGuid)
                return nullptr;
            return sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, lowGuid));
        }

        PlayerbotAI* GetVerifiedAi(Player* bot, Player* issuerOverride = nullptr)
        {
#if HAVE_TORTOISEBOTS
            if (!bot)
                return nullptr;
            PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
            if (!ai)
                return nullptr;
            Player* issuer = issuerOverride ? issuerOverride : ai->GetLiveMaster();
            std::string denyReason;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, denyReason))
                return nullptr;
            return ai;
#else
            (void)bot;
            (void)issuerOverride;
            return nullptr;
#endif
        }

        std::unordered_map<uint64, uint32> sLastEmoteTimestamps;
        std::mutex s_emoteMutex;
        constexpr uint32 MIN_EMOTE_INTERVAL_SEC = 3;

        std::unordered_set<uint32> s_claimedBots;
        std::mutex s_claimMutex;
    }

    bool MoveTo(Player* bot, float x, float y, float z, float range)
    {
        if (!bot || !bot->IsInWorld())
            return false;

        if (std::isnan(x) || std::isnan(y) || std::isnan(z) || std::isinf(x) || std::isinf(y) || std::isinf(z))
            return false;

        float const dx = x - bot->GetPositionX();
        float const dy = y - bot->GetPositionY();
        float const dz = z - bot->GetPositionZ();
        float const dist = std::sqrt(dx * dx + dy * dy + dz * dz);

        if (dist <= range)
            return true;

        return AzerothFriendPlayerbotActions::MoveToCoords(bot, x, y, z, range);
    }

    bool Attack(Player* bot, uint32 targetGuid)
    {
        if (!bot || !bot->GetMap() || !targetGuid)
            return false;

        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        Unit* target = FindPlayerByCounter(targetGuid);
        if (!target)
            target = bot->GetMap()->GetCreature(ObjectGuid(HIGHGUID_UNIT, targetGuid));

        if (!target || !target->IsAlive() || !bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
            return false;

        bot->SetTargetGuid(target->GetObjectGuid());
        bot->SetFacingToObject(target);

#if HAVE_TORTOISEBOTS
        ai->ChangeStrategy("-wait for attack", BotState::BOT_STATE_COMBAT);
        if (ai->GetAiObjectContext())
        {
            if (auto* waitVal = ai->GetAiObjectContext()->GetValue<uint8>("wait for attack time"))
                waitVal->Set(0);
            if (auto* curTarget = ai->GetAiObjectContext()->GetValue<Unit*>("current target"))
                curTarget->Set(target);
            if (auto* pullTarget = ai->GetAiObjectContext()->GetValue<ObjectGuid>("pull target"))
                pullTarget->Set(target->GetObjectGuid());
        }
        ai->ChangeEngine(BotState::BOT_STATE_COMBAT);
        ai::Event event("", "");
        if (PlayerbotAI::IsTank(bot))
        {
            if (ai->DoSpecificAction("tank assist", event, true))
                return true;
        }
        return ai->DoSpecificAction("attack", event, true) ||
               ai->DoSpecificAction("attack my target", event, true);
#else
        return false;
#endif
    }

    bool CastSpell(Player* bot, uint32 spellId, uint32 targetGuid, Unit* resolvedTarget)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !spellId || !bot->HasSpell(spellId))
            return false;

        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        SpellEntry const* spellInfo = sSpellMgr.GetSpellEntry(spellId);
        if (!spellInfo || spellInfo->IsPassiveSpell() || bot->HasSpellCooldown(spellId))
            return false;

        Unit* target = resolvedTarget;
        if (!target && targetGuid && bot->GetMap())
        {
            Unit* cand = bot->GetMap()->GetCreature(ObjectGuid(HIGHGUID_UNIT, targetGuid));
            Unit* player = FindPlayerByCounter(targetGuid);
            if (cand && player)
                return false;
            target = cand ? cand : player;
            if (!target)
                return false;
        }

        if (!target)
        {
            if (!IsPositiveSpell(spellId))
            {
                target = bot->GetSelectedUnit();
                if (!target)
                {
                    if (Player* master = ai->GetLiveMaster())
                        target = master->GetSelectedUnit();
                }
                if (!target)
                    target = bot->GetVictim();

                if (!target || !target->IsAlive() || !bot->IsValidAttackTarget(target) || bot->IsFriendlyTo(target))
                    return false;
            }
            else
            {
                Unit* selected = bot->GetSelectedUnit();
                if (selected && selected->IsAlive() && bot->IsFriendlyTo(selected))
                    target = selected;
                else
                    target = bot;
            }
        }

        if (!target || !target->IsInWorld() || target->GetMap() != bot->GetMap() ||
            !bot->IsWithinLOSInMap(target))
            return false;

        bot->SetFacingToObject(target);

#if HAVE_TORTOISEBOTS
        if (ai->CanCastSpell(spellId, target, 0, true))
            return ai->CastSpell(spellId, target);
#endif
        return false;
    }

    uint32 ResolveSpellId(Player* bot, std::string const& spellName, uint8 rank)
    {
        if (!bot || spellName.empty())
            return 0;

        std::string cleanName = spellName;
        uint8 parsedRank = rank;
        size_t rankPos = cleanName.find("Rank ");
        if (rankPos == std::string::npos)
            rankPos = cleanName.find("rank ");
        if (rankPos != std::string::npos)
        {
            std::string const numStr = cleanName.substr(rankPos + 5);
            uint32 parsedVal = 0;
            if (TryParseUint32(numStr, parsedVal) && parsedVal <= std::numeric_limits<uint8>::max())
                parsedRank = static_cast<uint8>(parsedVal);
            cleanName = cleanName.substr(0, rankPos);
            while (!cleanName.empty() && (cleanName.back() == ' ' || cleanName.back() == '(' || cleanName.back() == ':'))
                cleanName.pop_back();
        }

        auto strEqualsCi = [](std::string const& a, std::string const& b) -> bool
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            }
            return true;
        };

        uint32 bestLearnedSpellId = 0;
        uint8 highestLearnedRank = 0;

        for (auto const& pair : bot->GetSpellMap())
        {
            if (pair.second.state != PLAYERSPELL_REMOVED && pair.second.active)
            {
                SpellEntry const* info = sSpellMgr.GetSpellEntry(pair.first);
                if (info && !info->SpellName[0].empty() && strEqualsCi(info->SpellName[0], cleanName))
                {
                    uint8 const r = static_cast<uint8>(sSpellMgr.GetSpellRank(info->Id));
                    if (parsedRank > 0)
                    {
                        if (r == parsedRank)
                            return info->Id;
                    }
                    if (r >= highestLearnedRank)
                    {
                        highestLearnedRank = r;
                        bestLearnedSpellId = info->Id;
                    }
                }
            }
        }

        return parsedRank ? 0 : bestLearnedSpellId;
    }

    bool Interact(Player* bot, uint32 targetGuid)
    {
        if (!bot || !bot->GetMap() || !targetGuid)
            return false;

        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        if (Creature* c = bot->GetMap()->GetCreature(ObjectGuid(HIGHGUID_UNIT, targetGuid)))
        {
            if (bot->GetDistance(c) > 5.5f)
            {
                float const angle = c->GetAngle(bot);
                float const destX = c->GetPositionX() + std::cos(angle) * 2.5f;
                float const destY = c->GetPositionY() + std::sin(angle) * 2.5f;
                MoveTo(bot, destX, destY, c->GetPositionZ(), 2.0f);
                return true;
            }

            bot->SetFacingToObject(c);
#if HAVE_TORTOISEBOTS
            WorldPacket p;
            p << c->GetObjectGuid();
            ai::Event event("gossip hello", p);
            return ai->DoSpecificAction("gossip hello", event);
#endif
        }

        if (GameObject* go = bot->GetMap()->GetGameObject(ObjectGuid(HIGHGUID_GAMEOBJECT, targetGuid)))
        {
            if (bot->GetDistance(go) > 4.5f)
            {
                float const angle = go->GetAngle(bot);
                float const destX = go->GetPositionX() + std::cos(angle) * 2.0f;
                float const destY = go->GetPositionY() + std::sin(angle) * 2.0f;
                MoveTo(bot, destX, destY, go->GetPositionZ(), 2.0f);
                return true;
            }

            bot->SetFacingToObject(go);
#if HAVE_TORTOISEBOTS
            GameObjectInfo const* goInfo = go->GetGOInfo();
            ai::Event event("", goInfo ? goInfo->name : "");
            return ai->DoSpecificAction("use", event);
#endif
        }

        return false;
    }

    bool Loot(Player* bot)
    {
        return AzerothFriendPlayerbotActions::DoAction(bot, "loot");
    }

    bool AcceptQuest(Player* bot, uint32 questId)
    {
        if (!bot || !questId)
            return false;
        return AzerothFriendPlayerbotActions::DoAction(bot, "accept quest", std::to_string(questId));
    }

    bool TurnInQuest(Player* bot, uint32 questId)
    {
        if (!bot || !questId)
            return false;
        return AzerothFriendPlayerbotActions::DoAction(bot, "talk to quest giver", std::to_string(questId));
    }

    bool Say(Player* bot, std::string const& message, std::string const& channel)
    {
        if (!bot || !bot->IsInWorld() || message.empty() || !GetVerifiedAi(bot))
            return false;

        std::string sanitized;
        sanitized.reserve(std::min<size_t>(message.size(), 255));
        for (char ch : message)
        {
            if (ch == '\r' || ch == '\n')
                sanitized += ' ';
            else
                sanitized += ch;
            if (sanitized.size() >= 255)
                break;
        }
        if (channel == "yell")
            bot->Yell(sanitized.c_str(), LANG_UNIVERSAL);
        else
            bot->Say(sanitized.c_str(), LANG_UNIVERSAL);

        return true;
    }

    bool Follow(Player* bot, Player* master)
    {
        if (!bot || !GetVerifiedAi(bot, master))
            return false;

        if (AzerothFriendPlayerbotActions::FollowMaster(bot))
            return true;

        return ExecutePlayerbotCommand(bot, "follow", master);
    }

    bool Stop(Player* bot)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;

        if (AzerothFriendPlayerbotActions::StopMovement(bot))
            return true;

        return ExecutePlayerbotCommand(bot, "stay");
    }

    bool Emote(Player* bot, std::string const& emoteName)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;

        if (bot->IsInCombat())
            return true;

        uint32 const now = static_cast<uint32>(sWorld.GetGameTime());
        uint64 const raw = bot->GetObjectGuid().GetRawValue();
        {
            std::lock_guard<std::mutex> lock(s_emoteMutex);
            auto it = sLastEmoteTimestamps.find(raw);
            if (it != sLastEmoteTimestamps.end() && (now - it->second) < MIN_EMOTE_INTERVAL_SEC)
                return true;

            sLastEmoteTimestamps[raw] = now;
        }
        return AzerothFriendPlayerbotActions::DoAction(bot, "emote", emoteName);
    }

    bool AcceptDuel(Player* bot)
    {
        if (!bot)
            return false;
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;
#if HAVE_TORTOISEBOTS
        ai::Event event("accept duel", "");
        return ai->DoSpecificAction("accept duel", event);
#else
        return false;
#endif
    }

    bool DeclineDuel(Player* bot)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;
        if (bot->m_duel && !bot->m_duel->finished)
        {
            bot->DuelComplete(DUEL_INTERRUPTED);
            return !bot->m_duel || bot->m_duel->finished;
        }
        return false;
    }

    bool InitiateDuel(Player* bot, uint32 targetGuid)
    {
        if (!bot)
            return false;
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        Player* target = FindPlayerByCounter(targetGuid);
        if (!target || !bot->IsWithinDistInMap(target, 30.0f))
            return false;

#if HAVE_TORTOISEBOTS
        ai::Event event("cast custom spell", std::string(target->GetName()) + " 7266");
        return ai->DoSpecificAction("cast custom spell", event);
#else
        return false;
#endif
    }

    bool AcceptTrade(Player* bot)
    {
        if (!bot)
            return false;
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;
#if HAVE_TORTOISEBOTS
        ai::Event event("accept trade", "");
        if (ai->DoSpecificAction("accept trade", event))
            return true;
#endif
        if (TradeData* trade = bot->GetTradeData())
        {
            trade->SetAccepted(true);
            return true;
        }
        return false;
    }

    bool CancelTrade(Player* bot)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;
        bot->TradeCancel(true);
        return true;
    }

    bool InitiateTrade(Player* bot, Player* target)
    {
        if (!bot || !target || bot == target || !target->IsInWorld())
            return false;

        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
            return false;

        if (bot->GetTrader() || target->GetTrader() || !bot->IsWithinDistInMap(target, 11.11f))
            return false;

#if HAVE_TORTOISEBOTS
        ai::Event event("trade", target->GetName());
        return ai->DoSpecificAction("trade", event);
#else
        return false;
#endif
    }

    std::string FormatItemHyperlink(ItemPrototype const* proto, uint32 count)
    {
        if (!proto)
            return "";

        char color[32];
        uint32 const q = proto->Quality < MAX_ITEM_QUALITY ? proto->Quality : 0;
        std::snprintf(color, sizeof(color), "%08x", ItemQualityColors[q]);

        std::string const& itemName = proto->Name1;
        std::ostringstream out;
        out << "|c" << color << "|Hitem:" << proto->ItemId << ":0:0:0:0:0:0:0"
            << "|h[" << itemName << "]|h|r";

        if (count > 1)
            out << " x" << count;

        return out.str();
    }

    bool TradeSetItem(Player* bot, std::string const& itemQuery, uint32 count,
                      int8 specificSlot, std::string* outItemLink)
    {
        (void)count;
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot) || itemQuery.empty())
            return false;

        TradeData* pTrade = bot->GetTradeData();
        if (!pTrade || !bot->GetTrader())
            return false;

        uint32 targetItemId = 0;
        std::string cleanName = itemQuery;
        std::regex linkRegex(R"(\|Hitem:(\d+))");
        std::smatch linkMatch;
        if (std::regex_search(itemQuery, linkMatch, linkRegex) && linkMatch.size() > 1)
        {
            if (!TryParseUint32(linkMatch[1].str(), targetItemId) || targetItemId == 0)
                return false;
        }
        else if (std::all_of(itemQuery.begin(), itemQuery.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        {
            if (!TryParseUint32(itemQuery, targetItemId) || targetItemId == 0)
                return false;
        }
        else
        {
            if (cleanName.front() == '[') cleanName.erase(0, 1);
            if (!cleanName.empty() && cleanName.back() == ']') cleanName.pop_back();
        }

        Item* matchedItem = nullptr;
        auto checkItemMatch = [&](Item* item) -> bool
        {
            if (!item || pTrade->HasItem(item->GetObjectGuid()) || !item->CanBeTraded() || item->IsSoulBound())
                return false;
            ItemPrototype const* proto = item->GetProto();
            if (!proto)
                return false;
            if (targetItemId != 0)
                return proto->ItemId == targetItemId;
            return !proto->Name1.empty() && ContainsCi(proto->Name1, cleanName);
        };

        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        {
            if (checkItemMatch(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i)))
            {
                matchedItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
                break;
            }
        }

        if (!matchedItem)
        {
            for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
            {
                Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
                if (Bag* bag = bagItem ? bagItem->ToBag() : nullptr)
                {
                    for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                    {
                        if (checkItemMatch(bag->GetItemByPos(s)))
                        {
                            matchedItem = bag->GetItemByPos(s);
                            break;
                        }
                    }
                    if (matchedItem)
                        break;
                }
            }
        }

        if (!matchedItem)
            return false;

        int8 tradeSlot = -1;
        if (specificSlot >= 0 && specificSlot < TRADE_SLOT_TRADED_COUNT && !pTrade->GetItem(TradeSlots(specificSlot)))
            tradeSlot = specificSlot;
        if (tradeSlot == -1)
        {
            for (uint8 i = 0; i < TRADE_SLOT_TRADED_COUNT; ++i)
            {
                if (!pTrade->GetItem(TradeSlots(i)))
                {
                    tradeSlot = i;
                    break;
                }
            }
        }
        if (tradeSlot == -1)
            return false;

        pTrade->SetItem(TradeSlots(tradeSlot), matchedItem);
        if (pTrade->GetItem(TradeSlots(tradeSlot)) != matchedItem)
            return false;
        if (outItemLink)
            *outItemLink = FormatItemHyperlink(matchedItem->GetProto(), matchedItem->GetCount());
        return true;
    }

    bool TradeClearItem(Player* bot, std::string const& itemQuery, int8 slot)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
            return false;

        TradeData* pTrade = bot->GetTradeData();
        if (!pTrade || !bot->GetTrader())
            return false;

        int8 clearSlot = -1;
        if (slot >= 0 && slot < TRADE_SLOT_TRADED_COUNT && pTrade->GetItem(TradeSlots(slot)))
            clearSlot = slot;

        if (clearSlot == -1 && !itemQuery.empty())
        {
            for (uint8 i = 0; i < TRADE_SLOT_TRADED_COUNT; ++i)
            {
                if (Item* tradedItem = pTrade->GetItem(TradeSlots(i)))
                {
                    if (ItemPrototype const* proto = tradedItem->GetProto())
                    {
                        if (!proto->Name1.empty() && ContainsCi(proto->Name1, itemQuery))
                        {
                            clearSlot = i;
                            break;
                        }
                    }
                }
            }
        }

        if (clearSlot == -1)
            return false;

        pTrade->SetItem(TradeSlots(clearSlot), nullptr);
        return pTrade->GetItem(TradeSlots(clearSlot)) == nullptr;
    }

    bool TradeSetGold(Player* bot, uint32 copper, uint32* outActualCopper)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
            return false;

        TradeData* pTrade = bot->GetTradeData();
        if (!pTrade || !bot->GetTrader())
            return false;

        uint32 const clampedCopper = std::min(copper, bot->GetMoney());
        pTrade->SetMoney(clampedCopper);
        if (pTrade->GetMoney() != clampedCopper)
            return false;
        if (outActualCopper)
            *outActualCopper = clampedCopper;
        return true;
    }

    std::string LinkItemsInChat(Player* bot, Player* receiver, std::string const& category, uint32 maxItems)
    {
        if (!bot || !bot->IsInWorld() || !receiver || !receiver->IsInWorld() || !GetVerifiedAi(bot))
            return "";

        std::string cat = category;
        std::transform(cat.begin(), cat.end(), cat.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        std::vector<std::pair<ItemPrototype const*, uint32>> tradeableItems;
        std::unordered_set<uint32> seenItems;

        auto processItem = [&](Item* it)
        {
            if (!it || !it->CanBeTraded() || it->IsSoulBound())
                return;
            ItemPrototype const* proto = it->GetProto();
            if (!proto)
                return;

            if ((cat == "consumable" || cat == "food" || cat == "drink") && proto->Class != ITEM_CLASS_CONSUMABLE)
                return;
            if ((cat == "potion" || cat == "potions" || cat == "elixir") &&
                (proto->Class != ITEM_CLASS_CONSUMABLE || (proto->SubClass != ITEM_SUBCLASS_POTION && proto->SubClass != ITEM_SUBCLASS_ELIXIR)))
                return;
            if ((cat == "trade" || cat == "trade_goods" || cat == "crafting" || cat == "reagent") &&
                proto->Class != ITEM_CLASS_TRADE_GOODS && proto->Class != ITEM_CLASS_REAGENT)
                return;
            if ((cat == "equipment" || cat == "gear" || cat == "armor" || cat == "weapon") &&
                proto->Class != ITEM_CLASS_ARMOR && proto->Class != ITEM_CLASS_WEAPON)
                return;

            if (seenItems.insert(proto->ItemId).second)
            {
                tradeableItems.push_back({ proto, it->GetCount() });
            }
            else
            {
                for (auto& pair : tradeableItems)
                {
                    if (pair.first->ItemId == proto->ItemId)
                    {
                        pair.second += it->GetCount();
                        break;
                    }
                }
            }
        };

        auto notifyReceiver = [&](std::string const& line)
        {
            if (WorldSession* rs = receiver->GetSession())
            {
                if (!rs->IsHeadless() && rs->HasNetworkTransport())
                    ChatHandler(rs).PSendSysMessage("[%s]: %s", bot->GetName(), line.c_str());
            }
        };

        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            processItem(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i));

        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            if (Bag* bag = bagItem ? bagItem->ToBag() : nullptr)
            {
                for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                    processItem(bag->GetItemByPos(s));
            }
        }

        if (tradeableItems.empty())
        {
            std::string const emptyMsg = std::string("I don't have any tradeable items") + (cat.empty() || cat == "all" ? "." : " in that category.");
            notifyReceiver(emptyMsg);
            return emptyMsg;
        }

        std::ostringstream summary;
        std::ostringstream currentLine;
        uint32 itemCount = 0;
        uint32 inLine = 0;

        for (auto const& pair : tradeableItems)
        {
            if (itemCount >= maxItems)
                break;

            std::string const link = FormatItemHyperlink(pair.first, pair.second);
            if (inLine > 0)
                currentLine << ", ";
            currentLine << link;
            inLine++;
            itemCount++;

            if (inLine >= 3)
            {
                notifyReceiver(currentLine.str());
                if (!summary.str().empty())
                    summary << " ";
                summary << currentLine.str();
                currentLine.str("");
                inLine = 0;
            }
        }

        if (inLine > 0)
        {
            notifyReceiver(currentLine.str());
            if (!summary.str().empty())
                summary << " ";
            summary << currentLine.str();
        }

        return summary.str();
    }

    bool Mount(Player* bot)
    {
        if (!bot || bot->IsInCombat() || bot->IsMounted())
            return false;
        return AzerothFriendPlayerbotActions::DoAction(bot, "mount");
    }

    bool Dismount(Player* bot)
    {
        if (!bot || !bot->IsMounted() || !GetVerifiedAi(bot))
            return false;
        bot->Unmount();
        return true;
    }

    bool EatDrink(Player* bot)
    {
        if (!bot || bot->IsInCombat())
            return false;
        bool const ate = AzerothFriendPlayerbotActions::DoAction(bot, "food");
        bool const drank = AzerothFriendPlayerbotActions::DoAction(bot, "drink");
        return ate || drank;
    }

    bool CampfireCook(Player* bot)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || !GetVerifiedAi(bot))
            return false;
        return AzerothFriendPlayerbotActions::DoAction(bot, "rpg camp");
    }

    bool UseRacial(Player* bot)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
            return false;

        char const* actionName = nullptr;
        switch (bot->GetRace())
        {
            case RACE_HUMAN:    actionName = "perception"; break;
            case RACE_ORC:      actionName = "blood fury"; break;
            case RACE_DWARF:    actionName = "stoneform"; break;
            case RACE_NIGHTELF: actionName = "shadowmeld"; break;
            case RACE_UNDEAD:   actionName = "will of the forsaken"; break;
            case RACE_TAUREN:   actionName = "war stomp"; break;
            case RACE_GNOME:    actionName = "escape artist"; break;
            case RACE_TROLL:    actionName = "berserking"; break;
            case RACE_HIGH_ELF: actionName = "arcane torrent"; break;
            default:            return false;
        }
        return AzerothFriendPlayerbotActions::DoAction(bot, actionName);
    }

    bool GotoService(Player* bot, std::string const& serviceName, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_service: bot is unavailable or dead.";
            return false;
        }
        AutopilotService svc = AutopilotService::Count;
        if (!AutopilotService_FromName(serviceName, svc))
        {
            outMessage = "goto_service: unknown service '" + serviceName + "'.";
            return false;
        }
        AutopilotPlace place;
        if (!AzerothFriendWorldIndex::NearestService(bot, svc, place))
        {
            outMessage = "goto_service: no service found on current map.";
            return false;
        }
        bool const ok = MoveTo(bot, place.x, place.y, place.z, 3.0f);
        outMessage = ok ? ("goto_service: moving to " + place.name + ".") : "goto_service: movement failed.";
        return ok;
    }

    bool GotoNpc(Player* bot, std::string const& npcName, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_npc: bot is unavailable or dead.";
            return false;
        }
        if (npcName.empty())
        {
            outMessage = "goto_npc: NPC name is required.";
            return false;
        }
        AutopilotPlace place;
        if (!AzerothFriendWorldIndex::FindNpc(bot, npcName, place))
        {
            outMessage = "goto_npc: NPC not found on current map.";
            return false;
        }
        bool const ok = MoveTo(bot, place.x, place.y, place.z, 3.0f);
        outMessage = ok ? ("goto_npc: moving to " + place.name + ".") : "goto_npc: movement failed.";
        return ok;
    }

    bool GotoPlayer(Player* bot, std::string const& playerName, std::string& outMessage)
    {
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !ai)
        {
            outMessage = "goto_player: bot is unavailable or dead.";
            return false;
        }
        if (playerName.empty())
        {
            outMessage = "goto_player: player name is required.";
            return false;
        }
        Player* target = sObjectAccessor.FindPlayerByName(playerName.c_str());
        if (!target || !target->IsInWorld() || target->GetMap() != bot->GetMap())
        {
            outMessage = "goto_player: target player not found on current map.";
            return false;
        }
        if (target != ai->GetLiveMaster() && !bot->IsInSameGroupWith(target))
        {
            outMessage = "goto_player: target player must be master or in group.";
            return false;
        }
        bool const ok = MoveTo(bot, target->GetPositionX(), target->GetPositionY(), target->GetPositionZ(), 3.0f);
        outMessage = ok ? ("goto_player: moving to " + std::string(target->GetName()) + ".") : "goto_player: movement failed.";
        return ok;
    }

    bool GotoZone(Player* bot, std::string const& zoneName, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_zone: bot is unavailable or dead.";
            return false;
        }
        if (zoneName.empty())
        {
            outMessage = "goto_zone: zone name is required.";
            return false;
        }
        std::string display;
        uint32_t const zoneId = AzerothFriendWorldIndex::FindZone(zoneName, display);
        if (!zoneId)
        {
            outMessage = "goto_zone: unknown zone '" + zoneName + "'.";
            return false;
        }
        AutopilotPlace place;
        std::string why;
        if (!AzerothFriendWorldIndex::ZonePlace(bot, zoneId, place, why))
        {
            outMessage = why.empty() ? "goto_zone: zone unreachable on current map." : ("goto_zone: " + why);
            return false;
        }
        bool const ok = MoveTo(bot, place.x, place.y, place.z, 15.0f);
        outMessage = ok ? ("goto_zone: moving to " + display + ".") : "goto_zone: movement failed.";
        return ok;
    }

    bool GotoHunt(Player* bot, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_hunt: bot is unavailable or dead.";
            return false;
        }
        AutopilotPlace place;
        if (!AzerothFriendWorldIndex::HuntingGround(bot, place))
        {
            outMessage = "goto_hunt: no hunting ground found on current map.";
            return false;
        }
        bool const ok = MoveTo(bot, place.x, place.y, place.z, 10.0f);
        outMessage = ok ? ("goto_hunt: moving to " + place.name + ".") : "goto_hunt: movement failed.";
        return ok;
    }

    bool GotoMailbox(Player* bot, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "goto_mailbox: bot is unavailable or dead.";
            return false;
        }
        AutopilotPlace place;
        if (!AzerothFriendWorldIndex::NearestMailbox(bot, place))
        {
            outMessage = "goto_mailbox: no mailbox found on current map.";
            return false;
        }
        bool const ok = MoveTo(bot, place.x, place.y, place.z, 3.0f);
        outMessage = ok ? "goto_mailbox: moving to nearest mailbox." : "goto_mailbox: movement failed.";
        return ok;
    }

    bool QuestDo(Player* bot, uint32 questId, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !GetVerifiedAi(bot))
        {
            outMessage = "quest_do: bot is unavailable or dead.";
            return false;
        }
        if (!questId)
        {
            outMessage = "quest_do: quest_id is required.";
            return false;
        }
        QuestStatus const qs = bot->GetQuestStatus(questId);
        if (qs != QUEST_STATUS_INCOMPLETE && qs != QUEST_STATUS_COMPLETE)
        {
            outMessage = "quest_do: quest is not active in bot quest log.";
            return false;
        }
        if (qs == QUEST_STATUS_COMPLETE)
        {
            for (uint32_t ender : AzerothFriendWorldIndex::QuestEnders(questId))
            {
                AutopilotPlace place;
                if (AzerothFriendWorldIndex::NearestSpawn(bot, ender, place))
                {
                    if (place.distance <= 5.5f && TurnInQuest(bot, questId))
                    {
                        outMessage = "quest_do: turned in completed quest.";
                        return true;
                    }
                    bool const ok = MoveTo(bot, place.x, place.y, place.z, 4.0f);
                    outMessage = ok ? ("quest_do: moving to turn-in " + place.name + ".") : "quest_do: movement failed.";
                    return ok;
                }
            }
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "doquest", std::to_string(questId));
        outMessage = ok ? "quest_do: dispatched." : "quest_do: could not dispatch doquest.";
        return ok;
    }

    bool GroupInvite(Player* bot, std::string const& playerName, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
        {
            outMessage = "group_invite: bot is unavailable.";
            return false;
        }
        if (playerName.empty())
        {
            outMessage = "group_invite: player name is required.";
            return false;
        }
        Player* target = sObjectAccessor.FindPlayerByName(playerName.c_str());
        if (!target || !target->IsInWorld() || target == bot)
        {
            outMessage = "group_invite: target player not found or invalid.";
            return false;
        }
        if (target->GetGroup() || target->GetGroupInvite())
        {
            outMessage = "group_invite: target player already has a group or pending invite.";
            return false;
        }
        if (Group* grp = bot->GetGroup())
        {
            if (!grp->IsLeader(bot->GetObjectGuid()) && !grp->IsAssistant(bot->GetObjectGuid()))
            {
                outMessage = "group_invite: bot is neither group leader nor assistant.";
                return false;
            }
        }
        WorldPacket p;
        uint32 rolesMask = 0;
        p << std::string(target->GetName());
        p << rolesMask;
        bot->GetSession()->HandleGroupInviteOpcode(p);
        bool const ok = (target->GetGroupInvite() != nullptr);
        outMessage = ok ? ("group_invite: invited " + std::string(target->GetName()) + ".") : "group_invite: invite did not take effect.";
        return ok;
    }

    bool GroupAccept(Player* bot, Player* expectedInviter, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
        {
            outMessage = "group_accept: bot is unavailable.";
            return false;
        }
        Group* grp = bot->GetGroupInvite();
        if (!grp)
        {
            outMessage = "group_accept: no pending group invite.";
            return false;
        }
        if (expectedInviter && grp->GetLeaderGuid() != expectedInviter->GetObjectGuid())
        {
            outMessage = "group_accept: pending invite is not from issuing owner.";
            return false;
        }
        WorldPacket p;
        uint32 rolesMask = 0;
        p << rolesMask;
        bot->GetSession()->HandleGroupAcceptOpcode(p);
        bool const ok = (bot->GetGroup() != nullptr && bot->GetGroupInvite() == nullptr);
        outMessage = ok ? "group_accept: joined group." : "group_accept: failed to join group.";
        return ok;
    }

    bool GroupDecline(Player* bot, Player* expectedInviter, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
        {
            outMessage = "group_decline: bot is unavailable.";
            return false;
        }
        Group* grp = bot->GetGroupInvite();
        if (!grp)
        {
            outMessage = "group_decline: no pending group invite.";
            return false;
        }
        if (expectedInviter && grp->GetLeaderGuid() != expectedInviter->GetObjectGuid())
        {
            outMessage = "group_decline: pending invite is not from issuing owner.";
            return false;
        }
        WorldPacket p;
        bot->GetSession()->HandleGroupDeclineOpcode(p);
        bool const ok = (bot->GetGroupInvite() == nullptr);
        outMessage = ok ? "group_decline: declined group invite." : "group_decline: failed to decline invite.";
        return ok;
    }

    bool GroupShare(Player* bot, uint32 questId, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !GetVerifiedAi(bot))
        {
            outMessage = "group_share: bot is unavailable.";
            return false;
        }
        if (!bot->GetGroup())
        {
            outMessage = "group_share: bot is not in a group.";
            return false;
        }
        if (questId > 0)
        {
            if (!sObjectMgr.GetQuestTemplate(questId) || !bot->GetQuestStatusData(questId))
            {
                outMessage = "group_share: quest is not in bot quest log.";
                return false;
            }
            WorldPacket p;
            p << questId;
            bot->GetSession()->HandlePushQuestToParty(p);
            outMessage = "group_share: pushed quest " + std::to_string(questId) + " to party.";
            return true;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "auto share quest");
        outMessage = ok ? "group_share: shared quests with party." : "group_share: no quests shared.";
        return ok;
    }

    bool OpenObject(Player* bot, uint32 targetGuid, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !bot->IsAlive() || !targetGuid)
        {
            outMessage = "open: invalid bot or target guid.";
            return false;
        }
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
        {
            outMessage = "open: bot AI unavailable.";
            return false;
        }
        GameObject* go = bot->GetMap()->GetGameObject(ObjectGuid(HIGHGUID_GAMEOBJECT, targetGuid));
        if (!go)
        {
            outMessage = "open: target gameobject not found on current map.";
            return false;
        }
        if (bot->GetDistance(go) > 4.5f)
        {
            outMessage = "open: target gameobject is out of interaction range (>4.5y).";
            return false;
        }
        bot->SetFacingToObject(go);
#if HAVE_TORTOISEBOTS
        GameObjectInfo const* goInfo = go->GetGOInfo();
        ai::Event event("", goInfo ? goInfo->name : "");
        bool const ok = ai->DoSpecificAction("use", event);
        outMessage = ok ? "open: interacted with gameobject." : "open: failed to use gameobject.";
        return ok;
#else
        outMessage = "open: TortoiseBots unavailable.";
        return false;
#endif
    }

    bool DisenchantItem(Player* bot, std::string const& itemQuery, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || bot->IsMounted())
        {
            outMessage = "disenchant: bot cannot disenchant in current state.";
            return false;
        }
        PlayerbotAI* ai = GetVerifiedAi(bot);
        if (!ai)
        {
            outMessage = "disenchant: bot AI unavailable.";
            return false;
        }
        if (!bot->HasSpell(13262))
        {
            outMessage = "disenchant: bot does not know Disenchant.";
            return false;
        }
        if (itemQuery.empty())
        {
            outMessage = "disenchant: item is required.";
            return false;
        }

        uint32 targetItemId = 0;
        std::string cleanName = itemQuery;
        std::regex linkRegex(R"(\|Hitem:(\d+))");
        std::smatch linkMatch;
        if (std::regex_search(itemQuery, linkMatch, linkRegex) && linkMatch.size() > 1)
        {
            if (!TryParseUint32(linkMatch[1].str(), targetItemId) || targetItemId == 0)
            {
                outMessage = "disenchant: invalid item link.";
                return false;
            }
        }
        else if (std::all_of(itemQuery.begin(), itemQuery.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        {
            if (!TryParseUint32(itemQuery, targetItemId) || targetItemId == 0)
            {
                outMessage = "disenchant: invalid item id.";
                return false;
            }
        }
        else
        {
            if (!cleanName.empty() && cleanName.front() == '[') cleanName.erase(0, 1);
            if (!cleanName.empty() && cleanName.back() == ']') cleanName.pop_back();
        }

        Item* matchedItem = nullptr;
        auto checkDisenchantMatch = [&](Item* item) -> bool
        {
            if (!item)
                return false;
            ItemPrototype const* proto = item->GetProto();
            if (!proto || !proto->DisenchantID)
                return false;
            if (targetItemId != 0)
                return proto->ItemId == targetItemId;
            return !proto->Name1.empty() && ContainsCi(proto->Name1, cleanName);
        };

        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END && !matchedItem; ++i)
        {
            if (Item* cand = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            {
                if (checkDisenchantMatch(cand))
                    matchedItem = cand;
            }
        }
        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END && !matchedItem; ++b)
        {
            if (Bag* bag = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b) ? bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b)->ToBag() : nullptr)
            {
                for (uint32 s = 0; s < bag->GetBagSize(); ++s)
                {
                    if (Item* cand = bag->GetItemByPos(s))
                    {
                        if (checkDisenchantMatch(cand))
                        {
                            matchedItem = cand;
                            break;
                        }
                    }
                }
            }
        }

        if (!matchedItem)
        {
            outMessage = "disenchant: no matching disenchantable item in bags.";
            return false;
        }
#if HAVE_TORTOISEBOTS
        std::string const param = "13262 " + FormatItemHyperlink(matchedItem->GetProto(), 1);
        ai::Event event("cast custom spell", param);
        bool const ok = ai->DoSpecificAction("cast custom spell", event);
        outMessage = ok ? ("disenchant: casting on " + matchedItem->GetProto()->Name1 + ".") : "disenchant: cast failed.";
        return ok;
#else
        outMessage = "disenchant: TortoiseBots unavailable.";
        return false;
#endif
    }

    bool AhSell(Player* bot, std::string const& itemQuery, std::string const& priceStr, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || !GetVerifiedAi(bot))
        {
            outMessage = "ah_sell: bot is unavailable or in combat.";
            return false;
        }
        if (itemQuery.empty() || priceStr.empty())
        {
            outMessage = "ah_sell: item and price are required.";
            return false;
        }
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "ah", priceStr + " " + itemQuery);
        outMessage = ok ? ("ah_sell: posted " + itemQuery + " for " + priceStr + ".") : "ah_sell: failed to post auction (check auctioneer range, item, and deposit).";
        return ok;
    }

    bool AhBuy(Player* bot, std::string const& itemQuery, std::string const& priceStr, std::string& outMessage)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || !GetVerifiedAi(bot))
        {
            outMessage = "ah_buy: bot is unavailable or in combat.";
            return false;
        }
        if (itemQuery.empty())
        {
            outMessage = "ah_buy: item is required.";
            return false;
        }
        std::string const param = (priceStr.empty() ? "0c" : priceStr) + " " + itemQuery;
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "ah bid", param);
        outMessage = ok ? ("ah_buy: bid/bought " + itemQuery + ".") : "ah_buy: failed to bid/buy auction (check auctioneer range, item, and funds).";
        return ok;
    }

    bool ExecutePlayerbotCommand(Player* bot, std::string const& command, Player* senderOverride)
    {
        return AzerothFriendPlayerbotActions::DoCommand(bot, command, senderOverride);
    }

    void TriggerStuckRecovery(Player* bot, float targetX, float targetY, float targetZ)
    {
        if (!bot || !GetVerifiedAi(bot))
            return;

        AF_LOG_INFO("[AzerothFriend] Bot {} stuck during movement! Attempting recovery.", bot->GetName());
        AzerothFriendPlayerbotActions::MoveToCoords(bot, targetX, targetY, targetZ, 2.0f);
    }

    void AutoRepairAll(Player* bot)
    {
        if (bot)
            AzerothFriendPlayerbotActions::DoAction(bot, "repair");
    }

    uint32 AutoSellJunk(Player* bot)
    {
        if (!bot)
            return 0;
        return AzerothFriendPlayerbotActions::DoAction(bot, "sell", "*poor") ? 1u : 0u;
    }

    void AutoEquipUpgrades(Player* bot)
    {
        if (bot)
            AzerothFriendPlayerbotActions::DoAction(bot, "equip upgrades");
    }

    bool ClaimBot(Player* bot)
    {
        if (!bot || !GetVerifiedAi(bot))
            return false;

        uint32 const lowGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(s_claimMutex);
            s_claimedBots.insert(lowGuid);
        }

        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord rec;
            if (!sAFLiveState->GetBotControl(lowGuid, rec))
            {
                rec.botGuid = lowGuid;
                rec.botName = bot->GetName();
            }
            rec.bridgeEnabled = false;
            rec.autonomyEnabled = false;
            ++rec.controlRevision;
            sAFLiveState->UpsertBotControl(rec);
        }

        AzerothFriendAiControl::Acquire(bot, 300);

        if (sAzerothFriendConfig->debug)
        {
            AF_LOG_DEBUG("[AzerothFriend] Claimed bot {} (GUID: {})", bot->GetName(), lowGuid);
        }
        return true;
    }

    void ReleaseBot(Player* bot)
    {
        if (!bot)
            return;

        uint32 const lowGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(s_claimMutex);
            s_claimedBots.erase(lowGuid);
        }

        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord rec;
            if (sAFLiveState->GetBotControl(lowGuid, rec))
            {
                rec.bridgeEnabled = true;
                ++rec.controlRevision;
                sAFLiveState->UpsertBotControl(rec);
            }
        }

        AzerothFriendAiControl::Release(bot, "manual release");
    }

    bool IsBotClaimed(Player* bot)
    {
        if (!bot)
            return false;

        uint32 const lowGuid = bot->GetObjectGuid().GetCounter();
        {
            std::lock_guard<std::mutex> lock(s_claimMutex);
            if (s_claimedBots.find(lowGuid) != s_claimedBots.end())
                return true;
        }

        if (!sAzerothFriendConfig->nativeModeEnable)
        {
            AzerothFriend::BotControlRecord control;
            if (sAFLiveState && sAFLiveState->GetBotControl(lowGuid, control))
                return !control.bridgeEnabled;
        }

        return false;
    }

    std::string CollectSelfContext(Player* bot)
    {
        if (!bot)
            return "{}";

        std::ostringstream ss;
        ss << "{";

        uint32 const avgIlvl = static_cast<uint32>(bot->GetAverageItemLevel());
        ss << "\"avg_item_level\":" << avgIlvl
           << ",\"avg_ilvl\":" << avgIlvl;

        uint32 freeSlots = 0;
        uint32 totalSlots = (INVENTORY_SLOT_ITEM_END - INVENTORY_SLOT_ITEM_START);
        uint32 waterCount = 0;
        uint32 foodCount = 0;
        uint32 potionsCount = 0;

        auto tallyConsumable = [&](Item* item)
        {
            if (!item)
                return;
            ItemPrototype const* tmpl = item->GetProto();
            if (!tmpl || tmpl->Class != ITEM_CLASS_CONSUMABLE || tmpl->Name1.empty())
                return;
            std::string nl = tmpl->Name1;
            std::transform(nl.begin(), nl.end(), nl.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (nl.find("water") != std::string::npos || nl.find("drink") != std::string::npos || nl.find("milk") != std::string::npos || nl.find("juice") != std::string::npos || nl.find("tea") != std::string::npos)
                waterCount += item->GetCount();
            else if (nl.find("potion") != std::string::npos || nl.find("elixir") != std::string::npos || nl.find("flask") != std::string::npos || nl.find("bandage") != std::string::npos)
                potionsCount += item->GetCount();
            else
                foodCount += item->GetCount();
        };

        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        {
            Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
            if (!item)
                freeSlots++;
            else
                tallyConsumable(item);
        }

        for (uint8 b = INVENTORY_SLOT_BAG_START; b < INVENTORY_SLOT_BAG_END; ++b)
        {
            Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, b);
            if (Bag* bag = bagItem ? bagItem->ToBag() : nullptr)
            {
                uint32 const bSlots = bag->GetBagSize();
                totalSlots += bSlots;
                freeSlots += bag->GetFreeSlots();
                for (uint32 s = 0; s < bSlots; ++s)
                    tallyConsumable(bag->GetItemByPos(s));
            }
        }

        ss << ",\"free_bag_slots\":" << freeSlots
           << ",\"total_bag_slots\":" << totalSlots
           << ",\"water_count\":" << waterCount
           << ",\"food_count\":" << foodCount
           << ",\"potions_count\":" << potionsCount;

        ss << ",\"active_quests\":[";
        uint32 questCount = 0;
        for (auto const& pair : bot->getQuestStatusMap())
        {
            if (pair.second.m_status == QUEST_STATUS_INCOMPLETE)
            {
                if (Quest const* q = sObjectMgr.GetQuestTemplate(pair.first))
                {
                    if (questCount > 0) ss << ",";
                    ss << "{\"id\":" << q->GetQuestId() << ",\"title\":\""
                       << EscapeJson(q->GetTitle()) << "\"}";
                    if (++questCount >= 10)
                        break;
                }
            }
        }
        ss << "]";

        uint32 const money = bot->GetMoney();
        ss << ",\"money\":{\"gold\":" << (money / 10000)
           << ",\"silver\":" << ((money % 10000) / 100)
           << ",\"copper\":" << (money % 100) << "}";

        static std::vector<std::pair<uint32, char const*>> const kProfessions = {
            { SKILL_BLACKSMITHING, "Blacksmithing" },
            { SKILL_LEATHERWORKING, "Leatherworking" },
            { SKILL_ALCHEMY, "Alchemy" },
            { SKILL_HERBALISM, "Herbalism" },
            { SKILL_MINING, "Mining" },
            { SKILL_TAILORING, "Tailoring" },
            { SKILL_ENGINEERING, "Engineering" },
            { SKILL_ENCHANTING, "Enchanting" },
            { SKILL_SKINNING, "Skinning" },
            { SKILL_COOKING, "Cooking" },
            { SKILL_FIRST_AID, "First Aid" },
            { SKILL_FISHING, "Fishing" }
        };

        ss << ",\"professions\":[";
        bool firstProf = true;
        for (auto const& prof : kProfessions)
        {
            if (bot->HasSkill(prof.first))
            {
                if (!firstProf) ss << ",";
                ss << "{\"id\":" << prof.first
                   << ",\"name\":\"" << prof.second << "\""
                   << ",\"value\":" << static_cast<uint32>(bot->GetSkillValue(prof.first))
                   << ",\"max\":" << static_cast<uint32>(bot->GetPureMaxSkillValue(prof.first)) << "}";
                firstProf = false;
            }
        }
        ss << "]";

#if HAVE_TORTOISEBOTS
        if (PlayerbotAI* ai = GetVerifiedAi(bot))
        {
            ss << ",\"playerbot\":{\"strategies_combat\":[";
            bool firstCbt = true;
            for (std::string_view sv : ai->GetStrategies(BotState::BOT_STATE_COMBAT))
            {
                if (!firstCbt) ss << ",";
                ss << "\"" << EscapeJson(std::string(sv)) << "\"";
                firstCbt = false;
            }
            ss << "],\"strategies_non_combat\":[";
            bool firstNc = true;
            for (std::string_view sv : ai->GetStrategies(BotState::BOT_STATE_NON_COMBAT))
            {
                if (!firstNc) ss << ",";
                ss << "\"" << EscapeJson(std::string(sv)) << "\"";
                firstNc = false;
            }
            ss << "]}";
        }
#endif

        ss << "}";
        return ss.str();
    }
}
