"""Authoritative companion action catalogue for the Python bridge.

Mirrors ``AzerothFriendActionRegistry`` in the C++ module: the executor refuses any
action name that is not in that registry, so the planner must only ever emit these.
Keeping the list here (and mirroring it in C++) means the LLM can never be told to
use an action the server cannot execute.
Indexed across 10 semantic domains for high-performance cognitive planning.
"""

import math
import re
from typing import Any, Dict, List, Optional, Tuple

# name -> (category, params, description, passthrough)
CATALOG: Dict[str, Tuple[str, str, str, bool]] = {
    # ------------------------------------------------------------------ movement
    "move_to": ("movement", "x,y,z,[range]", "Walk to exact world coordinates.", False),
    "move_hop": ("movement", "nav_epoch,candidate_id", "Walk to an engine-validated navigation candidate by opaque ID and epoch.", False),
    "go_to": ("movement", "guid|name,[range]", "Walk to an entity from the surroundings list.", False),
    "follow": ("movement", "", "Follow the master with full pathfinding.", False),
    "stay": ("movement", "", "Halt and hold position.", False),
    "stop": ("movement", "", "Alias of stay.", False),
    "come": ("movement", "", "Move to master's current position and hold.", False),
    "guard": ("movement", "", "Guard current position and engage nearby enemies.", False),
    "free": ("movement", "", "Leave guard or stay post and move freely.", False),
    "formation": ("movement", "formation", "Set party/bot formation (near, queue, chaos, circle, line, shield, arrow, melee, far, default).", False),
    "stance": ("combat", "stance", "Set combat positioning stance (near, tank, turnback, behind).", False),
    "mount": ("movement", "", "Mount up when possible.", False),
    "dismount": ("movement", "", "Dismount.", False),
    "flee": ("movement", "", "Flee from the current attacker.", False),
    "runaway": ("movement", "", "Kite mob away from danger.", False),
    "grind": ("movement", "[duration_seconds]", "Start a bounded owner-directed hunt.", False),
    "grind_nearby": ("movement", "[radius]", "Start a bounded owner-directed hunt within a radius.", False),
    "hunt_start": ("movement", "[duration_seconds,radius,max_kills]", "Start a bounded owner-directed hunt.", False),
    "hunt_status": ("movement", "", "Show the companion's hunt status.", False),
    "hunt_cancel": ("movement", "", "Cancel the companion's hunt.", False),
    "roam_nearby": ("movement", "[radius]", "Roam proximate paths around master exploring for mobs.", False),
    "wander": ("movement", "", "Random idle roam around the current spot.", False),
    "travel_to": ("movement", "destination", "Use playerbots travel to a named destination.", False),
    "taxi": ("movement", "destination", "Take a known flight path through playerbots.", False),
    "summon": ("movement", "", "Summon bot to master's position.", False),
    "disperse": ("movement", "[distance]", "Maintain distance of X yards between bots.", False),
    "disperse_disable": ("movement", "", "Reset disperse distance to default.", False),

    # -------------------------------------------------------------------- combat
    "attack": ("combat", "[guid],[master_target]", "Engage a target: sets the target, switches to combat and assists.", False),
    "attack_my_target": ("combat", "", "Overrides current actions and attacks master's target immediately.", False),
    "stop_combat": ("combat", "", "Stop combat, clear targets, and reset AI state.", False),
    "interrupt": ("combat", "[guid]", "Interrupt a casting enemy target with a ready class interrupt.", False),
    "assist": ("combat", "[role]", "Combat assist: role = dps|tank|aoe (default from bot spec).", False),
    "aoe": ("combat", "[mode]", "Set or toggle AoE combat spells (on, off, toggle).", False),
    "auto_cc": ("combat", "[mode]", "Set or toggle smart auto-CC (on, off, toggle).", False),
    "focus_fire": ("combat", "[mode]", "Set or toggle single-target focus burn (on, off, toggle).", False),
    "kite": ("combat", "[mode]", "Set or toggle ranged kiting behavior (on, off, toggle).", False),
    "pull": ("combat", "[guid],[seconds],[mode]", "Pull the target (optional delay seconds 0..60 and mode ranged|body).", False),
    "pull_back": ("combat", "[guid],[seconds],[mode]", "Tank pulls target and returns to anchor point.", False),
    "end_pull": ("combat", "", "Abort an active tank pull.", False),
    "engage": ("combat", "", "Release an active pull hold for this bot without replacing unrelated combat state.", False),
    "spread": ("combat", "[distance],[mode]", "Controlled per-bot spread with reachable positioning (distance 2..25, mode step|on|off|stop|reset).", False),
    "spread_reset": ("combat", "", "Disable spread strategy, reset spread distance, and stop module spread movement.", False),
    "cc_mark": ("combat", "[mark]", "Crowd-control a live hostile raid-marked target with verified group authority and supported CC spell.", False),
    "focus_skull": ("combat", "[guid]", "Mark target with Skull (or use existing Skull) and focus fire.", False),
    "mark_rti": ("combat", "", "Mark lowest health combat attacker with raid target icon.", False),
    "behind": ("combat", "", "Move behind target's back (rear flank).", False),
    "tank_face": ("combat", "", "Face target away from ranged group members.", False),
    "focus": ("combat", "", "Stop AoE/multi-target debuffs and focus on single target.", False),
    "threat": ("combat", "", "Actively manage threat to avoid pulling aggro from tank.", False),
    "boost": ("combat", "", "Use major burst and cooldown abilities.", False),
    "cc": ("combat", "", "Use crowd control ability on marked RTI target.", False),
    "cast": ("combat", "spellid|spell,[guid|target]", "Cast a spell by ID or name, optionally on target.", False),
    "cast_on": ("combat", "spell,target", "Cast a named spell on a specific player/friendly target.", False),
    "spell_exclude": ("combat", "action,[spellid]", "Manage excluded spells list (+id, -id, reset).", False),
    "pet_attack": ("combat", "", "Send the pet at the current target.", False),
    "use_trinket": ("combat", "", "Use the best equipped trinket.", False),
    "racial": ("combat", "", "Use the racial combat ability.", False),

    # ------------------------------------------------------------------ strategy
    "strategy": ("strategy", "add|remove|spec,[state]", "Change playerbots strategies.", True),
    "set_action_mode": ("strategy", "mode", "Set companion action mode (combat, travel, idle, social, automatic).", False),
    "pet_summon": ("strategy", "pet", "Select active pet (imp, voidwalker, succubus, felhunter, felguard).", False),
    "soulstone": ("strategy", "target", "Use soulstone on target (master, self, tank, healer).", False),
    "class_choice": ("strategy", "kind,value", "Set class choice (aura, aspect, curse, poison_mh, poison_oh, sting, pet) to value or auto.", False),
    "blessing_assign": ("strategy", "class_or_player,blessing", "Assign Paladin blessing order for a class or party member (or auto).", False),
    "totem_preset": ("strategy", "slot_or_mode,value", "Configure Shaman totem slot (earth, fire, water, air, mode, drop) in party.", False),
    "dungeon_step": ("strategy", "strategy_or_mode", "Enable or toggle dungeon strategy/boss mode for party/raid.", False),
    "raid_tactic": ("combat", "tactic", "Enable or execute a raid boss tactic or survival maneuver in party/raid.", False),

    # -------------------------------------------------------------- quests / RPG
    "talk_to": ("quest", "guid|name,[kind]", "Walk to an NPC and talk.", False),
    "interact": ("quest", "guid", "Walk to and use a creature or game object.", False),
    "use_object": ("quest", "guid", "Use a game object.", False),
    "nearby_quests": ("quest", "[radius]", "List nearby eligible quests offered by local quest givers.", False),
    "accept_quest": ("quest", "id", "Accept a quest from a local eligible quest giver in interaction range.", False),
    "accept_all_quests": ("quest", "", "Accept all eligible quests from local quest givers in interaction range.", False),
    "turn_in_quest": ("quest", "id", "Turn in a completed quest and take the reward.", False),
    "choose_reward": ("quest", "item", "Choose quest reward by item link or name.", False),
    "share_quest": ("quest", "id", "Share a quest with the group.", False),
    "drop_quest": ("quest", "id", "Abandon a quest.", False),
    "quest_summary": ("quest", "[all]", "Show quest log summary or list all quests with links.", False),
    "trainer": ("quest", "", "Show what can be learned from selected trainer.", False),
    "trainer_learn": ("quest", "", "Learn available abilities from the selected trainer.", False),
    "talents": ("quest", "", "Auto-assign talent points.", False),
    "rpg_status": ("rpg", "state,[id]", "Set RPG state (idle, rest, wander_random, wander_npc, go_grind, go_camp, travel_flight, outdoor_pvp, do_quest).", False),
    "rpg_do_quest": ("rpg", "id", "Switch to RPG quest state on any valid quest ID or link.", False),

    # ---------------------------------------------------------- loot / gathering
    "loot": ("loot", "", "Loot the nearest lootable corpse.", False),
    "loot_all": ("loot", "", "Enable auto loot and loot everything reachable.", False),
    "loot_nearest": ("loot", "[radius]", "Walk to and loot the nearest corpse.", False),
    "gather": ("loot", "", "Gather nearby herbs, veins and resource nodes.", False),
    "gather_start": ("loot", "[kind],[duration_seconds],[radius]", "Start an owner-authorized bounded gathering and corpse-processing session.", False),
    "gather_status": ("loot", "", "Report active gathering session status and looted count.", False),
    "gather_cancel": ("loot", "", "Cancel active gathering session and restore strategies.", False),
    "loot_sweep": ("loot", "[radius]", "Bounded one-shot corpse and gathering node loot sweep.", False),
    "open_loot": ("loot", "", "Open the current loot window.", False),
    "loot_filter": ("loot", "filter,[item]", "Set loot filter (all, normal, gray, quest, skill) or add/remove item.", False),

    # ------------------------------------------------------------ economy / gear
    "sell": ("economy", "[item|all_junk]", "Sell grey junk or a named item to a vendor.", False),
    "sell_junk_preview": ("economy", "", "Preview eligible poor-quality junk for sale while protecting quest, equipped, and locked items.", False),
    "sell_junk": ("economy", "token", "Travel to a reachable vendor and sell previewed junk after fresh item revalidation.", False),
    "buy": ("economy", "item,[count]", "Buy an item from a vendor.", False),
    "repair": ("economy", "", "Repair all equipment.", False),
    "repair_errand": ("economy", "[budget_copper]", "Find a reachable repair vendor, verify budget, and report observed repair outcome.", False),
    "fish_start": ("economy", "[duration_seconds]", "Start an owner-authorized bounded fishing session with native bobber interaction.", False),
    "fish_status": ("economy", "", "Report active fishing session status, remaining duration, and cast/bobber counts.", False),
    "fish_cancel": ("economy", "", "Cancel active fishing session, restore combat weapon and preexisting strategies.", False),
    "bank": ("economy", "[action],[item],[count]", "Deposit or withdraw items from the bank.", False),
    "bank_deposit": ("economy", "item,[count]", "Deposit an item into the bank.", False),
    "bank_withdraw": ("economy", "item,[count]", "Withdraw an item from the bank.", False),
    "guild_bank": ("economy", "action,item,[count],[tab]", "Deposit or withdraw items from guild bank.", False),
    "mail": ("economy", "[take]", "Check and handle mail.", False),
    "mail_check": ("economy", "[take]", "Check mailbox and optionally take mail items/gold.", False),
    "mail_send": ("economy", "recipient,item|money,[count]", "Send an item or money to a recipient via mailbox.", False),
    "send_mail": ("economy", "item|money,[recipient],[count]", "Send one item or money to the master through a mailbox.", False),
    "craft": ("economy", "item,[count]", "Set a playerbot crafting request for a known recipe.", False),
    "craft_status": ("economy", "", "Report active crafting session status and remaining count.", False),
    "craft_cancel": ("economy", "", "Cancel active crafting session.", False),
    "auction_sell": ("economy", "item,price,[count]", "List an item on the auction house.", False),
    "equip": ("economy", "[item],[bag],[slot]", "Equip an item by name, id, or bag/slot.", False),
    "equip_item": ("economy", "[item],[bag],[slot]", "Equip an item from bags by name, id, or bag/slot.", False),
    "unequip": ("economy", "item|slot", "Unequip an item by name or equipment slot.", False),
    "equip_upgrades": ("economy", "", "Auto-equip upgrades found in bags.", False),
    "open_items": ("economy", "", "Open items in inventory that have loot (satchels, boxes).", False),
    "use_item": ("economy", "[item],[bag],[slot]", "Use an item from inventory.", False),
    "use_item_on": ("economy", "item,target", "Use an item on a target (e.g. gem on item).", False),
    "disenchant_item": ("economy", "[item],[bag],[slot]", "Disenchant an item from bags.", False),
    "destroy_item": ("economy", "[item],[bag],[slot],[count]", "Destroy an item from inventory.", False),
    "give_gold": ("economy", "gold,[silver],[copper]", "Give gold to the master.", False),
    "outfit": ("economy", "name,action,[item]", "Manage outfits (equip, replace, update, reset, add, remove).", False),
    "maintenance": ("economy", "", "Run full playerbots maintenance.", False),

    # ----------------------------------------------------------------- survival
    "food": ("survival", "", "Eat food to restore health.", False),
    "drink": ("survival", "", "Drink to restore mana.", False),
    "eat_drink": ("survival", "", "Sit and both eat and drink.", False),
    "rebuff": ("survival", "", "Request an out-of-combat buff top-off.", False),
    "tavern_rest": ("survival", "", "Living downtime: sit in inn or capital city and rest.", False),
    "campfire_cook": ("survival", "", "Living downtime: pitch campfire and rest in wilderness.", False),
    "healing_potion": ("survival", "", "Use a healing potion.", False),
    "mana_potion": ("survival", "", "Use a mana potion.", False),
    "healthstone": ("survival", "", "Use a healthstone.", False),
    "hearthstone": ("survival", "", "Use the hearthstone.", False),
    "revive": ("survival", "", "Recover the corpse / accept resurrection.", False),
    "release": ("survival", "", "Release the spirit after death.", False),

    # ------------------------------------------------------------------- social
    "emote": ("social", "emote", "Play a body-language emote.", False),
    "say": ("social", "text,[channel]", "Speak in game (gated by the speech fallback).", False),
    "greet": ("social", "", "Greet nearby players/bots.", False),
    "invite": ("social", "[name]", "Invite a nearby player to the group.", False),
    "leave_group": ("social", "", "Leave the current group.", False),
    "give_leader": ("social", "", "Pass group/raid leader to master.", False),
    "lfg": ("social", "[size]", "Join LFG queue or fill party/raid (size = 5|10|20|25|40).", False),
    "ready": ("social", "", "Answer a ready check.", False),
    "duel_start": ("social", "guid|name", "Challenge a player to a duel.", False),
    "duel_accept": ("social", "", "Accept a pending duel.", False),
    "duel_decline": ("social", "", "Decline a pending duel.", False),
    "attack_duel_opponent": ("social", "guid", "Fight the duel opponent.", False),
    "trade": ("social", "[guid|name|target]", "Initiate trade dialog with target or master.", False),
    "trade_start": ("social", "[guid|name|target]", "Initiate trade dialog with target or master.", False),
    "trade_accept": ("social", "", "Accept the current trade.", False),
    "trade_cancel": ("social", "", "Cancel the current trade.", False),
    "trade_set_item": ("social", "item,[slot],[count]", "Place an item into the active trade window.", False),
    "trade_clear_item": ("social", "[slot],[item]", "Remove an item from the active trade window.", False),
    "trade_set_gold": ("social", "gold|copper", "Set the gold offered in the active trade window.", False),
    "trade_item": ("social", "[item],[bag],[slot],[count]", "Trade an item to the owner.", False),
    "trade_link_items": ("social", "[category]", "Link inventory items in chat (consumable, potion, trade_goods, equipment, all).", False),
    "inspect": ("social", "[guid|name|target]", "Inspect target or master.", False),
    "target": ("social", "guid|name", "Set selection target by name or guid.", False),
    "pvp": ("social", "", "Toggle PvP flag through the native playerbot command surface.", False),
    "roll": ("social", "[item]", "Roll on pending loot or linked item.", False),

    # ---------------------------------------------------------------- autopilot
    "goto_service": ("autopilot", "service", "Walk to nearest repair/vendor/trainer/profession/inn/flightmaster/bank/auction.", False),
    "goto_npc": ("autopilot", "name", "Walk to named NPC across zones.", False),
    "goto_player": ("autopilot", "name", "Pathfind to player character.", False),
    "goto_zone": ("autopilot", "zone", "Walk/fly/ride to zone hub.", False),
    "goto_hunt": ("autopilot", "", "Hunt level-appropriate monsters.", False),
    "goto_mailbox": ("autopilot", "", "Walk to nearest mailbox.", False),
    "quest_do": ("autopilot", "quest_id,[reward]", "Walk to quest objective or turn in completed quest.", False),
    "ah_look": ("autopilot", "item", "Query auction house for item.", False),
    "ah_sell": ("autopilot", "item,price", "Sell item on auction house.", False),
    "ah_buy": ("autopilot", "item", "Buy item on auction house.", False),
    "disenchant": ("autopilot", "item", "Disenchant inventory item.", False),
    "open": ("autopilot", "guid", "Open gameobject or container.", False),
    "group_invite": ("autopilot", "player", "Invite player to group.", False),
    "group_accept": ("autopilot", "", "Accept pending group invite.", False),
    "group_decline": ("autopilot", "", "Decline pending group invite.", False),
    "group_share": ("autopilot", "", "Share current quest with party.", False),

    # --------------------------------------------------------------------- meta
    "playerbot_action": ("meta", "action,[param]", "Escape hatch: run ANY native mod-playerbots action (validated server side).", True),
    "playerbot_command": ("meta", "command", "Escape hatch: raw playerbot chat command (separator aware, denylist filtered).", True),
    "wait": ("meta", "seconds", "Pause the plan for N seconds.", False),
    # -------------------------------------------------------------- retinue_sync
    "follow_target": ("movement", "[player]", "Follow a specific group member, master, or clear with none.", False),
    "guard_set": ("movement", "[action]", "Set or reset the guard anchor position (set, reset, or ?).", False),
    "position_reset": ("movement", "", "Reset the stored guard position anchor.", False),
    "aoe_fear": ("combat", "[mode]", "Set or toggle AoE fear behavior (on, off, toggle).", False),
    "focus_heal": ("combat", "[mode]", "Set or toggle focus-heal-targets priority (on, off, toggle).", False),
    "max_dps": ("combat", "", "Switch bot into maximum DPS combat mode.", False),
    "combat_range": ("combat", "[yards],[type]", "Set or query combat/spell/heal/follow range.", False),
    "wait_attack_time": ("combat", "seconds", "Set wait-for-attack delay in seconds (0..99).", False),
    "pull_rti": ("combat", "", "Pull the configured RTI focus target.", False),
    "sap": ("combat", "", "Attempt Rogue Sap on CC or current target.", False),
    "rti": ("combat", "[mark]", "Set or query focus raid target icon (skull, cross, square, moon, triangle, diamond, circle, star, none).", False),
    "rti_cc": ("combat", "[mark]", "Set or query CC raid target icon (moon, square, diamond, star, none).", False),
    "attack_rti": ("combat", "", "Attack the configured RTI focus target.", False),
    "boost_target": ("combat", "[player]", "Assign, clear (none), or query boost spell targets.", False),
    "buff_target": ("combat", "[player]", "Assign, clear (none), or query assigned buff targets.", False),
    "revive_target": ("combat", "[player]", "Assign, clear (none), or query assigned revive targets.", False),
    "save_mana": ("strategy", "[level]", "Set mana conservation threshold (1..10, *, or ?).", False),
    "pet_stance": ("strategy", "stance", "Set active pet stance (aggressive, defensive, passive).", False),
    "pet_autocast": ("strategy", "spell", "Toggle autocast on a pet spell.", False),
    "clean_quest_log": ("quest", "", "Clean grey, failed, or banned quests from the quest log.", False),
    "buy_back": ("economy", "[item]", "Buy back recently sold items from a nearby vendor.", False),
    "autogear": ("economy", "", "Alias of equip_upgrades: auto-equip upgrades found in bags.", False),
    "buff": ("survival", "", "Apply consumable buffs in bags and refresh class buffs.", False),
    "cure": ("survival", "[mode]", "Cure debuffs on self/party or toggle cure strategy (on, off, toggle, now).", False),
    "dispel": ("survival", "[mode]", "Dispel debuffs on self/party or toggle cure strategy (on, off, toggle, now).", False),
    "potions": ("survival", "[mode]", "Set or toggle automatic potion usage reaction strategy (on, off, toggle).", False),
    "mimic_consumables": ("survival", "[mode]", "Set or toggle consumable mirroring strategy (on, off, toggle).", False),
    "set_home": ("survival", "", "Bind hearthstone home location at a nearby or selected innkeeper.", False),
    "self_res": ("survival", "", "Use class or item self-resurrection after death.", False),
    "corpse_run": ("survival", "", "Run back to corpse or accept resurrection after death.", False),
    "reset_ai": ("meta", "", "Reset playerbot AI state cleanly.", False),
    "reset_strats": ("meta", "", "Reset playerbot strategies to spec defaults.", False),
    "reset_values": ("meta", "", "Reset playerbot runtime values.", False),
    "reset_travel": ("meta", "", "Reset playerbot travel target.", False),
    "tell_attackers": ("meta", "", "Report current attackers targeting the bot.", False),
    "tell_target": ("meta", "", "Report details of the bot's current target.", False),
    "stats": ("meta", "", "Report bot character and resource stats.", False),
}

