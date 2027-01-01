#include "AzerothFriendPartyOrders.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendActionRegistry.h"
#include "AzerothFriendAiControl.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendBotQueue.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendNavHops.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendProfessions.h"
#include "AzerothFriendProgress.h"
#include "AzerothFriendShared.h"
#include "Group/Group.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "ScriptMgr.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <list>
#include <set>
#include <sstream>
#include <unordered_set>

#if HAVE_TORTOISEBOTS
#include "Objects/Item.h"
#include "brain/CompanionActivity.h"
#include "ai/playerbot/strategy/values/ItemUsageValue.h"
#endif

namespace AzerothFriendPartyOrders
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

    bool CheckPartyAuthority(Player* issuer, std::string& denyReason)
    {
        if (!sAzerothFriendConfig->enable)
        {
            denyReason = "Azeroth Friend is disabled (AzerothFriend.Enable = 0).";
            return false;
        }

        if (!AzerothFriendBotAdapter::IsBotSupportCompiled() ||
            !AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false))
        {
            denyReason = "Azeroth Friend bot integration is disabled.";
            return false;
        }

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
            denyReason = "Bot-managed sessions cannot issue party orders.";
            return false;
        }

        return true;
    }

#if HAVE_TORTOISEBOTS
    std::string DescribeSupplies(Player* bot, PlayerbotAI* ai, bool usesMana)
    {
        std::string summary = "gear " + std::to_string(AzerothFriendProgress::DurabilityPct(bot)) +
            "%, bag slots " + std::to_string(AzerothFriendProgress::FreeBagSlots(bot));
        auto* context = ai ? ai->GetAiObjectContext() : nullptr;
        auto* items = context ? context->GetValue<std::list<Item*>>("inventory items", "inventory") : nullptr;
        if (!items)
            return summary;

        bool hasFood = false;
        bool hasDrink = false;
        for (Item* item : items->Get())
        {
            ItemPrototype const* proto = item ? item->GetProto() : nullptr;
            if (!proto || proto->Class != ITEM_CLASS_CONSUMABLE || bot->CanUseItem(proto) != EQUIP_ERR_OK)
                continue;

            hasFood = hasFood || ai::ItemUsageValue::IsHpFoodOrDrink(proto);
            hasDrink = hasDrink || ai::ItemUsageValue::IsManaFoodOrDrink(proto);
            if (hasFood && (hasDrink || !usesMana))
                break;
        }
        summary += hasFood ? ", food available" : ", no usable food";
        if (usesMana)
            summary += hasDrink ? ", drink available" : ", no usable drink";
        return summary;
    }

    std::string BuildRoleSummary(Player* bot, PlayerbotAI* ai)
    {
        bool const isTank = PlayerbotAI::IsTank(bot);
        bool const isHeal = PlayerbotAI::IsHeal(bot);
        bool const isRanged = ai ? ai->IsRanged(bot) : false;
        std::string role;
        if (isTank)
            role = "tank";
        else if (isHeal)
            role = "heal";
        else
            role = "dps";

        role += isRanged ? "/ranged" : "/melee";
        return role;
    }

    bool MatchesSelector(Player* bot, PlayerbotAI* ai, TargetSelector selector)
    {
        if (!bot)
            return false;
        switch (selector)
        {
            case TargetSelector::All:
                return true;
            case TargetSelector::Tank:
                return PlayerbotAI::IsTank(bot);
            case TargetSelector::Heal:
                return PlayerbotAI::IsHeal(bot);
            case TargetSelector::Dps:
                return !PlayerbotAI::IsTank(bot) && !PlayerbotAI::IsHeal(bot);
            case TargetSelector::Melee:
                return ai ? ai->IsMelee(bot) : !PlayerbotAI::IsHeal(bot);
            case TargetSelector::Ranged:
                return ai ? ai->IsRanged(bot) : false;
        }
        return false;
    }
#endif
} // namespace

