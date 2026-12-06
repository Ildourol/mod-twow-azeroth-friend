#ifndef MOD_AZEROTH_FRIEND_BUFFS_H
#define MOD_AZEROTH_FRIEND_BUFFS_H

#include <cstdint>

void Buffs_LoadConfig();
void Buffs_Update(uint32_t diff);
void ClearBot(uint64_t botGuid);

#endif // MOD_AZEROTH_FRIEND_BUFFS_H
