#include "AzerothFriendCompat.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendLiveState.h"

#include "Group/Group.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "ScriptMgr.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_set>

#ifndef HAVE_TORTOISEBOTS
#define HAVE_TORTOISEBOTS 0
#endif

#if HAVE_TORTOISEBOTS
#include "ai/playerbot/BotState.h"
#include "ai/playerbot/PlayerbotAI.h"
#include "ai/playerbot/RandomBotFacade.h"
#include "ai/playerbot/strategy/values/PositionValue.h"
#include "runtime/AltBotService.h"
#include "runtime/BotActivityLease.h"
#include "runtime/BotManager.h"
#include "runtime/ClaimLifecycle.h"
#include "runtime/CommandedGroupQuery.h"
#include "runtime/HireLifecycle.h"
#include "runtime/PlayerbotAIStorage.h"
#endif

namespace AzerothFriendBotAdapter
{

namespace
{

std::string ToLowerAscii(std::string const& value)
{
    std::string out = value;
    for (char& ch : out)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

bool ValidateIssuer(Player* issuer, std::string& denyReason)
{
    if (!issuer || !issuer->IsInWorld())
    {
        denyReason = "Issuer must be an active in-world player.";
        return false;
    }

    WorldSession* session = issuer->GetSession();
    if (!session || session->IsHeadless() || !session->HasNetworkTransport())
    {
        denyReason = "Issuer must have an active network human session.";
        return false;
    }

    if (sScriptMgr.IsBotManaged(issuer))
    {
        denyReason = "Bot-managed sessions cannot control bots.";
        return false;
    }

    return true;
}

#if HAVE_TORTOISEBOTS
bool IsSafeStrategyArg(std::string const& arg)
{
    if (arg.empty() || arg.size() > 64)
        return false;

    for (unsigned char ch : arg)
    {
        if (std::isalnum(ch) || ch == '_' || ch == ' ' || ch == '+' || ch == '-' || ch == ',' || ch == '~')
            continue;
        return false;
    }
    return true;
}

bool IsStrictUnsignedInt(std::string const& value)
{
    if (value.empty() || value.size() > 10)
        return false;
    for (unsigned char ch : value)
    {
        if (!std::isdigit(ch))
            return false;
    }
    return true;
}

std::string EscapeJsonString(std::string const& input)
{
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input)
    {
        switch (ch)
        {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch >= 0x20)
                    out += static_cast<char>(ch);
                break;
        }
    }
    return out;
}
#endif

} // namespace

bool IsBotSupportCompiled()
{
#if HAVE_TORTOISEBOTS
    return true;
#else
    return false;
#endif
}

bool GetActiveStrategiesSummary(Player* bot, std::string& outCombat, std::string& outNonCombat, std::string& outReact)
{
    outCombat.clear();
    outNonCombat.clear();
    outReact.clear();
#if HAVE_TORTOISEBOTS
    if (!bot || !bot->IsInWorld())
        return false;

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
        return false;

    auto join = [ai](BotState state, std::string& output)
    {
        for (auto const name : ai->GetStrategies(state))
        {
            if (!output.empty())
                output += ", ";
            output += name;
        }
    };
    join(BotState::BOT_STATE_COMBAT, outCombat);
    join(BotState::BOT_STATE_NON_COMBAT, outNonCombat);
    join(BotState::BOT_STATE_REACTION, outReact);
    return true;
#else
    (void)bot;
    return false;
#endif
}

bool HasNativeDungeonRun(Player* bot)
{
#if HAVE_TORTOISEBOTS
    return bot && TortoiseBots::BotCommands::BoundRunPlanMap(bot) != 0;
#else
    (void)bot;
    return false;
#endif
}

bool VerifyOwnedBot(Player* issuer, Player* bot, std::string& denyReason)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    denyReason = "TortoiseBots support not compiled.";
    return false;
