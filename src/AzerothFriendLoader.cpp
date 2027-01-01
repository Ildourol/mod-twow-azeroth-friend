#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendAiMmoBridge.h"
#include "AzerothFriendAutopilot.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendBrainPersistence.h"
#include "AzerothFriendBuffs.h"
#include "AzerothFriendChatHook.h"
#include "AzerothFriendCommand.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendExpression.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendLivingBrain.h"
#include "AzerothFriendLootHistory.h"
#include "AzerothFriendMonitor.h"
#include "AzerothFriendNativeProvider.h"
#include "AzerothFriendPostureSelector.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendTacticalFeedback.h"
#include "AzerothFriendWorldIndex.h"
#include "Database/DatabaseEnv.h"
#include "ObjectAccessor.h"
#include "ScriptObjects.h"
#include "WorldSession.h"
#include <chrono>
#include <ctime>
#include <exception>
#include <memory>
#include <unordered_map>
#include <vector>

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
        AzerothFriendLootHistory::SetEnabled(sAzerothFriendConfig->enable);
        Monitor_LoadConfig();
        Buffs_LoadConfig();
        Autopilot_LoadConfig();
        AzerothFriendWorldIndex::Build();
        sAFDispatcher->Initialize();
        SyncAutopilotRuntime();
        sAFLiveState->Start();
        sAFNativeProvider->Start();
        AzerothFriend::BrainPersistence::LoadGlobalState();
        AzerothFriend::AiMmo::AiMmoBridgeRuntime::Instance().Logs().Push(
            "system", "Module initialized",
            static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count()));
        AF_LOG_INFO("[AzerothFriend] Module initialized.");
    }

    void OnAfterConfigLoad(bool reload) override
    {
        sAzerothFriendConfig->Load();
        AzerothFriendLootHistory::SetEnabled(sAzerothFriendConfig->enable);
        Monitor_LoadConfig();
        Buffs_LoadConfig();
        Autopilot_LoadConfig();
        if (reload)
        {
            SyncAutopilotRuntime();
            _autoEnrollRetry.clear();
            sAFLiveState->Start();
            sAFNativeProvider->Reload();
            if (!sAzerothFriendConfig->enable)
            {
                AzerothFriendBotQueue::ClearAll();
                AzerothFriend::ClearFieldCommands();
                AzerothFriendAiControl::ReleaseAll();
            }
            else
            {
                AzerothFriendAiControl::ReleaseExpired();
            }
        }
    }

    void OnUpdate(uint32 diff) override
    {
        try
        {
            AzerothFriendNavHops::BeginWorldTick();
            if (!sAzerothFriendConfig->enable)
            {
                AzerothFriendBotQueue::ClearAll();
                AzerothFriend::ClearFieldCommands();
                return;
            }
            AzerothFriendBotQueue::DrainOnWorldUpdate();
            AzerothFriend::DrainFieldCommands();
            AzerothFriendBotController::UpdatePendingNpcInteractions(diff);
            AzerothFriendProfessions::Update(diff);
            AzerothFriendHunt::Update(diff);
            sAFDispatcher->Update(diff);
            sAFTacticalFeedback->UpdateFastBrain(diff);
            Buffs_Update(diff);
            sAFLiveState->Update(diff);
            sAFNativeProvider->Update(diff);
            Monitor_Update(diff);
            Autopilot_Update(diff);

            static uint32 s_aimmoDecayElapsed = 0;
            s_aimmoDecayElapsed += diff;
            if (s_aimmoDecayElapsed >= 300000)
            {
                s_aimmoDecayElapsed = 0;
                auto& rt = AzerothFriend::AiMmo::AiMmoBridgeRuntime::Instance();
                if (rt.Flags().Get("enable", false))
                    rt.RevertMarketBiases();
            }

            static uint32 s_brainPersistElapsed = 0;
            s_brainPersistElapsed += diff;
            if (s_brainPersistElapsed >= 300000)
            {
                s_brainPersistElapsed = 0;
                AzerothFriend::BrainPersistence::SaveAllLoadedBots();
            }

            _environmentElapsed += diff;
            if (_environmentElapsed < 1000)
                return;
            _environmentElapsed = 0;
            if (!sAzerothFriendConfig->enable ||
                (!sAzerothFriendConfig->nativeModeEnable &&
                 !sAzerothFriendConfig->sqlCompatibilityMode && !sAFLiveState->GetStatus().bridgeAuthorized))
                return;

            if (sAFLiveState->HasInitialControlLoaded())
                AutoEnrollOwnedCompanions();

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
        catch (std::exception const& ex)
        {
            sLog.outError("[AzerothFriend] Unhandled exception in WorldScript::OnUpdate: %s", ex.what());
        }
        catch (...)
        {
            sLog.outError("[AzerothFriend] Unknown exception in WorldScript::OnUpdate.");
        }
    }

    void OnShutdown() override
    {
        _autoEnrollRetry.clear();
        sAFNativeProvider->Stop();
        sAFPostureSelector->ClearAll();
        AzerothFriendProfessions::ClearAll();
        AzerothFriendHunt::ClearAll();
        AzerothFriendNavHops::ClearAll();
        AzerothFriendLootHistory::SetEnabled(false);
        AzerothFriendBotController::ClearPendingNpcInteractions();
        AzerothFriendBotQueue::ClearAll();
        AzerothFriend::ClearFieldCommands();
        sAFDispatcher->Shutdown();
        Autopilot_SaveAll();
        Autopilot_Off();
        AzerothFriend::BrainPersistence::SaveAllLoadedBots();
        sAFLiveState->Stop();
    }

private:
    void SyncAutopilotRuntime()
    {
        bool const autopilotEnabled = AzerothFriendCompat::GetConfigBool("AzerothFriend.Autopilot.Enable", false);
        if (!sAzerothFriendConfig->enable || !autopilotEnabled)
        {
            Autopilot_Off();
            return;
        }
        if (!Autopilot_IsActive())
            Autopilot_Load();
    }

    void AutoEnrollOwnedCompanions()
    {
        time_t const now = std::time(nullptr);
        for (auto it = _autoEnrollRetry.begin(); it != _autoEnrollRetry.end();)
        {
            if (now >= it->second.nextRetryAt)
                it = _autoEnrollRetry.erase(it);
            else
                ++it;
        }

        // Snapshot candidate human owner GUIDs under HashMapHolder<Player>::ReadGuard so we never
        // iterate the shared player map unlocked or call FindPlayer/ListOwnedBots while holding it.
        std::vector<ObjectGuid> ownerGuids;
        {
            HashMapHolder<Player>::ReadGuard guard(HashMapHolder<Player>::GetLock());
            for (auto const& entry : sObjectAccessor.GetPlayers())
            {
                Player* owner = entry.second;
                if (!owner || !owner->IsInWorld())
                    continue;
                WorldSession* ownerSession = owner->GetSession();
                if (!ownerSession || ownerSession->IsHeadless() || !ownerSession->HasNetworkTransport())
                    continue;
                ownerGuids.push_back(owner->GetObjectGuid());
            }
        }

        uint32 const limit = sAzerothFriendConfig->maxControlledBots;
        for (ObjectGuid const& ownerObjectGuid : ownerGuids)
        {
            Player* owner = sObjectAccessor.FindPlayer(ownerObjectGuid);
            if (!owner || !owner->IsInWorld())
                continue;
            WorldSession* ownerSession = owner->GetSession();
            if (!ownerSession || ownerSession->IsHeadless() || !ownerSession->HasNetworkTransport())
                continue;

            auto owned = AzerothFriendBotAdapter::ListOwnedBots(owner);
            if (owned.empty())
                continue;

            uint32 const ownerGuid = owner->GetObjectGuid().GetCounter();
            uint32 enrolledCount = 0;
            for (auto const& botSummary : owned)
            {
                AzerothFriend::BotControlRecord rec;
                if (sAFLiveState->GetBotControl(botSummary.guid.GetCounter(), rec) && rec.masterGuid == ownerGuid)
                    ++enrolledCount;
            }
            if (limit > 0 && enrolledCount >= limit)
                continue;

            for (int pass = 0; pass < 2; ++pass)
            {
                bool const preferredOnly = (pass == 0);
                for (auto const& botSummary : owned)
                {
                    if (limit > 0 && enrolledCount >= limit)
                        break;
                    if (preferredOnly != sAzerothFriendConfig->IsBotControlled(botSummary.name))
                        continue;

                    Player* bot = sObjectAccessor.FindPlayer(botSummary.guid);
                    if (!bot || !bot->IsInWorld())
                        continue;

                    uint32 const botGuid = botSummary.guid.GetCounter();
                    AzerothFriend::BotControlRecord rec;
                    bool const hasControl = sAFLiveState->GetBotControl(botGuid, rec);
                    if (hasControl && rec.masterGuid == ownerGuid)
                    {
                        std::string const liveBotName = bot->GetName() ? bot->GetName() : "";
                        std::string const liveOwnerName = owner->GetName() ? owner->GetName() : "";
                        if (rec.botName != liveBotName)
                        {
                            std::string const escBotName = AzerothFriendShared::EscapeSqlString(liveBotName);
                            CharacterDatabase.PExecute(
                                "UPDATE azeroth_friend_bots SET bot_name='%s', master_name='%s', "
                                "control_revision=control_revision+1 WHERE bot_guid=%u AND master_guid=%u",
                                escBotName.c_str(),
                                AzerothFriendShared::EscapeSqlString(liveOwnerName).c_str(),
                                botGuid, ownerGuid);
                            rec.botName = liveBotName;
                            ++rec.controlRevision;
                            sAFLiveState->UpsertBotControl(rec);
                            sAFLiveState->RefreshBotControlAsync();
                        }
                        continue;
                    }

                    auto retryIt = _autoEnrollRetry.find(botGuid);
                    if (retryIt != _autoEnrollRetry.end() && retryIt->second.ownerGuid == ownerGuid &&
                        now < retryIt->second.nextRetryAt)
                        continue;

                    // Rebind stale non-zero master_guid rows when the prior owner is offline or no longer owns the bot.
                    if (hasControl && rec.masterGuid != 0 && rec.masterGuid != ownerGuid)
                    {
                        Player* prevOwner = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, rec.masterGuid));
                        std::string prevDenyReason;
                        if (prevOwner && AzerothFriendBotAdapter::VerifyOwnedBot(prevOwner, bot, prevDenyReason))
                            continue;

                        std::string const liveBotName = bot->GetName() ? bot->GetName() : "";
                        std::string const liveOwnerName = owner->GetName() ? owner->GetName() : "";
                        std::string const escBotName = AzerothFriendShared::EscapeSqlString(liveBotName);
                        std::string const escOwnerName = AzerothFriendShared::EscapeSqlString(liveOwnerName);
                        bool reboundInDb = false;
                        if (CharacterDatabase.DirectPExecute(
                                "UPDATE azeroth_friend_bots SET bot_name='%s', master_guid=%u, master_name='%s', "
                                "control_revision=control_revision+1 WHERE bot_guid=%u AND COALESCE(master_guid,0)=%u",
                                escBotName.c_str(), ownerGuid, escOwnerName.c_str(), botGuid, rec.masterGuid))
                        {
                            std::unique_ptr<QueryResult> verifyRes(CharacterDatabase.PQuery(
                                "SELECT COALESCE(master_guid,0), control_revision FROM azeroth_friend_bots WHERE bot_guid=%u",
                                botGuid));
                            if (verifyRes && verifyRes->Fetch()[0].GetUInt32() == ownerGuid)
                            {
                                rec.botName = liveBotName;
                                rec.masterGuid = ownerGuid;
                                rec.controlRevision = verifyRes->Fetch()[1].GetUInt32();
                                sAFLiveState->UpsertBotControl(rec);
                                sAFLiveState->RefreshBotControlAsync();
                                _autoEnrollRetry.erase(botGuid);
                                ++enrolledCount;
                                reboundInDb = true;
                            }
                        }
                        if (reboundInDb)
                            continue;
                    }

                    if (AzerothFriend::EnsureNativeCompanion(owner, bot))
                    {
                        _autoEnrollRetry.erase(botGuid);
                        ++enrolledCount;
                    }
                    else
                    {
                        _autoEnrollRetry[botGuid] = EnrollRetryState{ ownerGuid, now + 15 };
                    }
                }
            }
        }
    }

    struct EnrollRetryState
    {
        uint32 ownerGuid = 0;
        time_t nextRetryAt = 0;
    };

    uint64 _environmentElapsed = 0;
    std::unordered_map<uint32, EnrollRetryState> _autoEnrollRetry;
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
    AzerothFriendLootHistory::RegisterObserver();
    AzerothFriend::RegisterAzerothFriendCommand();
}
