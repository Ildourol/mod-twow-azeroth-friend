#include "AzerothFriendBuffs.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendPlayerbot.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "SharedDefines.h"
#include "Spells/SpellAuras.h"
#include "Spells/SpellMgr.h"
#include "World.h"

#include <algorithm>
#include <ctime>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    struct BuffConfig
    {
        bool     enable        = false;
        float    range         = 25.0f;
        uint32_t botsPerSecond = 15;
        uint32_t minInterval   = 8;
        uint32_t maxInterval   = 20;
        bool     buffBots      = true;
        uint32_t minManaPct    = 40;
    };
    BuffConfig g_bc;

    struct BotBuffs
    {
        std::vector<uint32_t> spells;
        uint32_t              builtAt = 0;
        uint32_t              nextAt  = 0;
    };

    std::unordered_map<uint64_t, BotBuffs> g_bots;
    std::unordered_map<uint64_t, uint32_t> g_refused;
    uint32_t                               g_tickTimer = 0;

    uint32_t Now() { return static_cast<uint32_t>(std::time(nullptr)); }

#if HAVE_TORTOISEBOTS
    uint64_t PairKey(uint64_t bot, uint64_t target) { return bot * 1000003ULL ^ target; }

    bool HasAnyRank(Unit* target, uint32_t spellId)
    {
        if (target->HasAura(spellId))
            return true;
        uint32 const firstId = sSpellMgr.GetFirstSpellInChain(spellId);
        if (!firstId)
            return false;
        auto const& nextMap = sSpellMgr.GetSpellChainNext();
        std::vector<uint32> stack{ firstId };
        std::unordered_set<uint32> visited{ firstId };
        while (!stack.empty())
        {
            uint32 const cur = stack.back();
            stack.pop_back();
            if (target->HasAura(cur))
                return true;
            auto range = nextMap.equal_range(cur);
            for (auto it = range.first; it != range.second; ++it)
            {
                if (visited.insert(it->second).second)
                    stack.push_back(it->second);
            }
        }
        return false;
    }

    bool HasBlessingFrom(Unit* target, Player* paladin)
    {
        for (auto const& pair : target->GetSpellAuraHolderMap())
        {
            SpellAuraHolder const* holder = pair.second;
            if (holder && holder->GetCasterGuid() == paladin->GetObjectGuid() &&
                holder->GetSpellProto()->SpellFamilyName == SPELLFAMILY_PALADIN &&
                holder->GetSpellProto()->GetDuration() >= int32(10 * MINUTE * IN_MILLISECONDS))
                return true;
        }
        return false;
    }

    int BlessingRank(SpellEntry const* info, Player* target)
    {
        if (!info || !target)
            return 2;
        bool const usesMana = target->GetPowerType() == POWER_MANA;
        for (uint8 i = 0; i < MAX_EFFECT_INDEX; ++i)
        {
            if (info->EffectApplyAuraName[i] == SPELL_AURA_MOD_TOTAL_STAT_PERCENTAGE)
                return 0;
            if (info->EffectApplyAuraName[i] == SPELL_AURA_MOD_POWER_REGEN)
                return usesMana ? 1 : 3;
            if (info->EffectApplyAuraName[i] == SPELL_AURA_MOD_ATTACK_POWER)
                return usesMana ? 3 : 1;
        }
        return 2;
    }
    bool IsBuffAura(AuraType type)
    {
        switch (type)
        {
            case SPELL_AURA_MOD_STAT:
            case SPELL_AURA_MOD_TOTAL_STAT_PERCENTAGE:
            case SPELL_AURA_MOD_RESISTANCE:
            case SPELL_AURA_MOD_ATTACK_POWER:
            case SPELL_AURA_MOD_RANGED_ATTACK_POWER:
            case SPELL_AURA_MOD_POWER_REGEN:
            case SPELL_AURA_MOD_INCREASE_HEALTH:
            case SPELL_AURA_DAMAGE_SHIELD:
                return true;
            default:
                return false;
        }
    }

    bool IsPasserByBuff(SpellEntry const* info, Player* /*caster*/)
    {
        if (!info || info->IsPassiveSpell() || !IsPositiveSpell(info->Id))
            return false;
        if (info->GetDuration() < int32(10 * MINUTE * IN_MILLISECONDS))
            return false;
        for (uint8 i = 0; i < MAX_EFFECT_INDEX; ++i)
        {
            if (info->Effect[i] == SPELL_EFFECT_APPLY_AURA && IsBuffAura(static_cast<AuraType>(info->EffectApplyAuraName[i])))
                return true;
        }
        return false;
    }

    std::vector<uint32_t> FindBuffs(Player* bot)
    {
        std::vector<uint32_t> out;
        for (auto const& pair : bot->GetSpellMap())
        {
            if (pair.second.state == PLAYERSPELL_REMOVED || !pair.second.active)
                continue;
            if (SpellEntry const* info = sSpellMgr.GetSpellEntry(pair.first))
            {
                if (IsPasserByBuff(info, bot))
                    out.push_back(pair.first);
            }
        }
        return out;
    }

    bool CanBuffNow(Player* bot)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInCombat() || bot->IsMounted() ||
            bot->IsTaxiFlying() || bot->GetStandState() != UNIT_STAND_STATE_STAND)
            return false;
        if (bot->GetMaxPower(POWER_MANA) > 0 &&
            bot->GetPower(POWER_MANA) * 100 < bot->GetMaxPower(POWER_MANA) * g_bc.minManaPct)
            return false;
        return true;
    }