#else
    if (!ValidateIssuer(issuer, denyReason))
        return false;

    if (!bot || !bot->IsInWorld() || bot->IsBeingTeleported())
    {
        denyReason = "Target bot is not in world or is teleporting.";
        return false;
    }

    WorldSession* botSession = bot->GetSession();
    if (!botSession || !botSession->IsHeadless() || botSession->HasNetworkTransport())
    {
        denyReason = "Target is not a headless bot session.";
        return false;
    }

    auto& botMgr = TortoiseBots::BotManager::Instance();
    if (!botMgr.IsControllableBot(bot))
    {
        denyReason = "Target bot is not controllable.";
        return false;
    }

    ObjectGuid const issuerGuid = issuer->GetObjectGuid();
    ObjectGuid const botGuid = bot->GetObjectGuid();
    WorldSession* issuerSession = issuer->GetSession();
    uint32 const issuerAccountId = issuerSession ? issuerSession->GetAccountId() : 0;
    auto& hireLifecycle = TortoiseBots::HireLifecycle::Instance();
    bool const isHired = hireLifecycle.IsHired(botGuid);
    bool const isHiredByIssuer = isHired && hireLifecycle.GetMaster(botGuid) == issuerGuid;
    if (isHired && !isHiredByIssuer)
    {
        denyReason = "Hired bot master does not match issuer.";
        return false;
    }

    TortoiseBots::BotRecord const* rec = botMgr.FindBot(botGuid);
    if (!rec || rec->lifecycle != TortoiseBots::BotLifecycle::InWorld)
    {
        denyReason = "Target bot is not an active owned BotRecord.";
        return false;
    }

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        denyReason = "Target bot has no PlayerbotAI.";
        return false;
    }

    auto const activity = TortoiseBots::BotActivityLeaseManager::Instance().GetActivity(botGuid.GetCounter());
    if (!isHiredByIssuer && activity == TortoiseBots::BotActivity::Dungeon)
    {
        denyReason = "Target bot is leased to an autonomous dungeon crew.";
        return false;
    }

    if (TortoiseBots::AltBotService::Instance().IsAutonomous(botGuid))
    {
        uint32 const altOwnerAccount = TortoiseBots::AltBotService::Instance().GetOwnerAccount(botGuid.GetCounter());
        uint32 const botOwnerAccount = altOwnerAccount ? altOwnerAccount
            : (rec->ownerAccountId ? rec->ownerAccountId : rec->accountId);
        if (issuerAccountId == 0 || botOwnerAccount != issuerAccountId)
        {
            denyReason = "Target bot is an autonomous alt owned by another account.";
            return false;
        }
    }

    Group* botGroup = bot->GetGroup();
    Group* issuerGroup = issuer->GetGroup();
    bool const sameNonBgRaid = botGroup && !botGroup->isBGGroup() && bot->IsInSameRaidWith(issuer);
    bool const sameOriginalGroup = botGroup && botGroup->isBGGroup() && issuerGroup && issuerGroup->isBGGroup() &&
        bot->GetOriginalGroup() && bot->GetOriginalGroup() == issuer->GetOriginalGroup();
    bool const inIssuerPartyOrRaid = sameNonBgRaid || sameOriginalGroup;
    bool const isInIssuerGroup = inIssuerPartyOrRaid &&
        (ai->GetLiveMaster() == issuer || ai->GetGroupMaster() == issuer);
    bool const isOwnedAccountBot = !rec->random && ai->IsOwnedBot() &&
        (rec->masterGuid == issuerGuid ||
         (issuerAccountId != 0 && (rec->ownerAccountId == issuerAccountId || rec->accountId == issuerAccountId)));
    bool const isClaimedByIssuer = TortoiseBots::ClaimLifecycle::Instance().MayControl(botGuid.GetCounter(), issuer);
    bool const isClaimedWithIssuer = isClaimedByIssuer &&
        (inIssuerPartyOrRaid ||
         (activity == TortoiseBots::BotActivity::PlayerMaster &&
          rec->masterGuid == issuerGuid &&
          ai->GetLiveMaster() == issuer &&
          ai->HasActivePlayerMaster()));

    if (!isHiredByIssuer && !isOwnedAccountBot && !isInIssuerGroup && !isClaimedWithIssuer)
    {
        if (rec->random)
            denyReason = "Target is a free random-pool bot not hired, claimed, or grouped with you.";
        else
            denyReason = "Target bot is not owned by or grouped with issuer.";
        return false;
    }

    if (!isHiredByIssuer && !isInIssuerGroup && !isClaimedWithIssuer && sRandomBotFacade.IsFreeBot(bot))
    {
        denyReason = "Free/random bots cannot be controlled unless hired, claimed, or in your group.";
        return false;
    }

    if (!isInIssuerGroup && !(isClaimedByIssuer && inIssuerPartyOrRaid))
    {
        if (activity != TortoiseBots::BotActivity::PlayerMaster)
        {
            denyReason = "Target bot is not leased to PlayerMaster.";
            return false;
        }

        if (rec->masterGuid != issuerGuid && !isOwnedAccountBot)
        {
            denyReason = "BotRecord master does not match issuer.";
            return false;
        }

        if (ai->GetLiveMaster() != issuer || !ai->HasActivePlayerMaster())
        {
            denyReason = "Live PlayerbotAI master does not match active issuer.";
            return false;
        }
    }

    denyReason.clear();
    return true;
