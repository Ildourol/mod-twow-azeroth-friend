#include "AzerothFriendEncounterRunner.h"
#include "AzerothFriendActionDispatcher.h"
#include "AzerothFriendBotAdapter.h"
#include "AzerothFriendBotController.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendHunt.h"
#include "AzerothFriendPlayerbot.h"
#include "AzerothFriendPlayerbotActions.h"
#include "AzerothFriendShared.h"
#include "Database/DBCStores.h"
#include "Database/DBCStructure.h"
#include "Group/Group.h"
#include "Maps/CellImpl.h"
#include "Maps/GridNotifiers.h"
#include "Maps/Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Objects/Creature.h"
#include "Objects/DynamicObject.h"
#include "Objects/GameObject.h"
#include "Objects/Player.h"
#include "SharedDefines.h"
#include "Spells/Spell.h"
#include "Spells/SpellAuraDefines.h"
#include "Spells/SpellMgr.h"
#include "World.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <list>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#if HAVE_TORTOISEBOTS
    #include "ai/playerbot/BossTacticsMgr.h"
    #include "ai/playerbot/DungeonPlanMgr.h"
    #include "ai/playerbot/PlayerbotAIConfig.h"
    #include "runtime/CommandedGroupQuery.h"
#endif

namespace AzerothFriendEncounterRunner
{
namespace
{
    std::string TrimCopy(std::string const& input)
    {
        size_t start = 0;
        while (start < input.size() && std::isspace(static_cast<unsigned char>(input[start])))
            ++start;
        size_t end = input.size();
        while (end > start && std::isspace(static_cast<unsigned char>(input[end - 1])))
            --end;
        return input.substr(start, end - start);
    }

