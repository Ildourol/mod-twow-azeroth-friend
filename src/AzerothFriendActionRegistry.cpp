#include "AzerothFriendActionRegistry.h"
#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <unordered_map>

namespace AzerothFriendActionRegistry
{
    namespace
    {
        std::string JsonTypeFor(std::string const& key)
        {
            static std::set<std::string> const integers = {
                "id", "quest_id", "questid", "guid", "spellid", "spell_id", "count", "slot",
                "seconds", "radius", "size", "distance", "gold", "silver", "copper"
            };
            static std::set<std::string> const numbers = { "x", "y", "z", "range" };
            static std::set<std::string> const booleans = { "all", "all_junk", "master_target", "override" };
            static std::set<std::string> const arrays = { "add", "remove" };

            if (integers.count(key))
                return "{\"type\":\"integer\",\"minimum\":0}";
            if (numbers.count(key))
                return "{\"type\":\"number\"}";
            if (booleans.count(key))
                return "{\"type\":\"boolean\"}";
            if (arrays.count(key))
                return "{\"type\":\"array\",\"items\":{\"type\":\"string\"}}";
            return "{\"type\":\"string\"}";
        }

        std::string ParamsSchema(std::string params)
        {
            std::vector<std::string> properties;
            std::vector<std::string> required;
            std::vector<std::string> alternativeRequirements;
            std::stringstream ss(params);
            std::string token;
            while (std::getline(ss, token, ','))
            {
                token.erase(std::remove_if(token.begin(), token.end(),
                    [](unsigned char c) { return std::isspace(c) != 0; }), token.end());
                if (token.empty())
                    continue;

                bool optional = token.front() == '[' && token.back() == ']';
                if (optional)
                    token = token.substr(1, token.size() - 2);

                bool const hasAlternatives = token.find('|') != std::string::npos;
                std::stringstream choices(token);
                std::string key;
                std::vector<std::string> choiceKeys;
                while (std::getline(choices, key, '|'))
                {
                    if (key.empty())
                        continue;
                    properties.push_back("\"" + key + "\":" + JsonTypeFor(key));
                    choiceKeys.push_back(key);
                    if (!optional && !hasAlternatives)
                        required.push_back("\"" + key + "\"");
                }
                if (!optional && choiceKeys.size() > 1)
                {
                    std::ostringstream group;
                    group << "{\"anyOf\":[";
                    for (size_t i = 0; i < choiceKeys.size(); ++i)
                    {
                        if (i)
                            group << ',';
                        group << "{\"required\":[\"" << choiceKeys[i] << "\"]}";
                    }
                    group << "]}";
                    alternativeRequirements.push_back(group.str());
                }
            }

            std::ostringstream out;
            out << "{\"type\":\"object\",\"properties\":{";
            for (size_t i = 0; i < properties.size(); ++i)
            {
                if (i)
                    out << ',';
                out << properties[i];
            }
            out << "}";
            if (!required.empty())
            {
                out << ",\"required\":[";
                for (size_t i = 0; i < required.size(); ++i)
                {
                    if (i)
                        out << ',';
                    out << required[i];
                }
                out << ']';
            }
            if (!alternativeRequirements.empty())
            {
                out << ",\"allOf\":[";
                for (size_t i = 0; i < alternativeRequirements.size(); ++i)
                {
                    if (i)
                        out << ',';
                    out << alternativeRequirements[i];
                }
                out << ']';
            }
            out << ",\"additionalProperties\":false}";
            return out.str();
        }

        ActionAuthority AuthorityFor(std::string const& name)
        {
            static std::set<std::string> const ownerOnly = {
                "buy", "sell", "bank", "guild_bank", "mail", "send_mail", "craft",
                "destroy_item", "give_gold", "outfit", "drop_quest", "trainer_learn", "talents",
                "invite", "leave_group", "give_leader", "lfg", "duel_start", "duel_accept", "duel_decline",
                "pvp", "trade", "trade_start", "trade_accept", "trade_cancel", "trade_set_item",
                "trade_clear_item", "trade_set_gold", "ah_look", "ah_sell", "ah_buy", "disenchant",
                "group_invite", "group_accept", "group_decline", "group_share",
                "playerbot_action", "playerbot_command", "strategy"
            };
            return ownerOnly.count(name) ? ActionAuthority::OwnerCommand : ActionAuthority::Autonomous;
        }

