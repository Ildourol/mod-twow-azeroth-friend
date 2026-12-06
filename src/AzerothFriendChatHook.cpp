#include "AzerothFriendChatHook.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "Chat/Chat.h"
#include "Group/Group.h"
#include "ObjectAccessor.h"
#include "Objects/Creature.h"
#include "Objects/Player.h"
#include "QuestDef.h"
#include "WorldSession.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace
{
    std::string ToLowerCopy(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    bool IsIgnoredChatTraffic(Player* from, std::string const& msgLower)
    {
        if (msgLower.empty() || msgLower[0] == '.' || msgLower[0] == '/')
            return true;
        if (msgLower.find("[af1]") != std::string::npos ||
            msgLower.find("[afbot") != std::string::npos ||
            msgLower.find("afui") != std::string::npos ||
            msgLower.find("mbot\t") != std::string::npos ||
            msgLower.find("aio\t") != std::string::npos ||
            msgLower.find("caps-") != std::string::npos ||
            msgLower.find("caps_") != std::string::npos ||
            msgLower.find("hello-aok") != std::string::npos)
            return true;
        std::string const speakerLower = ToLowerCopy(from->GetName());
        if (speakerLower.rfind("mbot", 0) == 0 || speakerLower.rfind("aio", 0) == 0)
            return true;
        return false;
    }

    bool IsBotCommandAck(std::string const& msgLower)
    {
        static char const* const kAcks[] = {
            "following", "staying", "attacking", "casting", "looting",
            "resting", "eating", "drinking", "ok", "ready", "aye"
        };
        for (char const* ack : kAcks)
        {
            if (msgLower.rfind(ack, 0) == 0)
                return true;
        }
        return false;
    }

    bool IsDuplicateChat(uint32 botGuid, std::string const& msg)
    {
        static std::mutex s_dedupMutex;
        static std::unordered_map<uint32, std::pair<std::string, std::chrono::steady_clock::time_point>> s_last;
        auto const now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(s_dedupMutex);
        auto it = s_last.find(botGuid);
        if (it != s_last.end() && it->second.first == msg &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.second).count() < 2000)
            return true;
        s_last[botGuid] = { msg, now };
        return false;
    }

    bool IsWordChar(char c)
    {
        unsigned char const uc = static_cast<unsigned char>(c);
        return std::isalnum(uc) != 0 || c == '_';
    }

    bool ContainsWholePhrase(std::string const& haystack, std::string const& needle)
    {
        if (needle.empty())
            return false;
        size_t pos = haystack.find(needle);
        while (pos != std::string::npos)
        {
            bool const leftOk = (pos == 0) || !IsWordChar(haystack[pos - 1]);
            size_t const endPos = pos + needle.size();
            bool const rightOk = (endPos >= haystack.size()) || !IsWordChar(haystack[endPos]);
            if (leftOk && rightOk)
                return true;
            pos = haystack.find(needle, pos + 1);
        }
        return false;
    }

    std::string TrimCopy(std::string const& s)
    {
        size_t const start = s.find_first_not_of(" \t\r\n");
        if (start == std::string::npos)
            return std::string();
        size_t const end = s.find_last_not_of(" \t\r\n");
        return s.substr(start, end - start + 1);
    }

    bool HasCommandIntent(std::string const& msgLower, std::string const& botNameLower)
    {
        if (!botNameLower.empty() && ContainsWholePhrase(msgLower, botNameLower))
            return true;
        static char const* const kCmds[] = {
            "come", "attack", "stop", "stay", "wait", "hold", "follow",
            "rest", "drink", "eat", "loot", "mount", "help", "run", "cast",
            "quest", "hunt", "heal", "buff", "go",
            "sell", "vendor", "buy", "repair", "grind", "kill", "target",
            "trade", "train", "learn", "talk", "turn in", "accept"
        };
        for (char const* kw : kCmds)
        {
            if (ContainsWholePhrase(msgLower, kw))
                return true;
        }
        return false;
    }

    struct ParsedNaturalCommand
    {
        std::string action;
        std::string arg;
        std::string targetCompanionLower;
        bool targetAll = false;
    };

    bool StartsWithInsensitive(std::string const& sLower, char const* prefix)
    {
        std::string const p(prefix);
        return sLower.size() >= p.size() && sLower.compare(0, p.size(), p) == 0;
    }

    bool TryParseOwnerNaturalChatCommand(
        std::string const& rawMsg,
        std::vector<std::string> const& ownedBotNamesLower,
        ParsedNaturalCommand& outCmd)
    {
        outCmd = ParsedNaturalCommand{};
        std::string work = TrimCopy(rawMsg);
        if (work.empty())
            return false;
        if (work.back() == '?')
            return false;

        while (!work.empty() && (work.back() == '.' || work.back() == '!'))
            work = TrimCopy(work.substr(0, work.size() - 1));
        if (work.empty())
            return false;

        std::string lower = ToLowerCopy(work);
        if (StartsWithInsensitive(lower, "hey, "))
        {
            work = TrimCopy(work.substr(5));
            lower = ToLowerCopy(work);
        }
        else if (StartsWithInsensitive(lower, "hey "))
        {
            work = TrimCopy(work.substr(4));
            lower = ToLowerCopy(work);
        }

        if (!work.empty() && work.front() == '@')
        {
            work = TrimCopy(work.substr(1));
            lower = ToLowerCopy(work);
        }

        auto stripAddressPrefix = [&](std::string const& tokenLower) -> bool {
            if (lower.size() <= tokenLower.size())
                return false;
            if (lower.compare(0, tokenLower.size(), tokenLower) != 0)
                return false;
            char const next = lower[tokenLower.size()];
            if (next != ',' && next != ':' && !std::isspace(static_cast<unsigned char>(next)))
                return false;
            size_t restPos = tokenLower.size();
            while (restPos < work.size() &&
                   (work[restPos] == ',' || work[restPos] == ':' || std::isspace(static_cast<unsigned char>(work[restPos]))))
            {
                ++restPos;
            }
            if (restPos >= work.size())
                return false;
            work = TrimCopy(work.substr(restPos));
            lower = ToLowerCopy(work);
            return true;
        };

        bool explicitlyAddressed = false;
        for (char const* allTok : { "all", "everyone", "team", "party" })
        {
            if (stripAddressPrefix(allTok))
            {
                outCmd.targetAll = true;
                explicitlyAddressed = true;
                break;
            }
        }
        if (!explicitlyAddressed)
        {
            for (std::string const& botNameLower : ownedBotNamesLower)
            {
                if (!botNameLower.empty() && stripAddressPrefix(botNameLower))
                {
                    outCmd.targetCompanionLower = botNameLower;
                    explicitlyAddressed = true;
                    break;
                }
            }
        }

        if (StartsWithInsensitive(lower, "please "))
        {
            work = TrimCopy(work.substr(7));
            lower = ToLowerCopy(work);
        }

        auto normalizeNpcTarget = [](std::string target) -> std::string {
            std::string const t = TrimCopy(target);
            std::string const tl = ToLowerCopy(t);
            if (tl.empty() || tl == "target" || tl == "selected" || tl == "npc" ||
                tl == "my target" || tl == "selected npc" || tl == "this npc" ||
                tl == "him" || tl == "her" || tl == "them")
                return std::string();
            return t;
        };

        auto isDigitsOnly = [](std::string const& s) -> bool {
            if (s.empty())
                return false;
            return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
        };

        // 1. Talk to friendly NPC
        if (explicitlyAddressed && lower == "talk")
        {
            outCmd.action = "talk_to";
            outCmd.arg.clear();
            return true;
        }
        for (char const* talkExact : { "talk to", "talk with", "speak to", "speak with" })
        {
            if (lower == talkExact)
            {
                outCmd.action = "talk_to";
                outCmd.arg.clear();
                return true;
            }
        }
        for (char const* talkPrefix : { "talk to ", "talk with ", "speak to ", "speak with ", "greet " })
        {
            if (StartsWithInsensitive(lower, talkPrefix))
            {
                std::string const rest = work.substr(std::string(talkPrefix).size());
                outCmd.action = "talk_to";
                outCmd.arg = normalizeNpcTarget(rest);
                return true;
            }
        }

        // 2. Accept all quests
        for (char const* acceptAllExact : {
                 "accept all quests", "accept quests",
                 "take all quests", "pick up all quests",
                 "pickup all quests", "grab all quests" })
        {
            if (lower == acceptAllExact)
            {
                outCmd.action = "accept_all_quests";
                outCmd.arg.clear();
                return true;
            }
        }

        // 3. Accept single quest (selected NPC, quest ID, quest link, or quest title)
        for (char const* acceptExact : { "accept quest", "take quest", "pick up quest", "pickup quest", "grab quest" })
        {
            if (lower == acceptExact)
            {
                outCmd.action = "accept_quest";
                outCmd.arg.clear();
                return true;
            }
        }
        for (char const* acceptPrefix : { "accept quest ", "take quest ", "pick up quest ", "pickup quest ", "grab quest " })
        {
            if (StartsWithInsensitive(lower, acceptPrefix))
            {
                std::string rest = TrimCopy(work.substr(std::string(acceptPrefix).size()));
                std::string const restLower = ToLowerCopy(rest);
                if (restLower == "from target" || restLower == "from selected" ||
                    restLower == "from npc" || restLower == "from my target")
                    rest.clear();
                outCmd.action = "accept_quest";
                outCmd.arg = rest;
                return true;
            }
        }
        if (StartsWithInsensitive(lower, "accept "))
        {
            std::string const rest = TrimCopy(work.substr(7));
            if (rest.find("|Hquest:") != std::string::npos ||
                (rest.size() >= 2 && rest[0] == '#' && std::isdigit(static_cast<unsigned char>(rest[1])) != 0))
            {
                outCmd.action = "accept_quest";
                outCmd.arg = rest;
                return true;
            }
        }

        // 4. Exact-match owner combat, movement, trade (initiate/cancel only), grind, recovery, and utility orders.
        struct ExactActionMapping
        {
            char const* phrase;
            char const* action;
            bool requireExplicitAddress;
        };
        static ExactActionMapping const kExactMappings[] = {
            // Attack & combat
            { "attack",           "attack_my_target", false },
            { "attack my target", "attack_my_target", false },
            { "attack target",    "attack_my_target", false },
            { "attack selected",  "attack_my_target", false },
            { "kill my target",   "attack_my_target", false },
            { "kill target",      "attack_my_target", false },
            { "kill selected",    "attack_my_target", false },
            { "focus skull",      "focus_skull",      false },
            { "attack skull",     "focus_skull",      false },
            { "stop combat",      "stop_combat",      false },
            { "stop attacking",   "stop_combat",      false },
            { "cease fire",       "stop_combat",      false },
            { "stand down",       "stop_combat",      false },
            { "pull",             "pull",             false },
            { "pull target",      "pull",             false },
            { "pull my target",   "pull",             false },
            { "pull back",        "pull_back",        false },
            { "pullback",         "pull_back",        false },
            { "end pull",         "end_pull",         false },
            { "cancel pull",      "end_pull",         false },
            { "stop pull",        "end_pull",         false },
            { "engage",           "engage",           false },
            { "interrupt",        "interrupt",        false },
            { "flee",             "flee",             false },
            { "run away",         "flee",             false },
            { "retreat",          "flee",             false },

            // Grind / hunt
            { "grind",            "grind",            false },
            { "grind here",       "grind",            false },
            { "grind nearby",     "grind_nearby",     false },
            { "start grinding",   "grind",            false },
            { "hunt",             "grind",            false },
            { "hunt nearby",      "grind_nearby",     false },
            { "start hunting",    "grind",            false },
            { "hunt status",      "hunt_status",      false },
            { "grind status",     "hunt_status",      false },
            { "stop grinding",    "hunt_cancel",      false },
            { "stop hunting",     "hunt_cancel",      false },
            { "cancel grind",     "hunt_cancel",      false },
            { "cancel hunt",      "hunt_cancel",      false },
            { "end hunt",         "hunt_cancel",      false },
            { "stop hunt",        "hunt_cancel",      false },

            // Trade (explicitly owner-authorized initiate / cancel only; never auto-transfer or auto-accept)
            { "trade",            "trade_start",      false },
            { "trade me",         "trade_start",      false },
            { "trade with me",    "trade_start",      false },
            { "open trade",       "trade_start",      false },
            { "start trade",      "trade_start",      false },
            { "cancel trade",     "trade_cancel",     false },
            { "close trade",      "trade_cancel",     false },
            { "stop trade",       "trade_cancel",     false },

            // Movement & posture
            { "follow",           "follow",           false },
            { "follow me",        "follow",           false },
            { "stay",             "stay",             false },
            { "stay here",        "stay",             false },
            { "hold",             "stay",             false },
            { "hold position",    "stay",             false },
            { "wait here",        "stay",             false },
            { "stop",             "stop",             false },
            { "halt",             "stop",             false },
            { "come",             "come",             false },
            { "come here",        "come",             false },
            { "come to me",       "come",             false },
            { "guard",            "guard",            false },
            { "guard here",       "guard",            false },
            { "free",             "free",             false },
            { "move freely",      "free",             false },
            { "mount",            "mount",            false },
            { "mount up",         "mount",            false },
            { "dismount",         "dismount",         false },

            // Recovery, buffs, and utility
            { "rest",             "eat_drink",        false },
            { "eat and drink",    "eat_drink",        false },
            { "eat/drink",        "eat_drink",        false },
            { "eat",              "food",             false },
            { "eat food",         "food",             false },
            { "drink",            "drink",            false },
            { "drink water",      "drink",            false },
            { "buff",             "rebuff",           false },
            { "rebuff",           "rebuff",           false },
            { "buff up",          "rebuff",           false },
            { "ready check",      "ready",            false },
            { "ready",            "ready",            true  },
            { "release",          "release",          false },
            { "release spirit",   "release",          false },
            { "revive",           "revive",           false },
            { "corpse run",       "revive",           false },
            { "run to corpse",    "revive",           false },
            { "repair",           "repair",           false },
            { "repair gear",      "repair",           false },
            { "sell junk",        "sell",             false },
            { "sell",             "sell",             true  },
        };

        for (auto const& mapping : kExactMappings)
        {
            if (mapping.requireExplicitAddress && !explicitlyAddressed)
                continue;
            if (lower == mapping.phrase)
            {
                outCmd.action = mapping.action;
                outCmd.arg.clear();
                return true;
            }
        }

        // 5. Attack with explicit GUID or named target
        for (char const* atkPrefix : { "attack ", "kill " })
        {
            if (StartsWithInsensitive(lower, atkPrefix))
            {
                std::string rest = TrimCopy(work.substr(std::string(atkPrefix).size()));
                std::string const restLower = ToLowerCopy(rest);
                if (restLower == "my target" || restLower == "target" || restLower == "selected")
                {
                    outCmd.action = "attack_my_target";
                    outCmd.arg.clear();
                    return true;
                }
                if (!rest.empty() && rest[0] == '#')
                    rest = TrimCopy(rest.substr(1));
                if (isDigitsOnly(rest))
                {
                    outCmd.action = "attack";
                    outCmd.arg = rest;
                    return true;
                }
                if (!rest.empty())
                {
                    outCmd.action = "attack_by_name";
                    outCmd.arg = rest;
                    return true;
                }
            }
        }

        // 6. Grind / hunt with creature target name
        for (char const* grindPrefix : { "grind ", "hunt " })
        {
            if (StartsWithInsensitive(lower, grindPrefix))
            {
                std::string rest = TrimCopy(work.substr(std::string(grindPrefix).size()));
                std::string const restLower = ToLowerCopy(rest);
                if (restLower == "here" || restLower == "nearby" || restLower == "mobs" || restLower == "around here")
                {
                    outCmd.action = (restLower == "nearby") ? "grind_nearby" : "grind";
                    outCmd.arg.clear();
                    return true;
                }
                if (!rest.empty())
                {
                    outCmd.action = "grind";
                    outCmd.arg = "{\"target\":\"" + AzerothFriendShared::EscapeJsonString(rest) + "\"}";
                    return true;
                }
            }
        }

        return false;
    }

    bool IsDuplicateOwnerNaturalCommand(uint32 ownerGuid, std::string const& key)
    {
        static std::mutex s_cmdDedupMutex;
        static std::unordered_map<uint32, std::pair<std::string, std::chrono::steady_clock::time_point>> s_lastOwnerCmd;
        auto const now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(s_cmdDedupMutex);
        auto it = s_lastOwnerCmd.find(ownerGuid);
        if (it != s_lastOwnerCmd.end() && it->second.first == key &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.second).count() < 1500)
            return true;
        s_lastOwnerCmd[ownerGuid] = { key, now };
        return false;
    }

    bool TryHandleOwnerNaturalChatCommand(Player* from, std::string const& channel, std::string const& msg, bool requireProximity)
    {
        if (!from || !from->IsInWorld())
            return false;
        if (channel != "say" && channel != "whisper" && channel != "party" && channel != "raid")
            return false;

        WorldSession* session = from->GetSession();
        if (!session || session->IsHeadless() || !session->HasNetworkTransport())
            return false;

        std::vector<AzerothFriendBotAdapter::OwnedBotSummary> const ownedSummaries = AzerothFriendBotAdapter::ListOwnedBots(from);
        if (ownedSummaries.empty())
            return false;

        std::vector<std::string> ownedNamesLower;
        ownedNamesLower.reserve(ownedSummaries.size());
        for (auto const& summary : ownedSummaries)
            ownedNamesLower.push_back(ToLowerCopy(summary.name));

        ParsedNaturalCommand parsed;
        if (!TryParseOwnerNaturalChatCommand(msg, ownedNamesLower, parsed))
            return false;

        std::string const dedupKey = parsed.action + "|" + parsed.arg + "|" + parsed.targetCompanionLower + "|" + (parsed.targetAll ? "1" : "0");
        if (IsDuplicateOwnerNaturalCommand(from->GetObjectGuid().GetCounter(), dedupKey))
            return true;

        auto notifyOwner = [&](std::string const& text) {
            ChatHandler(session).SendSysMessage(text.c_str());
        };

        if ((parsed.action == "trade_start" || parsed.action == "trade_cancel") && parsed.targetAll)
        {
            notifyOwner("Azeroth Friend: Address a single companion to trade (e.g. '<Name>, trade').");
            return true;
        }

        if (parsed.action == "attack_by_name")
        {
            Unit* selectedUnit = from->GetSelectedUnit();
            std::string const targetLower = ToLowerCopy(parsed.arg);
            if (selectedUnit && selectedUnit->IsAlive() && !from->IsFriendlyTo(selectedUnit) &&
                ToLowerCopy(selectedUnit->GetName()).find(targetLower) != std::string::npos)
            {
                parsed.action = "attack_my_target";
                parsed.arg.clear();
            }
            else
            {
                notifyOwner("Azeroth Friend: Select the enemy you want attacked (or say 'attack' / 'attack #<guid>').");
                return true;
            }
        }

        std::vector<Player*> allOwned;
        std::vector<Player*> inRangeOwned;
        for (auto const& summary : ownedSummaries)
        {
            Player* bot = sObjectAccessor.FindPlayer(summary.guid);
            if (!bot || bot == from || !bot->IsInWorld())
                continue;
            allOwned.push_back(bot);
            if (!requireProximity || bot->IsWithinDistInMap(from, sAzerothFriendConfig->scanRadius))
                inRangeOwned.push_back(bot);
        }

        std::vector<Player*> selectedBots;
        if (parsed.targetAll)
        {
            selectedBots = inRangeOwned;
            if (selectedBots.empty())
            {
                notifyOwner("Azeroth Friend: No owned companions in range.");
                return true;
            }
        }
        else if (!parsed.targetCompanionLower.empty())
        {
            Player* matched = nullptr;
            bool outOfRange = false;
            for (Player* bot : allOwned)
            {
                if (ToLowerCopy(bot->GetName()) == parsed.targetCompanionLower)
                {
                    if (requireProximity && !bot->IsWithinDistInMap(from, sAzerothFriendConfig->scanRadius))
                        outOfRange = true;
                    else
                        matched = bot;
                    break;
                }
            }
            if (outOfRange)
            {
                notifyOwner("Azeroth Friend: Addressed companion is out of say range.");
                return true;
            }
            if (!matched)
            {
                notifyOwner("Azeroth Friend: Addressed companion is unavailable.");
                return true;
            }
            selectedBots.push_back(matched);
        }
        else
        {
            Unit* selectedUnit = from->GetSelectedUnit();
            Player* selectedPlayer = selectedUnit ? selectedUnit->ToPlayer() : nullptr;
            Player* selectedOwned = nullptr;
            bool selectedOutOfRange = false;
            if (selectedPlayer)
            {
                for (Player* bot : allOwned)
                {
                    if (bot == selectedPlayer)
                    {
                        if (requireProximity && !bot->IsWithinDistInMap(from, sAzerothFriendConfig->scanRadius))
                            selectedOutOfRange = true;
                        else
                            selectedOwned = bot;
                        break;
                    }
                }
            }

            if (selectedOutOfRange)
            {
                notifyOwner("Azeroth Friend: Selected companion is out of say range.");
                return true;
            }
            if (selectedOwned)
            {
                selectedBots.push_back(selectedOwned);
            }
            else if (inRangeOwned.size() == 1)
            {
                selectedBots.push_back(inRangeOwned[0]);
            }
            else if (inRangeOwned.empty())
            {
                notifyOwner("Azeroth Friend: No owned companions in range.");
                return true;
            }
            else
            {
                notifyOwner("Azeroth Friend: Multiple companions active; address one by name (e.g. '<Name>, ...'), target them, or use 'all, ...'.");
                return true;
            }
        }

        for (Player* bot : selectedBots)
        {
            uint32 const botGuid = bot->GetObjectGuid().GetCounter();
            if (sAFDispatcher)
                sAFDispatcher->InterruptBotPlan(botGuid, "owner chat command", false);

            std::string resultMessage;
            bool const ok = AzerothFriendBotAdapter::ExecuteBotAction(from, bot, parsed.action, parsed.arg, resultMessage);
            if (resultMessage.empty())
                resultMessage = ok ? (parsed.action + " completed.") : (parsed.action + " failed.");
            if (sAFLiveState)
                sAFLiveState->AppendMemoryEntry(botGuid, "command", from->GetName(), msg + " -> " + resultMessage);
            if (sAFNativeProvider)
                sAFNativeProvider->NotifyChatHeard(botGuid, channel, from->GetName(), msg, true);
            ChatHandler(session).PSendSysMessage("Azeroth Friend [%s]: %s", bot->GetName(), resultMessage.c_str());
        }

        return true;
    }

    void HandleObservedChat(Player* from, std::string const& channel, char const* rawMsg, bool requireProximity)
    {
        if (!from || !from->IsInWorld() || !rawMsg || !sAzerothFriendConfig->enable)
            return;

        std::string const msg(rawMsg);
        std::string const msgLower = ToLowerCopy(msg);
        if (IsIgnoredChatTraffic(from, msgLower))
            return;

        bool const fromIsBot = from->GetSession() && from->GetSession()->IsHeadless();
        if (fromIsBot && (!sAzerothFriendConfig->hearOtherBots || IsBotCommandAck(msgLower)))
            return;

        if (!fromIsBot && TryHandleOwnerNaturalChatCommand(from, channel, msg, requireProximity))
            return;

        std::vector<Player*> targets;
        if (!fromIsBot)
        {
            for (auto const& summary : AzerothFriendBotAdapter::ListOwnedBots(from))
            {
                if (Player* bot = sObjectAccessor.FindPlayer(summary.guid))
                    targets.push_back(bot);
            }
        }
        else if (sAFLiveState)
        {
            for (auto const& rec : sAFLiveState->GetControlledBots())
            {
                if (!rec.enabled)
                    continue;
                if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.botGuid)))
                    targets.push_back(bot);
            }
        }

        for (Player* bot : targets)
        {
            if (!bot || bot == from || !bot->IsInWorld())
                continue;
            if (requireProximity && !bot->IsWithinDistInMap(from, sAzerothFriendConfig->scanRadius))
                continue;
            uint32 const botGuid = bot->GetObjectGuid().GetCounter();
            if (IsDuplicateChat(botGuid, msg))
                continue;

            if (AzerothFriendBotController::IsBotClaimed(bot))
                continue;

            bool const isCommand = !fromIsBot && HasCommandIntent(msgLower, ToLowerCopy(bot->GetName()));

            if (isCommand && sAFDispatcher)
                sAFDispatcher->InterruptBotPlan(botGuid, "owner chat command", false);

            if (sAFLiveState)
                sAFLiveState->AppendMemoryEntry(botGuid, isCommand ? "command" : "talk", from->GetName(), msg);

            if (sAFNativeProvider)
                sAFNativeProvider->NotifyChatHeard(botGuid, channel, from->GetName(), msg, isCommand);

            std::ostringstream payload;
            payload << "{\"channel\":\"" << AzerothFriendShared::EscapeJsonString(channel)
                    << "\",\"text\":\"" << AzerothFriendShared::EscapeJsonString(msg) << "\"}";
            AzerothFriendShared::QueueEvent(
                botGuid,
                isCommand ? "player_command" : "dialogue_heard",
                isCommand ? 1 : 2,
                from->GetObjectGuid().GetCounter(),
                from->GetName(),
                payload.str());
        }
    }
}

