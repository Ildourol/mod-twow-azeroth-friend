#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendAutopilot.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendBuffs.h"
#include "AzerothFriendChatHook.h"
#include "AzerothFriendCommand.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendExpression.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendMonitor.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendPostureSelector.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendWorldIndex.h"
#include "ObjectAccessor.h"
#include "ScriptObjects.h"

namespace
{

class AzerothFriendWorldScript final : public WorldScript
{
public:
    AzerothFriendWorldScript()
        : WorldScript("AzerothFriendWorldScript", {
            WORLDHOOK_ON_STARTUP,
            WORLDHOOK_ON_AFTER_CONFIG_LOAD,
            WORLDHOOK_ON_UPDATE,
            WORLDHOOK_ON_SHUTDOWN
        })
    {
    }

    void OnStartup() override
    {
        sAzerothFriendConfig->Load();
        Monitor_LoadConfig();
        Buffs_LoadConfig();
        Autopilot_LoadConfig();
        AzerothFriendWorldIndex::Build();
        sAFDispatcher->Initialize();
        Autopilot_Load();
        sAFLiveState->Start();
        sAFNativeProvider->Start();
        AF_LOG_INFO("[AzerothFriend] Module initialized.");
    }

    void OnAfterConfigLoad(bool reload) override
    {
        sAzerothFriendConfig->Load();
        Monitor_LoadConfig();
        Buffs_LoadConfig();
        Autopilot_LoadConfig();
        if (reload)
        {
            sAFLiveState->Start();
            sAFNativeProvider->Reload();
        }
    }

    void OnUpdate(uint32 diff) override
    {
        AzerothFriendNavHops::BeginWorldTick();
        AzerothFriendBotQueue::DrainOnWorldUpdate();
        AzerothFriendBotController::UpdatePendingNpcInteractions(diff);
        AzerothFriendProfessions::Update(diff);
        AzerothFriendHunt::Update(diff);
        sAFDispatcher->Update(diff);
        Buffs_Update(diff);
        sAFLiveState->Update(diff);
        sAFNativeProvider->Update(diff);
        Monitor_Update(diff);
        Autopilot_Update(diff);

        _environmentElapsed += diff;
        if (_environmentElapsed < 1000)
            return;
        _environmentElapsed = 0;
        if (!sAzerothFriendConfig->enable ||
            (!sAzerothFriendConfig->nativeModeEnable &&
             !sAzerothFriendConfig->sqlCompatibilityMode && !sAFLiveState->GetStatus().bridgeAuthorized))
            return;

        for (auto const& control : sAFLiveState->GetControlledBots())
        {
            if (!control.enabled || (!sAzerothFriendConfig->nativeModeEnable && !control.bridgeEnabled) || !control.masterGuid)
                continue;
            Player* owner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, control.masterGuid));
            Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, control.botGuid));
            std::string reason;
            if (AzerothFriendBotAdapter::VerifyOwnedBot(owner, bot, reason))
                sAFEnvironment->UpdateBotEnvironment(bot, owner);
        }
    }

    void OnShutdown() override
    {
        sAFNativeProvider->Stop();
        sAFPostureSelector->ClearAll();
        AzerothFriendProfessions::ClearAll();
        AzerothFriendHunt::ClearAll();
        AzerothFriendNavHops::ClearAll();
        AzerothFriendBotController::ClearPendingNpcInteractions();
        AzerothFriendBotQueue::ClearAll();
        sAFDispatcher->Shutdown();
        Autopilot_SaveAll();
        Autopilot_Off();
        sAFLiveState->Stop();
    }

private:
    uint64 _environmentElapsed = 0;
};

} // namespace

void Addmod_twow_azeroth_friendScripts()
{
    new AzerothFriendWorldScript();
    new AzerothFriendPlayerScript();
    new AutopilotPlayerScript();
    new AutopilotGuildScript();
    new AzerothFriendEmoteScript();
    new AzerothFriendEventScript();
    new AzerothFriendMonitorScript();
    AzerothFriend::RegisterAzerothFriendCommand();
}
