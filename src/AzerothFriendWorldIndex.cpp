#include "AzerothFriendWorldIndex.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendUtilities.h"
#include "Database/DBCStores.h"
#include "Database/DatabaseEnv.h"
#include "Maps/CellImpl.h"
#include "Maps/GridMap.h"
#include "Maps/GridNotifiers.h"
#include "Maps/GridNotifiersImpl.h"
#include "Maps/Map.h"
#include "Maps/MapManager.h"
#include "ObjectMgr.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include "Objects/Player.h"
#include "QuestDef.h"
#include "SharedDefines.h"
#include "Spells/SpellMgr.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <list>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace
{
    struct Spawn
    {
        float    x = 0.0f, y = 0.0f, z = 0.0f;
        uint32_t entry   = 0;
        uint32_t faction = 0;
        uint32_t flags   = 0;
    };

    std::unordered_map<uint32_t, std::vector<Spawn>> g_spawns;

    struct SpawnAt
    {
        uint32_t map = 0;
        float    x = 0.0f, y = 0.0f, z = 0.0f;
    };
    std::unordered_map<uint32_t, std::vector<SpawnAt>> g_byEntry;
    std::unordered_map<uint32_t, std::vector<SpawnAt>> g_goByEntry;
    std::unordered_map<uint32_t, std::vector<uint32_t>> g_itemFromCreatures;
    std::unordered_map<uint32_t, std::vector<uint32_t>> g_itemFromObjects;
    const std::vector<uint32_t> kNone;
    std::unordered_map<std::string, std::vector<uint32_t>> g_byName;
    std::unordered_map<uint32_t, std::vector<SpawnAt>> g_focusById;
    std::unordered_map<uint32_t, std::string>          g_focusName;
    std::vector<SpawnAt>                               g_mailboxes;
    std::unordered_map<uint32_t, std::vector<uint32_t>> g_creditedBy;
    std::unordered_map<uint32_t, std::vector<uint32_t>> g_questEnders;

    struct Mob
    {
        float    x = 0.0f, y = 0.0f, z = 0.0f;
        uint32_t entry   = 0;
        uint32_t faction = 0;
        uint8_t  minLevel = 0, maxLevel = 0;
    };
    std::unordered_map<uint32_t, std::vector<Mob>> g_mobs;

    constexpr uint32_t kServiceMask =
        UNIT_NPC_FLAG_REPAIR | UNIT_NPC_FLAG_VENDOR | UNIT_NPC_FLAG_TRAINER |
        UNIT_NPC_FLAG_INNKEEPER | UNIT_NPC_FLAG_FLIGHTMASTER |
        UNIT_NPC_FLAG_BANKER | UNIT_NPC_FLAG_AUCTIONEER;

    uint32_t FlagFor(AutopilotService s)
    {
        switch (s)
        {
            case AutopilotService::Repair:       return UNIT_NPC_FLAG_REPAIR;
            case AutopilotService::Vendor:       return UNIT_NPC_FLAG_VENDOR;
            case AutopilotService::Trainer:      return UNIT_NPC_FLAG_TRAINER;
            case AutopilotService::Profession:   return UNIT_NPC_FLAG_TRAINER;
            case AutopilotService::Inn:          return UNIT_NPC_FLAG_INNKEEPER;
            case AutopilotService::FlightMaster: return UNIT_NPC_FLAG_FLIGHTMASTER;
            case AutopilotService::Bank:         return UNIT_NPC_FLAG_BANKER;
            case AutopilotService::Auction:      return UNIT_NPC_FLAG_AUCTIONEER;
            default:                             return 0;
        }
    }

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    FactionTemplateEntry const* OwnFaction(Player* bot)
    {
        if (!bot)
            return nullptr;
        if (ChrRacesEntry const* race = sChrRacesStore.LookupEntry(bot->GetRace()))
            if (FactionTemplateEntry const* f = sFactionTemplateStore.LookupEntry(race->FactionID))
                return f;
        return bot->GetFactionTemplateEntry();
    }

    bool Usable(Player* bot, const Spawn& s)
    {
        FactionTemplateEntry const* mine = OwnFaction(bot);
        FactionTemplateEntry const* theirs = sFactionTemplateStore.LookupEntry(s.faction);
        return mine && theirs && !mine->IsHostileTo(*theirs) && !theirs->IsHostileTo(*mine);
    }

    bool Serves(Player* bot, const Spawn& s, AutopilotService service)
    {
        if (!(s.flags & FlagFor(service)) || !Usable(bot, s))
            return false;

        if (service == AutopilotService::Trainer)
        {
            CreatureInfo const* info = sObjectMgr.GetCreatureTemplate(s.entry);
            return info && info->trainer_type == TRAINER_TYPE_CLASS &&
                   (!info->trainer_class || info->trainer_class == bot->GetClass());
        }
        if (service == AutopilotService::Profession)
        {
            CreatureInfo const* info = sObjectMgr.GetCreatureTemplate(s.entry);
            return info && info->trainer_type == TRAINER_TYPE_TRADESKILLS;
        }
        return true;
    }

    std::string NameOf(uint32_t entry)
    {
        if (CreatureInfo const* t = sObjectMgr.GetCreatureTemplate(entry))
            return t->name;
        return std::to_string(entry);
    }

    std::string ObjectNameOf(uint32_t entry)
    {
        if (GameObjectInfo const* t = sObjectMgr.GetGameObjectInfo(entry))
            return t->name;
        return std::to_string(entry);
    }

    bool InZone(uint32_t zoneId, float x, float y)
    {
        float zx = x, zy = y;
        Map2ZoneCoordinates(zx, zy, zoneId);
        return zx >= 0.0f && zx <= 100.0f && zy >= 0.0f && zy <= 100.0f;
    }

    std::string ZoneName(uint32_t zoneId)
    {
        if (AreaEntry const* area = AreaEntry::GetById(zoneId))
            if (area->Name && *area->Name)
                return area->Name;
        return std::to_string(zoneId);
    }

    bool IsProfessionLine(SkillLineEntry const* line)
    {
        return line && (line->categoryId == SKILL_CATEGORY_PROFESSION || line->categoryId == SKILL_CATEGORY_SECONDARY) &&
               line->name[0] && *line->name[0];
    }

    uint32_t SkillOfSpell(uint32_t spellId, int depth = 0)
    {
        SpellEntry const* info = sSpellMgr.GetSpellEntry(spellId);
        if (!info || depth > 1)
            return 0;
        for (uint32 i = 0; i < MAX_EFFECT_INDEX; ++i)
        {
            if ((info->Effect[i] == SPELL_EFFECT_SKILL || info->Effect[i] == SPELL_EFFECT_SKILL_STEP) && info->EffectMiscValue[i] > 0)
                if (IsProfessionLine(sSkillLineStore.LookupEntry(uint32_t(info->EffectMiscValue[i]))))
                    return uint32_t(info->EffectMiscValue[i]);
            if (info->Effect[i] == SPELL_EFFECT_LEARN_SPELL && info->EffectTriggerSpell[i])
                if (uint32_t skill = SkillOfSpell(info->EffectTriggerSpell[i], depth + 1))
                    return skill;
        }
        return 0;
    }

    uint32_t TrainerSkill(uint32_t entry)
    {
        static std::unordered_map<uint32_t, uint32_t> cache;
        auto it = cache.find(entry);
        if (it != cache.end())
            return it->second;

        uint32_t skill = 0;
        CreatureInfo const* info = sObjectMgr.GetCreatureTemplate(entry);
        if (info && info->trainer_type == TRAINER_TYPE_TRADESKILLS)
        {
            if (TrainerSpellData const* data = sObjectMgr.GetNpcTrainerSpells(entry))
            {
                for (auto const& pair : data->spellList)
                {
                    if (pair.second.reqSkill && IsProfessionLine(sSkillLineStore.LookupEntry(pair.second.reqSkill)))
                        skill = pair.second.reqSkill;
                    else
                        skill = SkillOfSpell(pair.second.spell);
                    if (skill)
                        break;
                }
            }
        }
        cache[entry] = skill;
        return skill;
    }

    struct LivingCreatureCheck
    {
        Player* bot;
        float   range;
        bool operator()(Creature* c) const { return c && c->IsAlive() && bot->IsWithinDistInMap(c, range); }
    };
}

