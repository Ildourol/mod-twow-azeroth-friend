#include "AzerothFriendAutopilot.h"
#include "AzerothFriendPostureSelector.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendAutopilotSchema.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendBuffs.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendErrands.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendProgress.h"
#include "AzerothFriendRoute.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendStrategy.h"
#include "AzerothFriendTravel.h"

#include "ObjectAccessor.h"
#include "Objects/Creature.h"
#include "Objects/Item.h"
#include "Objects/Player.h"
#include "QuestDef.h"
#include "WorldSession.h"

#include <atomic>
#include <ctime>
#include <mutex>
#include <unordered_map>

namespace
{
    std::atomic<bool> g_autopilotEnable{ false };
    std::atomic<bool> g_autopilotLoaded{ false };
    uint32_t          g_sweepTimer = 0;

    struct EnrolledBotState
    {
        uint64_t guid = 0;
        std::string name;
        uint8_t level = 0;
        uint8_t cls = 0;
        std::string zone;
        std::string doing;
        AutopilotErrand errand;
    };

    std::mutex g_stateMutex;
    std::unordered_map<uint64_t, EnrolledBotState> g_enrolled;
}

void Autopilot_LoadConfig()
{
    g_autopilotEnable.store(AzerothFriendCompat::GetConfigBool("AzerothFriend.Autopilot.Enable", false), std::memory_order_relaxed);
    AzerothFriendErrands::LoadConfig();
    AzerothFriendTravel::LoadConfig();
    AzerothFriendRoute::LoadConfig();
}

void Autopilot_Load()
{
    if (!g_autopilotEnable.load(std::memory_order_relaxed))
        return;

    if (sAzerothFriendConfig->sqlCompatibilityMode)
        AzerothFriendAutopilotSchema::EnsureTables();
    AzerothFriendStrategy::Register();
    g_autopilotLoaded.store(true, std::memory_order_relaxed);
}

void Autopilot_Update(uint32_t diff)
{
    if (!Autopilot_IsActive())
        return;

#if HAVE_TORTOISEBOTS
    g_sweepTimer += diff;
    if (g_sweepTimer < 1000)
        return;
    g_sweepTimer = 0;

    uint32_t const now = static_cast<uint32_t>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(g_stateMutex);
    for (auto it = g_enrolled.begin(); it != g_enrolled.end();)
    {
        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(it->first));
        PlayerbotAI* ai = bot ? PlayerbotAIStorage::Instance().GetAI(bot) : nullptr;
        std::string denyReason;
        if (!bot || !ai || !AzerothFriendBotAdapter::VerifyOwnedBot(ai->GetLiveMaster(), bot, denyReason))
        {
            AzerothFriendStrategy::SetBotEnrolled(it->first, false);
            it = g_enrolled.erase(it);
            continue;
        }

        if (AzerothFriendBotController::IsBotClaimed(bot))
        {
            ++it;
            continue;
        }

        if (it->second.errand.active)
        {
            AutopilotErrandUpdate const upd = AzerothFriendErrands::UpdateErrand(bot, ai, it->second.errand, now);
            if (!upd.note.empty())
                it->second.doing = upd.note;
        }
        ++it;
    }
#else
    (void)diff;
#endif
}

void Autopilot_SaveAll()
{
    if (sAzerothFriendConfig->sqlCompatibilityMode)
        AzerothFriendProgress::Flush(500, 300);
}

void Autopilot_Off()
{
    std::lock_guard<std::mutex> lock(g_stateMutex);
    for (auto const& kv : g_enrolled)
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(kv.first)))
            AzerothFriendStrategy::AutopilotStrategy_Remove(bot);
    }
    g_enrolled.clear();
    AzerothFriendStrategy::ClearEnrolledBots();
    g_autopilotLoaded.store(false, std::memory_order_relaxed);
}

bool Autopilot_IsActive()
{
    return g_autopilotEnable.load(std::memory_order_relaxed) &&
           g_autopilotLoaded.load(std::memory_order_relaxed) &&
           AzerothFriendBotAdapter::IsBotSupportCompiled();
}

std::vector<std::string> Autopilot_InactiveReasons()
{
    std::vector<std::string> reasons;
    if (!g_autopilotEnable.load(std::memory_order_relaxed))
        reasons.emplace_back("AzerothFriend.Autopilot.Enable = 0");
    if (!AzerothFriendBotAdapter::IsBotSupportCompiled())
        reasons.emplace_back("HAVE_TORTOISEBOTS = 0");
    if (!g_autopilotLoaded.load(std::memory_order_relaxed))
        reasons.emplace_back("Autopilot_Load not run");
    return reasons;
}