void AzerothFriendPlayerScript::OnLogin(Player* player)
{
    if (!player)
        return;

    if (WorldSession* session = player->GetSession())
    {
        if (!session->IsHeadless())
            AzerothFriendBotQueue::PurgeForGuid(player->GetObjectGuid());
    }
}

void AzerothFriendPlayerScript::OnLogout(Player* player)
{
    if (!player)
        return;

    AzerothFriendProfessions::ClearBot(player->GetObjectGuid().GetCounter());
    AzerothFriendHunt::ClearBot(player->GetObjectGuid().GetCounter());
    AzerothFriendNavHops::ClearBot(player->GetObjectGuid().GetCounter());
    AzerothFriendBotQueue::PurgeForGuid(player->GetObjectGuid());
}

void AzerothFriendPlayerScript::OnBeforeSendChatMessage(Player* player, uint32& type, uint32& language, std::string& msg)
{
    (void)language;
    if (!player || msg.empty() || !sAzerothFriendConfig->enable)
        return;
    if (type == CHAT_MSG_PARTY)
        HandleObservedChat(player, "party", msg.c_str(), false);
    else if (type == CHAT_MSG_RAID || type == CHAT_MSG_RAID_LEADER)
        HandleObservedChat(player, "raid", msg.c_str(), false);
}