const char* AutopilotService_Name(AutopilotService s)
{
    switch (s)
    {
        case AutopilotService::Repair:       return "repair";
        case AutopilotService::Vendor:       return "vendor";
        case AutopilotService::Trainer:      return "trainer";
        case AutopilotService::Profession:   return "profession trainer";
        case AutopilotService::Inn:          return "inn";
        case AutopilotService::FlightMaster: return "flightmaster";
        case AutopilotService::Bank:         return "bank";
        case AutopilotService::Auction:      return "auction house";
        default:                             return "?";
    }
}

bool AutopilotService_FromName(const std::string& raw, AutopilotService& out)
{
    const std::string n = Lower(raw);
    if (n == "repair" || n == "armorer" || n == "smith")                 { out = AutopilotService::Repair;       return true; }
    if (n == "vendor" || n == "merchant" || n == "shop" || n == "sell")  { out = AutopilotService::Vendor;       return true; }
    if (n == "trainer" || n == "class trainer")                          { out = AutopilotService::Trainer;      return true; }
    if (n == "profession" || n == "profession trainer")                  { out = AutopilotService::Profession;   return true; }
    if (n == "inn" || n == "innkeeper" || n == "tavern")                 { out = AutopilotService::Inn;          return true; }
    if (n == "flightmaster" || n == "flight master" || n == "flight")    { out = AutopilotService::FlightMaster; return true; }
    if (n == "bank" || n == "banker")                                    { out = AutopilotService::Bank;         return true; }
    if (n == "auction" || n == "auctioneer" || n == "auction house" || n == "ah") { out = AutopilotService::Auction; return true; }
    return false;
}

