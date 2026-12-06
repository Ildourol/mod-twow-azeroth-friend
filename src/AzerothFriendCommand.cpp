#include "AzerothFriendCommand.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendAutopilot.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendInspector.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendMonitor.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendPartyOrders.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendSnapshotMemory.h"
#include "Chat/Chat.h"
#include "Database/DatabaseEnv.h"
#include "Group/Group.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "World.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    bool gCommandRegistered = false;

    std::string ToLowerAscii(std::string value)
    {
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
    }

    std::string TakeWord(std::string& input)
    {
        size_t const begin = input.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos)
        {
            input.clear();
            return "";
        }
        size_t const end = input.find_first_of(" \t\r\n", begin);
        std::string word = input.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        input = (end == std::string::npos) ? "" : input.substr(end + 1);
        return word;
    }

    std::string TrimCopy(std::string const& input)
    {
        size_t const begin = input.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos)
            return "";
        size_t const end = input.find_last_not_of(" \t\r\n");
        return input.substr(begin, end - begin + 1);
    }

    std::string EscapeJsonString(std::string const& input)
    {
        std::string out;
        out.reserve(input.size());
        for (unsigned char ch : input)
        {
            switch (ch)
            {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (ch >= 0x20)
                        out += static_cast<char>(ch);
                    break;
            }
        }
        return out;
    }

    bool TryParseStrictUint32(std::string const& token, uint32& outVal)
    {
        if (token.empty() || token.size() > 10)
            return false;
        for (unsigned char ch : token)
        {
            if (!std::isdigit(ch))
                return false;
        }
        char* endPtr = nullptr;
        unsigned long long const parsed = std::strtoull(token.c_str(), &endPtr, 10);
        if (!endPtr || *endPtr != '\0' || parsed > std::numeric_limits<uint32>::max())
            return false;
        outVal = static_cast<uint32>(parsed);
        return true;
    }

    bool TryParseFiniteFloat(std::string const& token, float& outVal)
    {
        if (token.empty())
            return false;
        if (token.size() >= 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X'))
            return false;
        for (unsigned char ch : token)
        {
            if (!std::isdigit(ch) && ch != '+' && ch != '-' && ch != '.' && ch != 'e' && ch != 'E')
                return false;
        }
        try
        {
            size_t pos = 0;
            float const val = std::stof(token, &pos);
            if (pos != token.size() || !std::isfinite(val))
                return false;
            outVal = val;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    std::vector<std::string> SplitWords(std::string const& input)
    {
        std::vector<std::string> tokens;
        std::string rest = input;
        while (true)
        {
            std::string word = TakeWord(rest);
            if (word.empty())
                break;
            tokens.push_back(std::move(word));
        }
        return tokens;
    }

    bool IsSafeStrategyArg(std::string const& arg)
    {
        if (arg.empty() || arg.size() > 64)
            return false;
        for (unsigned char ch : arg)
        {
            if (std::isalnum(ch) || ch == '_' || ch == ' ' || ch == '+' || ch == '-' || ch == ',' || ch == '~')
                continue;
            return false;
        }
        return true;
    }

    std::string CanonicalRunAction(std::string const& rawAction)
    {
        std::string const lower = ToLowerAscii(rawAction);
        if (lower == "pullback")
            return "pull_back";
        if (lower == "endpull")
            return "end_pull";
        if (lower == "spreadreset")
            return "spread_reset";
        if (lower == "ccmark")
            return "cc_mark";
        if (lower == "focusskull")
            return "focus_skull";
        if (lower == "autocc")
            return "auto_cc";
        if (lower == "focusfire")
            return "focus_fire";
        if (lower == "stopcombat")
            return "stop_combat";
        if (lower == "eatdrink")
            return "eat_drink";
        if (lower == "grindnearby")
            return "grind_nearby";
        if (lower == "hunt")
            return "hunt_start";
        if (lower == "huntstatus")
            return "hunt_status";
        if (lower == "huntcancel")
            return "hunt_cancel";
        return lower;
    }

    char const* ActionUsageText(std::string const& action)
    {
        if (action == "move_to")
            return "move_to <x> <y> <z> [range]";
        if (action == "formation")
            return "formation <near|queue|chaos|circle|line|shield|arrow|melee|far|default|reset>";
        if (action == "stance")
            return "stance <near|tank|turnback|behind>";
        if (action == "attack")
            return "attack [guid|master]";
        if (action == "interrupt" || action == "focus_skull")
            return (action == "interrupt") ? "interrupt [guid]" : "focus_skull [guid]";
        if (action == "pull" || action == "pull_back")
            return (action == "pull")
                ? "pull [guid] [seconds 0..60] [ranged|body]"
                : "pull_back [guid] [seconds 0..60] [ranged|body]";
        if (action == "aoe" || action == "auto_cc" || action == "focus_fire" || action == "kite")
            return "aoe|auto_cc|focus_fire|kite [on|off|toggle]";
        if (action == "engage")
            return "engage";
        if (action == "spread")
            return "spread [distance 2..25] [step|on|off|stop|reset]";
        if (action == "spread_reset")
            return "spread_reset";
        if (action == "cc_mark")
            return "cc_mark [star|circle|diamond|triangle|moon|square|cross|skull]";
        if (action == "cast")
            return "cast <spellId|spellName> [targetGuid]";
        if (action == "strategy")
            return "strategy <spec>";
        if (action == "wait")
            return "wait <seconds 0..300>";
        if (action == "emote")
            return "emote <emote>";
        if (action == "say")
            return "say <text>";
        if (action == "open" || action == "interact" || action == "duel_start")
            return "open|interact|duel_start <guid>";
        if (action == "nearby_quests")
            return "nearby_quests [radius 5..60]";
        if (action == "accept_all_quests")
            return "accept_all_quests";
        if (action == "accept_quest" || action == "turn_in_quest")
            return "accept_quest|turn_in_quest <questId>";
        if (action == "quest_do")
            return "quest_do <questId>";
        if (action == "set_action_mode")
            return "set_action_mode <combat|travel|idle|social|automatic>";
        if (action == "goto_service")
            return "goto_service <service>";
        if (action == "goto_npc" || action == "goto_player")
            return "goto_npc|goto_player <name>";
        if (action == "goto_zone")
            return "goto_zone <zone>";
        if (action == "trade_set_item")
            return "trade_set_item <item> [count]";
        if (action == "trade_clear_item" || action == "disenchant")
            return "trade_clear_item|disenchant <item>";
        if (action == "trade_set_gold")
            return "trade_set_gold <gold> [copper]";
        if (action == "trade_link_items")
            return "trade_link_items [category]";
        if (action == "group_invite")
            return "group_invite <player>";
        if (action == "group_share")
            return "group_share [questId]";
        if (action == "ah_sell")
            return "ah_sell <item> <price>";
        if (action == "ah_buy")
            return "ah_buy <item> [price]";
        if (action == "fish_start")
            return "fish_start [duration_seconds 15..300]";
        if (action == "grind")
            return "grind [duration_seconds 15..600]";
        if (action == "grind_nearby")
            return "grind_nearby [radius 10..100]";
        if (action == "hunt_start")
            return "hunt_start [duration_seconds 15..600] [radius 10..100] [max_kills 1..50]";
        if (action == "hunt_status")
            return "hunt_status";
        if (action == "hunt_cancel")
            return "hunt_cancel";
        if (action == "repair_errand")
            return "repair_errand [budget_copper]";
        if (action == "sell_junk")
            return "sell_junk <preview_token>";
        return nullptr;
    }

    bool TryBuildNoArgJson(std::string const& action, std::string const& rawArg,
                           std::string& outQueueArg, std::string& outError)
    {
        if (!rawArg.empty())
        {
            outError = "Action '" + action + "' does not accept arguments.";
            return false;
        }
        outQueueArg = "{}";
        return true;
    }

    bool TryBuildPullParams(std::string const& action, std::string const& rawArg,
                            std::string& outQueueArg, std::string& outError)
    {
        if (rawArg.empty())
        {
            outQueueArg = "{}";
            return true;
        }

        uint32 guid = 0;
        bool hasGuid = false;
        uint32 seconds = 0;
        bool hasSeconds = false;
        std::string mode;

        for (std::string const& tok : SplitWords(rawArg))
        {
            std::string lower = ToLowerAscii(tok);
            size_t const eq = lower.find('=');
            if (eq != std::string::npos)
            {
                std::string const k = lower.substr(0, eq);
                std::string const v = lower.substr(eq + 1);
                if (k == "guid")
                {
                    if (!TryParseStrictUint32(v, guid) || guid == 0)
                    {
                        outError = "Invalid guid in " + action + ". Usage: " + ActionUsageText(action);
                        return false;
                    }
                    hasGuid = true;
                    continue;
                }
                if (k == "seconds" || k == "delay")
                {
                    if (!TryParseStrictUint32(v, seconds) || seconds > 60)
                    {
                        outError = std::string("Seconds must be in [0..60]. Usage: ") + ActionUsageText(action);
                        return false;
                    }
                    hasSeconds = true;
                    continue;
                }
                if (k == "mode")
                {
                    if (v != "ranged" && v != "body")
                    {
                        outError = std::string("Mode must be 'ranged' or 'body'. Usage: ") + ActionUsageText(action);
                        return false;
                    }
                    mode = v;
                    continue;
                }
                outError = "Unknown parameter '" + k + "'. Usage: " + ActionUsageText(action);
                return false;
            }

            if (lower == "ranged" || lower == "body")
            {
                if (!mode.empty())
                {
                    outError = std::string("Duplicate mode parameter. Usage: ") + ActionUsageText(action);
                    return false;
                }
                mode = lower;
                continue;
            }

            uint32 num = 0;
            if (!TryParseStrictUint32(lower, num))
            {
                outError = "Invalid argument '" + tok + "'. Usage: " + ActionUsageText(action);
                return false;
            }

            if (num <= 60 && !hasSeconds)
            {
                seconds = num;
                hasSeconds = true;
            }
            else if (num > 0 && !hasGuid)
            {
                guid = num;
                hasGuid = true;
            }
            else
            {
                outError = "Unexpected numeric argument '" + tok + "'. Usage: " + ActionUsageText(action);
                return false;
            }
        }

        std::ostringstream json;
        json << "{";
        bool first = true;
        if (hasGuid)
        {
            json << "\"guid\":" << guid;
            first = false;
        }
        if (hasSeconds)
        {
            if (!first) json << ",";
            json << "\"seconds\":" << seconds;
            first = false;
        }
        if (!mode.empty())
        {
            if (!first) json << ",";
            json << "\"mode\":\"" << mode << "\"";
        }
        json << "}";
        outQueueArg = json.str();
        return true;
    }

    bool TryBuildTypedActionPayload(std::string& actionName, std::string const& rawArg,
                                    std::string& outQueueArg, std::string& outError)
    {
        actionName = CanonicalRunAction(actionName);
        if (actionName.empty())
        {
            outError = "Action name is required.";
            return false;
        }

        if ((actionName == "playerbot_action" || actionName == "playerbot_command") &&
            !sAzerothFriendConfig->rawPassthroughEnable)
        {
            outError = "Raw playerbot passthrough is disabled.";
            return false;
        }

        if (actionName == "ah_look")
        {
            outError = "ah_look is disabled: TortoiseBots AhAction does not support auction house queries.";
            return false;
        }

        AzerothFriendActionRegistry::ActionInfo const* info = AzerothFriendActionRegistry::Find(actionName);
        if (!info)
        {
            outError = "Unknown action '" + actionName + "'. Use .azerothfriend catalog to list supported actions.";
            return false;
        }

        std::string const trimmed = TrimCopy(rawArg);
        if (!trimmed.empty() && trimmed.front() == '{')
        {
            if (trimmed.back() != '}')
            {
                outError = "Malformed JSON object argument.";
                return false;
            }
            if (actionName == "attack")
            {
                std::string const compact = ToLowerAscii(trimmed);
                if (compact.find("\"master_target\"") != std::string::npos && compact.find("true") != std::string::npos)
                {
                    actionName = "attack_my_target";
                    outQueueArg = "{}";
                    return true;
                }
                size_t const gpos = compact.find("\"guid\"");
                if (gpos != std::string::npos)
                {
                    size_t const colon = compact.find(':', gpos + 6);
                    if (colon != std::string::npos)
                    {
                        std::string rest = compact.substr(colon + 1);
                        size_t const start = rest.find_first_of("0123456789");
                        if (start != std::string::npos)
                        {
                            size_t const end = rest.find_first_not_of("0123456789", start);
                            std::string const numStr = rest.substr(start, end == std::string::npos ? std::string::npos : end - start);
                            uint32 guid = 0;
                            if (TryParseStrictUint32(numStr, guid) && guid > 0)
                            {
                                outQueueArg = numStr;
                                return true;
                            }
                        }
                    }
                }
                outError = "Usage: .azerothfriend run <botName> attack [guid|master]";
                return false;
            }
            if (actionName == "strategy")
            {
                outError = "strategy expects a strategy spec (e.g. +dps,-aoe), not JSON.";
                return false;
            }
            outQueueArg = trimmed;
            return true;
        }

        if (actionName == "follow" || actionName == "stay" || actionName == "stop" ||
            actionName == "come" || actionName == "guard" || actionName == "free" ||
            actionName == "flee" || actionName == "mount" || actionName == "dismount" ||
            actionName == "attack_my_target" || actionName == "stop_combat" || actionName == "end_pull" ||
            actionName == "engage" || actionName == "spread_reset" ||
            actionName == "eat_drink" || actionName == "food" || actionName == "drink" ||
            actionName == "rebuff" || actionName == "ready" || actionName == "release" ||
            actionName == "revive" || actionName == "campfire_cook" || actionName == "racial" ||
            actionName == "goto_hunt" || actionName == "goto_mailbox" ||
            actionName == "duel_accept" || actionName == "duel_decline" ||
            actionName == "trade" || actionName == "trade_start" ||
            actionName == "trade_accept" || actionName == "trade_cancel" ||
            actionName == "group_accept" || actionName == "group_decline" ||
            actionName == "fish_status" || actionName == "fish_cancel" ||
            actionName == "hunt_status" || actionName == "hunt_cancel" ||
            actionName == "sell_junk_preview" || actionName == "accept_all_quests")
        {
            return TryBuildNoArgJson(actionName, trimmed, outQueueArg, outError);
        }

        if (actionName == "grind")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            uint32 seconds = 0;
            if (!TryParseStrictUint32(trimmed, seconds) || seconds < 15 || seconds > 600)
            {
                outError = "Usage: .azerothfriend run <botName> grind [duration_seconds 15..600]";
                return false;
            }
            outQueueArg = "{\"duration_seconds\":" + std::to_string(seconds) + "}";
            return true;
        }

        if (actionName == "grind_nearby")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            float radius = 0.0f;
            if (!TryParseFiniteFloat(trimmed, radius) || radius < 10.0f || radius > 100.0f)
            {
                outError = "Usage: .azerothfriend run <botName> grind_nearby [radius 10..100]";
                return false;
            }
            std::ostringstream json;
            json << "{\"radius\":" << radius << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "hunt_start")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() > 3)
            {
                outError = "Usage: .azerothfriend run <botName> hunt_start [duration_seconds 15..600] [radius 10..100] [max_kills 1..50]";
                return false;
            }
            uint32 seconds = 0;
            if (!TryParseStrictUint32(tokens[0], seconds) || seconds < 15 || seconds > 600)
            {
                outError = "hunt_start duration_seconds must be in 15..600.";
                return false;
            }
            std::ostringstream json;
            json << "{\"duration_seconds\":" << seconds;
            if (tokens.size() >= 2)
            {
                float radius = 0.0f;
                if (!TryParseFiniteFloat(tokens[1], radius) || radius < 10.0f || radius > 100.0f)
                {
                    outError = "hunt_start radius must be in 10..100.";
                    return false;
                }
                json << ",\"radius\":" << radius;
            }
            if (tokens.size() == 3)
            {
                uint32 kills = 0;
                if (!TryParseStrictUint32(tokens[2], kills) || kills < 1 || kills > 50)
                {
                    outError = "hunt_start max_kills must be in 1..50.";
                    return false;
                }
                json << ",\"max_kills\":" << kills;
            }
            json << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "fish_start")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            uint32 seconds = 0;
            if (!TryParseStrictUint32(trimmed, seconds) || seconds < 15 || seconds > 300)
            {
                outError = "Usage: .azerothfriend run <botName> fish_start [duration_seconds 15..300]";
                return false;
            }
            outQueueArg = "{\"duration_seconds\":" + std::to_string(seconds) + "}";
            return true;
        }

        if (actionName == "repair_errand")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            uint32 budget = 0;
            if (!TryParseStrictUint32(trimmed, budget))
            {
                outError = "Usage: .azerothfriend run <botName> repair_errand [budget_copper]";
                return false;
            }
            outQueueArg = "{\"budget_copper\":" + std::to_string(budget) + "}";
            return true;
        }

        if (actionName == "sell_junk")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> sell_junk <preview_token>";
                return false;
            }
            outQueueArg = "{\"token\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "attack")
        {
            if (trimmed.empty())
            {
                actionName = "attack_my_target";
                outQueueArg = "{}";
                return true;
            }
            std::string const lower = ToLowerAscii(trimmed);
            if (lower == "master" || lower == "target")
            {
                actionName = "attack_my_target";
                outQueueArg = "{}";
                return true;
            }
            uint32 guid = 0;
            if (!TryParseStrictUint32(trimmed, guid) || guid == 0)
            {
                outError = "Usage: .azerothfriend run <botName> attack [guid|master]";
                return false;
            }
            outQueueArg = trimmed;
            return true;
        }

        if (actionName == "strategy")
        {
            if (!IsSafeStrategyArg(trimmed))
            {
                outError = "Usage: .azerothfriend run <botName> strategy <spec>";
                return false;
            }
            outQueueArg = trimmed;
            return true;
        }

        if (actionName == "move_to")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() < 3 || tokens.size() > 4)
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            float x = 0.0f, y = 0.0f, z = 0.0f, range = 2.0f;
            if (!TryParseFiniteFloat(tokens[0], x) ||
                !TryParseFiniteFloat(tokens[1], y) ||
                !TryParseFiniteFloat(tokens[2], z) ||
                (tokens.size() == 4 && (!TryParseFiniteFloat(tokens[3], range) || range <= 0.0f)))
            {
                outError = "move_to requires finite x y z and optional positive range.";
                return false;
            }
            std::ostringstream json;
            json << "{\"x\":" << x << ",\"y\":" << y << ",\"z\":" << z;
            if (tokens.size() == 4)
                json << ",\"range\":" << range;
            json << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "formation")
        {
            std::string const form = ToLowerAscii(trimmed);
            if (form != "near" && form != "queue" && form != "chaos" && form != "circle" &&
                form != "line" && form != "shield" && form != "arrow" && form != "melee" &&
                form != "far" && form != "default" && form != "reset")
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            outQueueArg = "{\"formation\":\"" + form + "\"}";
            return true;
        }

        if (actionName == "stance")
        {
            std::string stance = ToLowerAscii(trimmed);
            if (stance == "turn")
                stance = "turnback";
            if (stance != "near" && stance != "tank" && stance != "turnback" && stance != "behind")
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            outQueueArg = "{\"stance\":\"" + stance + "\"}";
            return true;
        }

        if (actionName == "interrupt" || actionName == "focus_skull")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            uint32 guid = 0;
            if (!TryParseStrictUint32(trimmed, guid) || guid == 0)
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            outQueueArg = "{\"guid\":" + std::to_string(guid) + "}";
            return true;
        }

        if (actionName == "pull" || actionName == "pull_back")
            return TryBuildPullParams(actionName, trimmed, outQueueArg, outError);

        if (actionName == "spread")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() > 2)
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            bool hasDist = false;
            float dist = 0.0f;
            std::string mode;
            for (std::string const& tok : tokens)
            {
                std::string const low = ToLowerAscii(tok);
                if (low == "step" || low == "on" || low == "off" || low == "stop" || low == "reset")
                {
                    if (!mode.empty())
                    {
                        outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                        return false;
                    }
                    mode = low;
                }
                else
                {
                    if (hasDist || !TryParseFiniteFloat(tok, dist) || dist < 2.0f || dist > 25.0f)
                    {
                        outError = "spread distance must be between 2 and 25 yards.";
                        return false;
                    }
                    hasDist = true;
                }
            }
            std::ostringstream oss;
            oss << "{";
            bool firstField = true;
            if (hasDist)
            {
                oss << "\"distance\":" << dist;
                firstField = false;
            }
            if (!mode.empty())
            {
                if (!firstField)
                    oss << ",";
                oss << "\"mode\":\"" << mode << "\"";
            }
            oss << "}";
            outQueueArg = oss.str();
            return true;
        }

        if (actionName == "cc_mark")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            std::string const mark = ToLowerAscii(trimmed);
            if (mark != "star" && mark != "circle" && mark != "diamond" && mark != "triangle" &&
                mark != "moon" && mark != "square" && mark != "cross" && mark != "skull")
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            outQueueArg = "{\"mark\":\"" + mark + "\"}";
            return true;
        }

        if (actionName == "aoe" || actionName == "auto_cc" ||
            actionName == "focus_fire" || actionName == "kite")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            std::string const mode = ToLowerAscii(trimmed);
            if (mode != "on" && mode != "off" && mode != "toggle")
            {
                outError = "Usage: .azerothfriend run <botName> " + actionName + " [on|off|toggle]";
                return false;
            }
            outQueueArg = "{\"mode\":\"" + mode + "\"}";
            return true;
        }

        if (actionName == "cast")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            uint32 targetGuid = 0;
            size_t spellTokenCount = tokens.size();
            if (tokens.size() >= 2 && TryParseStrictUint32(tokens.back(), targetGuid) && targetGuid > 0)
                --spellTokenCount;

            std::string spellPart;
            for (size_t i = 0; i < spellTokenCount; ++i)
            {
                if (i > 0)
                    spellPart += ' ';
                spellPart += tokens[i];
            }

            uint32 spellId = 0;
            std::ostringstream json;
            json << "{";
            if (spellTokenCount == 1 && TryParseStrictUint32(spellPart, spellId) && spellId > 0)
                json << "\"spellid\":" << spellId;
            else
                json << "\"spell\":\"" << EscapeJsonString(spellPart) << "\"";
            if (targetGuid > 0)
                json << ",\"guid\":" << targetGuid;
            json << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "wait")
        {
            uint32 secs = 0;
            if (!TryParseStrictUint32(trimmed, secs) || secs > 300)
            {
                outError = "Usage: .azerothfriend run <botName> wait <seconds 0..300>";
                return false;
            }
            outQueueArg = "{\"seconds\":" + std::to_string(secs) + "}";
            return true;
        }

        if (actionName == "open" || actionName == "interact" || actionName == "duel_start")
        {
            uint32 guid = 0;
            if (!TryParseStrictUint32(trimmed, guid) || guid == 0)
            {
                outError = "Usage: .azerothfriend run <botName> " + actionName + " <guid>";
                return false;
            }
            outQueueArg = "{\"guid\":" + std::to_string(guid) + "}";
            return true;
        }

        if (actionName == "nearby_quests")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            float radius = 0.0f;
            if (!TryParseFiniteFloat(trimmed, radius) || radius < 5.0f || radius > 60.0f)
            {
                outError = "Usage: .azerothfriend run <botName> nearby_quests [radius 5..60]";
                return false;
            }
            std::ostringstream json;
            json << "{\"radius\":" << radius << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "accept_quest" || actionName == "turn_in_quest")
        {
            uint32 questId = 0;
            if (!TryParseStrictUint32(trimmed, questId) || questId == 0)
            {
                outError = "Usage: .azerothfriend run <botName> " + actionName + " <questId>";
                return false;
            }
            outQueueArg = "{\"id\":" + std::to_string(questId) + "}";
            return true;
        }

        if (actionName == "quest_do")
        {
            uint32 questId = 0;
            if (!TryParseStrictUint32(trimmed, questId) || questId == 0)
            {
                outError = "Usage: .azerothfriend run <botName> quest_do <questId>";
                return false;
            }
            outQueueArg = "{\"quest_id\":" + std::to_string(questId) + "}";
            return true;
        }

        if (actionName == "set_action_mode")
        {
            std::string mode;
            if (!AzerothFriendAiControl::NormalizeOwnerActionMode(trimmed, mode))
            {
                outError = "Usage: .azerothfriend run <botName> set_action_mode <combat|travel|idle|social|automatic>";
                return false;
            }
            outQueueArg = "{\"mode\":\"" + mode + "\"}";
            return true;
        }

        if (actionName == "goto_service" || actionName == "goto_npc" ||
            actionName == "goto_player" || actionName == "goto_zone")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            char const* key = (actionName == "goto_service") ? "service"
                            : (actionName == "goto_zone") ? "zone" : "name";
            outQueueArg = std::string("{\"") + key + "\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "group_invite")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> group_invite <player>";
                return false;
            }
            outQueueArg = "{\"player\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "group_share")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            uint32 questId = 0;
            if (!TryParseStrictUint32(trimmed, questId) || questId == 0)
            {
                outError = "Usage: .azerothfriend run <botName> group_share [questId]";
                return false;
            }
            outQueueArg = "{\"quest_id\":" + std::to_string(questId) + "}";
            return true;
        }

        if (actionName == "trade_set_gold")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.empty() || tokens.size() > 2)
            {
                outError = "Usage: .azerothfriend run <botName> trade_set_gold <gold> [copper]";
                return false;
            }
            uint32 gold = 0, copper = 0;
            if (!TryParseStrictUint32(tokens[0], gold) ||
                (tokens.size() == 2 && !TryParseStrictUint32(tokens[1], copper)))
            {
                outError = "Usage: .azerothfriend run <botName> trade_set_gold <gold> [copper]";
                return false;
            }
            outQueueArg = "{\"gold\":" + std::to_string(gold) + ",\"copper\":" + std::to_string(copper) + "}";
            return true;
        }

        if (actionName == "trade_set_item")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> trade_set_item <item> [count]";
                return false;
            }
            uint32 count = 1;
            size_t itemTokens = tokens.size();
            if (tokens.size() >= 2 && TryParseStrictUint32(tokens.back(), count) && count > 0)
                --itemTokens;
            std::string item;
            for (size_t i = 0; i < itemTokens; ++i)
            {
                if (i > 0) item += ' ';
                item += tokens[i];
            }
            outQueueArg = "{\"item\":\"" + EscapeJsonString(item) + "\",\"count\":" + std::to_string(count) + "}";
            return true;
        }

        if (actionName == "trade_link_items")
        {
            outQueueArg = trimmed.empty()
                ? "{}"
                : ("{\"category\":\"" + EscapeJsonString(trimmed) + "\"}");
            return true;
        }

        if (actionName == "ah_sell")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() < 2)
            {
                outError = "Usage: .azerothfriend run <botName> ah_sell <item> <price>";
                return false;
            }
            std::string const& price = tokens.back();
            std::string item;
            for (size_t i = 0; i + 1 < tokens.size(); ++i)
            {
                if (i > 0) item += ' ';
                item += tokens[i];
            }
            outQueueArg = "{\"item\":\"" + EscapeJsonString(item) + "\",\"price\":\"" + EscapeJsonString(price) + "\"}";
            return true;
        }

        if (actionName == "ah_buy")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> ah_buy <item> [price]";
                return false;
            }
            if (tokens.size() >= 2)
            {
                uint32 priceNum = 0;
                std::string const& last = tokens.back();
                if (TryParseStrictUint32(last, priceNum))
                {
                    std::string item;
                    for (size_t i = 0; i + 1 < tokens.size(); ++i)
                    {
                        if (i > 0) item += ' ';
                        item += tokens[i];
                    }
                    outQueueArg = "{\"item\":\"" + EscapeJsonString(item) + "\",\"price\":\"" + EscapeJsonString(last) + "\"}";
                    return true;
                }
            }
            outQueueArg = "{\"item\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        // Preserve default handling for remaining curated actions (emote, say, disenchant, trade_clear_item, etc.).
        outQueueArg = trimmed;
        return true;
    }

    bool IsModuleEnabled()
    {
        return sAzerothFriendConfig->enable || AzerothFriendCompat::GetConfigBool("AzerothFriend.Enable", false);
    }

    bool ValidateNetworkedInWorldPlayer(ChatHandler* handler, char const* cmdName, WorldSession*& sessionOut, Player*& playerOut)
    {
        if (!handler)
            return false;

        sessionOut = handler->GetSession();
        if (!sessionOut)
        {
            handler->PSendSysMessage("Command '%s' cannot be used from the console.", cmdName);
            return false;
        }

        if (sessionOut->IsHeadless() || !sessionOut->HasNetworkTransport())
        {
            handler->PSendSysMessage("Command '%s' is available only to active networked human players.", cmdName);
            return false;
        }

        playerOut = sessionOut->GetPlayer();
        if (!playerOut || !playerOut->IsInWorld() || playerOut->GetSession() != sessionOut)
        {
            handler->PSendSysMessage("Command '%s' requires an active in-world player character.", cmdName);
            return false;
        }

        return true;
    }

    bool ValidateDeveloperSession(ChatHandler* handler, char const* cmdName, bool requireNetworkedInWorld, WorldSession*& sessionOut, Player*& playerOut)
    {
        if (!handler)
            return false;

        sessionOut = handler->GetSession();
        if (!sessionOut)
        {
            handler->PSendSysMessage("Command '%s' cannot be used from the console.", cmdName);
            return false;
        }

        if (sessionOut->GetSecurity() < SEC_DEVELOPER)
        {
            handler->SendSysMessage("You do not have permission to use this command.");
            return false;
        }

        if (requireNetworkedInWorld && (sessionOut->IsHeadless() || !sessionOut->HasNetworkTransport()))
        {
            handler->PSendSysMessage("Command '%s' requires an active network session.", cmdName);
            return false;
        }

        playerOut = sessionOut->GetPlayer();
        if (!playerOut || (requireNetworkedInWorld && !playerOut->IsInWorld()))
        {
            handler->PSendSysMessage(requireNetworkedInWorld
                ? "Command '%s' requires an active in-world player character."
                : "Command '%s' requires an active in-game player character.", cmdName);
            return false;
        }

        return true;
    }

    Player* ResolveVerifiedOwnedBot(ChatHandler* handler, Player* issuer, std::string const& botName, std::string& denyReason)
    {
        Player* bot = AzerothFriendBotAdapter::FindOwnedBotByName(issuer, botName, denyReason);
        if (!bot)
            return nullptr;

        if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, denyReason) ||
            !AzerothFriendShared::CanControl(issuer, bot))
        {
            if (denyReason.empty())
                denyReason = "Conjunctive human-master ownership check failed.";
            return nullptr;
        }

        return bot;
    }

    char const* ClassifyPartyContext(Player const* player)
    {
        Group const* group = player->GetGroup();
        if (!group)
            return "solo";
        if (group->isBGGroup())
            return "battleground";
        if (group->isRaidGroup())
            return "raid";
        return "party";
    }

    char const* GetFixedGuideAdvice(char const* context)
    {
        if (std::strcmp(context, "battleground") == 0)
            return "Azeroth Friend Guide [battleground]: You are in a battleground. Prioritize map objectives, callouts, and coordinated team pushes.";
        if (std::strcmp(context, "raid") == 0)
            return "Azeroth Friend Guide [raid]: You are in a raid. Follow raid assignments, positioning calls, and encounter readiness checks.";
        if (std::strcmp(context, "party") == 0)
            return "Azeroth Friend Guide [party]: You are in a party. Coordinate pull order, crowd control, and healer mana with your group.";
        return "Azeroth Friend Guide [solo]: You are currently solo. Use solo pacing, clear pulls, and safe recovery between encounters.";
    }

    bool HandleStatus(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend", false, session, player))
            return handler != nullptr;

        bool const enabled = IsModuleEnabled();
        bool const botCtrl = AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false);
        bool const botCompiled = AzerothFriendBotAdapter::IsBotSupportCompiled();

        handler->PSendSysMessage("Azeroth Friend: [%s]", enabled ? "Enabled" : "Disabled");
        handler->PSendSysMessage("Bot Integration: [%s] (Compiled: %s, BotControl: %s)",
            (botCompiled && botCtrl) ? "Active" : "Disabled",
            botCompiled ? "Yes" : "No",
            botCtrl ? "Enabled" : "Disabled");
        handler->PSendSysMessage("Debug: [%s] | Snapshots: %u | QueueMaxPerPlayer: %d",
            sAzerothFriendConfig->debug ? "ON" : "OFF",
            AzerothFriend::SnapshotMemory::Instance().GetTotalSnapshots(),
            AzerothFriendCompat::GetConfigInt32("AzerothFriend.QueueMaxPerPlayer", 8));
        auto* native = sAFNativeProvider;
        auto const diagnostics = native->GetDiagnostics();
        handler->SendSysMessage(fmt::format(
            "Native planner: {} | Eligible bots: {} | Requests: {} | Valid responses: {} | Failed responses: {}",
            native->IsRunning() ? "running" : "stopped", diagnostics.eligibleBots, diagnostics.requestsScheduled,
            diagnostics.validResponses, diagnostics.failedResponses).c_str());
        return true;
    }

    bool HandleContext(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend context", true, session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend Context: %s", ClassifyPartyContext(player));
        return true;
    }

    bool HandleGuide(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend guide", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        handler->SendSysMessage(GetFixedGuideAdvice(ClassifyPartyContext(player)));
        return true;
    }

    bool HandleBots(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend bots", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::vector<AzerothFriendBotAdapter::OwnedBotSummary> const bots = AzerothFriendBotAdapter::ListOwnedBots(player);
        Monitor_SendRoster(player);
        if (bots.empty())
        {
            handler->SendSysMessage("Azeroth Friend Bots: none verified under your current human ownership.");
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend Bots (%u):", static_cast<unsigned>(bots.size()));
        for (AzerothFriendBotAdapter::OwnedBotSummary const& b : bots)
        {
            handler->PSendSysMessage(" - %s [%s, %s]",
                b.name.c_str(),
                b.alive ? "Alive" : "Dead",
                b.inCombat ? "Combat" : "Idle");
        }
        return true;
    }

    bool HandleBotAction(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend bot", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const action = TakeWord(input);
        std::string const actionArg = TrimCopy(input);
        if (botName.empty() || action.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend bot <name> <status|follow|stay|attack|stop|strategy> [arg]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        int32 const rawMax = AzerothFriendCompat::GetConfigInt32("AzerothFriend.QueueMaxPerPlayer", 8);
        std::size_t const maxPerPlayer = static_cast<std::size_t>(std::max<int32>(1, std::min<int32>(32, rawMax)));
        std::string queueErr;
        if (!AzerothFriendBotQueue::Enqueue(bot->GetObjectGuid(), player->GetObjectGuid(), action, actionArg, maxPerPlayer, queueErr))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", queueErr.c_str());
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend [Queued]: %s -> %s", bot->GetName(), action.c_str());
        return true;
    }

    bool EnsureNativeCompanion(Player* owner, Player* bot)
    {
        if (!owner || !bot)
            return false;

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        uint32 const ownerGuid = owner->GetObjectGuid().GetCounter();
        AzerothFriend::BotControlRecord control;
        if (sAFLiveState && sAFLiveState->GetBotControl(botGuid, control) && control.masterGuid == ownerGuid)
            return true;

        std::string const botName = AzerothFriendShared::EscapeSqlString(bot->GetName());
        std::string const ownerName = AzerothFriendShared::EscapeSqlString(owner->GetName());
        if (!CharacterDatabase.DirectPExecute(
            "INSERT INTO azeroth_friend_bots (bot_guid,bot_name,master_guid,master_name,action_mode,autonomy_enabled) "
            "VALUES (%u,'%s',%u,'%s','automatic',1) ON DUPLICATE KEY UPDATE "
            "master_name=IF(COALESCE(master_guid,0)=0,VALUES(master_name),master_name), "
            "control_revision=control_revision+IF(COALESCE(master_guid,0)=0,1,0), "
            "master_guid=IF(COALESCE(master_guid,0)=0,VALUES(master_guid),master_guid)",
            botGuid, botName.c_str(), ownerGuid, ownerName.c_str()))
            return false;

        std::unique_ptr<QueryResult> result(CharacterDatabase.PQuery(
            "SELECT master_guid, COALESCE(action_mode,'automatic'), autonomy_enabled, control_revision, "
            "COALESCE(current_goal,''), COALESCE(long_term_goal,''), COALESCE(goal_status,'paused'), "
            "enabled, bridge_enabled "
            "FROM azeroth_friend_bots WHERE bot_guid=%u", botGuid));
        if (!result)
            return false;
        Field* f = result->Fetch();
        if (f[0].GetUInt32() != ownerGuid)
            return false;

        if (sAFLiveState)
        {
            control.botGuid = botGuid;
            control.botName = bot->GetName();
            control.masterGuid = ownerGuid;
            std::string const dbMode = f[1].GetCppString();
            control.actionMode = dbMode.empty() ? "automatic" : dbMode;
            control.autonomyEnabled = f[2].GetBool();
            control.controlRevision = f[3].GetUInt32();
            control.currentGoal = f[4].GetCppString();
            control.longTermGoal = f[5].GetCppString();
            control.goalStatus = f[6].GetCppString();
            control.enabled = f[7].GetBool();
            control.bridgeEnabled = f[8].GetBool();
            sAFLiveState->UpsertBotControl(control);
            sAFLiveState->RefreshBotControlAsync();
        }
        return true;
    }

    bool HandleMode(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend mode", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string mode;
        if (botName.empty() || !AzerothFriendAiControl::NormalizeOwnerActionMode(TakeWord(input), mode))
        {
            handler->SendSysMessage("Syntax: .azerothfriend mode <botName> <combat|travel|idle|social|automatic>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        if (!EnsureNativeCompanion(player, bot))
        {
            handler->SendSysMessage("Azeroth Friend [Denied]: Could not bind the companion record to this owner.");
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        sAFDispatcher->InterruptBotPlan(botGuid, "owner changed action mode", false);
        bool const enableAuto = (mode == "automatic");
        if (!CharacterDatabase.DirectPExecute(
            enableAuto
                ? "UPDATE azeroth_friend_bots SET action_mode='%s',autonomy_enabled=1,control_revision=control_revision+1 WHERE bot_guid=%u AND master_guid=%u"
                : "UPDATE azeroth_friend_bots SET action_mode='%s',control_revision=control_revision+1 WHERE bot_guid=%u AND master_guid=%u",
            mode.c_str(), botGuid, player->GetObjectGuid().GetCounter()))
        {
            handler->SendSysMessage("Azeroth Friend [Denied]: Could not save the mode change.");
            return true;
        }
        bool const applied = AzerothFriendAiControl::ApplyOwnerMode(bot, mode);
        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord control;
            if (!sAFLiveState->GetBotControl(botGuid, control))
            {
                control.botGuid = botGuid;
                control.botName = bot->GetName();
                control.masterGuid = player->GetObjectGuid().GetCounter();
                control.enabled = true;
            }
            control.actionMode = mode;
            if (enableAuto)
                control.autonomyEnabled = true;
            sAFLiveState->UpsertBotControl(control);
        }
        AzerothFriendShared::InvalidateControl(bot, false);
        if (sAFEnvironment)
            sAFEnvironment->BroadcastTelemetry(bot, player);
        if (!applied)
        {
            handler->SendSysMessage("Azeroth Friend [Denied]: Mode saved, but the live bot AI is unavailable.");
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend [Mode]: %s -> %s", bot->GetName(), mode.c_str());
        return true;
    }

    bool HandleMemory(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend memory", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const note = TrimCopy(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend memory <botName> [clear|<note>]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        if (!sAFLiveState)
        {
            handler->SendSysMessage("Azeroth Friend [Memory]: Live state service is unavailable.");
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        if (note.empty())
        {
            std::string const summary = sAFLiveState->GetMemorySummary(botGuid);
            std::vector<AzerothFriend::CompanionMemoryEntry> const entries = sAFLiveState->GetMemoryEntries(botGuid, 12);
            handler->PSendSysMessage("Azeroth Friend [Memory] %s: %s",
                bot->GetName(), summary.empty() ? "(empty)" : summary.c_str());
            for (auto const& entry : entries)
            {
                handler->PSendSysMessage("  [%s] %s%s%s",
                    entry.kind.c_str(),
                    entry.speaker.empty() ? "" : entry.speaker.c_str(),
                    entry.speaker.empty() ? "" : ": ",
                    entry.text.c_str());
            }
            return true;
        }

        if (ToLowerAscii(note) == "clear")
        {
            sAFLiveState->ClearMemoryLog(botGuid);
            if (sAFEnvironment)
                sAFEnvironment->BroadcastGoalTelemetry(bot, player);
            handler->PSendSysMessage("Azeroth Friend [Memory]: %s memory log cleared.", bot->GetName());
            return true;
        }

        sAFLiveState->AppendMemoryEntry(botGuid, "talk", player->GetName(), note);
        if (sAFEnvironment)
            sAFEnvironment->BroadcastGoalTelemetry(bot, player);
        handler->PSendSysMessage("Azeroth Friend [Memory]: %s <- %s", bot->GetName(), note.c_str());
        return true;
    }

    struct PersonalityPresetEntry
    {
        char const* key;
        char const* text;
    };

    static PersonalityPresetEntry const kPersonalityPresets[] = {
        { "default",   "A helpful and courageous adventurer with a touch of dry humor" },
        { "stoic",     "Stoic, disciplined, and protective; speaks concisely and prioritizes tactical readiness." },
        { "cheerful",  "Warm, optimistic, and encouraging; keeps morale high and celebrates small victories." },
        { "scholarly", "Curious, analytical, and methodical; observes surroundings carefully and favors measured decisions." },
        { "gruff",     "Blunt, battle-hardened, and pragmatic; wastes no words and values grit over ceremony." },
        { "playful",   "Lighthearted, witty, and adventurous; enjoys banter while staying loyal in a fight." }
    };

    char const* FindPersonalityPreset(std::string const& key)
    {
        for (PersonalityPresetEntry const& entry : kPersonalityPresets)
        {
            if (key == entry.key)
                return entry.text;
        }
        return nullptr;
    }

    void SendPersonalityPresetList(ChatHandler* handler)
    {
        handler->SendSysMessage("Azeroth Friend [Personality Presets]:");
        for (PersonalityPresetEntry const& entry : kPersonalityPresets)
            handler->PSendSysMessage("  %s: %s", entry.key, entry.text);
        handler->SendSysMessage("Usage: .azerothfriend personality <botName> <preset> | .azerothfriend personality <botName>");
    }

    bool HandlePersonality(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend personality", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const arg1 = TakeWord(input);
        std::string const presetKey = ToLowerAscii(TakeWord(input));
        std::string const arg1Lower = ToLowerAscii(arg1);
        if (arg1.empty() || arg1Lower == "list" || arg1Lower == "presets")
        {
            SendPersonalityPresetList(handler);
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, arg1, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        if (presetKey.empty())
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
                ("SELECT COALESCE(personality,'') FROM azeroth_friend_bots WHERE bot_guid = " + std::to_string(botGuid)).c_str()));
            if (res)
            {
                std::string const current = (*res)[0].GetCppString();
                handler->PSendSysMessage("Azeroth Friend [Personality]: %s -> %s",
                                         bot->GetName(),
                                         current.empty() ? "(default)" : current.c_str());
            }
            else
            {
                handler->PSendSysMessage("Azeroth Friend [Personality]: %s has no persisted personality record.", bot->GetName());
            }
            return true;
        }

        if (presetKey == "list" || presetKey == "presets")
        {
            SendPersonalityPresetList(handler);
            return true;
        }

        char const* presetText = FindPersonalityPreset(presetKey);
        if (!presetText)
        {
            handler->PSendSysMessage(
                "Azeroth Friend [Personality]: Unknown preset '%s'. Available: default, stoic, cheerful, scholarly, gruff, playful.",
                presetKey.c_str());
            return true;
        }

        if (!EnsureNativeCompanion(player, bot))
        {
            handler->SendSysMessage("Azeroth Friend [Denied]: Could not bind the companion record to this owner.");
            return true;
        }
        std::ostringstream sql;
        sql << "UPDATE azeroth_friend_bots SET personality = '" << AzerothFriendShared::EscapeSqlString(presetText)
            << "', control_revision = control_revision + 1 WHERE bot_guid = " << botGuid
            << " AND master_guid = " << player->GetObjectGuid().GetCounter();
        CharacterDatabase.Execute(sql.str().c_str());
        AzerothFriendShared::InvalidateControl(bot, false);

        handler->PSendSysMessage("Azeroth Friend [Personality]: %s -> %s (%s)", bot->GetName(), presetKey.c_str(), presetText);
        return true;
    }

    bool HandleAutonomy(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend autonomy", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const stateArg = ToLowerAscii(TakeWord(input));
        if (botName.empty() || (stateArg != "on" && stateArg != "off" && stateArg != "status" && !stateArg.empty()))
        {
            handler->SendSysMessage("Syntax: .azerothfriend autonomy <botName> <on|off|status>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        if (stateArg.empty() || stateArg == "status")
        {
            AzerothFriend::BotControlRecord control;
            bool const active = sAFLiveState && sAFLiveState->GetBotControl(botGuid, control) && control.autonomyEnabled;
            handler->PSendSysMessage("Azeroth Friend [Autonomy]: %s -> %s", bot->GetName(), active ? "ON" : "OFF");
            std::string const status = sAFNativeProvider->DescribeCompanion(bot, player);
            handler->PSendSysMessage("Azeroth Friend [Planner]: %s - %s", bot->GetName(), status.c_str());
            return true;
        }

        if (!EnsureNativeCompanion(player, bot))
        {
            handler->SendSysMessage("Azeroth Friend [Denied]: Could not bind the companion record to this owner.");
            return true;
        }
        bool const enableAutonomy = (stateArg == "on");
        if (!CharacterDatabase.DirectPExecute(
            "UPDATE azeroth_friend_bots SET autonomy_enabled = %u, control_revision = control_revision + 1 "
            "WHERE bot_guid = %u AND master_guid = %u",
            enableAutonomy ? 1u : 0u, botGuid, player->GetObjectGuid().GetCounter()))
        {
            handler->SendSysMessage("Azeroth Friend [Denied]: Could not save the autonomy change.");
            return true;
        }
        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord control;
            if (!sAFLiveState->GetBotControl(botGuid, control))
            {
                control.botGuid = botGuid;
                control.botName = bot->GetName();
                control.masterGuid = player->GetObjectGuid().GetCounter();
                control.enabled = true;
            }
            control.autonomyEnabled = enableAutonomy;
            sAFLiveState->UpsertBotControl(control);
        }
        AzerothFriendShared::InvalidateControl(bot, false);
        if (sAFEnvironment)
            sAFEnvironment->BroadcastGoalTelemetry(bot, player);

        handler->PSendSysMessage("Azeroth Friend [Autonomy]: %s -> %s", bot->GetName(), enableAutonomy ? "ON" : "OFF");
        return true;
    }

    bool HandleAutopilot(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend autopilot", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const modeArg = ToLowerAscii(TakeWord(input));
        if (botName.empty() || (modeArg != "on" && modeArg != "off" && modeArg != "auto" && modeArg != "status" && !modeArg.empty()))
        {
            handler->SendSysMessage("Syntax: .azerothfriend autopilot <botName> <on|off|auto|status>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        if (modeArg.empty() || modeArg == "status")
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
                ("SELECT mode FROM azeroth_friend_autopilot WHERE bot_guid = " + std::to_string(botGuid)).c_str()));
            uint8 const modeVal = res ? res->Fetch()[0].GetUInt8() : 0;
            char const* label = (modeVal == 1) ? "ON" : (modeVal == 2 ? "OFF" : "AUTO");
            handler->PSendSysMessage("Azeroth Friend [Autopilot]: %s -> %s", bot->GetName(), label);
            return true;
        }

        uint8 const modeVal = (modeArg == "on") ? 1 : (modeArg == "off" ? 2 : 0);
        std::ostringstream sql;
        sql << "INSERT INTO azeroth_friend_autopilot (bot_guid, mode) VALUES (" << botGuid << ", " << uint32(modeVal)
            << ") ON DUPLICATE KEY UPDATE mode = VALUES(mode)";
        CharacterDatabase.Execute(sql.str().c_str());

        if ((modeArg == "on" || modeArg == "off") && Autopilot_IsActive())
        {
            Autopilot_MonitorCommand(player, modeArg, bot->GetName());
            Monitor_SendRoster(player);
        }

        handler->PSendSysMessage("Azeroth Friend [Autopilot]: %s -> %s", bot->GetName(), ToLowerAscii(modeArg).c_str());
        return true;
    }

    bool HandleMonitor(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend monitor", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string payload;
        if (input.find('\t') != std::string::npos)
        {
            payload = TrimCopy(input);
        }
        else
        {
            std::string word = TakeWord(input);
            while (!word.empty())
            {
                if (!payload.empty())
                    payload.push_back('\t');
                payload += word;
                word = TakeWord(input);
            }
        }

        if (payload.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend monitor <HELLO|LIST|PAGE|WATCH|UNWATCH|GOTO|CMD> ...");
            return true;
        }

        Monitor_HandleCommand(player, payload);
        return true;
    }

    bool HandleDebug(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend debug", false, session, player))
            return handler != nullptr;

        std::string input = args ? args : "";
        std::string const stateArg = ToLowerAscii(TakeWord(input));
        if (stateArg == "on")
        {
            sAzerothFriendConfig->debug = true;
            handler->PSendSysMessage("Azeroth Friend Debug: [%s]", sAzerothFriendConfig->debug ? "ON" : "OFF");
            return true;
        }
        if (stateArg == "off")
        {
            sAzerothFriendConfig->debug = false;
            handler->PSendSysMessage("Azeroth Friend Debug: [%s]", sAzerothFriendConfig->debug ? "ON" : "OFF");
            return true;
        }
        if (stateArg == "clear")
        {
            AzerothFriendShared::ClearDiagnostics();
            handler->SendSysMessage("Azeroth Friend Diagnostics cleared.");
            return true;
        }
        if (stateArg == "errors")
        {
            auto const entries = AzerothFriendShared::GetRecentDiagnostics(20, 0);
            if (entries.empty())
            {
                handler->SendSysMessage("Azeroth Friend Diagnostics: none.");
                return true;
            }
            handler->PSendSysMessage("Azeroth Friend Recent Diagnostics (%zu):", entries.size());
            for (auto const& e : entries)
            {
                handler->PSendSysMessage(" [%s] [%s] bot=%u %s",
                    e.level.c_str(), e.category.c_str(), e.botGuid, e.message.c_str());
            }
            return true;
        }
        if (!stateArg.empty() && stateArg != "status")
        {
            handler->SendSysMessage("Syntax: .azerothfriend debug [errors|clear|on|off|status]");
            return true;
        }

        auto const recent = AzerothFriendShared::GetRecentDiagnostics(5, 0);
        handler->PSendSysMessage("Azeroth Friend Debug: [%s] (recent diagnostics: %zu)",
            sAzerothFriendConfig->debug ? "ON" : "OFF", recent.size());
        return true;
    }

    bool HandleReload(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend reload", false, session, player))
            return handler != nullptr;

        sWorld.LoadConfigSettings(true);
        sAzerothFriendConfig->Load();
        handler->PSendSysMessage("Azeroth Friend config reloaded. Enable=[%s] BotControl=[%s]",
            IsModuleEnabled() ? "1" : "0",
            AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false) ? "1" : "0");
        return true;
    }

    bool HandleControl(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* owner = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend control", session, owner))
            return handler != nullptr;

        std::string input = args ? args : "";
        std::string const name = TakeWord(input);
        std::string const mode = ToLowerAscii(TakeWord(input));
        if (name.empty() || (mode != "automatic" && mode != "manual") || !TrimCopy(input).empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend control <botName> <automatic|manual>");
            return true;
        }

        bool const automatic = mode == "automatic";
        if (!IsModuleEnabled() || (automatic && !sAzerothFriendConfig->autonomyEnable))
        {
            handler->SendSysMessage("Azeroth Friend control mode is disabled on this server.");
            return true;
        }

        std::string reason;
        Player* bot = ResolveVerifiedOwnedBot(handler, owner, name, reason);
        if (!bot || !EnsureNativeCompanion(owner, bot))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s",
                reason.empty() ? "Could not bind the companion to this owner." : reason.c_str());
            return true;
        }

        uint32 const guid = bot->GetObjectGuid().GetCounter();
        uint32 const ownerGuid = owner->GetObjectGuid().GetCounter();
        bool const autopilot = Autopilot_IsActive();
        if ((autopilot && !CharacterDatabase.DirectPExecute(
                "INSERT IGNORE INTO azeroth_friend_autopilot (bot_guid,mode) VALUES (%u,0)", guid)) ||
            !(autopilot ? CharacterDatabase.DirectPExecute(
                "UPDATE azeroth_friend_bots b JOIN azeroth_friend_autopilot a ON a.bot_guid=b.bot_guid "
                "SET b.autonomy_enabled=%u,b.bridge_enabled=%u,b.action_mode=IF(%u,'automatic',b.action_mode),"
                "b.control_revision=b.control_revision+1,a.mode=%u WHERE b.bot_guid=%u AND b.master_guid=%u",
                automatic, automatic, automatic, automatic ? 1u : 2u, guid, ownerGuid)
            : CharacterDatabase.DirectPExecute(
                "UPDATE azeroth_friend_bots SET autonomy_enabled=%u,bridge_enabled=%u,"
                "action_mode=IF(%u,'automatic',action_mode),control_revision=control_revision+1 "
                "WHERE bot_guid=%u AND master_guid=%u", automatic, automatic, automatic, guid, ownerGuid)))
        {
            handler->SendSysMessage("Azeroth Friend [Denied]: Could not save the control mode.");
            return true;
        }

        sAFDispatcher->InterruptBotPlan(guid, "Owner changed control mode", false);
        if (automatic)
            AzerothFriendBotController::ReleaseBot(bot);
        else if (!AzerothFriendBotController::ClaimBot(bot))
        {
            AzerothFriendShared::InvalidateControl(bot, false);
            handler->SendSysMessage("Azeroth Friend paused automation but could not take manual control.");
            return true;
        }

        if (autopilot)
            Autopilot_MonitorCommand(owner, automatic ? "on" : "off", bot->GetName());

        AzerothFriend::BotControlRecord control;
        if (sAFLiveState->GetBotControl(guid, control))
        {
            control.autonomyEnabled = automatic;
            control.bridgeEnabled = automatic;
            if (automatic)
                control.actionMode = "automatic";
            sAFLiveState->UpsertBotControl(control);
        }
        sAFLiveState->RequestFullRefresh(guid);
        sAFLiveState->RefreshBotControlAsync();
        if (sAFEnvironment)
        {
            sAFEnvironment->BroadcastTelemetry(bot, owner);
            sAFEnvironment->BroadcastGoalTelemetry(bot, owner);
        }
        Monitor_SendRoster(owner);
        handler->PSendSysMessage("Azeroth Friend [Control]: %s -> %s.", bot->GetName(),
            automatic ? "Full Automation" : "Manual Control");
        return true;
    }

    bool HandleClaim(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend claim", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend claim <botName>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        sAFDispatcher->InterruptBotPlan(botGuid, "Owner claimed bot", false);
        if (!AzerothFriendBotController::ClaimBot(bot))
        {
            handler->SendSysMessage("Azeroth Friend could not claim the companion.");
            return true;
        }
        CharacterDatabase.PExecute("UPDATE azeroth_friend_bots SET bridge_enabled=0, autonomy_enabled=0, "
            "control_revision=control_revision+1 WHERE bot_guid=%u", botGuid);
        sAFLiveState->RequestFullRefresh(botGuid);
        sAFLiveState->RefreshBotControlAsync();
        handler->PSendSysMessage("Azeroth Friend [Claimed]: %s (bridge disconnected, autonomy paused).", bot->GetName());
        return true;
    }

    bool HandleRelease(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend release", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend release <botName>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        AzerothFriendBotController::ReleaseBot(bot);
        CharacterDatabase.PExecute("UPDATE azeroth_friend_bots SET bridge_enabled=1, autonomy_enabled=0, "
            "control_revision=control_revision+1 WHERE bot_guid=%u", botGuid);
        sAFLiveState->RequestFullRefresh(botGuid);
        sAFLiveState->RefreshBotControlAsync();
        handler->PSendSysMessage("Azeroth Friend [Released]: %s (bridge connected).", bot->GetName());
        return true;
    }

    bool HandleSuggest(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend suggest", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string scope = ToLowerAscii(TakeWord(input));
        if (scope.empty())
            scope = "both";
        if (botName.empty() || !TrimCopy(input).empty() ||
            (scope != "both" && scope != "short" && scope != "long" && scope != "actions"))
        {
            handler->SendSysMessage("Syntax: .azerothfriend suggest <botName> [both|short|long|actions]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s",
                denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        if (sAzerothFriendConfig->nativeModeEnable ||
            (!sAzerothFriendConfig->sqlCompatibilityMode && !sAFLiveState->GetStatus().bridgeAuthorized))
        {
            EnsureNativeCompanion(player, bot);
            sAFEnvironment->BroadcastNativeSuggestions(bot, player, scope);
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        uint32 const ownerGuid = player->GetObjectGuid().GetCounter();
        AzerothFriend::BotControlRecord control;
        if (!sAFLiveState->GetBotControl(botGuid, control) || !control.enabled || !control.bridgeEnabled ||
            control.masterGuid != ownerGuid ||
            (!sAzerothFriendConfig->sqlCompatibilityMode && !sAFLiveState->GetStatus().bridgeAuthorized))
        {
            EnsureNativeCompanion(player, bot);
            sAFEnvironment->BroadcastNativeSuggestions(bot, player, scope);
            return true;
        }

        std::string ownerName = player->GetName();
        CharacterDatabase.escape_string(ownerName);
        bool const submitted = CharacterDatabase.PExecute(
            "INSERT INTO azeroth_friend_events (bot_guid,event_type,priority,source_guid,source_name,payload_json,status) "
            "SELECT bot_guid,'player_command',1,master_guid,'%s',"
            "CONCAT('{\"text\":\"suggest %s\",\"channel\":\"whisper\",\"request_revision\":',control_revision,'}'),'pending' "
            "FROM azeroth_friend_bots WHERE bot_guid=%u AND master_guid=%u AND enabled=1 AND bridge_enabled=1 "
            "AND control_revision=%u", ownerName.c_str(), scope.c_str(), botGuid, ownerGuid, control.controlRevision);
        handler->SendSysMessage(submitted ? "Azeroth Friend submitted the suggestion request."
                                          : "Azeroth Friend could not submit the suggestion request.");
        return true;
    }

    bool HandleInspect(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend inspect", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend inspect <botName>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        EnsureNativeCompanion(player, bot);
        sAFEnvironment->BroadcastTelemetry(bot, player);
        handler->PSendSysMessage("Azeroth Friend [Inspect]: Telemetry dispatched for %s.", bot->GetName());
        return true;
    }

    bool HandleThinking(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend thinking", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const cadence = ToLowerAscii(TakeWord(input));
        if (!cadence.empty() && cadence != "status")
        {
            if (cadence != "low" && cadence != "normal" && cadence != "high")
            {
                handler->SendSysMessage("Syntax: .azerothfriend thinking [low|normal|high|status]");
                return true;
            }
            sAzerothFriendConfig->SetThinkingCadence(cadence);
        }

        handler->PSendSysMessage("Azeroth Friend Thinking Cadence: %s (%us)",
            sAzerothFriendConfig->thinkingCadence.c_str(),
            sAzerothFriendConfig->GetThinkingCadenceSeconds());
        return true;
    }

    void PrintRunUsageSummary(ChatHandler* handler)
    {
        handler->SendSysMessage("Syntax: .azerothfriend run <botName> <action> [args]");
        handler->SendSysMessage("Movement: follow, stay, stop, come, guard, free, flee, mount, dismount, move_to <x> <y> <z> [range], formation <near|queue|chaos|circle|line|shield|arrow|melee|far|default|reset>, stance <near|tank|turnback|behind>");
        handler->SendSysMessage("Tactics: attack [guid|master], attack_my_target, stop_combat, interrupt [guid], focus_skull [guid], cast <spellId|name> [guid], racial | [owner] pull/pull_back [guid] [0..60] [ranged|body], end_pull, engage, spread [2..25] [step|on|off|stop|reset], spread_reset, cc_mark [mark], aoe/auto_cc/focus_fire/kite [on|off|toggle], strategy <spec>");
        handler->SendSysMessage("Recovery: eat_drink, food, drink, rebuff, campfire_cook | [owner] ready, release, revive");
        handler->SendSysMessage("Professions & Errands [owner]: fish_start [15..300], fish_status, fish_cancel, repair_errand [budget_copper], sell_junk_preview, sell_junk <token>");
        handler->SendSysMessage("Quests [owner]: nearby_quests [5..60], accept_quest <id>, accept_all_quests, turn_in_quest <id> | .azerothfriend quests <botName> [nearby [5..60] | accept <id> | accept_all]");
        handler->SendSysMessage("Bounded Hunt: grind [15..600], grind_nearby [10..100] | .azerothfriend hunt <botName> [start [15..600] [10..100] [1..50] | status | cancel]");
        handler->SendSysMessage("Party & Role Orders: .azerothfriend party_ready [@role] | .azerothfriend order <@all|@tank|@heal|@dps|@melee|@ranged> <action> [args] | .azerothfriend cancel <bot|@role> [all|queue|plan|fishing|errands|hunt]");
        handler->SendSysMessage("Discover more: .azerothfriend catalog <movement|tactics|recovery|queued|owner|actionName>");
    }

    bool ExecuteRoleOrderHelper(ChatHandler* handler, Player* player,
                                AzerothFriendPartyOrders::TargetSelector selector,
                                std::string action, std::string const& actionArg)
    {
        std::string queueArg;
        std::string parseError;
        if (!TryBuildTypedActionPayload(action, actionArg, queueArg, parseError))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", parseError.c_str());
            return true;
        }

        int32 const rawMax = AzerothFriendCompat::GetConfigInt32("AzerothFriend.QueueMaxPerPlayer", 8);
        std::size_t const maxPerPlayer = static_cast<std::size_t>(std::max<int32>(1, std::min<int32>(32, rawMax)));
        AzerothFriendPartyOrders::RoleOrderResult const res =
            AzerothFriendPartyOrders::DispatchRoleOrder(player, selector, action, queueArg, maxPerPlayer);
        if (!res.accepted)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", res.denyReason.c_str());
            return true;
        }

        if (res.matchedCount == 0)
        {
            handler->PSendSysMessage("Azeroth Friend [Role Order %s]: no verified owned bots matched.",
                AzerothFriendPartyOrders::TargetSelectorName(selector));
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend [Role Order %s -> %s]: matched=%u queued=%u failed=%u",
            AzerothFriendPartyOrders::TargetSelectorName(selector),
            action.c_str(),
            static_cast<unsigned>(res.matchedCount),
            static_cast<unsigned>(res.queuedCount),
            static_cast<unsigned>(res.failedCount));
        for (AzerothFriendPartyOrders::RoleOrderBotOutcome const& item : res.outcomes)
        {
            handler->PSendSysMessage(" - %s [%s]: %s (%s)",
                item.name.c_str(),
                item.roleSummary.c_str(),
                item.status.c_str(),
                item.detail.c_str());
        }
        return true;
    }

    bool HandleCatalog(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend catalog", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const rawFilter = TakeWord(input);
        if (!rawFilter.empty())
        {
            std::string const filter = CanonicalRunAction(rawFilter);
            if (AzerothFriendActionRegistry::ActionInfo const* info = AzerothFriendActionRegistry::Find(filter))
            {
                handler->PSendSysMessage("Action '%s' [%s | %s | queue:%s]: %s",
                    info->name.c_str(), info->category.c_str(), info->authority.c_str(),
                    info->queueExecutionMode.c_str(), info->description.c_str());
                if (char const* usage = ActionUsageText(info->name))
                    handler->PSendSysMessage("Usage: .azerothfriend run <botName> %s", usage);
                else if (!info->params.empty())
                    handler->PSendSysMessage("Params: %s", info->params.c_str());
                else
                    handler->PSendSysMessage("Usage: .azerothfriend run <botName> %s", info->name.c_str());
                return true;
            }

            std::string cat = ToLowerAscii(rawFilter);
            if (cat == "tactics")
                cat = "combat";
            else if (cat == "recovery")
                cat = "survival";

            bool const filterQueued = (cat == "queued");
            bool const filterOwner = (cat == "owner" || cat == "owner_command");
            bool const validCategory = filterQueued || filterOwner ||
                cat == "movement" || cat == "combat" || cat == "survival" ||
                cat == "quest" || cat == "loot" || cat == "economy" ||
                cat == "social" || cat == "strategy" || cat == "autopilot";
            if (!validCategory)
            {
                handler->PSendSysMessage("Unknown action or category '%s'. Try: movement, tactics, recovery, quest, loot, economy, social, strategy, autopilot, queued, owner.", rawFilter.c_str());
                return true;
            }

            std::vector<AzerothFriendActionRegistry::ActionInfo> const& list = AzerothFriendActionRegistry::Curated();
            std::vector<AzerothFriendActionRegistry::ActionInfo const*> matches;
            for (AzerothFriendActionRegistry::ActionInfo const& item : list)
            {
                if (item.passthrough && !sAzerothFriendConfig->rawPassthroughEnable)
                    continue;
                if (filterQueued && !item.queueSupported)
                    continue;
                if (filterOwner && item.authority != "owner_command")
                    continue;
                if (!filterQueued && !filterOwner && item.category != cat)
                    continue;
                matches.push_back(&item);
            }

            handler->PSendSysMessage("Azeroth Friend Catalog [%s] (%u):", rawFilter.c_str(), static_cast<unsigned>(matches.size()));
            for (AzerothFriendActionRegistry::ActionInfo const* item : matches)
            {
                char const* usage = ActionUsageText(item->name);
                std::string const sig = usage ? std::string(usage)
                    : (item->params.empty() ? item->name : (item->name + " (" + item->params + ")"));
                handler->PSendSysMessage(" - %s [%s | %s]",
                    sig.c_str(),
                    item->authority == "owner_command" ? "owner-only" : "autonomous",
                    item->queueExecutionMode.c_str());
            }
            return true;
        }

        std::vector<AzerothFriendActionRegistry::ActionInfo> const& list = AzerothFriendActionRegistry::Curated();
        handler->PSendSysMessage("Azeroth Friend Catalog (%u curated actions).", static_cast<unsigned>(list.size()));
        handler->SendSysMessage("Filter: .azerothfriend catalog <movement|tactics|recovery|quest|loot|economy|social|strategy|autopilot|queued|owner|actionName>");
        PrintRunUsageSummary(handler);
        return true;
    }

    bool HandleRun(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend run", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string action = TakeWord(input);
        std::string const actionArg = TrimCopy(input);
        if (botName.empty() || (action.empty() && (ToLowerAscii(botName) == "help" || botName == "?")))
        {
            PrintRunUsageSummary(handler);
            return true;
        }
        if (action.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend run <botName|@role> <action> [args] (or .azerothfriend run help)");
            return true;
        }

        if (ToLowerAscii(action) == "set_action_mode" && botName.front() != '@')
        {
            std::string modeArgs = botName + " " + actionArg;
            return HandleMode(handler, modeArgs.data());
        }

        if (!botName.empty() && botName.front() == '@')
        {
            AzerothFriendPartyOrders::TargetSelector selector = AzerothFriendPartyOrders::TargetSelector::All;
            if (!AzerothFriendPartyOrders::ParseTargetSelector(botName, selector))
            {
                handler->PSendSysMessage("Azeroth Friend [Denied]: Unknown role selector '%s'. Use @all, @tank, @heal, @dps, @melee, or @ranged.", botName.c_str());
                return true;
            }
            return ExecuteRoleOrderHelper(handler, player, selector, action, actionArg);
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        std::string queueArg;
        std::string parseError;
        if (!TryBuildTypedActionPayload(action, actionArg, queueArg, parseError))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", parseError.c_str());
            return true;
        }

        int32 const rawMax = AzerothFriendCompat::GetConfigInt32("AzerothFriend.QueueMaxPerPlayer", 8);
        std::size_t const maxPerPlayer = static_cast<std::size_t>(std::max<int32>(1, std::min<int32>(32, rawMax)));
        std::string queueErr;
        if (!AzerothFriendBotQueue::Enqueue(bot->GetObjectGuid(), player->GetObjectGuid(), action, queueArg, maxPerPlayer, queueErr))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", queueErr.c_str());
            return true;
        }

        AzerothFriendShared::InvalidateControl(bot);
        sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "Owner run command", false);
        handler->PSendSysMessage("Azeroth Friend [Queued]: %s -> %s", bot->GetName(), action.c_str());
        return true;
    }

    bool HandlePartyReady(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend party_ready", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const rawSelector = TakeWord(input);
        if (!TrimCopy(input).empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend party_ready [@all|@tank|@heal|@dps|@melee|@ranged]");
            return true;
        }

        AzerothFriendPartyOrders::TargetSelector selector = AzerothFriendPartyOrders::TargetSelector::All;
        if (!rawSelector.empty() && !AzerothFriendPartyOrders::ParseTargetSelector(rawSelector, selector))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: Unknown role selector '%s'. Use @all, @tank, @heal, @dps, @melee, or @ranged.", rawSelector.c_str());
            return true;
        }

        AzerothFriendPartyOrders::PartyReadinessReport const report =
            AzerothFriendPartyOrders::EvaluatePartyReadiness(player, selector);
        if (!report.authorized)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", report.denyReason.c_str());
            return true;
        }

        if (report.entries.empty())
        {
            handler->PSendSysMessage("Azeroth Friend Party Readiness (%s): none verified under your current human ownership.",
                AzerothFriendPartyOrders::TargetSelectorName(selector));
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend Party Readiness (%s): Ready %u/%u | Blocked %u",
            AzerothFriendPartyOrders::TargetSelectorName(selector),
            static_cast<unsigned>(report.readyCount),
            static_cast<unsigned>(report.entries.size()),
            static_cast<unsigned>(report.blockedCount));

        for (AzerothFriendPartyOrders::BotReadinessEntry const& entry : report.entries)
        {
            std::string vitals = "HP " + std::to_string(entry.healthPct) + "%";
            if (entry.usesMana)
                vitals += " MP " + std::to_string(entry.manaPct) + "%";

            std::string workStr;
            if (!entry.activeWork.empty())
            {
                workStr = " | active: ";
                for (std::size_t i = 0; i < entry.activeWork.size(); ++i)
                {
                    if (i > 0)
                        workStr += ",";
                    workStr += entry.activeWork[i];
                }
            }

            if (entry.ready)
            {
                handler->PSendSysMessage(" - %s [%s | %s]: READY%s",
                    entry.name.c_str(), entry.roleSummary.c_str(), vitals.c_str(), workStr.c_str());
            }
            else
            {
                std::string reasons;
                for (std::size_t i = 0; i < entry.blockReasons.size(); ++i)
                {
                    if (i > 0)
                        reasons += ", ";
                    reasons += entry.blockReasons[i];
                }
                handler->PSendSysMessage(" - %s [%s | %s]: BLOCKED (%s)%s",
                    entry.name.c_str(), entry.roleSummary.c_str(), vitals.c_str(), reasons.c_str(), workStr.c_str());
            }
        }
        return true;
    }

    bool HandleOrder(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend order", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const rawSelector = TakeWord(input);
        std::string action = TakeWord(input);
        std::string const actionArg = TrimCopy(input);
        if (rawSelector.empty() || action.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend order <@all|@tank|@heal|@dps|@melee|@ranged> <action> [args]");
            return true;
        }

        AzerothFriendPartyOrders::TargetSelector selector = AzerothFriendPartyOrders::TargetSelector::All;
        if (!AzerothFriendPartyOrders::ParseTargetSelector(rawSelector, selector))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: Unknown role selector '%s'. Use @all, @tank, @heal, @dps, @melee, or @ranged.", rawSelector.c_str());
            return true;
        }

        return ExecuteRoleOrderHelper(handler, player, selector, action, actionArg);
    }

    bool HandleCancel(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend cancel", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const targetSpec = TakeWord(input);
        std::string const rawScope = TakeWord(input);
        if (targetSpec.empty() || !TrimCopy(input).empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend cancel <botName|@all|@tank|@heal|@dps|@melee|@ranged> [all|queue|plan|fishing|errands|hunt]");
            return true;
        }

        AzerothFriendPartyOrders::CancelScope scope = AzerothFriendPartyOrders::CancelScope::All;
        if (!rawScope.empty() && !AzerothFriendPartyOrders::ParseCancelScope(rawScope, scope))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: Unknown cancel scope '%s'. Use all, queue, plan, fishing, errands, or hunt.", rawScope.c_str());
            return true;
        }

        AzerothFriendPartyOrders::CancelOrderResult const res =
            AzerothFriendPartyOrders::CancelOwnerOrders(player, targetSpec, scope);
        if (!res.accepted)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", res.denyReason.c_str());
            return true;
        }

        if (res.outcomes.empty())
        {
            handler->PSendSysMessage("Azeroth Friend [Cancel %s]: no verified owned bots matched '%s'.",
                AzerothFriendPartyOrders::CancelScopeName(scope), targetSpec.c_str());
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend [Cancel %s]: targets=%u affected=%u",
            AzerothFriendPartyOrders::CancelScopeName(scope),
            static_cast<unsigned>(res.outcomes.size()),
            static_cast<unsigned>(res.botsAffected));
        for (AzerothFriendPartyOrders::CancelBotOutcome const& item : res.outcomes)
        {
            handler->PSendSysMessage(" - %s: %s",
                item.name.c_str(),
                item.denied ? ("denied (" + item.detail + ")").c_str() : item.detail.c_str());
        }
        return true;
    }

    bool HandleHunt(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend hunt", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend hunt <botName> [start [duration_s 15..600] [radius 10..100] [max_kills 1..50] | status | cancel]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.c_str());
            return true;
        }

        std::string const sub = ToLowerAscii(TakeWord(input));
        std::string const rest = TrimCopy(input);
        std::string msg;
        bool ok = false;

        if (sub == "status")
        {
            if (!rest.empty())
            {
                handler->SendSysMessage("Syntax: .azerothfriend hunt <botName> status");
                return true;
            }
            ok = AzerothFriendHunt::HuntStatus(player, bot, msg);
        }
        else if (sub == "cancel" || sub == "stop")
        {
            if (!rest.empty())
            {
                handler->SendSysMessage("Syntax: .azerothfriend hunt <botName> cancel");
                return true;
            }
            ok = AzerothFriendHunt::CancelHunt(player, bot, msg);
        }
        else
        {
            std::string argStr = (sub.empty() || sub == "start") ? rest : (sub + (rest.empty() ? "" : (" " + rest)));
            std::vector<std::string> const tokens = SplitWords(argStr);
            if (tokens.size() > 3)
            {
                handler->SendSysMessage("Syntax: .azerothfriend hunt <botName> [start [duration_s 15..600] [radius 10..100] [max_kills 1..50] | status | cancel]");
                return true;
            }

            uint32 duration = AzerothFriendHunt::kDefaultHuntDurationSeconds;
            bool hasDuration = false;
            float radius = sAzerothFriendConfig->grindSearchRadius;
            bool hasRadius = false;
            uint32 maxKills = AzerothFriendHunt::kDefaultHuntMaxKills;
            bool hasMaxKills = false;

            if (!tokens.empty())
            {
                if (!TryParseStrictUint32(tokens[0], duration) ||
                    duration < AzerothFriendHunt::kMinHuntDurationSeconds ||
                    duration > AzerothFriendHunt::kMaxHuntDurationSeconds)
                {
                    handler->SendSysMessage("Azeroth Friend [Denied]: duration_seconds must be in 15..600.");
                    return true;
                }
                hasDuration = true;
            }
            if (tokens.size() >= 2)
            {
                if (!TryParseFiniteFloat(tokens[1], radius) ||
                    radius < AzerothFriendHunt::kMinHuntRadiusYards ||
                    radius > AzerothFriendHunt::kMaxHuntRadiusYards)
                {
                    handler->SendSysMessage("Azeroth Friend [Denied]: radius must be in 10..100.");
                    return true;
                }
                hasRadius = true;
            }
            if (tokens.size() == 3)
            {
                if (!TryParseStrictUint32(tokens[2], maxKills) ||
                    maxKills < AzerothFriendHunt::kMinHuntMaxKills ||
                    maxKills > AzerothFriendHunt::kMaxHuntMaxKills)
                {
                    handler->SendSysMessage("Azeroth Friend [Denied]: max_kills must be in 1..50.");
                    return true;
                }
                hasMaxKills = true;
            }

            sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "owner started hunt", false);
            ok = AzerothFriendHunt::StartHunt(player, bot, duration, hasDuration, radius, hasRadius, maxKills, hasMaxKills, msg);
        }

        handler->PSendSysMessage("Azeroth Friend [%s]: %s", ok ? "OK" : "Denied", msg.c_str());
        return true;
    }

    bool HandleQuests(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend quests", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend quests <botName> [nearby [radius 5..60] | accept <questId> | accept_all]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.c_str());
            return true;
        }

        std::string const sub = ToLowerAscii(TakeWord(input));
        std::string const rest = TrimCopy(input);
        std::string msg;
        bool ok = false;

        if (sub.empty() || sub == "nearby" || sub == "list")
        {
            float radius = 30.0f;
            if (!rest.empty())
            {
                if (!TryParseFiniteFloat(rest, radius) || radius < 5.0f || radius > 60.0f)
                {
                    handler->SendSysMessage("Azeroth Friend [Denied]: radius must be in 5..60.");
                    return true;
                }
            }
            ok = AzerothFriendBotController::ListNearbyEligibleQuests(bot, player, radius, msg);
        }
        else if (sub == "accept")
        {
            uint32 questId = 0;
            if (!TryParseStrictUint32(rest, questId) || questId == 0)
            {
                handler->SendSysMessage("Syntax: .azerothfriend quests <botName> accept <questId>");
                return true;
            }
            sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "owner quest accept", false);
            ok = AzerothFriendBotController::AcceptQuest(bot, questId, msg, player);
        }
        else if (sub == "accept_all" || sub == "all")
        {
            if (!rest.empty())
            {
                handler->SendSysMessage("Syntax: .azerothfriend quests <botName> accept_all");
                return true;
            }
            sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "owner quest accept_all", false);
            ok = AzerothFriendBotController::AcceptNearbyEligibleQuests(bot, player, msg);
        }
        else
        {
            handler->SendSysMessage("Syntax: .azerothfriend quests <botName> [nearby [radius 5..60] | accept <questId> | accept_all]");
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend [%s]: %s", ok ? "OK" : "Denied", msg.c_str());
        return true;
    }

    bool HandleReset(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend reset", session, player))
            return handler != nullptr;

        handler->SendSysMessage("To reset the AzerothFriend UI window layout, type /af reset in chat.");
        return true;
    }

    bool HandleDiag(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend diag", false, session, player))
            return handler != nullptr;

        AzerothFriend::LiveStateStatus const st = sAFLiveState->GetStatus();
        AzerothFriend::BridgeDiagnostics const dg = sAFLiveState->GetDiagnostics();
        handler->PSendSysMessage("LiveState: running=%s connected=%s auth=%s frames=%llu rejected=%llu",
            st.running ? "Yes" : "No", st.bridgeConnected ? "Yes" : "No", st.bridgeAuthorized ? "Yes" : "No",
            static_cast<unsigned long long>(st.framesSent), static_cast<unsigned long long>(st.framesRejected));
        handler->PSendSysMessage("BridgeDiag: tokens=%u ramBytes=%llu ramBots=%u diag=%s",
            dg.contextTokens, static_cast<unsigned long long>(dg.cacheBytes), dg.cacheBots,
            dg.lastDiagnostic.empty() ? "none" : dg.lastDiagnostic.c_str());
        return true;
    }

    bool HandleEvents(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend events", false, session, player))
            return handler != nullptr;

        std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
            "SELECT id, bot_guid, event_type, status FROM azeroth_friend_events ORDER BY id DESC LIMIT 5"));
        if (!res)
        {
            handler->SendSysMessage("Azeroth Friend Events: none.");
            return true;
        }
        handler->SendSysMessage("Azeroth Friend Recent Events:");
        do
        {
            Field* f = res->Fetch();
            handler->PSendSysMessage(" #%llu bot=%u %s [%s]",
                static_cast<unsigned long long>(f[0].GetUInt64()), f[1].GetUInt32(), f[2].GetString(), f[3].GetString());
        } while (res->NextRow());
        return true;
    }

    bool HandleResults(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend results", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty() || !TrimCopy(input).empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend results <botName>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        std::vector<std::string> lines;
        if (!AzerothFriendInspector::BuildPlannerDiagnosticsLines(player, bot, lines, denyReason))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Access denied." : denyReason.c_str());
            return true;
        }
        for (std::string const& line : lines)
            handler->SendSysMessage(line.c_str());

        AzerothFriendInspector::BroadcastPlannerDiagnostics(bot, player, denyReason);
        return true;
    }

    bool HandleGear(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend gear", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty() || !TrimCopy(input).empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend gear <botName>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        std::vector<std::string> lines;
        if (!AzerothFriendInspector::BuildGearLines(player, bot, lines, denyReason))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Access denied." : denyReason.c_str());
            return true;
        }
        for (std::string const& line : lines)
            handler->SendSysMessage(line.c_str());

        AzerothFriendInspector::BroadcastGearTelemetry(bot, player, denyReason);
        return true;
    }

    bool HandleBags(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend bags", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const pageWord = TakeWord(input);
        if (botName.empty() || !TrimCopy(input).empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend bags <botName> [page]");
            return true;
        }

        uint32 page = 1;
        if (!pageWord.empty())
        {
            try
            {
                long long const parsed = std::stoll(pageWord);
                page = parsed > 0 ? static_cast<uint32>(parsed) : 1;
            }
            catch (...)
            {
                handler->SendSysMessage("Syntax: .azerothfriend bags <botName> [page]");
                return true;
            }
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        std::vector<std::string> lines;
        if (!AzerothFriendInspector::BuildBagPageLines(player, bot, page, AzerothFriendInspector::kDefaultBagPageSize, lines, denyReason))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Access denied." : denyReason.c_str());
            return true;
        }
        for (std::string const& line : lines)
            handler->SendSysMessage(line.c_str());

        AzerothFriendInspector::BroadcastBagsTelemetry(bot, player, page, AzerothFriendInspector::kDefaultBagPageSize, denyReason);
        return true;
    }

    bool HandleActions(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend actions", false, session, player))
            return handler != nullptr;

        std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
            "SELECT id, bot_guid, action_type, status FROM azeroth_friend_actions ORDER BY id DESC LIMIT 5"));
        if (!res)
        {
            handler->SendSysMessage("Azeroth Friend Actions: none.");
            return true;
        }
        handler->SendSysMessage("Azeroth Friend Recent Actions:");
        do
        {
            Field* f = res->Fetch();
            handler->PSendSysMessage(" #%llu bot=%u %s [%s]",
                static_cast<unsigned long long>(f[0].GetUInt64()), f[1].GetUInt32(), f[2].GetString(), f[3].GetString());
        } while (res->NextRow());
        return true;
    }
}