#endif
}

std::vector<OwnedBotSummary> ListOwnedBots(Player* issuer)
{
    std::vector<OwnedBotSummary> results;
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    return results;
#else
    std::string denyReason;
    if (!ValidateIssuer(issuer, denyReason))
        return results;

    std::unordered_set<uint64_t> seen;
    auto tryAppend = [&](Player* candidate)
    {
        if (!candidate)
            return;
        uint64_t const raw = candidate->GetObjectGuid().GetRawValue();
        if (!seen.insert(raw).second)
            return;

        std::string reason;
        if (!VerifyOwnedBot(issuer, candidate, reason))
            return;

        OwnedBotSummary summary;
        summary.guid = candidate->GetObjectGuid();
        summary.name = candidate->GetName();
        summary.alive = candidate->IsAlive();
        summary.inCombat = candidate->IsInCombat();
        results.push_back(std::move(summary));
    };

    if (Group* group = issuer->GetGroup())
    {
        Group* effectiveGroup = group->isBGGroup() ? issuer->GetOriginalGroup() : group;
        if (effectiveGroup)
        {
            for (Group::MemberSlot const& slot : effectiveGroup->GetMemberSlots())
                tryAppend(sObjectAccessor.FindPlayer(slot.guid));
        }
    }

    for (Player* managedBot : TortoiseBots::BotManager::Instance().GetBotsForMaster(issuer->GetObjectGuid()))
        tryAppend(managedBot);

    if (sAFLiveState)
    {
        for (auto const& control : sAFLiveState->GetControlledBots())
        {
            if (control.masterGuid == issuer->GetObjectGuid().GetCounter())
                tryAppend(sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, control.botGuid)));
        }
    }

    return results;
#endif
}

Player* FindOwnedBotByName(Player* issuer, std::string const& name, std::string& denyReason)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)name;
    denyReason = "TortoiseBots support not compiled.";
    return nullptr;