namespace AzerothFriendWorldIndex
{
    void Build()
    {
        g_spawns.clear();
        g_byEntry.clear();
        g_questEnders.clear();
        g_byName.clear();
        g_goByEntry.clear();
        g_itemFromCreatures.clear();
        g_itemFromObjects.clear();
        g_focusById.clear();
        g_focusName.clear();
        g_mailboxes.clear();
        g_creditedBy.clear();
        g_mobs.clear();

        if (std::unique_ptr<QueryResult> res{ WorldDatabase.Query("SELECT id, quest FROM creature_involvedrelation") })
        {
            do
            {
                Field* f = res->Fetch();
                g_questEnders[f[1].GetUInt32()].push_back(f[0].GetUInt32());
            } while (res->NextRow());
        }

        if (std::unique_ptr<QueryResult> res{ WorldDatabase.Query("SELECT entry, item FROM creature_loot_template") })
        {
            do
            {
                Field* f = res->Fetch();
                g_itemFromCreatures[f[1].GetUInt32()].push_back(f[0].GetUInt32());
            } while (res->NextRow());
        }

        if (std::unique_ptr<QueryResult> res{ WorldDatabase.Query("SELECT entry, item FROM gameobject_loot_template") })
        {
            do
            {
                Field* f = res->Fetch();
                g_itemFromObjects[f[1].GetUInt32()].push_back(f[0].GetUInt32());
            } while (res->NextRow());
        }

        // Note: tortoise-wow (Vanilla/vmangos) creature_template has no KillCredit1/KillCredit2 columns.

        std::unordered_set<uint32_t> questObjects;
        for (auto const& pair : sObjectMgr.GetQuestTemplates())
        {
            Quest const* quest = pair.second.get();
            for (uint8 i = 0; quest && i < QUEST_OBJECTIVES_COUNT; ++i)
                if (quest->ReqCreatureOrGOId[i] < 0)
                    questObjects.insert(uint32_t(-quest->ReqCreatureOrGOId[i]));
        }

        if (std::unique_ptr<QueryResult> res{ WorldDatabase.Query("SELECT id, map, position_x, position_y, position_z FROM gameobject") })
        {
            do
            {
                Field* f = res->Fetch();
                uint32_t const entry = f[0].GetUInt32();
                uint32_t const mapId = f[1].GetUInt32();
                float const x = f[2].GetFloat();
                float const y = f[3].GetFloat();
                float const z = f[4].GetFloat();

                if (questObjects.count(entry))
                    g_goByEntry[entry].push_back(SpawnAt{ mapId, x, y, z });

                GameObjectInfo const* t = sObjectMgr.GetGameObjectInfo(entry);
                if (!t)
                    continue;
                if (t->type == GAMEOBJECT_TYPE_MAILBOX)
                    g_mailboxes.push_back(SpawnAt{ mapId, x, y, z });
                if (t->type == GAMEOBJECT_TYPE_SPELL_FOCUS && t->spellFocus.focusId)
                {
                    g_focusById[t->spellFocus.focusId].push_back(SpawnAt{ mapId, x, y, z });
                    g_focusName.emplace(t->spellFocus.focusId, t->name);
                }
            } while (res->NextRow());
        }

        size_t count = 0;
        if (std::unique_ptr<QueryResult> res{ WorldDatabase.Query("SELECT id, map, position_x, position_y, position_z FROM creature") })
        {
            do
            {
                Field* f = res->Fetch();
                uint32_t const entry = f[0].GetUInt32();
                uint32_t const mapId = f[1].GetUInt32();
                float const x = f[2].GetFloat();
                float const y = f[3].GetFloat();
                float const z = f[4].GetFloat();

                g_byEntry[entry].push_back(SpawnAt{ mapId, x, y, z });
                CreatureInfo const* t = sObjectMgr.GetCreatureTemplate(entry);
                if (!t)
                    continue;
                if (g_byEntry[entry].size() == 1)
                    g_byName[Lower(t->name)].push_back(entry);

                if (!t->npc_flags && t->rank == CREATURE_ELITE_NORMAL && t->type != CREATURE_TYPE_CRITTER &&
                    !(t->unit_flags & (UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_IMMUNE_TO_PLAYER)))
                {
                    g_mobs[mapId].push_back(Mob{ x, y, z, entry, t->faction, uint8_t(t->level_min), uint8_t(t->level_max) });
                }

                const uint32_t flags = t->npc_flags & kServiceMask;
                if (!flags)
                    continue;
                if ((!t->name.empty() && t->name[0] == '[') || (t->flags_extra & CREATURE_FLAG_EXTRA_INVISIBLE) ||
                    (t->unit_flags & UNIT_FLAG_NOT_SELECTABLE))
                    continue;

                Spawn s;
                s.x = x;
                s.y = y;
                s.z = z;
                s.entry = entry;
                s.faction = t->faction;
                s.flags = flags;
                g_spawns[mapId].push_back(s);
                ++count;
            } while (res->NextRow());
        }
        AF_LOG_INFO("Autopilot World Index: indexed {} service NPC spawns.", count);
    }