void AzerothFriendPlayerScript::OnChatSay(Player* from, float /*range*/, char const* msg)
{
    HandleObservedChat(from, "say", msg, true);
}

void AzerothFriendPlayerScript::OnChatYell(Player* from, float /*range*/, char const* msg)
{
    HandleObservedChat(from, "yell", msg, true);
}

void AzerothFriendPlayerScript::OnChatWhisper(Player* from, char const* msg)
{
    HandleObservedChat(from, "whisper", msg, false);
}

void AzerothFriendPlayerScript::OnChatGuild(Player* from, char const* msg)
{
    HandleObservedChat(from, "guild", msg, false);
}

void AzerothFriendPlayerScript::OnChatChannel(Player* from, char const* /*channel*/, char const* msg)
{
    HandleObservedChat(from, "channel", msg, false);
}

void AzerothFriendPlayerScript::OnPlayerJustDied(Player* player)
{
    if (!player || !sAzerothFriendConfig->enable)
        return;

    if (sAzerothFriendConfig->IsBotControlled(player->GetName()))
    {
        AzerothFriendShared::QueueEvent(
            player->GetObjectGuid().GetCounter(),
            "bot_died",
            1,
            0,
            player->GetName(),
            "{}");
    }
}

void AzerothFriendPlayerScript::OnCreatureKill(Player* killer, Creature* killed)
{
    if (!killer || !killed || !sAzerothFriendConfig->enable)
        return;

    if (sAzerothFriendConfig->IsBotControlled(killer->GetName()))
    {
        std::ostringstream oss;
        oss << "{\"entry\":" << killed->GetEntry() << ",\"name\":\"" << AzerothFriendShared::EscapeJsonString(killed->GetName()) << "\"}";
        AzerothFriendShared::QueueEvent(
            killer->GetObjectGuid().GetCounter(),
            "creature_kill",
            3,
            killed->GetObjectGuid().GetCounter(),
            killed->GetName(),
            oss.str());
    }
}

void AzerothFriendPlayerScript::OnPlayerCompleteQuest(Player* player, Quest const* quest)
{
    if (!player || !quest || !sAzerothFriendConfig->enable)
        return;

    if (sAzerothFriendConfig->IsBotControlled(player->GetName()))
    {
        std::ostringstream oss;
        oss << "{\"quest_id\":" << quest->GetQuestId() << "}";
        AzerothFriendShared::QueueEvent(
            player->GetObjectGuid().GetCounter(),
            "quest_complete",
            2,
            0,
            player->GetName(),
            oss.str());
    }
}

void AzerothFriendPlayerScript::OnLevelChanged(Player* player, uint8 oldLevel)
{
    if (!player || !sAzerothFriendConfig->enable)
        return;

    if (sAzerothFriendConfig->IsBotControlled(player->GetName()))
    {
        std::ostringstream oss;
        oss << "{\"old_level\":" << static_cast<uint32>(oldLevel) << ",\"new_level\":" << static_cast<uint32>(player->GetLevel()) << "}";
        AzerothFriendShared::QueueEvent(
            player->GetObjectGuid().GetCounter(),
            "level_up",
            2,
            0,
            player->GetName(),
            oss.str());
    }
}