#else
    if (!ValidateIssuer(issuer, denyReason))
        return nullptr;

    if (name.empty())
    {
        denyReason = "Bot name is required.";
        return nullptr;
    }

    std::string const targetLower = ToLowerAscii(name);
    ObjectGuid const issuerGuid = issuer->GetObjectGuid();
    WorldSession* issuerSession = issuer->GetSession();
    uint32 const issuerAccountId = issuerSession ? issuerSession->GetAccountId() : 0;

    auto& botMgr = TortoiseBots::BotManager::Instance();
    auto& hireLifecycle = TortoiseBots::HireLifecycle::Instance();

    std::unordered_set<uint64_t> seen;
    std::string firstDenyReason;
    auto checkCandidate = [&](Player* candidate) -> Player*
    {
        if (!candidate)
            return nullptr;
        ObjectGuid const guid = candidate->GetObjectGuid();
        if (guid == issuerGuid)
            return nullptr;
        if (!seen.insert(guid.GetRawValue()).second)
            return nullptr;
        if (ToLowerAscii(candidate->GetName()) != targetLower)
            return nullptr;

        std::string reason;
        if (VerifyOwnedBot(issuer, candidate, reason))
        {
            denyReason.clear();
            return candidate;
        }
        if (firstDenyReason.empty() && !reason.empty())
            firstDenyReason = std::move(reason);
        return nullptr;
    };

    for (Player* managedBot : botMgr.GetBotsForMaster(issuerGuid))
    {
        if (Player* match = checkCandidate(managedBot))
            return match;
    }

    if (Group* group = issuer->GetGroup())
    {
        Group* effectiveGroup = group->isBGGroup() ? issuer->GetOriginalGroup() : group;
        if (effectiveGroup)
        {
            for (Group::MemberSlot const& slot : effectiveGroup->GetMemberSlots())
            {
                if (Player* match = checkCandidate(sObjectAccessor.FindPlayer(slot.guid)))
                    return match;
            }
        }
    }

    for (Player* liveBot : botMgr.GetAllBots())
    {
        if (!liveBot)
            continue;
        ObjectGuid const botGuid = liveBot->GetObjectGuid();
        TortoiseBots::BotRecord const* rec = botMgr.FindBot(botGuid);
        bool const associated =
            (rec && rec->masterGuid == issuerGuid) ||
            (hireLifecycle.IsHired(botGuid) && hireLifecycle.GetMaster(botGuid) == issuerGuid) ||
            TortoiseBots::ClaimLifecycle::Instance().MayControl(botGuid.GetCounter(), issuer) ||
            (rec && issuerAccountId != 0 &&
                (rec->ownerAccountId == issuerAccountId || (!rec->random && rec->accountId == issuerAccountId)));
        if (!associated)
            continue;
        if (Player* match = checkCandidate(liveBot))
            return match;
    }

    if (sAFLiveState)
    {
        for (auto const& control : sAFLiveState->GetControlledBots())
        {
            if (control.masterGuid != issuerGuid.GetCounter() || ToLowerAscii(control.botName) != targetLower)
                continue;
            Player* candidate = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, control.botGuid));
            if (Player* match = checkCandidate(candidate))
                return match;
            if (!candidate && firstDenyReason.empty())
                firstDenyReason = "The registered companion is not online.";
        }
    }

    denyReason = firstDenyReason.empty() ? "Owned bot not found." : firstDenyReason;
    return nullptr;
#endif
}