        std::string CompletionFor(std::string const& name)
        {
            static std::set<std::string> const handoffs = {
                "follow", "grind", "grind_nearby", "roam_nearby", "wander", "travel_to", "taxi", "rpg_do_quest", "runaway",
                "set_action_mode", "goto_service", "goto_npc", "goto_player", "goto_zone", "goto_hunt", "goto_mailbox", "quest_do"
            };
            static std::set<std::string> const observed = {
                "move_to", "go_to", "talk_to", "interact", "use_object", "attack", "wait",
                "accept_quest", "accept_all_quests", "turn_in_quest"
            };
            if (handoffs.count(name))
                return "playerbot_handoff";
            if (observed.count(name))
                return "world_state_postcondition";
            return "dispatch_acknowledged";
        }

        std::string BindingFor(ActionInfo const& info)
        {
            if (info.passthrough)
                return "native_passthrough";
            if (!info.playerbotAction.empty())
                return "playerbot_action";
            if (info.category == "movement")
                return "playerbot_pathfinding";
            static std::set<std::string> const opcodeAdapters = {
                "trade", "trade_start", "trade_accept", "trade_cancel", "trade_set_item",
                "trade_clear_item", "trade_set_gold", "duel_start", "duel_accept", "duel_decline",
                "group_invite", "group_accept", "group_decline", "group_share", "dismount"
            };
            if (opcodeAdapters.count(info.name))
                return "client_opcode_adapter";
            return "semantic_adapter";
        }

        std::string PreconditionsFor(ActionInfo const& info)
        {
            std::string value = "bot_in_world,verified_human_master";
            if (info.category == "combat" || info.category == "movement" || info.category == "quest" ||
                info.category == "loot" || info.category == "social")
                value += ",fresh_world_state";
            if (AuthorityFor(info.name) == ActionAuthority::OwnerCommand)
                value += ",verified_owner_command";
            return value;
        }

