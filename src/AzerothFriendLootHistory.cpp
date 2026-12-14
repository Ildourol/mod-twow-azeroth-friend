#include "AzerothFriendLootHistory.h"
#include "AzerothFriendCompat.h"
#include "ObjectMgr.h"
#include "Objects/ItemPrototype.h"
#include "Objects/Player.h"
#include "Opcodes.h"
#include "ScriptObjects.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <array>
#include <mutex>

namespace AzerothFriendLootHistory
{
    namespace
    {
        enum class Kind { Acquired, Offered, Won, AllPassed };

        struct Entry
        {
            uint32 sequence = 0;
            ObjectGuid recipient;
            ObjectGuid source;
            ObjectGuid winner;
            uint32 itemId = 0;
            uint32 countOrSlot = 0;
            uint8 roll = 0;
            Kind kind = Kind::Acquired;
        };

        constexpr size_t capacity = 4096;
        constexpr size_t pageSize = 10;
        std::array<Entry, capacity> entries;
        uint32 sequence = 0;
        size_t used = 0;
        bool enabled = false;
        std::mutex historyMutex;

        void Record(Entry entry)
        {
            std::lock_guard<std::mutex> lock(historyMutex);
            if (!enabled)
                return;
            // A wrapped cursor must not alias an entry from the prior cycle.
            if (++sequence == 0)
            {
                used = 0;
                ++sequence;
            }
            entry.sequence = sequence;
            entries[(sequence - 1) % capacity] = entry;
            if (used < capacity)
                ++used;
        }

        class LootObserver final : public ServerScript
        {
        public:
            LootObserver() : ServerScript("AzerothFriendLootObserver", { SERVERHOOK_CAN_PACKET_SEND }) {}

            bool CanPacketSend(WorldSession* session, WorldPacket const& packet) override
            {
                Kind kind;
                size_t expectedSize;
                switch (packet.GetOpcode())
                {
                    case SMSG_LOOT_START_ROLL: kind = Kind::Offered; expectedSize = 28; break;
                    case SMSG_LOOT_ROLL_WON: kind = Kind::Won; expectedSize = 34; break;
                    case SMSG_LOOT_ALL_PASSED: kind = Kind::AllPassed; expectedSize = 24; break;
                    default: return true;
                }

                Player* recipient = session ? session->GetPlayer() : nullptr;
                if (!recipient || session->IsHeadless() || packet.size() != expectedSize)
                    return true;

                // Native Group::SendLoot* packet layouts. Read at fixed offsets,
                // without advancing the packet or sending packets from the hook.
                Entry entry;
                entry.kind = kind;
                entry.recipient = recipient->GetObjectGuid();
                entry.source = ObjectGuid(packet.read<uint64>(0));
                entry.countOrSlot = packet.read<uint32>(8);
                entry.itemId = packet.read<uint32>(12);
                if (entry.kind == Kind::Won)
                {
                    entry.winner = ObjectGuid(packet.read<uint64>(24));
                    entry.roll = packet.read<uint8>(32);
                }
                Record(entry);
                return true;
            }
        };
    }

    void RegisterObserver()
    {
        new LootObserver();
    }

    void SetEnabled(bool value)
    {
        std::lock_guard<std::mutex> lock(historyMutex);
        enabled = value;
        if (!enabled)
            used = 0;
    }

    void RecordAcquisition(ObjectGuid player, ObjectGuid source, uint32 itemId, uint32 count)
    {
        if (!player || !itemId || !count)
            return;
        Entry entry;
        entry.recipient = player;
        entry.source = source;
        entry.itemId = itemId;
        entry.countOrSlot = count;
        Record(entry);
    }

    std::vector<std::string> ReadPage(ObjectGuid owner, ObjectGuid companion, uint32 before, uint32& nextBefore)
    {
        nextBefore = 0;
        std::vector<Entry> page;
        {
            std::lock_guard<std::mutex> lock(historyMutex);
            for (size_t offset = 0; offset < used; ++offset)
            {
                Entry const& entry = entries[(sequence - 1 - offset) % capacity];
                if ((before && entry.sequence >= before) ||
                    (entry.kind == Kind::Acquired ? entry.recipient != companion : entry.recipient != owner))
                    continue;
                if (page.size() == pageSize)
                {
                    nextBefore = page.back().sequence;
                    break;
                }
                page.push_back(entry);
            }
        }

        std::vector<std::string> lines;
        lines.reserve(page.size());
        for (Entry const& entry : page)
        {
            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry.itemId);
            std::string const name = proto ? proto->Name1 : AzerothFriendCompat::FormatMessage("Item {}", entry.itemId);
            std::string status;
            switch (entry.kind)
            {
                case Kind::Acquired: status = AzerothFriendCompat::FormatMessage("Companion looted x{}", entry.countOrSlot); break;
                case Kind::Offered: status = "Group roll offered"; break;
                case Kind::AllPassed: status = "Group roll all passed"; break;
                case Kind::Won:
                    status = AzerothFriendCompat::FormatMessage("Group roll won ({}) by {}", entry.roll,
                        entry.winner == companion ? "companion" : entry.winner == owner ? "you" : entry.winner.GetString());
                    break;
            }
            if (entry.kind != Kind::Acquired)
                status += AzerothFriendCompat::FormatMessage(" (slot {})", entry.countOrSlot);
            lines.push_back(AzerothFriendCompat::FormatMessage("#{} {}: {} [item {}, source {}]", entry.sequence, status,
                name, entry.itemId, entry.source.GetString()));
        }
        return lines;
    }
}