    std::string ToLowerCopy(std::string input)
    {
        std::transform(input.begin(), input.end(), input.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return input;
    }

    bool EqualsIgnoreCase(std::string const& a, std::string const& b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i])))
                return false;
        }
        return true;
    }

    std::string SpellNameOf(uint32 spellId)
    {
        if (spellId == 0)
            return "";
        SpellEntry const* entry = sSpellMgr.GetSpellEntry(spellId);
        if (!entry || entry->SpellName[0].empty())
            return "";
        return entry->SpellName[0];
    }

    bool SpellRefMatches(SpellRef const& ref, uint32 spellId, std::string const& auraName = "")
    {
        if (ref.id != 0)
            return ref.id == spellId;
        if (ref.name.empty())
            return false;
        if (!auraName.empty() && EqualsIgnoreCase(ref.name, auraName))
            return true;
        std::string const resolved = SpellNameOf(spellId);
        return !resolved.empty() && EqualsIgnoreCase(ref.name, resolved);
    }

    // Minimal bounded JSON helpers for encounter rule parsing (no external JSON dependency).
    bool FindJsonValueSpan(std::string const& json, std::string const& key, size_t& outStart, size_t& outEnd)
    {
        std::string const needle = "\"" + key + "\"";
        size_t pos = 0;
        while ((pos = json.find(needle, pos)) != std::string::npos)
        {
            size_t afterKey = pos + needle.size();
            while (afterKey < json.size() && std::isspace(static_cast<unsigned char>(json[afterKey])))
                ++afterKey;
            if (afterKey >= json.size() || json[afterKey] != ':')
            {
                pos = afterKey;
                continue;
            }
            size_t valStart = afterKey + 1;
            while (valStart < json.size() && std::isspace(static_cast<unsigned char>(json[valStart])))
                ++valStart;
            if (valStart >= json.size())
                return false;

            char const first = json[valStart];
            if (first == '"' || first == '[' || first == '{')
            {
                char const openCh = first;
                char const closeCh = (first == '"') ? '"' : ((first == '[') ? ']' : '}');
                int depth = (first == '"') ? 1 : 0;
                bool inStr = (first == '"');
                bool escaped = false;
                for (size_t i = valStart + (first == '"' ? 1 : 0); i < json.size(); ++i)
                {
                    char const ch = json[i];
                    if (escaped)
                    {
                        escaped = false;
                        continue;
                    }
                    if (ch == '\\' && inStr)
                    {
                        escaped = true;
                        continue;
                    }
                    if (ch == '"')
                    {
                        if (openCh == '"')
                        {
                            outStart = valStart;
                            outEnd = i + 1;
                            return true;
                        }
                        inStr = !inStr;
                        continue;
                    }
                    if (!inStr && openCh != '"')
                    {
                        if (ch == openCh)
                            ++depth;
                        else if (ch == closeCh)
                        {
                            --depth;
                            if (depth == 0)
                            {
                                outStart = valStart;
                                outEnd = i + 1;
                                return true;
                            }
                        }
                    }
                }
                return false;
            }
            else
            {
                size_t valEnd = valStart;
                while (valEnd < json.size() && json[valEnd] != ',' && json[valEnd] != '}' && json[valEnd] != ']')
                    ++valEnd;
                outStart = valStart;
                outEnd = valEnd;
                return true;
            }
        }
        return false;
    }

    std::string UnquoteJsonString(std::string const& raw)
    {
        std::string trimmed = TrimCopy(raw);
        if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"')
            return TrimCopy(trimmed.substr(1, trimmed.size() - 2));
        return trimmed;
    }

    bool TryParseUint32Strict(std::string const& raw, uint32& outVal)
    {
        std::string const trimmed = TrimCopy(raw);
        if (trimmed.empty())
            return false;
        for (char c : trimmed)
        {
            if (!std::isdigit(static_cast<unsigned char>(c)))
                return false;
        }
        try
        {
            unsigned long parsed = std::stoul(trimmed);
            if (parsed > std::numeric_limits<uint32>::max())
                return false;
            outVal = static_cast<uint32>(parsed);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool TryParseFloatStrict(std::string const& raw, float& outVal)
    {
        std::string const trimmed = TrimCopy(raw);
        if (trimmed.empty())
            return false;
        try
        {
            size_t idx = 0;
            float parsed = std::stof(trimmed, &idx);
            if (idx != trimmed.size() || !std::isfinite(parsed))
                return false;
            outVal = parsed;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    std::vector<std::string> SplitTopLevelJsonArray(std::string const& arrRaw)
    {
        std::vector<std::string> items;
        std::string trimmed = TrimCopy(arrRaw);
        if (trimmed.size() < 2 || trimmed.front() != '[' || trimmed.back() != ']')
            return items;
        std::string inner = trimmed.substr(1, trimmed.size() - 2);
        int braceDepth = 0;
        int bracketDepth = 0;
        bool inStr = false;
        bool escaped = false;
        size_t itemStart = 0;
        for (size_t i = 0; i < inner.size(); ++i)
        {
            char const ch = inner[i];
            if (escaped)
            {
                escaped = false;
                continue;
            }
            if (ch == '\\' && inStr)
            {
                escaped = true;
                continue;
            }
            if (ch == '"')
            {
                inStr = !inStr;
                continue;
            }
            if (!inStr)
            {
                if (ch == '{') ++braceDepth;
                else if (ch == '}') --braceDepth;
                else if (ch == '[') ++bracketDepth;
                else if (ch == ']') --bracketDepth;
                else if (ch == ',' && braceDepth == 0 && bracketDepth == 0)
                {
                    std::string elem = TrimCopy(inner.substr(itemStart, i - itemStart));
                    if (!elem.empty())
                        items.push_back(elem);
                    itemStart = i + 1;
                }
            }
        }
        std::string tail = TrimCopy(inner.substr(itemStart));
        if (!tail.empty())
            items.push_back(tail);
        return items;
    }

    bool ParseSpellRefToken(std::string const& token, SpellRef& outRef)
    {
        std::string const trimmed = TrimCopy(token);
        if (trimmed.empty())
            return false;
        if (trimmed.front() == '"')
        {
            std::string name = UnquoteJsonString(trimmed);
            if (name.empty())
                return false;
            outRef = SpellRef{ 0, name };
            return true;
        }
        uint32 id = 0;
        if (TryParseUint32Strict(trimmed, id) && id > 0)
        {
            outRef = SpellRef{ id, "" };
            return true;
        }
        return false;
    }

#if HAVE_TORTOISEBOTS
    struct EncounterSession
    {
        uint32 botGuid = 0;
        uint32 masterGuid = 0;
        bool runnerActive = false;
        RunnerPhase phase = RunnerPhase::Idle;
        std::string planName;
        uint32 mapId = 0;
        uint32 legIndex = 0;
        uint32 stepIndex = 0;
        uint32 stepsCompleted = 0;
        uint32 maxSteps = kDefaultMaxSteps;
        time_t startTime = 0;
        time_t deadline = 0;
        time_t stepStartTime = 0;
        uint32 stepTimeoutSeconds = kDefaultStepTimeoutSeconds;
        bool autoStrategies = true;
        std::vector<std::string> appliedStrategies;
        std::string activeEncounterName;
        std::string lastStatusDetail;

        // Per-tick throttling cooldowns (ms) to avoid command/movement spam.
        uint32 evalCooldownMs = 0;
        uint32 moveOutCooldownMs = 0;
        uint32 actionCooldownMs = 0;

        EncounterRuleSet rules;
    };

    std::recursive_mutex s_runnerMutex;
    std::unordered_map<uint32, EncounterSession> s_sessions;

    // Known TortoiseBots dungeon/boss strategies reachable via ChangeStrategy.
    bool IsKnownTortoiseDungeonStrategy(std::string const& lowerName)
    {
        static char const* const kKnown[] = {
            "dungeon", "boss tactics",
            "onyxia's lair", "molten core", "blackwing lair", "naxxramas",
            "zul'gurub", "ruins of ahn'qiraj", "ahn'qiraj temple",
            "emerald sanctum", "lower karazhan", "karazhan crypt",
            "onyxia", "magmadar", "garr", "shazzrah", "golemagg", "geddon",
            "suppression room", "chromaggus", "razorgore", "broodlord",
            "nefarian", "vael", "four horseman", "gluth", "thaddius",
            "kel'thuzad", "viscidus glob focus", "grobbulus", "loatheb",
            "razuvious", "sapphiron", "heigan", "anub'rekhan",
            "ossirian", "solnius", "araxxna", "moroes"
        };
        for (char const* s : kKnown)
        {
            if (lowerName == s)
                return true;
        }
        return false;
    }

    bool IsKnownTortoiseBossAction(std::string const& lowerName)
    {
        static char const* const kActions[] = {
            "raid bomb runout", "dragon flank", "four horsemen rotate",
            "boss tactics interrupt", "boss tactics dispel sweep",
            "boss tactics kill first", "boss tactics hold kill",
            "boss tactics linked death", "boss tactics dps hold",
            "boss tactics freeze", "boss tactics flee",
            "boss tactics use object", "boss tactics object anchor",
            "boss tactics tank swap", "boss tactics tank swap hold",
            "boss tactics taunt after", "boss tactics burn mana",
            "boss tactics ranged only", "boss tactics step behind",
            "boss tactics stand", "boss tactics avoid cast",
            "boss tactics spread slot"
        };
        for (char const* a : kActions)
        {
            if (lowerName == a)
                return true;
        }
        return false;
    }

    void ApplyStrategyList(PlayerbotAI* ai, std::vector<std::string> const& names, bool enable,
                           std::vector<std::string>* outApplied = nullptr)
    {
        if (!ai)
            return;
        for (std::string const& name : names)
        {
            if (name.empty())
                continue;
            if (enable)
            {
                bool const hadCombat = ai->HasStrategy(name, BotState::BOT_STATE_COMBAT);
                bool const hadNonCombat = ai->HasStrategy(name, BotState::BOT_STATE_NON_COMBAT);
                if (!hadCombat || !hadNonCombat)
                {
                    ai->ChangeStrategy("+" + name, BotState::BOT_STATE_COMBAT);
                    ai->ChangeStrategy("+" + name, BotState::BOT_STATE_NON_COMBAT);
                    if (outApplied)
                        outApplied->push_back(name);
                }
            }
            else
            {
                ai->ChangeStrategy("-" + name, BotState::BOT_STATE_COMBAT);
                ai->ChangeStrategy("-" + name, BotState::BOT_STATE_NON_COMBAT);
            }
        }
    }

    void RestoreSessionStrategies(Player* bot, EncounterSession& session)
    {
        if (!bot || session.appliedStrategies.empty())
        {
            session.appliedStrategies.clear();
            return;
        }
        PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
        if (ai)
            ApplyStrategyList(ai, session.appliedStrategies, false);
        session.appliedStrategies.clear();
    }

    // Collect living hostile creatures in range, sorted nearest first (capped at 48).
    std::vector<Creature*> CollectNearbyHostileCreatures(Player* bot, float radius, bool inCombatOnly)
    {
        std::vector<Creature*> out;
        if (!bot || !bot->IsInWorld())
            return out;

        constexpr size_t kMaxScan = 48;
        std::list<Creature*> found;
        auto check = [&](Creature* c) -> bool
        {
            if (!c || !c->IsInWorld() || !c->IsAlive() || !bot->IsInMap(c))
                return false;
            if (inCombatOnly && !c->IsInCombat())
                return false;
            if (!c->IsHostileTo(bot) || !bot->IsValidAttackTarget(c))
                return false;
            if (!bot->IsWithinDistInMap(c, radius))
                return false;
            return found.size() < kMaxScan;
        };
        MaNGOS::CreatureListSearcher<decltype(check)> searcher(found, check);
        Cell::VisitGridObjects(bot, searcher, radius);

        out.assign(found.begin(), found.end());
        std::sort(out.begin(), out.end(), [bot](Creature const* a, Creature const* b)
        {
            return bot->GetDistance(a) < bot->GetDistance(b);
        });
        return out;
    }

    // Check if unit is currently casting a generic or channeled spell and return its SpellEntry.
    SpellEntry const* GetUnitCastingSpell(Unit const* unit)
    {
        if (!unit)
            return nullptr;
        if (Spell* s = unit->GetCurrentSpell(CURRENT_GENERIC_SPELL))
            return s->m_spellInfo;
        if (Spell* s = unit->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
            return s->m_spellInfo;
        return nullptr;
    }

    bool ContainsEntry(std::vector<uint32> const& vec, uint32 entry)
    {
        return entry != 0 && std::find(vec.begin(), vec.end(), entry) != vec.end();
    }

    bool IsEncounterActiveNow(Player* bot, EncounterRuleSet const& rules,
                              std::vector<Creature*> const& combatHostiles,
                              std::string& outActiveName)
    {
        if (rules.IsEmpty())
            return false;
        if (rules.triggerEntries.empty())
        {
            if (bot && bot->IsInCombat() && !combatHostiles.empty())
            {
                outActiveName = rules.name.empty() ? "custom" : rules.name;
                return true;
            }
            return false;
        }
        for (Creature const* c : combatHostiles)
        {
            if (ContainsEntry(rules.triggerEntries, c->GetEntry()))
            {
                outActiveName = rules.name.empty() ? c->GetName() : rules.name;
                return true;
            }
        }
        return false;
    }

    struct HostileDynObj
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float radius = 0.0f;
        uint32 spellId = 0;
    };

    struct DynObjVisitor
    {
        Player* bot;
        float scanRadius;
        std::vector<HostileDynObj> items;

        void Visit(DynamicObjectMapType& objects)
        {
            for (auto& ref : objects)
            {
                DynamicObject* obj = ref.getSource();
                if (!obj || !obj->IsInWorld() || obj->GetType() != DYNAMIC_OBJECT_AREA_SPELL)
                    continue;
                if (obj->GetRadius() <= 0.0f || !obj->IsHostileTo(bot))
                    continue;
                if (!bot->IsWithinDistInMap(obj, scanRadius))
                    continue;
                if (items.size() >= 24)
                    return;
                items.push_back({ obj->GetPositionX(), obj->GetPositionY(), obj->GetPositionZ(),
                                  obj->GetRadius(), obj->GetSpellId() });
            }
        }

        template<class T> void Visit(GridRefManager<T>&) {}
    };

    bool ComputeSafePointOutside(Player* bot, float hazardX, float hazardY, float hazardRadius,
                                 float& outX, float& outY, float& outZ)
    {
        if (!bot || !bot->GetMap())
            return false;
        float dx = bot->GetPositionX() - hazardX;
        float dy = bot->GetPositionY() - hazardY;
        float dist = std::sqrt(dx * dx + dy * dy);
        if (dist < 0.1f)
        {
            float const angle = bot->GetOrientation() + float(M_PI);
            dx = std::cos(angle);
            dy = std::sin(angle);
            dist = 1.0f;
        }
        float const escapeDist = hazardRadius + 3.5f;
        outX = hazardX + (dx / dist) * escapeDist;
        outY = hazardY + (dy / dist) * escapeDist;
        outZ = bot->GetPositionZ();
        float const groundZ = bot->GetMap()->GetHeight(outX, outY, outZ + 5.0f, true);
        if (groundZ > INVALID_HEIGHT)
            outZ = groundZ;
        return std::isfinite(outX) && std::isfinite(outY) && std::isfinite(outZ);
    }

    // Evaluate active encounter rules for a bot on the world thread.
    // Respects movement ownership: never issues MoveToCoords if Hunt or PendingNpcInteraction owns movement.
    void TickEncounterRules(Player* bot, Player* master, EncounterSession& session, uint32 diffMs)
    {
        if (!bot || !bot->IsInWorld() || !bot->IsAlive() || session.rules.IsEmpty())
            return;

        if (session.moveOutCooldownMs > diffMs)
            session.moveOutCooldownMs -= diffMs;
        else
            session.moveOutCooldownMs = 0;

        if (session.actionCooldownMs > diffMs)
            session.actionCooldownMs -= diffMs;
        else
            session.actionCooldownMs = 0;

        std::vector<Creature*> const combatHostiles =
            CollectNearbyHostileCreatures(bot, kEncounterScanRangeYards, true);

        std::string activeName;
        if (!IsEncounterActiveNow(bot, session.rules, combatHostiles, activeName))
        {
            session.activeEncounterName.clear();
            return;
        }
        session.activeEncounterName = activeName;

        bool const movementOwnedElsewhere =
            AzerothFriendHunt::HasActiveHunt(session.botGuid) ||
            AzerothFriendBotController::HasPendingNpcInteraction(session.botGuid);

        // 1. Move-out rules (ground DynamicObjects and enemy casts), highest priority survival.
        if (!movementOwnedElsewhere && session.moveOutCooldownMs == 0 && !session.rules.moveOut.empty())
        {
            DynObjVisitor visitor{ bot, kEncounterScanRangeYards, {} };
            Cell::VisitGridObjects(bot, visitor, kEncounterScanRangeYards);

            for (MoveOutRule const& rule : session.rules.moveOut)
            {
                if (!rule.groundSpell.IsEmpty())
                {
                    for (HostileDynObj const& obj : visitor.items)
                    {
                        if (!SpellRefMatches(rule.groundSpell, obj.spellId))
                            continue;
                        float const dist = bot->GetDistance(obj.x, obj.y, obj.z);
                        if (dist <= obj.radius + 1.5f)
                        {
                            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                            if (ComputeSafePointOutside(bot, obj.x, obj.y, obj.radius, sx, sy, sz))
                            {
                                AzerothFriendPlayerbotActions::MoveToCoords(bot, sx, sy, sz, 0.5f);
                                session.moveOutCooldownMs = 1500;
                                session.lastStatusDetail = "move_out ground hazard";
                                return;
                            }
                        }
                    }
                }

                if (!rule.castSpell.IsEmpty())
                {
                    for (Creature const* caster : combatHostiles)
                    {
                        // A bot currently tanking the caster holds position for cast circles.
                        if (caster->GetVictim() == bot)
                            continue;
                        SpellEntry const* castInfo = GetUnitCastingSpell(caster);
                        if (!castInfo || !SpellRefMatches(rule.castSpell, castInfo->Id))
                            continue;
                        float const radius = (rule.yards > 0.0f) ? rule.yards : kDefaultMoveOutYards;
                        if (bot->GetDistance(caster) <= radius)
                        {
                            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                            if (ComputeSafePointOutside(bot, caster->GetPositionX(), caster->GetPositionY(), radius, sx, sy, sz))
                            {
                                AzerothFriendPlayerbotActions::MoveToCoords(bot, sx, sy, sz, 0.5f);
                                session.moveOutCooldownMs = 1500;
                                session.lastStatusDetail = "move_out cast hazard";
                                return;
                            }
                        }
                    }
                }
            }
        }

        if (session.actionCooldownMs > 0)
            return;

        // 2. Interrupt rules: interrupt matching enemy casts within 35 yards.
        if (!session.rules.interrupt.empty())
        {
            for (Creature* caster : combatHostiles)
            {
                if (bot->GetDistance(caster) > 35.0f)
                    continue;
                SpellEntry const* castInfo = GetUnitCastingSpell(caster);
                if (!castInfo)
                    continue;
                bool matched = false;
                for (SpellRef const& ref : session.rules.interrupt)
                {
                    if (SpellRefMatches(ref, castInfo->Id))
                    {
                        matched = true;
                        break;
                    }
                }
                if (matched && caster->IsNonMeleeSpellCasted(true))
                {
                    std::string msg;
                    if (AzerothFriendBotController::Interrupt(bot, master, caster->GetObjectGuid().GetCounter(), msg))
                    {
                        session.actionCooldownMs = 1000;
                        session.lastStatusDetail = "interrupted " + castInfo->SpellName[0];
                        return;
                    }
                }
            }
        }

        // 3. Dispel / no_dispel rules: inspect party/self auras within 40 yards.
        if (!session.rules.dispel.empty())
        {
            std::vector<Unit*> allies;
            allies.push_back(bot);
            if (Group* group = bot->GetGroup())
            {
                for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                {
                    Player* member = ref->getSource();
                    if (member && member != bot && member->IsInWorld() && member->IsAlive() &&
                        bot->IsInMap(member) && bot->IsWithinDistInMap(member, 40.0f))
                    {
                        allies.push_back(member);
                    }
                }
            }

            bool hasProtectedAura = false;
            bool hasPriorityDispel = false;
            for (Unit const* ally : allies)
            {
                for (auto const& pair : ally->GetSpellAuraHolderMap())
                {
                    SpellAuraHolder const* holder = pair.second;
                    if (!holder || !holder->GetSpellProto())
                        continue;
                    uint32 const auraId = holder->GetSpellProto()->Id;
                    std::string const& auraName = holder->GetSpellProto()->SpellName[0];

                    for (SpellRef const& nd : session.rules.noDispel)
                    {
                        if (SpellRefMatches(nd, auraId, auraName))
                        {
                            hasProtectedAura = true;
                            break;
                        }
                    }
                    for (SpellRef const& dp : session.rules.dispel)
                    {
                        if (SpellRefMatches(dp, auraId, auraName))
                        {
                            hasPriorityDispel = true;
                            break;
                        }
                    }
                }
            }

            if (hasPriorityDispel && !hasProtectedAura)
            {
                static char const* const kDispelActs[] = {
                    "boss tactics dispel sweep",
                    "dispel magic on party",
                    "cleanse magic on party",
                    "cleanse poison on party",
                    "cleanse disease on party",
                    "remove curse on party"
                };
                for (char const* act : kDispelActs)
                {
                    if (AzerothFriendPlayerbotActions::DoAction(bot, act))
                    {
                        session.actionCooldownMs = 1200;
                        session.lastStatusDetail = "dispelled priority aura";
                        return;
                    }
                }
            }
        }

        // 4. Target priority: kill_first and never_target.
        Unit* currentVictim = bot->GetVictim();
        if (!session.rules.killFirst.empty())
        {
            uint32 const curEntry = currentVictim ? currentVictim->GetEntry() : 0;
            if (!ContainsEntry(session.rules.killFirst, curEntry))
            {
                for (Creature* c : combatHostiles)
                {
                    if (bot->GetDistance(c) <= kKillFirstRangeYards &&
                        ContainsEntry(session.rules.killFirst, c->GetEntry()))
                    {
                        if (AzerothFriendBotController::AttackCreature(bot, c))
                        {
                            session.actionCooldownMs = 800;
                            session.lastStatusDetail = std::string("kill_first ") + c->GetName();
                            return;
                        }
                    }
                }
            }
        }

        if (currentVictim && ContainsEntry(session.rules.neverTarget, currentVictim->GetEntry()) &&
            currentVictim->GetVictim() != bot)
        {
            for (Creature* c : combatHostiles)
            {
                if (c != currentVictim && !ContainsEntry(session.rules.neverTarget, c->GetEntry()))
                {
                    if (AzerothFriendBotController::AttackCreature(bot, c))
                    {
                        session.actionCooldownMs = 800;
                        session.lastStatusDetail = std::string("avoided never_target, switched to ") + c->GetName();
                        return;
                    }
                }
            }
        }
    }

    // Advance one bounded dungeon plan step on the world thread.
    void TickDungeonPlanProgress(Player* bot, EncounterSession& session, time_t now)
    {
        if (!bot || !bot->IsInWorld() || !session.runnerActive || session.planName.empty())
            return;

        if (session.stepsCompleted >= session.maxSteps)
        {
            session.phase = RunnerPhase::Completed;
            session.runnerActive = false;
            session.lastStatusDetail = "reached max_steps bound";
            RestoreSessionStrategies(bot, session);
            return;
        }

        ai::DungeonPlan const* plan = ai::GetDungeonPlans().Find(session.planName);
        if (!plan || plan->steps.empty())
        {
            session.phase = RunnerPhase::Aborted;
            session.runnerActive = false;
            session.lastStatusDetail = "dungeon plan unavailable";
            RestoreSessionStrategies(bot, session);
            return;
        }

        if (bot->GetMapId() != plan->map)
        {
            session.phase = RunnerPhase::Aborted;
            session.runnerActive = false;
            session.lastStatusDetail = "left plan map";
            RestoreSessionStrategies(bot, session);
            return;
        }

        if (session.stepIndex >= plan->steps.size())
        {
            session.phase = RunnerPhase::Completed;
            session.runnerActive = false;
            session.lastStatusDetail = "completed all plan steps";
            RestoreSessionStrategies(bot, session);
            return;
        }

        if (session.stepStartTime > 0 && (now - session.stepStartTime) > static_cast<time_t>(session.stepTimeoutSeconds))
        {
            session.phase = RunnerPhase::Aborted;
            session.runnerActive = false;
            session.lastStatusDetail = "step timeout exceeded";
            RestoreSessionStrategies(bot, session);
            return;
        }

        ai::PlanStep const& step = plan->steps[session.stepIndex];
        auto advanceStep = [&](std::string const& note)
        {
            ++session.stepIndex;
            ++session.stepsCompleted;
            session.stepStartTime = now;
            session.lastStatusDetail = note;
            if (session.stepsCompleted >= session.maxSteps || session.stepIndex >= plan->steps.size())
            {
                session.phase = RunnerPhase::Completed;
                session.runnerActive = false;
                RestoreSessionStrategies(bot, session);
            }
        };

        bool const movementOwnedElsewhere =
            AzerothFriendHunt::HasActiveHunt(session.botGuid) ||
            AzerothFriendBotController::HasPendingNpcInteraction(session.botGuid);

        switch (step.kind)
        {
            case ai::PlanStepKind::Move:
            case ai::PlanStepKind::MoveDirect:
            {
                session.phase = RunnerPhase::Progressing;
                float const dist = bot->GetDistance(step.x, step.y, step.z);
                if (dist <= 6.0f)
                {
                    advanceStep("arrived at move step");
                    return;
                }
                if (!movementOwnedElsewhere && session.actionCooldownMs == 0)
                {
                    AzerothFriendPlayerbotActions::MoveToCoords(bot, step.x, step.y, step.z, 2.0f);
                    session.actionCooldownMs = 1500;
                    session.lastStatusDetail = "moving to step waypoint";
                }
                return;
            }
            case ai::PlanStepKind::Pull:
            case ai::PlanStepKind::Boss:
            case ai::PlanStepKind::WaitClear:
            {
                float const checkRadius = (step.radius > 1.0f) ? step.radius : 30.0f;
                std::vector<Creature*> const hostiles = CollectNearbyHostileCreatures(bot, 60.0f, false);
                Creature* targetMob = nullptr;
                for (Creature* c : hostiles)
                {
                    if (c->GetDistance(step.x, step.y, step.z) > checkRadius)
                        continue;
                    if (!step.entries.empty())
                    {
                        if (!ContainsEntry(step.entries, c->GetEntry()) && c->GetEntry() != step.entry)
                            continue;
                    }
                    else if (step.entry != 0 && c->GetEntry() != step.entry)
                    {
                        continue;
                    }
                    targetMob = c;
                    break;
                }

                if (!targetMob && !bot->IsInCombat())
                {
                    advanceStep(step.kind == ai::PlanStepKind::Boss ? "boss step cleared" : "pack cleared");
                    return;
                }

                session.phase = (step.kind == ai::PlanStepKind::Boss) ? RunnerPhase::InEncounter : RunnerPhase::Progressing;
                if (step.kind != ai::PlanStepKind::WaitClear && targetMob && !bot->GetVictim() && session.actionCooldownMs == 0)
                {
                    float const distToSpot = bot->GetDistance(step.x, step.y, step.z);
                    if (distToSpot > checkRadius + 15.0f && !movementOwnedElsewhere)
                    {
                        AzerothFriendPlayerbotActions::MoveToCoords(bot, step.x, step.y, step.z, 5.0f);
                        session.actionCooldownMs = 1500;
                    }
                    else
                    {
                        AzerothFriendBotController::AttackCreature(bot, targetMob);
                        session.actionCooldownMs = 1000;
                    }
                }
                return;
            }
            case ai::PlanStepKind::Rest:
            {
                session.phase = RunnerPhase::RestGate;
                if (bot->IsInCombat())
                    return;
                float const hpPct = bot->GetHealthPct();
                bool const needsMana = (bot->GetPowerType() == POWER_MANA && bot->GetMaxPower(POWER_MANA) > 0);
                float const manaPct = needsMana
                    ? (100.0f * static_cast<float>(bot->GetPower(POWER_MANA)) / static_cast<float>(bot->GetMaxPower(POWER_MANA)))
                    : 100.0f;
                if (hpPct >= 80.0f && manaPct >= 75.0f)
                {
                    advanceStep("rest gate satisfied");
                    return;
                }
                if (session.actionCooldownMs == 0)
                {
                    std::string msg;
                    AzerothFriendBotController::RestRecovery(bot, msg);
                    session.actionCooldownMs = 3000;
                }
                return;
            }
            case ai::PlanStepKind::Loot:
            {
                session.phase = RunnerPhase::Progressing;
                if (!bot->IsInCombat() && session.actionCooldownMs == 0)
                {
                    AzerothFriendBotController::Loot(bot);
                    session.actionCooldownMs = 1500;
                }
                advanceStep("loot step dispatched");
                return;
            }
            default:
            {
                // Interactive / scripted steps (Open, UseItem, WaitObject, Ritual, Hold, Gossip, UseOn)
                // require either commander/scripted state or explicit player interaction; advance with explicit note.
                advanceStep(std::string("skipped unsupported plan step kind: ") + ai::PlanStepKindName(step.kind));
                return;
            }
        }
    }
#endif // HAVE_TORTOISEBOTS
} // namespace

std::string SpellRef::Describe() const
{
    if (id != 0)
    {
        std::string const resolved = SpellNameOf(id);
        return resolved.empty() ? std::to_string(id) : (resolved + "#" + std::to_string(id));
    }
    return name;
}

bool EncounterRuleSet::IsEmpty() const
{
    return killFirst.empty() && neverTarget.empty() && interrupt.empty() &&
           dispel.empty() && noDispel.empty() && moveOut.empty();
}

bool EncounterRuleSet::Validate(std::string& outError) const
{
    if (triggerEntries.size() > kMaxRulesPerList || killFirst.size() > kMaxRulesPerList ||
        neverTarget.size() > kMaxRulesPerList || interrupt.size() > kMaxRulesPerList ||
        dispel.size() > kMaxRulesPerList || noDispel.size() > kMaxRulesPerList ||
        moveOut.size() > kMaxRulesPerList)
    {
        outError = "Encounter rule list exceeds maximum of 32 entries.";
        return false;
    }

    for (uint32 e : triggerEntries)
    {
        if (e == 0)
        {
            outError = "entries: entry 0 is invalid.";
            return false;
        }
    }
    for (uint32 e : killFirst)
    {
        if (e == 0)
        {
            outError = "kill_first: entry 0 is invalid.";
            return false;
        }
    }
    for (uint32 e : neverTarget)
    {
        if (e == 0)
        {
            outError = "never_target: entry 0 is invalid.";
            return false;
        }
        if (std::find(killFirst.begin(), killFirst.end(), e) != killFirst.end())
        {
            outError = "Entry " + std::to_string(e) + " cannot be in both kill_first and never_target.";
            return false;
        }
    }
    for (SpellRef const& r : interrupt)
    {
        if (r.IsEmpty())
        {
            outError = "interrupt: empty spell reference.";
            return false;
        }
    }
    for (SpellRef const& r : dispel)
    {
        if (r.IsEmpty())
        {
            outError = "dispel: empty spell reference.";
            return false;
        }
    }
    for (SpellRef const& r : noDispel)
    {
        if (r.IsEmpty())
        {
            outError = "no_dispel: empty spell reference.";
            return false;
        }
    }
    for (MoveOutRule const& m : moveOut)
    {
        if (m.castSpell.IsEmpty() && m.groundSpell.IsEmpty())
        {
            outError = "move_out: rule must specify cast or ground spell.";
            return false;
        }
        if (!m.castSpell.IsEmpty() && !m.groundSpell.IsEmpty())
        {
            outError = "move_out: rule cannot specify both cast and ground spell.";
            return false;
        }
        if (!std::isfinite(m.yards) || m.yards < 0.0f || m.yards > kMaxMoveOutYards)
        {
            outError = "move_out: yards must be between 0 and 60.";
            return false;
        }
    }
    return true;
}

std::string EncounterRuleSet::Summary() const
{
    std::ostringstream oss;
    oss << (name.empty() ? "custom" : name)
        << " (entries=" << triggerEntries.size()
        << ", kill_first=" << killFirst.size()
        << ", never_target=" << neverTarget.size()
        << ", interrupt=" << interrupt.size()
        << ", dispel=" << dispel.size()
        << ", no_dispel=" << noDispel.size()
        << ", move_out=" << moveOut.size() << ")";
    return oss.str();
}

bool ParseEncounterRules(std::string const& paramsJson, EncounterRuleSet& outRules, std::string& outError)
{
    outRules = EncounterRuleSet{};
    std::string const trimmed = TrimCopy(paramsJson);
    if (trimmed.empty() || trimmed.front() != '{')
    {
        outError = "Encounter rules must be a JSON object.";
        return false;
    }

    size_t s = 0, e = 0;
    if (FindJsonValueSpan(trimmed, "name", s, e))
        outRules.name = UnquoteJsonString(trimmed.substr(s, e - s));

    auto parseUintArray = [&](char const* key, std::vector<uint32>& dest) -> bool
    {
        if (!FindJsonValueSpan(trimmed, key, s, e))
            return true;
        for (std::string const& tok : SplitTopLevelJsonArray(trimmed.substr(s, e - s)))
        {
            uint32 val = 0;
            if (!TryParseUint32Strict(tok, val))
            {
                outError = std::string(key) + ": invalid integer entry '" + tok + "'.";
                return false;
            }
            dest.push_back(val);
        }
        return true;
    };

    auto parseSpellArray = [&](char const* key, std::vector<SpellRef>& dest) -> bool
    {
        if (!FindJsonValueSpan(trimmed, key, s, e))
            return true;
        for (std::string const& tok : SplitTopLevelJsonArray(trimmed.substr(s, e - s)))
        {
            SpellRef ref;
            if (!ParseSpellRefToken(tok, ref))
            {
                outError = std::string(key) + ": invalid spell reference '" + tok + "'.";
                return false;
            }
            dest.push_back(ref);
        }
        return true;
    };

    if (!parseUintArray("entries", outRules.triggerEntries) ||
        !parseUintArray("kill_first", outRules.killFirst) ||
        !parseUintArray("never_target", outRules.neverTarget) ||
        !parseSpellArray("interrupt", outRules.interrupt) ||
        !parseSpellArray("dispel", outRules.dispel) ||
        !parseSpellArray("no_dispel", outRules.noDispel))
    {
        return false;
    }

    if (FindJsonValueSpan(trimmed, "move_out", s, e))
    {
        for (std::string const& objRaw : SplitTopLevelJsonArray(trimmed.substr(s, e - s)))
        {
            MoveOutRule rule;
            size_t ms = 0, me = 0;
            if (FindJsonValueSpan(objRaw, "cast", ms, me))
            {
                if (!ParseSpellRefToken(objRaw.substr(ms, me - ms), rule.castSpell))
                {
                    outError = "move_out.cast: invalid spell reference.";
                    return false;
                }
            }
            if (FindJsonValueSpan(objRaw, "ground", ms, me))
            {
                if (!ParseSpellRefToken(objRaw.substr(ms, me - ms), rule.groundSpell))
                {
                    outError = "move_out.ground: invalid spell reference.";
                    return false;
                }
            }
            if (FindJsonValueSpan(objRaw, "yards", ms, me))
            {
                if (!TryParseFloatStrict(objRaw.substr(ms, me - ms), rule.yards))
                {
                    outError = "move_out.yards: invalid number.";
                    return false;
                }
            }
            outRules.moveOut.push_back(rule);
        }
    }

    return outRules.Validate(outError);
}

char const* PhaseName(RunnerPhase phase)
{
    switch (phase)
    {
        case RunnerPhase::Idle: return "idle";
        case RunnerPhase::Preflight: return "preflight";
        case RunnerPhase::Staging: return "staging";
        case RunnerPhase::Progressing: return "progressing";
        case RunnerPhase::InEncounter: return "in_encounter";
        case RunnerPhase::RestGate: return "rest_gate";
        case RunnerPhase::Completed: return "completed";
        case RunnerPhase::Aborted: return "aborted";
        default: return "unknown";
    }
}

std::string RaidStrategyForMap(uint32 mapId, bool customRaidsEnabled)
{
    switch (mapId)
    {
        case 249: return "onyxia's lair";
        case 309: return "zul'gurub";
        case 409: return "molten core";
        case 469: return "blackwing lair";
        case 509: return "ruins of ahn'qiraj";
        case 531: return "ahn'qiraj temple";
        case 533: return "naxxramas";
        case 532: return customRaidsEnabled ? "lower karazhan" : "";
        case 800: return customRaidsEnabled ? "karazhan crypt" : "";
        case 807: return customRaidsEnabled ? "emerald sanctum" : "";
        default: return "";
    }
}

bool StartRun(Player* issuer, Player* bot, RunnerStartRequest const& req, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot; (void)req;
    outMessage = "dungeon_run requires TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;
    if (!bot->IsInWorld() || !bot->IsAlive())
    {
        outMessage = "dungeon_run requires a living companion in the world.";
        return false;
    }
    if (!bot->GetGroup())
    {
        outMessage = "dungeon_run requires companion to be in a group.";
        return false;
    }
    if (TortoiseBots::BotCommands::IsInRunningDungeonRun(bot))
    {
        outMessage = "dungeon_run refused: TortoiseBots run leader (.bot run) is already driving this group.";
        return false;
    }
    if (req.hasDuration && (req.durationSeconds < kMinRunDurationSeconds || req.durationSeconds > kMaxRunDurationSeconds))
    {
        outMessage = "dungeon_run duration_seconds must be in 15..1800.";
        return false;
    }
    if (req.hasMaxSteps && (req.maxSteps < kMinMaxSteps || req.maxSteps > kMaxMaxSteps))
    {
        outMessage = "dungeon_run max_steps must be in 1..50.";
        return false;
    }
    if (req.hasStepTimeout && (req.stepTimeoutSeconds < kMinStepTimeoutSeconds || req.stepTimeoutSeconds > kMaxStepTimeoutSeconds))
    {
        outMessage = "dungeon_run step_timeout_seconds must be in 15..300.";
        return false;
    }

    std::string ruleErr;
    if (!req.encounter.Validate(ruleErr))
    {
        outMessage = "dungeon_run invalid encounter rules: " + ruleErr;
        return false;
    }

    std::string resolvedPlan = ToLowerCopy(TrimCopy(req.planName));
    uint32 startStep = req.hasStepIndex ? req.stepIndex : 0;
    if (!resolvedPlan.empty())
    {
        ai::DungeonPlan const* plan = ai::GetDungeonPlans().Find(resolvedPlan);
        if (!plan)
        {
            outMessage = "dungeon_run: unknown plan '" + resolvedPlan + "'.";
            return false;
        }
        if (bot->GetMapId() != plan->map)
        {
            outMessage = "dungeon_run: companion is on map " + std::to_string(bot->GetMapId()) +
                         ", but plan '" + resolvedPlan + "' requires map " + std::to_string(plan->map) + ".";
            return false;
        }
        if (req.hasLegIndex && !req.hasStepIndex)
        {
            bool foundLeg = false;
            for (size_t i = 0; i < plan->steps.size(); ++i)
            {
                if (plan->steps[i].leg == req.legIndex)
                {
                    startStep = static_cast<uint32>(i);
                    foundLeg = true;
                    break;
                }
            }
            if (!foundLeg)
            {
                outMessage = "dungeon_run: leg " + std::to_string(req.legIndex) + " not found in plan '" + resolvedPlan + "'.";
                return false;
            }
        }
        if (startStep >= plan->steps.size())
        {
            outMessage = "dungeon_run: step index out of range for plan '" + resolvedPlan + "'.";
            return false;
        }
    }

    // Ensure single movement owner: cancel any active hunt before starting.
    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    if (AzerothFriendHunt::HasActiveHunt(botGuid))
        AzerothFriendHunt::CancelHuntForOrder(bot, "dungeon_run started", false);

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "dungeon_run: companion has no PlayerbotAI.";
        return false;
    }

    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    EncounterSession& session = s_sessions[botGuid];
    RestoreSessionStrategies(bot, session);

    time_t const now = sWorld.GetGameTime();
    session.botGuid = botGuid;
    session.masterGuid = issuer ? issuer->GetObjectGuid().GetCounter() : 0;
    session.runnerActive = true;
    session.phase = resolvedPlan.empty() ? RunnerPhase::InEncounter : RunnerPhase::Progressing;
    session.planName = resolvedPlan;
    session.mapId = bot->GetMapId();
    session.legIndex = req.legIndex;
    session.stepIndex = startStep;
    session.stepsCompleted = 0;
    session.maxSteps = req.maxSteps;
    session.startTime = now;
    session.deadline = now + static_cast<time_t>(req.durationSeconds);
    session.stepStartTime = now;
    session.stepTimeoutSeconds = req.stepTimeoutSeconds;
    session.autoStrategies = req.autoStrategies;
    session.evalCooldownMs = 0;
    session.moveOutCooldownMs = 0;
    session.actionCooldownMs = 0;
    session.lastStatusDetail = resolvedPlan.empty() ? "encounter tactics active" : ("running plan " + resolvedPlan);
    if (!req.encounter.IsEmpty())
        session.rules = req.encounter;

    if (req.autoStrategies)
    {
        std::vector<std::string> strats = { "dungeon", "boss tactics" };
        std::string const raidStrat = RaidStrategyForMap(bot->GetMapId(), sPlayerbotAIConfig.enableCustomRaidTactics);
        if (!raidStrat.empty())
            strats.push_back(raidStrat);
        ApplyStrategyList(ai, strats, true, &session.appliedStrategies);
    }

    outMessage = "dungeon_run started: phase=" + std::string(PhaseName(session.phase)) +
                 (resolvedPlan.empty() ? "" : (", plan=" + resolvedPlan + ", step=" + std::to_string(startStep))) +
                 ", duration=" + std::to_string(req.durationSeconds) + "s.";
    return true;
#endif
}

bool StopRun(Player* issuer, Player* bot, std::string const& reason, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot; (void)reason;
    outMessage = "dungeon_run requires TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    auto it = s_sessions.find(botGuid);
    if (it == s_sessions.end() || !it->second.runnerActive)
    {
        outMessage = "dungeon_run is not active for this companion.";
        return true;
    }
    it->second.runnerActive = false;
    it->second.phase = RunnerPhase::Aborted;
    it->second.lastStatusDetail = reason.empty() ? "stopped by owner" : reason;
    RestoreSessionStrategies(bot, it->second);
    outMessage = "dungeon_run stopped (" + it->second.lastStatusDetail + ").";
    return true;
#endif
}

bool GetStatus(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot;
    outMessage = "dungeon_run requires TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    auto it = s_sessions.find(botGuid);
    if (it == s_sessions.end())
    {
        outMessage = "dungeon_run: idle (no active run or encounter rules).";
        return true;
    }

    EncounterSession const& s = it->second;
    std::ostringstream oss;
    oss << "dungeon_run: phase=" << PhaseName(s.phase)
        << ", active=" << (s.runnerActive ? "yes" : "no");
    if (!s.planName.empty())
        oss << ", plan=" << s.planName << ", step=" << s.stepIndex << ", completed=" << s.stepsCompleted << "/" << s.maxSteps;
    if (!s.activeEncounterName.empty())
        oss << ", encounter=" << s.activeEncounterName;
    if (!s.rules.IsEmpty())
        oss << ", rules=" << s.rules.Summary();
    if (!s.lastStatusDetail.empty())
        oss << " (" << s.lastStatusDetail << ")";
    outMessage = oss.str();
    return true;
#endif
}

bool SetEncounterRules(Player* issuer, Player* bot, EncounterRuleSet const& rules, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot; (void)rules;
    outMessage = "encounter_rules requires TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    std::string err;
    if (!rules.Validate(err))
    {
        outMessage = "encounter_rules invalid: " + err;
        return false;
    }

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    EncounterSession& session = s_sessions[botGuid];
    session.botGuid = botGuid;
    session.masterGuid = issuer ? issuer->GetObjectGuid().GetCounter() : 0;
    session.rules = rules;
    session.activeEncounterName.clear();
    outMessage = "encounter_rules updated: " + rules.Summary();
    return true;
#endif
}

bool ClearEncounterRules(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot;
    outMessage = "encounter_rules requires TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    auto it = s_sessions.find(botGuid);
    if (it != s_sessions.end())
    {
        it->second.rules = EncounterRuleSet{};
        it->second.activeEncounterName.clear();
    }
    outMessage = "encounter_rules cleared.";
    return true;
#endif
}

bool AuditReachability(Player* issuer, Player* bot, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot;
    outMessage = "dungeon audit requires TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "dungeon audit: companion has no PlayerbotAI.";
        return false;
    }

    uint32 const mapId = bot->GetMapId();
    std::string const raidStrat = RaidStrategyForMap(mapId, sPlayerbotAIConfig.enableCustomRaidTactics);
    bool const hasDungeon = ai->HasStrategy("dungeon", BotState::BOT_STATE_COMBAT);
    bool const hasBossTactics = ai->HasStrategy("boss tactics", BotState::BOT_STATE_COMBAT);
    bool const hasRaidStrat = !raidStrat.empty() && ai->HasStrategy(raidStrat, BotState::BOT_STATE_COMBAT);
    bool const bossTableHasMap = ai::GetBossTactics().HasMap(mapId);
    std::vector<std::string> const mapPlans = ai::GetDungeonPlans().PlansOnMap(mapId);

    std::ostringstream oss;
    oss << "map=" << mapId
        << ", dungeon_strat=" << (hasDungeon ? "on" : "off")
        << ", boss_tactics_strat=" << (hasBossTactics ? "on" : "off")
        << ", boss_tactic_rows=" << (bossTableHasMap ? "present" : "none");
    if (!raidStrat.empty())
        oss << ", raid_strat=" << raidStrat << "(" << (hasRaidStrat ? "on" : "off") << ")";
    oss << ", plans_on_map=" << mapPlans.size();
    if (!mapPlans.empty())
    {
        oss << " [";
        for (size_t i = 0; i < mapPlans.size() && i < 5; ++i)
            oss << (i > 0 ? ", " : "") << mapPlans[i];
        if (mapPlans.size() > 5)
            oss << ", ...";
        oss << "]";
    }
    outMessage = oss.str();
    return true;
#endif
}

bool ListPlans(Player* issuer, Player* bot, bool allMaps, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot; (void)allMaps;
    outMessage = "dungeon plans require TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;

    ai::DungeonPlanTable const& table = ai::GetDungeonPlans();
    if (!table.Sealed())
    {
        outMessage = "dungeon plans table is not loaded.";
        return false;
    }

    if (allMaps)
    {
        std::vector<ai::DungeonPlan const*> all = table.All();
        std::ostringstream oss;
        oss << all.size() << " plan(s) loaded";
        if (!all.empty())
        {
            oss << ": ";
            for (size_t i = 0; i < all.size() && i < 12; ++i)
                oss << (i > 0 ? ", " : "") << all[i]->name << "(map " << all[i]->map << ")";
            if (all.size() > 12)
                oss << ", ...";
        }
        outMessage = oss.str();
        return true;
    }

    uint32 const mapId = bot->GetMapId();
    std::vector<std::string> onMap = table.PlansOnMap(mapId);
    std::ostringstream oss;
    oss << onMap.size() << " plan(s) on map " << mapId;
    for (size_t i = 0; i < onMap.size() && i < 8; ++i)
        oss << (i == 0 ? ": " : ", ") << onMap[i];
    outMessage = oss.str();
    return true;
#endif
}

bool ApplyDungeonStrategy(Player* issuer, Player* bot, std::string const& strategySpec, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot; (void)strategySpec;
    outMessage = "dungeon_step requires TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;
    if (!bot->GetGroup())
    {
        outMessage = "dungeon_step requires bot to be in a group.";
        return false;
    }
    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "dungeon_step: companion has no PlayerbotAI.";
        return false;
    }

    std::string strat = ToLowerCopy(TrimCopy(strategySpec));
    if (strat.empty())
        strat = "dungeon";

    if (strat == "auto")
    {
        std::vector<std::string> strats = { "dungeon", "boss tactics" };
        std::string const raidStrat = RaidStrategyForMap(bot->GetMapId(), sPlayerbotAIConfig.enableCustomRaidTactics);
        if (!raidStrat.empty())
            strats.push_back(raidStrat);
        ApplyStrategyList(ai, strats, true);
        outMessage = "dungeon_step enabled auto dungeon/raid strategies" +
                     (raidStrat.empty() ? "." : (" (+" + raidStrat + ")."));
        return true;
    }

    char const prefix = (strat[0] == '+' || strat[0] == '-') ? strat[0] : '+';
    std::string const baseName = (strat[0] == '+' || strat[0] == '-') ? TrimCopy(strat.substr(1)) : strat;
    if (!IsKnownTortoiseDungeonStrategy(baseName))
    {
        outMessage = "dungeon_step: unknown dungeon/raid strategy '" + baseName + "'.";
        return false;
    }

    std::string const spec = std::string(1, prefix) + baseName;
    ai->ChangeStrategy(spec, BotState::BOT_STATE_COMBAT);
    ai->ChangeStrategy(spec, BotState::BOT_STATE_NON_COMBAT);
    outMessage = "dungeon_step applied strategy: " + spec;
    return true;
#endif
}