    bool NearestService(Player* bot, AutopilotService service, AutopilotPlace& out)
    {
        if (!bot)
            return false;
        auto it = g_spawns.find(bot->GetMapId());
        if (it == g_spawns.end())
            return false;

        const Spawn* best = nullptr;
        float bestDist = 0.0f;
        for (const Spawn& s : it->second)
        {
            if (!Serves(bot, s, service))
                continue;
            const float d = bot->GetDistance(s.x, s.y, s.z);
            if (!best || d < bestDist)
            {
                best     = &s;
                bestDist = d;
            }
        }
        if (!best)
            return false;

        out.map      = bot->GetMapId();
        out.x        = best->x;
        out.y        = best->y;
        out.z        = best->z;
        out.entry    = best->entry;
        out.name     = NameOf(best->entry);
        out.distance = bestDist;
        return true;
    }

    uint32_t ProfessionSkill(const std::string& raw, std::string& display)
    {
        const std::string name = Lower(raw);
        if (name.empty())
            return 0;
        for (uint32_t i = 0; i < sSkillLineStore.GetNumRows(); ++i)
        {
            SkillLineEntry const* line = sSkillLineStore.LookupEntry(i);
            if (!IsProfessionLine(line))
                continue;
            const std::string lineName = Lower(line->name[0]);
            if (lineName == name || (name.size() >= 4 && lineName.rfind(name, 0) == 0))
            {
                display = line->name[0];
                return line->id;
            }
        }
        return 0;
    }

    std::string ProfessionNames()
    {
        std::vector<std::string> names;
        for (uint32_t i = 0; i < sSkillLineStore.GetNumRows(); ++i)
        {
            SkillLineEntry const* line = sSkillLineStore.LookupEntry(i);
            if (IsProfessionLine(line))
                names.push_back(line->name[0]);
        }
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        std::string out;
        for (const std::string& n : names)
            out += (out.empty() ? "" : ", ") + n;
        return out;
    }

    bool NearestProfessionTrainer(Player* bot, uint32_t skillId, AutopilotPlace& out)
    {
        if (!bot)
            return false;
        auto it = g_spawns.find(bot->GetMapId());
        if (it == g_spawns.end())
            return false;

        const Spawn* best = nullptr;
        float bestDist = 0.0f;
        for (const Spawn& s : it->second)
        {
            if (!Serves(bot, s, AutopilotService::Profession) || TrainerSkill(s.entry) != skillId)
                continue;
            const float d = bot->GetDistance(s.x, s.y, s.z);
            if (!best || d < bestDist)
            {
                best     = &s;
                bestDist = d;
            }
        }
        if (!best)
            return false;

        out.map      = bot->GetMapId();
        out.x        = best->x;
        out.y        = best->y;
        out.z        = best->z;
        out.entry    = best->entry;
        out.name     = NameOf(best->entry);
        out.distance = bestDist;
        return true;
    }