BOT_API_VERSION = 1

# Actions declared in catalog without a verified native C++ execution handler
UNSUPPORTED_ACTIONS = frozenset({
    "ah_look",
})


def is_supported(action_name: str) -> bool:
    """Return True if an action has a verified execution handler in the current version."""
    name = canonicalize(action_name)
    return name in CATALOG and name not in UNSUPPORTED_ACTIONS


OWNER_COMMAND_ACTIONS = {
    "grind", "grind_nearby", "hunt_start", "hunt_status", "hunt_cancel",
    "rebuff",
    "set_action_mode",
    "buy", "sell", "repair", "repair_errand", "sell_junk_preview", "sell_junk",
    "fish_start", "fish_status", "fish_cancel",
    "gather_start", "gather_status", "gather_cancel",
    "class_choice", "blessing_assign", "totem_preset", "dungeon_step", "raid_tactic",
    "bank", "bank_deposit", "bank_withdraw", "guild_bank",
    "mail", "mail_check", "mail_send", "send_mail",
    "craft", "craft_status", "craft_cancel",
    "auction_sell",
    "use_item", "equip_item", "equip", "unequip",
    "disenchant_item", "destroy_item", "trade_item", "give_gold", "outfit",
    "nearby_quests", "accept_quest", "accept_all_quests", "drop_quest", "trainer_learn", "talents",
    "invite", "leave_group", "give_leader", "lfg", "duel_start", "duel_accept", "duel_decline", "pvp",
    "trade", "trade_start", "trade_accept", "trade_cancel", "trade_set_item", "trade_clear_item",
    "trade_set_gold", "ah_look", "ah_sell", "ah_buy", "disenchant",
    "group_invite", "group_accept", "group_decline", "group_share",
    "pull", "pull_back", "end_pull", "engage", "spread", "spread_reset", "cc_mark",
    "focus_skull", "aoe", "auto_cc", "focus_fire", "kite",
    "ready", "release", "revive",
    "playerbot_action", "playerbot_command", "strategy",
}
OWNER_AUTHORITY_EVENT_TYPES = frozenset({"player_command", "trade_requested", "duel_requested"})

