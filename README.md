# Azeroth Friend

![Fantasy adventurers and equipment around a campfire](readme-cover.png)

Adds a companion HUD, bot status and goals, and owner-scoped commands for eligible TortoiseBots companions. Bot control requires static TortoiseBots integration.

## Install

1. Place this repository at `modules/mod-twow-azeroth-friend` in your `tortoise-wow` source tree. Select static linkage with `-DMODULE_MOD_TWOW_AZEROTH_FRIEND=static` in your normal server build.
2. Install [the configuration template](conf/mod-twow-azeroth-friend.conf.dist) as `modules/mod-twow-azeroth-friend.conf` beside your active world server configuration. Review its defaults before startup.
3. Back up the affected database. Apply the relevant [SQL files](data/sql) in filename order to the Characters database if you manage module SQL manually. If you use the core module updater, include this module and verify the migrations in the startup log.
4. Deploy the rebuilt world server and start it after completing the database and configuration setup.

## Use

`/af` opens the HUD. Copy `addon/AzerothFriendUI` into `Interface/AddOns`. Use `.azerothfriend bot` and `.azerothfriend run` for owner-issued commands. Review `AzerothFriend.Enable` and `AzerothFriend.BotControl.Enable` before enabling the module.

The optional Python companion bridge is in `tools/`. Install `tools/requirements.txt` and run `python tools/azeroth_friend_bridge.py --help` for its startup options. For bridge mode, disable native planning and configure the loopback live-state listener with a matching nonempty secret on both sides.