        std::vector<ActionInfo> BuildCurated()
        {
            std::vector<ActionInfo> actions = {
                { "move_to",             "movement", "x,y,z,[range]",        "Walk to exact world coordinates; finishes when inside range.", "go", false },
                { "go_to",               "movement", "guid|name,[range]",    "Walk to an entity from the surroundings list (resolves its position).", "go", false },
                { "follow",              "movement", "",                     "Follow the master with full pathfinding.", "follow", false },
                { "stay",                "movement", "",                     "Halt and hold position.", "stay", false },
                { "stop",                "movement", "",                     "Alias of stay: halt movement.", "stay", false },
                { "mount",               "movement", "",                     "Mount up when possible.", "mount", false },
                { "dismount",            "movement", "",                     "Dismount.", "", false },
                { "flee",                "movement", "",                     "Flee from the current attacker.", "flee", false },
                { "runaway",             "movement", "",                     "Kite mob away from danger.", "runaway", false },
                { "grind",               "movement", "",                     "Hunt nearby hostile mobs autonomously.", "grind", false },
                { "grind_nearby",        "movement", "[radius]",             "Hunt nearby hostile mobs and roam proximate paths within radius.", "grind", false },
                { "roam_nearby",         "movement", "[radius]",             "Roam proximate paths around master exploring for mobs.", "grind", false },
                { "wander",              "movement", "",                     "Random idle roam around the current spot.", "move random", false },
                { "travel_to",           "movement", "destination",          "Use playerbots travel to a named destination.", "go", false },
                { "summon",              "movement", "",                     "Summon bot to master's position.", "summon", false },
                { "disperse",            "movement", "[distance]",           "Maintain distance of X yards between bots.", "disperse set", false },
                { "disperse_disable",    "movement", "",                     "Reset disperse distance to default.", "disperse disable", false },

                { "attack",              "combat", "guid|name|master_target","Engage a target: sets the target, switches to combat and assists.", "attack", false },
                { "attack_my_target",    "combat", "",                       "Overrides current actions and attacks master's target immediately.", "do attack my target", false },
                { "assist",              "combat", "[role]",                 "Combat assist: role = dps|tank|aoe (default from bot spec).", "dps assist", false },
                { "aoe",                 "combat", "",                       "Area damage assist.", "dps aoe", false },
                { "pull",                "combat", "",                       "Pull the current target.", "pull my target", false },
                { "pull_back",           "combat", "",                       "Tank pulls mob with ranged skill and returns to starting point.", "pull back", false },
                { "mark_rti",            "combat", "",                       "Mark lowest health combat attacker with raid target icon.", "mark rti", false },
                { "behind",              "combat", "",                       "Move behind target's back (rear flank).", "behind", false },
                { "tank_face",           "combat", "",                       "Face target away from ranged group members.", "tank face", false },
                { "focus",               "combat", "",                       "Stop AoE/multi-target debuffs and focus on single target.", "focus", false },
                { "threat",              "combat", "",                       "Actively manage threat to avoid pulling aggro from tank.", "threat", false },
                { "boost",               "combat", "",                       "Use major burst and cooldown abilities.", "boost", false },
                { "cc",                  "combat", "",                       "Use crowd control ability on marked RTI target.", "cc", false },
                { "cast",                "combat", "spellid|spell,[guid|target]", "Cast a learned spell, optionally on a target.", "", false },
                { "cast_on",             "combat", "spell,target",           "Cast a named spell on a specific player/friendly target.", "cast", false },
                { "spell_exclude",       "combat", "action,[spellid]",       "Manage excluded spells list (+id, -id, reset).", "ss", false },
                { "pet_attack",          "combat", "",                       "Send the pet at the current target.", "pet attack", false },
                { "use_trinket",         "combat", "",                       "Use the best equipped trinket.", "use trinket", false },
                { "racial",              "combat", "",                       "Use the racial combat ability.", "", false },

                { "strategy",            "strategy", "add|remove|spec,[state]", "Change playerbots strategies.", "", true },
                { "set_action_mode",     "strategy", "mode",                  "Set the cognitive posture: combat, travel, idle or social.", "", false },
                { "pet_summon",          "strategy", "pet",                  "Select active pet.", "co", false },
                { "soulstone",           "strategy", "target",               "Use soulstone on target (master, self, tank, healer).", "ss", false },

                { "talk_to",             "quest", "guid|name,[kind]",        "Walk to an NPC and talk (gossip, vendor, trainer, innkeeper).", "talk", false },
                { "interact",            "quest", "guid",                    "Walk to and use a creature or game object.", "", false },
                { "use_object",          "quest", "guid",                    "Use a game object (chest, quest object, door, lever).", "use", false },
                { "accept_quest",        "quest", "id",                      "Accept a quest from the current quest giver.", "accept quest", false },
                { "accept_all_quests",   "quest", "",                        "Accept every available quest from nearby quest givers.", "accept all quests", false },
                { "turn_in_quest",       "quest", "id",                      "Turn in a completed quest and take the reward.", "talk to quest giver", false },
                { "choose_reward",       "quest", "item",                    "Choose quest reward by item link or name.", "r", false },
                { "share_quest",         "quest", "id",                      "Share a quest with the group.", "share", false },
                { "drop_quest",          "quest", "id",                      "Abandon a quest.", "drop", false },
                { "quest_summary",       "quest", "[all]",                   "Show quest log summary or list all quests with links.", "quests", false },
                { "trainer",             "quest", "",                        "Train new class abilities at a nearby trainer.", "trainer", false },
                { "trainer_learn",       "quest", "",                        "Learn available abilities from the selected trainer.", "trainer learn", false },
                { "talents",             "quest", "",                        "Auto-assign talent points.", "auto talents", false },
                { "rpg_status",          "rpg", "state,[id]",                "Set RPG state.", "rpg status", false },
                { "rpg_do_quest",        "rpg", "id",                        "Switch to RPG quest state on any valid quest ID or link.", "rpg do quest", false },

                { "loot",                "loot", "",                         "Loot the nearest lootable corpse.", "loot", false },
                { "loot_all",            "loot", "",                         "Enable auto loot and loot everything reachable.", "add all loot", false },
                { "loot_nearest",        "loot", "[radius]",                 "Walk to and loot the nearest corpse within radius (default 20y).", "loot", false },
                { "gather",              "loot", "",                         "Gather nearby herbs, veins and other resource nodes.", "add gathering loot", false },
                { "open_loot",           "loot", "",                         "Open the current loot window.", "open loot", false },
                { "loot_filter",         "loot", "filter,[item]",            "Set loot filter or add/remove item.", "ll", false },

                { "sell",                "economy", "[item|all_junk]",       "Sell grey junk, or a named item, to a nearby vendor.", "sell", false },
                { "buy",                 "economy", "item,[count]",          "Buy an item from a nearby vendor.", "buy", false },
                { "repair",              "economy", "",                      "Repair all equipment at a nearby repair vendor.", "repair", false },
                { "bank",                "economy", "[action],[item]",       "Visit the bank and deposit/withdraw as configured.", "bank", false },
                { "guild_bank",          "economy", "action,item",           "Deposit or withdraw items from guild bank.", "gb", false },
                { "mail",                "economy", "",                      "Check and handle mail.", "mail", false },
                { "send_mail",           "economy", "item|money",          "Send one item or money to the master through a nearby mailbox.", "sendmail", false },
                { "craft",               "economy", "item,[count]",          "Craft a known recipe through playerbots.", "craft", false },
                { "taxi",                "movement", "destination",           "Take a known flight path through playerbots.", "taxi", false },
                { "equip",               "economy", "item",                  "Equip an item by name or id.", "equip", false },
                { "unequip",             "economy", "item|slot",             "Unequip an item by name or equipment slot.", "ue", false },
                { "equip_upgrades",      "economy", "",                      "Auto-equip upgrades found in bags.", "equip upgrade", false },
                { "open_items",          "economy", "",                      "Open items in inventory that have loot (satchels, boxes).", "open items", false },
                { "use_item",            "economy", "item",                  "Use an item from inventory.", "u", false },
                { "use_item_on",         "economy", "item,target",           "Use an item on a target.", "u", false },
                { "destroy_item",        "economy", "item",                  "Destroy an item from inventory.", "destroy", false },
                { "give_gold",           "economy", "gold,[silver],[copper]","Give gold to the master.", "gold", false },
                { "outfit",              "economy", "name,action,[item]",    "Manage outfits.", "outfit", false },
                { "maintenance",         "economy", "",                      "Run full playerbots maintenance.", "maintenance", false },

                { "food",                "survival", "",                     "Eat food to restore health.", "food", false },
                { "drink",               "survival", "",                     "Drink to restore mana.", "drink", false },
                { "eat_drink",           "survival", "",                     "Sit and both eat and drink.", "food", false },
                { "tavern_rest",         "survival", "",                     "Living downtime: sit in inn/city, drink or rest.", "food", false },
                { "campfire_cook",       "survival", "",                     "Living downtime: pitch campfire and rest/cook in wilderness.", "", false },
                { "healing_potion",      "survival", "",                     "Use a healing potion.", "healing potion", false },
                { "mana_potion",         "survival", "",                     "Use a mana potion.", "mana potion", false },
                { "healthstone",         "survival", "",                     "Use a healthstone.", "healthstone", false },
                { "hearthstone",         "survival", "",                     "Use the hearthstone.", "hearthstone", false },
                { "revive",              "survival", "",                     "Recover the corpse / accept resurrection after death.", "revive from corpse", false },
                { "release",             "survival", "",                     "Release the spirit after death.", "auto release", false },

                { "emote",               "social", "emote",                  "Play a body-language emote.", "", false },
                { "say",                 "social", "text,[channel]",         "Speak in game (only when the speech fallback is enabled).", "say", false },
                { "greet",               "social", "",                       "Greet nearby players/bots with an emote or line.", "greet", false },
                { "invite",              "social", "[name]",                 "Invite a nearby player to the group.", "invite nearby", false },
                { "leave_group",         "social", "",                       "Leave the current group.", "leave", false },
                { "give_leader",         "social", "",                       "Pass group/raid leader to master.", "give leader", false },
                { "lfg",                 "social", "[size]",                 "Join LFG queue or fill party/raid.", "lfg", false },
                { "ready",               "social", "",                       "Answer a ready check.", "ready", false },
                { "duel_start",          "social", "guid|name",              "Challenge a player to a duel.", "", false },
                { "duel_accept",         "social", "",                       "Accept a pending duel.", "accept duel", false },
                { "duel_decline",        "social", "",                       "Decline a pending duel.", "", false },
                { "attack_duel_opponent","social", "guid",                   "Fight the duel opponent.", "attack duel opponent", false },
                { "trade",               "social", "[guid|name|target]",     "Initiate trade with target or master.", "", false },
                { "trade_start",         "social", "[guid|name|target]",     "Initiate trade with target or master.", "", false },
                { "trade_accept",        "social", "",                       "Accept the current trade.", "accept trade", false },
                { "trade_cancel",        "social", "",                       "Cancel the current trade.", "", false },
                { "trade_set_item",      "social", "item,[count],[slot]",    "Place or right-click an item into the active trade window.", "", false },
                { "trade_clear_item",    "social", "[item],[slot]",          "Remove an item from the active trade window.", "", false },
                { "trade_set_gold",      "social", "gold|copper",            "Adjust the gold offered in the active trade window.", "", false },
                { "trade_link_items",    "social", "[category]",             "Link tradeable inventory items into chat.", "", false },
                { "inspect",             "social", "[guid|name|target]",     "Inspect target or master.", "", false },
                { "target",              "social", "guid|name",              "Set selection target by name or guid.", "", false },
                { "pvp",                 "social", "",                       "Toggle PvP flag.", "flag pvp toggle", false },
                { "roll",                "social", "[item]",                 "Roll on the pending loot or linked item.", "roll", false },

                { "goto_service",        "autopilot", "service",             "Walk to nearest service NPC.", "go", false },
                { "goto_npc",            "autopilot", "name",                "Walk to named NPC across zones.", "go", false },
                { "goto_player",         "autopilot", "name",                "Pathfind to player character.", "go", false },
                { "goto_zone",           "autopilot", "zone",                "Walk/fly/ride to zone hub.", "go", false },
                { "goto_hunt",           "autopilot", "",                    "Hunt level-appropriate monsters.", "grind", false },
                { "goto_mailbox",        "autopilot", "",                    "Walk to nearest mailbox.", "go", false },
                { "quest_do",            "autopilot", "quest_id,[reward]",   "Walk to quest objective or turn in completed quest.", "", false },
                { "ah_look",             "autopilot", "item",                "Query auction house for item.", "", false },
                { "ah_sell",             "autopilot", "item,price",          "Sell item on auction house.", "ah", false },
                { "ah_buy",              "autopilot", "item",                "Buy item on auction house.", "ah bid", false },
                { "disenchant",          "autopilot", "item",                "Disenchant inventory item.", "", false },
                { "open",                "autopilot", "guid",                "Open gameobject or container.", "use", false },
                { "group_invite",        "autopilot", "player",              "Invite player to group.", "", false },
                { "group_accept",        "autopilot", "",                    "Accept pending group invite.", "", false },
                { "group_decline",       "autopilot", "",                    "Decline pending group invite.", "", false },
                { "group_share",         "autopilot", "",                    "Share current quest with party.", "", false },

                { "playerbot_action",    "meta", "action,[param]",           "Run a registered playerbots action.", "", true },
                { "playerbot_command",   "meta", "command",                  "Send a playerbots chat command.", "", true },
                { "wait",                "meta", "seconds",                  "Pause the plan for N seconds.", "delay", false },
            };

            static std::string const resultSchema =
                "{\"type\":\"object\",\"required\":[\"api_version\",\"capability\",\"status\",\"verified\"],"
                "\"properties\":{\"api_version\":{\"type\":\"integer\"},"
                "\"capability\":{\"type\":\"string\"},\"status\":{\"type\":\"string\"},"
                "\"verified\":{\"type\":\"boolean\"},\"effects\":{\"type\":\"object\"},"
                "\"error\":{\"type\":[\"object\",\"null\"]}}}";

            for (ActionInfo& info : actions)
            {
                info.paramsJsonSchema = ParamsSchema(info.params);
                info.resultJsonSchema = resultSchema;
                info.bindingKind = BindingFor(info);
                info.authority = AuthorityName(AuthorityFor(info.name));
                info.preconditions = PreconditionsFor(info);
                info.completionPolicy = CompletionFor(info.name);
                if (QueuedActionSpec const* q = FindQueued(info.name))
                {
                    info.queueSupported = (q->mode != AFQueuedMode::None);
                    info.queueExecutionMode = (q->mode == AFQueuedMode::Deferred) ? "deferred"
                                            : (q->mode == AFQueuedMode::Immediate) ? "immediate"
                                            : "none";
                }
            }
            return actions;
        }
    }

