#include "AzerothFriendCommand.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendEnvironment.h"
#include "AzerothFriendLiveState.h"
#include "AzerothFriendShared.h"
#include "AzerothFriendSnapshotMemory.h"
#include "Chat/Chat.h"
#include "Database/DatabaseEnv.h"
#include "Group/Group.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "World.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    bool gCommandRegistered = false;

    std::string ToLowerAscii(std::string value)
    {
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
    }

    std::string TakeWord(std::string& input)
    {
        size_t const begin = input.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos)
        {
            input.clear();
            return "";
        }
        size_t const end = input.find_first_of(" \t\r\n", begin);
        std::string word = input.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        input = (end == std::string::npos) ? "" : input.substr(end + 1);
        return word;
    }

    std::string TrimCopy(std::string const& input)
    {
        size_t const begin = input.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos)
            return "";
        size_t const end = input.find_last_not_of(" \t\r\n");
        return input.substr(begin, end - begin + 1);
    }

    bool IsModuleEnabled()
    {
        return sAzerothFriendConfig->enable || AzerothFriendCompat::GetConfigBool("AzerothFriend.Enable", false);
    }

    bool ValidateNetworkedInWorldPlayer(ChatHandler* handler, char const* cmdName, WorldSession*& sessionOut, Player*& playerOut)
    {
        if (!handler)
            return false;

        sessionOut = handler->GetSession();
        if (!sessionOut)
        {
            handler->PSendSysMessage("Command '%s' cannot be used from the console.", cmdName);
            return false;
        }

        if (sessionOut->IsHeadless() || !sessionOut->HasNetworkTransport())
        {
            handler->PSendSysMessage("Command '%s' is available only to active networked human players.", cmdName);
            return false;
        }

        playerOut = sessionOut->GetPlayer();
        if (!playerOut || !playerOut->IsInWorld() || playerOut->GetSession() != sessionOut)
        {
            handler->PSendSysMessage("Command '%s' requires an active in-world player character.", cmdName);
            return false;
        }

        return true;
    }

    bool ValidateDeveloperSession(ChatHandler* handler, char const* cmdName, bool requireNetworkedInWorld, WorldSession*& sessionOut, Player*& playerOut)
    {
        if (!handler)
            return false;

        sessionOut = handler->GetSession();
        if (!sessionOut)
        {
            handler->PSendSysMessage("Command '%s' cannot be used from the console.", cmdName);
            return false;
        }

        if (sessionOut->GetSecurity() < SEC_DEVELOPER)
        {
            handler->SendSysMessage("You do not have permission to use this command.");
            return false;
        }

        if (requireNetworkedInWorld && (sessionOut->IsHeadless() || !sessionOut->HasNetworkTransport()))
        {
            handler->PSendSysMessage("Command '%s' requires an active network session.", cmdName);
            return false;
        }

        playerOut = sessionOut->GetPlayer();
        if (!playerOut || (requireNetworkedInWorld && !playerOut->IsInWorld()))
        {
            handler->PSendSysMessage(requireNetworkedInWorld
                ? "Command '%s' requires an active in-world player character."
                : "Command '%s' requires an active in-game player character.", cmdName);
            return false;
        }

        return true;
    }

    Player* ResolveVerifiedOwnedBot(ChatHandler* handler, Player* issuer, std::string const& botName, std::string& denyReason)
    {
        Player* bot = AzerothFriendBotAdapter::FindOwnedBotByName(issuer, botName, denyReason);
        if (!bot)
            return nullptr;

        if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, denyReason) ||
            !AzerothFriendShared::CanControl(issuer, bot))
        {
            if (denyReason.empty())
                denyReason = "Conjunctive human-master ownership check failed.";
            return nullptr;
        }

        return bot;
    }

    char const* ClassifyPartyContext(Player const* player)
    {
        Group const* group = player->GetGroup();
        if (!group)
            return "solo";
        if (group->isBGGroup())
            return "battleground";
        if (group->isRaidGroup())
            return "raid";
        return "party";
    }

    char const* GetFixedGuideAdvice(char const* context)
    {
        if (std::strcmp(context, "battleground") == 0)
            return "Azeroth Friend Guide [battleground]: You are in a battleground. Prioritize map objectives, callouts, and coordinated team pushes.";
        if (std::strcmp(context, "raid") == 0)
            return "Azeroth Friend Guide [raid]: You are in a raid. Follow raid assignments, positioning calls, and encounter readiness checks.";
        if (std::strcmp(context, "party") == 0)
            return "Azeroth Friend Guide [party]: You are in a party. Coordinate pull order, crowd control, and healer mana with your group.";
        return "Azeroth Friend Guide [solo]: You are currently solo. Use solo pacing, clear pulls, and safe recovery between encounters.";
    }

    bool HandleStatus(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend", false, session, player))
            return handler != nullptr;

        bool const enabled = IsModuleEnabled();
        bool const botCtrl = AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false);
        bool const botCompiled = AzerothFriendBotAdapter::IsBotSupportCompiled();

        handler->PSendSysMessage("Azeroth Friend: [%s]", enabled ? "Enabled" : "Disabled");
        handler->PSendSysMessage("Bot Integration: [%s] (Compiled: %s, BotControl: %s)",
            (botCompiled && botCtrl) ? "Active" : "Disabled",
            botCompiled ? "Yes" : "No",
            botCtrl ? "Enabled" : "Disabled");
        handler->PSendSysMessage("Debug: [%s] | Snapshots: %u | QueueMaxPerPlayer: %d",
            sAzerothFriendConfig->debug ? "ON" : "OFF",
            AzerothFriend::SnapshotMemory::Instance().GetTotalSnapshots(),
            AzerothFriendCompat::GetConfigInt32("AzerothFriend.QueueMaxPerPlayer", 8));
        return true;
    }

    bool HandleContext(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend context", true, session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend Context: %s", ClassifyPartyContext(player));
        return true;
    }

    bool HandleGuide(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend guide", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        handler->SendSysMessage(GetFixedGuideAdvice(ClassifyPartyContext(player)));
        return true;
    }

    bool HandleBots(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend bots", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::vector<AzerothFriendBotAdapter::OwnedBotSummary> const bots = AzerothFriendBotAdapter::ListOwnedBots(player);
        if (bots.empty())
        {
            handler->SendSysMessage("Azeroth Friend Bots: none verified under your current human ownership.");
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend Bots (%u):", static_cast<unsigned>(bots.size()));
        for (AzerothFriendBotAdapter::OwnedBotSummary const& b : bots)
        {
            handler->PSendSysMessage(" - %s [%s, %s]",
                b.name.c_str(),
                b.alive ? "Alive" : "Dead",
                b.inCombat ? "Combat" : "Idle");
        }
        return true;
    }

    bool HandleBotAction(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend bot", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const action = TakeWord(input);
        std::string const actionArg = TrimCopy(input);
        if (botName.empty() || action.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend bot <name> <status|follow|stay|attack|stop|strategy> [arg]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        int32 const rawMax = AzerothFriendCompat::GetConfigInt32("AzerothFriend.QueueMaxPerPlayer", 8);
        std::size_t const maxPerPlayer = static_cast<std::size_t>(std::max<int32>(1, std::min<int32>(32, rawMax)));
        std::string queueErr;
        if (!AzerothFriendBotQueue::Enqueue(bot->GetObjectGuid(), player->GetObjectGuid(), action, actionArg, maxPerPlayer, queueErr))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", queueErr.c_str());
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend [Queued]: %s -> %s", bot->GetName(), action.c_str());
        return true;
    }

    bool HandleMode(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend mode", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const modeRaw = ToLowerAscii(TakeWord(input));
        if (botName.empty() || (modeRaw != "combat" && modeRaw != "travel" && modeRaw != "idle" && modeRaw != "social"))
        {
            handler->SendSysMessage("Syntax: .azerothfriend mode <botName> <combat|travel|idle|social>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        std::ostringstream sql;
        sql << "UPDATE azeroth_friend_bots SET action_mode = '" << AzerothFriendShared::EscapeSqlString(modeRaw)
            << "', control_revision = control_revision + 1 WHERE bot_guid = " << bot->GetObjectGuid().GetCounter();
        CharacterDatabase.Execute(sql.str().c_str());
        AzerothFriendShared::InvalidateControl(bot, false);

        handler->PSendSysMessage("Azeroth Friend [Mode]: %s -> %s", bot->GetName(), modeRaw.c_str());
        return true;
    }

    bool HandleGoal(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend goal", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const goalText = TrimCopy(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend goal <botName> [goalText|clear]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        if (goalText.empty())
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
                ("SELECT COALESCE(current_goal,''), COALESCE(goal_status,'paused') FROM azeroth_friend_bots WHERE bot_guid = " + std::to_string(botGuid)).c_str()));
            if (res)
            {
                Field* f = res->Fetch();
                handler->PSendSysMessage("Azeroth Friend [Goal]: %s (%s) -> %s", bot->GetName(), f[1].GetString(), f[0].GetString());
            }
            else
            {
                handler->PSendSysMessage("Azeroth Friend [Goal]: %s has no persisted goal record.", bot->GetName());
            }
            return true;
        }

        std::string const newGoal = (ToLowerAscii(goalText) == "clear") ? "" : goalText;
        std::ostringstream sql;
        sql << "UPDATE azeroth_friend_bots SET current_goal = '" << AzerothFriendShared::EscapeSqlString(newGoal)
            << "', goal_status = '" << (newGoal.empty() ? "paused" : "active")
            << "', control_revision = control_revision + 1 WHERE bot_guid = " << botGuid;
        CharacterDatabase.Execute(sql.str().c_str());
        AzerothFriendShared::InvalidateControl(bot, false);

        handler->PSendSysMessage("Azeroth Friend [Goal]: %s -> %s", bot->GetName(), newGoal.empty() ? "(cleared)" : newGoal.c_str());
        return true;
    }

    bool HandleAutonomy(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend autonomy", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const stateArg = ToLowerAscii(TakeWord(input));
        if (botName.empty() || (stateArg != "on" && stateArg != "off" && stateArg != "status" && !stateArg.empty()))
        {
            handler->SendSysMessage("Syntax: .azerothfriend autonomy <botName> <on|off|status>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        if (stateArg.empty() || stateArg == "status")
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
                ("SELECT autonomy_enabled FROM azeroth_friend_bots WHERE bot_guid = " + std::to_string(botGuid)).c_str()));
            bool const active = res && res->Fetch()[0].GetBool();
            handler->PSendSysMessage("Azeroth Friend [Autonomy]: %s -> %s", bot->GetName(), active ? "ON" : "OFF");
            return true;
        }

        bool const enableAutonomy = (stateArg == "on");
        std::ostringstream sql;
        sql << "UPDATE azeroth_friend_bots SET autonomy_enabled = " << (enableAutonomy ? 1 : 0)
            << ", control_revision = control_revision + 1 WHERE bot_guid = " << botGuid;
        CharacterDatabase.Execute(sql.str().c_str());
        AzerothFriendShared::InvalidateControl(bot, false);

        handler->PSendSysMessage("Azeroth Friend [Autonomy]: %s -> %s", bot->GetName(), enableAutonomy ? "ON" : "OFF");
        return true;
    }

    bool HandleAutopilot(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend autopilot", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const modeArg = ToLowerAscii(TakeWord(input));
        if (botName.empty() || (modeArg != "on" && modeArg != "off" && modeArg != "auto" && modeArg != "status" && !modeArg.empty()))
        {
            handler->SendSysMessage("Syntax: .azerothfriend autopilot <botName> <on|off|auto|status>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        if (modeArg.empty() || modeArg == "status")
        {
            std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
                ("SELECT mode FROM azeroth_friend_autopilot WHERE bot_guid = " + std::to_string(botGuid)).c_str()));
            uint8 const modeVal = res ? res->Fetch()[0].GetUInt8() : 0;
            char const* label = (modeVal == 1) ? "ON" : (modeVal == 2 ? "OFF" : "AUTO");
            handler->PSendSysMessage("Azeroth Friend [Autopilot]: %s -> %s", bot->GetName(), label);
            return true;
        }

        uint8 const modeVal = (modeArg == "on") ? 1 : (modeArg == "off" ? 2 : 0);
        std::ostringstream sql;
        sql << "INSERT INTO azeroth_friend_autopilot (bot_guid, mode) VALUES (" << botGuid << ", " << uint32(modeVal)
            << ") ON DUPLICATE KEY UPDATE mode = VALUES(mode)";
        CharacterDatabase.Execute(sql.str().c_str());

        handler->PSendSysMessage("Azeroth Friend [Autopilot]: %s -> %s", bot->GetName(), ToLowerAscii(modeArg).c_str());
        return true;
    }

    bool HandleDebug(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend debug", false, session, player))
            return handler != nullptr;

        std::string input = args ? args : "";
        std::string const stateArg = ToLowerAscii(TakeWord(input));
        if (stateArg == "on")
            sAzerothFriendConfig->debug = true;
        else if (stateArg == "off")
            sAzerothFriendConfig->debug = false;
        else if (!stateArg.empty() && stateArg != "status")
        {
            handler->SendSysMessage("Syntax: .azerothfriend debug <on|off|status>");
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend Debug: [%s]", sAzerothFriendConfig->debug ? "ON" : "OFF");
        return true;
    }

    bool HandleReload(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend reload", false, session, player))
            return handler != nullptr;

        sWorld.LoadConfigSettings(true);
        sAzerothFriendConfig->Load();
        handler->PSendSysMessage("Azeroth Friend config reloaded. Enable=[%s] BotControl=[%s]",
            IsModuleEnabled() ? "1" : "0",
            AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false) ? "1" : "0");
        return true;
    }

    bool HandleClaim(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend claim", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend claim <botName>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        sAFDispatcher->InterruptBotPlan(botGuid, "Owner claimed bot", false);
        if (!AzerothFriendBotController::ClaimBot(bot))
        {
            handler->SendSysMessage("Azeroth Friend could not claim the companion.");
            return true;
        }
        CharacterDatabase.PExecute("UPDATE azeroth_friend_bots SET bridge_enabled=0, autonomy_enabled=0, "
            "control_revision=control_revision+1 WHERE bot_guid=%u", botGuid);
        sAFLiveState->RequestFullRefresh(botGuid);
        sAFLiveState->RefreshBotControlAsync();
        handler->PSendSysMessage("Azeroth Friend [Claimed]: %s (bridge disconnected, autonomy paused).", bot->GetName());
        return true;
    }

    bool HandleRelease(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend release", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend release <botName>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        AzerothFriendBotController::ReleaseBot(bot);
        CharacterDatabase.PExecute("UPDATE azeroth_friend_bots SET bridge_enabled=1, autonomy_enabled=0, "
            "control_revision=control_revision+1 WHERE bot_guid=%u", botGuid);
        sAFLiveState->RequestFullRefresh(botGuid);
        sAFLiveState->RefreshBotControlAsync();
        handler->PSendSysMessage("Azeroth Friend [Released]: %s (bridge connected).", bot->GetName());
        return true;
    }

    bool HandleSuggest(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend suggest", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string scope = ToLowerAscii(TakeWord(input));
        if (scope.empty())
            scope = "both";
        if (botName.empty() || !TrimCopy(input).empty() ||
            (scope != "both" && scope != "short" && scope != "long" && scope != "actions"))
        {
            handler->SendSysMessage("Syntax: .azerothfriend suggest <botName> [both|short|long|actions]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s",
                denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        uint32 const ownerGuid = player->GetObjectGuid().GetCounter();
        AzerothFriend::BotControlRecord control;
        if (!sAFLiveState->GetBotControl(botGuid, control) || !control.enabled || !control.bridgeEnabled ||
            control.masterGuid != ownerGuid ||
            (!sAzerothFriendConfig->sqlCompatibilityMode && !sAFLiveState->GetStatus().bridgeAuthorized))
        {
            handler->SendSysMessage("Azeroth Friend suggestions require an active bridge and an enrolled companion.");
            return true;
        }

        std::string ownerName = player->GetName();
        CharacterDatabase.escape_string(ownerName);
        bool const submitted = CharacterDatabase.PExecute(
            "INSERT INTO azeroth_friend_events (bot_guid,event_type,priority,source_guid,source_name,payload_json,status) "
            "SELECT bot_guid,'player_command',1,master_guid,'%s',"
            "CONCAT('{\"text\":\"suggest %s\",\"channel\":\"whisper\",\"request_revision\":',control_revision,'}'),'pending' "
            "FROM azeroth_friend_bots WHERE bot_guid=%u AND master_guid=%u AND enabled=1 AND bridge_enabled=1 "
            "AND control_revision=%u", ownerName.c_str(), scope.c_str(), botGuid, ownerGuid, control.controlRevision);
        handler->SendSysMessage(submitted ? "Azeroth Friend submitted the suggestion request."
                                          : "Azeroth Friend could not submit the suggestion request.");
        return true;
    }

    bool HandleInspect(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend inspect", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        if (botName.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend inspect <botName>");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        sAFEnvironment->BroadcastTelemetry(bot, player);
        handler->PSendSysMessage("Azeroth Friend [Inspect]: Telemetry dispatched for %s.", bot->GetName());
        return true;
    }

    bool HandleThinking(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend thinking", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const cadence = ToLowerAscii(TakeWord(input));
        if (!cadence.empty() && cadence != "status")
        {
            if (cadence != "low" && cadence != "normal" && cadence != "high")
            {
                handler->SendSysMessage("Syntax: .azerothfriend thinking [low|normal|high|status]");
                return true;
            }
            sAzerothFriendConfig->SetThinkingCadence(cadence);
        }

        handler->PSendSysMessage("Azeroth Friend Thinking Cadence: %s (%us)",
            sAzerothFriendConfig->thinkingCadence.c_str(),
            sAzerothFriendConfig->GetThinkingCadenceSeconds());
        return true;
    }

    bool HandleCatalog(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend catalog", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        std::string input = args ? args : "";
        std::string const actionName = TakeWord(input);
        if (!actionName.empty())
        {
            if (AzerothFriendActionRegistry::ActionInfo const* info = AzerothFriendActionRegistry::Find(actionName))
            {
                handler->PSendSysMessage("Action '%s' [%s | %s]: %s",
                    info->name.c_str(), info->category.c_str(), info->authority.c_str(), info->description.c_str());
            }
            else
            {
                handler->PSendSysMessage("Unknown curated action '%s'.", actionName.c_str());
            }
            return true;
        }

        std::vector<AzerothFriendActionRegistry::ActionInfo> const& list = AzerothFriendActionRegistry::Curated();
        handler->PSendSysMessage("Azeroth Friend Curated Actions (%u):", static_cast<unsigned>(list.size()));
        for (size_t i = 0; i < list.size() && i < 15; ++i)
            handler->PSendSysMessage(" - %s (%s)", list[i].name.c_str(), list[i].authority.c_str());
        return true;
    }

    bool HandleRun(ChatHandler* handler, char* args)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend run", session, player))
            return handler != nullptr;

        if (!IsModuleEnabled())
        {
            handler->SendSysMessage("Azeroth Friend is disabled (AzerothFriend.Enable = 0).");
            return true;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() || !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            handler->SendSysMessage("Azeroth Friend bot integration is disabled.");
            return true;
        }

        std::string input = args ? args : "";
        std::string const botName = TakeWord(input);
        std::string const action = TakeWord(input);
        std::string const actionArg = TrimCopy(input);
        if (botName.empty() || action.empty())
        {
            handler->SendSysMessage("Syntax: .azerothfriend run <botName> <action> [arg]");
            return true;
        }

        std::string denyReason;
        Player* bot = ResolveVerifiedOwnedBot(handler, player, botName, denyReason);
        if (!bot)
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", denyReason.empty() ? "Owned bot not found." : denyReason.c_str());
            return true;
        }

        AzerothFriendShared::InvalidateControl(bot);
        sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "Owner run command", false);
        int32 const rawMax = AzerothFriendCompat::GetConfigInt32("AzerothFriend.QueueMaxPerPlayer", 8);
        std::size_t const maxPerPlayer = static_cast<std::size_t>(std::max<int32>(1, std::min<int32>(32, rawMax)));
        std::string queueErr;
        if (!AzerothFriendBotQueue::Enqueue(bot->GetObjectGuid(), player->GetObjectGuid(), action, actionArg, maxPerPlayer, queueErr))
        {
            handler->PSendSysMessage("Azeroth Friend [Denied]: %s", queueErr.c_str());
            return true;
        }

        handler->PSendSysMessage("Azeroth Friend [Queued]: %s -> %s", bot->GetName(), action.c_str());
        return true;
    }

    bool HandleReset(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateNetworkedInWorldPlayer(handler, "azerothfriend reset", session, player))
            return handler != nullptr;

        handler->SendSysMessage("To reset the AzerothFriend UI window layout, type /af reset in chat.");
        return true;
    }

    bool HandleDiag(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend diag", false, session, player))
            return handler != nullptr;

        AzerothFriend::LiveStateStatus const st = sAFLiveState->GetStatus();
        AzerothFriend::BridgeDiagnostics const dg = sAFLiveState->GetDiagnostics();
        handler->PSendSysMessage("LiveState: running=%s connected=%s auth=%s frames=%llu rejected=%llu",
            st.running ? "Yes" : "No", st.bridgeConnected ? "Yes" : "No", st.bridgeAuthorized ? "Yes" : "No",
            static_cast<unsigned long long>(st.framesSent), static_cast<unsigned long long>(st.framesRejected));
        handler->PSendSysMessage("BridgeDiag: tokens=%u ramBytes=%llu ramBots=%u diag=%s",
            dg.contextTokens, static_cast<unsigned long long>(dg.cacheBytes), dg.cacheBots,
            dg.lastDiagnostic.empty() ? "none" : dg.lastDiagnostic.c_str());
        return true;
    }

    bool HandleEvents(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend events", false, session, player))
            return handler != nullptr;

        std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
            "SELECT id, bot_guid, event_type, status FROM azeroth_friend_events ORDER BY id DESC LIMIT 5"));
        if (!res)
        {
            handler->SendSysMessage("Azeroth Friend Events: none.");
            return true;
        }
        handler->SendSysMessage("Azeroth Friend Recent Events:");
        do
        {
            Field* f = res->Fetch();
            handler->PSendSysMessage(" #%llu bot=%u %s [%s]",
                static_cast<unsigned long long>(f[0].GetUInt64()), f[1].GetUInt32(), f[2].GetString(), f[3].GetString());
        } while (res->NextRow());
        return true;
    }

    bool HandleActions(ChatHandler* handler, char* /*args*/)
    {
        WorldSession* session = nullptr;
        Player* player = nullptr;
        if (!ValidateDeveloperSession(handler, "azerothfriend actions", false, session, player))
            return handler != nullptr;

        std::unique_ptr<QueryResult> res(CharacterDatabase.Query(
            "SELECT id, bot_guid, action_type, status FROM azeroth_friend_actions ORDER BY id DESC LIMIT 5"));
        if (!res)
        {
            handler->SendSysMessage("Azeroth Friend Actions: none.");
            return true;
        }
        handler->SendSysMessage("Azeroth Friend Recent Actions:");
        do
        {
            Field* f = res->Fetch();
            handler->PSendSysMessage(" #%llu bot=%u %s [%s]",
                static_cast<unsigned long long>(f[0].GetUInt64()), f[1].GetUInt32(), f[2].GetString(), f[3].GetString());
        } while (res->NextRow());
        return true;
    }
}

