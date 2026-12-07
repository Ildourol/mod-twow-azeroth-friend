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
                "bag", "tab",
                "seconds", "duration_seconds", "budget_copper", "radius", "size", "distance",
                "gold", "silver", "copper", "nav_epoch"
            };
            static std::set<std::string> const numbers = { "x", "y", "z", "range" };
            static std::set<std::string> const booleans = { "all", "all_junk", "master_target", "override", "take" };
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
                "set_action_mode",
                "follow_target", "guard_set", "position_reset",
                "grind", "grind_nearby", "hunt_start", "hunt_status", "hunt_cancel",
                "buy", "sell", "repair", "repair_errand", "sell_junk_preview", "sell_junk", "buy_back", "autogear",
                "fish_start", "fish_status", "fish_cancel",
                "gather_start", "gather_status", "gather_cancel",
                "class_choice", "blessing_assign", "totem_preset", "dungeon_step", "dungeon_run", "encounter_rules", "raid_tactic",
                "bank", "bank_deposit", "bank_withdraw", "guild_bank",
                "mail", "mail_check", "mail_send", "send_mail",
                "craft", "craft_status", "craft_cancel",
                "auction_sell",
                "use_item", "equip_item", "equip", "unequip",
                "disenchant_item", "destroy_item", "trade_item", "give_gold", "outfit", "set_home",
                "nearby_quests", "accept_quest", "accept_all_quests", "drop_quest", "clean_quest_log", "trainer_learn", "talents",
                "invite", "leave_group", "give_leader", "lfg", "duel_start", "duel_accept", "duel_decline",
                "pvp", "trade", "trade_start", "trade_accept", "trade_cancel", "trade_set_item",
                "trade_clear_item", "trade_set_gold", "ah_look", "ah_sell", "ah_buy", "disenchant",
                "group_invite", "group_accept", "group_decline", "group_share",
                "pull", "pull_back", "end_pull", "engage", "spread", "spread_reset", "cc_mark",
                "focus_skull", "mark_rti", "rti", "rti_cc", "attack_rti", "pull_rti",
                "aoe", "aoe_fear", "auto_cc", "focus_fire", "kite", "focus_heal",
                "combat_range", "wait_attack_time", "max_dps", "sap",
                "boost_target", "buff_target", "revive_target",
                "save_mana", "potions", "mimic_consumables", "pet_stance", "pet_autocast",
                "reset_ai", "reset_strats", "reset_values", "reset_travel",
                "ready", "rebuff", "release", "revive",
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
                "move_to", "move_hop", "go_to", "talk_to", "interact", "use_object", "attack", "attack_my_target", "wait",
                "engage", "spread", "spread_reset", "cc_mark",
                "nearby_quests", "accept_quest", "accept_all_quests", "turn_in_quest"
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
                { "move_hop",            "movement", "nav_epoch,candidate_id", "Walk to an engine-validated navigation candidate by opaque ID and epoch.", "go", false },
                { "go_to",               "movement", "guid|name,[range]",    "Walk to an entity from the surroundings list (resolves its position).", "go", false },
                { "follow",              "movement", "",                     "Follow the master with full pathfinding.", "follow", false },
                { "follow_target",       "movement", "[player]",             "Follow a specific group member, master, or clear with none.", "follow target", false },
                { "stay",                "movement", "",                     "Halt and hold position.", "stay", false },
                { "stop",                "movement", "",                     "Alias of stay: halt movement.", "stay", false },
                { "come",                "movement", "",                     "Move to master's current position and hold.", "return to stay position", false },
                { "guard",               "movement", "",                     "Guard current position and engage nearby enemies.", "guard chat shortcut", false },
                { "guard_set",           "movement", "[action]",             "Set or reset the guard anchor position (set, reset, or ?).", "position", false },
                { "position_reset",      "movement", "",                     "Reset the stored guard position anchor.", "position", false },
                { "free",                "movement", "",                     "Leave guard or stay post and move freely.", "free chat shortcut", false },
                { "formation",           "movement", "formation",            "Set party/bot formation (near, queue, chaos, circle, line, shield, arrow, melee, far, default).", "formation", false },
                { "stance",              "combat",   "stance",               "Set combat positioning stance (near, tank, turnback, behind).", "stance", false },
                { "mount",               "movement", "",                     "Mount up when possible.", "mount", false },
                { "dismount",            "movement", "",                     "Dismount.", "", false },
                { "flee",                "movement", "",                     "Flee from the current attacker.", "flee", false },
                { "runaway",             "movement", "",                     "Kite mob away from danger.", "runaway", false },
                { "grind",               "movement", "[duration_seconds]",    "Start a bounded owner-directed hunt.", "", false },
                { "grind_nearby",        "movement", "[radius]",             "Start a bounded owner-directed hunt within a radius.", "", false },
                { "hunt_start",          "movement", "[duration_seconds,radius,max_kills]", "Start a bounded owner-directed hunt.", "", false },
                { "hunt_status",         "movement", "",                     "Show the companion's hunt status.", "", false },
                { "hunt_cancel",         "movement", "",                     "Cancel the companion's hunt.", "", false },
                { "roam_nearby",         "movement", "[radius]",             "Roam proximate paths around master exploring for mobs.", "", false },
                { "wander",              "movement", "",                     "Random idle roam around the current spot.", "move random", false },
                { "travel_to",           "movement", "destination",          "Use playerbots travel to a named destination.", "go", false },
                { "summon",              "movement", "",                     "Summon bot to master's position.", "summon", false },
                { "disperse",            "movement", "[distance]",           "Maintain distance of X yards between bots.", "spread", false },
                { "disperse_disable",    "movement", "",                     "Reset disperse distance to default.", "spread", false },

                { "attack",              "combat", "[guid],[master_target]","Engage a target: sets the target, switches to combat and assists.", "attack", false },
                { "attack_my_target",    "combat", "",                       "Overrides current actions and attacks master's target immediately.", "attack my target", false },
                { "stop_combat",         "combat", "",                       "Stop combat, clear targets, and reset AI state.", "", false },
                { "interrupt",           "combat", "[guid]",                 "Interrupt a casting enemy target with a ready class interrupt.", "", false },
                { "assist",              "combat", "[role]",                 "Combat assist: role = dps|tank|aoe (default from bot spec).", "dps assist", false },
                { "aoe",                 "combat", "[mode]",                 "Set or toggle AoE combat spells (on, off, toggle).", "", false },
                { "aoe_fear",            "combat", "[mode]",                 "Set or toggle AoE fear behavior (on, off, toggle).", "", false },
                { "auto_cc",             "combat", "[mode]",                 "Set or toggle smart auto-CC (on, off, toggle).", "", false },
                { "focus_fire",          "combat", "[mode]",                 "Set or toggle single-target focus burn (on, off, toggle).", "", false },
                { "focus_heal",          "combat", "[mode]",                 "Set or toggle focus-heal-targets priority (on, off, toggle).", "", false },
                { "kite",                "combat", "[mode]",                 "Set or toggle ranged kiting behavior (on, off, toggle).", "", false },
                { "max_dps",             "combat", "",                       "Switch bot into maximum DPS combat mode.", "max dps chat shortcut", false },
                { "combat_range",        "combat", "[yards],[type]",         "Set or query combat/spell/heal/follow range.", "range", false },
                { "wait_attack_time",    "combat", "seconds",                "Set wait-for-attack delay in seconds (0..99).", "wait for attack time", false },
                { "pull",                "combat", "[guid],[seconds],[mode]","Pull the target (optional delay seconds 0..60 and mode ranged|body).", "pull my target", false },
                { "pull_back",           "combat", "[guid],[seconds],[mode]","Tank pulls target and returns to anchor point.", "pull my target", false },
                { "pull_rti",            "combat", "",                       "Pull the configured RTI focus target.", "pull rti target", false },
                { "end_pull",            "combat", "",                       "Abort an active tank pull.", "end pull", false },
                { "engage",              "combat", "",                       "Release an active pull hold for this bot without replacing unrelated combat state.", "", false },
                { "spread",              "combat", "[distance],[mode]",      "Controlled per-bot spread with reachable positioning (distance 2..25, mode step|on|off|stop|reset).", "spread", false },
                { "spread_reset",        "combat", "",                       "Disable spread strategy, reset spread distance, and stop module spread movement.", "", false },
                { "cc_mark",             "combat", "[mark]",                 "Crowd-control a live hostile raid-marked target with verified group authority and supported CC spell.", "cc", false },
                { "sap",                 "combat", "",                       "Attempt Rogue Sap on CC or current target.", "sap", false },
                { "rti",                 "combat", "[mark]",                 "Set or query focus raid target icon (skull, cross, square, moon, triangle, diamond, circle, star, none).", "rti", false },
                { "rti_cc",              "combat", "[mark]",                 "Set or query CC raid target icon (moon, square, diamond, star, none).", "rti", false },
                { "attack_rti",          "combat", "",                       "Attack the configured RTI focus target.", "attack rti target", false },
                { "focus_skull",         "combat", "[guid]",                 "Mark target with Skull (or use existing Skull) and focus fire.", "attack rti target", false },
                { "mark_rti",            "combat", "[mode]",                 "Mark lowest health attacker with Skull or toggle mark_rti strategy (on, off, toggle).", "mark rti", false },
                { "behind",              "combat", "",                       "Move behind target's back (rear flank).", "set behind", false },
                { "tank_face",           "combat", "",                       "Face target away from ranged group members.", "tank face away", false },
                { "focus",               "combat", "",                       "Stop AoE/multi-target debuffs and focus on single target.", "", false },
                { "threat",              "combat", "",                       "Actively manage threat to avoid pulling aggro from tank.", "", false },
                { "boost",               "combat", "",                       "Use major burst and cooldown abilities.", "", false },
                { "boost_target",        "combat", "[player]",               "Assign, clear (none), or query boost spell targets.", "boost targets", false },
                { "buff_target",         "combat", "[player]",               "Assign, clear (none), or query assigned buff targets.", "buff targets", false },
                { "revive_target",       "combat", "[player]",               "Assign, clear (none), or query assigned revive targets.", "revive targets", false },
                { "cc",                  "combat", "",                       "Use crowd control ability on marked RTI target.", "", false },
                { "cast",                "combat", "spellid|spell,[guid|target]", "Cast a learned spell, optionally on a target.", "", false },
                { "cast_on",             "combat", "spell,target",           "Cast a named spell on a specific player/friendly target.", "cast", false },
                { "spell_exclude",       "combat", "action,[spellid]",       "Manage excluded spells list (+id, -id, reset).", "ss", false },
                { "pet_attack",          "combat", "",                       "Send the pet at the current target.", "pet attack", false },
                { "use_trinket",         "combat", "",                       "Use the best equipped trinket.", "use trinket", false },
                { "racial",              "combat", "",                       "Use the racial combat ability.", "", false },

                { "strategy",            "strategy", "add|remove|spec,[state]", "Change playerbots strategies.", "", true },
                { "set_action_mode",     "strategy", "mode",                  "Set the companion posture: combat, travel, idle, social or automatic.", "", false },
                { "save_mana",           "strategy", "[level]",               "Set mana conservation threshold (1..10, *, or ?).", "save mana", false },
                { "pet_summon",          "strategy", "pet",                  "Select active pet.", "pet", false },
                { "pet_stance",          "strategy", "stance",               "Set active pet stance (aggressive, defensive, passive).", "pet", false },
                { "pet_autocast",        "strategy", "spell",                "Toggle autocast on a pet spell.", "pet", false },
                { "soulstone",           "strategy", "target",               "Use soulstone on target (master, self, tank, healer).", "", false },
                { "class_choice",        "strategy", "kind,value",           "Set class choice (aura, aspect, curse, poison_mh, poison_oh, sting, pet) to value or auto.", "", false },
                { "blessing_assign",     "strategy", "class_or_player,blessing", "Assign Paladin blessing order for a class or party member (or auto).", "", false },
                { "totem_preset",        "strategy", "slot_or_mode,value",   "Configure Shaman totem slot (earth, fire, water, air, mode, drop) in party.", "", false },
                { "dungeon_step",        "strategy", "strategy_or_mode",     "Enable dungeon/raid strategy or run a bounded dungeon phase/audit.", "", false },
                { "dungeon_run",         "strategy", "[plan],[leg],[step],[max_steps],[duration_seconds]", "Start, query, or stop a bounded companion dungeon/raid runner session.", "", false },
                { "encounter_rules",     "combat",   "rules_json|clear|status", "Set, query, or clear per-encounter boss tactics (kill_first, never_target, interrupt, dispel, no_dispel, move_out).", "", false },
                { "raid_tactic",         "combat",   "tactic",               "Enable or execute a raid boss tactic, strategy, or encounter rule in party/raid.", "", false },

                { "talk_to",             "quest", "guid|name,[kind]",        "Walk to an NPC and talk (gossip, vendor, trainer, innkeeper).", "talk", false },
                { "interact",            "quest", "guid",                    "Walk to and use a creature or game object.", "", false },
                { "use_object",          "quest", "guid",                    "Use a game object (chest, quest object, door, lever).", "use", false },
                { "nearby_quests",       "quest", "[radius]",                "List nearby eligible quests offered by local quest givers.", "", false },
                { "accept_quest",        "quest", "id",                      "Accept a quest from a local eligible quest giver in interaction range.", "", false },
                { "accept_all_quests",   "quest", "",                        "Accept all eligible quests from local quest givers in interaction range.", "", false },
                { "turn_in_quest",       "quest", "id",                      "Turn in a completed quest at a local quest giver (when no reward choice is required).", "", false },
                { "choose_reward",       "quest", "item",                    "Choose quest reward by item link or name.", "reward", false },
                { "share_quest",         "quest", "id",                      "Share a quest with the group.", "share", false },
                { "drop_quest",          "quest", "id",                      "Abandon a quest.", "drop", false },
                { "clean_quest_log",     "quest", "",                        "Clean grey, failed, or banned quests from the quest log.", "clean quest log", false },
                { "quest_summary",       "quest", "[all]",                   "Show quest log summary or list all quests with links.", "quests", false },
                { "trainer",             "quest", "",                        "Train new class abilities at a nearby trainer.", "trainer", false },
                { "trainer_learn",       "quest", "",                        "Learn available abilities from the selected trainer.", "trainer", false },
                { "talents",             "quest", "",                        "Auto-assign talent points.", "auto talents", false },
                { "rpg_status",          "rpg", "state,[id]",                "Set RPG state.", "", false },
                { "rpg_do_quest",        "rpg", "id",                        "Switch to RPG quest state on any valid quest ID or link.", "", false },

                { "loot",                "loot", "",                         "Loot the nearest lootable corpse.", "loot", false },
                { "loot_all",            "loot", "",                         "Enable auto loot and loot everything reachable.", "add all loot", false },
                { "loot_nearest",        "loot", "[radius]",                 "Walk to and loot the nearest corpse within radius (default 20y).", "loot", false },
                { "gather",              "loot", "",                         "Gather nearby herbs, veins and other resource nodes.", "add gathering loot", false },
                { "gather_start",        "loot", "[kind],[duration_seconds],[radius]", "Start an owner-authorized bounded gathering and corpse-processing session.", "add gathering loot", false },
                { "gather_status",       "loot", "",                         "Report active gathering session status and looted count.", "", false },
                { "gather_cancel",       "loot", "",                         "Cancel active gathering session and restore strategies.", "", false },
                { "loot_sweep",          "loot", "[radius]",                 "Bounded one-shot corpse and gathering node loot sweep.", "open loot", false },
                { "open_loot",           "loot", "",                         "Open the current loot window.", "open loot", false },
                { "loot_filter",         "loot", "filter,[item]",            "Set loot filter or add/remove item.", "ll", false },

                { "sell",                "economy", "[item|all_junk]",       "Sell grey junk, or a named item, to a nearby vendor.", "sell", false },
                { "sell_junk_preview",   "economy", "",                      "Preview eligible poor-quality junk for sale while protecting quest, equipped, and locked items.", "", false },
                { "sell_junk",           "economy", "token",                 "Travel to a reachable vendor and sell previewed junk after fresh item revalidation.", "", false },
                { "buy",                 "economy", "item,[count]",          "Buy an item from a nearby vendor.", "buy", false },
                { "buy_back",            "economy", "[item]",                "Buy back recently sold items from a nearby vendor.", "buy back", false },
                { "repair",              "economy", "",                      "Repair all equipment at a nearby repair vendor.", "repair", false },
                { "repair_errand",       "economy", "[budget_copper]",       "Find a reachable repair vendor, verify budget, and report observed repair outcome.", "", false },
                { "fish_start",          "economy", "[duration_seconds]",    "Start an owner-authorized bounded fishing session with native bobber interaction.", "use fishing bobber", false },
                { "fish_status",         "economy", "",                      "Report active fishing session status, remaining duration, and cast/bobber counts.", "", false },
                { "fish_cancel",         "economy", "",                      "Cancel active fishing session, restore combat weapon and preexisting strategies.", "", false },
                { "bank",                "economy", "[action],[item],[count]", "Visit the bank and deposit/withdraw as configured.", "bank", false },
                { "bank_deposit",        "economy", "item,[count]",          "Deposit an item into the bank.", "bank", false },
                { "bank_withdraw",       "economy", "item,[count]",          "Withdraw an item from the bank.", "bank", false },
                { "guild_bank",          "economy", "action,item,[count],[tab]", "Deposit or withdraw items from guild bank.", "gb", false },
                { "mail",                "economy", "[take]",                "Check and handle mail.", "mail", false },
                { "mail_check",          "economy", "[take]",                "Check mailbox and optionally take mail items/gold.", "mail", false },
                { "mail_send",           "economy", "recipient,item|money,[count]", "Send an item or money to a recipient via mailbox.", "sendmail", false },
                { "send_mail",           "economy", "item|money,[recipient],[count]", "Send one item or money to the master through a nearby mailbox.", "sendmail", false },
                { "craft",               "economy", "item,[count]",          "Craft a known recipe through playerbots.", "craft", false },
                { "craft_status",        "economy", "",                      "Report active crafting session status and remaining count.", "", false },
                { "craft_cancel",        "economy", "",                      "Cancel active crafting session.", "", false },
                { "auction_sell",        "economy", "item,price,[count]",    "List an item on the auction house.", "ah", false },
                { "taxi",                "movement", "destination",           "Take a known flight path through playerbots.", "taxi", false },
                { "equip",               "economy", "[item],[bag],[slot]",   "Equip an item by name, id, or bag/slot.", "equip", false },
                { "equip_item",          "economy", "[item],[bag],[slot]",   "Equip an item from bags by name, id, or bag/slot.", "equip", false },
                { "unequip",             "economy", "item|slot",             "Unequip an item by name or equipment slot.", "", false },
                { "equip_upgrades",      "economy", "",                      "Auto-equip upgrades found in bags.", "equip upgrades", false },
                { "autogear",            "economy", "",                      "Alias of equip_upgrades: auto-equip upgrades found in bags.", "equip upgrades", false },
                { "open_items",          "economy", "[item]",                "Open items in inventory that have loot (satchels, boxes).", "use", false },
                { "use_item",            "economy", "[item],[bag],[slot]",   "Use an item from inventory.", "use", false },
                { "use_item_on",         "economy", "item,target",           "Use an item on a target.", "use", false },
                { "disenchant_item",     "economy", "[item],[bag],[slot]",   "Disenchant an item from bags.", "", false },
                { "destroy_item",        "economy", "[item],[bag],[slot],[count]", "Destroy an item from inventory.", "destroy", false },
                { "give_gold",           "economy", "gold,[silver],[copper]","Give gold to the master.", "", false },
                { "outfit",              "economy", "name,action,[item]",    "Manage outfits.", "outfit", false },
                { "maintenance",         "economy", "",                      "Run full playerbots maintenance.", "", false },

                { "food",                "survival", "",                     "Eat food to restore health.", "food", false },
                { "drink",               "survival", "",                     "Drink to restore mana.", "drink", false },
                { "eat_drink",           "survival", "",                     "Sit and both eat and drink.", "food", false },
                { "buff",                "survival", "",                     "Apply consumable buffs in bags and refresh class buffs.", "buff", false },
                { "rebuff",              "survival", "",                     "Request an out-of-combat buff top-off.", "force rebuff", false },
                { "cure",                "survival", "[mode]",               "Cure debuffs on self/party or toggle cure strategy (on, off, toggle, now).", "", false },
                { "dispel",              "survival", "[mode]",               "Dispel debuffs on self/party or toggle cure strategy (on, off, toggle, now).", "", false },
                { "potions",             "survival", "[mode]",               "Set or toggle automatic potion usage reaction strategy (on, off, toggle).", "", false },
                { "mimic_consumables",   "survival", "[mode]",               "Set or toggle consumable mirroring strategy (on, off, toggle).", "", false },
                { "tavern_rest",         "survival", "",                     "Living downtime: sit in inn/city, drink or rest.", "food", false },
                { "campfire_cook",       "survival", "",                     "Living downtime: pitch campfire and rest/cook in wilderness.", "", false },
                { "healing_potion",      "survival", "",                     "Use a healing potion.", "healing potion", false },
                { "mana_potion",         "survival", "",                     "Use a mana potion.", "mana potion", false },
                { "healthstone",         "survival", "",                     "Use a healthstone.", "healthstone", false },
                { "set_home",            "survival", "",                     "Bind hearthstone home location at a nearby or selected innkeeper.", "home", false },
                { "hearthstone",         "survival", "",                     "Use the hearthstone.", "hearthstone", false },
                { "self_res",            "survival", "",                     "Use class or item self-resurrection after death.", "self resurrect", false },
                { "corpse_run",          "survival", "",                     "Run back to corpse or accept resurrection after death.", "corpse run", false },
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
                { "trade_item",          "social", "[item],[bag],[slot],[count]", "Trade an item to the owner.", "", false },
                { "trade_link_items",    "social", "[category]",             "Link tradeable inventory items into chat.", "", false },
                { "inspect",             "social", "[guid|name|target]",     "Inspect target or master.", "", false },
                { "target",              "social", "guid|name",              "Set selection target by name or guid.", "", false },
                { "pvp",                 "social", "",                       "Toggle PvP flag.", "flag", false },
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
                { "reset_ai",            "meta", "",                         "Reset playerbot AI state cleanly.", "reset ai", false },
                { "reset_strats",        "meta", "",                         "Reset playerbot strategies to spec defaults.", "reset strats", false },
                { "reset_values",        "meta", "",                         "Reset playerbot runtime values.", "reset values", false },
                { "reset_travel",        "meta", "",                         "Reset playerbot travel target.", "reset travel target", false },
                { "tell_attackers",      "meta", "",                         "Report current attackers targeting the bot.", "tell attackers", false },
                { "tell_target",         "meta", "",                         "Report details of the bot's current target.", "tell target", false },
                { "stats",               "meta", "",                         "Report bot character and resource stats.", "stats", false },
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
            { "move_hop",         AFQueuedMode::Deferred,  true,  true,
              "{\"nav_epoch\":\"uint32>0\",\"candidate_id\":\"string[1..32]\"}",
              "ok | start_failed | hop_expired | hop_stale_revision | hop_unknown_epoch | hop_unknown_candidate | hop_owner_mismatch | hop_map_mismatch | hop_penalized | hop_unreachable | hop_stalled | step_failed | timeout | interrupted_*" },
            { "follow",           AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "stay",             AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "stop",             AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "come",             AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "guard",            AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "free",             AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "flee",             AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "formation",        AFQueuedMode::Immediate, true,  true,
              "{\"formation\":\"near|queue|chaos|circle|line|shield|arrow|melee|far|default|reset\"}",
              "ok | rejected_precondition_dead | rejected_invalid_params | step_failed" },
            { "stance",           AFQueuedMode::Immediate, true,  true,
              "{\"stance\":\"near|tank|turnback|behind\"}",
              "ok | rejected_precondition_dead | rejected_invalid_params | step_failed" },
            { "attack",           AFQueuedMode::Deferred, true,  true,
              "{\"guid\":\"[uint32>0]\",\"master_target\":\"[boolean]\"}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_precondition_no_target | step_failed" },
            { "attack_my_target", AFQueuedMode::Deferred, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_precondition_no_target | step_failed" },
            { "stop_combat",      AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | step_failed" },
            { "interrupt",        AFQueuedMode::Immediate, true,  true,
              "{\"guid\":\"[uint32>0]\"}",
              "ok | rejected_precondition_dead | rejected_precondition_no_target | rejected_precondition_not_casting | step_failed" },
            { "focus_skull",      AFQueuedMode::Immediate, false, true,
              "{\"guid\":\"[uint32>0]\"}",
              "ok | rejected_precondition_dead | rejected_precondition_no_target | step_failed" },
            { "pull",             AFQueuedMode::Immediate, false, true,
              "{\"guid\":\"[uint32>0]\",\"seconds\":\"[uint32[0..60]]\",\"mode\":\"[ranged|body]\"}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_precondition_no_target | rejected_invalid_params | step_failed" },
            { "pull_back",        AFQueuedMode::Immediate, false, true,
              "{\"guid\":\"[uint32>0]\",\"seconds\":\"[uint32[0..60]]\",\"mode\":\"[ranged|body]\"}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_precondition_no_target | rejected_invalid_params | step_failed" },
            { "end_pull",         AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_dead | step_failed" },
            { "engage",           AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_dead | step_failed" },
            { "spread",           AFQueuedMode::Immediate, false, true,
              "{\"distance\":\"[number[2..25]]\",\"mode\":\"[step|on|off|stop|reset]\"}",
              "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_invalid_params | step_failed" },
            { "spread_reset",     AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "cc_mark",          AFQueuedMode::Immediate, false, true,
              "{\"mark\":\"[star|circle|diamond|triangle|moon|square|cross|skull]\"}",
              "ok | rejected_precondition_dead | rejected_precondition_group | rejected_invalid_params | step_failed" },
            { "aoe",              AFQueuedMode::Immediate, false, true,
              "{\"mode\":\"[on|off|toggle]\"}",
              "ok | rejected_invalid_params | step_failed" },
            { "auto_cc",          AFQueuedMode::Immediate, false, true,
              "{\"mode\":\"[on|off|toggle]\"}",
              "ok | rejected_invalid_params | step_failed" },
            { "focus_fire",       AFQueuedMode::Immediate, false, true,
              "{\"mode\":\"[on|off|toggle]\"}",
              "ok | rejected_invalid_params | step_failed" },
            { "kite",             AFQueuedMode::Immediate, false, true,
              "{\"mode\":\"[on|off|toggle]\"}",
              "ok | rejected_invalid_params | step_failed" },
            { "eat_drink",        AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_combat | step_failed" },
            { "food",             AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_combat | step_failed" },
            { "drink",            AFQueuedMode::Immediate, true,  true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_combat | step_failed" },
            { "rebuff",           AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_dead | rejected_precondition_combat | rejected_precondition_flying | step_failed" },
            { "ready",            AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_group | step_failed" },
            { "release",          AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_alive | step_failed" },
            { "revive",           AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | rejected_precondition_alive | step_failed" },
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
            { "fish_start",       AFQueuedMode::Immediate, false, true,
              "{\"duration_seconds\":\"[uint32[15..300]]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_water | step_failed" },
            { "fish_status",      AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "fish_cancel",      AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "gather_start",     AFQueuedMode::Immediate, false, true,
              "{\"kind\":\"[all|herbalism|mining|skinning|lockpicking|loot]\",\"duration_seconds\":\"[uint32[15..300]]\",\"radius\":\"[float[10..80]]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | step_failed" },
            { "gather_status",    AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "gather_cancel",    AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "loot_sweep",       AFQueuedMode::Immediate, true,  true,
              "{\"radius\":\"[float[5..60]]\"}",
              "ok | rejected_precondition_combat | step_failed" },
            { "class_choice",     AFQueuedMode::Immediate, false, true,
              "{\"kind\":\"aura|aspect|curse|poison_mh|poison_oh|sting|pet\",\"value\":\"string\"}",
              "ok | step_failed" },
            { "blessing_assign",  AFQueuedMode::Immediate, false, true,
              "{\"target\":\"string\",\"blessing\":\"might|wisdom|kings|salvation|sanctuary|light|auto\"}",
              "ok | rejected_not_in_group | step_failed" },
            { "totem_preset",     AFQueuedMode::Immediate, false, true,
              "{\"slot\":\"earth|fire|water|air|mode|drop\",\"value\":\"string\"}",
              "ok | rejected_not_in_group | step_failed" },
            { "dungeon_step",     AFQueuedMode::Immediate, false, true,
              "{\"strategy\":\"[string]\",\"phase\":\"[start|status|stop|audit|list_plans]\"}",
              "ok | rejected_not_in_group | step_failed" },
            { "dungeon_run",      AFQueuedMode::Immediate, false, true,
              "{\"mode\":\"[start|status|stop|audit|plans]\",\"plan\":\"[string]\",\"leg\":\"[uint32]\",\"step\":\"[uint32]\",\"max_steps\":\"[uint32[1..50]]\",\"duration_seconds\":\"[uint32[15..1800]]\"}",
              "ok | rejected_not_in_group | step_failed" },
            { "encounter_rules",  AFQueuedMode::Immediate, false, true,
              "{\"mode\":\"[set|status|clear]\",\"entries\":\"[uint32[]]\",\"kill_first\":\"[uint32[]]\",\"never_target\":\"[uint32[]]\",\"interrupt\":\"[spell[]]\",\"dispel\":\"[spell[]]\",\"no_dispel\":\"[spell[]]\",\"move_out\":\"[rule[]]\"}",
              "ok | step_failed" },
            { "raid_tactic",      AFQueuedMode::Immediate, false, true,
              "{\"tactic\":\"string\"}",
              "ok | rejected_not_in_group | step_failed" },
            { "repair_errand",    AFQueuedMode::Immediate, false, true,
              "{\"budget_copper\":\"[uint32]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_budget | step_failed" },
            { "sell_junk_preview", AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "sell_junk",        AFQueuedMode::Immediate, false, true,
              "{\"token\":\"string\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_invalid_token | step_failed" },
            { "nearby_quests",    AFQueuedMode::Immediate, false, true,
              "{\"radius\":\"[float[5..60]]\"}",
              "ok | step_failed" },
            { "accept_quest",     AFQueuedMode::Immediate, false, true,
              "{\"id\":\"uint32>0\"}",
              "ok | step_failed" },
            { "accept_all_quests", AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "craft",            AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "craft_status",     AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "craft_cancel",     AFQueuedMode::Immediate, false, true,
              "{}",
              "ok | step_failed" },
            { "bank",             AFQueuedMode::Immediate, false, true,
              "{\"action\":\"[string]\",\"item\":\"[string]\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "bank_deposit",     AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "bank_withdraw",    AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "guild_bank",       AFQueuedMode::Immediate, false, true,
              "{\"action\":\"string\",\"item\":\"string\",\"count\":\"[uint32>0]\",\"tab\":\"[uint32]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "mail",             AFQueuedMode::Immediate, false, true,
              "{\"take\":\"[boolean]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "mail_check",       AFQueuedMode::Immediate, false, true,
              "{\"take\":\"[boolean]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "mail_send",        AFQueuedMode::Immediate, false, true,
              "{\"recipient\":\"string\",\"item\":\"[string]\",\"money\":\"[string]\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "send_mail",        AFQueuedMode::Immediate, false, true,
              "{\"item\":\"[string]\",\"money\":\"[string]\",\"recipient\":\"[string]\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "auction_sell",     AFQueuedMode::Immediate, false, true,
              "{\"item\":\"string\",\"price\":\"string\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "use_item",         AFQueuedMode::Immediate, false, true,
              "{\"item\":\"[string]\",\"bag\":\"[uint32]\",\"slot\":\"[uint32]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "equip_item",       AFQueuedMode::Immediate, false, true,
              "{\"item\":\"[string]\",\"bag\":\"[uint32]\",\"slot\":\"[uint32]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "equip",            AFQueuedMode::Immediate, false, true,
              "{\"item\":\"[string]\",\"bag\":\"[uint32]\",\"slot\":\"[uint32]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "unequip",          AFQueuedMode::Immediate, false, true,
              "{\"item\":\"[string]\",\"slot\":\"[string|uint32]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "disenchant_item",  AFQueuedMode::Immediate, false, true,
              "{\"item\":\"[string]\",\"bag\":\"[uint32]\",\"slot\":\"[uint32]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "destroy_item",     AFQueuedMode::Immediate, false, true,
              "{\"item\":\"[string]\",\"bag\":\"[uint32]\",\"slot\":\"[uint32]\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
            { "trade_item",       AFQueuedMode::Immediate, false, true,
              "{\"item\":\"[string]\",\"bag\":\"[uint32]\",\"slot\":\"[uint32]\",\"count\":\"[uint32>0]\"}",
              "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed" },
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

    std::string QueuedSqlInList(std::string const& authority)
    {
        std::ostringstream ss;
        bool first = true;
        for (QueuedActionSpec const& spec : QueuedCatalog())
        {
            if (spec.mode == AFQueuedMode::None)
                continue;
            bool include = false;
            if (authority == "autonomous")
                include = spec.allowAutonomous;
            else if (authority == "owner_command")
                include = spec.allowOwnerCommand;
            else if (authority == "all")
                include = spec.allowAutonomous || spec.allowOwnerCommand;
            if (!include)
                continue;

            if (!first)
                ss << ',';
            first = false;
            ss << '\'' << spec.name << '\'';
        }
        return first ? "'__none__'" : ss.str();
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
