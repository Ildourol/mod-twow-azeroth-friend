#ifndef MOD_AZEROTH_FRIEND_AI_CONTROL_H
#define MOD_AZEROTH_FRIEND_AI_CONTROL_H

#include "Common.h"
#include "Objects/Player.h"
#include <ctime>
#include <string>
#include <vector>

namespace AzerothFriendAiControl
{
    struct LeaseInfo
    {
        bool leased = false;
        bool claimHeld = false;
        time_t expires = 0;
        uint32 durationSeconds = 0;
        std::string mode = "hold";
        std::vector<std::string> nonCombat;
        std::vector<std::string> combat;
        std::vector<std::string> dead;
        std::vector<std::string> reaction;
    };

    bool Acquire(Player* bot, uint32 durationSeconds, std::string* reason = nullptr);
    // Manual claims own a persistent lease that ignores timed expiry while the
    // claim remains. Ordinary Release() calls leave it intact; ReleaseClaim()
    // and ReleaseClaimGuid() end the claim-held lease explicitly.
    bool AcquireClaim(Player* bot, std::string* reason = nullptr);
    bool ReleaseClaim(Player* bot, std::string const& reason = "");
    bool ReleaseClaimGuid(uint32 botGuid);
    bool ApplyMode(Player* bot, std::string const& mode, std::string* reason = nullptr);
    bool ApplyOwnerMode(Player* bot, std::string const& mode);
    bool NormalizeOwnerActionMode(std::string const& rawMode, std::string& outCanonicalMode);
    bool IsSupportedOwnerActionMode(std::string const& mode);
    void Release(Player* bot, std::string const& reason = "", bool retainStrategies = false);

    bool IsLeased(Player* bot);
    bool IsLeasedGuid(uint32 botGuid);
    std::string GetMode(Player* bot);

    std::string Describe(Player* bot);

    bool IsInCombatSupremacy(Player* bot);
    bool CheckOwnerTether(Player* bot, float maxDistance = 35.0f);

    bool AcquireNpcHold(Player* bot, uint32 durationSeconds = 0);
    bool HasActiveNpcHold(uint32 botGuid);
    void ClearNpcHold(Player* bot, std::string const& reason = "");
    void ClearNpcHoldGuid(uint32 botGuid);

    uint8 GetDowntimeRoutine(Player* bot);
    void NotifyMasterMoved(uint32 masterGuid);

    void ReleaseExpired();
    void ReleaseAll();
}

#endif // MOD_AZEROTH_FRIEND_AI_CONTROL_H
