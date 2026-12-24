#include "AzerothFriendSnapshotMemory.h"
#include <ctime>

namespace AzerothFriend
{

SnapshotMemory& SnapshotMemory::Instance()
{
    static SnapshotMemory instance;
    return instance;
}

void SnapshotMemory::StoreSnapshot(uint32 botGuid, std::string const& json, uint32 maxSnapshots, uint32 ttlMinutes)
{
    if (!botGuid)
        return;

    std::lock_guard<std::mutex> lock(_mutex);
    time_t const now = std::time(nullptr);
    auto& dq = _snapshots[botGuid];

    if (ttlMinutes > 0)
    {
        time_t const cutoff = now - static_cast<time_t>(ttlMinutes) * 60;
        while (!dq.empty() && dq.front().timestamp < cutoff)
            dq.pop_front();
    }

    dq.push_back(SnapshotEntry{ now, json });
    uint32 const limit = maxSnapshots > 0 ? maxSnapshots : 1;
    while (dq.size() > limit)
        dq.pop_front();
}

std::string SnapshotMemory::GetLatestSnapshot(uint32 botGuid)
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _snapshots.find(botGuid);
    if (it == _snapshots.end() || it->second.empty())
        return {};
    return it->second.back().json;
}

uint32 SnapshotMemory::GetSnapshotCount(uint32 botGuid)
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _snapshots.find(botGuid);
    return it == _snapshots.end() ? 0u : static_cast<uint32>(it->second.size());
}

uint32 SnapshotMemory::GetTotalSnapshots()
{
    std::lock_guard<std::mutex> lock(_mutex);
    uint32 total = 0;
    for (auto const& kv : _snapshots)
        total += static_cast<uint32>(kv.second.size());
    return total;
}

void SnapshotMemory::ClearAll()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _snapshots.clear();
}

void SnapshotMemory::PruneExpired(uint32 ttlMinutes)
{
    if (ttlMinutes == 0)
        return;

    std::lock_guard<std::mutex> lock(_mutex);
    time_t const cutoff = std::time(nullptr) - static_cast<time_t>(ttlMinutes) * 60;
    for (auto it = _snapshots.begin(); it != _snapshots.end(); )
    {
        auto& dq = it->second;
        while (!dq.empty() && dq.front().timestamp < cutoff)
            dq.pop_front();
        if (dq.empty())
            it = _snapshots.erase(it);
        else
            ++it;
    }
}

} // namespace AzerothFriend