ACTION_QUEUE_AUTONOMOUS_ACTIONS = frozenset({
    "wait",
    "move_to",
    "move_hop",
    "follow",
    "stay",
    "stop",
    "come",
    "guard",
    "free",
    "flee",
    "formation",
    "stance",
    "attack",
    "attack_my_target",
    "stop_combat",
    "interrupt",
    "eat_drink",
    "food",
    "drink",
    "mount",
    "dismount",
    "emote",
    "open",
    "goto_service",
    "goto_npc",
    "goto_player",
    "goto_zone",
    "goto_hunt",
    "goto_mailbox",
    "quest_do",
    "loot_sweep",
})
ACTION_QUEUE_OWNER_IMMEDIATE_ACTIONS = frozenset({
    "rebuff",
    "focus_skull",
    "pull",
    "pull_back",
    "end_pull",
    "engage",
    "spread",
    "spread_reset",
    "cc_mark",
    "aoe",
    "auto_cc",
    "focus_fire",
    "kite",
    "ready",
    "release",
    "revive",
    "duel_accept",
    "duel_decline",
    "trade_accept",
    "trade_cancel",
    "trade_set_item",
    "trade_clear_item",
    "trade_set_gold",
    "group_invite",
    "group_accept",
    "group_decline",
    "group_share",
    "disenchant",
    "ah_sell",
    "ah_buy",
    "fish_start",
    "fish_status",
    "fish_cancel",
    "gather_start",
    "gather_status",
    "gather_cancel",
    "class_choice",
    "blessing_assign",
    "totem_preset",
    "dungeon_step",
    "raid_tactic",
    "repair_errand",
    "sell_junk_preview",
    "sell_junk",
    "nearby_quests",
    "accept_quest",
    "accept_all_quests",
    "craft",
    "craft_status",
    "craft_cancel",
    "bank",
    "bank_deposit",
    "bank_withdraw",
    "guild_bank",
    "mail",
    "mail_check",
    "mail_send",
    "send_mail",
    "auction_sell",
    "use_item",
    "equip_item",
    "equip",
    "unequip",
    "disenchant_item",
    "destroy_item",
    "trade_item",
})
ACTION_QUEUE_ALLOWED_ACTIONS = ACTION_QUEUE_AUTONOMOUS_ACTIONS | ACTION_QUEUE_OWNER_IMMEDIATE_ACTIONS

# Mirrors C++ AzerothFriendActionRegistry::QueuedCatalog() plus expanded queue actions
QUEUED_CATALOG: Dict[str, Dict[str, Any]] = {
    "wait": {
        "mode": "deferred",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"seconds": "uint32[0..300]"},
        "outcome_contract": "ok | start_failed | timeout | interrupted_*",
    },
    "move_to": {
        "mode": "deferred",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {
            "x": "finite[-64000..64000]",
            "y": "finite",
            "z": "finite",
            "range": "(0..50]",
            "map|map_id": "uint32==bot.map",
        },
        "outcome_contract": "ok | start_failed | step_failed | timeout | interrupted_*",
    },
    "move_hop": {
        "mode": "deferred",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {
            "nav_epoch": "uint32>0",
            "candidate_id": "string[1..32]",
        },
        "outcome_contract": "ok | start_failed | hop_expired | hop_stale_revision | hop_unknown_epoch | hop_unknown_candidate | hop_owner_mismatch | hop_map_mismatch | hop_penalized | hop_unreachable | hop_stalled | step_failed | timeout | interrupted_*",
    },
    "follow": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "stay": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "stop": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "come": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "guard": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "free": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "flee": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "formation": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"formation": "near|queue|chaos|circle|line|shield|arrow|melee|far|default|reset"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_invalid_params | step_failed",
    },
    "stance": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"stance": "near|tank|turnback|behind"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_invalid_params | step_failed",
    },
    "attack": {
        "mode": "deferred",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"guid": "[uint32>0]", "master_target": "[boolean]"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_precondition_no_target | step_failed",
    },
    "attack_my_target": {
        "mode": "deferred",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_precondition_no_target | step_failed",
    },
    "stop_combat": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | step_failed",
    },
    "interrupt": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"guid": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_no_target | rejected_precondition_not_casting | step_failed",
    },
    "focus_skull": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"guid": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_no_target | step_failed",
    },
    "pull": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"guid": "[uint32>0]", "seconds": "[uint32[0..60]]", "mode": "[ranged|body]"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_precondition_no_target | rejected_invalid_params | step_failed",
    },
    "pull_back": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"guid": "[uint32>0]", "seconds": "[uint32[0..60]]", "mode": "[ranged|body]"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_precondition_no_target | rejected_invalid_params | step_failed",
    },
    "end_pull": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | step_failed",
    },
    "engage": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | step_failed",
    },
    "spread": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"distance": "[number[2..25]]", "mode": "[step|on|off|stop|reset]"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_flying | rejected_invalid_params | step_failed",
    },
    "spread_reset": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "cc_mark": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"mark": "[star|circle|diamond|triangle|moon|square|cross|skull]"},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_group | rejected_invalid_params | step_failed",
    },
    "aoe": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"mode": "[on|off|toggle]"},
        "outcome_contract": "ok | rejected_invalid_params | step_failed",
    },
    "auto_cc": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"mode": "[on|off|toggle]"},
        "outcome_contract": "ok | rejected_invalid_params | step_failed",
    },
    "focus_fire": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"mode": "[on|off|toggle]"},
        "outcome_contract": "ok | rejected_invalid_params | step_failed",
    },
    "kite": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"mode": "[on|off|toggle]"},
        "outcome_contract": "ok | rejected_invalid_params | step_failed",
    },
    "eat_drink": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_combat | step_failed",
    },
    "food": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_combat | step_failed",
    },
    "drink": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_combat | step_failed",
    },
    "rebuff": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_dead | rejected_precondition_combat | rejected_precondition_flying | step_failed",
    },
    "ready": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_group | step_failed",
    },
    "release": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_alive | step_failed",
    },
    "revive": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_alive | step_failed",
    },
    "mount": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "dismount": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "emote": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"emote": "string"},
        "outcome_contract": "ok | step_failed",
    },
    "open": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"guid": "uint32>0"},
        "outcome_contract": "ok | step_failed",
    },
    "goto_service": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"service": "string"},
        "outcome_contract": "ok | step_failed",
    },
    "goto_npc": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"name": "string"},
        "outcome_contract": "ok | step_failed",
    },
    "goto_player": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"name": "string"},
        "outcome_contract": "ok | step_failed",
    },
    "goto_zone": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"zone": "string"},
        "outcome_contract": "ok | step_failed",
    },
    "goto_hunt": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "goto_mailbox": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "quest_do": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"quest_id": "uint32>0"},
        "outcome_contract": "ok | step_failed",
    },
    "duel_accept": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_duel | step_failed",
    },
    "duel_decline": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_duel | step_failed",
    },
    "trade_accept": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_trade | step_failed",
    },
    "trade_cancel": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_trade | step_failed",
    },
    "trade_set_item": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string", "count": "uint32>0"},
        "outcome_contract": "ok | rejected_precondition_trade | step_failed",
    },
    "trade_clear_item": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string", "slot": "uint32"},
        "outcome_contract": "ok | rejected_precondition_trade | step_failed",
    },
    "trade_set_gold": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"gold": "uint32", "copper": "uint32"},
        "outcome_contract": "ok | rejected_precondition_trade | step_failed",
    },
    "group_invite": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"player": "string"},
        "outcome_contract": "ok | step_failed",
    },
    "group_accept": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_group_invite | step_failed",
    },
    "group_decline": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | rejected_precondition_group_invite | step_failed",
    },
    "group_share": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"quest_id": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_group | step_failed",
    },
    "disenchant": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string"},
        "outcome_contract": "ok | rejected_precondition_combat | step_failed",
    },
    "ah_sell": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string", "price": "string"},
        "outcome_contract": "ok | rejected_precondition_combat | step_failed",
    },
    "ah_buy": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string", "price": "[string]"},
        "outcome_contract": "ok | rejected_precondition_combat | step_failed",
    },
    "fish_start": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"duration_seconds": "[uint32[15..300]]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_water | step_failed",
    },
    "fish_status": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "fish_cancel": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "gather_start": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"kind": "[all|herbalism|mining|skinning|lockpicking|loot]", "duration_seconds": "[uint32[15..300]]", "radius": "[float[10..80]]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | step_failed",
    },
    "gather_status": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "gather_cancel": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "loot_sweep": {
        "mode": "immediate",
        "allow_autonomous": True,
        "allow_owner_command": True,
        "params_contract": {"radius": "[float[5..60]]"},
        "outcome_contract": "ok | rejected_precondition_combat | step_failed",
    },
    "class_choice": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"kind": "aura|aspect|curse|poison_mh|poison_oh|sting|pet", "value": "string"},
        "outcome_contract": "ok | step_failed",
    },
    "blessing_assign": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"target": "string", "blessing": "might|wisdom|kings|salvation|sanctuary|light|auto"},
        "outcome_contract": "ok | rejected_not_in_group | step_failed",
    },
    "totem_preset": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"slot": "earth|fire|water|air|mode|drop", "value": "string"},
        "outcome_contract": "ok | rejected_not_in_group | step_failed",
    },
    "dungeon_step": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"strategy": "string"},
        "outcome_contract": "ok | rejected_not_in_group | step_failed",
    },
    "raid_tactic": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"tactic": "string"},
        "outcome_contract": "ok | rejected_not_in_group | step_failed",
    },
    "repair_errand": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"budget_copper": "[uint32]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_budget | step_failed",
    },
    "sell_junk_preview": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "sell_junk": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"token": "string"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_invalid_token | step_failed",
    },
    "nearby_quests": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"radius": "[float[5..60]]"},
        "outcome_contract": "ok | step_failed",
    },
    "accept_quest": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"id": "uint32>0"},
        "outcome_contract": "ok | step_failed",
    },
    "accept_all_quests": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "craft": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "craft_status": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "craft_cancel": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {},
        "outcome_contract": "ok | step_failed",
    },
    "bank": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"action": "[string]", "item": "[string]", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "bank_deposit": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "bank_withdraw": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "guild_bank": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"action": "string", "item": "string", "count": "[uint32>0]", "tab": "[uint32]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "mail": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"take": "[boolean]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "mail_check": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"take": "[boolean]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "mail_send": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"recipient": "string", "item": "[string]", "money": "[string]", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "send_mail": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "[string]", "money": "[string]", "recipient": "[string]", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "auction_sell": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "string", "price": "string", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "use_item": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "[string]", "bag": "[uint32]", "slot": "[uint32]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "equip_item": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "[string]", "bag": "[uint32]", "slot": "[uint32]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "equip": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "[string]", "bag": "[uint32]", "slot": "[uint32]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "unequip": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "[string]", "slot": "[string|uint32]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "disenchant_item": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "[string]", "bag": "[uint32]", "slot": "[uint32]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "destroy_item": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "[string]", "bag": "[uint32]", "slot": "[uint32]", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
    "trade_item": {
        "mode": "immediate",
        "allow_autonomous": False,
        "allow_owner_command": True,
        "params_contract": {"item": "[string]", "bag": "[uint32]", "slot": "[uint32]", "count": "[uint32>0]"},
        "outcome_contract": "ok | rejected_precondition_combat | rejected_precondition_dead | rejected_precondition_flying | step_failed",
    },
}



def queued_catalog_spec(action_name: str) -> Optional[Dict[str, Any]]:
    """Return the QueuedCatalog spec for `action_name`, or None."""
    return QUEUED_CATALOG.get(canonicalize(action_name))


def queued_execution_mode(action_name: str) -> str:
    """Return 'deferred', 'immediate', or 'none' matching C++ queue_execution_mode."""
    spec = queued_catalog_spec(action_name)
    return str(spec["mode"]) if spec else "none"


def is_queued_supported(action_name: str, authority: str = "autonomous") -> bool:
    """Mirror C++ AzerothFriendActionRegistry::IsQueuedSupported(name, authority)."""
    spec = queued_catalog_spec(action_name)
    if not spec or spec.get("mode") == "none":
        return False
    if authority == "autonomous":
        return bool(spec.get("allow_autonomous", False))
    if authority == "owner_command":
        return bool(spec.get("allow_owner_command", False))
    return False


def event_authority(event_type: str, source_guid: Any, master_guid: Any) -> str:
    """Derive authority from trusted event provenance, never model-authored data."""
    try:
        source = int(source_guid or 0)
        master = int(master_guid or 0)
    except (TypeError, ValueError):
        return "autonomous"
    if event_type in OWNER_AUTHORITY_EVENT_TYPES and master > 0 and source == master:
        return "owner_command"
    return "autonomous"


def required_authority(action_name: str) -> str:
    """Return the server-enforced authority tier for a canonical action."""
    return "owner_command" if canonicalize(action_name) in OWNER_COMMAND_ACTIONS else "autonomous"


def authority_allows(action_name: str, granted: str) -> bool:
    required = required_authority(action_name)
    return required == "autonomous" or granted in ("owner_command", "gm_manual")