bool ParseTargetSelector(std::string const& raw, TargetSelector& outSelector)
{
    std::string lower = ToLowerAscii(raw);
    if (!lower.empty() && lower.front() == '@')
        lower.erase(0, 1);

    if (lower == "all" || lower == "party")
    {
        outSelector = TargetSelector::All;
        return true;
    }
    if (lower == "tank" || lower == "tanks")
    {
        outSelector = TargetSelector::Tank;
        return true;
    }
    if (lower == "heal" || lower == "heals" || lower == "healer" || lower == "healers")
    {
        outSelector = TargetSelector::Heal;
        return true;
    }
    if (lower == "dps")
    {
        outSelector = TargetSelector::Dps;
        return true;
    }
    if (lower == "melee")
    {
        outSelector = TargetSelector::Melee;
        return true;
    }
    if (lower == "ranged")
    {
        outSelector = TargetSelector::Ranged;
        return true;
    }
    return false;
}

char const* TargetSelectorName(TargetSelector selector)
{
    switch (selector)
    {
        case TargetSelector::All: return "@all";
        case TargetSelector::Tank: return "@tank";
        case TargetSelector::Heal: return "@heal";
        case TargetSelector::Dps: return "@dps";
        case TargetSelector::Melee: return "@melee";
        case TargetSelector::Ranged: return "@ranged";
    }
    return "@all";
}

bool ParseCancelScope(std::string const& raw, CancelScope& outScope)
{
    std::string const lower = ToLowerAscii(raw);
    if (lower.empty() || lower == "all")
    {
        outScope = CancelScope::All;
        return true;
    }
    if (lower == "queue" || lower == "queued")
    {
        outScope = CancelScope::Queue;
        return true;
    }
    if (lower == "plan" || lower == "plans")
    {
        outScope = CancelScope::Plan;
        return true;
    }
    if (lower == "fish" || lower == "fishing")
    {
        outScope = CancelScope::Fishing;
        return true;
    }
    if (lower == "errand" || lower == "errands" || lower == "repair" || lower == "sell_junk")
    {
        outScope = CancelScope::Errands;
        return true;
    }
    if (lower == "hunt" || lower == "grind")
    {
        outScope = CancelScope::Hunt;
        return true;
    }
    return false;
}

char const* CancelScopeName(CancelScope scope)
{
    switch (scope)
    {
        case CancelScope::All: return "all";
        case CancelScope::Queue: return "queue";
        case CancelScope::Plan: return "plan";
        case CancelScope::Fishing: return "fishing";
        case CancelScope::Errands: return "errands";
        case CancelScope::Hunt: return "hunt";
    }
    return "all";
}

bool IsFanoutAllowedAction(std::string const& canonicalAction, std::string& denyReason)
{
    AzerothFriendActionRegistry::ActionInfo const* info = AzerothFriendActionRegistry::Find(canonicalAction);
    if (!info)
    {
        denyReason = "Unknown action '" + canonicalAction + "'.";
        return false;
    }

    if (info->passthrough || canonicalAction == "playerbot_action" || canonicalAction == "playerbot_command")
    {
        denyReason = "Raw playerbot passthrough actions are excluded from role fanout.";
        return false;
    }

    if (canonicalAction == "strategy")
    {
        denyReason = "Raw strategy specifications are excluded from role fanout.";
        return false;
    }

    static std::set<std::string> const excludedTransactions = {
        "buy", "sell", "repair", "repair_errand", "sell_junk_preview", "sell_junk",
        "bank", "guild_bank", "mail", "send_mail", "craft", "destroy_item", "give_gold",
        "disenchant", "ah_look", "ah_sell", "ah_buy",
        "trade", "trade_start", "trade_accept", "trade_cancel",
        "trade_set_item", "trade_clear_item", "trade_set_gold", "trade_link_items"
    };
    if (info->category == "economy" || excludedTransactions.count(canonicalAction))
    {
        denyReason = "Transaction and economy actions are excluded from role fanout.";
        return false;
    }

    static std::set<std::string> const excludedAdminOrProgression = {
        "trainer_learn", "talents", "outfit", "drop_quest",
        "accept_quest", "accept_all_quests", "turn_in_quest", "quest_do",
        "fish_start"
    };
    if (excludedAdminOrProgression.count(canonicalAction))
    {
        denyReason = "Admin, progression, and quest mutations are excluded from role fanout.";
        return false;
    }

    static std::set<std::string> const excludedGroupOrSocial = {
        "invite", "leave_group", "give_leader", "lfg",
        "group_invite", "group_accept", "group_decline", "group_share",
        "duel_start", "duel_accept", "duel_decline", "pvp", "say"
    };
    if (info->category == "social" || excludedGroupOrSocial.count(canonicalAction))
    {
        denyReason = "Shared group and social mutations are excluded from role fanout.";
        return false;
    }

    if (info->category != "movement" && info->category != "combat" && info->category != "survival")
    {
        denyReason = "Only typed movement, combat/tactics, and survival/recovery orders are allowed in role fanout.";
        return false;
    }

    denyReason.clear();
    return true;
}