bool Autopilot_MonitorCommand(Player* gm, std::string const& sub, std::string const& name)
{
    if (!gm || !gm->IsInWorld() || !gm->GetSession() ||
        gm->GetSession()->IsHeadless() || !gm->GetSession()->HasNetworkTransport())
        return false;

    if (!Autopilot_IsActive())
        return false;

    std::string denyReason;
    Player* bot = AzerothFriendBotAdapter::FindOwnedBotByName(gm, name, denyReason);
    if (!bot || !AzerothFriendBotAdapter::VerifyOwnedBot(gm, bot, denyReason))
        return false;

    uint64_t const raw = bot->GetObjectGuid().GetRawValue();
    uint32_t const low = bot->GetObjectGuid().GetCounter();

    if (sub == "replan")
    {
        AzerothFriendBotQueue::PurgeForGuid(bot->GetObjectGuid());
        sAFDispatcher->InterruptBotPlan(low, "monitor replan", false);
        AzerothFriendAiControl::Release(bot, "monitor replan");
        AzerothFriendShared::InvalidateControl(bot);
#if HAVE_TORTOISEBOTS
        PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
        std::lock_guard<std::mutex> lock(g_stateMutex);
        auto it = g_enrolled.find(raw);
        if (it != g_enrolled.end())
        {
            if (ai)
                AzerothFriendErrands::StopErrand(ai, it->second.errand);
            it->second.doing = "replan requested (local state cleared)";
        }
#endif
        AzerothFriendProgress::QueueEvent(raw, "replan", "monitor replan");
        return true;
    }

    if (sub == "on")
    {
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            EnrolledBotState& st = g_enrolled[raw];
            st.guid  = raw;
            st.name  = bot->GetName();
            st.level = static_cast<uint8_t>(bot->GetLevel());
            st.cls   = static_cast<uint8_t>(bot->GetClass());
            st.zone  = AzerothFriendProgress::ZoneName(bot->GetZoneId());
            st.doing = "enrolled";
        }
        AzerothFriendStrategy::SetBotEnrolled(raw, true);
        AzerothFriendStrategy::AutopilotStrategy_Apply(bot);
        return true;
    }

    if (sub == "off")
    {
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            g_enrolled.erase(raw);
        }
        AzerothFriendStrategy::SetBotEnrolled(raw, false);
        AzerothFriendStrategy::AutopilotStrategy_Remove(bot);
        return true;
    }

    return false;
}

std::string Autopilot_ChatContext(Player* bot)
{
    if (!bot)
        return "";
    return AzerothFriendErrands::DescribeSurroundings(bot, true);
}

int Autopilot_RequestMode(Player* bot, Player* player)
{
    std::string denyReason;
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(player, bot, denyReason))
        return 0;
    return 1;
}

void Autopilot_NotePlayerRequest(uint64_t botGuid, uint64_t /*playerGuid*/, std::string const& what, std::string const& words)
{
    AzerothFriendProgress::QueueEvent(botGuid, "request", what + ": " + words);
}

void Autopilot_NoteWhisper(Player* from, Player* to, std::string const& text)
{
    if (!from || !to)
        return;
    std::string denyReason;
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(from, to, denyReason))
        return;
    AzerothFriendProgress::QueueEvent(to->GetObjectGuid().GetRawValue(), "whisper", text);
}

std::vector<ChatCommand> const& Autopilot_CommandTable()
{
    static std::vector<ChatCommand> const empty;
    return empty;
}

std::vector<AutopilotMonitorRow> Autopilot_MonitorList()
{
    std::vector<AutopilotMonitorRow> rows;
    std::lock_guard<std::mutex> lock(g_stateMutex);
    for (auto const& kv : g_enrolled)
    {
        AutopilotMonitorRow r;
        r.guid  = kv.second.guid;
        r.name  = kv.second.name;
        r.level = kv.second.level;
        r.cls   = kv.second.cls;
        r.zone  = kv.second.zone;
        r.tier  = "owned";
        r.state = "active";
        r.doing = kv.second.doing;
        rows.push_back(std::move(r));
    }
    return rows;
}

bool Autopilot_MonitorPage(Player* bot, std::string const& page, std::vector<std::string>& lines)
{
    if (!bot)
        return false;

    if (page == "events" || page == "diary")
    {
        auto const events = AzerothFriendProgress::LoadEvents(bot->GetObjectGuid().GetRawValue(), 10);
        for (auto const& ev : events)
            lines.push_back(fmt::format("[{}] {}: {}", ev.at, ev.type, ev.detail));
        auto const snaps = AzerothFriendProgress::LoadSnapshots(bot->GetObjectGuid().GetRawValue(), 0, 10);
        std::string const summary = AzerothFriendProgress::Summarize(snaps);
        if (!summary.empty())
            lines.push_back(summary);
        return true;
    }

    lines.push_back(AzerothFriendErrands::DescribeSurroundings(bot, false));
    return true;
}