def params_json_schema(action_name: str) -> Dict[str, Any]:
    """Build the bootstrap JSON schema mirrored by the C++ catalogue export.

    Runtime planning consumes the C++-exported schema. This generator keeps the
    offline/healthcheck catalogue typed without introducing a second hand-written
    schema for every action.
    """
    entry = CATALOG.get(canonicalize(action_name))
    params_dsl = entry[1] if entry else ""
    properties: Dict[str, Any] = {}
    required: List[str] = []
    alternative_requirements: List[Dict[str, Any]] = []
    integer_keys = {
        "id", "quest_id", "questid", "guid", "spellid", "spell_id", "count", "slot",
        "seconds", "radius", "size", "distance", "gold", "silver", "copper",
    }
    number_keys = {"x", "y", "z", "range"}
    boolean_keys = {"all", "all_junk", "master_target", "override"}
    array_keys = {"add", "remove"}
    for raw_token in params_dsl.split(",") if params_dsl else []:
        token = raw_token.strip()
        optional = token.startswith("[") and token.endswith("]")
        if optional:
            token = token[1:-1]
        choices = [part.strip() for part in token.split("|") if part.strip()]
        real_choices = choices
        for key in real_choices:
            if key in integer_keys:
                properties[key] = {"type": "integer", "minimum": 0}
            elif key in number_keys:
                properties[key] = {"type": "number"}
            elif key in boolean_keys:
                properties[key] = {"type": "boolean"}
            elif key in array_keys:
                properties[key] = {"type": "array", "items": {"type": "string"}}
            else:
                properties[key] = {"type": "string"}
        if not optional and len(real_choices) == 1:
            required.append(real_choices[0])
        elif not optional and len(real_choices) > 1:
            alternative_requirements.append({
                "anyOf": [{"required": [choice]} for choice in real_choices]
            })
    schema: Dict[str, Any] = {"type": "object", "properties": properties, "additionalProperties": False}
    if required:
        schema["required"] = required
    if alternative_requirements:
        schema["allOf"] = alternative_requirements
    return schema

# Semantic domain index mapping
# The model regularly tries to report goal progress as an action. Progress belongs in
# the planner's top-level `goal_update` object, never in the plan, so these pseudo
# actions are refused by name instead of being dispatched as unsupported native
# playerbots actions (which produced a steady stream of failed action rows).
PSEUDO_PLAYERBOT_ACTIONS = {
    "goal_update", "goal_update_continue", "goal_update_complete", "goal_update_blocked",
    "update_goal", "set_goal", "progress_update", "goal_progress",
}

COMMAND_INDEX: Dict[str, List[str]] = {
    "movement": [
        "move_to", "move_hop", "go_to", "follow", "stay", "stop", "come", "guard", "free", "formation",
        "mount", "dismount", "flee",
        "runaway", "grind", "grind_nearby", "hunt_start", "hunt_status", "hunt_cancel", "roam_nearby", "wander", "travel_to", "taxi", "summon", "disperse", "disperse_disable",
    ],
    "combat": [
        "attack", "attack_my_target", "stop_combat", "interrupt", "stance", "assist",
        "aoe", "auto_cc", "focus_fire", "kite", "pull", "pull_back", "end_pull",
        "engage", "spread", "spread_reset", "cc_mark", "focus_skull",
        "cc", "focus", "threat", "boost", "tank_face", "behind", "mark_rti",
        "pet_attack", "cast", "cast_on", "spell_exclude", "use_trinket", "racial", "raid_tactic",
    ],
    "strategy": [
        "strategy", "set_action_mode", "pet_summon", "soulstone",
        "class_choice", "blessing_assign", "totem_preset", "dungeon_step",
    ],
    "quest": [
        "talk_to", "interact", "use_object", "nearby_quests", "accept_quest", "accept_all_quests",
        "turn_in_quest", "choose_reward", "share_quest", "drop_quest", "quest_summary",
        "trainer", "trainer_learn", "talents",
    ],
    "rpg": [
        "rpg_status", "rpg_do_quest",
    ],
    "loot": [
        "loot", "loot_all", "loot_nearest", "gather", "gather_start", "gather_status", "gather_cancel", "loot_sweep",
        "open_loot", "loot_filter",
    ],
    "economy": [
        "sell", "sell_junk_preview", "sell_junk", "buy", "repair", "repair_errand",
        "fish_start", "fish_status", "fish_cancel",
    "gather_start", "gather_status", "gather_cancel",
    "class_choice", "blessing_assign", "totem_preset", "dungeon_step", "raid_tactic",
        "bank", "bank_deposit", "bank_withdraw", "guild_bank",
        "mail", "mail_check", "mail_send", "send_mail",
        "craft", "craft_status", "craft_cancel", "auction_sell",
        "equip", "equip_item", "unequip",
        "equip_upgrades", "open_items", "use_item", "use_item_on", "disenchant_item", "destroy_item",
        "give_gold", "outfit", "maintenance",
    ],
    "survival": [
        "food", "drink", "eat_drink", "rebuff", "tavern_rest", "campfire_cook", "healing_potion", "mana_potion", "healthstone",
        "hearthstone", "revive", "release",
    ],
    "social": [
        "emote", "say", "greet", "invite", "leave_group", "give_leader", "lfg", "ready",
        "duel_start", "duel_accept", "duel_decline", "attack_duel_opponent",
        "trade", "trade_start", "trade_accept", "trade_cancel",
        "trade_set_item", "trade_clear_item", "trade_set_gold", "trade_item", "trade_link_items",
        "inspect", "target", "pvp", "roll",
    ],
    "autopilot": [
        "goto_service", "goto_npc", "goto_player", "goto_zone", "goto_hunt", "goto_mailbox",
        "quest_do", "ah_look", "ah_sell", "ah_buy", "disenchant", "open",
        "group_invite", "group_accept", "group_decline", "group_share",
    ],
    "meta": [
        "playerbot_action", "playerbot_command", "wait",
    ],
}


# Frequency-weighted Slash Command Index (from docs/Slash commands.md)
# Ranked into 3 tiers by daily companion usage frequency for cognitive prioritization.
SLASH_COMMAND_INDEX: Dict[str, List[str]] = {
    "tier_1_daily_utility": [
        "trade", "trade_set_item", "trade_clear_item", "trade_set_gold", "trade_link_items",
        "follow", "attack", "assist", "duel_start", "inspect", "target", "say", "emote", "invite", "loot", "cast",
    ],
    "tier_2_tactical_group": [
        "dismount", "mount", "equip", "use_item", "roll", "ready", "give_leader", "leave_group", "pvp", "flee", "stay",
    ],
    "tier_3_economy_quests": [
        "repair", "buy", "sell", "bank", "guild_bank", "trainer_learn", "accept_quest", "turn_in_quest",
    ],
}

# Legacy / conversational / playerbot chat command aliases
ALIASES: Dict[str, str] = {
    # General shortcuts
    "duel": "duel_start",
    "challenge": "duel_start",
    "trade_with": "trade",
    "inspect_player": "inspect",
    "set_target": "target",
    "talk": "talk_to",
    "speak": "say",
    "go": "go_to",
    "goto": "go_to",
    "move": "move_to",
    "walk": "move_to",
    "flight": "taxi",
    "vendor": "sell",
    "rest": "eat_drink",
    "recover": "eat_drink",
    "looting": "loot",
    "loot_corpse": "loot",
    "attack_target": "attack",
    "kill": "attack",
    "engage": "attack",
    "do_attack_my_target": "attack_my_target",
    "do_attack": "attack_my_target",
    "hold": "stay",
    "dismiss": "stay",
    "target": "attack",
    "heal_self": "healing_potion",
    "drink_potion": "mana_potion",
    "leave": "leave_group",

    # Quest / RPG aliases
    "quest": "accept_all_quests",
    "quests": "quest_summary",
    "quests_all": "quest_summary",
    "quest_accept": "accept_quest",
    "quest_turn_in": "turn_in_quest",
    "quest_turnin": "turn_in_quest",
    "r": "choose_reward",
    "reward": "choose_reward",
    "rpg_status_do_quest": "rpg_do_quest",

    # Loot & Inventory aliases
    "ll": "loot_filter",
    "lootfilter": "loot_filter",
    "open_item": "open_items",
    "open_satchel": "open_items",
    "u": "use_item",
    "use": "use_item",
    "ue": "unequip",
    "destroy": "destroy_item",
    "gold": "give_gold",
    "gb": "guild_bank",
    "sendmail": "send_mail",

    # Combat & Strategy aliases
    "pullback": "pull_back",
    "markrti": "mark_rti",
    "ss": "spell_exclude",
    "learn": "trainer_learn",
    "pet": "pet_summon",

    # Party / Movement aliases
    "disperse_set": "disperse",

    # Category-prefixed aliases emitted by LLM (MAF-004)
    "trade_put_item": "trade_set_item",
    "trade_add_item": "trade_set_item",
    "trade_remove_item": "trade_clear_item",
    "trade_gold": "trade_set_gold",
    "trade_set_money": "trade_set_gold",
    "trade_money": "trade_set_gold",
    "link_items": "trade_link_items",
    "link_inventory": "trade_link_items",
    "social_trade_set_item": "trade_set_item",
    "social_trade_clear_item": "trade_clear_item",
    "social_trade_set_gold": "trade_set_gold",
    "social_trade_link_items": "trade_link_items",
    "social_trade_accept": "trade_accept",
    "social_trade_cancel": "trade_cancel",
    "social_duel_accept": "duel_accept",
    "social_duel_decline": "duel_decline",
    "social_duel_refuse": "duel_decline",
    "social_duel_start": "duel_start",
    "social_emote": "emote",
    "social_say": "say",
    "social_greet": "greet",
    "social_invite": "invite",
    "social_leave_group": "leave_group",
    "social_give_leader": "give_leader",
    "social_lfg": "lfg",
    "social_ready": "ready",
    "social_roll": "roll",
    "combat_attack": "attack",
    "combat_attack_my_target": "attack_my_target",
    "combat_assist": "assist",
    "combat_aoe": "aoe",
    "combat_pull": "pull",
    "combat_pull_back": "pull_back",
    "combat_mark_rti": "mark_rti",
    "combat_behind": "behind",
    "combat_tank_face": "tank_face",
    "combat_focus": "focus",
    "combat_threat": "threat",
    "combat_boost": "boost",
    "combat_cc": "cc",
    "combat_cast": "cast",
    "combat_cast_on": "cast_on",
    "combat_spell_exclude": "spell_exclude",
    "combat_pet_attack": "pet_attack",
    "strategy_strategy": "strategy",
    "strategy_pet_summon": "pet_summon",
    "strategy_soulstone": "soulstone",
    "movement_move_to": "move_to",
    "movement_go_to": "go_to",
    "movement_follow": "follow",
    "movement_stay": "stay",
    "movement_stop": "stay",
    "movement_mount": "mount",
    "movement_dismount": "dismount",
    "movement_flee": "flee",
    "movement_runaway": "runaway",
    "movement_grind": "grind",
    "movement_wander": "wander",
    "movement_travel_to": "travel_to",
    "movement_summon": "summon",
    "movement_disperse": "disperse",
    "movement_disperse_disable": "disperse_disable",
    "quest_talk_to": "talk_to",
    "quest_interact": "interact",
    "quest_use_object": "use_object",
    "quest_accept_quest": "accept_quest",
    "quest_accept_all_quests": "accept_all_quests",
    "quest_turn_in_quest": "turn_in_quest",
    "quest_choose_reward": "choose_reward",
    "quest_share_quest": "share_quest",
    "quest_drop_quest": "drop_quest",
    "quest_quest_summary": "quest_summary",
    "quest_trainer": "trainer",
    "quest_trainer_learn": "trainer_learn",
    "quest_talents": "talents",
    "rpg_rpg_status": "rpg_status",
    "rpg_rpg_do_quest": "rpg_do_quest",
    "loot_loot": "loot",
    "loot_loot_all": "loot_all",
    "loot_loot_nearest": "loot_nearest",
    "loot_gather": "gather",
    "loot_open_loot": "open_loot",
    "loot_loot_filter": "loot_filter",
    "economy_sell": "sell",
    "economy_buy": "buy",
    "economy_repair": "repair",
    "economy_bank": "bank",
    "economy_guild_bank": "guild_bank",
    "economy_mail": "mail",
    "economy_equip": "equip",
    "economy_unequip": "unequip",
    "economy_equip_upgrades": "equip_upgrades",
    "economy_open_items": "open_items",
    "economy_use_item": "use_item",
    "economy_use_item_on": "use_item_on",
    "economy_destroy_item": "destroy_item",
    "economy_give_gold": "give_gold",
    "economy_outfit": "outfit",
    "economy_maintenance": "maintenance",
    "survival_food": "food",
    "survival_drink": "drink",
    "survival_eat_drink": "eat_drink",
    "survival_healing_potion": "healing_potion",
    "survival_mana_potion": "mana_potion",
    "survival_healthstone": "healthstone",
    "survival_hearthstone": "hearthstone",
    "survival_revive": "revive",
    "survival_release": "release",
}