bool ExecuteRaidTactic(Player* issuer, Player* bot, std::string const& tactic,
                       std::string const& paramsJson, std::string& outMessage)
{
#if !HAVE_TORTOISEBOTS
    (void)issuer; (void)bot; (void)tactic; (void)paramsJson;
    outMessage = "raid_tactic requires TortoiseBots.";
    return false;
#else
    if (!AzerothFriendBotAdapter::VerifyOwnedBot(issuer, bot, outMessage))
        return false;
    if (!bot->GetGroup())
    {
        outMessage = "raid_tactic requires bot to be in a group.";
        return false;
    }
    PlayerbotAI* ai = PlayerbotAIStorage::Instance().GetAI(bot);
    if (!ai)
    {
        outMessage = "raid_tactic: companion has no PlayerbotAI.";
        return false;
    }

    std::string const normalized = ToLowerCopy(TrimCopy(tactic));
    if (normalized.empty())
    {
        // Allow passing encounter rule JSON directly to raid_tactic.
        EncounterRuleSet rules;
        std::string err;
        if (!paramsJson.empty() && TrimCopy(paramsJson).front() == '{' && ParseEncounterRules(paramsJson, rules, err))
            return SetEncounterRules(issuer, bot, rules, outMessage);

        outMessage = "raid_tactic requires a tactic name.";
        return false;
    }

    if (IsKnownTortoiseBossAction(normalized))
    {
        bool const ok = AzerothFriendPlayerbotActions::DoAction(bot, normalized);
        outMessage = ok ? ("raid_tactic executed: " + normalized) : ("raid_tactic could not execute: " + normalized);
        return ok;
    }

    char const prefix = (normalized[0] == '+' || normalized[0] == '-') ? normalized[0] : '+';
    std::string const baseName = (normalized[0] == '+' || normalized[0] == '-') ? TrimCopy(normalized.substr(1)) : normalized;
    if (!IsKnownTortoiseDungeonStrategy(baseName))
    {
        outMessage = "raid_tactic: unknown tactic or boss strategy '" + baseName + "'.";
        return false;
    }

    std::string const spec = std::string(1, prefix) + baseName;
    ai->ChangeStrategy(spec, BotState::BOT_STATE_COMBAT);
    outMessage = "raid_tactic applied strategy: " + spec;
    return true;
#endif
}