AutopilotPlayerScript::AutopilotPlayerScript()
    : PlayerScript("AutopilotPlayerScript", {
        PLAYERHOOK_ON_LOGIN,
        PLAYERHOOK_ON_LOGOUT,
        PLAYERHOOK_ON_CREATURE_KILL,
        PLAYERHOOK_ON_PVP_KILL,
        PLAYERHOOK_ON_PLAYER_JUST_DIED,
        PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST,
        PLAYERHOOK_ON_LEVEL_CHANGED,
        PLAYERHOOK_ON_LOOT_ITEM,
        PLAYERHOOK_ON_DELETE
    })
{
}

void AutopilotPlayerScript::OnLogin(Player* player)
{
    if (!player || !player->GetSession())
        return;

    if (!player->GetSession()->IsHeadless())
    {
        // Human login/reclaim: purge any bot queue/lease/enrollment state keyed to this GUID.
        sAFPostureSelector->ClearBot(player->GetObjectGuid().GetCounter());
        uint64_t const raw = player->GetObjectGuid().GetRawValue();
        AzerothFriendBotQueue::PurgeForGuid(player->GetObjectGuid());
        AzerothFriendBotController::PurgeClaimForGuid(player->GetObjectGuid());
        AzerothFriendAiControl::Release(player, "human reclaim");
        AzerothFriendStrategy::SetBotEnrolled(raw, false);
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_enrolled.erase(raw);
    }
}

void AutopilotPlayerScript::OnLogout(Player* player)
{
    if (!player)
        return;

    uint32 const counter = player->GetObjectGuid().GetCounter();
    sAFPostureSelector->ClearBot(counter);
    if (sAFEnvironment)
        sAFEnvironment->ClearBot(counter);
    uint64_t const raw = player->GetObjectGuid().GetRawValue();
    ClearBot(raw);
    AzerothFriendBotQueue::PurgeForGuid(player->GetObjectGuid());
    AzerothFriendBotController::PurgeClaimForGuid(player->GetObjectGuid());
    AzerothFriendAiControl::Release(player, "logout");
    AzerothFriendStrategy::SetBotEnrolled(raw, false);
    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_enrolled.erase(raw);
}

void AutopilotPlayerScript::OnCreatureKill(Player* killer, Creature* victim)
{
    if (!killer || !victim)
        return;
    uint64_t const raw = killer->GetObjectGuid().GetRawValue();
    if (AzerothFriendStrategy::IsBotEnrolled(raw))
        AzerothFriendProgress::QueueEvent(raw, "kill", victim->GetName());
}

void AutopilotPlayerScript::OnPVPKill(Player* killer, Player* killed)
{
    if (!killer || !killed)
        return;
    uint64_t const raw = killer->GetObjectGuid().GetRawValue();
    if (AzerothFriendStrategy::IsBotEnrolled(raw))
        AzerothFriendProgress::QueueEvent(raw, "pvp", killed->GetName());
}

void AutopilotPlayerScript::OnPlayerJustDied(Player* player)
{
    if (!player)
        return;
    uint64_t const raw = player->GetObjectGuid().GetRawValue();
    if (AzerothFriendStrategy::IsBotEnrolled(raw))
        AzerothFriendProgress::QueueEvent(raw, "death", AzerothFriendProgress::ZoneName(player->GetZoneId()));
}

void AutopilotPlayerScript::OnPlayerCompleteQuest(Player* player, Quest const* quest)
{
    if (!player || !quest)
        return;
    uint64_t const raw = player->GetObjectGuid().GetRawValue();
    if (AzerothFriendStrategy::IsBotEnrolled(raw))
        AzerothFriendProgress::QueueEvent(raw, "quest", quest->GetTitle());
}

void AutopilotPlayerScript::OnLevelChanged(Player* player, uint8 oldLevel)
{
    (void)oldLevel;
    if (!player)
        return;
    uint64_t const raw = player->GetObjectGuid().GetRawValue();
    if (AzerothFriendStrategy::IsBotEnrolled(raw))
    {
        AzerothFriendProgress::QueueEvent(raw, "level", std::to_string(player->GetLevel()));
        AzerothFriendProgress::QueueSnapshot(AzerothFriendProgress::Capture(player));
    }
}

void AutopilotPlayerScript::OnLootItem(Player* player, Item* item, uint32 count, ObjectGuid /*lootGuid*/)
{
    (void)count;
    if (!player || !item)
        return;
}

void AutopilotPlayerScript::OnDelete(ObjectGuid guid, uint32 /*accountId*/)
{
    sAFPostureSelector->ClearBot(guid.GetCounter());
    AzerothFriendBotController::PurgeClaimForGuid(guid);
    AzerothFriendProfessions::ClearBot(guid.GetCounter());
    AzerothFriendHunt::ClearBot(guid.GetCounter());
    AzerothFriendNavHops::ClearBot(guid.GetCounter());
    AzerothFriendProgress::Forget(guid.GetRawValue());
}

AutopilotGuildScript::AutopilotGuildScript()
    : GuildScript("AutopilotGuildScript")
{
}