VALID_EMOTES = {
    "wave", "nod", "no", "point", "cheer", "bow", "salute", "sit", "laugh", "cower",
    "stealth", "dance", "kneel", "clap", "shy", "cry", "hello", "thank", "wait",
    "charge", "roar", "flex", "shrug", "talk", "question", "exclamation",
}


def canonicalize(action_name: str) -> str:
    """Resolve aliases and normalise an action name."""
    name = (action_name or "").strip().lower().replace(" ", "_")
    if name in CATALOG:
        return name
    if name in ALIASES:
        return ALIASES[name]
    # Strip known category prefixes if present (e.g. "social_trade_accept" -> "trade_accept")
    for cat in ("social_", "combat_", "strategy_", "movement_", "quest_", "rpg_", "loot_", "economy_", "survival_", "meta_"):
        if name.startswith(cat):
            trimmed = name[len(cat):]
            if trimmed in CATALOG:
                return trimmed
            if trimmed in ALIASES:
                return ALIASES[trimmed]
    return name


def is_valid(action_name: str) -> bool:
    return canonicalize(action_name) in CATALOG


def is_passthrough(action_name: str) -> bool:
    entry = CATALOG.get(canonicalize(action_name))
    return bool(entry and entry[3])


def get_domain_actions(category: str) -> List[str]:
    return COMMAND_INDEX.get(category.lower(), [])


def _as_float(value: Any) -> Optional[float]:
    try:
        return float(value)
    except (TypeError, ValueError):
        return None


def _as_int(value: Any) -> Optional[int]:
    try:
        return int(value)
    except (TypeError, ValueError):
        return None


def _as_finite_float(value: Any) -> Optional[float]:
    if isinstance(value, bool):
        return None
    try:
        parsed = float(value)
    except (TypeError, ValueError):
        return None
    return parsed if math.isfinite(parsed) else None


def _as_strict_int(value: Any) -> Optional[int]:
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value
    if isinstance(value, str) and value.strip().lstrip("+-").isdigit():
        try:
            return int(value.strip())
        except ValueError:
            return None
    return None


VALID_FORMATIONS = frozenset({
    "near", "queue", "chaos", "circle", "line", "shield", "arrow", "melee", "far", "default", "reset",
})
VALID_STANCES = frozenset({"near", "tank", "turnback", "behind"})
VALID_TOGGLE_MODES = frozenset({"on", "off", "toggle"})
VALID_PULL_MODES = frozenset({"ranged", "body"})