bool ExecuteBotAction(Player* issuer, Player* bot, std::string const& action, std::string const& arg, std::string& resultMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer;
    (void)bot;
    (void)action;
    (void)arg;
    resultMessage = "TortoiseBots support not compiled.";
    return false;
#else
    if (!VerifyOwnedBot(issuer, bot, resultMessage))
        return false;

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        resultMessage = "Target bot AI is unavailable.";
        return false;
    }

    std::string const cmd = ToLowerAscii(action);
    if (cmd == "status")
    {
        resultMessage = std::string(bot->GetName()) + ": " +
            (bot->IsAlive() ? "alive" : "dead") + ", " +
            (bot->IsInCombat() ? "in-combat" : "idle") + ".";
        return true;
    }

    if (HasNativeDungeonRun(bot))
    {
        resultMessage = "A native dungeon run controls the companion. Stop that run before issuing Azeroth Friend orders.";
        return false;
    }

    if (!bot->IsAlive() && cmd != "revive" && cmd != "release")
    {
        resultMessage = "Target bot is dead.";
        return false;
    }

    auto syncManualOrderLease = [&](char const* orderReason)
    {
        if (sAFDispatcher)
            sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), orderReason, false);
        if (AzerothFriendBotController::IsBotClaimed(bot))
        {
            if (AzerothFriendAiControl::IsLeased(bot))
                AzerothFriendAiControl::Acquire(bot, 300);
        }
        else if (AzerothFriendAiControl::IsLeased(bot))
        {
            AzerothFriendAiControl::Release(bot, orderReason, true);
        }
    };

    if (cmd == "follow")
    {
        AzerothFriendBotController::CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "follow");
        AzerothFriendHunt::CancelHuntForOrder(bot, "follow order", false);
        syncManualOrderLease("follow order");
        ai->SetMovementStrategy("follow");
        resultMessage = std::string(bot->GetName()) + ": strategy set to follow.";
        return true;
    }

    auto applyStayMode = [&]()
    {
        ai->SetMovementStrategy("stay");
        if (ai::AiObjectContext* ctx = ai->GetAiObjectContext())
        {
            if (auto* posVal = ctx->GetValue<ai::PositionMap&>("position"))
            {
                ai::PositionMap& posMap = posVal->Get();
                posMap["stay"].Set(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetMapId());
                posMap["return"].Set(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetMapId());
                posMap["random"].Reset();
            }
        }
    };

    if (cmd == "stay")
    {
        AzerothFriendBotController::CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendHunt::CancelHuntForOrder(bot, "stay order", false);
        syncManualOrderLease("stay order");
        applyStayMode();
        resultMessage = std::string(bot->GetName()) + ": strategy set to stay.";
        return true;
    }

    if (cmd == "attack")
    {
        if (!arg.empty())
        {
            if (arg.front() == '{')
                return sAFDispatcher->ExecuteManualAction(bot, "attack", arg, resultMessage);
            if (!IsStrictUnsignedInt(arg))
            {
                resultMessage = "Invalid target GUID.";
                return false;
            }
            return sAFDispatcher->ExecuteManualAction(bot, "attack", "{\"guid\":" + arg + "}", resultMessage);
        }
        bool const ok = ai->DoSpecificAction("attack my target");
        resultMessage = ok
            ? (std::string(bot->GetName()) + ": attack my target executed.")
            : (std::string(bot->GetName()) + ": attack my target could not execute.");
        return ok;
    }

    if (cmd == "stop")
    {
        AzerothFriendBotController::CancelPendingNpcInteraction(bot->GetObjectGuid().GetCounter());
        AzerothFriendAiControl::ClearNpcHold(bot, "stop");
        AzerothFriendHunt::CancelHuntForOrder(bot, "stop order", false);
        syncManualOrderLease("stop order");
        ai->DropQueuedMovementOrders();
        applyStayMode();
        ai->StopMoving();
        ai->DoSpecificAction("stay");
        resultMessage = std::string(bot->GetName()) + ": stopped and set to stay.";
        return true;
    }

    if (cmd == "strategy")
    {
        if (!IsSafeStrategyArg(arg))
        {
            resultMessage = "Invalid strategy argument.";
            return false;
        }
        syncManualOrderLease("strategy order");
        ai->ChangeStrategy(arg, BotState::BOT_STATE_ALL);
        resultMessage = std::string(bot->GetName()) + ": strategy updated (" + arg + ").";
        return true;
    }

    if (cmd == "campfire_cook")
    {
        bool const ok = AzerothFriendBotController::CampfireCook(bot);
        resultMessage = std::string(bot->GetName()) + (ok ? ": campfire_cook dispatched." : ": campfire_cook failed.");
        return ok;
    }

    if (cmd == "racial")
    {
        bool const ok = AzerothFriendBotController::UseRacial(bot);
        resultMessage = std::string(bot->GetName()) + (ok ? ": racial dispatched." : ": racial failed.");
        return ok;
    }

    auto extractParamStr = [&](char const* key) -> std::string
    {
        if (arg.empty())
            return "";
        if (arg.front() != '{')
            return arg;
        std::string const pat = std::string("\"") + key + "\"";
        size_t pos = arg.find(pat);
        if (pos == std::string::npos)
            return "";
        pos = arg.find(':', pos + pat.size());
        if (pos == std::string::npos)
            return "";
        size_t q1 = arg.find('"', pos + 1);
        if (q1 == std::string::npos)
            return "";
        size_t q2 = arg.find('"', q1 + 1);
        if (q2 == std::string::npos)
            return "";
        return arg.substr(q1 + 1, q2 - q1 - 1);
    };

    if (cmd == "goto_npc")
        return AzerothFriendBotController::GotoNpc(bot, extractParamStr("name"), resultMessage);
    if (cmd == "goto_player")
        return AzerothFriendBotController::GotoPlayer(bot, extractParamStr("name"), resultMessage);
    if (cmd == "goto_hunt")
        return AzerothFriendBotController::GotoHunt(bot, resultMessage);
    if (cmd == "stance")
        return AzerothFriendBotController::SetStance(bot, extractParamStr("stance"), resultMessage);
    if (cmd == "follow_target")
        return AzerothFriendBotController::FollowTarget(bot, issuer, extractParamStr("target"), resultMessage);
    if (cmd == "disperse")
    {
        std::string const distStr = extractParamStr("distance");
        float dist = 0.0f;
        bool hasDist = false;
        if (!distStr.empty())
        {
            char* endPtr = nullptr;
            dist = std::strtof(distStr.c_str(), &endPtr);
            hasDist = (endPtr && endPtr != distStr.c_str() && *endPtr == '\0');
        }
        return AzerothFriendBotController::Disperse(bot, issuer, dist, hasDist, resultMessage);
    }
    if (cmd == "disperse_disable")
        return AzerothFriendBotController::DisperseDisable(bot, issuer, resultMessage);
    if (cmd == "roam_nearby")
    {
        std::string const radStr = extractParamStr("radius");
        float rad = 0.0f;
        bool hasRad = false;
        if (!radStr.empty())
        {
            char* endPtr = nullptr;
            rad = std::strtof(radStr.c_str(), &endPtr);
            hasRad = (endPtr && endPtr != radStr.c_str() && *endPtr == '\0');
        }
        return AzerothFriendBotController::RoamNearby(bot, rad, hasRad, resultMessage);
    }
    if (cmd == "quest_do")
    {
        uint32 qid = 0;
        if (!arg.empty() && arg.front() != '{' && IsStrictUnsignedInt(arg))
        {
            qid = static_cast<uint32>(std::stoul(arg));
        }
        else if (!arg.empty() && arg.front() == '{')
        {
            size_t pos = arg.find("\"quest_id\"");
            if (pos != std::string::npos)
            {
                pos = arg.find(':', pos + 10);
                if (pos != std::string::npos)
                {
                    while (pos + 1 < arg.size() && !std::isdigit(static_cast<unsigned char>(arg[pos + 1])))
                        ++pos;
                    size_t start = pos + 1;
                    size_t end = start;
                    while (end < arg.size() && std::isdigit(static_cast<unsigned char>(arg[end])))
                        ++end;
                    if (end > start && IsStrictUnsignedInt(arg.substr(start, end - start)))
                        qid = static_cast<uint32>(std::stoul(arg.substr(start, end - start)));
                }
            }
        }
        return AzerothFriendBotController::QuestDo(bot, qid, resultMessage);
    }

    if (AzerothFriendActionRegistry::IsCurated(cmd))
    {
        auto trimArgCopy = [](std::string const& value) -> std::string
        {
            size_t const start = value.find_first_not_of(" \t\r\n");
            if (start == std::string::npos)
                return "";
            size_t const end = value.find_last_not_of(" \t\r\n");
            return value.substr(start, end - start + 1);
        };
        std::string const trimmedArg = trimArgCopy(arg);
        std::string paramsJson = "{}";
        if (cmd == "talk_to")
        {
            if (!trimmedArg.empty())
            {
                if (trimmedArg.front() == '{')
                    paramsJson = trimmedArg;
                else if (IsStrictUnsignedInt(trimmedArg))
                    paramsJson = "{\"guid\":" + trimmedArg + "}";
                else
                    paramsJson = "{\"target\":\"" + EscapeJsonString(trimmedArg) + "\"}";
            }
        }
        else if (cmd == "accept_quest")
        {
            if (trimmedArg.empty())
                paramsJson = "{\"selected\":true}";
            else if (trimmedArg.front() == '{')
                paramsJson = trimmedArg;
            else if (IsStrictUnsignedInt(trimmedArg))
                paramsJson = "{\"id\":" + trimmedArg + "}";
            else
                paramsJson = "{\"query\":\"" + EscapeJsonString(trimmedArg) + "\"}";
        }
        else if (!trimmedArg.empty())
        {
            if (trimmedArg.front() == '{')
            {
                paramsJson = trimmedArg;
            }
            else if (cmd == "turn_in_quest")
            {
                std::istringstream iss(trimmedArg);
                std::string idToken;
                std::string slotToken;
                std::string extraToken;
                if (!(iss >> idToken) || !IsStrictUnsignedInt(idToken) || idToken == "0" ||
                    ((iss >> slotToken) && (!IsStrictUnsignedInt(slotToken) || slotToken == "0" || (iss >> extraToken))))
                {
                    resultMessage = "Invalid numeric argument.";
                    return false;
                }
                paramsJson = slotToken.empty()
                    ? ("{\"id\":" + idToken + "}")
                    : ("{\"id\":" + idToken + ",\"reward_slot\":" + slotToken + "}");
            }
            else if (cmd == "interact" || cmd == "duel_start" || cmd == "wait")
            {
                if (!IsStrictUnsignedInt(trimmedArg))
                {
                    resultMessage = "Invalid numeric argument.";
                    return false;
                }
                std::string const key = (cmd == "wait") ? "seconds" : "guid";
                paramsJson = "{\"" + key + "\":" + trimmedArg + "}";
            }
            else
            {
                std::string const escaped = EscapeJsonString(trimmedArg);
                if (cmd == "cast")
                    paramsJson = "{\"spell\":\"" + escaped + "\"}";
                else if (cmd == "emote")
                    paramsJson = "{\"emote\":\"" + escaped + "\"}";
                else if (cmd == "say")
                    paramsJson = "{\"text\":\"" + escaped + "\"}";
                else if (cmd == "set_action_mode")
                    paramsJson = "{\"mode\":\"" + escaped + "\"}";
                else if (cmd == "goto_service")
                    paramsJson = "{\"service\":\"" + escaped + "\"}";
                else if (cmd == "goto_zone")
                    paramsJson = "{\"zone\":\"" + escaped + "\"}";
                else if (cmd == "playerbot_action")
                    paramsJson = "{\"action\":\"" + escaped + "\"}";
                else if (cmd == "playerbot_command")
                    paramsJson = "{\"command\":\"" + escaped + "\"}";
                else if (cmd == "strategy" || cmd == "talents")
                    paramsJson = "{\"spec\":\"" + escaped + "\"}";
                else if (cmd == "unequip" && IsStrictUnsignedInt(trimmedArg))
                    paramsJson = "{\"slot\":" + trimmedArg + "}";
                else
                    paramsJson = "{\"item\":\"" + escaped + "\"}";
            }
        }
        return sAFDispatcher->ExecuteManualAction(bot, cmd, paramsJson, resultMessage);
    }

    resultMessage = "Unsupported bot action.";
    return false;
#endif
}

} // namespace AzerothFriendBotAdapter