PartyReadinessReport EvaluatePartyReadiness(Player* issuer, TargetSelector selector, bool includeSupplies)
{
    PartyReadinessReport report;
    report.compiled = AzerothFriendBotAdapter::IsBotSupportCompiled();
    report.enabled = sAzerothFriendConfig->enable &&
                     AzerothFriendCompat::GetConfigBool("AzerothFriend.BotControl.Enable", false);

    if (!CheckPartyAuthority(issuer, report.denyReason))
        return report;

    report.authorized = true;

#if !HAVE_TORTOISEBOTS
    (void)selector;
    (void)includeSupplies;
    report.authorized = false;
    report.denyReason = "TortoiseBots support not compiled.";
    return report;
#else
    std::vector<AzerothFriendBotAdapter::OwnedBotSummary> const owned = AzerothFriendBotAdapter::ListOwnedBots(issuer);
    std::unordered_set<uint64_t> seen;

    for (AzerothFriendBotAdapter::OwnedBotSummary const& summary : owned)
    {
        if (report.entries.size() >= kMaxPartyReportBots)
            break;

        uint64_t const rawGuid = summary.guid.GetRawValue();
        if (!seen.insert(rawGuid).second)
            continue;

        Player* bot = sObjectAccessor.FindPlayer(summary.guid);
        std::string verifyDeny;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, verifyDeny))
        {
            if (selector == TargetSelector::All)
            {
                BotReadinessEntry blocked;
                blocked.guid = summary.guid;
                blocked.name = summary.name;
                blocked.roleSummary = "unknown";
                blocked.ready = false;
                blocked.blockReasons.push_back(verifyDeny.empty() ? "unverified_ownership" : verifyDeny);
                report.entries.push_back(std::move(blocked));
                ++report.blockedCount;
            }
            continue;
        }

        PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
        if (!MatchesSelector(bot, ai, selector))
            continue;

        BotReadinessEntry entry;
        entry.guid = bot->GetObjectGuid();
        entry.name = bot->GetName();
        entry.roleSummary = BuildRoleSummary(bot, ai);
        entry.healthPct = static_cast<uint8>(std::max(0.0f, std::min(100.0f, bot->GetHealthPercent())));
        entry.usesMana = (bot->GetPowerType() == POWER_MANA);
        if (entry.usesMana)
            entry.manaPct = static_cast<uint8>(std::max(0.0f, std::min(100.0f, bot->GetPowerPercent(POWER_MANA))));
        if (includeSupplies)
            entry.suppliesSummary = DescribeSupplies(bot, ai, entry.usesMana);

        if (!bot->IsAlive())
        {
            if (bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST))
                entry.blockReasons.push_back("ghost");
            else
                entry.blockReasons.push_back("dead");
        }
        if (bot->IsBeingTeleported())
            entry.blockReasons.push_back("teleporting");
        if (bot->IsTaxiFlying())
            entry.blockReasons.push_back("taxi_flying");
        if (bot->InBattleGround())
            entry.blockReasons.push_back("in_battleground");
        if (bot->IsInCombat())
            entry.blockReasons.push_back("in_combat");
        if (bot->IsAlive() && bot->IsNonMeleeSpellCasted(false, true, true))
            entry.blockReasons.push_back("casting");
        if (AzerothFriendBotController::IsBotClaimed(bot))
            entry.blockReasons.push_back("owner_claimed");
        if (ai && ai->HasPullWindow())
            entry.blockReasons.push_back("pull_window_active");

        if (bot->GetMapId() != issuer->GetMapId() || bot->GetInstanceId() != issuer->GetInstanceId())
            entry.blockReasons.push_back("different_map_or_instance");
        else if (bot->GetDistance(issuer) > kPartyReadinessMaxRangeYards)
            entry.blockReasons.push_back("out_of_range(>100y)");

        if (issuer->GetGroup() && bot->GetGroup() != issuer->GetGroup())
            entry.blockReasons.push_back("not_in_owner_group");

        if (bot->IsAlive() && bot->GetHealthPercent() < kPartyReadinessMinHealthPct)
            entry.blockReasons.push_back("low_health(<50%)");
        if (bot->IsAlive() && entry.usesMana && bot->GetPowerPercent(POWER_MANA) < kPartyReadinessMinManaPct)
            entry.blockReasons.push_back("low_mana(<35%)");

        uint32 const botGuidCounter = bot->GetObjectGuid().GetCounter();
        std::size_t const pendingQueueCount = AzerothFriendBotQueue::CountPendingForBot(bot->GetObjectGuid(), issuer->GetObjectGuid());
        if (pendingQueueCount > 0)
            entry.activeWork.push_back("queue(" + std::to_string(pendingQueueCount) + ")");
        if (sAFDispatcher->HasActiveOrPendingPlan(botGuidCounter))
            entry.activeWork.push_back("plan");
        if (AzerothFriendAiControl::IsLeased(bot))
            entry.activeWork.push_back("leased(" + AzerothFriendAiControl::GetMode(bot) + ")");
        if (AzerothFriendProfessions::HasActiveFishing(botGuidCounter))
        {
            entry.activeWork.push_back("fishing");
            entry.blockReasons.push_back("busy(fishing)");
        }
        if (AzerothFriendProfessions::HasActiveErrand(botGuidCounter))
        {
            entry.activeWork.push_back("errand");
            entry.blockReasons.push_back("busy(errand)");
        }
        if (AzerothFriendHunt::HasActiveHunt(botGuidCounter))
        {
            entry.activeWork.push_back("hunt");
            entry.blockReasons.push_back("busy(hunt)");
        }

        entry.ready = entry.blockReasons.empty();
        if (entry.ready)
            ++report.readyCount;
        else
            ++report.blockedCount;

        report.entries.push_back(std::move(entry));
    }

    return report;