AzerothFriendCommandScript::AzerothFriendCommandScript()
    : CommandScript("AzerothFriendCommandScript")
{
}

std::vector<ChatCommand> AzerothFriendCommandScript::GetCommands() const
{
    static ChatCommand azerothFriendSubCommandTable[] = {
        { "guide",     SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend guide", nullptr, 0, "", 0, &HandleGuide },
        { "bots",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend bots", nullptr, 0, "", 0, &HandleBots },
        { "bot",       SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend bot <name> <status|follow|stay|attack|stop|strategy> [arg]", nullptr, 0, "", 0, &HandleBotAction },
        { "mode",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend mode <botName> <combat|travel|idle|social|automatic>", nullptr, 0, "", 0, &HandleMode },
        { "memory",    SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend memory <botName> [clear|<note>]", nullptr, 0, "", 0, &HandleMemory },
        { "personality", SEC_PLAYER,  false, nullptr, "Syntax: .azerothfriend personality <list|<botName> [preset]>", nullptr, 0, "", 0, &HandlePersonality },
        { "control", SEC_PLAYER, false, nullptr, "Syntax: .azerothfriend control <botName> <automatic|manual>", nullptr, 0, "", 0, &HandleControl },
        { "autonomy",  SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend autonomy <botName> <on|off|status>", nullptr, 0, "", 0, &HandleAutonomy },
        { "autopilot", SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend autopilot <botName> <on|off|auto|status>", nullptr, 0, "", 0, &HandleAutopilot },
        { "monitor",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend monitor <HELLO|LIST|PAGE|WATCH|UNWATCH|GOTO|CMD> ...", nullptr, 0, "", 0, &HandleMonitor },
        { "claim",     SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend claim <botName>", nullptr, 0, "", 0, &HandleClaim },
        { "release",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend release <botName>", nullptr, 0, "", 0, &HandleRelease },
        { "suggest",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend suggest <botName> [both|short|long|actions]", nullptr, 0, "", 0, &HandleSuggest },
        { "inspect",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend inspect <botName>", nullptr, 0, "", 0, &HandleInspect },
        { "sync",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend sync <botName>", nullptr, 0, "", 0, &HandleInspect },
        { "results",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend results <botName>", nullptr, 0, "", 0, &HandleResults },
        { "gear",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend gear <botName>", nullptr, 0, "", 0, &HandleGear },
        { "bags",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend bags <botName> [page]", nullptr, 0, "", 0, &HandleBags },
        { "thinking",  SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend thinking [low|normal|high|status]", nullptr, 0, "", 0, &HandleThinking },
        { "catalog",     SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend catalog [category|actionName]", nullptr, 0, "", 0, &HandleCatalog },
        { "run",         SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend run <botName|@role|help> <action> [args]", nullptr, 0, "", 0, &HandleRun },
        { "party_ready", SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend party_ready [@all|@tank|@heal|@dps|@melee|@ranged]", nullptr, 0, "", 0, &HandlePartyReady },
        { "readiness",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend readiness [@all|@tank|@heal|@dps|@melee|@ranged]", nullptr, 0, "", 0, &HandlePartyReady },
        { "order",       SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend order <@all|@tank|@heal|@dps|@melee|@ranged> <action> [args]", nullptr, 0, "", 0, &HandleOrder },
        { "cancel",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend cancel <botName|@role> [all|queue|plan|fishing|errands|hunt]", nullptr, 0, "", 0, &HandleCancel },
        { "hunt",        SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend hunt <botName> [start [duration_s] [radius] [max_kills] | status | cancel]", nullptr, 0, "", 0, &HandleHunt },
        { "quests",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend quests <botName> [nearby [radius 5..60] | accept <questId> | accept_all]", nullptr, 0, "", 0, &HandleQuests },
        { "reset",       SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend reset", nullptr, 0, "", 0, &HandleReset },
        { "status",    SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend status", nullptr, 0, "", 0, &HandleStatus },
        { "context",   SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend context", nullptr, 0, "", 0, &HandleContext },
        { "debug",     SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend debug [errors|clear|on|off|status]", nullptr, 0, "", 0, &HandleDebug },
        { "reload",    SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend reload", nullptr, 0, "", 0, &HandleReload },
        { "diag",      SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend diag", nullptr, 0, "", 0, &HandleDiag },
        { "events",    SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend events", nullptr, 0, "", 0, &HandleEvents },
        { "actions",   SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend actions", nullptr, 0, "", 0, &HandleActions },
        { nullptr,     0,             false, nullptr, "", nullptr, 0, "", 0, nullptr }
    };

    static ChatCommand azerothFriendCommandTable[] = {
        {
            "azerothfriend",
            SEC_PLAYER,
            false,
            nullptr,
            "Syntax: .azerothfriend <guide|bots|bot|mode|memory|personality|autonomy|autopilot|claim|release|suggest|inspect|sync|thinking|catalog|run|party_ready|readiness|order|cancel|hunt|quests|reset|status|context|debug|reload|diag|events|actions>",
            azerothFriendSubCommandTable,
            0,
            "",
            0,
            nullptr
        },
        { nullptr, 0, false, nullptr, "", nullptr, 0, "", 0, nullptr }
    };

    return { azerothFriendCommandTable[0] };
}

namespace AzerothFriend
{
    void RegisterAzerothFriendCommand()
    {
        if (!gCommandRegistered)
        {
            gCommandRegistered = true;
            new AzerothFriendCommandScript();
        }
    }
}
