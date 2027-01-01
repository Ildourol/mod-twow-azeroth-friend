#include "AzerothFriendCommand.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendAiMmoBridge.h"
#include "AzerothFriendAutopilot.h"
#include <chrono>
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendInspector.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendLivingBrain.h"
#include "AzerothFriendLootHistory.h"
#include "AzerothFriendMonitor.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendPartyOrders.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendSnapshotMemory.h"
#include "AzerothFriendTacticalFeedback.h"
#include "Chat/Chat.h"
#include "Database/DatabaseEnv.h"
#include "Group/Group.h"
#include "LFT/LFTMgr.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "ScriptMgr.h"
#include "World.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifndef HAVE_TORTOISEBOTS
#define HAVE_TORTOISEBOTS 0
#endif

#if HAVE_TORTOISEBOTS
#include "commands/BotCommands.h"
#endif

namespace
{
    bool gCommandRegistered = false;

    enum class FieldCommand { Readiness, Survey, GroupFinder, Dungeon };
    struct PendingFieldCommand
    {
        ObjectGuid owner;
        uint32 account;
        FieldCommand command;
        std::string args;
        std::chrono::steady_clock::time_point deadline;
    };

    std::mutex gFieldCommandsMutex;
    std::deque<PendingFieldCommand> gFieldCommands;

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
        if (lower == "stopcombat" || lower == "stop_attacking" || lower == "stopattacking" ||
            lower == "cease_fire" || lower == "stand_down")
            return "stop_combat";
        if (lower == "attackmytarget" || lower == "attack_target")
            return "attack_my_target";
        if (lower == "run_away" || lower == "retreat")
            return "flee";
        if (lower == "hold" || lower == "hold_position")
            return "stay";
        if (lower == "eatdrink" || lower == "rest")
            return "eat_drink";
        if (lower == "eat")
            return "food";
        if (lower == "buff")
            return "rebuff";
        if (lower == "readycheck" || lower == "ready_check")
            return "ready";
        if (lower == "release_spirit")
            return "release";
        if (lower == "corpse_run" || lower == "corpserun" || lower == "res" || lower == "rez" || lower == "resurrect")
            return "revive";
        if (lower == "campfire" || lower == "cook")
            return "campfire_cook";
        if (lower == "fish")
            return "fish_start";
        if (lower == "grindnearby")
            return "grind_nearby";
        if (lower == "hunt")
            return "hunt_start";
        if (lower == "huntstatus")
            return "hunt_status";
        if (lower == "huntcancel")
            return "hunt_cancel";
        if (lower == "lootall")
            return "loot_all";
        if (lower == "lootsweep")
            return "loot_sweep";
        if (lower == "lootfilter" || lower == "ll")
            return "loot_filter";
        if (lower == "openitems" || lower == "open_boxes")
            return "open_items";
        if (lower == "equipupgrades" || lower == "autogear")
            return "equip_upgrades";
        if (lower == "selljunk")
            return "sell_junk";
        if (lower == "selljunk_preview")
            return "sell_junk_preview";
        if (lower == "repairerrand")
            return "repair_errand";
        if (lower == "acceptall" || lower == "acceptallquests" || lower == "accept_quests")
            return "accept_all_quests";
        if (lower == "acceptquest")
            return "accept_quest";
        if (lower == "turnin" || lower == "turnin_quest" || lower == "turninquest" || lower == "complete_quest")
            return "turn_in_quest";
        if (lower == "talk" || lower == "talkto")
            return "talk_to";
        if (lower == "quests")
            return "quest_summary";
        if (lower == "learn" || lower == "train")
            return "trainer_learn";
        if (lower == "spec" || lower == "respec")
            return "talents";
        if (lower == "use")
            return "use_item";
        if (lower == "hearth" || lower == "use_hearthstone")
            return "hearthstone";
        if (lower == "leave")
            return "leave_group";
        if (lower == "giveleader")
            return "give_leader";
        if (lower == "share" || lower == "sharequest" || lower == "share_quest")
            return "group_share";
        if (lower == "heal_potion" || lower == "healingpotion")
            return "healing_potion";
        if (lower == "manapotion" || lower == "mana_pot")
            return "mana_potion";
        if (lower == "health_stone")
            return "healthstone";
        if (lower == "classchoice")
            return "class_choice";
        if (lower == "blessing" || lower == "blessingassign")
            return "blessing_assign";
        if (lower == "totem" || lower == "totempreset")
            return "totem_preset";
        if (lower == "dungeonstep")
            return "dungeon_step";
        if (lower == "raidtactic")
            return "raid_tactic";
        if (lower == "savemana" || lower == "conserve_mana")
            return "save_mana";
        if (lower == "setguard")
            return "set_guard";
        if (lower == "bindhome" || lower == "set_home" || lower == "sethome" || lower == "bind")
            return "bind_home";
        if (lower == "attackrti")
            return "attack_rti";
        if (lower == "pullrti")
            return "pull_rti";
        if (lower == "attackers")
            return "tell_attackers";
        if (lower == "buyback")
            return "buy_back";
        if (lower == "clean_quest_log")
            return "clean_quests";
        if (lower == "dispel" || lower == "cleanse" || lower == "decurse")
            return "cure";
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
        if (action == "aoe" || action == "auto_cc" || action == "focus_fire" || action == "kite" ||
            action == "focus" || action == "threat" || action == "boost" || action == "cc" || action == "maintenance")
            return "aoe|auto_cc|focus_fire|kite|focus|threat|boost|cc|maintenance [on|off|toggle]";
        if (action == "assist")
            return "assist [dps|tank|aoe]";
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
        if (action == "cast_on")
            return "cast_on <spell> <target>";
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
        if (action == "talk_to")
            return "talk_to [guid|name]";
        if (action == "nearby_quests")
            return "nearby_quests [radius 5..60]";
        if (action == "accept_all_quests")
            return "accept_all_quests";
        if (action == "accept_quest")
            return "accept_quest <questId>";
        if (action == "drop_quest")
            return "drop_quest <questId>";
        if (action == "turn_in_quest")
            return "turn_in_quest <questId> [reward slot]";
        if (action == "quest_summary")
            return "quest_summary [all]";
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
        if (action == "travel_to" || action == "taxi")
            return (action == "taxi") ? "taxi <destination>" : "travel_to <destination>";
        if (action == "roam_nearby")
            return "roam_nearby [radius]";
        if (action == "disperse")
            return "disperse [distance 2..25]";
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
        if (action == "gather_start")
            return "gather_start [all|herbalism|mining|skinning|lockpicking|loot] [duration_seconds 15..300] [radius 10..80]";
        if (action == "gather_status" || action == "gather_cancel")
            return (action == "gather_status") ? "gather_status" : "gather_cancel";
        if (action == "loot_sweep")
            return "loot_sweep [radius 5..60]";
        if (action == "loot_filter")
            return "loot_filter <filter|all|base|normal|gray|quest|skill|trade|trash|use|vendor|equip|disenchant|?> [item]";
        if (action == "class_choice")
            return "class_choice <aura|aspect|curse|poison_mh|poison_oh|sting|pet> <value|auto>";
        if (action == "blessing_assign")
            return "blessing_assign <class|player> <might|wisdom|kings|salvation|sanctuary|light|auto>";
        if (action == "totem_preset")
            return "totem_preset <earth|fire|water|air|mode|preset|drop> [value]";
        if (action == "dungeon_step")
            return "dungeon_step <strategy>";
        if (action == "raid_tactic")
            return "raid_tactic <tactic>";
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
        if (action == "sell")
            return "sell [item|all_junk]";
        if (action == "buy")
            return "buy <item> [count]";
        if (action == "sell_junk")
            return "sell_junk <preview_token>";
        if (action == "craft")
            return "craft <item|spell> [count]";
        if (action == "craft_status" || action == "craft_cancel")
            return (action == "craft_status") ? "craft_status" : "craft_cancel";
        if (action == "bank")
            return "bank [deposit|withdraw] [item] [count]";
        if (action == "bank_deposit" || action == "bank_withdraw")
            return (action == "bank_deposit") ? "bank_deposit <item> [count]" : "bank_withdraw <item> [count]";
        if (action == "guild_bank")
            return "guild_bank <deposit|withdraw> <item> [count] [tab]";
        if (action == "mail" || action == "mail_check")
            return (action == "mail") ? "mail [take]" : "mail_check [take]";
        if (action == "mail_send" || action == "send_mail")
            return (action == "mail_send") ? "mail_send <recipient> <item|money> [count]" : "send_mail <item|money> [count]";
        if (action == "auction_sell")
            return "auction_sell <item> <price> [count]";
        if (action == "open_items")
            return "open_items [item]";
        if (action == "use_item" || action == "equip_item" || action == "equip" || action == "disenchant_item")
            return "<action> <item | bag slot>";
        if (action == "unequip")
            return "unequip <item|slot>";
        if (action == "talents")
            return "talents [spec|auto|reset|talentLink]";
        if (action == "destroy_item" || action == "trade_item")
            return "<action> <item [count] | bag slot [count]>";
        if (action == "save_mana")
            return "save_mana <1..5|*|?>";
        if (action == "rti")
            return "rti <star|circle|diamond|triangle|moon|square|cross|skull|none|?>";
        if (action == "potions")
            return "potions [on|off|toggle]";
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
        std::string const trimmed = TrimCopy(rawArg);
        std::string const rawLower = ToLowerAscii(actionName);
        if (rawLower == "mine" || rawLower == "herb" || rawLower == "skin")
        {
            std::string const defaultKind = (rawLower == "mine") ? "mining"
                                          : (rawLower == "herb") ? "herbalism" : "skinning";
            actionName = "gather_start";
            std::string const combinedArg = trimmed.empty() ? defaultKind : (defaultKind + " " + trimmed);
            return TryBuildTypedActionPayload(actionName, combinedArg, outQueueArg, outError);
        }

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
                if (compact.find("\"target\"") != std::string::npos ||
                    compact.find("\"name\"") != std::string::npos ||
                    compact.find("\"creature\"") != std::string::npos)
                {
                    outQueueArg = trimmed;
                    return true;
                }
                outError = "Usage: .azerothfriend run <botName> attack [guid|master|<targetName>]";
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
            actionName == "flee" || actionName == "runaway" || actionName == "mount" || actionName == "dismount" ||
            actionName == "summon" || actionName == "wander" ||
            actionName == "attack_my_target" || actionName == "stop_combat" || actionName == "end_pull" ||
            actionName == "engage" || actionName == "spread_reset" || actionName == "disperse_disable" ||
            actionName == "behind" || actionName == "tank_face" || actionName == "mark_rti" ||
            actionName == "pet_attack" || actionName == "use_trinket" ||
            actionName == "eat_drink" || actionName == "food" || actionName == "drink" ||
            actionName == "rebuff" || actionName == "ready" || actionName == "release" ||
            actionName == "revive" || actionName == "campfire_cook" || actionName == "racial" ||
            actionName == "tavern_rest" || actionName == "healing_potion" || actionName == "mana_potion" ||
            actionName == "healthstone" || actionName == "hearthstone" ||
            actionName == "loot" || actionName == "loot_all" || actionName == "open_loot" || actionName == "gather" ||
            actionName == "equip_upgrades" || actionName == "trainer_learn" ||
            actionName == "leave_group" || actionName == "give_leader" || actionName == "greet" || actionName == "pvp" ||
            actionName == "goto_hunt" || actionName == "goto_mailbox" ||
            actionName == "duel_accept" || actionName == "duel_decline" ||
            actionName == "trade" || actionName == "trade_start" ||
            actionName == "trade_accept" || actionName == "trade_cancel" ||
            actionName == "group_accept" || actionName == "group_decline" ||
            actionName == "fish_status" || actionName == "fish_cancel" ||
            actionName == "gather_status" || actionName == "gather_cancel" ||
            actionName == "craft_status" || actionName == "craft_cancel" ||
            actionName == "hunt_status" || actionName == "hunt_cancel" ||
            actionName == "sell_junk_preview" || actionName == "accept_all_quests")
        {
            return TryBuildNoArgJson(actionName, trimmed, outQueueArg, outError);
        }

        if (actionName == "talents")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            outQueueArg = "{\"spec\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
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
                std::string targetName = trimmed;
                std::string lowerTarget = ToLowerAscii(targetName);
                for (char const* art : { "the ", "a ", "an ", "some " })
                {
                    size_t const artLen = std::strlen(art);
                    if (lowerTarget.size() > artLen && lowerTarget.compare(0, artLen, art) == 0)
                    {
                        targetName = TrimCopy(targetName.substr(artLen));
                        break;
                    }
                }
                if (targetName.empty())
                {
                    outError = "Usage: .azerothfriend run <botName> attack [guid|master|<targetName>]";
                    return false;
                }
                outQueueArg = "{\"target\":\"" + EscapeJsonString(targetName) + "\"}";
                return true;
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
            std::string form = ToLowerAscii(trimmed);
            if (form == "ranged")
                form = "far";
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
            actionName == "focus_fire" || actionName == "kite" ||
            actionName == "focus" || actionName == "threat" ||
            actionName == "boost" || actionName == "cc" || actionName == "maintenance")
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

        if (actionName == "assist")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            std::string const role = ToLowerAscii(trimmed);
            if (role != "dps" && role != "tank" && role != "aoe")
            {
                outError = "Usage: .azerothfriend run <botName> assist [dps|tank|aoe]";
                return false;
            }
            outQueueArg = "{\"role\":\"" + role + "\"}";
            return true;
        }

        if (actionName == "cast_on")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() < 2)
            {
                outError = "Usage: .azerothfriend run <botName> cast_on <spell> <target>";
                return false;
            }
            std::string spell;
            for (size_t i = 0; i + 1 < tokens.size(); ++i)
            {
                if (i > 0) spell += ' ';
                spell += tokens[i];
            }
            outQueueArg = "{\"spell\":\"" + EscapeJsonString(spell) + "\",\"target\":\"" + EscapeJsonString(tokens.back()) + "\"}";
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

        if (actionName == "accept_quest")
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

        if (actionName == "turn_in_quest")
        {
            std::string params = trimmed;
            std::string const idToken = TakeWord(params);
            std::string const choiceToken = TakeWord(params);
            uint32 questId = 0;
            uint32 rewardSlot = 0;
            if (!TryParseStrictUint32(idToken, questId) || questId == 0 || !TrimCopy(params).empty() ||
                (!choiceToken.empty() && (!TryParseStrictUint32(choiceToken, rewardSlot) || rewardSlot == 0)))
            {
                outError = "Usage: .azerothfriend run <botName> turn_in_quest <questId> [reward slot starting at 1]";
                return false;
            }
            outQueueArg = choiceToken.empty()
                ? ("{\"id\":" + std::to_string(questId) + "}")
                : ("{\"id\":" + std::to_string(questId) + ",\"reward_slot\":" + std::to_string(rewardSlot) + "}");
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

        if (actionName == "craft")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> craft <item|spell> [count]";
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

        if (actionName == "bank" || actionName == "bank_deposit" || actionName == "bank_withdraw")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (actionName == "bank" && tokens.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            if (tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> " + actionName + " <item> [count]";
                return false;
            }
            size_t startIdx = 0;
            std::string bankAction = (actionName == "bank_deposit") ? "deposit"
                                   : (actionName == "bank_withdraw") ? "withdraw" : "deposit";
            if (actionName == "bank")
            {
                std::string const first = ToLowerAscii(tokens[0]);
                if (first == "deposit" || first == "withdraw")
                {
                    bankAction = first;
                    startIdx = 1;
                }
            }
            uint32 count = 1;
            size_t endIdx = tokens.size();
            if (endIdx > startIdx + 1 && TryParseStrictUint32(tokens.back(), count) && count > 0)
                --endIdx;
            std::string item;
            for (size_t i = startIdx; i < endIdx; ++i)
            {
                if (!item.empty()) item += ' ';
                item += tokens[i];
            }
            if (item.empty() && actionName != "bank")
            {
                outError = "Usage: .azerothfriend run <botName> " + actionName + " <item> [count]";
                return false;
            }
            std::ostringstream json;
            json << "{\"action\":\"" << bankAction << "\"";
            if (!item.empty())
                json << ",\"item\":\"" << EscapeJsonString(item) << "\"";
            json << ",\"count\":" << count << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "guild_bank")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() < 2)
            {
                outError = "Usage: .azerothfriend run <botName> guild_bank <deposit|withdraw> <item> [count] [tab]";
                return false;
            }
            std::string const gbAction = ToLowerAscii(tokens[0]);
            size_t endIdx = tokens.size();
            uint32 count = 1;
            uint32 tab = 0;
            bool hasTab = false;
            uint32 tailA = 0, tailB = 0;
            if (endIdx >= 4 && TryParseStrictUint32(tokens[endIdx - 2], tailA) && tailA > 0 &&
                TryParseStrictUint32(tokens[endIdx - 1], tailB))
            {
                count = tailA;
                tab = tailB;
                hasTab = true;
                endIdx -= 2;
            }
            else if (endIdx >= 3 && TryParseStrictUint32(tokens[endIdx - 1], tailA) && tailA > 0)
            {
                count = tailA;
                --endIdx;
            }
            std::string item;
            for (size_t i = 1; i < endIdx; ++i)
            {
                if (!item.empty()) item += ' ';
                item += tokens[i];
            }
            std::ostringstream json;
            json << "{\"action\":\"" << EscapeJsonString(gbAction)
                 << "\",\"item\":\"" << EscapeJsonString(item)
                 << "\",\"count\":" << count;
            if (hasTab)
                json << ",\"tab\":" << tab;
            json << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "mail" || actionName == "mail_check")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            std::string const lower = ToLowerAscii(trimmed);
            bool const take = (lower == "take" || lower == "true" || lower == "1" || lower == "yes");
            outQueueArg = std::string("{\"take\":") + (take ? "true}" : "false}");
            return true;
        }

        if (actionName == "mail_send" || actionName == "send_mail")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if ((actionName == "mail_send" && tokens.size() < 2) || tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            size_t itemStart = (actionName == "mail_send") ? 1u : 0u;
            std::string const recipient = (actionName == "mail_send") ? tokens[0] : "";
            uint32 count = 1;
            size_t endIdx = tokens.size();
            if (endIdx > itemStart + 1 && TryParseStrictUint32(tokens.back(), count) && count > 0)
                --endIdx;
            std::string item;
            for (size_t i = itemStart; i < endIdx; ++i)
            {
                if (!item.empty()) item += ' ';
                item += tokens[i];
            }
            std::ostringstream json;
            json << "{";
            if (!recipient.empty())
                json << "\"recipient\":\"" << EscapeJsonString(recipient) << "\",";
            json << "\"item\":\"" << EscapeJsonString(item) << "\",\"count\":" << count << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "auction_sell")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() < 2)
            {
                outError = "Usage: .azerothfriend run <botName> auction_sell <item> <price> [count]";
                return false;
            }
            size_t endIdx = tokens.size();
            uint32 count = 1;
            uint32 maybeCount = 0;
            if (endIdx >= 3 && TryParseStrictUint32(tokens.back(), maybeCount) && maybeCount > 0)
            {
                count = maybeCount;
                --endIdx;
            }
            std::string const& price = tokens[endIdx - 1];
            std::string item;
            for (size_t i = 0; i + 1 < endIdx; ++i)
            {
                if (i > 0) item += ' ';
                item += tokens[i];
            }
            outQueueArg = "{\"item\":\"" + EscapeJsonString(item) + "\",\"price\":\"" +
                          EscapeJsonString(price) + "\",\"count\":" + std::to_string(count) + "}";
            return true;
        }

        if (actionName == "use_item" || actionName == "equip_item" || actionName == "equip" ||
            actionName == "disenchant_item" || actionName == "destroy_item" || actionName == "trade_item")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            bool const supportsCount = (actionName == "destroy_item" || actionName == "trade_item");
            uint32 bag = 0, slot = 0, count = 1;
            bool hasCount = false;
            if ((supportsCount ? (tokens.size() >= 2 && tokens.size() <= 3) : (tokens.size() == 2)) &&
                TryParseStrictUint32(tokens[0], bag) && TryParseStrictUint32(tokens[1], slot))
            {
                if (supportsCount && tokens.size() == 3)
                {
                    if (!TryParseStrictUint32(tokens[2], count) || count == 0)
                    {
                        outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                        return false;
                    }
                    hasCount = true;
                }
                std::ostringstream json;
                json << "{\"bag\":" << bag << ",\"slot\":" << slot;
                if (hasCount)
                    json << ",\"count\":" << count;
                json << "}";
                outQueueArg = json.str();
                return true;
            }
            size_t endIdx = tokens.size();
            if (supportsCount && tokens.size() >= 2 && TryParseStrictUint32(tokens.back(), count) && count > 0)
            {
                hasCount = true;
                --endIdx;
            }
            std::string item = trimmed;
            if (hasCount)
            {
                item.clear();
                for (size_t i = 0; i < endIdx; ++i)
                {
                    if (i > 0) item += ' ';
                    item += tokens[i];
                }
            }
            std::ostringstream json;
            json << "{\"item\":\"" << EscapeJsonString(item) << "\"";
            if (hasCount)
                json << ",\"count\":" << count;
            json << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "unequip")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> unequip <item|slot>";
                return false;
            }
            uint32 slotNum = 0;
            if (TryParseStrictUint32(trimmed, slotNum))
                outQueueArg = "{\"slot\":" + std::to_string(slotNum) + "}";
            else
                outQueueArg = "{\"item\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "open_items")
        {
            outQueueArg = trimmed.empty() ? "{}" : ("{\"item\":\"" + EscapeJsonString(trimmed) + "\"}");
            return true;
        }

        if (actionName == "gather_start")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() > 3)
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            std::string kind;
            bool hasDuration = false;
            uint32 duration = 0;
            bool hasRadius = false;
            float radius = 0.0f;
            for (std::string const& tok : tokens)
            {
                std::string low = ToLowerAscii(tok);
                if (low == "herb" || low == "herbs") low = "herbalism";
                else if (low == "mine" || low == "ore" || low == "vein" || low == "veins") low = "mining";
                else if (low == "skin") low = "skinning";
                else if (low == "lock" || low == "lockpick") low = "lockpicking";

                if (low == "all" || low == "herbalism" || low == "mining" ||
                    low == "skinning" || low == "lockpicking" || low == "loot")
                {
                    if (!kind.empty())
                    {
                        outError = "Duplicate kind in gather_start.";
                        return false;
                    }
                    kind = low;
                }
                else if (!hasDuration && TryParseStrictUint32(tok, duration) && duration >= 15 && duration <= 300)
                {
                    hasDuration = true;
                }
                else if (!hasRadius && TryParseFiniteFloat(tok, radius) && radius >= 10.0f && radius <= 80.0f)
                {
                    hasRadius = true;
                }
                else
                {
                    outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                    return false;
                }
            }
            std::ostringstream json;
            json << "{";
            bool first = true;
            if (!kind.empty())
            {
                json << "\"kind\":\"" << kind << "\"";
                first = false;
            }
            if (hasDuration)
            {
                if (!first) json << ",";
                json << "\"duration_seconds\":" << duration;
                first = false;
            }
            if (hasRadius)
            {
                if (!first) json << ",";
                json << "\"radius\":" << radius;
            }
            json << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "loot_sweep")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            float radius = 0.0f;
            if (!TryParseFiniteFloat(trimmed, radius) || radius < 5.0f || radius > 60.0f)
            {
                outError = "Usage: .azerothfriend run <botName> loot_sweep [radius 5..60]";
                return false;
            }
            std::ostringstream json;
            json << "{\"radius\":" << radius << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "loot_filter")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{\"filter\":\"?\"}";
                return true;
            }
            std::vector<std::string> const tokens = SplitWords(trimmed);
            std::string filter = ToLowerAscii(tokens[0]);
            if (filter == "grey") filter = "gray";
            else if (filter == "~grey") filter = "~gray";
            else if (filter == "+grey") filter = "+gray";
            else if (filter == "-grey") filter = "-gray";
            std::string item;
            for (size_t i = 1; i < tokens.size(); ++i)
            {
                if (i > 1) item += ' ';
                item += tokens[i];
            }
            std::ostringstream json;
            json << "{\"filter\":\"" << EscapeJsonString(filter) << "\"";
            if (!item.empty())
                json << ",\"item\":\"" << EscapeJsonString(item) << "\"";
            json << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "class_choice")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() < 2)
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            std::string val;
            for (size_t i = 1; i < tokens.size(); ++i)
            {
                if (i > 1) val += ' ';
                val += tokens[i];
            }
            outQueueArg = "{\"kind\":\"" + EscapeJsonString(ToLowerAscii(tokens[0])) +
                          "\",\"value\":\"" + EscapeJsonString(val) + "\"}";
            return true;
        }

        if (actionName == "blessing_assign")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.size() != 2)
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            outQueueArg = "{\"target\":\"" + EscapeJsonString(tokens[0]) +
                          "\",\"blessing\":\"" + EscapeJsonString(ToLowerAscii(tokens[1])) + "\"}";
            return true;
        }

        if (actionName == "totem_preset")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            std::string const slot = ToLowerAscii(tokens[0]);
            std::string val;
            for (size_t i = 1; i < tokens.size(); ++i)
            {
                if (i > 1) val += ' ';
                val += tokens[i];
            }
            if (slot != "drop" && val.empty())
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            outQueueArg = "{\"slot\":\"" + EscapeJsonString(slot) + "\",\"value\":\"" + EscapeJsonString(val) + "\"}";
            return true;
        }

        if (actionName == "dungeon_step")
        {
            std::string const strat = trimmed.empty() ? "dungeon" : trimmed;
            outQueueArg = "{\"strategy\":\"" + EscapeJsonString(strat) + "\"}";
            return true;
        }

        if (actionName == "raid_tactic")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> raid_tactic <tactic>";
                return false;
            }
            outQueueArg = "{\"tactic\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "drop_quest")
        {
            uint32 questId = 0;
            if (!TryParseStrictUint32(trimmed, questId) || questId == 0)
            {
                outError = "Usage: .azerothfriend run <botName> drop_quest <questId>";
                return false;
            }
            outQueueArg = "{\"id\":" + std::to_string(questId) + "}";
            return true;
        }

        if (actionName == "quest_summary")
        {
            if (trimmed.empty())
                outQueueArg = "{}";
            else
                outQueueArg = "{\"all\":true}";
            return true;
        }

        if (actionName == "sell")
        {
            outQueueArg = trimmed.empty() ? "{}" : ("{\"item\":\"" + EscapeJsonString(trimmed) + "\"}");
            return true;
        }

        if (actionName == "buy")
        {
            std::vector<std::string> const tokens = SplitWords(trimmed);
            if (tokens.empty())
            {
                outError = "Usage: .azerothfriend run <botName> buy <item> [count]";
                return false;
            }
            uint32 count = 1;
            size_t endIdx = tokens.size();
            if (tokens.size() >= 2 && TryParseStrictUint32(tokens.back(), count) && count > 0)
                --endIdx;
            std::string item;
            for (size_t i = 0; i < endIdx; ++i)
            {
                if (i > 0) item += ' ';
                item += tokens[i];
            }
            outQueueArg = "{\"item\":\"" + EscapeJsonString(item) + "\",\"count\":" + std::to_string(count) + "}";
            return true;
        }

        if (actionName == "talk_to")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            uint32 guid = 0;
            if (TryParseStrictUint32(trimmed, guid) && guid > 0)
                outQueueArg = "{\"guid\":" + std::to_string(guid) + "}";
            else
                outQueueArg = "{\"target\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "taxi" || actionName == "travel_to")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> " + std::string(ActionUsageText(actionName));
                return false;
            }
            outQueueArg = "{\"destination\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "disperse")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            float dist = 0.0f;
            if (!TryParseFiniteFloat(trimmed, dist) || dist < 2.0f || dist > 25.0f)
            {
                outError = "Usage: .azerothfriend run <botName> disperse [distance 2..25]";
                return false;
            }
            std::ostringstream json;
            json << "{\"distance\":" << dist << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "roam_nearby")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            float radius = 0.0f;
            if (!TryParseFiniteFloat(trimmed, radius) || radius <= 0.0f)
            {
                outError = "Usage: .azerothfriend run <botName> roam_nearby [radius]";
                return false;
            }
            std::ostringstream json;
            json << "{\"radius\":" << radius << "}";
            outQueueArg = json.str();
            return true;
        }

        if (actionName == "disenchant")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> disenchant <item>";
                return false;
            }
            outQueueArg = "{\"item\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "trade_clear_item")
        {
            if (trimmed.empty())
            {
                outQueueArg = "{}";
                return true;
            }
            uint32 slot = 0;
            if (TryParseStrictUint32(trimmed, slot))
                outQueueArg = "{\"slot\":" + std::to_string(slot) + "}";
            else
                outQueueArg = "{\"item\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "say")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> say <text>";
                return false;
            }
            outQueueArg = "{\"text\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        if (actionName == "emote")
        {
            if (trimmed.empty())
            {
                outError = "Usage: .azerothfriend run <botName> emote <emote>";
                return false;
            }
            outQueueArg = "{\"emote\":\"" + EscapeJsonString(trimmed) + "\"}";
            return true;
        }

        // Preserve default handling for remaining curated actions.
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
        handler->SendSysMessage(AzerothFriendCompat::FormatMessage(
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

    void RecordCommandDirectiveState(uint32 botGuid, std::string const& canonicalAction,
                                     std::string const& actionArg, std::string const& commandText)
    {
        if (!sAFLiveState || !botGuid)
            return;

        sAFLiveState->RecordPastCommand(botGuid, commandText);

        std::string const act = ToLowerAscii(canonicalAction);
        if (act == "status" || act == "hunt_status")
            return;

        if (act == "grind" || act == "grind_nearby" || act == "hunt_start")
        {
            sAFLiveState->SetStandingDirective(botGuid, "grind", commandText);
            return;
        }
        if (act == "wander" || act == "roam_nearby" || act == "free")
        {
            sAFLiveState->SetStandingDirective(botGuid, "explore", commandText);
            return;
        }
        if (act == "quest_do" || act == "accept_all_quests" || act == "accept_quest" || act == "turn_in_quest")
        {
            sAFLiveState->SetStandingDirective(botGuid, "quest", commandText);
            return;
        }
        if (act == "loot" || act == "loot_all" || act == "loot_sweep")
        {
            sAFLiveState->SetStandingDirective(botGuid, "loot", commandText);
            return;
        }
        if (act == "follow" || act == "follow_target")
        {
            sAFLiveState->SetStandingDirective(botGuid, "follow", commandText);
            return;
        }
        if (act == "stop" || act == "stay" || act == "stop_combat" || act == "hunt_cancel" ||
            act == "flee" || act == "runaway" || act == "end_pull")
        {
            sAFLiveState->ClearStandingDirective(botGuid);
            return;
        }
        if (act == "strategy")
        {
            std::string const argLower = ToLowerAscii(actionArg);
            if (argLower.find("+passive") != std::string::npos ||
                argLower.find("-wander") != std::string::npos ||
                argLower.find("-rpg") != std::string::npos)
                sAFLiveState->ClearStandingDirective(botGuid);
            else if (argLower.find("+rpg quest") != std::string::npos)
                sAFLiveState->SetStandingDirective(botGuid, "quest", commandText);
            else if (argLower.find("+wander") != std::string::npos)
                sAFLiveState->SetStandingDirective(botGuid, "explore", commandText);
        }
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

        std::string const cmdText = ".af bot " + botName + " " + action + (actionArg.empty() ? "" : (" " + actionArg));
        RecordCommandDirectiveState(bot->GetObjectGuid().GetCounter(), CanonicalRunAction(action), actionArg, cmdText);

        handler->PSendSysMessage("Azeroth Friend [Queued]: %s -> %s", bot->GetName(), action.c_str());
        return true;
    }

    bool EnsureNativeCompanion(Player* owner, Player* bot)
    {
        return AzerothFriend::EnsureNativeCompanion(owner, bot);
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
            sAFLiveState->RecordPastCommand(botGuid, ".af mode " + botName + " " + mode);
            if (mode == "idle" || mode == "social")
                sAFLiveState->ClearStandingDirective(botGuid);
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
        if (modeArg == "on" || modeArg == "auto")
            EnsureNativeCompanion(player, bot);

        std::ostringstream sql;
        sql << "INSERT INTO azeroth_friend_autopilot (bot_guid, mode) VALUES (" << botGuid << ", " << uint32(modeVal)
            << ") ON DUPLICATE KEY UPDATE mode = VALUES(mode)";
        CharacterDatabase.Execute(sql.str().c_str());

        if (modeArg == "on" || modeArg == "off")
        {
            bool const enableAuto = (modeArg == "on");
            uint32 const autoFlag = enableAuto ? 1u : 0u;
            uint32 const ownerGuid = player->GetObjectGuid().GetCounter();
            CharacterDatabase.DirectPExecute(
                "UPDATE azeroth_friend_bots SET autonomy_enabled=%u, bridge_enabled=%u, "
                "action_mode=IF(%u=1,'automatic',action_mode), control_revision=control_revision+1 "
                "WHERE bot_guid=%u AND master_guid=%u",
                autoFlag, autoFlag, autoFlag, botGuid, ownerGuid);
            if (sAFLiveState)
            {
                AzerothFriend::BotControlRecord control;
                if (sAFLiveState->GetBotControl(botGuid, control))
                {
                    control.autonomyEnabled = enableAuto;
                    control.bridgeEnabled = enableAuto;
                    if (enableAuto)
                        control.actionMode = "automatic";
                    ++control.controlRevision;
                    sAFLiveState->UpsertBotControl(control);
                }
                sAFLiveState->RefreshBotControlAsync();
            }
            if (Autopilot_IsActive())
            {
                Autopilot_MonitorCommand(player, modeArg, bot->GetName());
                Monitor_SendRoster(player);
            }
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

        // Core reloads sConfig and dispatches OnAfterConfigLoad(true), which reloads
        // the module config and restarts its runtime services. Do not load again here.
        sWorld.LoadConfigSettings(true);
        handler->PSendSysMessage("Azeroth Friend config reloaded. Enable=[%s] BotControl=[%s] NativeMode=[%s]",
            sAzerothFriendConfig->enable ? "1" : "0",
            sAzerothFriendConfig->botControlEnable ? "1" : "0",
            sAzerothFriendConfig->nativeModeEnable ? "1" : "0");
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
        uint32 const autoFlag = automatic ? 1u : 0u;
        bool const autopilot = Autopilot_IsActive();
        if (!CharacterDatabase.DirectPExecute(
                "UPDATE azeroth_friend_bots SET autonomy_enabled=%u,bridge_enabled=%u,"
                "action_mode=IF(%u=1,'automatic',action_mode),control_revision=control_revision+1 "
                "WHERE bot_guid=%u AND master_guid=%u",
                autoFlag, autoFlag, autoFlag, guid, ownerGuid))
        {
            handler->SendSysMessage("Azeroth Friend [Denied]: Could not save the control mode.");
            return true;
        }
        if (autopilot)
        {
            CharacterDatabase.PExecute(
                "INSERT INTO azeroth_friend_autopilot (bot_guid,mode) VALUES (%u,%u) "
                "ON DUPLICATE KEY UPDATE mode=VALUES(mode)",
                guid, automatic ? 1u : 2u);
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
            ++control.controlRevision;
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
        EnsureNativeCompanion(player, bot);
        if (sAFDispatcher)
            sAFDispatcher->InterruptBotPlan(botGuid, "Owner claimed bot", false);
        if (!AzerothFriendBotController::ClaimBot(bot))
        {
            handler->SendSysMessage("Azeroth Friend could not claim the companion.");
            return true;
        }
        if (!CharacterDatabase.DirectPExecute("UPDATE azeroth_friend_bots SET bridge_enabled=0, autonomy_enabled=0, "
            "control_revision=control_revision+1 WHERE bot_guid=%u", botGuid))
        {
            handler->SendSysMessage("Azeroth Friend [Warning]: Claim applied in memory, but DB update failed.");
        }
        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord control;
            if (sAFLiveState->GetBotControl(botGuid, control))
            {
                control.bridgeEnabled = false;
                control.autonomyEnabled = false;
                ++control.controlRevision;
                sAFLiveState->UpsertBotControl(control);
            }
            sAFLiveState->RequestFullRefresh(botGuid);
            sAFLiveState->RefreshBotControlAsync();
        }
        handler->PSendSysMessage("Azeroth Friend [Claimed]: %s (manual control active, autonomy paused).", bot->GetName());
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
        EnsureNativeCompanion(player, bot);
        AzerothFriendBotController::ReleaseBot(bot);
        if (!CharacterDatabase.DirectPExecute("UPDATE azeroth_friend_bots SET bridge_enabled=1, autonomy_enabled=0, "
            "control_revision=control_revision+1 WHERE bot_guid=%u", botGuid))
        {
            handler->SendSysMessage("Azeroth Friend [Warning]: Release applied in memory, but DB update failed.");
        }
        if (sAFLiveState)
        {
            AzerothFriend::BotControlRecord control;
            if (sAFLiveState->GetBotControl(botGuid, control))
            {
                control.bridgeEnabled = true;
                control.autonomyEnabled = false;
                ++control.controlRevision;
                sAFLiveState->UpsertBotControl(control);
            }
            sAFLiveState->RequestFullRefresh(botGuid);
            sAFLiveState->RefreshBotControlAsync();
        }
        handler->PSendSysMessage("Azeroth Friend [Released]: %s (bridge enabled, autonomy paused).", bot->GetName());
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

        EnsureNativeCompanion(player, bot);
        sAFEnvironment->BroadcastNativeSuggestions(bot, player, scope);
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

    bool HandleCadence(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend cadence", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string c = ToLowerAscii(TakeWord(input));
        if (!c.empty() && c != "status")
        {
            if (c == "normal")
                c = "medium";
            if (c != "low" && c != "medium" && c != "high")
            {
                handler->SendSysMessage("Syntax: .azerothfriend cadence [low|medium|high|status]");
                return true;
            }
            sAzerothFriendConfig->SetThinkingCadence(c);
        }

        auto const& profile = sAzerothFriendConfig->GetThinkingProfile();
        handler->PSendSysMessage("Azeroth Friend Thinking: %s (%us cadence, %us plan interval, %u max tokens, %u max steps)",
            profile.bracket.c_str(),
            profile.cadenceSeconds,
            profile.planIntervalSeconds,
            profile.maxTokens,
            profile.maxPlanSteps);
        return true;
    }

    void PrintRunUsageSummary(ChatHandler* handler)
    {
        handler->SendSysMessage("Syntax: .azerothfriend run <botName|@role> <action> [args]");
        handler->SendSysMessage("Movement: follow, stay, stop, come, guard, set_guard, free, wander, roam_nearby [r], flee, runaway, mount, dismount, summon, move_to <x> <y> <z> [range], formation <near|queue|chaos|circle|line|shield|arrow|melee|far|default|reset>, stance <near|tank|turnback|behind>");
        handler->SendSysMessage("Tactics: attack [guid|master], attack_my_target, stop_combat, interrupt [guid], focus_skull [guid], rti <mark|none|?>, attack_rti, pull_rti, taunt, cast <spellId|name> [guid], cast_on <spell> <target>, racial | [owner] pull/pull_back [guid] [0..60] [ranged|body], end_pull, engage, spread [2..25] [step|on|off|stop|reset], spread_reset, cc_mark [mark], aoe/auto_cc/focus_fire/kite/threat/boost/cc [on|off|toggle], strategy <spec>, dungeon_step, raid_tactic");
        handler->SendSysMessage("Recovery: eat_drink, food, drink, rebuff, cure [target], healing_potion, mana_potion, healthstone, potions [on|off|toggle], save_mana <1..5|*|?>, campfire_cook | [owner] ready, release, revive");
        handler->SendSysMessage("Inventory & Quests [owner]: repair, sell [item], buy <item> [n], buy_back, loot, loot_all, loot_sweep [r], loot_filter <filter> [item], open_items, equip <item>, unequip <item|slot>, use_item <item>, equip_upgrades, bags, mail [take], gather_start [kind] [s] [r], fish_start [s], craft <item> [n], nearby_quests, accept_quest <id>, accept_all_quests, turn_in_quest <id>, talk_to [name], quest_summary, clean_quests, trainer_learn, talents [spec|auto|reset|link], bind_home, hearthstone");
        handler->SendSysMessage("Party & Status: invite [player], leave_group, give_leader, group_share [id], stats, who, tell_attackers, tell_target | .azerothfriend order <@all|@tank|@heal|@dps|@melee|@ranged> <action> [args] | .azerothfriend cancel <bot|@role> [scope]");
        handler->SendSysMessage("Discover more: .azerothfriend catalog <movement|tactics|recovery|quest|loot|economy|social|strategy|autopilot|queued|owner|actionName>");
    }

    bool IsRetinueDirectCommand(std::string const& canonicalAction)
    {
        return canonicalAction == "save_mana" || canonicalAction == "set_guard" ||
               canonicalAction == "bind_home" || canonicalAction == "rti" ||
               canonicalAction == "attack_rti" || canonicalAction == "pull_rti" ||
               canonicalAction == "stats" || canonicalAction == "who" ||
               canonicalAction == "tell_attackers" || canonicalAction == "tell_target" ||
               canonicalAction == "buy_back" || canonicalAction == "clean_quests" ||
               canonicalAction == "cure" || canonicalAction == "taunt" ||
               canonicalAction == "potions";
    }

    bool TryExecuteRetinueDirectCommand(Player* issuer, Player* bot, std::string const& canonicalAction,
                                        std::string const& rawArg, std::string& outMessage)
    {
        if (!issuer || !bot)
        {
            outMessage = "Invalid issuer or bot.";
            return false;
        }
        std::string const trimmed = TrimCopy(rawArg);
        std::string const lowerArg = ToLowerAscii(trimmed);

        if (canonicalAction == "save_mana")
        {
            std::string level = lowerArg.empty() ? "?" : lowerArg;
            if (level != "1" && level != "2" && level != "3" && level != "4" && level != "5" &&
                level != "*" && level != "?")
            {
                outMessage = "Usage: save_mana <1..5|*|?>";
                return false;
            }
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "save mana " + level, issuer);
            outMessage = ok ? ("save mana " + level + " dispatched.") : "save mana failed.";
            return ok;
        }
        if (canonicalAction == "set_guard")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "position guard set", issuer);
            outMessage = ok ? "guard position set." : "failed to set guard position.";
            return ok;
        }
        if (canonicalAction == "bind_home")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "home", issuer);
            outMessage = ok ? "bind home dispatched." : "bind home failed.";
            return ok;
        }
        if (canonicalAction == "rti")
        {
            std::string mark = lowerArg.empty() ? "?" : lowerArg;
            if (mark == "clear")
                mark = "none";
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "rti " + mark, issuer);
            outMessage = ok ? ("rti " + mark + " dispatched.") : "rti failed.";
            return ok;
        }
        if (canonicalAction == "attack_rti")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "attack rti", issuer);
            outMessage = ok ? "attack rti dispatched." : "attack rti failed.";
            return ok;
        }
        if (canonicalAction == "pull_rti")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "pull rti", issuer);
            outMessage = ok ? "pull rti dispatched." : "pull rti failed.";
            return ok;
        }
        if (canonicalAction == "stats")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "stats", issuer);
            outMessage = ok ? "stats requested." : "stats failed.";
            return ok;
        }
        if (canonicalAction == "who")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "who", issuer);
            outMessage = ok ? "who requested." : "who failed.";
            return ok;
        }
        if (canonicalAction == "tell_attackers")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "attackers", issuer);
            outMessage = ok ? "attackers report requested." : "attackers report failed.";
            return ok;
        }
        if (canonicalAction == "tell_target")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "tell target", issuer);
            outMessage = ok ? "target report requested." : "target report failed.";
            return ok;
        }
        if (canonicalAction == "buy_back")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "bb", issuer);
            outMessage = ok ? "buy back dispatched." : "buy back failed.";
            return ok;
        }
        if (canonicalAction == "clean_quests")
        {
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "clean quest log", issuer);
            outMessage = ok ? "clean quest log dispatched." : "clean quest log failed.";
            return ok;
        }
        if (canonicalAction == "potions")
        {
            std::string spec = "+potions";
            if (lowerArg == "off" || lowerArg == "false" || lowerArg == "0")
                spec = "-potions";
            else if (lowerArg == "toggle")
                spec = "~potions";
            else if (!lowerArg.empty() && lowerArg != "on" && lowerArg != "true" && lowerArg != "1")
            {
                outMessage = "Usage: potions [on|off|toggle]";
                return false;
            }
            bool const ok = AzerothFriendBotController::ExecutePlayerbotCommand(bot, "react " + spec, issuer);
            outMessage = ok ? ("potions strategy (" + spec + ") updated.") : "potions update failed.";
            return ok;
        }
        if (canonicalAction == "taunt")
        {
            Unit* target = issuer->GetSelectedUnit();
            if (!target || !target->IsAlive() || bot->IsFriendlyTo(target))
                target = bot->GetSelectedUnit();
            if (!target || !target->IsAlive() || bot->IsFriendlyTo(target))
                target = bot->GetVictim();
            if (!target || !target->IsAlive() || bot->IsFriendlyTo(target))
            {
                outMessage = "taunt: no live hostile target.";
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
                        outMessage = std::string("taunt dispatched (") + spell + ").";
                        return true;
                    }
                }
            }
            outMessage = "taunt: no ready taunt spell.";
            return false;
        }
        if (canonicalAction == "cure")
        {
            Unit* target = nullptr;
            if (lowerArg.empty() || lowerArg == "me" || lowerArg == "us" || lowerArg == "master")
                target = issuer;
            else if (lowerArg == "self" || lowerArg == "yourself")
                target = bot;
            else if (Player* p = sObjectAccessor.FindPlayerByName(trimmed.c_str()))
            {
                if (p->IsInWorld() && p->GetMap() == bot->GetMap())
                    target = p;
            }
            if (!target || !target->IsAlive())
            {
                outMessage = "cure: target unavailable.";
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
                        outMessage = std::string("cure dispatched (") + spell + " on " + target->GetName() + ").";
                        return true;
                    }
                }
            }
            outMessage = "cure: no ready dispel/cleanse spell.";
            return false;
        }
        return false;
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
            if (item.queued)
            {
                std::string const cmdText = std::string(".af order ") +
                    AzerothFriendPartyOrders::TargetSelectorName(selector) + " " + action +
                    (actionArg.empty() ? "" : (" " + actionArg));
                RecordCommandDirectiveState(item.guid.GetCounter(), action, actionArg, cmdText);
            }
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
            std::string const canonical = CanonicalRunAction(action);
            if (IsRetinueDirectCommand(canonical))
            {
                AzerothFriendPartyOrders::PartyReadinessReport const report =
                    AzerothFriendPartyOrders::EvaluatePartyReadiness(player, selector);
                if (!report.authorized)
                {
                    handler->PSendSysMessage("Azeroth Friend [Denied]: %s", report.denyReason.c_str());
                    return true;
                }
                if (report.entries.empty())
                {
                    handler->PSendSysMessage("Azeroth Friend [Role Order %s]: no verified owned bots matched.",
                        AzerothFriendPartyOrders::TargetSelectorName(selector));
                    return true;
                }
                std::size_t dispatched = 0;
                for (AzerothFriendPartyOrders::BotReadinessEntry const& entry : report.entries)
                {
                    if (dispatched >= AzerothFriendPartyOrders::kMaxRoleOrderTargets)
                        break;
                    Player* targetBot = sObjectAccessor.FindPlayer(entry.guid);
                    if (!targetBot || !targetBot->IsInWorld())
                        continue;
                    ++dispatched;
                    std::string msg;
                    bool const ok = TryExecuteRetinueDirectCommand(player, targetBot, canonical, actionArg, msg);
                    if (ok)
                    {
                        std::string const cmdText = ".af run " + botName + " " + action +
                            (actionArg.empty() ? "" : (" " + actionArg));
                        RecordCommandDirectiveState(targetBot->GetObjectGuid().GetCounter(), canonical, actionArg, cmdText);
                    }
                    handler->PSendSysMessage("Azeroth Friend [%s -> %s]: %s",
                        targetBot->GetName(), ok ? "OK" : "Denied", msg.c_str());
                }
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

        std::string const directAction = CanonicalRunAction(action);
        if (IsRetinueDirectCommand(directAction))
        {
            std::string msg;
            bool const ok = TryExecuteRetinueDirectCommand(player, bot, directAction, actionArg, msg);
            if (ok)
            {
                std::string const cmdText = ".af run " + botName + " " + action +
                    (actionArg.empty() ? "" : (" " + actionArg));
                RecordCommandDirectiveState(bot->GetObjectGuid().GetCounter(), directAction, actionArg, cmdText);
            }
            handler->PSendSysMessage("Azeroth Friend [%s]: %s", ok ? "OK" : "Denied", msg.c_str());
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

        std::string const cmdText = ".af run " + botName + " " + action + (actionArg.empty() ? "" : (" " + actionArg));
        RecordCommandDirectiveState(bot->GetObjectGuid().GetCounter(), action, actionArg, cmdText);

        AzerothFriendShared::InvalidateControl(bot);
        sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "Owner run command", false);
        handler->PSendSysMessage("Azeroth Friend [Queued]: %s -> %s", bot->GetName(), action.c_str());
        return true;
    }

    bool ExecutePartyReady(ChatHandler* handler, char const* args)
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
            AzerothFriendPartyOrders::EvaluatePartyReadiness(player, selector, true);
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
            if (!entry.suppliesSummary.empty())
                vitals += " | " + entry.suppliesSummary;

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
            if (!item.denied && sAFLiveState)
            {
                uint32 const botGuid = item.guid.GetCounter();
                std::string const cmdText = ".af cancel " + targetSpec + (rawScope.empty() ? "" : (" " + rawScope));
                sAFLiveState->RecordPastCommand(botGuid, cmdText);
                if (scope == AzerothFriendPartyOrders::CancelScope::All ||
                    scope == AzerothFriendPartyOrders::CancelScope::Plan ||
                    scope == AzerothFriendPartyOrders::CancelScope::Hunt)
                {
                    sAFLiveState->ClearStandingDirective(botGuid);
                }
            }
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
            if (ok && sAFLiveState)
            {
                uint32 const botGuid = bot->GetObjectGuid().GetCounter();
                sAFLiveState->RecordPastCommand(botGuid, ".af hunt " + botName + " " + sub);
                sAFLiveState->ClearStandingDirective(botGuid);
            }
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
            if (ok && sAFLiveState)
            {
                uint32 const botGuid = bot->GetObjectGuid().GetCounter();
                std::string const cmdText = ".af hunt " + botName + (argStr.empty() ? "" : (" " + argStr));
                sAFLiveState->RecordPastCommand(botGuid, cmdText);
                sAFLiveState->SetStandingDirective(botGuid, "grind", cmdText);
            }
        }

        handler->PSendSysMessage("Azeroth Friend [%s]: %s", ok ? "OK" : "Denied", msg.c_str());
        return true;
    }

    bool IsGroupFinderRoleMask(std::string const& roles)
    {
        return !roles.empty() && roles.size() <= 3 && roles.find_first_not_of("thd") == std::string::npos;
    }

    bool IsGroupFinderInstanceList(std::string const& instances)
    {
        if (instances.empty() || instances.size() > 200 || instances.front() == ':' || instances.back() == ':')
            return false;
        if (instances.find("::") != std::string::npos || std::count(instances.begin(), instances.end(), ':') >= 10)
            return false;
        return std::all_of(instances.begin(), instances.end(), [](unsigned char ch)
        {
            return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == ':';
        });
    }

    bool ExecuteGroupFinder(ChatHandler* handler, char const* args)
    {
        WorldSession* session = nullptr;
        Player* owner = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend lft", session, owner))
            return handler != nullptr;
        if (!IsModuleEnabled() || sScriptMgr.IsBotManaged(owner))
        {
            handler->SendSysMessage("Azeroth Friend group finder is unavailable for this session.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const operation = ToLowerAscii(TakeWord(input));
        std::string const first = ToLowerAscii(TakeWord(input));
        std::string const second = ToLowerAscii(TakeWord(input));
        bool const noExtraArgs = TrimCopy(input).empty();
        if (noExtraArgs && first.empty() && (operation.empty() || operation == "status" || operation == "leave" || operation == "accept"))
        {
            if (operation == "leave")
                handler->SendSysMessage(sLFTMgr.LeaveQueue(owner) ? "Left the native dungeon queue or role check." : "No native dungeon queue or role check to leave.");
            else if (operation == "accept")
                handler->SendSysMessage(sLFTMgr.AcceptOffer(owner) ? "Accepted your native dungeon proposal." : "No active dungeon proposal to accept.");
            else
            {
                ObjectGuid const guid = owner->GetObjectGuid();
                handler->SendSysMessage(sLFTMgr.IsInOffer(guid) ? "Dungeon proposal active. Confirm it in the native group finder." :
                    sLFTMgr.IsQueued(guid) ? "Queued in the native dungeon finder." : "No active dungeon queue or proposal. Check the native group finder for a pending role check.");
                sLFTMgr.HandleAddonMessage(owner, CHAT_MSG_GUILD, "TW_LFG\tC2S_GET_QUEUE_STATUS");
            }
            return true;
        }

        uint32 listingId = 0;
        if (operation == "listings" && second.empty() && noExtraArgs &&
            (first.empty() || (TryParseStrictUint32(first, listingId) && listingId > 0)))
        {
            sLFTMgr.HandleAddonMessage(owner, CHAT_MSG_GUILD, listingId ?
                "TW_LFG\tC2S_GET_GROUP_DETAILS;" + std::to_string(listingId) : "TW_LFG\tC2S_GET_GROUPS_LIST");
            handler->SendSysMessage("Requested listings in the native group finder.");
            return true;
        }

        if (noExtraArgs && operation == "join" && IsGroupFinderRoleMask(first) && IsGroupFinderInstanceList(second))
        {
            sLFTMgr.HandleAddonMessage(owner, CHAT_MSG_GUILD, "TW_LFG\tC2S_QUEUE_JOIN;" + second + ";" + first);
            handler->SendSysMessage("Dungeon queue request submitted. Check the native group finder for the role check or validation result.");
            return true;
        }

        if (noExtraArgs && operation == "role" && !first.empty() && IsGroupFinderRoleMask(second))
        {
            std::string const payload = "TW_LFG\tC2S_ROLECHECK_RESPONSE;" + second;
            if (first == "me")
            {
                sLFTMgr.HandleAddonMessage(owner, CHAT_MSG_GUILD, payload);
                handler->SendSysMessage("Sent your role response to the native group finder.");
                return true;
            }

            if (!AzerothFriendBotAdapter::IsBotSupportCompiled() ||
                !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
            {
                handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
                return true;
            }

            Group* group = owner->GetGroup();
            if (!group || group->isRaidGroup() || !group->IsLeader(owner->GetObjectGuid()))
            {
                handler->SendSysMessage("You must lead the dungeon party to answer for your companion.");
                return true;
            }

            std::string reason;
            Player* bot = ResolveVerifiedOwnedBot(handler, owner, first, reason);
            if (!bot || !bot->IsInWorld() || bot->GetGroup() != group || AzerothFriendBotController::IsBotClaimed(bot))
            {
                handler->PSendSysMessage("Azeroth Friend [Denied]: %s", reason.empty() ? "Select an available companion in your dungeon party." : reason.c_str());
                return true;
            }
            sLFTMgr.HandleAddonMessage(bot, CHAT_MSG_GUILD, payload);
            handler->PSendSysMessage("Sent %s's role response. The native role check validates class eligibility and party membership.", bot->GetName());
            return true;
        }

        handler->SendSysMessage("Syntax: .af lft <status|join <roles> <code[:code...]>|role <me|companion> <roles>|accept|leave|listings [id]>");
        return true;
    }

    bool ExecuteSurvey(ChatHandler* handler, char const* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend survey", session, player))
            return handler != nullptr;
        if (!IsModuleEnabled() || !AzerothFriendBotAdapter::IsBotSupportCompiled() ||
            !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const report = ToLowerAscii(TakeWord(input));
        std::string const rest = TrimCopy(input);
        uint32 before = 0;
        if (botName.empty() || (report != "hazards" && report != "pull" && report != "loot" && report != "tactical") ||
            (!rest.empty() && (report != "loot" || !TryParseStrictUint32(rest, before) || !before)))
        {
            handler->SendSysMessage("Syntax: .af survey <bot> <hazards|pull|tactical|loot [before]>");
            return true;
        }

        std::string message;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, message);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", message.c_str());
            return true;
        }
        if (report == "tactical")
        {
            AzerothFriend::TacticalSignals signals;
            if (!sAFTacticalFeedback->GetSignalsSnapshot(bot, signals))
            {
                handler->PSendSysMessage("No recent tactical snapshot for %s.", bot->GetName());
                return true;
            }
            handler->PSendSysMessage("%s has %u attacker(s), %u nearby hazard(s), %u harmful debuff(s), and %u nearby dead party member(s).%s%s",
                bot->GetName(), unsigned(signals.threatCount), unsigned(signals.nearbyHazardCount),
                unsigned(signals.harmfulDebuffCount), unsigned(signals.deadPartyMemberCount),
                signals.inHazard ? " Standing in a hazard." : "",
                signals.isEatingOrDrinking ? " Eating or drinking." : signals.needsRecovery ? " Needs recovery." : "");
            return true;
        }
        if (report == "loot")
        {
            uint32 next = 0;
            auto const page = AzerothFriendLootHistory::ReadPage(player->GetObjectGuid(), bot->GetObjectGuid(), before, next);
            if (page.empty())
                handler->SendSysMessage("No matching recent loot events.");
            for (std::string const& line : page)
                handler->SendSysMessage(line.c_str());
            if (next)
                handler->PSendSysMessage("Older entries: .af survey %s loot %u", bot->GetName(), next);
            return true;
        }

        bool const ok = report == "hazards" ? AzerothFriendBotController::ReportHazards(bot, player, message)
                                             : AzerothFriendBotController::PreviewPull(bot, player, message);
        handler->PSendSysMessage("Azeroth Friend [%s]: %s", ok ? "OK" : "Denied", message.c_str());
        return true;
    }

    bool ExecuteDungeon(ChatHandler* handler, char const* args)
    {
        WorldSession* session = nullptr;
        Player* owner = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend dungeon", session, owner))
            return handler != nullptr;
#if HAVE_TORTOISEBOTS
        if (!IsModuleEnabled() || sScriptMgr.IsBotManaged(owner) ||
            !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled for this session.");
            return true;
        }

        std::string input = args ? args : "";
        std::string verb = ToLowerAscii(TakeWord(input));
        if (verb.empty())
            verb = "status";
        if (verb != "start" && verb != "pause" && verb != "resume" && verb != "skip" &&
            verb != "stop" && verb != "status" && verb != "list" && verb != "mode" && verb != "here")
        {
            handler->SendSysMessage("Syntax: .af dungeon <start [native run options]|pause|resume|skip|stop|status|list|mode|here>");
            return true;
        }

        if (verb == "start")
        {
            for (auto const& companion : AzerothFriendBotAdapter::ListOwnedBots(owner))
            {
                Player* bot = sObjectAccessor.FindPlayer(companion.guid);
                uint32 const guid = companion.guid.GetCounter();
                if (!bot)
                    continue;
                bool const inRunScope = (bot->GetGroup() && bot->IsInSameRaidWith(owner)) ||
                    TortoiseBots::BotCommands::IsCommandedBy(owner, bot);
                if (!inRunScope)
                    continue;
                if ((sAFDispatcher && sAFDispatcher->HasActiveOrPendingPlan(guid)) ||
                    AzerothFriendBotController::IsBotClaimed(bot) ||
                    AzerothFriendAiControl::IsLeased(bot) ||
                    AzerothFriendAiControl::HasActiveNpcHold(guid) ||
                    AzerothFriendHunt::HasActiveHunt(guid) ||
                    AzerothFriendBotController::HasPendingNpcInteraction(guid) ||
                    AzerothFriendProfessions::HasActiveErrand(guid) ||
                    AzerothFriendProfessions::HasActiveFishing(guid))
                {
                    handler->PSendSysMessage("Let %s finish current companion work or cancel it before starting a dungeon run.", bot->GetName());
                    return true;
                }
            }
        }

        std::string const nativeCommand = "bot run " + verb + " " + TrimCopy(input);
        return TortoiseBots::BotCommands::TryHandleBotCommand(handler, nativeCommand.c_str());
#else
        (void)args;
        handler->SendSysMessage("Dungeon runs require statically linked TortoiseBots.");
        return true;
#endif
    }

    bool EnqueueFieldCommand(ChatHandler* handler, char const* args, FieldCommand command)
    {
        WorldSession* session = nullptr;
        Player* owner = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend", session, owner))
            return handler != nullptr;
        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        if (input.size() > 230)
        {
            handler->SendSysMessage("Azeroth Friend command is too long.");
            return true;
        }
        ObjectGuid const guid = owner->GetObjectGuid();
        {
            std::lock_guard<std::mutex> lock(gFieldCommandsMutex);
            auto const ownedPending = std::count_if(gFieldCommands.begin(), gFieldCommands.end(),
                [guid](PendingFieldCommand const& entry) { return entry.owner == guid; });
            if (gFieldCommands.size() < 64 && ownedPending < 4)
            {
                gFieldCommands.push_back({guid, session->GetAccountId(), command, std::move(input),
                    std::chrono::steady_clock::now() + std::chrono::seconds(5)});
                return true;
            }
        }
        handler->SendSysMessage("Azeroth Friend field command queue is busy. Try again shortly.");
        return true;
    }

    bool HandlePartyReady(ChatHandler* handler, char* args) { return EnqueueFieldCommand(handler, args, FieldCommand::Readiness); }
    bool HandleSurvey(ChatHandler* handler, char* args) { return EnqueueFieldCommand(handler, args, FieldCommand::Survey); }
    bool HandleGroupFinder(ChatHandler* handler, char* args) { return EnqueueFieldCommand(handler, args, FieldCommand::GroupFinder); }
    bool HandleDungeon(ChatHandler* handler, char* args) { return EnqueueFieldCommand(handler, args, FieldCommand::Dungeon); }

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
            handler->SendSysMessage("Syntax: .af quests <botName> [nearby [radius 5..60] | accept <questId> | accept_all | turnin <questId> [reward slot]]");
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
            if (AzerothFriendBotController::IsBotClaimed(bot))
            {
                handler->SendSysMessage("Azeroth Friend [Denied]: Companion is under manual control.");
                return true;
            }
            if (sAFDispatcher)
                sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "owner quest accept", false);
            ok = AzerothFriendBotController::AcceptQuest(bot, questId, msg, player);
        }
        else if (sub == "turnin")
        {
            std::string params = rest;
            uint32 questId = 0;
            uint32 oneBasedChoice = 0;
            std::string const idToken = TakeWord(params);
            std::string const choiceToken = TakeWord(params);
            if (!TryParseStrictUint32(idToken, questId) || !questId || !TrimCopy(params).empty() ||
                (!choiceToken.empty() && (!TryParseStrictUint32(choiceToken, oneBasedChoice) || !oneBasedChoice)))
            {
                handler->SendSysMessage("Syntax: .af quests <bot> turnin <questId> [reward slot starting at 1]");
                return true;
            }
            if (AzerothFriendBotController::IsBotClaimed(bot))
            {
                handler->SendSysMessage("Azeroth Friend [Denied]: Companion is under manual control.");
                return true;
            }
            std::optional<uint32> rewardChoice;
            if (oneBasedChoice)
                rewardChoice = oneBasedChoice - 1;
            if (sAFDispatcher)
                sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "owner quest turn-in", false);
            ok = AzerothFriendBotController::TurnInQuest(bot, questId, msg, rewardChoice, player);
            AzerothFriendShared::SendOrderFeedback(bot, player, ok ? "accepted" : "declined", "turn_in_quest", msg);
        }
        else if (sub == "accept_all" || sub == "all")
        {
            if (!rest.empty())
            {
                handler->SendSysMessage("Syntax: .azerothfriend quests <botName> accept_all");
                return true;
            }
            if (AzerothFriendBotController::IsBotClaimed(bot))
            {
                handler->SendSysMessage("Azeroth Friend [Denied]: Companion is under manual control.");
                return true;
            }
            if (sAFDispatcher)
                sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "owner quest accept_all", false);
            ok = AzerothFriendBotController::AcceptNearbyEligibleQuests(bot, player, msg);
        }
        else
        {
            handler->SendSysMessage("Syntax: .af quests <botName> [nearby [radius 5..60] | accept <questId> | accept_all | turnin <questId> [reward slot]]");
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

        AzerothFriend::BridgeDiagnostics const dg = sAFLiveState->GetDiagnostics();
        handler->PSendSysMessage("NativeDiag: tokens=%u ramBytes=%llu ramBots=%u diag=%s",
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

    bool HandleTrace(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend trace", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string botName = TakeWord(input);
        if (!TrimCopy(input).empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend trace [botName]");
            return true;
        }
        if (botName.empty())
        {
            if (Unit* selected = player->GetSelectedUnit())
            {
                if (selected->IsPlayer() && selected != player)
                    botName = selected->GetName();
            }
            if (botName.empty())
            {
                auto const ownedBots = AzerothFriendBotAdapter::ListOwnedBots(player);
                if (ownedBots.size() == 1)
                    botName = ownedBots.front().name;
            }
        }
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend trace [botName] (or target your companion).");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        auto const lines = sAFNativeProvider->FormatPromptTraceLines(bot->GetObjectGuid().GetCounter());
        if (lines.empty())
            handler->PSendSysMessage("Azeroth Friend: No prompt trace recorded for %s.", bot->GetName());
        for (std::string const& line : lines)
            handler->SendSysMessage(line.c_str());
        return true;
    }

    bool HandleBrain(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend brain", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string botName = TakeWord(input);
        if (!TrimCopy(input).empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend brain [botName]");
            return true;
        }
        if (botName.empty())
        {
            if (Unit* selected = player->GetSelectedUnit())
            {
                if (selected->IsPlayer() && selected != player)
                    botName = selected->GetName();
            }
        }
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend brain <botName> (or target your companion).");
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
        AzerothFriend::AFBrainStatusSnapshot const snap = sAFTacticalFeedback->GetBrainStatusSnapshot(botGuid);
        handler->PSendSysMessage("Azeroth Friend [Brain %s]: Owner=%s (%s) | Ticks=%llu | Actions=%llu | NoMove=%s",
                                 bot->GetName(),
                                 snap.ownerName.empty() ? "None" : snap.ownerName.c_str(),
                                 snap.ownerReason.empty() ? "-" : snap.ownerReason.c_str(),
                                 static_cast<unsigned long long>(snap.ticks),
                                 static_cast<unsigned long long>(snap.actionsTriggered),
                                 snap.noMove ? "YES" : "NO");
        handler->PSendSysMessage("Azeroth Friend [Brain %s]: LastBand=%s | Action=%s | Outcome=%s | Reason=%s",
                                 bot->GetName(),
                                 snap.lastBandName.empty() ? "Idle(0)" : snap.lastBandName.c_str(),
                                 snap.lastAction.empty() ? "none" : snap.lastAction.c_str(),
                                 snap.lastOutcome.empty() ? "idle" : snap.lastOutcome.c_str(),
                                 snap.lastReason.empty() ? "-" : snap.lastReason.c_str());
        std::string combat, nonCombat, reaction;
        if (AzerothFriendBotAdapter::GetActiveStrategiesSummary(bot, combat, nonCombat, reaction))
        {
            handler->PSendSysMessage("Azeroth Friend [Strategies %s] co: %s", bot->GetName(), combat.empty() ? "none" : combat.c_str());
            handler->PSendSysMessage("Azeroth Friend [Strategies %s] nc: %s", bot->GetName(), nonCombat.empty() ? "none" : nonCombat.c_str());
            handler->PSendSysMessage("Azeroth Friend [Strategies %s] react: %s", bot->GetName(), reaction.empty() ? "none" : reaction.c_str());
        }
        if (snap.activeHolds.empty())
        {
            handler->PSendSysMessage("Azeroth Friend [Brain %s]: Holds=none", bot->GetName());
        }
        else
        {
            for (AzerothFriend::AFActionHoldEntry const& hold : snap.activeHolds)
            {
                handler->PSendSysMessage("Azeroth Friend [Brain %s Hold]: %s(%u) -> %s (%us)",
                                         bot->GetName(),
                                         hold.action.c_str(),
                                         hold.targetGuid,
                                         hold.reason.c_str(),
                                         hold.remainingSeconds);
            }
        }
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

    bool HandleCraftList(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend craftlist", session, player))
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
            handler->SendSysMessage("Syntax: .azerothfriend craftlist <botName>");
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
        if (!AzerothFriendInspector::BuildCraftLines(player, bot, lines, denyReason))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Access denied." : denyReason.c_str());
            return true;
        }
        for (std::string const& line : lines)
            handler->SendSysMessage(line.c_str());

        AzerothFriendInspector::BroadcastCraftTelemetry(bot, player, denyReason);
        return true;
    }

    bool HandleChoices(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend choices", session, player))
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
            handler->SendSysMessage("Syntax: .azerothfriend choices <botName>");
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
        if (!AzerothFriendInspector::BuildChoicesLines(player, bot, lines, denyReason))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Access denied." : denyReason.c_str());
            return true;
        }
        for (std::string const& line : lines)
            handler->SendSysMessage(line.c_str());

        AzerothFriendInspector::BroadcastChoicesTelemetry(bot, player, denyReason);
        return true;
    }

    bool HandleNoop(ChatHandler* /*handler*/, char* /*args*/)
    {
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

static bool HandleAiMmo(ChatHandler* handler, char* args)
{
    WorldSession* session = nullptr;
    Player* player = nullptr;
    if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend aimmo", session, player))
        return handler != nullptr;
    if (!IsModuleEnabled())
    {
        handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
        return true;
    }
    bool const isDeveloper = session->GetSecurity() >= SEC_DEVELOPER;

    auto const nowMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    auto& rt = AzerothFriend::AiMmo::AiMmoBridgeRuntime::Instance();

    std::string raw = args ? args : "";
    auto trimStr = [](std::string& s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    };
    trimStr(raw);

    auto splitFirst = [&](std::string const& in, std::string& head, std::string& tail) {
        size_t const sp = in.find(' ');
        if (sp == std::string::npos) { head = in; tail.clear(); }
        else { head = in.substr(0, sp); tail = in.substr(sp + 1); trimStr(tail); }
    };

    std::string sub, rest;
    splitFirst(raw, sub, rest);
    for (char& ch : sub) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    bool const isPlayerAllowedSub = (sub == "bot" || sub == "diary" || sub == "tool" ||
                                     sub == "brain" || sub == "autonomy" || sub == "relationship");
    if (!isDeveloper && !isPlayerAllowedSub)
    {
        handler->SendSysMessage("[AI-MMO] This subcommand requires GM/developer access.");
        return true;
    }

    auto filterPayloadForRole = [isDeveloper](std::string const& payload) -> std::string {
        if (isDeveloper)
            return payload;
        std::istringstream iss(payload);
        std::ostringstream oss;
        std::string line;
        while (std::getline(iss, line))
        {
            if (line.rfind("CFG|", 0) == 0 ||
                line.rfind("LOG|", 0) == 0 ||
                line.rfind("GATES|", 0) == 0)
                continue;
            oss << line << '\n';
        }
        return oss.str();
    };

    uint64_t targetGuid = 0;
    Player* targetBot = nullptr;

    if (sub == "flag")
    {
        std::string name, val;
        splitFirst(rest, name, val);
        if (name.empty() || val.empty())
        {
            handler->SendSysMessage("Usage: .af aimmo flag <name> <on|off>");
            return true;
        }
        for (char& ch : val) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        bool const on = (val == "on" || val == "1" || val == "true");
        rt.Flags().Set(name, on);
        rt.Logs().Push("system", "Flag " + name + "=" + (on ? "on" : "off"), nowMs);
        handler->PSendSysMessage("[AI-MMO] Flag '%s' set to %s.", name.c_str(), on ? "ON" : "OFF");
    }
    else if (sub == "set")
    {
        std::string key, val;
        splitFirst(rest, key, val);
        std::string err;
        if (key.empty() || val.empty() || !rt.ApplyOptionKV(key, val, err))
        {
            handler->PSendSysMessage("[AI-MMO] %s", err.empty() ? "Usage: .af aimmo set <key> <value>" : err.c_str());
            return true;
        }
        rt.Logs().Push("system", "Option " + key + "=" + val, nowMs);
        handler->PSendSysMessage("[AI-MMO] Option '%s' updated to '%s'.", key.c_str(), val.c_str());
    }
    else if (sub == "mode")
    {
        std::string modeStr = rest;
        for (char& ch : modeStr) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (modeStr != "native" && modeStr != "python" && modeStr != "hybrid" && modeStr != "local")
        {
            handler->SendSysMessage("Usage: .af aimmo mode <native|python|hybrid|local>");
            return true;
        }
        auto const mode = AzerothFriend::AiMmo::ParseBackendMode(modeStr);
        rt.SetGlobalMode(mode);
        char const* modeName = AzerothFriend::AiMmo::BackendModeToString(mode);
        rt.Logs().Push("system", std::string("RuntimeMode=") + modeName, nowMs);
        handler->PSendSysMessage("[AI-MMO] Global runtime mode set to '%s'.", modeName);
    }
    else if (sub == "submode")
    {
        std::string sysName, modeStr;
        splitFirst(rest, sysName, modeStr);
        for (char& ch : modeStr) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (sysName.empty() ||
            (modeStr != "inherit" && modeStr != "native" && modeStr != "python" && modeStr != "local"))
        {
            handler->SendSysMessage("Usage: .af aimmo submode <subsystem> <inherit|native|python|local>");
            return true;
        }
        auto const subMode = AzerothFriend::AiMmo::ParseSubsystemBackend(modeStr);
        if (!rt.SetSubsystemMode(sysName, subMode))
        {
            handler->PSendSysMessage("[AI-MMO] Unknown subsystem '%s'.", sysName.c_str());
            return true;
        }
        char const* subModeName = AzerothFriend::AiMmo::SubsystemBackendToString(subMode);
        rt.Logs().Push("system", "SubMode " + sysName + "=" + subModeName, nowMs);
        handler->PSendSysMessage("[AI-MMO] Subsystem '%s' backend set to '%s'.", sysName.c_str(), subModeName);
    }
    else if (sub == "gate")
    {
        std::string gateName, statusAndNote, status, note;
        splitFirst(rest, gateName, statusAndNote);
        splitFirst(statusAndNote, status, note);
        if (gateName.empty() || status.empty() || !rt.Gates().SetGate(gateName, status, note, nowMs))
        {
            handler->SendSysMessage("Usage: .af aimmo gate <name> <pending|passed|failed> [note]");
            return true;
        }
        rt.Logs().Push("system", "Gate " + gateName + "=" + status, nowMs);
        handler->PSendSysMessage("[AI-MMO] Gate '%s' set to %s.", gateName.c_str(), status.c_str());
    }
    else if (sub == "reconcile")
    {
        std::string botName, actStr;
        splitFirst(rest, botName, actStr);
        uint64_t actId = static_cast<uint64_t>(std::strtoull(actStr.c_str(), nullptr, 10));
        uint64_t bGuid = 0;
        if (Player* p = sObjectAccessor.FindPlayerByName(botName.c_str()))
            bGuid = p->GetObjectGuid().GetCounter();
        else
            bGuid = static_cast<uint64_t>(std::strtoull(botName.c_str(), nullptr, 10));
        bool const ok = (bGuid != 0) && rt.ReconcileActivity(bGuid, actId);
        rt.Logs().Push("system", ok ? "Reconciled indeterminate lock" : "Reconcile miss", nowMs);
        handler->PSendSysMessage("[AI-MMO] Reconcile %s.", ok ? "cleared lock" : "found no matching lock");
        targetGuid = bGuid;
    }
    else if (sub == "clearlogs")
    {
        rt.Logs().Clear();
        handler->SendSysMessage("[AI-MMO] Live event log cleared.");
    }
    else if (sub == "panic")
    {
        std::string val = rest;
        for (char& ch : val) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (val != "on" && val != "off" && val != "1" && val != "0" && val != "true" && val != "false")
        {
            handler->SendSysMessage("Usage: .af aimmo panic <on|off>");
            return true;
        }
        bool const on = (val == "on" || val == "1" || val == "true");
        rt.SetPaidLlmPaused(on);
        rt.Logs().Push("system", on ? "Panic pause ON" : "Panic pause OFF", nowMs);
        handler->PSendSysMessage("[AI-MMO] Panic pause %s (paid LLM calls %s).", on ? "ON" : "OFF", on ? "paused" : "resumed");
    }
    else if (sub == "diary")
    {
        std::string botName, filter;
        splitFirst(rest, botName, filter);
        if (botName.empty())
        {
            handler->SendSysMessage("Usage: .af aimmo diary <botName> [filter]");
            return true;
        }
        if (!isDeveloper)
        {
            std::string denyReason;
            targetBot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
            if (!targetBot)
            {
                handler->PSendSysMessage("[AI-MMO] [Denied]: %s",
                    denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
                return true;
            }
            targetGuid = targetBot->GetObjectGuid().GetCounter();
        }
        else if (Player* p = sObjectAccessor.FindPlayerByName(botName.c_str()))
        {
            targetBot = p;
            targetGuid = p->GetObjectGuid().GetCounter();
        }
        else
        {
            targetGuid = static_cast<uint64_t>(std::strtoull(botName.c_str(), nullptr, 10));
        }
        if (targetGuid == 0)
        {
            handler->PSendSysMessage("[AI-MMO] Bot '%s' not found.", botName.c_str());
            return true;
        }
        std::string const payload = filterPayloadForRole(
            rt.BuildAddonTelemetryPayload(targetGuid, nowMs, isDeveloper ? filter : ""));
        unsigned diaryCount = 0;
        {
            std::istringstream iss(payload);
            std::string line;
            while (std::getline(iss, line))
            {
                if (line.rfind("DIARY|", 0) == 0)
                    ++diaryCount;
            }
        }
        AzerothFriendShared::SendTelemetry(targetBot ? targetBot : player, "FRIEND_AIMMO", payload, player);
        handler->PSendSysMessage("[AI-MMO] Diary synced for %s (%u entries).", botName.c_str(), diaryCount);
        return true;
    }
    else if (sub == "condense")
    {
        if (rest.empty())
        {
            handler->SendSysMessage("Usage: .af aimmo condense <botName>");
            return true;
        }
        std::string botName = rest;
        if (Player* p = sObjectAccessor.FindPlayerByName(botName.c_str()))
        {
            targetBot = p;
            targetGuid = p->GetObjectGuid().GetCounter();
        }
        else
        {
            targetGuid = static_cast<uint64_t>(std::strtoull(botName.c_str(), nullptr, 10));
        }
        if (targetGuid == 0)
        {
            handler->PSendSysMessage("[AI-MMO] Bot '%s' not found.", botName.c_str());
            return true;
        }
        auto const memories = rt.QueryMemories(targetGuid, AzerothFriend::AiMmo::MemoryAudience::Public, 0, 8);
        std::ostringstream summary;
        summary << "Condensed " << memories.size() << " recent memories";
        if (!memories.empty())
        {
            summary << ": " << memories.front().summary;
            if (memories.size() > 1)
                summary << " ... " << memories.back().summary;
        }
        std::string body = summary.str();
        if (body.size() > 220)
            body.resize(220);
        rt.Diary().AddEntry(targetGuid, 0, "", "calm", "condensed_memory", 2, "condensed", "Memory Summary", body, nowMs);
        rt.Logs().Push("system", "Diary condensed for " + botName, nowMs);
        handler->PSendSysMessage("[AI-MMO] Condensed %u memories into diary for %s.",
                                 static_cast<unsigned>(memories.size()), botName.c_str());
    }
    else if (sub == "tool")
    {
        std::string botName, toolRest, toolName, tail;
        splitFirst(rest, botName, toolRest);
        splitFirst(toolRest, toolName, tail);
        if (botName.empty() || toolName.empty())
        {
            handler->SendSysMessage("Usage: .af aimmo tool <botName> <toolName> [targetGuid] [note]");
            return true;
        }
        if (!isDeveloper)
        {
            std::string denyReason;
            targetBot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
            if (!targetBot)
            {
                handler->PSendSysMessage("[AI-MMO] [Denied]: %s",
                    denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
                return true;
            }
            targetGuid = targetBot->GetObjectGuid().GetCounter();
        }
        else
        {
            targetBot = sObjectAccessor.FindPlayerByName(botName.c_str());
            if (!targetBot)
            {
                handler->PSendSysMessage("[AI-MMO] [VALIDATION_ONLY] Bot '%s' is offline or not found.", botName.c_str());
                return true;
            }
            targetGuid = targetBot->GetObjectGuid().GetCounter();
        }

        uint64_t argTargetGuid = 0;
        std::string note;
        if (!tail.empty())
        {
            std::string firstTok, afterTok;
            splitFirst(tail, firstTok, afterTok);
            bool allDigits = !firstTok.empty();
            for (unsigned char ch : firstTok)
            {
                if (!std::isdigit(ch))
                {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits)
            {
                argTargetGuid = static_cast<uint64_t>(std::strtoull(firstTok.c_str(), nullptr, 10));
                note = afterTok;
            }
            else
            {
                note = tail;
            }
        }

        if (!rt.Flags().Get("tool_calls", true))
        {
            if (isDeveloper)
                rt.Logs().Push("decision", "Tool REJECTED bot=" + botName + " tool=" + toolName + " reason=tool_calls_disabled", nowMs);
            handler->PSendSysMessage("[AI-MMO] [VALIDATION_ONLY] Tool '%s' REJECTED for %s (tool_calls_disabled).",
                                     toolName.c_str(), botName.c_str());
        }
        else
        {
            AzerothFriend::AiMmo::ToolCallRequest req;
            req.botGuid = targetGuid;
            req.targetGuid = argTargetGuid;
            req.toolName = toolName;
            req.note = note;
            req.inCombat = targetBot->IsInCombat();
            req.nowMs = nowMs;

            auto const vr = rt.Tools().ValidateAndRecord(req);
            if (vr.allowed)
            {
                char const* canon = AzerothFriend::AiMmo::AllowedToolActionToString(vr.action);
                if (isDeveloper)
                    rt.Logs().Push("decision", "Tool OK bot=" + botName + " tool=" + canon, nowMs);
                handler->PSendSysMessage("[AI-MMO] [VALIDATION_ONLY] Tool '%s' ALLOWED for %s (no in-game action dispatched; target=%llu)%s%s.",
                                         canon, botName.c_str(),
                                         static_cast<unsigned long long>(argTargetGuid),
                                         vr.sanitizedNote.empty() ? "" : " note=",
                                         vr.sanitizedNote.c_str());
            }
            else
            {
                if (isDeveloper)
                    rt.Logs().Push("decision", "Tool REJECTED bot=" + botName + " tool=" + toolName + " reason=" + vr.rejectReason, nowMs);
                handler->PSendSysMessage("[AI-MMO] [VALIDATION_ONLY] Tool '%s' REJECTED for %s (%s).",
                                         toolName.c_str(), botName.c_str(), vr.rejectReason.c_str());
            }
        }
    }
    else if (sub == "brain")
    {
        std::string botName, extra;
        splitFirst(rest, botName, extra);
        if (botName.empty())
        {
            handler->SendSysMessage("Usage: .af aimmo brain <botName>");
            return true;
        }
        if (!isDeveloper)
        {
            std::string denyReason;
            targetBot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
            if (!targetBot)
            {
                handler->PSendSysMessage("[AI-MMO] [Denied]: %s",
                    denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
                return true;
            }
            targetGuid = targetBot->GetObjectGuid().GetCounter();
        }
        else if (Player* p = sObjectAccessor.FindPlayerByName(botName.c_str()))
        {
            targetBot = p;
            targetGuid = p->GetObjectGuid().GetCounter();
        }
        else
        {
            targetGuid = static_cast<uint64_t>(std::strtoull(botName.c_str(), nullptr, 10));
        }
        if (targetGuid == 0)
        {
            handler->PSendSysMessage("[AI-MMO] Bot '%s' not found.", botName.c_str());
            return true;
        }
        auto const lines = AzerothFriend::LivingBrain::LivingBrainRuntime::Instance().BuildBrainInspectorLines(targetGuid, nowMs);
        std::ostringstream oss;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            if (i > 0)
                oss << '\n';
            oss << lines[i];
        }
        AzerothFriendShared::SendTelemetry(targetBot ? targetBot : player, "FRIEND_AIMMO", oss.str(), player);
        handler->PSendSysMessage("[AI-MMO] Brain inspector synced for %s (%u lines).",
                                 botName.c_str(), static_cast<unsigned>(lines.size()));
        return true;
    }
    else if (sub == "autonomy")
    {
        std::string botName, levelStr;
        splitFirst(rest, botName, levelStr);
        if (botName.empty() || levelStr.empty())
        {
            handler->SendSysMessage("Usage: .af aimmo autonomy <botName> <0..4|manual|assisted|semi_autonomous|autonomous|living_player>");
            return true;
        }
        if (!isDeveloper)
        {
            std::string denyReason;
            targetBot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
            if (!targetBot)
            {
                handler->PSendSysMessage("[AI-MMO] [Denied]: %s",
                    denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
                return true;
            }
            targetGuid = targetBot->GetObjectGuid().GetCounter();
        }
        else if (Player* p = sObjectAccessor.FindPlayerByName(botName.c_str()))
        {
            targetBot = p;
            targetGuid = p->GetObjectGuid().GetCounter();
        }
        else
        {
            targetGuid = static_cast<uint64_t>(std::strtoull(botName.c_str(), nullptr, 10));
        }
        if (targetGuid == 0)
        {
            handler->PSendSysMessage("[AI-MMO] Bot '%s' not found.", botName.c_str());
            return true;
        }
        AzerothFriend::LivingBrain::AutonomyLevel level = AzerothFriend::LivingBrain::AutonomyLevel::SemiAutonomous;
        if (!AzerothFriend::LivingBrain::TryParseAutonomyLevel(levelStr, level))
        {
            handler->SendSysMessage("Usage: .af aimmo autonomy <botName> <0..4|manual|assisted|semi_autonomous|autonomous|living_player>");
            return true;
        }
        auto& livingBrain = AzerothFriend::LivingBrain::LivingBrainRuntime::Instance();
        livingBrain.SetAutonomyLevel(targetGuid, level, nowMs);
        char const* levelName = AzerothFriend::LivingBrain::AutonomyLevelToString(level);
        // Emit refreshed BRAIN| telemetry so UI panels update without a separate poll.
        auto const brainLines = livingBrain.BuildBrainInspectorLines(targetGuid, nowMs);
        std::ostringstream brainOss;
        for (size_t bi = 0; bi < brainLines.size(); ++bi)
        {
            if (bi > 0)
                brainOss << '\n';
            brainOss << brainLines[bi];
        }
        if (targetBot)
            AzerothFriendShared::SendTelemetry(targetBot, "FRIEND_AIMMO", brainOss.str(), player);
        handler->PSendSysMessage("[AI-MMO] Autonomy level for %s set to %u (%s).",
                                 botName.c_str(), static_cast<unsigned>(level), levelName);
        return true;
    }
    else if (sub == "relationship")
    {
        std::string botName, extra;
        splitFirst(rest, botName, extra);
        if (botName.empty())
        {
            handler->SendSysMessage("Usage: .af aimmo relationship <botName>");
            return true;
        }
        if (!isDeveloper)
        {
            std::string denyReason;
            targetBot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
            if (!targetBot)
            {
                handler->PSendSysMessage("[AI-MMO] [Denied]: %s",
                    denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
                return true;
            }
            targetGuid = targetBot->GetObjectGuid().GetCounter();
        }
        else if (Player* p = sObjectAccessor.FindPlayerByName(botName.c_str()))
        {
            targetBot = p;
            targetGuid = p->GetObjectGuid().GetCounter();
        }
        else
        {
            targetGuid = static_cast<uint64_t>(std::strtoull(botName.c_str(), nullptr, 10));
        }
        if (targetGuid == 0)
        {
            handler->PSendSysMessage("[AI-MMO] Bot '%s' not found.", botName.c_str());
            return true;
        }
        auto const rels = AzerothFriend::LivingBrain::LivingBrainRuntime::Instance().GetRelationships(targetGuid, 12);
        auto pctOf = [](float v) -> int {
            return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 100.0f));
        };
        std::ostringstream oss;
        for (size_t i = 0; i < rels.size(); ++i)
        {
            auto const& r = rels[i];
            if (i > 0)
                oss << '\n';
            oss << "REL|peer=" << r.peerGuid
                << "|kind=" << r.peerKind
                << "|fam=" << pctOf(r.familiarity)
                << "|trust=" << pctOf(r.trust)
                << "|friend=" << pctOf(r.friendship)
                << "|shared=" << r.sharedExperiences;
        }
        AzerothFriendShared::SendTelemetry(targetBot ? targetBot : player, "FRIEND_AIMMO", oss.str(), player);
        handler->PSendSysMessage("[AI-MMO] Relationships synced for %s (%u entries).",
                                 botName.c_str(), static_cast<unsigned>(rels.size()));
        return true;
    }
    else if (sub == "bot")
    {
        if (rest.empty())
        {
            handler->SendSysMessage("Usage: .af aimmo bot <botName>");
            return true;
        }
        if (!isDeveloper)
        {
            std::string denyReason;
            targetBot = ResolveVerifiedOwnedBot(handler, player, rest, denyReason);
            if (!targetBot)
            {
                handler->PSendSysMessage("[AI-MMO] [Denied]: %s",
                    denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
                return true;
            }
            targetGuid = targetBot->GetObjectGuid().GetCounter();
        }
        else if (Player* p = sObjectAccessor.FindPlayerByName(rest.c_str()))
        {
            targetBot = p;
            targetGuid = p->GetObjectGuid().GetCounter();
        }
        else
        {
            handler->PSendSysMessage("[AI-MMO] Bot '%s' not found.", rest.c_str());
            return true;
        }
    }

    std::string const logFilter = (isDeveloper && sub == "logs") ? rest : "";
    std::string const payload = filterPayloadForRole(rt.BuildAddonTelemetryPayload(targetGuid, nowMs, logFilter));
    AzerothFriendShared::SendTelemetry(targetBot ? targetBot : player, "FRIEND_AIMMO", payload, player);
    if (sub.empty() || sub == "status")
        handler->SendSysMessage("[AI-MMO] Telemetry synced to AzerothFriendUI (/afai).");
    return true;
}

AzerothFriendCommandScript::AzerothFriendCommandScript()
    : CommandScript("AzerothFriendCommandScript")
{
}

std::vector<ChatCommand> AzerothFriendCommandScript::GetCommands() const
{
    auto moduleCommand = [](char const* name, uint8 security, char const* help,
                            bool (*handler)(ChatHandler*, char*))
    {
        ChatCommand command(name, security, false, nullptr, help, nullptr);
        command.ModuleHandler = handler;
        return command;
    };
static ChatCommand azerothFriendSubCommandTable[] = {
        moduleCommand("guide", SEC_PLAYER, "Syntax: .azerothfriend guide", &HandleGuide),
        moduleCommand("aimmo", SEC_PLAYER, "Syntax: .azerothfriend aimmo <status|bot <name>|brain <bot>|autonomy <bot> <0..4|name>|relationship <bot>|flag <name> <on|off>|set <key> <val>|mode <native|python|hybrid|local>|submode <sys> <inherit|native|python|local>|gate <name> <status> [note]|reconcile <bot> <id>|panic <on|off>|diary <bot> [filter]|condense <bot>|tool <bot> <toolName> [targetGuid] [note]|logs [filter]|clearlogs>", &HandleAiMmo),
        moduleCommand("bots", SEC_PLAYER, "Syntax: .azerothfriend bots", &HandleBots),
        moduleCommand("bot", SEC_PLAYER, "Syntax: .azerothfriend bot <name> <status|follow|stay|attack|stop|strategy> [arg]", &HandleBotAction),
        moduleCommand("mode", SEC_PLAYER, "Syntax: .azerothfriend mode <botName> <combat|travel|idle|social|automatic>", &HandleMode),
        moduleCommand("memory", SEC_PLAYER, "Syntax: .azerothfriend memory <botName> [clear|<note>]", &HandleMemory),
        moduleCommand("personality", SEC_PLAYER, "Syntax: .azerothfriend personality <list|<botName> [preset]>", &HandlePersonality),
        moduleCommand("control", SEC_PLAYER, "Syntax: .azerothfriend control <botName> <automatic|manual>", &HandleControl),
        moduleCommand("autonomy", SEC_PLAYER, "Syntax: .azerothfriend autonomy <botName> <on|off|status>", &HandleAutonomy),
        moduleCommand("autopilot", SEC_PLAYER, "Syntax: .azerothfriend autopilot <botName> <on|off|auto|status>", &HandleAutopilot),
        moduleCommand("monitor", SEC_PLAYER, "Syntax: .azerothfriend monitor <HELLO|LIST|PAGE|WATCH|UNWATCH|GOTO|CMD> ...", &HandleMonitor),
        moduleCommand("claim", SEC_PLAYER, "Syntax: .azerothfriend claim <botName>", &HandleClaim),
        moduleCommand("release", SEC_PLAYER, "Syntax: .azerothfriend release <botName>", &HandleRelease),
        moduleCommand("suggest", SEC_PLAYER, "Syntax: .azerothfriend suggest <botName> [both|short|long|actions]", &HandleSuggest),
        moduleCommand("inspect", SEC_PLAYER, "Syntax: .azerothfriend inspect <botName>", &HandleInspect),
        moduleCommand("sync", SEC_PLAYER, "Syntax: .azerothfriend sync <botName>", &HandleInspect),
        moduleCommand("results", SEC_PLAYER, "Syntax: .azerothfriend results <botName>", &HandleResults),
        moduleCommand("trace", SEC_PLAYER, "Syntax: .azerothfriend trace [botName]", &HandleTrace),
        moduleCommand("brain", SEC_PLAYER, "Syntax: .azerothfriend brain [botName]", &HandleBrain),
        moduleCommand("gear", SEC_PLAYER, "Syntax: .azerothfriend gear <botName>", &HandleGear),
        moduleCommand("bags", SEC_PLAYER, "Syntax: .azerothfriend bags <botName> [page]", &HandleBags),
        moduleCommand("craftlist", SEC_PLAYER, "Syntax: .azerothfriend craftlist <botName>", &HandleCraftList),
        moduleCommand("choices", SEC_PLAYER, "Syntax: .azerothfriend choices <botName>", &HandleChoices),
        moduleCommand("cadence", SEC_PLAYER, "Syntax: .azerothfriend cadence [low|medium|high|status]", &HandleCadence),
        moduleCommand("thinking", SEC_PLAYER, "Syntax: .azerothfriend thinking [low|medium|high|status]", &HandleCadence),
        moduleCommand("catalog", SEC_PLAYER, "Syntax: .azerothfriend catalog [category|actionName]", &HandleCatalog),
        moduleCommand("run", SEC_PLAYER, "Syntax: .azerothfriend run <botName|@role|help> <action> [args]", &HandleRun),
        moduleCommand("party_ready", SEC_PLAYER, "Syntax: .azerothfriend party_ready [@all|@tank|@heal|@dps|@melee|@ranged]", &HandlePartyReady),
        moduleCommand("readiness", SEC_PLAYER, "Syntax: .azerothfriend readiness [@all|@tank|@heal|@dps|@melee|@ranged]", &HandlePartyReady),
        moduleCommand("order", SEC_PLAYER, "Syntax: .azerothfriend order <@all|@tank|@heal|@dps|@melee|@ranged> <action> [args]", &HandleOrder),
        moduleCommand("cancel", SEC_PLAYER, "Syntax: .azerothfriend cancel <botName|@role> [all|queue|plan|fishing|errands|hunt]", &HandleCancel),
        moduleCommand("hunt", SEC_PLAYER, "Syntax: .azerothfriend hunt <botName> [start [duration_s] [radius] [max_kills] | status | cancel]", &HandleHunt),
        moduleCommand("quests", SEC_PLAYER, "Syntax: .af quests <bot> [nearby [radius] | accept <questId> | accept_all | turnin <questId> [reward slot]]", &HandleQuests),
        moduleCommand("survey", SEC_PLAYER, "Syntax: .af survey <bot> <hazards|pull|tactical|loot [before]>", &HandleSurvey),
        moduleCommand("lft", SEC_PLAYER, "Syntax: .af lft <status|join|role|leave>", &HandleGroupFinder),
        moduleCommand("dungeon", SEC_PLAYER, "Syntax: .af dungeon <start|pause|resume|skip|stop|status|list|mode|here>", &HandleDungeon),
        moduleCommand("reset", SEC_PLAYER, "Syntax: .azerothfriend reset", &HandleReset),
        moduleCommand("noop", SEC_PLAYER, "", &HandleNoop),
        moduleCommand("status", SEC_DEVELOPER, "Syntax: .azerothfriend status", &HandleStatus),
        moduleCommand("context", SEC_DEVELOPER, "Syntax: .azerothfriend context", &HandleContext),
        moduleCommand("debug", SEC_DEVELOPER, "Syntax: .azerothfriend debug [errors|clear|on|off|status]", &HandleDebug),
        moduleCommand("reload", SEC_DEVELOPER, "Syntax: .azerothfriend reload", &HandleReload),
        moduleCommand("diag", SEC_DEVELOPER, "Syntax: .azerothfriend diag", &HandleDiag),
        moduleCommand("events", SEC_DEVELOPER, "Syntax: .azerothfriend events", &HandleEvents),
        moduleCommand("actions", SEC_DEVELOPER, "Syntax: .azerothfriend actions", &HandleActions),
        { nullptr,     0,             false, nullptr, "", nullptr }
    };

    static std::vector<ChatCommand> afSubCommandTable(
        std::begin(azerothFriendSubCommandTable), std::end(azerothFriendSubCommandTable));

    static ChatCommand azerothFriendCommandTable[] = {
        {
            "azerothfriend",
            SEC_PLAYER,
            false,
            nullptr,
            "Syntax: .azerothfriend <guide|bots|bot|mode|memory|personality|control|autonomy|autopilot|monitor|claim|release|suggest|inspect|sync|results|brain|gear|bags|craftlist|choices|cadence|thinking|catalog|run|party_ready|readiness|order|cancel|hunt|quests|reset|status|context|debug|reload|diag|events|actions>",
            azerothFriendSubCommandTable
        },
        {
            "af",
            SEC_PLAYER,
            false,
            nullptr,
            "Syntax: .af <guide|bots|bot|mode|memory|personality|control|autonomy|autopilot|monitor|claim|release|suggest|inspect|sync|results|brain|gear|bags|craftlist|choices|cadence|thinking|catalog|run|party_ready|readiness|order|cancel|hunt|quests|reset|status|context|debug|reload|diag|events|actions>",
            afSubCommandTable.data()
        },
        { nullptr, 0, false, nullptr, "", nullptr }
    };

    return { azerothFriendCommandTable[0], azerothFriendCommandTable[1] };
}

namespace AzerothFriend
{
    void DrainFieldCommands()
    {
        // Player SAY and other chat can arrive on map or asynchronous packet threads.
        // Resolve current sessions and touch the world-thread-only LFT state here.
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
        for (unsigned processed = 0; processed < 4; ++processed)
        {
            if (processed && std::chrono::steady_clock::now() >= deadline)
                break;
            PendingFieldCommand request;
            {
                std::lock_guard<std::mutex> lock(gFieldCommandsMutex);
                if (gFieldCommands.empty())
                    return;
                request = std::move(gFieldCommands.front());
                gFieldCommands.pop_front();
            }
            Player* owner = sObjectAccessor.FindPlayer(request.owner);
            WorldSession* session = owner ? owner->GetSession() : nullptr;
            if (!session || session->GetAccountId() != request.account)
                continue;

            ChatHandler handler(session);
            if (std::chrono::steady_clock::now() >= request.deadline)
            {
                handler.SendSysMessage("Azeroth Friend field command expired. Try again.");
                continue;
            }
            switch (request.command)
            {
                case FieldCommand::Readiness: ExecutePartyReady(&handler, request.args.c_str()); break;
                case FieldCommand::Survey: ExecuteSurvey(&handler, request.args.c_str()); break;
                case FieldCommand::GroupFinder: ExecuteGroupFinder(&handler, request.args.c_str()); break;
                case FieldCommand::Dungeon: ExecuteDungeon(&handler, request.args.c_str()); break;
            }
        }
    }

    void ClearFieldCommands()
    {
        std::lock_guard<std::mutex> lock(gFieldCommandsMutex);
        gFieldCommands.clear();
    }

    void PurgeFieldCommands(ObjectGuid const& owner)
    {
        std::lock_guard<std::mutex> lock(gFieldCommandsMutex);
        gFieldCommands.erase(std::remove_if(gFieldCommands.begin(), gFieldCommands.end(),
            [&owner](PendingFieldCommand const& entry) { return entry.owner == owner; }), gFieldCommands.end());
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
            "INSERT INTO azeroth_friend_bots (bot_guid,bot_name,master_guid,master_name,action_mode,autonomy_enabled,bridge_enabled) "
            "VALUES (%u,'%s',%u,'%s','automatic',1,1) ON DUPLICATE KEY UPDATE "
            "master_name=IF(COALESCE(master_guid,0)=0,VALUES(master_name),master_name), "
            "action_mode=IF(COALESCE(master_guid,0)=0,'automatic',action_mode), "
            "autonomy_enabled=IF(COALESCE(master_guid,0)=0,1,autonomy_enabled), "
            "bridge_enabled=IF(COALESCE(master_guid,0)=0,1,bridge_enabled), "
            "control_revision=control_revision+IF(COALESCE(master_guid,0)=0,1,0), "
            "master_guid=IF(COALESCE(master_guid,0)=0,VALUES(master_guid),master_guid)",
            botGuid, botName.c_str(), ownerGuid, ownerName.c_str()))
            return false;

        std::unique_ptr<QueryResult> result(CharacterDatabase.PQuery(
            "SELECT master_guid, COALESCE(action_mode,'automatic'), autonomy_enabled, control_revision, "
            "COALESCE(current_goal,''), COALESCE(long_term_goal,''), COALESCE(goal_status,'paused'), "
            "enabled, bridge_enabled, COALESCE(mode,'companion'), COALESCE(personality,'friendly'), "
            "affinity, COALESCE(goal_progress,''), COALESCE(goal_result,'') "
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
            std::string const modeStr = f[9].GetCppString();
            if (!modeStr.empty())
                control.mode = modeStr;
            control.personality = f[10].GetCppString();
            control.affinity = f[11].GetInt32();
            control.goalProgress = f[12].GetCppString();
            control.goalResult = f[13].GetCppString();
            sAFLiveState->UpsertBotControl(control);
            sAFLiveState->RefreshBotControlAsync();
        }
        return true;
    }

    void RegisterAzerothFriendCommand()
    {
        if (!gCommandRegistered)
        {
            gCommandRegistered = true;
            new AzerothFriendCommandScript();
        }
    }
}