AzerothFriendCommandScript::AzerothFriendCommandScript()
    : CommandScript("AzerothFriendCommandScript")
{
}

std::vector<ChatCommand> AzerothFriendCommandScript::GetCommands() const
{
    static ChatCommand azerothFriendSubCommandTable[] = {
        { "guide",     SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend guide", nullptr, 0, "", 0, &HandleGuide },
        { "bots",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend bots", nullptr, 0, "", 0, &HandleBots },
        { "bot",       SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend bot <name> <status|follow|stay|attack|stop|strategy> [arg]", nullptr, 0, "", 0, &HandleBotAction },
        { "mode",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend mode <botName> <combat|travel|idle|social>", nullptr, 0, "", 0, &HandleMode },
        { "goal",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend goal <botName> [goalText|clear]", nullptr, 0, "", 0, &HandleGoal },
        { "autonomy",  SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend autonomy <botName> <on|off|status>", nullptr, 0, "", 0, &HandleAutonomy },
        { "autopilot", SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend autopilot <botName> <on|off|auto|status>", nullptr, 0, "", 0, &HandleAutopilot },
        { "claim",     SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend claim <botName>", nullptr, 0, "", 0, &HandleClaim },
        { "release",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend release <botName>", nullptr, 0, "", 0, &HandleRelease },
        { "suggest",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend suggest <botName> [both|short|long|actions]", nullptr, 0, "", 0, &HandleSuggest },
        { "inspect",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend inspect <botName>", nullptr, 0, "", 0, &HandleInspect },
        { "sync",      SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend sync <botName>", nullptr, 0, "", 0, &HandleInspect },
        { "thinking",  SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend thinking [low|normal|high|status]", nullptr, 0, "", 0, &HandleThinking },
        { "catalog",   SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend catalog [actionName]", nullptr, 0, "", 0, &HandleCatalog },
        { "run",       SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend run <botName> <action> [arg]", nullptr, 0, "", 0, &HandleRun },
        { "reset",     SEC_PLAYER,    false, nullptr, "Syntax: .azerothfriend reset", nullptr, 0, "", 0, &HandleReset },
        { "status",    SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend status", nullptr, 0, "", 0, &HandleStatus },
        { "context",   SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend context", nullptr, 0, "", 0, &HandleContext },
        { "debug",     SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend debug <on|off|status>", nullptr, 0, "", 0, &HandleDebug },
        { "reload",    SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend reload", nullptr, 0, "", 0, &HandleReload },
        { "diag",      SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend diag", nullptr, 0, "", 0, &HandleDiag },
        { "events",    SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend events", nullptr, 0, "", 0, &HandleEvents },
        { "actions",   SEC_DEVELOPER, false, nullptr, "Syntax: .azerothfriend actions", nullptr, 0, "", 0, &HandleActions },
        { nullptr,     0,             false, nullptr, "", nullptr, 0, "", 0, nullptr }
    };

    static ChatCommand azerothFriendCommandTable[] = {
        {
            "azerothfriend",
            SEC_PLAYER,
            false,
            nullptr,
            "Syntax: .azerothfriend <guide|bots|bot|mode|goal|autonomy|autopilot|claim|release|suggest|inspect|sync|thinking|catalog|run|reset|status|context|debug|reload|diag|events|actions>",
            azerothFriendSubCommandTable,
            0,
            "",
            0,
            nullptr
        },
        { nullptr, 0, false, nullptr, "", nullptr, 0, "", 0, nullptr }
    };

    return { azerothFriendCommandTable[0] };
}

namespace AzerothFriend
{
    void RegisterAzerothFriendCommand()
    {
        if (!gCommandRegistered)
        {
            gCommandRegistered = true;
            new AzerothFriendCommandScript();
        }
    }
}