    bool ZonePlace(Player* bot, uint32_t zoneId, AutopilotPlace& out, std::string& why)
    {
        if (!bot)
            return false;
        AreaEntry const* area = AreaEntry::GetById(zoneId);
        if (!area)
        {
            why = "unknown zone";
            return false;
        }
        auto it = g_spawns.find(area->MapId);
        if (it == g_spawns.end())
        {
            why = "no known destination in that zone";
            return false;
        }

        float cx = 50.0f, cy = 50.0f;
        Zone2MapCoordinates(cx, cy, zoneId);

        const Spawn* best = nullptr;
        float bestDist = 0.0f;
        for (const Spawn& s : it->second)
        {
            if (!Usable(bot, s) || !InZone(zoneId, s.x, s.y))
                continue;
            const float d = std::hypot(s.x - cx, s.y - cy);
            if (!best || d < bestDist)
            {
                best     = &s;
                bestDist = d;
            }
        }
        if (!best)
        {
            why = "no friendly town or camp found in that zone";
            return false;
        }

        out.map      = area->MapId;
        out.x        = best->x;
        out.y        = best->y;
        out.z        = best->z;
        out.entry    = best->entry;
        out.name     = NameOf(best->entry);
        out.distance = area->MapId == bot->GetMapId() ? bot->GetDistance(best->x, best->y, best->z) : 0.0f;
        return true;
    }

    uint32_t FindZone(const std::string& name, std::string& display)
    {
        std::string want = Lower(name);
        size_t const first = want.find_first_not_of(" \t");
        if (first == std::string::npos)
            return 0;
        want.erase(0, first);
        want.erase(want.find_last_not_of(" \t") + 1);
        if (want.empty())
            return 0;

        uint32_t sub = 0, partial = 0;
        std::string subDisplay, partialDisplay;
        for (auto itr = sAreaStorage.begin<AreaEntry>(); itr < sAreaStorage.end<AreaEntry>(); ++itr)
        {
            AreaEntry const* area = *itr;
            if (!area || !area->Name || !*area->Name)
                continue;

            const std::string have = Lower(area->Name);
            if (area->ZoneId == 0)
            {
                if (have == want)
                {
                    display = area->Name;
                    return area->Id;
                }
                if (!partial && (have.find(want) != std::string::npos || want.find(have) != std::string::npos))
                {
                    partial        = area->Id;
                    partialDisplay = area->Name;
                }
            }
            else if (!sub && have == want)
            {
                if (AreaEntry const* zone = AreaEntry::GetById(area->ZoneId))
                {
                    sub        = zone->Id;
                    subDisplay = SafeFormat("{} ({})", area->Name, zone->Name ? zone->Name : "");
                }
            }
        }
        if (sub)
        {
            display = subDisplay;
            return sub;
        }
        display = partialDisplay;
        return partial;
    }

    std::string DescribeServices(Player* bot)
    {
        if (!bot)
            return "";
        std::string out;
        for (uint8_t i = 0; i < static_cast<uint8_t>(AutopilotService::Count); ++i)
        {
            const AutopilotService service = static_cast<AutopilotService>(i);
            AutopilotPlace place;
            if (!NearestService(bot, service, place))
                continue;

            const uint32_t zone = sTerrainMgr.GetZoneId(place.map, place.x, place.y, place.z);
            out += SafeFormat("{}{}: {} ({}, {} yd)", out.empty() ? "" : "; ", AutopilotService_Name(service),
                              place.name, ZoneName(zone), static_cast<uint32_t>(place.distance));
        }
        return out;
    }

    std::string ZonesForLevel(Player* bot)
    {
        if (!bot)
            return "";
        const int32_t level = static_cast<int32_t>(bot->GetLevel());
        std::vector<std::pair<int32_t, std::string>> zones;
        for (auto itr = sAreaStorage.begin<AreaEntry>(); itr < sAreaStorage.end<AreaEntry>(); ++itr)
        {
            AreaEntry const* area = *itr;
            if (!area || area->ZoneId != 0 || area->AreaLevel <= 0 || !area->Name || !*area->Name)
                continue;
            const uint32_t map = area->MapId;
            // Vanilla Eastern Kingdoms (0) and Kalimdor (1) only
            if (map != 0 && map != 1)
                continue;
            if (area->AreaLevel < level - 4 || area->AreaLevel > level + 6)
                continue;

            std::string name = area->Name;
            if (map != bot->GetMapId())
                if (MapEntry const* m = sMapStore.LookupEntry(map))
                    name += SafeFormat(" [{}]", m->name[0]);
            zones.emplace_back(area->AreaLevel, std::move(name));
        }

        std::sort(zones.begin(), zones.end(), [level](const auto& a, const auto& b)
        {
            return std::abs(a.first - level) < std::abs(b.first - level);
        });

        std::string out;
        for (size_t i = 0; i < zones.size() && i < 14; ++i)
            out += SafeFormat("{}{} ({})", out.empty() ? "" : ", ", zones[i].second, zones[i].first);
        return out;
    }