#endif
}

RoleOrderResult DispatchRoleOrder(Player* issuer, TargetSelector selector,
                                  std::string const& canonicalAction,
                                  std::string const& queueArg,
                                  std::size_t maxPerPlayer)
{
    RoleOrderResult result;
    if (!CheckPartyAuthority(issuer, result.denyReason))
        return result;

    if (!IsFanoutAllowedAction(canonicalAction, result.denyReason))
        return result;

#if !HAVE_TORTOISEBOTS
    (void)selector;
    (void)queueArg;
    (void)maxPerPlayer;
    result.denyReason = "TortoiseBots support not compiled.";
    return result;
#else
    result.accepted = true;
    std::vector<AzerothFriendBotAdapter::OwnedBotSummary> const owned = AzerothFriendBotAdapter::ListOwnedBots(issuer);
    std::unordered_set<uint64_t> seen;

    for (AzerothFriendBotAdapter::OwnedBotSummary const& summary : owned)
    {
        uint64_t const rawGuid = summary.guid.GetRawValue();
        if (!seen.insert(rawGuid).second)
            continue;

        Player* bot = sObjectAccessor.FindPlayer(summary.guid);
        std::string verifyDeny;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, verifyDeny))
            continue;

        PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
        if (!MatchesSelector(bot, ai, selector))
            continue;

        ++result.matchedCount;
        RoleOrderBotOutcome outcome;
        outcome.guid = bot->GetObjectGuid();
        outcome.name = bot->GetName();
        outcome.roleSummary = BuildRoleSummary(bot, ai);

        if (result.matchedCount > kMaxRoleOrderTargets)
        {
            outcome.status = "skipped_bound";
            outcome.detail = "Fanout target bound (" + std::to_string(kMaxRoleOrderTargets) + ") exceeded.";
            ++result.failedCount;
            result.outcomes.push_back(std::move(outcome));
            continue;
        }

        std::string queueErr;
        if (!AzerothFriendBotQueue::Enqueue(bot->GetObjectGuid(), issuer->GetObjectGuid(),
                                            canonicalAction, queueArg, maxPerPlayer, queueErr))
        {
            outcome.status = "denied";
            outcome.detail = queueErr;
            ++result.failedCount;
        }
        else
        {
            AzerothFriendShared::InvalidateControl(bot);
            sAFDispatcher->InterruptBotPlan(bot->GetObjectGuid().GetCounter(), "Owner role order", false);
            outcome.queued = true;
            outcome.status = "queued";
            outcome.detail = canonicalAction;
            ++result.queuedCount;
        }

        result.outcomes.push_back(std::move(outcome));
    }

    return result;