bool CancelRunnerForOrder(Player* bot, std::string const& reason, bool restoreStrategies)
{
#if !HAVE_TORTOISEBOTS
    (void)bot; (void)reason; (void)restoreStrategies;
    return false;
#else
    if (!bot)
        return false;
    uint32 const botGuid = bot->GetObjectGuid().GetCounter();
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    auto it = s_sessions.find(botGuid);
    if (it == s_sessions.end() || !it->second.runnerActive)
        return false;
    it->second.runnerActive = false;
    it->second.phase = RunnerPhase::Aborted;
    it->second.lastStatusDetail = reason;
    if (restoreStrategies)
        RestoreSessionStrategies(bot, it->second);
    return true;
#endif
}

bool HasActiveRunner(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
    return false;
#else
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    auto it = s_sessions.find(botGuid);
    return it != s_sessions.end() && it->second.runnerActive;
#endif
}

bool HasActiveEncounterRules(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
    return false;
#else
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    auto it = s_sessions.find(botGuid);
    return it != s_sessions.end() && !it->second.rules.IsEmpty();
#endif
}

void Update(uint32 diffMs)
{
#if !HAVE_TORTOISEBOTS
    (void)diffMs;
#else
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    if (s_sessions.empty())
        return;

    time_t const now = sWorld.GetGameTime();
    std::vector<uint32> toErase;

    for (auto& [botGuid, session] : s_sessions)
    {
        if (!session.runnerActive && session.rules.IsEmpty())
            continue;

        Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid));
        Player* master = session.masterGuid != 0
            ? sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, session.masterGuid))
            : nullptr;

        std::string denyReason;
        if (!bot || !bot->IsInWorld() || !AzerothFriendBotAdapter::VerifyOwnedBot(master, bot, denyReason))
        {
            session.runnerActive = false;
            session.phase = RunnerPhase::Aborted;
            session.lastStatusDetail = denyReason.empty() ? "companion unavailable" : denyReason;
            if (bot)
                RestoreSessionStrategies(bot, session);
            toErase.push_back(botGuid);
            continue;
        }

        if (session.runnerActive)
        {
            if (!bot->GetGroup())
            {
                session.runnerActive = false;
                session.phase = RunnerPhase::Aborted;
                session.lastStatusDetail = "left group";
                RestoreSessionStrategies(bot, session);
                continue;
            }
            if (TortoiseBots::BotCommands::IsInRunningDungeonRun(bot))
            {
                session.runnerActive = false;
                session.phase = RunnerPhase::Aborted;
                session.lastStatusDetail = "yielded to TortoiseBots run leader";
                RestoreSessionStrategies(bot, session);
                continue;
            }
            if (session.deadline > 0 && now >= session.deadline)
            {
                session.runnerActive = false;
                session.phase = RunnerPhase::Completed;
                session.lastStatusDetail = "duration bound reached";
                RestoreSessionStrategies(bot, session);
                continue;
            }
        }

        // Throttle heavy grid scans to ~250ms intervals on the world thread.
        if (session.evalCooldownMs > diffMs)
        {
            session.evalCooldownMs -= diffMs;
            continue;
        }
        session.evalCooldownMs = 250;

        TickEncounterRules(bot, master, session, 250);
        if (session.runnerActive && !session.planName.empty())
            TickDungeonPlanProgress(bot, session, now);
    }

    for (uint32 guid : toErase)
        s_sessions.erase(guid);
#endif
}

void ClearBot(uint32 botGuid)
{
#if !HAVE_TORTOISEBOTS
    (void)botGuid;
#else
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    auto it = s_sessions.find(botGuid);
    if (it != s_sessions.end())
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            RestoreSessionStrategies(bot, it->second);
        s_sessions.erase(it);
    }
#endif
}

void ClearAll()
{
#if !HAVE_TORTOISEBOTS
#else
    std::lock_guard<std::recursive_mutex> lock(s_runnerMutex);
    for (auto& [botGuid, session] : s_sessions)
    {
        if (Player* bot = sObjectAccessor.FindPlayer(ObjectGuid(HIGHGUID_PLAYER, botGuid)))
            RestoreSessionStrategies(bot, session);
    }
    s_sessions.clear();
#endif
}

} // namespace AzerothFriendEncounterRunner