    bool SpawnBeyond(Player* bot, const std::vector<uint32_t>& creatures,
                     const std::vector<uint32_t>& objects, float minDistance, AutopilotPlace& out)
    {
        if (!bot)
            return false;
        const SpawnAt* best = nullptr;
        uint32_t bestEntry = 0;
        bool bestIsObject = false;
        float bestDist = 0.0f;
        auto scan = [&](const std::unordered_map<uint32_t, std::vector<SpawnAt>>& index,
                        const std::vector<uint32_t>& entries, bool isObject)
        {
            for (uint32_t entry : entries)
            {
                auto it = index.find(entry);
                if (it == index.end())
                    continue;
                for (const SpawnAt& s : it->second)
                {
                    if (s.map != bot->GetMapId())
                        continue;
                    const float d = bot->GetDistance(s.x, s.y, s.z);
                    if (d < minDistance)
                        continue;
                    if (!best || d < bestDist)
                    {
                        best         = &s;
                        bestEntry    = entry;
                        bestIsObject = isObject;
                        bestDist     = d;
                    }
                }
            }
        };
        scan(g_byEntry, creatures, false);
        scan(g_goByEntry, objects, true);
        if (!best)
            return false;
        out.map      = best->map;
        out.x        = best->x;
        out.y        = best->y;
        out.z        = best->z;
        out.entry    = bestEntry;
        out.name     = bestIsObject ? ObjectNameOf(bestEntry) : NameOf(bestEntry);
        out.distance = bestDist;
        return true;
    }

    const std::vector<uint32_t>& CreaturesDropping(uint32_t item)
    {
        auto it = g_itemFromCreatures.find(item);
        return it == g_itemFromCreatures.end() ? kNone : it->second;
    }

    const std::vector<uint32_t>& ObjectsHolding(uint32_t item)
    {
        auto it = g_itemFromObjects.find(item);
        return it == g_itemFromObjects.end() ? kNone : it->second;
    }

    bool NearestSpawn(Player* bot, uint32_t entry, AutopilotPlace& out)
    {
        if (!bot)
            return false;
        auto it = g_byEntry.find(entry);
        if (it == g_byEntry.end() || it->second.empty())
            return false;

        const SpawnAt* best = nullptr;
        float bestDist = 0.0f;
        for (const SpawnAt& s : it->second)
        {
            if (s.map != bot->GetMapId())
                continue;
            const float d = bot->GetDistance(s.x, s.y, s.z);
            if (!best || d < bestDist)
            {
                best     = &s;
                bestDist = d;
            }
        }
        if (!best)
            best = &it->second.front();

        out.map      = best->map;
        out.x        = best->x;
        out.y        = best->y;
        out.z        = best->z;
        out.entry    = entry;
        out.name     = NameOf(entry);
        out.distance = best->map == bot->GetMapId() ? bestDist : 0.0f;
        return true;
    }

    const std::vector<uint32_t>& QuestEnders(uint32_t questId)
    {
        static const std::vector<uint32_t> kNoneEnders;
        auto it = g_questEnders.find(questId);
        return it == g_questEnders.end() ? kNoneEnders : it->second;
    }