#endif
}

CancelOrderResult CancelOwnerOrders(Player* issuer, std::string const& targetSpec, CancelScope scope)
{
    CancelOrderResult result;
    if (!CheckPartyAuthority(issuer, result.denyReason))
        return result;

#if !HAVE_TORTOISEBOTS
    (void)targetSpec;
    (void)scope;
    result.denyReason = "TortoiseBots support not compiled.";
    return result;
#else
    if (targetSpec.empty())
    {
        result.denyReason = "Target bot or role selector is required.";
        return result;
    }

    std::vector<Player*> targets;
    std::unordered_set<uint64_t> seen;

    TargetSelector selector = TargetSelector::All;
    bool useSelector = false;
    if (targetSpec.front() == '@')
    {
        if (!ParseTargetSelector(targetSpec, selector))
        {
            result.denyReason = "Unknown role selector '" + targetSpec + "'. Use @all, @tank, @heal, @dps, @melee, or @ranged.";
            return result;
        }
        useSelector = true;
    }
    else
    {
        std::string findDeny;
        if (Player* bot = AzerothFriendBotAdapter::FindOwnedBotByName(issuer, targetSpec, findDeny))
        {
            targets.push_back(bot);
        }
        else if (ToLowerAscii(targetSpec) == "all")
        {
            selector = TargetSelector::All;
            useSelector = true;
        }
        else
        {
            result.denyReason = findDeny.empty() ? "Owned bot not found." : findDeny;
            return result;
        }
    }

    if (useSelector)
    {
        std::vector<AzerothFriendBotAdapter::OwnedBotSummary> const owned = AzerothFriendBotAdapter::ListOwnedBots(issuer);
        for (AzerothFriendBotAdapter::OwnedBotSummary const& summary : owned)
        {
            if (targets.size() >= kMaxPartyReportBots)
                break;
            uint64_t const rawGuid = summary.guid.GetRawValue();
            if (!seen.insert(rawGuid).second)
                continue;
            Player* bot = sObjectAccessor.FindPlayer(summary.guid);
            std::string deny;
            if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, deny))
                continue;
            PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
            if (!MatchesSelector(bot, ai, selector))
                continue;
            targets.push_back(bot);
        }
    }

    result.accepted = true;
    for (Player* bot : targets)
    {
        CancelBotOutcome outcome;
        outcome.guid = bot->GetObjectGuid();
        outcome.name = bot->GetName();

        std::string verifyDeny;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, verifyDeny))
        {
            outcome.denied = true;
            outcome.detail = verifyDeny;
            result.outcomes.push_back(std::move(outcome));
            continue;
        }

        uint32 const botGuid = bot->GetObjectGuid().GetCounter();
        std::vector<std::string> results;

        if (scope == CancelScope::All || scope == CancelScope::Queue)
        {
            outcome.queueCancelled = AzerothFriendBotQueue::CancelForBot(bot->GetObjectGuid(), issuer->GetObjectGuid());
            if (outcome.queueCancelled > 0)
                results.push_back("queued orders cancelled (" + std::to_string(outcome.queueCancelled) + ")");
        }

        if (scope == CancelScope::All || scope == CancelScope::Plan)
        {
            std::string planDetail;
            if (sAFDispatcher->CancelOwnerPlan(issuer, bot, "Cancelled by owner", planDetail))
            {
                outcome.planCancelled = true;
                results.push_back(planDetail);
            }
        }

        if (scope == CancelScope::All || scope == CancelScope::Fishing)
        {
            if (AzerothFriendProfessions::HasActiveFishing(botGuid))
            {
                std::string fishMsg;
                if (AzerothFriendProfessions::CancelFishing(issuer, bot, fishMsg))
                {
                    outcome.fishingCancelled = true;
                    results.push_back("fishing cancelled");
                }
            }
        }

        if (scope == CancelScope::All || scope == CancelScope::Errands)
        {
            if (AzerothFriendProfessions::HasActiveErrand(botGuid))
            {
                std::string errandMsg;
                if (AzerothFriendProfessions::CancelErrands(issuer, bot, errandMsg))
                {
                    outcome.errandsCancelled = true;
                    results.push_back("errands cancelled");
                }
            }
        }

        if (scope == CancelScope::All || scope == CancelScope::Hunt)
        {
            if (AzerothFriendHunt::HasActiveHunt(botGuid))
            {
                std::string huntMsg;
                if (AzerothFriendHunt::CancelHunt(issuer, bot, huntMsg))
                {
                    outcome.huntCancelled = true;
                    results.push_back("hunt cancelled");
                }
            }
        }

        if (scope == CancelScope::All)
        {
            if (AzerothFriendProfessions::HasActiveGather(botGuid))
            {
                std::string gatherMsg;
                if (AzerothFriendProfessions::CancelGather(issuer, bot, gatherMsg))
                    results.push_back("gather cancelled");
            }
            if (AzerothFriendProfessions::HasActiveCraft(botGuid))
            {
                std::string craftMsg;
                if (AzerothFriendProfessions::CancelCraft(issuer, bot, craftMsg))
                    results.push_back("craft cancelled");
            }
            AzerothFriendNavHops::ClearBot(botGuid);
            AzerothFriendBotController::CancelPendingNpcInteraction(botGuid);
            AzerothFriendAiControl::ClearNpcHold(bot, "cancel");
#if HAVE_TORTOISEBOTS
            TortoiseBots::Brain::CancelCompanionTravel(*bot);
            if (PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot))
            {
                const size_t dropped = ai->DropQueuedMovementOrders();
                ai->StopMoving();
                if (dropped > 0)
                    results.push_back("movement orders dropped (" + std::to_string(dropped) + ")");
            }
#endif
        }

        outcome.cancelledAnything = !results.empty();
        if (outcome.cancelledAnything)
        {
            ++result.botsAffected;
            std::ostringstream oss;
            for (std::size_t i = 0; i < results.size(); ++i)
            {
                if (i > 0)
                    oss << ", ";
                oss << results[i];
            }
            outcome.detail = oss.str();
        }
        else
        {
            outcome.detail = "no active or pending module work";
        }

        result.outcomes.push_back(std::move(outcome));
    }

    return result;
#endif
}

} // namespace AzerothFriendPartyOrders
