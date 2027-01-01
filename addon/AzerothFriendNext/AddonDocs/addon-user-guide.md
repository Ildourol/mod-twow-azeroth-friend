# AzerothFriendNext — User Guide, Installation & Rollback

## Install
1. Extract `AzerothFriendNext-1.0.0.zip` into your Turtle WoW client's `Interface\AddOns\` directory so the path is:
   `Interface\AddOns\AzerothFriendNext\AzerothFriendNext.toc`
2. Restart the client (or `/reload` if already logged in).
3. On login, type **`/afn`** (or click the **AF** minimap button).

## Slash Commands
- `/afn` — Toggle main window
- `/afn hud` — Toggle compact movable companion HUD
- `/afn brain` — Open Living Brain Inspector tab
- `/afn roster|dialogue|goals|combat|adventure|map|character|operations|settings|help|diag` — Jump to any tab
- `/afn sync` — Send read-only `AFUI HELLO/LIST` + brain sync
- `/afn reset` — Reset window position, scale, and alpha

## Keybindings
Open WoW **Key Bindings -> AzerothFriendNext** to bind:
Toggle Main Window, Toggle HUD, Follow, Stay, Regroup, Emergency Stop, Refresh Brain.

## Uninstall / Rollback
Delete `Interface\AddOns\AzerothFriendNext\` (and optionally `WTF\Account\<acct>\SavedVariables\AzerothFriendNext.lua`). The legacy addon folder was **not** deleted or modified, so switching back requires zero server or Git rollback.