    bool HuntingGround(Player* bot, AutopilotPlace& out)
    {
        if (!bot)
            return false;
        auto it = g_mobs.find(bot->GetMapId());
        FactionTemplateEntry const* mine = OwnFaction(bot);
        if (it == g_mobs.end() || !mine)
            return false;

        const int32_t level = static_cast<int32_t>(bot->GetLevel());
        std::vector<std::pair<float, const Mob*>> fit;
        for (const auto& band : { std::pair<int32_t, int32_t>{ 4, 1 }, std::pair<int32_t, int32_t>{ 8, 2 } })
        {
            for (const Mob& m : it->second)
            {
                if (m.maxLevel < level - band.first || m.minLevel > level + band.second)
                    continue;
                FactionTemplateEntry const* theirs = sFactionTemplateStore.LookupEntry(m.faction);
                if (!theirs || !theirs->IsHostileTo(*mine))
                    continue;
                const float d = bot->GetDistance(m.x, m.y, m.z);
                if (d < 40.0f)
                    continue;
                fit.emplace_back(d, &m);
            }
            if (!fit.empty())
                break;
        }
        if (fit.empty())
            return false;

        std::sort(fit.begin(), fit.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        const size_t pool = std::min<size_t>(fit.size(), 400);
        const Mob* best = nullptr;
        for (size_t i = 0; i < pool && !best; ++i)
        {
            uint32_t nearby = 0;
            for (size_t j = 0; j < pool && nearby < 3; ++j)
                if (j != i && std::hypot(fit[i].second->x - fit[j].second->x, fit[i].second->y - fit[j].second->y) < 40.0f)
                    ++nearby;
            if (nearby >= 3)
                best = fit[i].second;
        }
        if (!best)
            best = fit.front().second;

        out.map      = bot->GetMapId();
        out.x        = best->x;
        out.y        = best->y;
        out.z        = best->z;
        out.entry    = best->entry;
        out.name     = SafeFormat("{} (level {}-{})", NameOf(best->entry), uint32_t(best->minLevel), uint32_t(best->maxLevel));
        out.distance = bot->GetDistance(best->x, best->y, best->z);
        return true;
    }

    bool NearestSpellFocus(Player* bot, uint32_t focusId, AutopilotPlace& out)
    {
        if (!bot)
            return false;
        auto it = g_focusById.find(focusId);
        if (it == g_focusById.end())
            return false;
        const SpawnAt* best = nullptr;
        float bestDist = 0.0f;
        for (const SpawnAt& s : it->second)
        {
            if (s.map != bot->GetMapId())
                continue;
            const float d = bot->GetDistance(s.x, s.y, s.z);
            if (!best || d < bestDist)
            {
                best     = &s;
                bestDist = d;
            }
        }
        if (!best)
            return false;
        out.map      = best->map;
        out.x        = best->x;
        out.y        = best->y;
        out.z        = best->z;
        out.entry    = 0;
        out.name     = SpellFocusName(focusId);
        out.distance = bestDist;
        return true;
    }

    std::string SpellFocusName(uint32_t focusId)
    {
        auto it = g_focusName.find(focusId);
        return it == g_focusName.end() ? std::string("a crafting station") : it->second;
    }

    bool NearestMailbox(Player* bot, AutopilotPlace& out)
    {
        if (!bot)
            return false;
        const SpawnAt* best = nullptr;
        float bestDist = 0.0f;
        for (const SpawnAt& s : g_mailboxes)
        {
            if (s.map != bot->GetMapId())
                continue;
            const float d = bot->GetDistance(s.x, s.y, s.z);
            if (!best || d < bestDist)
            {
                best     = &s;
                bestDist = d;
            }
        }
        if (!best)
            return false;
        out.map      = best->map;
        out.x        = best->x;
        out.y        = best->y;
        out.z        = best->z;
        out.entry    = 0;
        out.name     = "the mailbox";
        out.distance = bestDist;
        return true;
    }

    bool FindNpc(Player* bot, const std::string& rawName, AutopilotPlace& out)
    {
        if (!bot)
            return false;
        const std::string name = Lower(rawName);
        if (name.size() < 3)
            return false;
        std::vector<uint32_t> entries;
        auto exact = g_byName.find(name);
        if (exact != g_byName.end())
            entries = exact->second;
        else if (name.size() >= 5)
            for (auto const& pair : g_byName)
                if (pair.first.find(name) != std::string::npos)
                    entries.insert(entries.end(), pair.second.begin(), pair.second.end());
        if (entries.empty())
            return false;

        bool found = false;
        for (uint32_t entry : entries)
        {
            AutopilotPlace p;
            if (!NearestSpawn(bot, entry, p))
                continue;
            const bool here = p.map == bot->GetMapId();
            const bool bestHere = found && out.map == bot->GetMapId();
            if (!found || (here && (!bestHere || p.distance < out.distance)))
            {
                out   = p;
                found = true;
            }
        }
        return found;
    }

    bool PreyNear(Player* bot, float range, AutopilotPlace& out)
    {
        if (!bot || !bot->GetMap())
            return false;
        FactionTemplateEntry const* mine = OwnFaction(bot);
        if (!mine)
            return false;

        std::list<Creature*> found;
        LivingCreatureCheck check{ bot, range };
        MaNGOS::CreatureListSearcher<LivingCreatureCheck> searcher(found, check);
        Cell::VisitGridObjects(bot, searcher, range);

        const int32_t level = static_cast<int32_t>(bot->GetLevel());
        Creature* best = nullptr;
        float bestDist = 0.0f;
        for (Creature* c : found)
        {
            CreatureInfo const* t = c->GetCreatureInfo();
            if (!t || t->npc_flags || t->rank != CREATURE_ELITE_NORMAL || t->type == CREATURE_TYPE_CRITTER ||
                c->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE) ||
                c->IsInCombat())
                continue;
            const int32_t theirs = static_cast<int32_t>(c->GetLevel());
            if (theirs < level - 8 || theirs > level + 2)
                continue;
            FactionTemplateEntry const* faction = c->GetFactionTemplateEntry();
            if (!faction || !faction->IsHostileTo(*mine))
                continue;
            const float d = bot->GetDistance(c);
            if (!best || d < bestDist)
            {
                best     = c;
                bestDist = d;
            }
        }
        if (!best)
            return false;
        out.map      = best->GetMapId();
        out.x        = best->GetPositionX();
        out.y        = best->GetPositionY();
        out.z        = best->GetPositionZ();
        out.entry    = best->GetEntry();
        out.name     = SafeFormat("{} (level {})", best->GetName(), best->GetLevel());
        out.distance = bestDist;
        return true;
    }

