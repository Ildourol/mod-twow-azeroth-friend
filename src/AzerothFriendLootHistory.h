#ifndef MOD_AZEROTH_FRIEND_LOOT_HISTORY_H
#define MOD_AZEROTH_FRIEND_LOOT_HISTORY_H

#include "Common.h"
#include "ObjectGuid.h"
#include <string>
#include <vector>

namespace AzerothFriendLootHistory
{
    void RegisterObserver();
    void SetEnabled(bool enabled);
    void RecordAcquisition(ObjectGuid player, ObjectGuid source, uint32 itemId, uint32 count);
    std::vector<std::string> ReadPage(ObjectGuid owner, ObjectGuid companion, uint32 before, uint32& nextBefore);
}

#endif
