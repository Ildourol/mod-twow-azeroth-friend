/*
 * Copyright (C) 2026 mod-twow-azeroth-friend contributors
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * MariaDB load/save persistence bridge for the 5 Living Brain tables
 * (2026_12_31_azeroth_friend_living_brain.sql) and 6 AI-MMO bridge tables
 * (2026_12_29_azeroth_friend_aimmo_bridge.sql).
 */

#ifndef AZEROTH_FRIEND_BRAIN_PERSISTENCE_H
#define AZEROTH_FRIEND_BRAIN_PERSISTENCE_H

#include <cstdint>

namespace AzerothFriend
{
namespace BrainPersistence
{

// Loads global AI-MMO bridge state from MariaDB:
//   - azeroth_friend_budget_daily (today UTC or latest row)
//   - azeroth_friend_market_ewma
//   - azeroth_friend_activity_hourly (last 48 hours)
void LoadGlobalState();

// Upserts global AI-MMO bridge state into MariaDB.
void SaveGlobalState();

// Loads per-bot Living Brain + AI-MMO bridge state for botGuid from MariaDB.
void LoadBotState(uint64_t botGuid);

// Saves per-bot Living Brain + AI-MMO bridge state for botGuid into MariaDB.
void SaveBotState(uint64_t botGuid);

// Saves all currently loaded bots (union of LivingBrainRuntime and
// AiMmoBridgeRuntime loaded GUIDs) plus global state.
void SaveAllLoadedBots();

} // namespace BrainPersistence
} // namespace AzerothFriend

#endif // AZEROTH_FRIEND_BRAIN_PERSISTENCE_H