#endif
}

void Buffs_LoadConfig()
{
    BuffConfig c;
    c.enable        = AzerothFriendCompat::GetConfigBool("AzerothFriend.Buff.Enable", false);
    c.range         = std::clamp(AzerothFriendCompat::GetConfigFloat("AzerothFriend.Buff.Range", 25.0f), 5.0f, 40.0f);
    c.botsPerSecond = std::max<uint32_t>(1, AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Buff.BotsPerSecond", 15));
    c.minInterval   = AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Buff.MinIntervalSeconds", 8);
    c.maxInterval   = std::max(c.minInterval, AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Buff.MaxIntervalSeconds", 20));
    c.buffBots      = AzerothFriendCompat::GetConfigBool("AzerothFriend.Buff.BuffBots", true);
    c.minManaPct    = std::min<uint32_t>(100, AzerothFriendCompat::GetConfigUInt32("AzerothFriend.Buff.MinManaPct", 40));
    g_bc = c;
    g_bots.clear();
    g_refused.clear();
}

void ClearBot(uint64_t botGuid)
{
    g_bots.erase(botGuid);
}

void Buffs_Update(uint32_t diff)
{
    if (!g_bc.enable)
        return;

#if !HAVE_TORTOISEBOTS
    (void)diff;
    return;
#else
    g_tickTimer += diff;
    if (g_tickTimer < 1000)
        return;
    g_tickTimer = 0;

    uint32_t const now = Now();
    uint32_t processed = 0;
    for (Player* bot : TortoiseBots::BotManager::Instance().GetAllBots())
    {
        if (processed >= g_bc.botsPerSecond)
            break;
        if (!bot)
            continue;

        PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
        if (!ai)
            continue;

        Player* master = ai->GetLiveMaster();
        std::string denyReason;
        if (!AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, denyReason))
            continue;

        // TortoiseBots already manages buffs for its own party.
        if (bot->GetGroup() && bot->GetGroup() == master->GetGroup())
            continue;

        uint64_t const guid = bot->GetObjectGuid().GetRawValue();
        BotBuffs& mine = g_bots[guid];
        if (now < mine.nextAt)
            continue;
        if (!mine.builtAt || now - mine.builtAt >= 600)
        {
            mine.spells  = FindBuffs(bot);
            mine.builtAt = now;
        }
        if (mine.spells.empty() || !CanBuffNow(bot))
            continue;

        if (master && master->IsInWorld() && master->IsAlive() && bot->IsWithinDistInMap(master, g_bc.range))
        {
            uint64_t const key = PairKey(guid, master->GetObjectGuid().GetRawValue());
            auto r = g_refused.find(key);
            if (r != g_refused.end() && now < r->second)
                continue;

            bool const paladin = bot->GetClass() == CLASS_PALADIN;
            if (paladin && HasBlessingFrom(master, bot))
                continue;

            std::vector<uint32_t> order = mine.spells;
            if (paladin)
            {
                std::stable_sort(order.begin(), order.end(), [master](uint32_t a, uint32_t b)
                {
                    return BlessingRank(sSpellMgr.GetSpellEntry(a), master) <
                           BlessingRank(sSpellMgr.GetSpellEntry(b), master);
                });
            }

            for (uint32_t spell : order)
            {
                if (!HasAnyRank(master, spell) && ai->CanCastSpell(spell, master, 0, true))
                {
                    if (ai->CastSpell(spell, master))
                    {
                        mine.nextAt = now + g_bc.minInterval;
                        ++processed;
                        break;
                    }
                    g_refused[key] = now + 300;
                    break;
                }
            }
        }
    }
#endif
}
