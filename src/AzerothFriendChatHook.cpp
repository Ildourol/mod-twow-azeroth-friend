#include "AzerothFriendChatHook.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendBrainPersistence.h"
#include "AzerothFriendCommand.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendPartyOrders.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "Chat/Chat.h"
#include "Group/Group.h"
#include "ObjectAccessor.h"
#include "Objects/Creature.h"
#include "Objects/Player.h"
#include "QuestDef.h"
#include "World.h"
#include "WorldSession.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace
{
    struct PendingPartyChat
    {
        uint32 senderGuid = 0;
        std::string message;
    };

    // Core calls OnBeforeSendChatMessage for every packet type but invokes
    // OnChatWhisper for both whisper and party packets. Remember the party
    // packet from the preceding pre-send hook so party chat is handled once,
    // with its real channel, instead of twice (party then whisper).
    thread_local PendingPartyChat g_pendingPartyChat;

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

    bool IsDuplicateChat(uint32 botGuid, std::string const& msg, uint32 windowMs = 2000)
    {
        static std::mutex s_dedupMutex;
        static std::unordered_map<uint32, std::pair<std::string, std::chrono::steady_clock::time_point>> s_last;
        auto const now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(s_dedupMutex);
        auto it = s_last.find(botGuid);
        if (it != s_last.end() && it->second.first == msg &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.second).count() < windowMs)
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
        std::string const trimmedLower = TrimCopy(msgLower);
        for (char const* roleTag : { "@all", "@tank", "@tanks", "@heal", "@heals", "@healer", "@healers", "@dps", "@melee", "@ranged" })
        {
            if (ContainsWholePhrase(trimmedLower, roleTag))
                return true;
        }
        if (trimmedLower.size() >= 2 &&
            (trimmedLower[0] == '+' || trimmedLower[0] == '-' || trimmedLower[0] == '~') &&
            std::isalpha(static_cast<unsigned char>(trimmedLower[1])) != 0)
            return true;
        for (char const* addrPrefix : {
                 "all,", "all:", "all of you", "you all", "you guys", "both of you",
                 "everyone,", "everyone:", "everybody,", "everybody:",
                 "team,", "team:", "party,", "party:", "squad,", "squad:",
                 "group,", "group:", "raid,", "raid:",
                 "tank,", "tank:", "tanks,", "tanks:",
                 "heal,", "heal:", "healer,", "healer:", "healers,", "healers:",
                 "dps,", "dps:", "melee,", "melee:", "ranged,", "ranged:" })
        {
            if (trimmedLower.compare(0, std::string(addrPrefix).size(), addrPrefix) == 0)
                return true;
        }
        static char const* const kCmds[] = {
            // Combat
            "come", "return", "back to me", "attack", "stop", "stay", "wait", "hold", "follow",
            "rest", "drink", "eat", "loot", "mount", "dismount", "help", "run", "cast",
            "quest", "quests", "questing", "hunt", "hunting", "heal", "buff", "rebuff", "go", "pull", "pullback",
            "flee", "retreat", "runaway", "assist", "engage", "charge", "focus", "defend", "fight",
            "halt", "chill", "cancel", "clear", "interrupt", "kick", "counterspell", "pummel", "taunt", "aggro", "burn",
            "aoe", "cc", "sheep", "polymorph", "sap", "trap", "kite", "threat", "boost",
            "rti", "skull", "cross", "square", "moon", "triangle", "diamond", "star", "circle",
            // Movement & Stances
            "guard", "free", "wander", "roam", "patrol", "explore", "rpg", "freeze",
            "formation", "stance", "behind", "turnback",
            "disperse", "spread", "move", "walk", "step", "travel", "summon",
            // Support & Upkeep & Professions
            "revive", "release", "rez", "res", "resurrect", "dispel", "cleanse", "cure", "decurse",
            "recover", "campfire", "cook", "fish", "fishing", "craft", "crafting", "gather", "mine", "herb", "skin",
            "potion", "potions", "elixir", "healthstone", "mana", "conserve", "totem", "totems",
            "blessing", "aura", "aspect", "curse", "poison", "ready", "status", "stats", "who",
            "attackers", "target", "passive", "strategy", "strategies",
            // Inventory, Quests & Party
            "sell", "vendor", "buy", "buyback", "repair", "gear", "armor", "grind", "grinding", "farm", "farming", "kill", "junk", "trash",
            "trade", "train", "trainer", "learn", "talents", "spec", "respec", "talk", "interact", "turn in", "turnin",
            "complete", "accept", "share", "clean", "equip", "unequip", "put on", "wear", "take off", "autogear", "open",
            "bags", "inventory", "items", "mail", "mailbox", "bank", "hearth", "hearthstone",
            "home", "bind", "taxi", "fly", "flight", "invite", "leave", "dismiss", "leader",
            "speak", "greet", "drop", "tank", "healer", "dps", "melee", "ranged", "role", "pet"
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
        bool hasRoleSelector = false;
        AzerothFriendPartyOrders::TargetSelector roleSelector = AzerothFriendPartyOrders::TargetSelector::All;
    };

    bool StartsWithInsensitive(std::string const& sLower, char const* prefix)
    {
        std::string const p(prefix);
        return sLower.size() >= p.size() && sLower.compare(0, p.size(), p) == 0;
    }

    bool IsSafeStrategySpec(std::string const& spec)
    {
        if (spec.empty() || spec.size() > 64)
            return false;
        for (unsigned char ch : spec)
        {
            if (std::isalnum(ch) || ch == '_' || ch == ' ' || ch == '+' || ch == '-' || ch == ',' || ch == '~')
                continue;
            return false;
        }
        return true;
    }

    std::string NormalizeRtiMark(std::string const& tokenLower)
    {
        if (tokenLower == "star" || tokenLower == "circle" || tokenLower == "diamond" ||
            tokenLower == "triangle" || tokenLower == "moon" || tokenLower == "square" ||
            tokenLower == "cross" || tokenLower == "skull")
            return tokenLower;
        if (tokenLower == "none" || tokenLower == "clear")
            return "none";
        return "";
    }

    std::string NormalizeFormationName(std::string const& tokenLower)
    {
        if (tokenLower == "ranged")
            return "far";
        if (tokenLower == "near" || tokenLower == "queue" || tokenLower == "chaos" ||
            tokenLower == "circle" || tokenLower == "line" || tokenLower == "shield" ||
            tokenLower == "arrow" || tokenLower == "melee" || tokenLower == "far" ||
            tokenLower == "default" || tokenLower == "reset")
            return tokenLower;
        return "";
    }

    std::string NormalizeStanceName(std::string const& tokenLower)
    {
        if (tokenLower == "turn")
            return "turnback";
        if (tokenLower == "near" || tokenLower == "tank" || tokenLower == "turnback" || tokenLower == "behind")
            return tokenLower;
        return "";
    }

    std::string ParseToggleModeWord(std::string const& tokenLower)
    {
        if (tokenLower == "on" || tokenLower == "enable" || tokenLower == "enabled" ||
            tokenLower == "start" || tokenLower == "true" || tokenLower == "1")
            return "on";
        if (tokenLower == "off" || tokenLower == "disable" || tokenLower == "disabled" ||
            tokenLower == "stop" || tokenLower == "false" || tokenLower == "0" || tokenLower == "no")
            return "off";
        if (tokenLower == "toggle")
            return "toggle";
        return "";
    }

    int GetRtiIconIndex(std::string const& markLower)
    {
        if (markLower == "star") return 0;
        if (markLower == "circle") return 1;
        if (markLower == "diamond") return 2;
        if (markLower == "triangle") return 3;
        if (markLower == "moon") return 4;
        if (markLower == "square") return 5;
        if (markLower == "cross") return 6;
        if (markLower == "skull") return 7;
        return -1;
    }

    std::string CleanNaturalTarget(std::string const& target)
    {
        std::string out = TrimCopy(target);
        auto stripTrailingPunct = [&]() {
            while (!out.empty() &&
                   (out.back() == '.' || out.back() == '!' || out.back() == ',' ||
                    out.back() == ';' || out.back() == ':'))
            {
                out = TrimCopy(out.substr(0, out.size() - 1));
            }
        };
        stripTrailingPunct();
        for (int pass = 0; pass < 2; ++pass)
        {
            std::string const lower = ToLowerCopy(out);
            bool stripped = false;
            for (char const* article : { "the ", "a ", "an ", "some " })
            {
                if (StartsWithInsensitive(lower, article))
                {
                    out = TrimCopy(out.substr(std::string(article).size()));
                    stripped = true;
                    break;
                }
            }
            if (!stripped)
                break;
        }
        stripTrailingPunct();
        return out;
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
        if (lower.find("goal:") != std::string::npos)
            return false;

        for (char const* greeting : {
                 "hey, ", "hey ", "hi, ", "hi ", "hello, ", "hello ",
                 "alright, ", "alright ", "ok, ", "ok ", "okay, ", "okay ",
                 "yo, ", "yo ", "guys, ", "folks, ", "friends, " })
        {
            if (StartsWithInsensitive(lower, greeting))
            {
                work = TrimCopy(work.substr(std::string(greeting).size()));
                lower = ToLowerCopy(work);
                break;
            }
        }

        bool const hadAtPrefix = (!work.empty() && work.front() == '@');
        if (hadAtPrefix)
        {
            work = TrimCopy(work.substr(1));
            lower = ToLowerCopy(work);
        }

        auto stripAddressPrefix = [&](std::string const& tokenLower, bool requirePunct) -> bool {
            if (lower.size() <= tokenLower.size())
                return false;
            if (lower.compare(0, tokenLower.size(), tokenLower) != 0)
                return false;
            char const next = lower[tokenLower.size()];
            if (requirePunct)
            {
                if (next != ',' && next != ':')
                    return false;
            }
            else if (next != ',' && next != ':' && !std::isspace(static_cast<unsigned char>(next)))
            {
                return false;
            }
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
        if (hadAtPrefix)
        {
            for (char const* roleTok : { "tank", "tanks", "heal", "heals", "healer", "healers", "dps", "melee", "ranged" })
            {
                if (stripAddressPrefix(roleTok, false))
                {
                    AzerothFriendPartyOrders::TargetSelector sel = AzerothFriendPartyOrders::TargetSelector::All;
                    if (AzerothFriendPartyOrders::ParseTargetSelector(std::string("@") + roleTok, sel))
                    {
                        outCmd.hasRoleSelector = true;
                        outCmd.roleSelector = sel;
                        explicitlyAddressed = true;
                    }
                    break;
                }
            }
        }
        if (!explicitlyAddressed)
        {
            for (char const* roleTok : { "tank", "tanks", "heal", "heals", "healer", "healers", "dps", "melee", "ranged" })
            {
                if (stripAddressPrefix(roleTok, true))
                {
                    AzerothFriendPartyOrders::TargetSelector sel = AzerothFriendPartyOrders::TargetSelector::All;
                    if (AzerothFriendPartyOrders::ParseTargetSelector(std::string("@") + roleTok, sel))
                    {
                        outCmd.hasRoleSelector = true;
                        outCmd.roleSelector = sel;
                        explicitlyAddressed = true;
                    }
                    break;
                }
            }
        }
        if (!explicitlyAddressed)
        {
            for (char const* allTok : {
                     "all of you", "you all", "you guys", "both of you",
                     "everybody", "everyone", "companions", "bots",
                     "team", "party", "squad", "group", "raid", "all" })
            {
                if (stripAddressPrefix(allTok, false))
                {
                    outCmd.targetAll = true;
                    explicitlyAddressed = true;
                    break;
                }
            }
        }
        if (!explicitlyAddressed)
        {
            for (std::string const& botNameLower : ownedBotNamesLower)
            {
                if (!botNameLower.empty() && stripAddressPrefix(botNameLower, false))
                {
                    outCmd.targetCompanionLower = botNameLower;
                    explicitlyAddressed = true;
                    break;
                }
            }
        }

        auto isGoActionVerb = [](std::string const& tailLower) -> bool {
            static char const* const kGoVerbs[] = {
                "attack", "kill", "hit", "fight", "focus", "assist", "help", "burn", "charge",
                "pull", "pullback", "engage", "interrupt", "kick", "counterspell", "taunt",
                "grind", "hunt", "loot", "gather", "mine", "herb", "skin", "fish", "craft",
                "talk", "speak", "greet", "interact", "accept", "turn", "complete", "hand",
                "take", "pick", "pickup", "grab", "share", "clean", "clear",
                "follow", "stay", "hold", "wait", "come", "guard", "free", "wander", "roam",
                "patrol", "explore", "scout", "move", "walk",
                "mount", "dismount", "flee", "retreat", "runaway", "spread", "disperse",
                "rest", "recover", "sit", "eat", "drink", "buff", "rebuff", "heal", "cure", "dispel", "cleanse", "decurse",
                "revive", "resurrect", "rez", "res", "release", "summon", "invite", "leave",
                "repair", "fix", "mend", "sell", "vendor", "dump", "buy", "trade", "equip", "unequip", "open", "mail", "check",
                "train", "learn", "bind", "hearth", "use", "cast", "aoe", "cc", "sheep",
                "polymorph", "sap", "trap", "kite", "drop", "cook", "campfire", "save", "conserve"
            };
            for (char const* verb : kGoVerbs)
            {
                std::string const v(verb);
                if (StartsWithInsensitive(tailLower, verb) &&
                    (tailLower.size() == v.size() || !IsWordChar(tailLower[v.size()])))
                    return true;
            }
            return false;
        };

        for (int pass = 0; pass < 8; ++pass)
        {
            bool stripped = false;
            for (char const* allWrap : { "can all of you ", "could all of you ", "would all of you ", "will all of you " })
            {
                if (StartsWithInsensitive(lower, allWrap))
                {
                    work = TrimCopy(work.substr(std::string(allWrap).size()));
                    lower = ToLowerCopy(work);
                    if (!explicitlyAddressed)
                    {
                        outCmd.targetAll = true;
                        explicitlyAddressed = true;
                    }
                    stripped = true;
                    break;
                }
            }
            if (stripped)
                continue;
            for (char const* prefix : {
                     "please, ", "please ", "can you ", "could you ", "would you ", "will you ",
                     "i need you to ", "i want you to ", "let's ", "lets ", "try to ",
                     "make sure to ", "be sure to ", "remember to ", "time to ",
                     "quickly ", "hurry and ", "hurry, ",
                     "hey, ", "hey ", "just ", "now, ", "now ",
                     "go ahead and ", "go ahead, ", "go ahead ", "go and ", "go " })
            {
                if (StartsWithInsensitive(lower, prefix))
                {
                    std::string const p(prefix);
                    // Normalize orders such as "go repair" while preserving destinations such as "go to Goldshire".
                    if ((p == "go " || p == "go and ") && !isGoActionVerb(lower.substr(p.size())))
                        continue;
                    work = TrimCopy(work.substr(p.size()));
                    lower = ToLowerCopy(work);
                    stripped = true;
                    break;
                }
            }
            if (!stripped)
                break;
        }
        if (!explicitlyAddressed)
        {
            for (char const* midAll : { "all of you ", "you all ", "you guys ", "everybody ", "everyone " })
            {
                if (StartsWithInsensitive(lower, midAll))
                {
                    std::string const tail = TrimCopy(work.substr(std::string(midAll).size()));
                    if (!tail.empty())
                    {
                        work = tail;
                        lower = ToLowerCopy(work);
                        outCmd.targetAll = true;
                        explicitlyAddressed = true;
                    }
                    break;
                }
            }
            if (!explicitlyAddressed && StartsWithInsensitive(lower, "all ") && isGoActionVerb(lower.substr(4)))
            {
                work = TrimCopy(work.substr(4));
                lower = ToLowerCopy(work);
                outCmd.targetAll = true;
                explicitlyAddressed = true;
            }
        }
        for (int pass = 0; pass < 4; ++pass)
        {
            bool stripped = false;
            for (char const* suffix : {
                     " right now", " right away", " immediately", " asap",
                     " for me", " for us", ", please", " please", ", now", " now",
                     ", everyone", ", everybody", ", guys", ", all" })
            {
                std::string const suf(suffix);
                if (lower.size() > suf.size() && lower.compare(lower.size() - suf.size(), suf.size(), suf) == 0)
                {
                    work = TrimCopy(work.substr(0, work.size() - suf.size()));
                    lower = ToLowerCopy(work);
                    stripped = true;
                    break;
                }
            }
            if (!stripped)
                break;
        }

        auto normalizeNpcTarget = [](std::string target) -> std::string {
            std::string const t = CleanNaturalTarget(target);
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

        // 0. Direct strategy specs (+dps, -aoe, ~focus, strategy <spec>, co +..., nc +...)
        if (work.size() >= 2 && (work[0] == '+' || work[0] == '-' || work[0] == '~') &&
            std::isalpha(static_cast<unsigned char>(work[1])) != 0 && IsSafeStrategySpec(work))
        {
            outCmd.action = "strategy";
            outCmd.arg = lower;
            return true;
        }
        if (StartsWithInsensitive(lower, "strategy "))
        {
            std::string const spec = TrimCopy(lower.substr(9));
            if (IsSafeStrategySpec(spec))
            {
                outCmd.action = "strategy";
                outCmd.arg = spec;
                return true;
            }
        }
        if (StartsWithInsensitive(lower, "co ") || StartsWithInsensitive(lower, "nc "))
        {
            std::string const rest = TrimCopy(lower.substr(3));
            if (rest.size() >= 2 && (rest[0] == '+' || rest[0] == '-' || rest[0] == '~') && IsSafeStrategySpec(rest))
            {
                outCmd.action = "pb_cmd";
                outCmd.arg = lower.substr(0, 3) + rest;
                return true;
            }
        }

        // 1. Talk / interact with friendly NPC or world object
        if (explicitlyAddressed && (lower == "talk" || lower == "interact"))
        {
            outCmd.action = "talk_to";
            outCmd.arg.clear();
            return true;
        }
        for (char const* talkExact : { "talk to", "talk with", "speak to", "speak with", "interact", "interact with" })
        {
            if (lower == talkExact)
            {
                outCmd.action = "talk_to";
                outCmd.arg.clear();
                return true;
            }
        }
        for (char const* talkPrefix : { "talk to ", "talk with ", "speak to ", "speak with ", "interact with ", "greet " })
        {
            if (StartsWithInsensitive(lower, talkPrefix))
            {
                std::string const rest = work.substr(std::string(talkPrefix).size());
                outCmd.action = "talk_to";
                outCmd.arg = normalizeNpcTarget(rest);
                return true;
            }
        }
        for (char const* useObjExact : { "use object", "use nearby", "use world object", "open chest", "open object" })
        {
            if (lower == useObjExact)
            {
                outCmd.action = "pb_cmd";
                outCmd.arg = "d use go";
                return true;
            }
        }

        // 2. Accept all quests / Turn in / Quests / Trainer / Home & Hearth
        for (char const* acceptAllExact : {
                 "accept all quests", "accept quests", "accept all",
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
                (rest.size() >= 2 && rest[0] == '#' && std::isdigit(static_cast<unsigned char>(rest[1])) != 0) ||
                isDigitsOnly(rest))
            {
                outCmd.action = "accept_quest";
                outCmd.arg = (!rest.empty() && rest[0] == '#') ? rest.substr(1) : rest;
                return true;
            }
        }

        // 3b. Turn in / complete quests
        for (char const* turninExact : {
                 "turn in", "turnin", "turn in quest", "turn in quests",
                 "complete quest", "complete quests", "hand in quest", "hand in quests", "hand in" })
        {
            if (lower == turninExact)
            {
                outCmd.action = "turnin_or_talk";
                outCmd.arg.clear();
                return true;
            }
        }
        for (char const* turninPrefix : { "turn in quest ", "turnin quest ", "turn in ", "turnin ", "complete quest ", "hand in quest " })
        {
            if (StartsWithInsensitive(lower, turninPrefix))
            {
                std::string rest = TrimCopy(work.substr(std::string(turninPrefix).size()));
                if (!rest.empty() && rest[0] == '#')
                    rest = TrimCopy(rest.substr(1));
                if (isDigitsOnly(rest))
                {
                    outCmd.action = "turn_in_quest";
                    outCmd.arg = rest;
                    return true;
                }
                if (rest == "to target" || rest == "to npc" || rest == "it" || rest == "this" || rest == "them")
                {
                    outCmd.action = "turnin_or_talk";
                    outCmd.arg.clear();
                    return true;
                }
            }
        }

        // 3c. Share quests
        if (lower == "share quests" || lower == "share quest" || (explicitlyAddressed && lower == "share"))
        {
            outCmd.action = "group_share";
            outCmd.arg.clear();
            return true;
        }
        if (StartsWithInsensitive(lower, "share quest "))
        {
            std::string rest = TrimCopy(work.substr(12));
            if (!rest.empty() && rest[0] == '#')
                rest = TrimCopy(rest.substr(1));
            if (isDigitsOnly(rest))
            {
                outCmd.action = "group_share";
                outCmd.arg = "{\"quest_id\":" + rest + "}";
                return true;
            }
        }

        // 3d. Formations, stances, spread
        if (lower == "formation" || lower == "view formation")
        {
            outCmd.action = "pb_cmd";
            outCmd.arg = "formation";
            return true;
        }
        if (lower == "formation show" || lower == "ping formation")
        {
            outCmd.action = "pb_cmd";
            outCmd.arg = "formation show";
            return true;
        }
        for (char const* formPrefix : { "formation ", "set formation ", "use formation ", "get in formation " })
        {
            if (StartsWithInsensitive(lower, formPrefix))
            {
                std::string const formNorm = NormalizeFormationName(TrimCopy(lower.substr(std::string(formPrefix).size())));
                if (!formNorm.empty())
                {
                    outCmd.action = "formation";
                    outCmd.arg = "{\"formation\":\"" + formNorm + "\"}";
                    return true;
                }
            }
        }
        {
            constexpr char const* kFormSuffix = " formation";
            size_t const sufLen = std::strlen(kFormSuffix);
            if (lower.size() > sufLen && lower.compare(lower.size() - sufLen, sufLen, kFormSuffix) == 0)
            {
                std::string head = TrimCopy(lower.substr(0, lower.size() - sufLen));
                for (char const* lead : { "get in ", "use ", "switch to ", "set " })
                {
                    if (StartsWithInsensitive(head, lead))
                    {
                        head = TrimCopy(head.substr(std::strlen(lead)));
                        break;
                    }
                }
                std::string const formNorm = NormalizeFormationName(head);
                if (!formNorm.empty())
                {
                    outCmd.action = "formation";
                    outCmd.arg = "{\"formation\":\"" + formNorm + "\"}";
                    return true;
                }
            }
        }

        if (lower == "stance show" || lower == "ping stance")
        {
            outCmd.action = "pb_cmd";
            outCmd.arg = "stance show";
            return true;
        }
        for (char const* stancePrefix : { "stance ", "set stance ", "combat stance " })
        {
            if (StartsWithInsensitive(lower, stancePrefix))
            {
                std::string const stNorm = NormalizeStanceName(TrimCopy(lower.substr(std::string(stancePrefix).size())));
                if (!stNorm.empty())
                {
                    outCmd.action = "stance";
                    outCmd.arg = "{\"stance\":\"" + stNorm + "\"}";
                    return true;
                }
            }
        }
        if (lower == "spread" || lower == "spread out" || lower == "combat spacing")
        {
            outCmd.action = "spread";
            outCmd.arg.clear();
            return true;
        }
        if (lower == "spread off" || lower == "spread stop" || lower == "spread reset" ||
            lower == "stop spreading" || lower == "reset spread")
        {
            outCmd.action = "spread_reset";
            outCmd.arg.clear();
            return true;
        }
        if (StartsWithInsensitive(lower, "spread "))
        {
            std::string rest = TrimCopy(lower.substr(7));
            if (rest == "on" || rest == "step")
            {
                outCmd.action = "spread";
                outCmd.arg = "{\"mode\":\"" + rest + "\"}";
                return true;
            }
            for (char const* unitSuf : { " yards", " yard", " yds", " yd", "y" })
            {
                size_t const ul = std::strlen(unitSuf);
                if (rest.size() > ul && rest.compare(rest.size() - ul, ul, unitSuf) == 0)
                {
                    rest = TrimCopy(rest.substr(0, rest.size() - ul));
                    break;
                }
            }
            if (isDigitsOnly(rest))
            {
                int const d = std::atoi(rest.c_str());
                if (d >= 2 && d <= 25)
                {
                    outCmd.action = "spread";
                    outCmd.arg = "{\"distance\":" + std::to_string(d) + "}";
                    return true;
                }
            }
        }

        // 3e. RTI marks, Focus marks, CC marks, AoE/Kite/Threat/Boost toggles, Save Mana
        if (StartsWithInsensitive(lower, "rti cc "))
        {
            std::string const mark = NormalizeRtiMark(TrimCopy(lower.substr(7)));
            if (!mark.empty() && mark != "none")
            {
                outCmd.action = "cc_mark";
                outCmd.arg = "{\"mark\":\"" + mark + "\"}";
                return true;
            }
            if (mark == "none")
            {
                outCmd.action = "pb_cmd";
                outCmd.arg = "rti cc none";
                return true;
            }
        }
        if (StartsWithInsensitive(lower, "rti "))
        {
            std::string const mark = NormalizeRtiMark(TrimCopy(lower.substr(4)));
            if (!mark.empty())
            {
                outCmd.action = "pb_cmd";
                outCmd.arg = "rti " + mark;
                return true;
            }
        }
        for (char const* focusMarkPfx : { "focus ", "attack ", "burn " })
        {
            if (StartsWithInsensitive(lower, focusMarkPfx))
            {
                std::string const mark = NormalizeRtiMark(TrimCopy(lower.substr(std::strlen(focusMarkPfx))));
                if (!mark.empty() && mark != "none")
                {
                    if (mark == "skull")
                    {
                        outCmd.action = "focus_skull";
                        outCmd.arg.clear();
                    }
                    else
                    {
                        outCmd.action = "pb_rti_focus";
                        outCmd.arg = mark;
                    }
                    return true;
                }
            }
        }
        for (char const* ccMarkPfx : { "cc ", "sheep ", "polymorph ", "sap ", "trap " })
        {
            if (StartsWithInsensitive(lower, ccMarkPfx))
            {
                std::string const tail = TrimCopy(lower.substr(std::strlen(ccMarkPfx)));
                std::string const mark = NormalizeRtiMark(tail);
                if (!mark.empty() && mark != "none")
                {
                    outCmd.action = "cc_mark";
                    outCmd.arg = "{\"mark\":\"" + mark + "\"}";
                    return true;
                }
            }
        }
        if (lower == "auto cc" || lower == "toggle auto cc")
        {
            outCmd.action = "auto_cc";
            outCmd.arg = "{\"mode\":\"toggle\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "auto cc "))
        {
            std::string const mode = ParseToggleModeWord(TrimCopy(lower.substr(8)));
            if (!mode.empty())
            {
                outCmd.action = "auto_cc";
                outCmd.arg = "{\"mode\":\"" + mode + "\"}";
                return true;
            }
        }
        if (lower == "enable auto cc" || lower == "turn on auto cc")
        {
            outCmd.action = "auto_cc";
            outCmd.arg = "{\"mode\":\"on\"}";
            return true;
        }
        if (lower == "disable auto cc" || lower == "turn off auto cc")
        {
            outCmd.action = "auto_cc";
            outCmd.arg = "{\"mode\":\"off\"}";
            return true;
        }
        if (lower == "aoe" || lower == "toggle aoe")
        {
            outCmd.action = "aoe";
            outCmd.arg = "{\"mode\":\"toggle\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "aoe "))
        {
            std::string const mode = ParseToggleModeWord(TrimCopy(lower.substr(4)));
            if (!mode.empty())
            {
                outCmd.action = "aoe";
                outCmd.arg = "{\"mode\":\"" + mode + "\"}";
                return true;
            }
        }
        if (lower == "enable aoe" || lower == "use aoe" || lower == "start aoe" || lower == "turn on aoe")
        {
            outCmd.action = "aoe";
            outCmd.arg = "{\"mode\":\"on\"}";
            return true;
        }
        if (lower == "disable aoe" || lower == "no aoe" || lower == "stop aoe" ||
            lower == "dont aoe" || lower == "don't aoe" || lower == "turn off aoe")
        {
            outCmd.action = "aoe";
            outCmd.arg = "{\"mode\":\"off\"}";
            return true;
        }
        if (lower == "cc" || lower == "toggle cc")
        {
            outCmd.action = "cc";
            outCmd.arg = "{\"mode\":\"toggle\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "cc "))
        {
            std::string const mode = ParseToggleModeWord(TrimCopy(lower.substr(3)));
            if (!mode.empty())
            {
                outCmd.action = "cc";
                outCmd.arg = "{\"mode\":\"" + mode + "\"}";
                return true;
            }
        }
        if (lower == "focus fire" || lower == "toggle focus fire" || lower == "single burn")
        {
            outCmd.action = "focus_fire";
            outCmd.arg = "{\"mode\":\"toggle\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "focus fire "))
        {
            std::string const mode = ParseToggleModeWord(TrimCopy(lower.substr(11)));
            if (!mode.empty())
            {
                outCmd.action = "focus_fire";
                outCmd.arg = "{\"mode\":\"" + mode + "\"}";
                return true;
            }
        }
        if (lower == "kite" || lower == "toggle kite")
        {
            outCmd.action = "kite";
            outCmd.arg = "{\"mode\":\"toggle\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "kite "))
        {
            std::string const mode = ParseToggleModeWord(TrimCopy(lower.substr(5)));
            if (!mode.empty())
            {
                outCmd.action = "kite";
                outCmd.arg = "{\"mode\":\"" + mode + "\"}";
                return true;
            }
        }
        if (lower == "enable kite" || lower == "start kiting")
        {
            outCmd.action = "kite";
            outCmd.arg = "{\"mode\":\"on\"}";
            return true;
        }
        if (lower == "disable kite" || lower == "stop kiting")
        {
            outCmd.action = "kite";
            outCmd.arg = "{\"mode\":\"off\"}";
            return true;
        }
        if (lower == "threat" || lower == "watch threat")
        {
            outCmd.action = "threat";
            outCmd.arg = "{\"mode\":\"toggle\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "threat "))
        {
            std::string const mode = ParseToggleModeWord(TrimCopy(lower.substr(7)));
            if (!mode.empty())
            {
                outCmd.action = "threat";
                outCmd.arg = "{\"mode\":\"" + mode + "\"}";
                return true;
            }
        }
        if (lower == "boost" || lower == "max dps" || lower == "use cooldowns" || lower == "burst")
        {
            outCmd.action = "boost";
            outCmd.arg = "{\"mode\":\"on\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "boost "))
        {
            std::string const mode = ParseToggleModeWord(TrimCopy(lower.substr(6)));
            if (!mode.empty())
            {
                outCmd.action = "boost";
                outCmd.arg = "{\"mode\":\"" + mode + "\"}";
                return true;
            }
        }

        if (StartsWithInsensitive(lower, "save mana "))
        {
            std::string const lvl = TrimCopy(lower.substr(10));
            if (lvl == "1" || lvl == "2" || lvl == "3" || lvl == "4" || lvl == "5" || lvl == "*")
            {
                outCmd.action = "pb_cmd";
                outCmd.arg = "save mana " + lvl;
                return true;
            }
        }
        if (lower == "save mana" || lower == "conserve mana" || lower == "conserve mana on")
        {
            outCmd.action = "strategy";
            outCmd.arg = "+conserve mana";
            return true;
        }
        if (lower == "conserve mana off" || lower == "dont save mana" || lower == "don't save mana")
        {
            outCmd.action = "strategy";
            outCmd.arg = "-conserve mana";
            return true;
        }
        if (StartsWithInsensitive(lower, "conserve mana "))
        {
            std::string const lvl = TrimCopy(lower.substr(14));
            if (lvl == "1" || lvl == "2" || lvl == "3" || lvl == "4" || lvl == "5" || lvl == "*")
            {
                outCmd.action = "pb_cmd";
                outCmd.arg = "save mana " + lvl;
                return true;
            }
        }
        if (StartsWithInsensitive(lower, "potions "))
        {
            std::string const mode = ParseToggleModeWord(TrimCopy(lower.substr(8)));
            if (!mode.empty())
            {
                outCmd.action = "pb_cmd";
                outCmd.arg = (mode == "on") ? "react +potions"
                           : (mode == "off") ? "react -potions" : "react ~potions";
                return true;
            }
        }
        if (StartsWithInsensitive(lower, "wait for attack time "))
        {
            std::string const sec = TrimCopy(lower.substr(21));
            if (isDigitsOnly(sec))
            {
                outCmd.action = "pb_cmd";
                outCmd.arg = "wait for attack time " + sec;
                return true;
            }
        }

        // 3f. Loot filters
        for (char const* lfPfx : { "loot filter ", "ll " })
        {
            if (StartsWithInsensitive(lower, lfPfx))
            {
                std::string filter = TrimCopy(lower.substr(std::strlen(lfPfx)));
                if (filter == "grey") filter = "gray";
                if (!filter.empty())
                {
                    outCmd.action = "loot_filter";
                    outCmd.arg = "{\"filter\":\"" + AzerothFriendShared::EscapeJsonString(filter) + "\"}";
                    return true;
                }
            }
        }
        if (lower == "loot rules" || lower == "loot show")
        {
            outCmd.action = "loot_filter";
            outCmd.arg = "{\"filter\":\"?\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "loot "))
        {
            std::string sub = TrimCopy(lower.substr(5));
            if (sub == "grey") sub = "gray";
            if (sub == "base" || sub == "normal" || sub == "gray" || sub == "quest" ||
                sub == "skill" || sub == "trade" || sub == "trash" || sub == "use" ||
                sub == "vendor" || sub == "equip" || sub == "disenchant")
            {
                outCmd.action = "loot_filter";
                outCmd.arg = "{\"filter\":\"~" + sub + "\"}";
                return true;
            }
        }

        // 3g. Long-lasting attack-en-route / area clear phrases (checked before single-target attack/kill prefix parsing)
        for (char const* enRouteFollowPhrase : {
                 "attack mobs as we pass", "attack the mobs as we pass",
                 "attack mobs as we past", "attack the mobs as we past",
                 "attack mobs as we walk", "attack the mobs as we walk",
                 "attack mobs along the way", "attack the mobs along the way",
                 "kill mobs along the way", "kill the mobs along the way",
                 "kill mobs as we pass", "kill the mobs as we pass",
                 "kill mobs as we walk", "kill the mobs as we walk" })
        {
            if (lower == enRouteFollowPhrase)
            {
                outCmd.action = "attack_en_route";
                return true;
            }
        }
        for (char const* enRouteClearPhrase : {
                 "attack anything nearby", "attack nearby mobs",
                 "clear mobs", "clear nearby mobs",
                 "kill everything", "kill anything nearby",
                 "kill nearby mobs", "kill all mobs", "attack everything",
                 "clear the camp", "clear camp", "initiate combat" })
        {
            if (lower == enRouteClearPhrase)
            {
                outCmd.action = "combat_direction";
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
            { "kill",               "attack_my_target", true  },
            { "attack",             "attack_my_target", false },
            { "attack this",        "attack_my_target", false },
            { "attack it",          "attack_my_target", false },
            { "attack that",        "attack_my_target", false },
            { "attack my target",   "attack_my_target", false },
            { "attack target",      "attack_my_target", false },
            { "attack selected",    "attack_my_target", false },
            { "attack this target", "attack_my_target", false },
            { "kill this",          "attack_my_target", false },
            { "kill it",            "attack_my_target", false },
            { "kill that",          "attack_my_target", false },
            { "kill my target",     "attack_my_target", false },
            { "kill target",        "attack_my_target", false },
            { "kill selected",      "attack_my_target", false },
            { "hit this",           "attack_my_target", false },
            { "hit my target",      "attack_my_target", false },
            { "fight this",         "attack_my_target", false },
            { "focus my target",    "attack_my_target", false },
            { "burn this",          "attack_my_target", false },
            { "burn my target",     "attack_my_target", false },
            { "assist",             "attack_my_target", false },
            { "assist me",          "attack_my_target", false },
            { "help me",            "attack_my_target", false },
            { "help me fight",      "attack_my_target", false },
            { "back me up",         "attack_my_target", false },
            { "join the fight",     "attack_my_target", false },
            { "charge",             "attack_my_target", false },
            { "open fire",          "attack_my_target", false },
            { "get them",           "attack_my_target", false },
            { "kill them",          "attack_my_target", false },
            { "focus skull",        "focus_skull",      false },
            { "attack skull",       "focus_skull",      false },
            { "stop combat",        "stop_combat",      false },
            { "stop attacking",     "stop_combat",      false },
            { "stop fighting",      "stop_combat",      false },
            { "back off",           "stop_combat",      false },
            { "cease fire",         "stop_combat",      false },
            { "stand down",         "stop_combat",      false },
            { "combatstop",         "stop_combat",      false },
            { "disengage",          "stop_combat",      false },
            { "hold fire",          "stop_combat",      false },
            { "chill",              "stop_combat",      false },
            { "chill out",          "stop_combat",      false },
            { "pull",               "pull",             false },
            { "pull this",          "pull",             false },
            { "pull it",            "pull",             false },
            { "pull target",        "pull",             false },
            { "pull my target",     "pull",             false },
            { "tactical pull",      "pull",             false },
            { "pull back",          "pull_back",        false },
            { "pullback",           "pull_back",        false },
            { "tactical pullback",  "pull_back",        false },
            { "end pull",           "end_pull",         false },
            { "cancel pull",        "end_pull",         false },
            { "stop pull",          "end_pull",         false },
            { "engage",             "engage",           false },
            { "interrupt",          "interrupt",        false },
            { "interrupt cast",     "interrupt",        false },
            { "kick",               "interrupt",        false },
            { "counterspell",       "interrupt",        false },
            { "pummel",             "interrupt",        false },
            { "taunt",              "taunt_target",     false },
            { "taunt this",         "taunt_target",     false },
            { "taunt it",           "taunt_target",     false },
            { "taunt target",       "taunt_target",     false },
            { "taunt my target",    "taunt_target",     false },
            { "grab aggro",         "taunt_target",     false },
            { "flee",               "flee",             false },
            { "run away",           "flee",             false },
            { "retreat",            "flee",             false },
            { "runaway",            "runaway",          false },
            { "pet attack",         "pet_attack",       false },

            // Grind / hunt
            { "grind",              "grind",            false },
            { "grind here",         "grind",            false },
            { "grind mobs",         "grind",            false },
            { "grind nearby",       "grind_nearby",     false },
            { "start grinding",     "grind",            false },
            { "keep grinding",      "grind",            false },
            { "farm",               "grind",            false },
            { "farm here",          "grind",            false },
            { "farm mobs",          "grind",            false },
            { "farm nearby",        "grind_nearby",     false },
            { "keep farming",       "grind",            false },
            { "hunt",               "grind",            false },
            { "hunt nearby",        "grind_nearby",     false },
            { "start hunting",      "grind",            false },
            { "keep hunting",       "grind",            false },
            { "hunt status",        "hunt_status",      false },
            { "grind status",       "hunt_status",      false },
            { "stop grinding",      "hunt_cancel",      false },
            { "stop hunting",       "hunt_cancel",      false },
            { "cancel grind",       "hunt_cancel",      false },
            { "cancel hunt",        "hunt_cancel",      false },
            { "end hunt",           "hunt_cancel",      false },
            { "stop hunt",          "hunt_cancel",      false },

            // Trade (explicitly owner-authorized initiate / cancel only)
            { "trade",              "trade_start",      false },
            { "trade me",           "trade_start",      false },
            { "trade with me",      "trade_start",      false },
            { "open trade",         "trade_start",      false },
            { "start trade",        "trade_start",      false },
            { "cancel trade",       "trade_cancel",     false },
            { "close trade",        "trade_cancel",     false },
            { "stop trade",         "trade_cancel",     false },

            // Movement & posture & stances
            { "follow",             "follow",           false },
            { "follow me",          "follow",           false },
            { "come with me",       "follow",           false },
            { "stay close",         "follow",           false },
            { "stick with me",      "follow",           false },
            { "on me",              "follow",           false },
            { "follow close",       "follow",           false },
            { "stay",               "stay",             false },
            { "stay here",          "stay",             false },
            { "stay put",           "stay",             false },
            { "don't move",         "stay",             false },
            { "dont move",          "stay",             false },
            { "freeze",             "stay",             false },
            { "hold",               "stay",             false },
            { "hold on",            "stay",             false },
            { "hold position",      "stay",             false },
            { "wait here",          "stay",             false },
            { "wait",               "stay",             true  },
            { "stop",               "stop",             false },
            { "stop moving",        "stop",             false },
            { "halt",               "stop",             false },
            { "cancel",             "stop",             false },
            { "cancel all",         "stop",             false },
            { "cancel orders",      "stop",             false },
            { "come",               "come",             false },
            { "come here",          "come",             false },
            { "come to me",         "come",             false },
            { "come back",          "come",             false },
            { "come back to me",    "come",             false },
            { "come back here",     "come",             false },
            { "return",             "come",             false },
            { "return to me",       "come",             false },
            { "return here",        "come",             false },
            { "back to me",         "come",             false },
            { "get back here",      "come",             false },
            { "get over here",      "come",             false },
            { "regroup",            "come",             false },
            { "guard",              "guard",            false },
            { "guard here",         "guard",            false },
            { "move to guard",      "guard",            false },
            { "defend here",        "guard",            false },
            { "free",               "free",             false },
            { "move freely",        "free",             false },
            { "free movement",      "free",             false },
            { "move around",        "wander",           false },
            { "walk around",        "wander",           false },
            { "patrol",             "wander",           false },
            { "patrol around",      "wander",           false },
            { "explore",            "wander",           false },
            { "explore around",     "wander",           false },
            { "scout",              "wander",           false },
            { "scout around",       "wander",           false },
            { "wander",             "wander",           false },
            { "wander around",      "wander",           false },
            { "roam",               "wander",           false },
            { "roam around",        "wander",           false },
            { "move nearby",        "roam_nearby",      false },
            { "move around nearby", "roam_nearby",      false },
            { "walk nearby",        "roam_nearby",      false },
            { "walk around nearby", "roam_nearby",      false },
            { "patrol nearby",      "roam_nearby",      false },
            { "patrol around nearby","roam_nearby",     false },
            { "explore nearby",     "roam_nearby",      false },
            { "explore around nearby","roam_nearby",    false },
            { "scout nearby",       "roam_nearby",      false },
            { "scout around nearby","roam_nearby",      false },
            { "roam nearby",        "roam_nearby",      false },
            { "roam around nearby", "roam_nearby",      false },
            { "wander nearby",      "roam_nearby",      false },
            { "wander around nearby","roam_nearby",     false },
            { "get behind",         "behind",           false },
            { "stand behind",       "behind",           false },
            { "behind target",      "behind",           false },
            { "tank face",          "tank_face",        false },
            { "face boss away",     "tank_face",        false },
            { "mount",              "mount",            false },
            { "mount up",           "mount",            false },
            { "dismount",           "dismount",         false },
            { "unmount",            "dismount",         false },
            { "get off mount",      "dismount",         false },
            { "summon",             "summon",           false },
            { "summon me",          "summon",           false },
            { "summon party",       "summon",           false },

            // Loot, inventory, professions
            { "loot",               "loot",             false },
            { "loot corpse",        "loot",             false },
            { "loot nearest",       "loot",             false },
            { "loot all",           "loot_all",         false },
            { "loot corpses",       "loot_all",         false },
            { "loot the corpses",   "loot_all",         false },
            { "loot bodies",        "loot_all",         false },
            { "loot everything",    "loot_all",         false },
            { "grab loot",          "loot_all",         false },
            { "pick up loot",       "loot_all",         false },
            { "pickup loot",        "loot_all",         false },
            { "auto loot",          "loot_all",         false },
            { "open items",         "open_items",       false },
            { "open boxes",         "open_items",       false },
            { "open satchels",      "open_items",       false },
            { "open containers",    "open_items",       false },
            { "equip upgrades",     "equip_upgrades",   false },
            { "equip best gear",    "equip_upgrades",   false },
            { "autogear",           "equip_upgrades",   false },
            { "upgrade gear",       "equip_upgrades",   false },
            { "gear up",            "equip_upgrades",   false },
            { "repair",             "repair",           false },
            { "repair gear",        "repair",           false },
            { "repair armor",       "repair",           false },
            { "fix gear",           "repair",           false },
            { "fix armor",          "repair",           false },
            { "mend gear",          "repair",           false },
            { "sell junk",          "sell",             false },
            { "sell grey",          "sell",             false },
            { "sell gray",          "sell",             false },
            { "vendor junk",        "sell",             false },
            { "vendor trash",       "sell",             false },
            { "clear bags",         "sell",             false },
            { "dump junk",          "sell",             false },
            { "sell",               "sell",             true  },
            { "campfire",           "campfire_cook",    false },
            { "cook",               "campfire_cook",    false },
            { "campfire cook",      "campfire_cook",    false },
            { "make a campfire",    "campfire_cook",    false },
            { "light a campfire",   "campfire_cook",    false },
            { "fish",               "fish_start",       false },
            { "start fishing",      "fish_start",       false },
            { "go fishing",         "fish_start",       false },
            { "fish here",          "fish_start",       false },
            { "fish status",        "fish_status",      false },
            { "fishing status",     "fish_status",      false },
            { "stop fishing",       "fish_cancel",      false },
            { "cancel fishing",     "fish_cancel",      false },
            { "fish cancel",        "fish_cancel",      false },
            { "craft status",       "craft_status",     false },
            { "stop crafting",      "craft_cancel",     false },
            { "cancel crafting",    "craft_cancel",     false },
            { "craft cancel",       "craft_cancel",     false },
            { "gather",             "gather_start",     false },
            { "gather status",      "gather_status",    false },
            { "stop gathering",     "gather_cancel",    false },
            { "cancel gathering",   "gather_cancel",    false },
            { "gather cancel",      "gather_cancel",    false },
            { "quests",             "quest_summary",    false },
            { "show quests",        "quest_summary",    false },
            { "list quests",        "quest_summary",    false },
            { "quest log",          "quest_summary",    false },
            { "trainer",            "trainer_learn",    false },
            { "trainer learn",      "trainer_learn",    false },
            { "learn skills",       "trainer_learn",    false },
            { "learn spells",       "trainer_learn",    false },
            { "train skills",       "trainer_learn",    false },
            { "train spells",       "trainer_learn",    false },
            { "train",              "trainer_learn",    true  },
            { "talents",            "talents",          false },
            { "hearth",             "hearthstone",      false },
            { "hearthstone",        "hearthstone",      false },
            { "use hearthstone",    "hearthstone",      false },
            { "hearth home",        "hearthstone",      false },

            // Recovery, buffs, consumables, death & party
            { "rest",               "eat_drink",        false },
            { "rest up",            "eat_drink",        false },
            { "top off",            "eat_drink",        false },
            { "heal up",            "eat_drink",        false },
            { "recover",            "eat_drink",        false },
            { "catch your breath",  "eat_drink",        false },
            { "eat and drink",      "eat_drink",        false },
            { "eat/drink",          "eat_drink",        false },
            { "eat drink",          "eat_drink",        false },
            { "sit and rest",       "eat_drink",        false },
            { "sit and drink",      "eat_drink",        false },
            { "sit and eat",        "eat_drink",        false },
            { "eat",                "food",             false },
            { "eat food",           "food",             false },
            { "drink",              "drink",            false },
            { "drink water",        "drink",            false },
            { "potions",            "healing_potion",   false },
            { "use potion",         "healing_potion",   false },
            { "healing potion",     "healing_potion",   false },
            { "health potion",      "healing_potion",   false },
            { "use healing potion", "healing_potion",   false },
            { "drink healing potion","healing_potion",  false },
            { "use health potion",  "healing_potion",   false },
            { "drink health potion","healing_potion",   false },
            { "mana potion",        "mana_potion",      false },
            { "use mana potion",    "mana_potion",      false },
            { "drink mana potion",  "mana_potion",      false },
            { "healthstone",        "healthstone",      false },
            { "use healthstone",    "healthstone",      false },
            { "eat healthstone",    "healthstone",      false },
            { "buff",               "rebuff",           false },
            { "rebuff",             "rebuff",           false },
            { "buff up",            "rebuff",           false },
            { "buff me",            "rebuff",           false },
            { "buff us",            "rebuff",           false },
            { "buff party",         "rebuff",           false },
            { "buff the party",     "rebuff",           false },
            { "rebuff me",          "rebuff",           false },
            { "rebuff us",          "rebuff",           false },
            { "ready check",        "ready",            false },
            { "ready",              "ready",            true  },
            { "release",            "release",          false },
            { "release spirit",     "release",          false },
            { "revive",             "revive",           false },
            { "res",                "revive",           false },
            { "rez",                "revive",           false },
            { "resurrect",          "revive",           false },
            { "corpse run",         "revive",           false },
            { "run to corpse",      "revive",           false },
            { "leave group",        "leave_group",      false },
            { "leave party",        "leave_group",      false },
            { "leave",              "leave_group",      true  },
            { "dismiss",            "leave_group",      true  },
            { "give leader",        "give_leader",      false },
            { "pass leader",        "give_leader",      false },
            { "make me leader",     "give_leader",      false },
            { "accept invite",      "group_accept",     false },
            { "join group",         "group_accept",     false },
            { "decline invite",     "group_decline",    false },
            { "invite",             "invite",           true  },
            { "invite me",          "invite",           false },
            { "default ai",         "reset_strats",     false },
            { "reset ai",           "reset_ai",         false },
            { "reset strategies",   "reset_strats",     false },
            { "normal ai",          "reset_strats",     false },
            { "use default strategies", "reset_strats", false },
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

        // 4b. Retinue native commands, professions, passive toggles, mail, bags & party
        struct ExactPayloadMapping
        {
            char const* phrase;
            char const* action;
            char const* arg;
            bool requireExplicitAddress;
        };
        static ExactPayloadMapping const kExactPayloadMappings[] = {
            { "set guard",          "pb_cmd",       "position guard set", false },
            { "set guard spot",     "pb_cmd",       "position guard set", false },
            { "set guard post",     "pb_cmd",       "position guard set", false },
            { "position guard set", "pb_cmd",       "position guard set", false },
            { "attack rti",         "pb_cmd",       "attack rti",         false },
            { "attack rti target",  "pb_cmd",       "attack rti",         false },
            { "attack mark",        "pb_cmd",       "attack rti",         false },
            { "attack marked",      "pb_cmd",       "attack rti",         false },
            { "pull rti",           "pb_cmd",       "pull rti",           false },
            { "pull mark",          "pb_cmd",       "pull rti",           false },
            { "pull marked",        "pb_cmd",       "pull rti",           false },
            { "set home",           "pb_cmd",       "home",               false },
            { "bind home",          "pb_cmd",       "home",               false },
            { "bind hearthstone",   "pb_cmd",       "home",               false },
            { "bind hearth",        "pb_cmd",       "home",               false },
            { "bind here",          "pb_cmd",       "home",               false },
            { "bind",               "pb_cmd",       "home",               true  },
            { "clean quest log",    "pb_cmd",       "clean quest log",    false },
            { "clean quests",       "pb_cmd",       "clean quest log",    false },
            { "abandon grey quests","pb_cmd",       "clean quest log",    false },
            { "abandon gray quests","pb_cmd",       "clean quest log",    false },
            { "buy back",           "pb_cmd",       "bb",                 false },
            { "buyback",            "pb_cmd",       "bb",                 false },
            { "bags",               "pb_cmd",       "c",                  false },
            { "check bags",         "pb_cmd",       "c",                  false },
            { "show bags",          "pb_cmd",       "c",                  false },
            { "inventory",          "pb_cmd",       "c",                  false },
            { "stats",              "pb_cmd",       "stats",              false },
            { "status",             "pb_cmd",       "stats",              false },
            { "report status",      "pb_cmd",       "stats",              false },
            { "who",                "pb_cmd",       "who",                true  },
            { "attackers",          "pb_cmd",       "attackers",          false },
            { "tell attackers",     "pb_cmd",       "attackers",          false },
            { "tell target",        "pb_cmd",       "tell target",        false },
            { "be passive",         "strategy",     "+passive",           false },
            { "go passive",         "strategy",     "+passive",           false },
            { "passive mode",       "strategy",     "+passive",           false },
            { "passive",            "strategy",     "+passive",           true  },
            { "exit passive",       "strategy",     "-passive",           false },
            { "stop being passive", "strategy",     "-passive",           false },
            { "be aggressive",      "strategy",     "-passive",           false },
            { "active mode",        "strategy",     "-passive",           false },
            { "unpassive",          "strategy",     "-passive",           false },
            { "wander mode",        "strategy",     "+wander",            false },
            { "enable wander",      "strategy",     "+wander",            false },
            { "start wandering",    "strategy",     "+wander",            false },
            { "stop wandering",     "strategy",     "-wander",            false },
            { "stop patrolling",    "strategy",     "-wander",            false },
            { "stop roaming",       "strategy",     "-wander",            false },
            { "quest",              "strategy",     "+rpg,+rpg quest",  false },
            { "do quests",          "strategy",     "+rpg,+rpg quest",  false },
            { "do quest",           "strategy",     "+rpg,+rpg quest",  false },
            { "go questing",        "strategy",     "+rpg,+rpg quest",  false },
            { "questing",           "strategy",     "+rpg,+rpg quest",  false },
            { "rpg",                "strategy",     "+rpg",               false },
            { "rpg mode",           "strategy",     "+rpg",               false },
            { "roleplay",           "strategy",     "+rpg",               false },
            { "roleplay mode",      "strategy",     "+rpg",               false },
            { "act natural",        "strategy",     "+rpg",               false },
            { "behave naturally",   "strategy",     "+rpg",               false },
            { "do rpg",             "strategy",     "+rpg",               false },
            { "stop rpg",           "strategy",     "-rpg",               false },
            { "no rpg",             "strategy",     "-rpg",               false },
            { "disable rpg",        "strategy",     "-rpg",               false },
            { "drop totems",        "totem_preset", "{\"slot\":\"drop\"}", false },
            { "totems drop",        "totem_preset", "{\"slot\":\"drop\"}", false },
            { "sell gray items",    "sell",         "{\"item\":\"all_junk\",\"travel\":true}", false },
            { "sell grey items",    "sell",         "{\"item\":\"all_junk\",\"travel\":true}", false },
            { "sell trash",         "sell",         "{\"item\":\"all_junk\",\"travel\":true}", false },
            { "visit trainer",      "goto_service", "{\"service\":\"trainer\"}", false },
            { "mail",               "mail_check",   "{\"take\":false}",   false },
            { "check mail",         "mail_check",   "{\"take\":false}",   false },
            { "check mailbox",      "goto_mailbox", "{\"check\":true}",    false },
            { "take mail",          "mail_check",   "{\"take\":true}",    false },
            { "collect mail",       "mail_check",   "{\"take\":true}",    false },
            { "loot mail",          "mail_check",   "{\"take\":true}",    false },
            { "get mail",           "mail_check",   "{\"take\":true}",    false },
            { "mine",               "gather_start", "{\"kind\":\"mining\"}",    false },
            { "mine ore",           "gather_start", "{\"kind\":\"mining\"}",    false },
            { "gather ore",         "gather_start", "{\"kind\":\"mining\"}",    false },
            { "herb",               "gather_start", "{\"kind\":\"herbalism\"}", false },
            { "pick herbs",         "gather_start", "{\"kind\":\"herbalism\"}", false },
            { "gather herbs",       "gather_start", "{\"kind\":\"herbalism\"}", false },
            { "skin",               "gather_start", "{\"kind\":\"skinning\"}",  false },
            { "skin corpses",       "gather_start", "{\"kind\":\"skinning\"}",  false },
            { "gather skinning",    "gather_start", "{\"kind\":\"skinning\"}",  false },
            { "reset talents",      "talents",      "{\"spec\":\"reset\"}",     false },
            { "reset spec",         "talents",      "{\"spec\":\"reset\"}",     false },
            { "clear talents",      "talents",      "{\"spec\":\"reset\"}",     false },
            { "auto talents",       "talents",      "{\"spec\":\"auto\"}",      false },
            { "auto spec",          "talents",      "{\"spec\":\"auto\"}",      false },
            { "spend talents",      "talents",      "{\"spec\":\"auto\"}",      false },
        };

        for (auto const& mapping : kExactPayloadMappings)
        {
            if (mapping.requireExplicitAddress && !explicitlyAddressed)
                continue;
            if (lower == mapping.phrase)
            {
                outCmd.action = mapping.action;
                outCmd.arg = mapping.arg;
                return true;
            }
        }

        if (StartsWithInsensitive(lower, "fly to "))
        {
            std::string const zone = TrimCopy(work.substr(sizeof("fly to ") - 1));
            if (!zone.empty())
            {
                outCmd.action = "goto_zone";
                outCmd.arg = "{\"zone\":\"" + AzerothFriendShared::EscapeJsonString(zone) + "\"}";
                return true;
            }
        }

        // 4c. Pull with parameters (e.g. "pull ranged", "pull body", "pull 5 ranged")
        if (StartsWithInsensitive(lower, "pull "))
        {
            std::string const tail = TrimCopy(lower.substr(5));
            if (tail == "ranged" || tail == "body")
            {
                outCmd.action = "pull";
                outCmd.arg = "{\"mode\":\"" + tail + "\"}";
                return true;
            }
            if (isDigitsOnly(tail))
            {
                int const sec = std::atoi(tail.c_str());
                if (sec >= 0 && sec <= 60)
                {
                    outCmd.action = "pull";
                    outCmd.arg = "{\"seconds\":" + std::to_string(sec) + "}";
                    return true;
                }
            }
        }

        // 4d. Spec / talent / role switching, follow named companion/player, invite, equip, unequip, use_item, craft, gather, fish
        auto normalizeSpecArg = [&](std::string rawSpec) -> std::string {
            std::string spec = CleanNaturalTarget(rawSpec);
            for (int pass = 0; pass < 2; ++pass)
            {
                std::string const specLower = ToLowerCopy(spec);
                if (specLower.size() > 5 && specLower.compare(specLower.size() - 5, 5, " spec") == 0)
                    spec = TrimCopy(spec.substr(0, spec.size() - 5));
                else if (specLower.size() > 8 && specLower.compare(specLower.size() - 8, 8, " talents") == 0)
                    spec = TrimCopy(spec.substr(0, spec.size() - 8));
                else
                    break;
            }
            return CleanNaturalTarget(spec);
        };
        for (char const* specPfx : {
                 "change spec to ", "change spec ", "switch spec to ", "switch spec ",
                 "respec to ", "respec ", "set spec to ", "set spec ", "spec ",
                 "change talents to ", "switch talents to ", "talents " })
        {
            if (StartsWithInsensitive(lower, specPfx))
            {
                std::string const spec = normalizeSpecArg(work.substr(std::strlen(specPfx)));
                if (!spec.empty())
                {
                    outCmd.action = "talents";
                    outCmd.arg = "{\"spec\":\"" + AzerothFriendShared::EscapeJsonString(spec) + "\"}";
                    return true;
                }
            }
        }
        if (lower.size() > 5 && lower.compare(lower.size() - 5, 5, " spec") == 0)
        {
            for (char const* playPfx : { "play ", "go ", "be " })
            {
                if (StartsWithInsensitive(lower, playPfx))
                {
                    std::string const spec = normalizeSpecArg(work.substr(std::strlen(playPfx)));
                    if (!spec.empty())
                    {
                        outCmd.action = "talents";
                        outCmd.arg = "{\"spec\":\"" + AzerothFriendShared::EscapeJsonString(spec) + "\"}";
                        return true;
                    }
                }
            }
        }
        for (char const* rolePfx : { "switch role to ", "set role to ", "change role to ", "be " })
        {
            if (StartsWithInsensitive(lower, rolePfx))
            {
                std::string role = ToLowerCopy(CleanNaturalTarget(work.substr(std::strlen(rolePfx))));
                if (role.size() > 5 && role.compare(role.size() - 5, 5, " role") == 0)
                    role = TrimCopy(role.substr(0, role.size() - 5));
                if (role == "tank")
                {
                    outCmd.action = "strategy";
                    outCmd.arg = "+tank,+tank assist,-dps assist,+tank face,-behind";
                    return true;
                }
                if (role == "healer" || role == "heal")
                {
                    outCmd.action = "strategy";
                    outCmd.arg = "+heal,+dps assist,-tank assist,-tank face,-behind";
                    return true;
                }
                if (role == "dps")
                {
                    outCmd.action = "strategy";
                    outCmd.arg = "+dps,+dps assist,-tank assist,-tank face";
                    return true;
                }
            }
        }
        if (StartsWithInsensitive(lower, "follow "))
        {
            std::string const target = CleanNaturalTarget(work.substr(7));
            std::string const tl = ToLowerCopy(target);
            if (!target.empty() && tl != "me" && tl != "us" && tl != "master")
            {
                outCmd.action = "follow_target";
                outCmd.arg = "{\"target\":\"" + AzerothFriendShared::EscapeJsonString(target) + "\"}";
                return true;
            }
        }
        for (char const* invPfx : { "invite ", "group invite " })
        {
            if (StartsWithInsensitive(lower, invPfx))
            {
                std::string const player = CleanNaturalTarget(work.substr(std::strlen(invPfx)));
                std::string const pl = ToLowerCopy(player);
                if (pl == "me" || pl == "us")
                {
                    outCmd.action = "invite";
                    outCmd.arg.clear();
                    return true;
                }
                if (!player.empty())
                {
                    outCmd.action = "group_invite";
                    outCmd.arg = "{\"player\":\"" + AzerothFriendShared::EscapeJsonString(player) + "\"}";
                    return true;
                }
            }
        }
        for (char const* equipPfx : { "equip ", "put on ", "wear " })
        {
            if (StartsWithInsensitive(lower, equipPfx))
            {
                std::string const item = CleanNaturalTarget(work.substr(std::strlen(equipPfx)));
                std::string const itemLower = ToLowerCopy(item);
                if (!item.empty())
                {
                    if (itemLower == "upgrades" || itemLower == "best gear")
                    {
                        if (std::string(equipPfx) == "equip ")
                        {
                            outCmd.action = "equip_upgrades";
                            outCmd.arg.clear();
                            return true;
                        }
                        continue;
                    }
                    outCmd.action = "equip";
                    outCmd.arg = "{\"item\":\"" + AzerothFriendShared::EscapeJsonString(item) + "\"}";
                    return true;
                }
            }
        }
        for (char const* unequipPfx : { "unequip ", "take off " })
        {
            if (StartsWithInsensitive(lower, unequipPfx))
            {
                std::string const item = CleanNaturalTarget(work.substr(std::strlen(unequipPfx)));
                if (!item.empty())
                {
                    outCmd.action = "unequip";
                    outCmd.arg = isDigitsOnly(item)
                        ? ("{\"slot\":" + item + "}")
                        : ("{\"item\":\"" + AzerothFriendShared::EscapeJsonString(item) + "\"}");
                    return true;
                }
            }
        }
        for (char const* usePfx : { "use item ", "use " })
        {
            if (StartsWithInsensitive(lower, usePfx))
            {
                std::string const item = CleanNaturalTarget(work.substr(std::strlen(usePfx)));
                std::string const itemLower = ToLowerCopy(item);
                bool const isBareUse = (std::string(usePfx) == "use ");
                if (!item.empty() &&
                    (!isBareUse ||
                     (itemLower != "object" && itemLower != "nearby" &&
                      itemLower != "world object" && itemLower != "mount")))
                {
                    outCmd.action = "use_item";
                    outCmd.arg = "{\"item\":\"" + AzerothFriendShared::EscapeJsonString(item) + "\"}";
                    return true;
                }
            }
        }
        if (StartsWithInsensitive(lower, "craft "))
        {
            std::string rest = TrimCopy(work.substr(6));
            if (!rest.empty())
            {
                uint32 count = 1;
                size_t const sp = rest.find_last_of(' ');
                if (sp != std::string::npos)
                {
                    std::string const tail = TrimCopy(rest.substr(sp + 1));
                    if (isDigitsOnly(tail))
                    {
                        count = static_cast<uint32>(std::max(1, std::atoi(tail.c_str())));
                        rest = TrimCopy(rest.substr(0, sp));
                    }
                }
                if (!rest.empty())
                {
                    outCmd.action = "craft";
                    outCmd.arg = "{\"item\":\"" + AzerothFriendShared::EscapeJsonString(rest) +
                                 "\",\"count\":" + std::to_string(count) + "}";
                    return true;
                }
            }
        }
        if (StartsWithInsensitive(lower, "gather "))
        {
            std::string const kindRaw = TrimCopy(lower.substr(7));
            std::string kind;
            if (kindRaw == "herbs" || kindRaw == "herb" || kindRaw == "herbalism")
                kind = "herbalism";
            else if (kindRaw == "ore" || kindRaw == "mine" || kindRaw == "mining" || kindRaw == "veins")
                kind = "mining";
            else if (kindRaw == "skin" || kindRaw == "skinning")
                kind = "skinning";
            else if (kindRaw == "all")
                kind = "all";
            if (!kind.empty())
            {
                outCmd.action = "gather_start";
                outCmd.arg = "{\"kind\":\"" + kind + "\"}";
                return true;
            }
        }

        // 5. Attack with explicit GUID or named target
        for (char const* atkPrefix : { "attack ", "kill ", "hit ", "fight ", "focus on ", "focus " })
        {
            if (StartsWithInsensitive(lower, atkPrefix))
            {
                std::string rest = CleanNaturalTarget(work.substr(std::string(atkPrefix).size()));
                std::string const restLower = ToLowerCopy(rest);
                if (restLower == "my target" || restLower == "target" || restLower == "selected" ||
                    restLower == "this" || restLower == "this one" || restLower == "this mob" ||
                    restLower == "this enemy" || restLower == "this target" || restLower == "it" ||
                    restLower == "that" || restLower == "him" || restLower == "her" || restLower == "them")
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
                    bool const combatDirection = std::strcmp(atkPrefix, "attack ") == 0 ||
                        std::strcmp(atkPrefix, "kill ") == 0;
                    outCmd.action = combatDirection ? "combat_direction" : "attack_by_name";
                    if (!combatDirection || (restLower != "mobs" && restLower != "creatures" &&
                        restLower != "enemies" && restLower != "nearby creatures" && restLower != "nearby enemies"))
                        outCmd.arg = std::move(rest);
                    return true;
                }
                return false;
            }
        }

        // 5b. Heal / Cure / Cast / Taunt
        if (explicitlyAddressed && lower == "heal")
        {
            outCmd.action = "cast_on";
            outCmd.arg = "{\"spell\":\"__heal__\",\"target\":\"master\"}";
            return true;
        }
        if (StartsWithInsensitive(lower, "heal "))
        {
            std::string const rest = CleanNaturalTarget(work.substr(5));
            std::string const restLower = ToLowerCopy(rest);
            if (!rest.empty())
            {
                std::string targetSpec = rest;
                if (restLower == "me" || restLower == "us" || restLower == "master")
                    targetSpec = "master";
                else if (restLower == "self" || restLower == "yourself")
                    targetSpec = "self";
                else if (restLower == "tank" || restLower == "healer")
                    targetSpec = restLower;
                outCmd.action = "cast_on";
                outCmd.arg = "{\"spell\":\"__heal__\",\"target\":\"" + AzerothFriendShared::EscapeJsonString(targetSpec) + "\"}";
                return true;
            }
        }
        for (char const* cureWord : { "cure", "dispel", "cleanse", "decurse" })
        {
            std::string const cw(cureWord);
            if (lower == cw)
            {
                outCmd.action = "cure_target";
                outCmd.arg = "master";
                return true;
            }
            if (StartsWithInsensitive(lower, (cw + " ").c_str()))
            {
                std::string const rest = CleanNaturalTarget(work.substr(cw.size() + 1));
                std::string const restLower = ToLowerCopy(rest);
                std::string const toggleMode = ParseToggleModeWord(restLower);
                if (!toggleMode.empty())
                {
                    if (toggleMode == "on")
                    {
                        outCmd.action = "strategy";
                        outCmd.arg = "+cure";
                        return true;
                    }
                    if (toggleMode == "off")
                    {
                        outCmd.action = "strategy";
                        outCmd.arg = "-cure";
                        return true;
                    }
                    if (toggleMode == "toggle")
                    {
                        outCmd.action = "strategy";
                        outCmd.arg = "~cure";
                        return true;
                    }
                }
                if (!rest.empty())
                {
                    std::string targetSpec = rest;
                    if (restLower == "me" || restLower == "us" || restLower == "master")
                        targetSpec = "master";
                    else if (restLower == "self" || restLower == "yourself")
                        targetSpec = "self";
                    else if (restLower == "tank" || restLower == "healer")
                        targetSpec = restLower;
                    outCmd.action = "cure_target";
                    outCmd.arg = targetSpec;
                    return true;
                }
            }
        }
        if (StartsWithInsensitive(lower, "taunt "))
        {
            std::string const rest = CleanNaturalTarget(work.substr(6));
            std::string const restLower = ToLowerCopy(rest);
            if (restLower == "my target" || restLower == "target" || restLower == "selected" ||
                restLower == "this" || restLower == "this mob" || restLower == "it" || restLower == "that")
            {
                outCmd.action = "taunt_target";
                outCmd.arg.clear();
                return true;
            }
        }
        if (StartsWithInsensitive(lower, "cast "))
        {
            std::string rest = TrimCopy(work.substr(5));
            std::string restLower = ToLowerCopy(rest);
            size_t const onPos = restLower.rfind(" on ");
            if (onPos != std::string::npos && onPos > 0)
            {
                std::string const spellPart = TrimCopy(rest.substr(0, onPos));
                std::string const targetPart = CleanNaturalTarget(rest.substr(onPos + 4));
                std::string const targetLower = ToLowerCopy(targetPart);
                if (!spellPart.empty() && !targetPart.empty())
                {
                    if (targetLower == "my target" || targetLower == "target" || targetLower == "selected" ||
                        targetLower == "this" || targetLower == "it" || targetLower == "that")
                    {
                        outCmd.action = "cast";
                        outCmd.arg = "{\"spell\":\"" + AzerothFriendShared::EscapeJsonString(spellPart) + "\"}";
                        return true;
                    }
                    if (targetLower == "me" || targetLower == "us" || targetLower == "master" ||
                        targetLower == "self" || targetLower == "yourself" ||
                        targetLower == "tank" || targetLower == "healer")
                    {
                        std::string const mappedTarget = (targetLower == "me" || targetLower == "us")
                            ? "master" : ((targetLower == "yourself") ? "self" : targetLower);
                        outCmd.action = "cast_on";
                        outCmd.arg = "{\"spell\":\"" + AzerothFriendShared::EscapeJsonString(spellPart) +
                                     "\",\"target\":\"" + AzerothFriendShared::EscapeJsonString(mappedTarget) + "\"}";
                        return true;
                    }
                    // Named target (could be a friendly player or enemy; let cast_on try or fall through if hostile)
                    if (targetPart.find(' ') == std::string::npos)
                    {
                        outCmd.action = "cast_on";
                        outCmd.arg = "{\"spell\":\"" + AzerothFriendShared::EscapeJsonString(spellPart) +
                                     "\",\"target\":\"" + AzerothFriendShared::EscapeJsonString(targetPart) + "\"}";
                        return true;
                    }
                }
            }
            if (!rest.empty())
            {
                outCmd.action = "cast";
                outCmd.arg = "{\"spell\":\"" + AzerothFriendShared::EscapeJsonString(rest) + "\"}";
                return true;
            }
        }

        // 6. Grind / hunt with creature target name
        for (char const* grindPrefix : { "grind ", "hunt " })
        {
            if (StartsWithInsensitive(lower, grindPrefix))
            {
                std::string rest = CleanNaturalTarget(work.substr(std::string(grindPrefix).size()));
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
                return false;
            }
        }

        return false;
    }

    bool ClassifyChatStandingDirective(
        std::string const& msgLower,
        std::string const& parsedAction,
        std::string const& parsedArg,
        std::string& outKind,
        bool& outClear)
    {
        outKind.clear();
        outClear = false;

        if (!parsedAction.empty())
        {
            if (parsedAction == "stop" || parsedAction == "stay" || parsedAction == "stop_combat" ||
                parsedAction == "hunt_cancel" || parsedAction == "flee" || parsedAction == "runaway" ||
                parsedAction == "end_pull")
            {
                outClear = true;
                return true;
            }
            if (parsedAction == "strategy")
            {
                std::string const argLower = ToLowerCopy(parsedArg);
                if (argLower.find("+passive") != std::string::npos ||
                    argLower.find("-wander") != std::string::npos ||
                    argLower.find("-rpg") != std::string::npos)
                {
                    outClear = true;
                    return true;
                }
                if (argLower.find("+rpg quest") != std::string::npos)
                {
                    outKind = "quest";
                    return true;
                }
                if (argLower.find("+wander") != std::string::npos)
                {
                    outKind = "explore";
                    return true;
                }
            }
        }
        else
        {
            static char const* const kClearPhrases[] = {
                "stop grinding", "stop hunting", "cancel grind", "cancel hunt", "end hunt", "stop hunt",
                "stop combat", "stop attacking", "stop fighting", "stop patrolling", "stop wandering", "stop roaming",
                "stand down", "cease fire", "hold fire", "disengage", "combatstop", "back off",
                "be passive", "go passive", "passive mode", "chill out", "chill",
                "stay here", "stay put", "hold position", "wait here", "stop moving",
                "cancel all", "cancel orders", "halt", "stop", "cancel", "hold"
            };
            for (char const* phrase : kClearPhrases)
            {
                if (ContainsWholePhrase(msgLower, phrase))
                {
                    outClear = true;
                    return true;
                }
            }
            if (ContainsWholePhrase(msgLower, "stay") && !ContainsWholePhrase(msgLower, "stay close"))
            {
                outClear = true;
                return true;
            }
            if (ContainsWholePhrase(msgLower, "passive") &&
                !ContainsWholePhrase(msgLower, "exit passive") &&
                !ContainsWholePhrase(msgLower, "stop being passive") &&
                !ContainsWholePhrase(msgLower, "unpassive") &&
                msgLower.find("-passive") == std::string::npos)
            {
                outClear = true;
                return true;
            }
        }

        if (parsedAction == "attack_en_route")
        {
            outKind = "attack_en_route";
            return true;
        }

        static char const* const kEnRoutePhrases[] = {
            "attack mobs as we pass", "attack the mobs as we pass",
            "attack mobs as we past", "attack the mobs as we past",
            "attack mobs as we walk", "attack the mobs as we walk",
            "attack mobs along the way", "attack the mobs along the way",
            "kill mobs along the way", "kill the mobs along the way",
            "kill mobs as we pass", "kill the mobs as we pass",
            "kill mobs as we walk", "kill the mobs as we walk",
            "attack anything nearby", "attack nearby mobs",
            "clear mobs", "clear nearby mobs",
            "kill everything", "kill anything nearby",
            "kill nearby mobs", "kill all mobs", "attack everything"
        };
        for (char const* phrase : kEnRoutePhrases)
        {
            if (ContainsWholePhrase(msgLower, phrase))
            {
                outKind = "attack_en_route";
                return true;
            }
        }

        if (parsedAction == "combat_direction" || parsedAction == "grind" ||
            parsedAction == "grind_nearby" || parsedAction == "hunt_start")
        {
            outKind = "grind";
            return true;
        }
        for (char const* phrase : { "keep grinding", "grind mobs", "grind", "farm", "keep farming", "hunt", "keep hunting" })
        {
            if (ContainsWholePhrase(msgLower, phrase))
            {
                outKind = "grind";
                return true;
            }
        }

        if (parsedAction == "wander" || parsedAction == "roam_nearby" || parsedAction == "roam_explore" || parsedAction == "free")
        {
            outKind = "explore";
            return true;
        }
        for (char const* phrase : { "patrol", "explore", "roam", "wander" })
        {
            if (ContainsWholePhrase(msgLower, phrase))
            {
                outKind = "explore";
                return true;
            }
        }

        if (parsedAction == "quest_do" || parsedAction == "accept_all_quests" ||
            parsedAction == "accept_quest" || parsedAction == "turn_in_quest")
        {
            outKind = "quest";
            return true;
        }
        for (char const* phrase : { "do quests", "do quest", "go questing", "questing", "quest" })
        {
            if (ContainsWholePhrase(msgLower, phrase))
            {
                outKind = "quest";
                return true;
            }
        }

        if (parsedAction == "loot" || parsedAction == "loot_all" || parsedAction == "loot_sweep")
        {
            outKind = "loot";
            return true;
        }
        for (char const* phrase : { "loot everything", "loot all", "loot corpses", "loot bodies", "loot" })
        {
            if (ContainsWholePhrase(msgLower, phrase))
            {
                outKind = "loot";
                return true;
            }
        }

        if (parsedAction == "follow" || parsedAction == "follow_target" || parsedAction == "come" ||
            ContainsWholePhrase(msgLower, "follow me") || ContainsWholePhrase(msgLower, "follow") ||
            ContainsWholePhrase(msgLower, "come back") || ContainsWholePhrase(msgLower, "return to me") ||
            ContainsWholePhrase(msgLower, "back to me") || ContainsWholePhrase(msgLower, "come here") ||
            ContainsWholePhrase(msgLower, "come to me"))
        {
            outKind = "follow";
            return true;
        }

        return false;
    }

    void ApplyChatDirectiveToLiveState(
        uint32 botGuid,
        std::string const& channel,
        std::string const& msg,
        std::string const& msgLower,
        std::string const& parsedAction,
        std::string const& parsedArg,
        bool allowSet)
    {
        if (!sAFLiveState || !botGuid)
            return;

        sAFLiveState->RecordPastCommand(botGuid, "[" + channel + "] " + msg);

        std::string dirKind;
        bool shouldClear = false;
        if (!ClassifyChatStandingDirective(msgLower, parsedAction, parsedArg, dirKind, shouldClear))
            return;

        if (shouldClear)
            sAFLiveState->ClearStandingDirective(botGuid);
        else if (allowSet && !dirKind.empty())
            sAFLiveState->SetStandingDirective(botGuid, dirKind, msg);
    }

    bool IsDuplicateOwnerNaturalCommand(uint32 ownerGuid, std::string const& key)
    {
        static std::mutex s_cmdDedupMutex;
        static std::unordered_map<uint32, std::pair<std::string, std::chrono::steady_clock::time_point>> s_lastOwnerCmd;
        auto const now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(s_cmdDedupMutex);
        auto it = s_lastOwnerCmd.find(ownerGuid);
        if (it != s_lastOwnerCmd.end() && it->second.first == key &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.second).count() < 250)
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

        auto TryParseNaturalIntentFallback = [](std::string const& rawMsg,
                                                std::vector<std::string> const& ownedLower,
                                                ParsedNaturalCommand& out) -> bool
        {
            std::string lower = ToLowerCopy(rawMsg);
            // Strip leading/trailing whitespace & punctuation
            while (!lower.empty() && (lower.front() == ' ' || lower.front() == '\t'))
                lower.erase(lower.begin());
            while (!lower.empty() && (lower.back() == ' ' || lower.back() == '\t' || lower.back() == '.' || lower.back() == '!' || lower.back() == '?'))
                lower.pop_back();
            if (lower.empty())
                return false;

            // Optional leading bot name selector: "<botname>[,] <phrase>"
            for (auto const& nm : ownedLower)
            {
                if (!nm.empty() && lower.rfind(nm, 0) == 0 && lower.size() > nm.size())
                {
                    char nextCh = lower[nm.size()];
                    if (nextCh == ' ' || nextCh == ',' || nextCh == ':' || nextCh == '-')
                    {
                        out.targetCompanionLower = nm;
                        size_t pos = nm.size();
                        while (pos < lower.size() && (lower[pos] == ' ' || lower[pos] == ',' || lower[pos] == ':' || lower[pos] == '-'))
                            ++pos;
                        lower = lower.substr(pos);
                        break;
                    }
                }
            }

            // Skip negated phrases so we never trigger an unintended action.
            if (lower.find("don't ") != std::string::npos || lower.find("dont ") != std::string::npos ||
                lower.find("do not ") != std::string::npos || lower.find("stop roaming") != std::string::npos ||
                lower.find("stop exploring") != std::string::npos)
                return false;

            auto has = [&lower](char const* needle) -> bool {
                return lower.find(needle) != std::string::npos;
            };

            if (has("roam") || has("explore") || has("wander") || has("patrol") ||
                has("stroll") || has("walk around") || has("look around") ||
                has("hang out") || has("do your own thing") || has("be free"))
            {
                out.action = "roam_explore";
                out.arg.clear();
                return true;
            }
            if (has("go fish") || has("fishing") || has("catch fish"))
            {
                out.action = "pb_cmd";
                out.arg = "nc +fish,+free,-follow,-stay,-guard";
                return true;
            }
            if (has("gather") || has("mining") || has("herbalism") || has("forage") || has("go mine") || has("go herb"))
            {
                out.action = "pb_cmd";
                out.arg = "nc +gather,+free,-follow,-stay,-guard";
                return true;
            }
            if (has("do quest") || has("go quest") || has("questing") || has("accept quest"))
            {
                out.action = "rpg_do_quest";
                out.arg.clear();
                return true;
            }
            if (has("go grind") || has("start grind") || has("go hunt") || has("start hunt") || has("kill mobs"))
            {
                out.action = "grind";
                out.arg.clear();
                return true;
            }
            if (has("sit down") || has("take a break") || has("rest up") || has("eat and drink"))
            {
                out.action = "pb_cmd";
                out.arg = "nc +food,+sit";
                return true;
            }
            if (has("loot everything") || has("pick up loot") || has("loot around"))
            {
                out.action = "pb_cmd";
                out.arg = "add all loot";
                return true;
            }
            if (has("follow me") || has("come with me") || has("stick close"))
            {
                out.action = "follow";
                out.arg.clear();
                return true;
            }
            if (has("stay here") || has("wait here") || has("hold here") || has("guard here"))
            {
                out.action = "stay";
                out.arg.clear();
                return true;
            }
            if (has("stop moving") || has("stop everything") || lower == "halt")
            {
                out.action = "stop";
                out.arg.clear();
                return true;
            }
            if (has("mount up") || has("get on mount"))
            {
                out.action = "pb_cmd";
                out.arg = "d mount";
                return true;
            }
            return false;
        };

        ParsedNaturalCommand parsed;
        if (!TryParseOwnerNaturalChatCommand(msg, ownedNamesLower, parsed))
        {
            if (!TryParseNaturalIntentFallback(msg, ownedNamesLower, parsed))
                return false;
        }

        if (parsed.action == "attack_by_name")
        {
            std::string const cleanTarget = CleanNaturalTarget(parsed.arg);
            if (cleanTarget.empty())
                return false;
            Unit* selectedUnit = from->GetSelectedUnit();
            std::string const targetLower = ToLowerCopy(cleanTarget);
            if (selectedUnit && selectedUnit->IsAlive() && !from->IsFriendlyTo(selectedUnit) &&
                ToLowerCopy(selectedUnit->GetName()).find(targetLower) != std::string::npos)
            {
                parsed.action = "attack_my_target";
                parsed.arg.clear();
            }
            else
            {
                parsed.action = "attack";
                parsed.arg = "{\"target\":\"" + AzerothFriendShared::EscapeJsonString(cleanTarget) + "\"}";
            }
        }

        std::string const roleKey = parsed.hasRoleSelector
            ? AzerothFriendPartyOrders::TargetSelectorName(parsed.roleSelector)
            : "";
        std::string const dedupKey = channel + "|" + parsed.action + "|" + parsed.arg + "|" +
            parsed.targetCompanionLower + "|" + (parsed.targetAll ? "1" : "0") + "|" + roleKey + "|" +
            std::to_string(from->GetSelectionGuid().GetRawValue());
        if (IsDuplicateOwnerNaturalCommand(from->GetObjectGuid().GetCounter(), dedupKey))
            return true;

        auto notifyOwner = [&](std::string const& text) {
            ChatHandler(session).SendSysMessage(text.c_str());
        };

        if ((parsed.action == "trade_start" || parsed.action == "trade_cancel") &&
            (parsed.targetAll || parsed.hasRoleSelector))
        {
            notifyOwner("Azeroth Friend: Address a single companion to trade (e.g. '<Name>, trade').");
            return true;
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

        bool implicitBroadcast = false;
        std::vector<Player*> selectedBots;
        if (parsed.hasRoleSelector)
        {
            std::string dummyDeny;
            if (AzerothFriendPartyOrders::IsFanoutAllowedAction(parsed.action, dummyDeny))
            {
                int32 const rawMax = AzerothFriendCompat::GetConfigInt32("AzerothFriend.QueueMaxPerPlayer", 8);
                std::size_t const maxPerPlayer = static_cast<std::size_t>(std::max<int32>(1, std::min<int32>(32, rawMax)));
                std::string const queueArg = parsed.arg.empty() ? std::string("{}") : parsed.arg;
                AzerothFriendPartyOrders::RoleOrderResult const res =
                    AzerothFriendPartyOrders::DispatchRoleOrder(from, parsed.roleSelector, parsed.action, queueArg, maxPerPlayer);
                if (!res.accepted)
                {
                    notifyOwner("Azeroth Friend [Denied]: " + res.denyReason);
                    return true;
                }
                if (res.matchedCount == 0)
                {
                    ChatHandler(session).PSendSysMessage(
                        "Azeroth Friend [Role Order %s]: no verified owned bots matched.",
                        AzerothFriendPartyOrders::TargetSelectorName(parsed.roleSelector));
                    return true;
                }
                ChatHandler(session).PSendSysMessage(
                    "Azeroth Friend [Role Order %s -> %s]: matched=%u queued=%u failed=%u",
                    AzerothFriendPartyOrders::TargetSelectorName(parsed.roleSelector),
                    parsed.action.c_str(),
                    static_cast<unsigned>(res.matchedCount),
                    static_cast<unsigned>(res.queuedCount),
                    static_cast<unsigned>(res.failedCount));
                for (AzerothFriendPartyOrders::RoleOrderBotOutcome const& item : res.outcomes)
                {
                    if (item.queued)
                    {
                        ApplyChatDirectiveToLiveState(
                            item.guid.GetCounter(), channel, msg, ToLowerCopy(msg),
                            parsed.action, parsed.arg, true);
                    }
                    ChatHandler(session).PSendSysMessage(" - %s [%s]: %s (%s)",
                        item.name.c_str(),
                        item.roleSummary.c_str(),
                        item.status.c_str(),
                        item.detail.c_str());
                }
                return true;
            }

            AzerothFriendPartyOrders::PartyReadinessReport const report =
                AzerothFriendPartyOrders::EvaluatePartyReadiness(from, parsed.roleSelector);
            if (!report.authorized)
            {
                notifyOwner("Azeroth Friend [Denied]: " + report.denyReason);
                return true;
            }
            for (AzerothFriendPartyOrders::BotReadinessEntry const& entry : report.entries)
            {
                if (selectedBots.size() >= AzerothFriendPartyOrders::kMaxRoleOrderTargets)
                    break;
                Player* bot = sObjectAccessor.FindPlayer(entry.guid);
                if (!bot || bot == from || !bot->IsInWorld())
                    continue;
                if (requireProximity && !bot->IsWithinDistInMap(from, sAzerothFriendConfig->scanRadius))
                    continue;
                selectedBots.push_back(bot);
            }
            if (selectedBots.empty())
            {
                ChatHandler(session).PSendSysMessage(
                    "Azeroth Friend [Role Order %s]: no verified owned bots matched in range.",
                    AzerothFriendPartyOrders::TargetSelectorName(parsed.roleSelector));
                return true;
            }
            implicitBroadcast = (selectedBots.size() > 1);
        }
        else if (parsed.targetAll)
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
                bool const requireSingleCompanion =
                    parsed.action == "trade_start" || parsed.action == "trade_cancel" ||
                    parsed.action == "talk_to" || parsed.action == "accept_quest" ||
                    parsed.action == "accept_all_quests" || parsed.action == "repair" ||
                    parsed.action == "sell";
                if (requireSingleCompanion)
                {
                    notifyOwner("Azeroth Friend: Multiple companions active; address one by name (e.g. '<Name>, ...'), target them, or use 'all, ...'.");
                    return true;
                }
                selectedBots = inRangeOwned;
                implicitBroadcast = true;
            }
        }

        auto resolveFriendlyTarget = [&](Player* bot, std::string const& spec) -> Unit* {
            std::string const specLower = ToLowerCopy(spec);
            if (specLower.empty() || specLower == "master" || specLower == "me" || specLower == "us")
                return from;
            if (specLower == "self" || specLower == "yourself")
                return bot;
            if (specLower == "tank" || specLower == "healer")
            {
                AzerothFriendPartyOrders::TargetSelector sel = (specLower == "tank")
                    ? AzerothFriendPartyOrders::TargetSelector::Tank
                    : AzerothFriendPartyOrders::TargetSelector::Heal;
                AzerothFriendPartyOrders::PartyReadinessReport const rep =
                    AzerothFriendPartyOrders::EvaluatePartyReadiness(from, sel);
                for (auto const& entry : rep.entries)
                {
                    Player* member = sObjectAccessor.FindPlayer(entry.guid);
                    if (member && member->IsInWorld() && member->IsAlive() && member->GetMap() == bot->GetMap())
                        return member;
                }
                return nullptr;
            }
            if (Player* p = sObjectAccessor.FindPlayerByName(spec.c_str()))
            {
                if (p->IsInWorld() && p->IsAlive() && p->GetMap() == bot->GetMap())
                    return p;
            }
            return nullptr;
        };

        auto executeResolvedAction = [&](Player* bot, std::string& resultMessage, bool& suppressImplicitFail) -> bool {
            if (parsed.action == "combat_direction" || parsed.action == "attack_en_route")
            {
                bool const enRoute = parsed.action == "attack_en_route";
                std::string followMessage;
                if (enRoute && !AzerothFriendBotAdapter::ExecuteBotAction(from, bot, "follow", "", followMessage))
                {
                    resultMessage = followMessage;
                    return false;
                }
                if (!enRoute)
                    AzerothFriendHunt::CancelHuntForOrder(bot, "combat direction", false);

                std::vector<std::string> const names{parsed.arg.empty() ? "*" : parsed.arg};
                if (AzerothFriendBotController::AttackMultipleTargets(bot, {}, names, resultMessage, false))
                    return true;
                if (enRoute)
                    resultMessage = followMessage;
                return enRoute;
            }
            suppressImplicitFail = false;
            if (parsed.action == "pb_cmd")
            {
                bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, parsed.arg, from);
                resultMessage = ok ? ("executed '" + parsed.arg + "'.") : ("could not execute '" + parsed.arg + "'.");
                return ok;
            }
            if (parsed.action == "pb_rti_focus")
            {
                int const iconIdx = GetRtiIconIndex(parsed.arg);
                if (iconIdx >= 0)
                {
                    if (Group* grp = bot->GetGroup())
                    {
                        Unit* sel = from->GetSelectedUnit();
                        if (sel && sel->IsAlive() && !from->IsFriendlyTo(sel) &&
                            from->GetGroup() == grp &&
                            (grp->IsLeader(from->GetObjectGuid()) || grp->IsAssistant(from->GetObjectGuid())))
                        {
                            grp->SetTargetIcon(static_cast<uint8>(iconIdx), sel->GetObjectGuid());
                        }
                    }
                }
                bool const setRti = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "rti " + parsed.arg, from);
                bool const atkRti = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "attack rti", from);
                bool const ok = setRti || atkRti;
                resultMessage = ok ? ("focusing " + parsed.arg + ".") : ("failed to focus " + parsed.arg + ".");
                return ok;
            }
            if (parsed.action == "taunt_target")
            {
                suppressImplicitFail = true;
                Unit* target = from->GetSelectedUnit();
                if (!target || !target->IsAlive() || bot->IsFriendlyTo(target))
                    target = bot->GetSelectedUnit();
                if (!target || !target->IsAlive() || bot->IsFriendlyTo(target))
                    target = bot->GetVictim();
                if (!target || !target->IsAlive() || bot->IsFriendlyTo(target))
                {
                    resultMessage = "no live hostile target to taunt.";
                    return false;
                }
                static char const* const kTaunts[] = {
                    "Taunt", "Growl", "Mocking Blow", "Hand of Reckoning", "Challenging Shout", "Challenging Roar"
                };
                for (char const* spell : kTaunts)
                {
                    if (uint32 const spellId = AzerothFriendBotController::ResolveSpellId(bot, spell))
                    {
                        if (AzerothFriendBotController::CastSpell(bot, spellId, 0, target))
                        {
                            resultMessage = std::string("taunt dispatched (") + spell + ").";
                            return true;
                        }
                    }
                }
                resultMessage = "no ready taunt spell.";
                return false;
            }
            if (parsed.action == "cure_target")
            {
                suppressImplicitFail = true;
                Unit* target = resolveFriendlyTarget(bot, parsed.arg);
                if (!target || !target->IsAlive())
                {
                    resultMessage = "cure target unavailable.";
                    return false;
                }
                static char const* const kCures[] = {
                    "Cleanse", "Purify", "Dispel Magic", "Cleanse Spirit", "Abolish Disease",
                    "Cure Disease", "Abolish Poison", "Cure Poison", "Remove Lesser Curse",
                    "Remove Curse", "Cure Toxins"
                };
                for (char const* spell : kCures)
                {
                    if (uint32 const spellId = AzerothFriendBotController::ResolveSpellId(bot, spell))
                    {
                        if (AzerothFriendBotController::CastSpell(bot, spellId, 0, target))
                        {
                            resultMessage = std::string("cure dispatched (") + spell + " on " + target->GetName() + ").";
                            return true;
                        }
                    }
                }
                resultMessage = "no ready dispel/cleanse spell.";
                return false;
            }
            if (parsed.action == "revive" && bot->IsAlive())
            {
                suppressImplicitFail = true;
                bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, "revive targets");
                resultMessage = ok ? "revive targets dispatched." : "no dead targets or revive spell ready.";
                return ok;
            }
            if (parsed.action == "turnin_or_talk")
            {
                return AzerothFriendBotAdapter::ExecuteBotAction(from, bot, "talk_to", parsed.arg, resultMessage);
            }
            if (parsed.action == "cast_on" || parsed.action == "cast" ||
                parsed.action == "trainer_learn" || parsed.action == "talents" ||
                parsed.action == "hearthstone" || parsed.action == "healing_potion" ||
                parsed.action == "mana_potion" || parsed.action == "healthstone" ||
                parsed.action == "totem_preset")
            {
                suppressImplicitFail = true;
            }
            return AzerothFriendBotAdapter::ExecuteBotAction(from, bot, parsed.action, parsed.arg, resultMessage);
        };

        auto isThinkFirstTask = [](std::string const& act) -> bool
        {
            return act == "grind" || act == "grind_nearby" || act == "hunt_start" ||
                   act == "quest_do" || act == "goto_service" || act == "goto_zone" ||
                   act == "goto_mailbox";
        };
        auto isDirectOnlyControl = [](std::string const& act) -> bool
        {
            return act == "stop" || act == "stay" || act == "stop_combat" ||
                   act == "follow" || act == "come" || act == "summon" ||
                   act == "mount" || act == "dismount" || act == "talents" ||
                   act == "equip" || act == "unequip" || act == "use_item" ||
                   act == "role" || act == "autogear" || act == "equip_upgrades" ||
                   act == "hearthstone" || act == "leave" || act == "release" ||
                   act == "cancel" || act == "hunt_cancel" || act == "strategy";
        };

        bool const nativeThinkAvailable = (sAFNativeProvider && sAFNativeProvider->IsRunning() && sAzerothFriendConfig->nativeModeEnable);

        std::vector<std::pair<Player*, std::string>> failedImplicit;
        bool anySucceeded = false;
        for (Player* bot : selectedBots)
        {
            uint32 const botGuid = bot->GetObjectGuid().GetCounter();
            bool const combatDirection = parsed.action == "combat_direction" || parsed.action == "attack_en_route";
            std::string resultMessage;
            if (combatDirection)
            {
                if (!AzerothFriendBotAdapter::VerifyOwnedBot(from, bot, resultMessage))
                {
                    ChatHandler(session).PSendSysMessage("Azeroth Friend [%s]: %s", bot->GetName(), resultMessage.c_str());
                    continue;
                }
                if (AzerothFriendBotAdapter::HasNativeDungeonRun(bot))
                {
                    ChatHandler(session).PSendSysMessage(
                        "Azeroth Friend [%s]: A native dungeon run controls this companion.", bot->GetName());
                    continue;
                }
            }

            if (sAFDispatcher)
                sAFDispatcher->InterruptBotPlan(botGuid, "owner chat command", false);

            bool suppressImplicitFail = false;
            bool ok = false;
            bool routedToThinking = false;
            if (nativeThinkAvailable && isThinkFirstTask(parsed.action))
            {
                routedToThinking = true;
                ok = true;
                resultMessage = "Thinking on '" + msg + "'...";
            }
            else
            {
                ok = executeResolvedAction(bot, resultMessage, suppressImplicitFail);
                if (!ok && nativeThinkAvailable && !isDirectOnlyControl(parsed.action))
                {
                    routedToThinking = true;
                    ok = true;
                    resultMessage = "Routing through thinking for '" + msg + "'...";
                }
            }
            if (resultMessage.empty())
                resultMessage = ok ? (parsed.action + " completed.") : (parsed.action + " failed.");
            if (sAFLiveState)
                sAFLiveState->AppendMemoryEntry(botGuid, "command", from->GetName(), msg + " -> " + resultMessage);
            ApplyChatDirectiveToLiveState(botGuid, channel, msg, ToLowerCopy(msg), parsed.action, parsed.arg,
                                          ok || combatDirection);
            if (sAFNativeProvider)
                sAFNativeProvider->NotifyChatHeard(botGuid, channel, from->GetName(), msg, routedToThinking);
            (void)routedToThinking;
            if (ok)
                anySucceeded = true;
            if (implicitBroadcast && suppressImplicitFail && !ok)
                failedImplicit.emplace_back(bot, resultMessage);
            else
                ChatHandler(session).PSendSysMessage("Azeroth Friend [%s]: %s", bot->GetName(), resultMessage.c_str());
        }
        if (!anySucceeded)
        {
            for (auto const& item : failedImplicit)
                ChatHandler(session).PSendSysMessage("Azeroth Friend [%s]: %s", item.first->GetName(), item.second.c_str());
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
            if (IsDuplicateChat(botGuid, msg, fromIsBot ? 2000u : 250u))
                continue;

            if (fromIsBot && AzerothFriendBotController::IsBotClaimed(bot))
                continue;

            bool const isCommand = !fromIsBot && HasCommandIntent(msgLower, ToLowerCopy(bot->GetName()));

            if (isCommand && sAFDispatcher)
                sAFDispatcher->InterruptBotPlan(botGuid, "owner chat command", false);

            if (sAFLiveState)
            {
                sAFLiveState->AppendMemoryEntry(botGuid, isCommand ? "command" : "talk", from->GetName(), msg);
                if (isCommand)
                    ApplyChatDirectiveToLiveState(botGuid, channel, msg, msgLower, "", "", true);
            }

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

AzerothFriendPlayerScript::AzerothFriendPlayerScript()
    : PlayerScript("AzerothFriendPlayerScript", {
        PLAYERHOOK_ON_LOGIN,
        PLAYERHOOK_ON_LOGOUT,
        PLAYERHOOK_ON_BEFORE_SEND_CHAT_MESSAGE,
        PLAYERHOOK_ON_CHAT_SAY,
        PLAYERHOOK_ON_CHAT_YELL,
        PLAYERHOOK_ON_CHAT_WHISPER,
        PLAYERHOOK_ON_CHAT_GUILD,
        PLAYERHOOK_ON_CHAT_CHANNEL,
        PLAYERHOOK_ON_PLAYER_JUST_DIED,
        PLAYERHOOK_ON_CREATURE_KILL,
        PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST,
        PLAYERHOOK_ON_LEVEL_CHANGED
    })
{
    // Chat handling resolves owned bots and runs their APIs, which must happen
    // on the world thread. Let the core route every chat packet there instead
    // of running say/yell hooks on a map thread.
    sWorld.SetChatWorldThreadRequired(true);
}

void AzerothFriendPlayerScript::OnLogin(Player* player)
{
    if (!player)
        return;

    uint32 const lowGuid = player->GetObjectGuid().GetCounter();
    if (WorldSession* session = player->GetSession())
    {
        if (!session->IsHeadless())
            AzerothFriendBotQueue::PurgeForGuid(player->GetObjectGuid());
        else
            AzerothFriend::BrainPersistence::LoadBotState(lowGuid);
    }
}

void AzerothFriendPlayerScript::OnLogout(Player* player)
{
    if (!player)
        return;

    uint32 const lowGuid = player->GetObjectGuid().GetCounter();
    if (WorldSession* session = player->GetSession())
    {
        if (session->IsHeadless())
            AzerothFriend::BrainPersistence::SaveBotState(lowGuid);
    }

    AzerothFriendProfessions::ClearBot(lowGuid);
    AzerothFriendHunt::ClearBot(lowGuid);
    AzerothFriendBotController::CancelAttackPack(lowGuid);
    AzerothFriendNavHops::ClearBot(lowGuid);
    AzerothFriendBotQueue::PurgeForGuid(player->GetObjectGuid());
    AzerothFriend::PurgeFieldCommands(player->GetObjectGuid());
}

void AzerothFriendPlayerScript::OnBeforeSendChatMessage(Player* player, uint32& type, uint32& language, std::string& msg)
{
    (void)language;
    g_pendingPartyChat = PendingPartyChat{};
    if (!player || !sAzerothFriendConfig->enable)
        return;
    if (msg.empty())
    {
        // Core ChatHandler::ParseCommands asserts *text after this hook; route to silent noop command to avoid empty /say broadcast.
        msg = ".af noop";
        return;
    }
    if (type == CHAT_MSG_PARTY)
    {
        g_pendingPartyChat.senderGuid = player->GetObjectGuid().GetCounter();
        g_pendingPartyChat.message = msg;
    }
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
    PendingPartyChat pending;
    pending.senderGuid = g_pendingPartyChat.senderGuid;
    pending.message.swap(g_pendingPartyChat.message);
    g_pendingPartyChat.senderGuid = 0;

    bool const isParty = from && msg && pending.senderGuid != 0 &&
        pending.senderGuid == from->GetObjectGuid().GetCounter() &&
        pending.message == msg;
    HandleObservedChat(from, isParty ? "party" : "whisper", msg, false);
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