    std::vector<QueuedActionSpec> const& QueuedCatalog()
    {
        static std::vector<QueuedActionSpec> const specs = {
            { "wait",             AFQueuedMode::Deferred,  true,  true,
              "{\"seconds\":\"uint32[0..300]\"}",
              "ok | start_failed | timeout | interrupted_*" },
            { "move_to",          AFQueuedMode::Deferred,  true,  true,
              "{\"x\":\"finite[-64000..64000]\",\"y\":\"finite\",\"z\":\"finite\",\"range\":\"(0..50]\",\"map|map_id\":\"uint32==bot.map\"}",
              "ok | start_failed | step_failed | timeout | interrupted_*" },
            { "follow",           AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | step_failed" },
            { "stay",             AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | step_failed" },
            { "stop",             AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | step_failed" },
            { "eat_drink",        AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_combat | step_failed" },
            { "mount",            AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_combat | step_failed" },
            { "dismount",         AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_not_mounted | step_failed" },
            { "emote",            AFQueuedMode::Immediate, true,  true,
              "{\"emote\":\"string\"}",
              "ok | step_failed" },
            { "open",             AFQueuedMode::Immediate, true,  true,
              "{\"guid\":\"uint32>0\"}",
              "ok | step_failed" },
            { "goto_service",     AFQueuedMode::Immediate, true,  true,
              "{\"service\":\"string\"}",
              "ok | step_failed" },
            { "goto_npc",         AFQueuedMode::Immediate, true,  true,
              "{\"name\":\"string\"}",
              "ok | step_failed" },
            { "goto_player",      AFQueuedMode::Immediate, true,  true,
              "{\"name\":\"string\"}",
              "ok | step_failed" },
            { "goto_zone",        AFQueuedMode::Immediate, true,  true,
              "{\"zone\":\"string\"}",
              "ok | step_failed" },
            { "goto_hunt",        AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | step_failed" },
            { "goto_mailbox",     AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | step_failed" },
            { "quest_do",         AFQueuedMode::Immediate, true,  true,
              "{\"quest_id\":\"uint32>0\"}",
              "ok | step_failed" },
            { "duel_accept",      AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_duel | step_failed" },
            { "duel_decline",     AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_duel | step_failed" },
            { "trade_accept",     AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_trade | step_failed" },
            { "trade_cancel",     AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_trade | step_failed" },
            { "trade_set_item",   AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\",\"count\":\"uint32>0\"}",
              "ok | rejected_precondition_trade | step_failed" },
            { "trade_clear_item", AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\",\"slot\":\"uint32\"}",
              "ok | rejected_precondition_trade | step_failed" },
            { "trade_set_gold",   AFQueuedMode::Immediate, false, true,
              "{\"gold\":\"uint32\",\"copper\":\"uint32\"}",
              "ok | rejected_precondition_trade | step_failed" },
            { "group_invite",     AFQueuedMode::Immediate, false, true,
              "{\"player\":\"string\"}",
              "ok | step_failed" },
            { "group_accept",     AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_group_invite | step_failed" },
            { "group_decline",    AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_group_invite | step_failed" },
            { "group_share",      AFQueuedMode::Immediate, false, true,
              "{\"quest_id\":\"[uint32>0]\"}",
              "ok | rejected_precondition_group | step_failed" },
            { "disenchant",       AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\"}",
              "ok | rejected_precondition_combat | step_failed" },
            { "ah_sell",          AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\",\"price\":\"string\"}",
              "ok | rejected_precondition_combat | step_failed" },
            { "ah_buy",           AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\",\"price\":\"[string]\"}",
              "ok | rejected_precondition_combat | step_failed" },
        };
        return specs;
    }

    QueuedActionSpec const* FindQueued(std::string const& name)
    {
        static std::unordered_map<std::string, QueuedActionSpec const*> const map = []() {
            std::unordered_map<std::string, QueuedActionSpec const*> m;
            for (QueuedActionSpec const& spec : QueuedCatalog())
                m[spec.name] = &spec;
            return m;
        }();
        auto it = map.find(name);
        return it != map.end() ? it->second : nullptr;
    }

    bool IsQueuedSupported(std::string const& name, std::string const& authority)
    {
        QueuedActionSpec const* spec = FindQueued(name);
        if (!spec || spec->mode == AFQueuedMode::None)
            return false;
        if (authority == "autonomous")
            return spec->allowAutonomous;
        if (authority == "owner_command")
            return spec->allowOwnerCommand;
        return false;
    }

    std::string EscapeJson(std::string const& input);

    std::string QueuedCatalogJson()
    {
        std::ostringstream ss;
        ss << "{\"queued_actions\":[";
        std::vector<QueuedActionSpec> const& specs = QueuedCatalog();
        for (size_t i = 0; i < specs.size(); ++i)
        {
            if (i > 0)
                ss << ",";
            char const* modeStr = (specs[i].mode == AFQueuedMode::Deferred) ? "deferred"
                                : (specs[i].mode == AFQueuedMode::Immediate) ? "immediate"
                                : "none";
            ss << "{\"name\":\"" << EscapeJson(specs[i].name)
               << "\",\"mode\":\"" << modeStr
               << "\",\"allow_autonomous\":" << (specs[i].allowAutonomous ? "true" : "false")
               << ",\"allow_owner_command\":" << (specs[i].allowOwnerCommand ? "true" : "false")
               << ",\"params_contract\":" << specs[i].paramsContract
               << ",\"outcome_contract\":\"" << EscapeJson(specs[i].outcomeContract) << "\"}";
        }
        ss << "]}";
        return ss.str();
    }

    std::vector<ActionInfo> const& Curated()
    {
        static std::vector<ActionInfo> const actions = BuildCurated();
        return actions;
    }

    ActionInfo const* Find(std::string const& name)
    {
        static std::unordered_map<std::string, ActionInfo const*> const map = []() {
            std::unordered_map<std::string, ActionInfo const*> m;
            for (ActionInfo const& info : Curated())
                m[info.name] = &info;
            return m;
        }();

        auto it = map.find(name);
        return it != map.end() ? it->second : nullptr;
    }

    bool IsCurated(std::string const& name)
    {
        return Find(name) != nullptr;
    }

    ActionAuthority RequiredAuthority(std::string const& name)
    {
        return AuthorityFor(name);
    }

    char const* AuthorityName(ActionAuthority authority)
    {
        switch (authority)
        {
            case ActionAuthority::OwnerCommand: return "owner_command";
            case ActionAuthority::GmManual: return "gm_manual";
            default: return "autonomous";
        }
    }

    bool IsAuthorized(std::string const& name, std::string const& grantedAuthority,
                      uint32 originSourceGuid, uint32 masterGuid)
    {
        ActionAuthority const required = RequiredAuthority(name);
        if (masterGuid == 0)
            return false;
        if (grantedAuthority == "autonomous")
            return required == ActionAuthority::Autonomous;
        if (originSourceGuid != masterGuid)
            return false;
        if (grantedAuthority == "owner_command")
            return required != ActionAuthority::GmManual;
        return grantedAuthority == "gm_manual";
    }

    std::string EscapeJson(std::string const& input)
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

    std::string CuratedJson()
    {
        std::ostringstream ss;
        ss << "{\"actions\":[";
        std::vector<ActionInfo> const& actions = Curated();
        for (size_t i = 0; i < actions.size(); ++i)
        {
            if (i > 0)
                ss << ",";

            ss << "{\"name\":\"" << EscapeJson(actions[i].name)
               << "\",\"category\":\"" << EscapeJson(actions[i].category)
               << "\",\"params\":\"" << EscapeJson(actions[i].params)
               << "\",\"description\":\"" << EscapeJson(actions[i].description)
               << "\",\"playerbot_action\":\"" << EscapeJson(actions[i].playerbotAction)
               << "\",\"passthrough\":" << (actions[i].passthrough ? "true" : "false")
               << ",\"api_version\":" << static_cast<uint32>(actions[i].apiVersion)
               << ",\"params_schema_json\":" << actions[i].paramsJsonSchema
               << ",\"result_schema_json\":" << actions[i].resultJsonSchema
               << ",\"binding_kind\":\"" << EscapeJson(actions[i].bindingKind)
               << "\",\"authority\":\"" << EscapeJson(actions[i].authority)
               << "\",\"preconditions\":\"" << EscapeJson(actions[i].preconditions)
               << "\",\"completion_policy\":\"" << EscapeJson(actions[i].completionPolicy)
               << "\",\"queue_supported\":" << (actions[i].queueSupported ? "true" : "false")
               << ",\"queue_execution_mode\":\"" << EscapeJson(actions[i].queueExecutionMode) << "\""
               << "}";
        }
        ss << "]}";
        return ss.str();
    }

    std::string CuratedPromptList()
    {
        std::ostringstream ss;
        std::string currentCategory;
        for (ActionInfo const& info : Curated())
        {
            if (info.category != currentCategory)
            {
                currentCategory = info.category;
                ss << "\n" << currentCategory << ": ";
            }
            else
            {
                ss << ", ";
            }

            ss << info.name << "(" << info.params << ")";
        }
        return ss.str();
    }
}