    std::string QuestsOnOffer(Player* bot, float range)
    {
        if (!bot)
            return "";
        struct Giver
        {
            float       distance = 0.0f;
            uint32_t    entry    = 0;
            std::string quests;
            uint32_t    count    = 0;
        };
        std::vector<Giver> givers;
        FactionTemplateEntry const* mine = OwnFaction(bot);
        QuestRelationsMap& relations = sObjectMgr.GetCreatureQuestRelationsMap();
        if (!mine)
            return "";

        for (auto it = relations.begin(); it != relations.end();)
        {
            const uint32_t entry = it->first;
            const auto     end   = relations.upper_bound(entry);

            float nearest = range + 1.0f;
            auto spawns = g_byEntry.find(entry);
            if (spawns != g_byEntry.end())
                for (const SpawnAt& s : spawns->second)
                    if (s.map == bot->GetMapId())
                        nearest = std::min(nearest, bot->GetDistance(s.x, s.y, s.z));

            CreatureInfo const* t = nearest <= range ? sObjectMgr.GetCreatureTemplate(entry) : nullptr;
            FactionTemplateEntry const* theirs = t ? sFactionTemplateStore.LookupEntry(t->faction) : nullptr;
            if (theirs && !mine->IsHostileTo(*theirs) && !theirs->IsHostileTo(*mine))
            {
                Giver giver{ nearest, entry, {}, 0 };
                for (auto q = it; q != end; ++q)
                {
                    Quest const* quest = sObjectMgr.GetQuestTemplate(q->second);
                    if (!quest || !bot->CanTakeQuest(quest, false))
                        continue;
                    const int32 level = quest->GetQuestLevel() > 0 ? quest->GetQuestLevel() : int32(bot->GetLevel());
                    if (level + 5 < int32(bot->GetLevel()))
                        continue;
                    if (++giver.count <= 3)
                        giver.quests += SafeFormat("{}[{}] {} (level {})", giver.quests.empty() ? "" : ", ",
                                                   quest->GetQuestId(), quest->GetTitle(), level);
                }
                if (giver.count)
                    givers.push_back(std::move(giver));
            }
            it = end;
        }

        std::sort(givers.begin(), givers.end(), [](const Giver& a, const Giver& b) { return a.distance < b.distance; });
        std::string out;
        for (size_t i = 0; i < givers.size() && i < 5; ++i)
        {
            const Giver& g = givers[i];
            CreatureInfo const* t = sObjectMgr.GetCreatureTemplate(g.entry);
            out += SafeFormat("{}{} ({} yd): {}{}", out.empty() ? "" : "; ", t ? t->name : std::string("?"),
                              uint32_t(g.distance), g.quests,
                              g.count > 3 ? SafeFormat(" and {} more", g.count - 3) : std::string());
        }
        return out;
    }

    const std::vector<uint32_t>& CreditedBy(uint32_t entry)
    {
        auto it = g_creditedBy.find(entry);
        return it == g_creditedBy.end() ? kNone : it->second;
    }
}