def validate_step(step: Dict[str, Any], action_queue_enabled: bool = False) -> Tuple[Optional[Dict[str, Any]], Optional[str]]:
    """Return (normalised_step, error). Never throws."""
    if not isinstance(step, dict):
        return None, "step is not an object"

    name = canonicalize(str(step.get("action", "")))
    if name not in CATALOG:
        return None, f"unknown action '{step.get('action')}'"
    if action_queue_enabled and name not in ACTION_QUEUE_ALLOWED_ACTIONS:
        return None, f"action_queue_unsupported:{name}"

    raw_params = step.get("params")
    params: Dict[str, Any] = dict(raw_params) if isinstance(raw_params, dict) else {}
    if not isinstance(raw_params, dict) and raw_params not in (None, "", []):
        return None, f"params for '{name}' must be an object"

    params.pop("reason", None)

    def require_number(key: str):
        value = _as_float(params.get(key))
        if value is None:
            return None
        params[key] = value
        return value

    def require_int(key: str):
        value = _as_int(params.get(key))
        if value is None or value <= 0:
            return None
        params[key] = value
        return value

    # ------------------------------------------------------------------ Movement
    if name == "move_to":
        if action_queue_enabled:
            allowed_keys = {"x", "y", "z", "range", "map", "map_id"}
            extra_keys = set(params) - allowed_keys
            if extra_keys:
                return None, f"move_to has unsupported params: {sorted(extra_keys)}"
            x = _as_finite_float(params.get("x"))
            y = _as_finite_float(params.get("y"))
            z = _as_finite_float(params.get("z"))
            if x is None or y is None or z is None:
                return None, "move_to requires finite numeric x, y and z"
            if abs(x) > 64000.0 or abs(y) > 64000.0 or abs(z) > 64000.0:
                return None, "move_to coordinates exceed world bounds ([-64000, 64000])"
            params["x"], params["y"], params["z"] = x, y, z
            if params.get("range") is not None:
                rng = _as_finite_float(params.get("range"))
                if rng is None or rng <= 0.0 or rng > 50.0:
                    return None, "move_to range must be within (0, 50]"
                params["range"] = rng
            for map_key in ("map", "map_id"):
                if params.get(map_key) is not None:
                    map_val = _as_strict_int(params.get(map_key))
                    if map_val is None or map_val < 0 or map_val > 4294967295:
                        return None, f"move_to {map_key} must be an unsigned integer"
                    params[map_key] = map_val
        else:
            x, y, z = require_number("x"), require_number("y"), require_number("z")
            if x is None or y is None or z is None:
                return None, "move_to requires numeric x, y and z"
            if params.get("range") is not None:
                params["range"] = _as_float(params.get("range")) or 2.0

    elif name == "move_hop":
        extra_keys = set(params) - {"nav_epoch", "candidate_id"}
        if extra_keys:
            return None, f"move_hop has unsupported params: {sorted(extra_keys)}"
        raw_epoch = params.get("nav_epoch")
        if isinstance(raw_epoch, bool) or not isinstance(raw_epoch, int) or raw_epoch <= 0 or raw_epoch > 4294967295:
            return None, "move_hop requires positive uint32 nav_epoch"
        nav_epoch = raw_epoch
        raw_cid = params.get("candidate_id")
        if not isinstance(raw_cid, str):
            return None, "move_hop requires string candidate_id"
        cid = raw_cid.strip()
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,32}", cid):
            return None, "move_hop candidate_id must match [A-Za-z0-9_-]{1,32}"
        params["nav_epoch"] = nav_epoch
        params["candidate_id"] = cid

    elif name in ("go_to", "interact", "use_object", "talk_to"):
        guid = require_int("guid")
        target_name = str(params.get("name", "")).strip()
        if guid is None and not target_name:
            return None, f"{name} requires a guid or name from the surroundings list"
        if guid is not None:
            params["guid"] = guid
        if target_name:
            params["name"] = target_name
        if params.get("range") is not None:
            params["range"] = _as_float(params.get("range")) or 3.0

    elif name in ("travel_to", "taxi"):
        destination = str(params.get("destination", params.get("param", ""))).strip()
        if not destination:
            return None, f"{name} requires a destination"
        params["destination"] = destination

    elif name == "disperse":
        dist = _as_int(params.get("distance", params.get("x", 10))) or 10
        params["distance"] = max(1, min(100, dist))

    elif name in ("grind_nearby", "roam_nearby", "wander"):
        r = _as_float(params.get("radius", params.get("distance")))
        if r is not None:
            params["radius"] = max(10.0, min(100.0, r))
        else:
            params["radius"] = 60.0

    # -------------------------------------------------------------------- Combat
    elif name == "formation":
        if action_queue_enabled:
            extra_keys = set(params) - {"formation"}
            if extra_keys:
                return None, f"formation has unsupported params: {sorted(extra_keys)}"
        raw_form = params.get("formation")
        form = raw_form.strip().lower() if isinstance(raw_form, str) else ""
        if form not in VALID_FORMATIONS:
            return None, f"formation must be one of {sorted(VALID_FORMATIONS)}"
        params["formation"] = form

    elif name == "stance":
        if action_queue_enabled:
            extra_keys = set(params) - {"stance"}
            if extra_keys:
                return None, f"stance has unsupported params: {sorted(extra_keys)}"
        raw_stance = params.get("stance")
        stance = raw_stance.strip().lower() if isinstance(raw_stance, str) else ""
        if stance not in VALID_STANCES:
            return None, f"stance must be one of {sorted(VALID_STANCES)}"
        params["stance"] = stance

    elif name == "attack":
        if action_queue_enabled:
            extra_keys = set(params) - {"guid", "master_target"}
            if extra_keys:
                return None, f"attack has unsupported params: {sorted(extra_keys)}"
            has_guid = False
            if "guid" in params and params["guid"] is not None:
                guid = _as_strict_int(params.get("guid"))
                if guid is None or guid <= 0:
                    return None, "attack guid must be a positive integer"
                params["guid"] = guid
                has_guid = True
            has_mt = False
            if "master_target" in params and params["master_target"] is not None:
                if not isinstance(params["master_target"], bool):
                    return None, "attack master_target must be a boolean"
                has_mt = params["master_target"]
            if not has_guid and not has_mt:
                return None, "attack requires positive guid or master_target=true"
        else:
            guid = require_int("guid")
            target_name = str(params.get("name", "")).strip()
            if guid is not None:
                params["guid"] = guid
            if target_name:
                params["name"] = target_name
            if guid is None and not target_name:
                params["master_target"] = True

    elif name == "attack_my_target":
        if action_queue_enabled:
            if params:
                return None, f"attack_my_target does not accept params: {sorted(params)}"
        else:
            params["master_target"] = True
            params["override"] = True

    elif name in ("interrupt", "focus_skull"):
        if action_queue_enabled:
            extra_keys = set(params) - {"guid"}
            if extra_keys:
                return None, f"{name} has unsupported params: {sorted(extra_keys)}"
            if "guid" in params and params["guid"] is not None:
                guid = _as_strict_int(params.get("guid"))
                if guid is None or guid <= 0:
                    return None, f"{name} guid must be a positive integer"
                params["guid"] = guid
        else:
            guid = require_int("guid")
            if guid is not None:
                params["guid"] = guid

    elif name in ("pull", "pull_back"):
        if action_queue_enabled:
            extra_keys = set(params) - {"guid", "seconds", "mode"}
            if extra_keys:
                return None, f"{name} has unsupported params: {sorted(extra_keys)}"
            if "guid" in params and params["guid"] is not None:
                guid = _as_strict_int(params.get("guid"))
                if guid is None or guid <= 0:
                    return None, f"{name} guid must be a positive integer"
                params["guid"] = guid
            if "seconds" in params and params["seconds"] is not None:
                sec = _as_strict_int(params.get("seconds"))
                if sec is None or sec < 0 or sec > 60:
                    return None, f"{name} seconds must be an integer in [0, 60]"
                params["seconds"] = sec
            if "mode" in params and params["mode"] is not None:
                raw_mode = params.get("mode")
                mode = raw_mode.strip().lower() if isinstance(raw_mode, str) else ""
                if mode not in VALID_PULL_MODES:
                    return None, f"{name} mode must be one of {sorted(VALID_PULL_MODES)}"
                params["mode"] = mode

    elif name in ("aoe", "auto_cc", "focus_fire", "kite"):
        if action_queue_enabled:
            extra_keys = set(params) - {"mode"}
            if extra_keys:
                return None, f"{name} has unsupported params: {sorted(extra_keys)}"
            if "mode" in params and params["mode"] is not None:
                raw_mode = params.get("mode")
                mode = raw_mode.strip().lower() if isinstance(raw_mode, str) else ""
                if mode not in VALID_TOGGLE_MODES:
                    return None, f"{name} mode must be one of {sorted(VALID_TOGGLE_MODES)}"
                params["mode"] = mode

    elif name == "cast":
        spell_id = require_int("spellid") or require_int("spell_id")
        spell_name = str(params.get("spell", params.get("name", ""))).strip()
        params.setdefault('spell_reference', spell_name or spell_id)
        if spell_id is None and not spell_name:
            return None, "cast requires a spellid or spell name"

        try:
            from friend_spells import SpellDatabaseResolver
            resolver = SpellDatabaseResolver.get_instance()
            if spell_id is None and spell_name:
                resolved = resolver.resolve(spell_name)
                if resolved:
                    spell_id = resolved.get("spell_id")
                    spell_name = resolved.get("name") or spell_name
            elif spell_id is not None and not spell_name:
                resolved = resolver.resolve(spell_id)
                if resolved:
                    spell_name = resolved.get("name", "")
        except Exception:
            pass

        if spell_id is not None:
            params["spellid"] = spell_id
        if spell_name:
            params["spell"] = spell_name
        guid = require_int("guid")
        if guid is not None:
            params["guid"] = guid

    elif name == "cast_on":
        spell = str(params.get("spell", params.get("spell_name", ""))).strip()
        params.setdefault('spell_reference', spell)
        target = str(params.get("target", params.get("player", ""))).strip()
        if not spell or not target:
            return None, "cast_on requires both spell and target"
        try:
            from friend_spells import SpellDatabaseResolver
            resolved = SpellDatabaseResolver.get_instance().resolve(spell)
            if resolved:
                params["spellid"] = resolved.get("spell_id")
                params["spell"] = resolved.get("name") or spell
            else:
                params["spell"] = spell
        except Exception:
            params["spell"] = spell
        params["target"] = target

    elif name == "spell_exclude":
        action = str(params.get("action", "add")).strip().lower()
        params["action"] = action if action in ("add", "remove", "reset") else "add"
        if params["action"] in ("add", "remove"):
            spell_id = require_int("spellid") or require_int("spell_id") or require_int("id")
            spell_name = str(params.get("spell", params.get("name", ""))).strip()
            clean_lookup = re.sub(r"^(?:ss\s*)?[\+\-]\s*", "", spell_name, flags=re.IGNORECASE).strip()
            if spell_id is None and clean_lookup:
                try:
                    from friend_spells import SpellDatabaseResolver
                    resolved = SpellDatabaseResolver.get_instance().resolve(clean_lookup)
                    if resolved:
                        spell_id = resolved.get("spell_id")
                        params["spell"] = resolved.get("name") or clean_lookup
                except Exception:
                    pass
            if spell_id is not None:
                params["spellid"] = spell_id
            else:
                return None, "spell_exclude add/remove requires a valid spell id or resolvable spell name"

    # ------------------------------------------------------------------ Strategy
    elif name == "strategy":
        spec = str(params.get("spec", "")).strip()
        adds = params.get("add") or []
        removes = params.get("remove") or []
        if not spec and not adds and not removes:
            return None, "strategy requires spec, add or remove"
        if isinstance(adds, str):
            adds = [adds]
        if isinstance(removes, str):
            removes = [removes]
        params["add"] = [str(a) for a in adds]
        params["remove"] = [str(r) for r in removes]
        if spec:
            params["spec"] = spec
        if str(params.get("state", "")).lower() == "combat":
            params["state"] = "combat"
        else:
            params.pop("state", None)

    elif name == "pet_summon":
        pet = str(params.get("pet", params.get("name", ""))).strip().lower()
        if not pet:
            return None, "pet_summon requires pet name (imp, voidwalker, succubus, felhunter, felguard)"
        params["pet"] = pet

    elif name == "soulstone":
        target = str(params.get("target", "master")).strip().lower()
        params["target"] = target if target in ("master", "self", "tank", "healer") else "master"

    elif name == "set_action_mode":
        mode = str(params.get("mode", "")).strip().lower()
        if mode == "grind": mode = "combat"
        elif mode == "follow": mode = "travel"
        elif mode in ("stay", "rest"): mode = "idle"
        elif mode == "rpg": mode = "social"
        elif mode == "auto": mode = "automatic"
        if mode not in ("combat", "travel", "idle", "social", "automatic"):
            return None, f"set_action_mode requires combat, travel, idle, social, or automatic, got '{mode}'"
        params["mode"] = mode

    # -------------------------------------------------------------- Quests & RPG
    elif name == "nearby_quests":
        if action_queue_enabled:
            extra_keys = set(params) - {"radius"}
            if extra_keys:
                return None, f"nearby_quests has unsupported params: {sorted(extra_keys)}"
        cleaned_nearby: dict[str, Any] = {}
        if "radius" in params:
            r = _as_float(params.get("radius"))
            if r is None or not math.isfinite(r) or r < 5.0 or r > 60.0:
                return None, "nearby_quests radius must be in 5..60"
            cleaned_nearby["radius"] = r
        params = cleaned_nearby

    elif name in ("accept_quest", "turn_in_quest", "share_quest", "drop_quest", "rpg_do_quest"):
        if action_queue_enabled and name == "accept_quest":
            extra_keys = set(params) - {"id", "quest_id", "questid"}
            if extra_keys:
                return None, f"accept_quest has unsupported params: {sorted(extra_keys)}"
        quest_id = require_int("id") or require_int("quest_id") or require_int("questid")
        if quest_id is None:
            return None, f"{name} requires a numeric quest id"
        params = {"id": quest_id} if (action_queue_enabled and name == "accept_quest") else dict(params, id=quest_id)

    elif name == "choose_reward":
        item = str(params.get("item", params.get("reward", ""))).strip()
        if not item:
            return None, "choose_reward requires item link or item name"
        params["item"] = item

    elif name == "rpg_status":
        state = str(params.get("state", params.get("status", "idle"))).strip().lower()
        params["state"] = state
        q_id = require_int("id") or require_int("quest_id")
        if q_id is not None:
            params["id"] = q_id

    # ---------------------------------------------------------- Loot & Gathering
    elif name == "loot_nearest":
        if params.get("radius") is not None:
            params["radius"] = _as_float(params.get("radius")) or 20.0

    elif name == "loot_filter":
        filt = str(params.get("filter", params.get("mode", "all"))).strip().lower()
        params["filter"] = filt
        item = str(params.get("item", "")).strip()
        if item:
            params["item"] = item

    # ------------------------------------------------------------ Economy & Gear
    elif name == "buy":
        item = str(params.get("item", "")).strip()
        if not item:
            return None, "buy requires an item"
        params["item"] = item
        params["count"] = _as_int(params.get("count")) or 1

    elif name == "sell":
        item = str(params.get("item", "")).strip()
        if item:
            params["item"] = item
        else:
            params["all_junk"] = True

    elif name in ("equip", "equip_item", "use_item", "disenchant_item", "destroy_item", "trade_item"):
        item = str(params.get("item", params.get("name", ""))).strip()
        bag = _as_int(params.get("bag"))
        slot = _as_int(params.get("slot"))
        if not item and (bag is None or slot is None):
            return None, f"{name} requires an item or bag+slot"
        if item:
            params["item"] = item
        if bag is not None:
            params["bag"] = max(0, bag)
        if slot is not None:
            params["slot"] = max(0, slot)
        if name in ("destroy_item", "trade_item") and params.get("count") is not None:
            params["count"] = max(1, _as_int(params.get("count")) or 1)

    elif name == "unequip":
        item = str(params.get("item", params.get("name", ""))).strip()
        slot_val = params.get("slot")
        if not item and slot_val is None:
            return None, "unequip requires an item or slot"
        if item:
            params["item"] = item
        if slot_val is not None:
            params["slot"] = slot_val

    elif name == "use_item_on":
        item = str(params.get("item", "")).strip()
        target = str(params.get("target", "")).strip()
        if not item or not target:
            return None, "use_item_on requires both item and target"
        params["item"] = item
        params["target"] = target

    elif name == "give_gold":
        gold = _as_int(params.get("gold", 0)) or 0
        silver = _as_int(params.get("silver", 0)) or 0
        copper = _as_int(params.get("copper", 0)) or 0
        if gold <= 0 and silver <= 0 and copper <= 0:
            gold = 1
        params["gold"] = gold
        params["silver"] = silver
        params["copper"] = copper

    elif name == "guild_bank":
        action = str(params.get("action", "deposit")).strip().lower()
        item = str(params.get("item", "")).strip()
        if not item:
            return None, "guild_bank requires an item"
        params["action"] = action
        params["item"] = item
        if params.get("count") is not None:
            params["count"] = max(1, _as_int(params.get("count")) or 1)
        if params.get("tab") is not None:
            params["tab"] = max(0, _as_int(params.get("tab")) or 0)

    elif name in ("bank_deposit", "bank_withdraw"):
        item = str(params.get("item", params.get("name", ""))).strip()
        if not item:
            return None, f"{name} requires an item"
        params["item"] = item
        if params.get("count") is not None:
            params["count"] = max(1, _as_int(params.get("count")) or 1)

    elif name in ("mail", "mail_check"):
        if "take" in params:
            params["take"] = bool(params["take"])

    elif name == "auction_sell":
        item = str(params.get("item", params.get("name", ""))).strip()
        price = params.get("price")
        price_str = str(price).strip() if price is not None and not isinstance(price, bool) else ""
        if not item or not price_str:
            return None, "auction_sell requires item and price"
        params["item"] = item
        params["price"] = price_str
        if params.get("count") is not None:
            params["count"] = max(1, _as_int(params.get("count")) or 1)

    elif name == "outfit":
        outfit_name = str(params.get("name", "")).strip()
        action = str(params.get("action", "equip")).strip().lower()
        if not outfit_name and action not in ("list", "help", "?"):
            return None, "outfit requires outfit name"
        params["name"] = outfit_name
        params["action"] = action
        item = str(params.get("item", "")).strip()
        if item:
            params["item"] = item

    elif name in ("send_mail", "mail_send"):
        recipient = str(params.get("recipient", "")).strip()
        item = str(params.get("item", "")).strip()
        money = str(params.get("money", "")).strip()
        if name == "mail_send" and not recipient:
            return None, "mail_send requires a recipient"
        if not item and not money:
            return None, f"{name} requires one item or a money amount"
        if recipient:
            params["recipient"] = recipient
        if item:
            params["item"] = item
            params.pop("money", None)
        else:
            params["money"] = money
        if params.get("count") is not None:
            params["count"] = max(1, _as_int(params.get("count")) or 1)

    elif name == "craft":
        item = str(params.get("item", params.get("id", ""))).strip()
        if not item:
            return None, "craft requires an item id or item link"
        params["item"] = item
        if params.get("count") is not None:
            params["count"] = max(1, _as_int(params.get("count")) or 1)

    elif name == "fish_start":
        extra = set(params.keys()) - {"duration_seconds"}
        if extra:
            return None, f"fish_start has unsupported params: {sorted(extra)}"
        if "duration_seconds" in params:
            dur = _as_int(params.get("duration_seconds"))
            if dur is None or dur < 15 or dur > 300:
                return None, "fish_start duration_seconds must be in 15..300"
            params = {"duration_seconds": dur}
        else:
            params = {}

    elif name == "gather_start":
        extra = set(params.keys()) - {"kind", "duration_seconds", "radius"}
        if extra:
            return None, f"gather_start has unsupported params: {sorted(extra)}"
        out_p: Dict[str, Any] = {}
        if "kind" in params and params["kind"] is not None:
            k = str(params["kind"]).strip().lower()
            if k not in ("all", "herb", "herbalism", "mine", "mining", "ore", "skin", "skinning", "lock", "lockpicking", "chest", "loot", "corpse", "corpses"):
                return None, "gather_start kind is invalid"
            out_p["kind"] = k
        if "duration_seconds" in params and params["duration_seconds"] is not None:
            dur = _as_int(params.get("duration_seconds"))
            if dur is None or dur < 15 or dur > 300:
                return None, "gather_start duration_seconds must be in 15..300"
            out_p["duration_seconds"] = dur
        if "radius" in params and params["radius"] is not None:
            rad = _as_float(params.get("radius"))
            if rad is None or rad < 10.0 or rad > 80.0:
                return None, "gather_start radius must be in 10..80"
            out_p["radius"] = rad
        params = out_p

    elif name == "loot_sweep":
        extra = set(params.keys()) - {"radius"}
        if extra:
            return None, f"loot_sweep has unsupported params: {sorted(extra)}"
        if "radius" in params and params["radius"] is not None:
            rad = _as_float(params.get("radius"))
            if rad is None or rad < 5.0 or rad > 60.0:
                return None, "loot_sweep radius must be in 5..60"
            params = {"radius": rad}
        else:
            params = {}

    elif name == "class_choice":
        extra = set(params.keys()) - {"kind", "value"}
        if extra:
            return None, f"class_choice has unsupported params: {sorted(extra)}"
        kind = str(params.get("kind", "")).strip().lower()
        val = str(params.get("value", "")).strip().lower()
        if kind not in ("aura", "aspect", "curse", "poison_mh", "poison_oh", "sting", "pet") or not val:
            return None, "class_choice requires valid kind and value"
        params = {"kind": kind, "value": val}

    elif name == "blessing_assign":
        extra = set(params.keys()) - {"target", "blessing"}
        if extra:
            return None, f"blessing_assign has unsupported params: {sorted(extra)}"
        tgt = str(params.get("target", "")).strip().lower()
        bls = str(params.get("blessing", "")).strip().lower()
        if not tgt or bls not in ("might", "wisdom", "kings", "salvation", "sanctuary", "light", "auto"):
            return None, "blessing_assign requires target and valid blessing"
        params = {"target": tgt, "blessing": bls}

    elif name == "totem_preset":
        extra = set(params.keys()) - {"slot", "value"}
        if extra:
            return None, f"totem_preset has unsupported params: {sorted(extra)}"
        slot = str(params.get("slot", "")).strip().lower()
        val = str(params.get("value", "")).strip().lower()
        if slot not in ("earth", "fire", "water", "air", "mode", "drop") or (slot != "drop" and not val):
            return None, "totem_preset requires valid slot and value"
        params = {"slot": slot, "value": val}

    elif name == "dungeon_step":
        extra = set(params.keys()) - {"strategy"}
        if extra:
            return None, f"dungeon_step has unsupported params: {sorted(extra)}"
        strat = str(params.get("strategy", "")).strip().lower()
        if not strat:
            return None, "dungeon_step requires strategy"
        params = {"strategy": strat}

    elif name == "raid_tactic":
        extra = set(params.keys()) - {"tactic"}
        if extra:
            return None, f"raid_tactic has unsupported params: {sorted(extra)}"
        tactic = str(params.get("tactic", "")).strip().lower()
        if not tactic:
            return None, "raid_tactic requires tactic"
        params = {"tactic": tactic}

    elif name == "repair_errand":
        extra = set(params.keys()) - {"budget_copper"}
        if extra:
            return None, f"repair_errand has unsupported params: {sorted(extra)}"
        if "budget_copper" in params:
            budget = _as_int(params.get("budget_copper"))
            if budget is None or budget < 0:
                return None, "repair_errand budget_copper must be >= 0"
            params = {"budget_copper": budget}
        else:
            params = {}

    elif name == "sell_junk":
        extra = set(params.keys()) - {"token"}
        if extra:
            return None, f"sell_junk has unsupported params: {sorted(extra)}"
        token = params.get("token")
        if not isinstance(token, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", token.strip()):
            return None, "sell_junk requires valid preview token"
        params = {"token": token.strip()}

    # -------------------------------------------------------------------- Social
    elif name in (
        "follow", "stay", "stop", "come", "guard", "free", "flee",
        "stop_combat", "end_pull", "engage", "spread_reset", "eat_drink", "food", "drink", "rebuff",
        "ready", "release", "revive", "gather_status", "gather_cancel",
        "mount", "dismount", "duel_accept", "trade_accept", "trade_cancel",
        "fish_status", "fish_cancel", "craft_status", "craft_cancel",
        "sell_junk_preview", "accept_all_quests",
    ):
        if action_queue_enabled and params:
            return None, f"{name} does not accept params: {sorted(params)}"

    elif name == "spread":
        if action_queue_enabled:
            extra_keys = set(params) - {"distance", "mode"}
            if extra_keys:
                return None, f"spread has unsupported params: {sorted(extra_keys)}"
        cleaned: dict[str, Any] = {}
        if "distance" in params:
            val = params["distance"]
            if isinstance(val, bool) or not isinstance(val, (int, float)):
                return None, "spread distance must be numeric"
            fval = float(val)
            if not math.isfinite(fval) or fval < 2.0 or fval > 25.0:
                return None, "spread distance must be in 2..25"
            cleaned["distance"] = fval
        if "mode" in params:
            mode_val = str(params["mode"]).strip().lower()
            if mode_val not in ("step", "on", "off", "stop", "reset"):
                return None, "spread mode must be step, on, off, stop, or reset"
            cleaned["mode"] = mode_val
        params = cleaned

    elif name == "cc_mark":
        if action_queue_enabled:
            extra_keys = set(params) - {"mark"}
            if extra_keys:
                return None, f"cc_mark has unsupported params: {sorted(extra_keys)}"
        cleaned_cc: dict[str, Any] = {}
        if "mark" in params:
            mark_val = str(params["mark"]).strip().lower()
            if mark_val not in ("star", "circle", "diamond", "triangle", "moon", "square", "cross", "skull"):
                return None, "cc_mark mark must be star, circle, diamond, triangle, moon, square, cross, or skull"
            cleaned_cc["mark"] = mark_val
        params = cleaned_cc

    elif name == "emote":
        if action_queue_enabled:
            extra_keys = set(params) - {"emote"}
            if extra_keys:
                return None, f"emote has unsupported params: {sorted(extra_keys)}"
        emote = str(params.get("emote", "nod")).strip().lower()
        params["emote"] = emote if emote in VALID_EMOTES else "nod"

    elif name == "say":
        text = str(params.get("text", "")).strip()
        if not text:
            return None, "say requires text"
        params["text"] = text
        channel = str(params.get("channel", "")).strip().lower()
        if channel:
            params["channel"] = channel

    elif name == "lfg":
        size = _as_int(params.get("size"))
        if size in (5, 10, 20, 25, 40):
            params["size"] = size

    elif name == "duel_start":
        guid = require_int("guid")
        target_name = str(params.get("name", "")).strip()
        if guid is None and not target_name:
            return None, "duel_start requires a guid or name"
        if guid is not None:
            params["guid"] = guid
        if target_name:
            params["name"] = target_name

    elif name == "duel_decline":
        if action_queue_enabled and params:
            return None, f"duel_decline does not accept params: {sorted(params)}"

    elif name == "trade_set_item":
        if action_queue_enabled:
            allowed_keys = {"item", "name", "count", "slot"}
            extra_keys = set(params) - allowed_keys
            if extra_keys:
                return None, f"trade_set_item has unsupported params: {sorted(extra_keys)}"
        raw_item = params.get("item", params.get("name", ""))
        item = str(raw_item).strip() if isinstance(raw_item, str) else ""
        if not item or len(item) > 255:
            return None, "trade_set_item requires a non-empty item (<= 255 chars)"
        params.pop("name", None)
        params["item"] = item
        if params.get("count") is not None:
            if action_queue_enabled:
                cnt = _as_strict_int(params.get("count"))
                if cnt is None or cnt < 1 or cnt > 1000:
                    return None, "trade_set_item count must be an integer in [1, 1000]"
                params["count"] = cnt
            else:
                params["count"] = max(1, _as_int(params.get("count")) or 1)
        if params.get("slot") is not None:
            slot = _as_strict_int(params.get("slot")) if action_queue_enabled else _as_int(params.get("slot"))
            if action_queue_enabled and (slot is None or not (0 <= slot <= 5)):
                return None, "trade_set_item slot must be an integer in [0, 5]"
            if slot is not None and 0 <= slot <= 5:
                params["slot"] = slot

    elif name == "trade_clear_item":
        if action_queue_enabled:
            allowed_keys = {"slot", "item", "name"}
            extra_keys = set(params) - allowed_keys
            if extra_keys:
                return None, f"trade_clear_item has unsupported params: {sorted(extra_keys)}"
        if params.get("slot") is not None:
            slot = _as_strict_int(params.get("slot")) if action_queue_enabled else _as_int(params.get("slot"))
            if action_queue_enabled and (slot is None or not (0 <= slot <= 5)):
                return None, "trade_clear_item slot must be an integer in [0, 5]"
            if slot is not None and 0 <= slot <= 5:
                params["slot"] = slot
        raw_item = params.get("item", params.get("name", ""))
        item = str(raw_item).strip() if isinstance(raw_item, str) else ""
        params.pop("name", None)
        if item:
            if action_queue_enabled and len(item) > 255:
                return None, "trade_clear_item item exceeds 255 chars"
            params["item"] = item

    elif name == "trade_set_gold":
        if action_queue_enabled:
            allowed_keys = {"copper", "gold", "money"}
            extra_keys = set(params) - allowed_keys
            if extra_keys:
                return None, f"trade_set_gold has unsupported params: {sorted(extra_keys)}"
            if params.get("copper") is not None:
                copper = _as_strict_int(params.get("copper"))
                if copper is None or copper < 0 or copper > 2147483647:
                    return None, "trade_set_gold copper must be an integer in [0, 2147483647]"
                params["copper"] = copper
            else:
                raw_gold = params.get("gold", params.get("money", ""))
                gold_str = str(raw_gold).strip() if not isinstance(raw_gold, bool) else ""
                if not gold_str:
                    params["gold"] = "0g"
                elif len(gold_str) > 64 or not re.fullmatch(r"\d+(?:\s*[gsc](?:\s+\d+\s*[gsc])*)?", gold_str, re.IGNORECASE):
                    return None, "trade_set_gold gold must be a non-negative coin amount (e.g. '5g 20s')"
                else:
                    params["gold"] = gold_str
                params.pop("money", None)
        else:
            copper = _as_int(params.get("copper"))
            gold_str = str(params.get("gold", params.get("money", ""))).strip()
            if copper is not None and copper >= 0:
                params["copper"] = copper
            elif gold_str:
                params["gold"] = gold_str
            else:
                params["gold"] = "0g"

    elif name == "trade_link_items":
        category = str(params.get("category", params.get("filter", "all"))).strip().lower()
        if not category:
            category = "all"
        params["category"] = category

    # ---------------------------------------------------------------- Autopilot
    elif name == "goto_service":
        if action_queue_enabled:
            extra_keys = set(params) - {"service"}
            if extra_keys:
                return None, f"goto_service has unsupported params: {sorted(extra_keys)}"
        service = str(params.get("service", "")).strip().lower()
        if not service or len(service) > 32:
            return None, "goto_service requires a service name (repair, vendor, trainer, etc.)"
        params["service"] = service

    elif name in ("goto_npc", "goto_player"):
        if action_queue_enabled:
            extra_keys = set(params) - {"name", "target"}
            if extra_keys:
                return None, f"{name} has unsupported params: {sorted(extra_keys)}"
        target_name = str(params.get("name", params.get("target", ""))).strip()
        if not target_name or len(target_name) > 64:
            return None, f"{name} requires a target name"
        params.pop("target", None)
        params["name"] = target_name

    elif name == "goto_zone":
        if action_queue_enabled:
            extra_keys = set(params) - {"zone", "name"}
            if extra_keys:
                return None, f"goto_zone has unsupported params: {sorted(extra_keys)}"
        zone = str(params.get("zone", params.get("name", ""))).strip()
        if not zone or len(zone) > 64:
            return None, "goto_zone requires a zone name"
        params.pop("name", None)
        params["zone"] = zone

    elif name in ("goto_hunt", "goto_mailbox", "group_accept", "group_decline"):
        if action_queue_enabled and params:
            return None, f"{name} does not accept params: {sorted(params)}"

    elif name == "quest_do":
        if action_queue_enabled:
            extra_keys = set(params) - {"quest_id", "id"}
            if extra_keys:
                return None, f"quest_do has unsupported params: {sorted(extra_keys)}"
            quest_id = _as_strict_int(params.get("quest_id", params.get("id")))
            if quest_id is None or quest_id <= 0:
                return None, "quest_do requires a positive integer quest_id"
            params.pop("id", None)
            params["quest_id"] = quest_id
        else:
            quest_id = require_int("quest_id") or require_int("id")
            if quest_id is None:
                return None, "quest_do requires a numeric quest_id"
            params["quest_id"] = quest_id

    elif name == "group_share":
        if action_queue_enabled:
            extra_keys = set(params) - {"quest_id", "id"}
            if extra_keys:
                return None, f"group_share has unsupported params: {sorted(extra_keys)}"
            if params.get("quest_id") is not None or params.get("id") is not None:
                quest_id = _as_strict_int(params.get("quest_id", params.get("id")))
                if quest_id is None or quest_id <= 0:
                    return None, "group_share quest_id must be a positive integer"
                params.pop("id", None)
                params["quest_id"] = quest_id

    elif name in ("ah_look", "ah_buy"):
        if action_queue_enabled:
            extra_keys = set(params) - {"item", "name", "price"}
            if extra_keys:
                return None, f"{name} has unsupported params: {sorted(extra_keys)}"
        item = str(params.get("item", params.get("name", ""))).strip()
        if not item or len(item) > 255:
            return None, f"{name} requires an item name or id"
        params.pop("name", None)
        params["item"] = item
        if params.get("price") is not None:
            price_str = str(params.get("price")).strip()
            if not price_str or len(price_str) > 64:
                return None, f"{name} price must be a non-empty string"
            params["price"] = price_str

    elif name == "ah_sell":
        if action_queue_enabled:
            extra_keys = set(params) - {"item", "name", "price"}
            if extra_keys:
                return None, f"ah_sell has unsupported params: {sorted(extra_keys)}"
        item = str(params.get("item", params.get("name", ""))).strip()
        price = params.get("price")
        price_str = str(price).strip() if price is not None and not isinstance(price, bool) else ""
        if not item or len(item) > 255 or not price_str or len(price_str) > 64:
            return None, "ah_sell requires item and price"
        params.pop("name", None)
        params["item"] = item
        params["price"] = price_str

    elif name == "disenchant":
        if action_queue_enabled:
            extra_keys = set(params) - {"item", "name"}
            if extra_keys:
                return None, f"disenchant has unsupported params: {sorted(extra_keys)}"
        item = str(params.get("item", params.get("name", ""))).strip()
        if not item or len(item) > 255:
            return None, "disenchant requires an item"
        params.pop("name", None)
        params["item"] = item

    elif name == "open":
        if action_queue_enabled:
            extra_keys = set(params) - {"guid"}
            if extra_keys:
                return None, f"open has unsupported params: {sorted(extra_keys)}"
            guid = _as_strict_int(params.get("guid"))
            if guid is None or guid <= 0:
                return None, "open requires a positive integer guid"
            params["guid"] = guid
        else:
            guid = require_int("guid")
            if guid is None:
                return None, "open requires a numeric object guid"
            params["guid"] = guid

    elif name == "group_invite":
        if action_queue_enabled:
            extra_keys = set(params) - {"player", "name"}
            if extra_keys:
                return None, f"group_invite has unsupported params: {sorted(extra_keys)}"
        player = str(params.get("player", params.get("name", ""))).strip()
        if not player or len(player) > 64:
            return None, "group_invite requires a player name"
        params.pop("name", None)
        params["player"] = player

    # ---------------------------------------------------------------------- Meta
    elif name == "playerbot_action":

        native = str(params.get("action", params.get("name", ""))).strip()
        if not native:
            return None, "playerbot_action requires an action name"
        if native.casefold() in PSEUDO_PLAYERBOT_ACTIONS:
            return None, ("pseudo_action:%s (goal progress belongs in goal_update, not in the plan)"
                          % native)
        params["action"] = native
        if params.get("param") is not None:
            params["param"] = str(params.get("param"))

    elif name == "playerbot_command":
        command = str(params.get("command", "")).strip()
        if not command:
            return None, "playerbot_command requires a command"
        params["command"] = command

    elif name == "wait":
        if action_queue_enabled:
            extra_keys = set(params) - {"seconds"}
            if extra_keys:
                return None, f"wait has unsupported params: {sorted(extra_keys)}"
            if params.get("seconds") is None:
                params["seconds"] = 2
            else:
                seconds = _as_strict_int(params.get("seconds"))
                if seconds is None or seconds < 0 or seconds > 300:
                    return None, "wait seconds must be an integer in [0, 300]"
                params["seconds"] = seconds
        else:
            seconds = _as_int(params.get("seconds")) or 2
            params["seconds"] = max(1, min(60, seconds))

    # Passive/verification hints survive untouched.
    normalised: Dict[str, Any] = {"action": name, "params": params}
    if "expect" in step:
        normalised["expect"] = step["expect"]
    if "timeout" in step:
        try:
            normalised["timeout"] = max(1, min(60, int(step["timeout"])))
        except (TypeError, ValueError):
            pass

    return normalised, None


def normalize_plan(plan: Any, max_steps: int = 5, authority: str = "gm_manual",
                   allow_raw_passthrough: bool = True,
                   allow_unsupported: bool = False,
                   action_queue_enabled: bool = False,
                   atomic: Optional[bool] = None) -> Tuple[List[Dict[str, Any]], List[str]]:
    """Validate a whole plan. Returns (valid_steps, rejection_reasons)."""
    steps: List[Dict[str, Any]] = []
    rejects: List[str] = []

    if not isinstance(plan, list):
        return steps, ["plan is not a list"]

    is_atomic = bool(action_queue_enabled) if atomic is None else bool(atomic)
    effective_max_steps = min(5, max(1, int(max_steps))) if action_queue_enabled else max_steps
    if action_queue_enabled:
        if not plan:
            return [], ["plan is empty"]
        if len(plan) > effective_max_steps:
            return [], [f"plan exceeds max_steps ({len(plan)} > {effective_max_steps})"]
        if authority not in ("autonomous", "owner_command"):
            return [], [f"authority_denied:invalid action_queue authority '{authority}'"]

    HANDOFF_ACTIONS = {"follow", "grind", "grind_nearby", "roam_nearby", "wander", "travel_to", "taxi", "rpg_do_quest", "runaway", "set_action_mode"}

    for raw in plan:
        if len(steps) >= effective_max_steps:
            rejects.append(f"plan truncated at {effective_max_steps} steps")
            if is_atomic:
                return [], rejects
            break

        step, error = validate_step(raw, action_queue_enabled=action_queue_enabled)
        if step is None:
            rejects.append(error or "invalid step")
            if is_atomic:
                return [], rejects
            continue
        if action_queue_enabled and step["action"] not in ACTION_QUEUE_ALLOWED_ACTIONS:
            rejects.append(f"action_queue_unsupported:{step['action']}")
            return [], rejects
        if not allow_unsupported and authority != "gm_manual" and step["action"] in UNSUPPORTED_ACTIONS:
            rejects.append(f"unsupported_in_current_version:{step['action']} is not currently executable")
            if is_atomic:
                return [], rejects
            continue
        if not authority_allows(step["action"], authority):
            rejects.append("authority_denied:%s requires %s" %
                           (step["action"], required_authority(step["action"])))
            if is_atomic:
                return [], rejects
            continue
        if step["action"] in ("playerbot_action", "playerbot_command") and (not allow_raw_passthrough or action_queue_enabled):
            rejects.append("raw_passthrough_disabled:%s" % step["action"])
            if is_atomic:
                return [], rejects
            continue
        steps.append(step)

        if step["action"] in HANDOFF_ACTIONS:
            # Long-lived handoff actions take over bot control; subsequent steps would be superseded.
            break

    return steps, rejects


def prompt_catalog_text(authority: str = "autonomous", allow_raw_passthrough: bool = False,
                        include_unsupported: bool = False,
                        action_queue_enabled: bool = False) -> str:
    """Compact, token-friendly catalogue listing organized by semantic domain."""
    lines = []
    seen = set()
    for domain, action_names in COMMAND_INDEX.items():
        formatted_actions = []
        for name in action_names:
            seen.add(name)
            if action_queue_enabled and name not in ACTION_QUEUE_ALLOWED_ACTIONS:
                continue
            if name in ("playerbot_action", "playerbot_command") and (not allow_raw_passthrough or action_queue_enabled):
                continue
            if name in UNSUPPORTED_ACTIONS and not include_unsupported and authority != "gm_manual":
                continue
            entry = CATALOG.get(name)
            if entry and authority_allows(name, authority):
                params = entry[1]
                formatted_actions.append(f"{name}({params})" if params else name)
            elif not entry:
                formatted_actions.append(name)
        if formatted_actions:
            lines.append(f"- {domain.upper()}: " + ", ".join(formatted_actions))
    extra_actions = []
    for name in sorted(CATALOG):
        if name in seen:
            continue
        if action_queue_enabled and name not in ACTION_QUEUE_ALLOWED_ACTIONS:
            continue
        if name in ("playerbot_action", "playerbot_command") and (not allow_raw_passthrough or action_queue_enabled):
            continue
        if name in UNSUPPORTED_ACTIONS and not include_unsupported and authority != "gm_manual":
            continue
        entry = CATALOG[name]
        if authority_allows(name, authority):
            params = entry[1]
            extra_actions.append(f"{name}({params})" if params else name)
    if extra_actions:
        lines.append("- EXTRA: " + ", ".join(extra_actions))
    return "\n".join(lines)


# Which semantic domains matter for a given trigger. Sending the whole live
# playerbots catalogue (1,000+ actions) on every call was costing ~53k prompt
# tokens and driving endpoint rate limits, so the live view is scoped per event.
EVENT_DOMAINS: Dict[str, tuple] = {
    "combat_enter": ("combat", "movement", "strategy", "meta"),
    "enemy_attacked": ("combat", "movement", "meta"),
    "health_critical": ("combat", "rest", "meta"),
    "loot_available": ("loot", "movement", "meta"),
    "idle_tick": ("movement", "quest", "loot", "social", "meta"),
    "plan_interrupted": ("movement", "combat", "rest", "meta"),
    "dialogue_heard": ("social", "meta"),
    "trade_requested": ("social", "meta"),
    "duel_requested": ("combat", "social", "meta"),
    "quest_event": ("quest", "movement", "meta"),
}

_DEFAULT_DOMAINS = ("movement", "combat", "quest", "social", "meta")
_CURATED_BY_DOMAIN: Dict[str, set] = {
    domain: set(names) for domain, names in COMMAND_INDEX.items()
}


def live_catalog_parts(rows, event_type: str, max_native: int = 90,
                       granted_authority: Optional[str] = None,
                       allow_raw_passthrough: bool = False,
                       action_queue_enabled: bool = False) -> Tuple[str, str]:
    """Return (curated_schema_text, native_actions_text) for a trigger.

    Curated actions are listed by domain; native playerbots actions/strategies are
    listed as bare names (capped) with a note that any of them can be invoked by
    name through playerbot_action. Owner commands see the widest selection because
    the request itself can be about anything.

    Splitting the two lets the context builder keep the curated (safe) schemas in
    the mandatory block and treat the large native list as a lazily trimmed block.
    """
    domains = EVENT_DOMAINS.get(event_type, _DEFAULT_DOMAINS)
    granted_authority = granted_authority or "autonomous"
    if event_type == "player_command":
        domains = tuple(COMMAND_INDEX.keys())

    wanted: set = set()
    for domain in domains:
        wanted |= _CURATED_BY_DOMAIN.get(domain, set())
    if action_queue_enabled:
        wanted |= ACTION_QUEUE_ALLOWED_ACTIONS

    curated, native = [], []
    for row in rows or []:
        name = str(row.get("action_name") or "").strip()
        if not name:
            continue
        source = str(row.get("source") or "curated")
        params = str(row.get("params_schema") or "").strip()
        required = str(row.get("authority") or required_authority(name))
        if action_queue_enabled and not is_queued_supported(name, granted_authority):
            continue
        if name in ("playerbot_action", "playerbot_command") and (not allow_raw_passthrough or action_queue_enabled):
            continue
        if name in UNSUPPORTED_ACTIONS and granted_authority != "gm_manual":
            continue
        if (required == "owner_command" or required_authority(name) == "owner_command") and granted_authority != "owner_command":
            continue
        if source == "curated" and name in wanted:
            curated.append(f"{name}({params})" if params else name)
        elif (not action_queue_enabled and allow_raw_passthrough and event_type == "player_command" and
              granted_authority in ("owner_command", "gm_manual") and
              source in ("playerbots", "strategy", "command")):
            native.append(name)

    lines = []
    if curated:
        lines.append("- ALLOWED ACTIONS: " + ", ".join(sorted(set(curated))))
    native_lines = []
    if native:
        native = sorted(set(native))
        shown = native[:max_native]
        native_lines.append("- NATIVE PLAYERBOTS (call with playerbot_action{action:NAME}): " + ", ".join(shown))
        if len(native) > len(shown):
            native_lines.append(f"- ...and {len(native) - len(shown)} more native actions, available by name.")
    return "\n".join(lines), "\n".join(native_lines)


def live_catalog_for_event(rows, event_type: str, max_native: int = 90,
                           granted_authority: Optional[str] = None,
                           allow_raw_passthrough: bool = False,
                           action_queue_enabled: bool = False) -> str:
    """Compact, event-scoped rendering of the exported playerbots catalogue."""
    curated, native = live_catalog_parts(rows, event_type, max_native=max_native,
                                         granted_authority=granted_authority,
                                         allow_raw_passthrough=allow_raw_passthrough,
                                         action_queue_enabled=action_queue_enabled)
    return "\n".join(part for part in (curated, native) if part)


def describe(action_name: str) -> str:
    entry = CATALOG.get(canonicalize(action_name))
    if not entry:
        return ""
    suffix = " [UNSUPPORTED in current version]" if canonicalize(action_name) in UNSUPPORTED_ACTIONS else ""
    return f"{canonicalize(action_name)} ({entry[1]}): {entry[2]}{suffix}"
