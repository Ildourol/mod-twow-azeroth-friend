#include "AzerothFriendWorldIndex.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendUtilities.h"
#include "Conditions.h"
#include "Database/DBCStores.h"
#include "Database/DatabaseEnv.h"
#include "LootMgr.h"
#include "Spells/Spell.h"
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

    constexpr int   kSpatialGridDim  = 256;
    constexpr float kSpatialGridMin  = -17066.667f;
    constexpr float kSpatialGridSpan = 34133.334f;
    constexpr float kSpatialCellSize = kSpatialGridSpan / static_cast<float>(kSpatialGridDim);

    inline std::pair<int, int> SpatialCoords(float x, float y)
    {
        int const cx = std::clamp(static_cast<int>((x - kSpatialGridMin) / kSpatialCellSize), 0, kSpatialGridDim - 1);
        int const cy = std::clamp(static_cast<int>((y - kSpatialGridMin) / kSpatialCellSize), 0, kSpatialGridDim - 1);
        return { cx, cy };
    }

    inline uint16_t SpatialCellKey(int cx, int cy)
    {
        return static_cast<uint16_t>((cx << 8) | cy);
    }

    template <typename T>
    using SpatialBucketMap = std::unordered_map<uint16_t, std::vector<T>>;

    template <typename T>
    using SpatialGridMap = std::unordered_map<uint32_t, SpatialBucketMap<T>>;

    SpatialGridMap<Spawn> g_spawns;

    struct SpawnAt
    {
        uint32_t map = 0;
        float    x = 0.0f, y = 0.0f, z = 0.0f;
    };
    std::unordered_map<uint32_t, std::vector<SpawnAt>> g_byEntry;
    std::unordered_map<uint32_t, std::vector<SpawnAt>> g_goByEntry;
    std::unordered_map<uint32_t, std::vector<uint32_t>> g_itemFromCreatures;
    std::unordered_map<uint32_t, std::vector<uint32_t>> g_itemFromObjects;

    struct LootDropRule
    {
        uint16_t conditionId = 0;
        bool     needsQuest  = false;
    };
    using LootRulesByLootId = std::unordered_map<uint32_t, std::unordered_map<uint32_t, std::vector<LootDropRule>>>;
    LootRulesByLootId g_creatureLootRules;
    LootRulesByLootId g_objectLootRules;
    std::unordered_set<uint32_t> g_questLootItems;

    struct RawLootRow
    {
        uint32_t item        = 0;
        int32_t  mincountRef = 0;
        uint16_t conditionId = 0;
        bool     needsQuest  = false;
    };
    using RawLootTable = std::unordered_map<uint32_t, std::vector<RawLootRow>>;

    void ExpandLootRows(uint32_t lootId, RawLootTable const& source, RawLootTable const& refs,
                        std::unordered_set<uint32_t>& visitedRefs,
                        std::unordered_map<uint32_t, std::vector<LootDropRule>>& outItemRules,
                        bool isRef)
    {
        auto it = (isRef ? refs : source).find(lootId);
        if (it == (isRef ? refs : source).end())
            return;

        for (RawLootRow const& row : it->second)
        {
            if (row.mincountRef < 0)
            {
                uint32_t const refId = static_cast<uint32_t>(-row.mincountRef);
                if (visitedRefs.insert(refId).second)
                    ExpandLootRows(refId, source, refs, visitedRefs, outItemRules, true);
            }
            else if (row.item != 0)
            {
                outItemRules[row.item].push_back(LootDropRule{ row.conditionId, row.needsQuest });
            }
        }
    }

    RawLootTable QueryRawLootTable(char const* tableName)
    {
        RawLootTable table;
        std::string const sql = SafeFormat(
            "SELECT entry, item, mincountOrRef, condition_id, ChanceOrQuestChance FROM {}",
            tableName);
        if (std::unique_ptr<QueryResult> res{ WorldDatabase.Query(sql.c_str()) })
        {
            do
            {
                Field* f = res->Fetch();
                uint32_t const entry = f[0].GetUInt32();
                RawLootRow row;
                row.item        = f[1].GetUInt32();
                row.mincountRef = f[2].GetInt32();
                row.conditionId = f[3].GetUInt16();
                row.needsQuest  = f[4].GetFloat() < 0.0f;
                table[entry].push_back(row);
            } while (res->NextRow());
        }
        return table;
    }

    void BuildQuestLootItemIndex()
    {
        g_questLootItems.clear();
        LootStore const* stores[] = {
            &LootTemplates_Creature, &LootTemplates_Disenchant, &LootTemplates_Fishing,
            &LootTemplates_Gameobject, &LootTemplates_Item, &LootTemplates_Mail,
            &LootTemplates_Pickpocketing, &LootTemplates_Reference, &LootTemplates_Skinning
        };
        for (auto const* store : stores)
        {
            auto result = std::unique_ptr<QueryResult>(WorldDatabase.PQuery(
                "SELECT DISTINCT item FROM %s WHERE ChanceOrQuestChance < 0 AND mincountOrRef > 0",
                store->GetName()));
            if (!result)
                continue;
            do
            {
                g_questLootItems.insert(result->Fetch()[0].GetUInt32());
            } while (result->NextRow());
        }
    }

    void BuildLootRulesForTable(char const* tableName, RawLootTable const& refs, LootRulesByLootId& outRules)
    {
        RawLootTable const raw = QueryRawLootTable(tableName);
        for (auto const& kv : raw)
        {
            std::unordered_set<uint32_t> visitedRefs;
            auto& itemMap = outRules[kv.first];
            ExpandLootRows(kv.first, raw, refs, visitedRefs, itemMap, false);
        }
    }

    bool HasEligibleLootForItem(Player* bot, LootStore const& store, LootRulesByLootId const& rules,
                                uint32_t lootId, uint32_t itemId, WorldObject const* lootTarget)
    {
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || !lootId || !itemId)
            return false;

        if (!store.HaveLootFor(lootId))
            return false;

        auto lootIt = rules.find(lootId);
        if (lootIt == rules.end())
            return false;

        auto itemIt = lootIt->second.find(itemId);
        if (itemIt == lootIt->second.end() || itemIt->second.empty())
            return false;

        bool const hasQuestForItem = bot->HasQuestForItem(itemId);
        bool const hasCoreQuestLoot = store.HaveQuestLootForPlayer(lootId, bot);

        for (LootDropRule const& rule : itemIt->second)
        {
            if (rule.needsQuest && (!hasQuestForItem || !hasCoreQuestLoot))
                continue;

            if (rule.conditionId != 0 &&
                !IsConditionSatisfied(rule.conditionId, bot, bot->GetMap(), lootTarget, CONDITION_FROM_LOOT))
                continue;

            return true;
        }
        return false;
    }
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
    SpatialGridMap<Mob> g_mobs;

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
            if (FactionTemplateEntry const* f = sObjectMgr.GetFactionTemplateEntry(race->FactionID))
                return f;
        return bot->GetFactionTemplateEntry();
    }

    bool Usable(Player* bot, const Spawn& s)
    {
        FactionTemplateEntry const* mine = OwnFaction(bot);
        FactionTemplateEntry const* theirs = sObjectMgr.GetFactionTemplateEntry(s.faction);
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
        if (GameObjectInfo const* t = sObjectMgr.GetGameObjectTemplate(entry))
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
        g_creatureLootRules.clear();
        g_objectLootRules.clear();
        BuildQuestLootItemIndex();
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

        RawLootTable const refLoot = QueryRawLootTable("reference_loot_template");
        BuildLootRulesForTable("creature_loot_template", refLoot, g_creatureLootRules);
        BuildLootRulesForTable("gameobject_loot_template", refLoot, g_objectLootRules);

        if (std::unique_ptr<QueryResult> res{ WorldDatabase.Query("SELECT entry, loot_id FROM creature_template WHERE loot_id > 0") })
        {
            do
            {
                Field* f = res->Fetch();
                uint32_t const creatureEntry = f[0].GetUInt32();
                uint32_t const lootId = f[1].GetUInt32();
                auto it = g_creatureLootRules.find(lootId);
                if (it == g_creatureLootRules.end())
                    continue;
                for (auto const& itemRules : it->second)
                    g_itemFromCreatures[itemRules.first].push_back(creatureEntry);
            } while (res->NextRow());
        }

        for (auto const& kv : sObjectMgr.GetGameObjectInfoMap())
        {
            uint32_t const goEntry = kv.first;
            uint32_t const lootId = kv.second->GetLootId();
            if (!lootId)
                continue;
            auto it = g_objectLootRules.find(lootId);
            if (it == g_objectLootRules.end())
                continue;
            for (auto const& itemRules : it->second)
                g_itemFromObjects[itemRules.first].push_back(goEntry);
        }

        // Note: tortoise-wow (Vanilla/vmangos) creature_template has no KillCredit1/KillCredit2 columns.

        std::unordered_set<uint32_t> questObjects;
        std::unordered_set<uint32_t> questItems;
        for (auto const& pair : sObjectMgr.GetQuestTemplates())
        {
            Quest const* quest = pair.second.get();
            if (!quest)
                continue;
            for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
                if (quest->ReqCreatureOrGOId[i] < 0)
                    questObjects.insert(uint32_t(-quest->ReqCreatureOrGOId[i]));
            for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                if (quest->ReqItemId[i] > 0)
                    questItems.insert(quest->ReqItemId[i]);
            for (uint8 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
                if (quest->ReqSourceId[i] > 0)
                    questItems.insert(quest->ReqSourceId[i]);
        }

        std::unordered_set<uint32_t> questLootObjects;
        for (uint32_t itemId : questItems)
        {
            auto it = g_itemFromObjects.find(itemId);
            if (it != g_itemFromObjects.end())
                questLootObjects.insert(it->second.begin(), it->second.end());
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

                if (questObjects.count(entry) || questLootObjects.count(entry))
                    g_goByEntry[entry].push_back(SpawnAt{ mapId, x, y, z });

                GameObjectInfo const* t = sObjectMgr.GetGameObjectTemplate(entry);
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
                    !(t->static_flags1 & (CREATURE_STATIC_FLAG_UNINTERACTIBLE | CREATURE_STATIC_FLAG_IMMUNE_TO_PC)))
                {
                    auto const cell = SpatialCoords(x, y);
                    g_mobs[mapId][SpatialCellKey(cell.first, cell.second)].push_back(
                        Mob{ x, y, z, entry, t->faction, uint8_t(t->level_min), uint8_t(t->level_max) });
                }

                const uint32_t flags = t->npc_flags & kServiceMask;
                if (!flags)
                    continue;
                if ((!t->name.empty() && t->name[0] == '[') || (t->flags_extra & CREATURE_FLAG_EXTRA_INVISIBLE) ||
                    (t->static_flags1 & CREATURE_STATIC_FLAG_UNINTERACTIBLE))
                    continue;

                Spawn s;
                s.x = x;
                s.y = y;
                s.z = z;
                s.entry = entry;
                s.faction = t->faction;
                s.flags = flags;
                auto const cell = SpatialCoords(x, y);
                g_spawns[mapId][SpatialCellKey(cell.first, cell.second)].push_back(s);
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
        auto const center = SpatialCoords(bot->GetPositionX(), bot->GetPositionY());
        int const maxRing = std::max({ center.first, kSpatialGridDim - 1 - center.first,
                                       center.second, kSpatialGridDim - 1 - center.second });
        for (int ring = 0; ring <= maxRing; ++ring)
        {
            for (int cx = std::max(0, center.first - ring); cx <= std::min(kSpatialGridDim - 1, center.first + ring); ++cx)
            {
                for (int cy = std::max(0, center.second - ring); cy <= std::min(kSpatialGridDim - 1, center.second + ring); ++cy)
                {
                    if (std::max(std::abs(cx - center.first), std::abs(cy - center.second)) != ring)
                        continue;
                    auto bucketIt = it->second.find(SpatialCellKey(cx, cy));
                    if (bucketIt == it->second.end())
                        continue;
                    for (const Spawn& s : bucketIt->second)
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
                }
            }
            if (best && bestDist <= static_cast<float>(ring) * kSpatialCellSize)
                break;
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
        auto const center = SpatialCoords(bot->GetPositionX(), bot->GetPositionY());
        int const maxRing = std::max({ center.first, kSpatialGridDim - 1 - center.first,
                                       center.second, kSpatialGridDim - 1 - center.second });
        for (int ring = 0; ring <= maxRing; ++ring)
        {
            for (int cx = std::max(0, center.first - ring); cx <= std::min(kSpatialGridDim - 1, center.first + ring); ++cx)
            {
                for (int cy = std::max(0, center.second - ring); cy <= std::min(kSpatialGridDim - 1, center.second + ring); ++cy)
                {
                    if (std::max(std::abs(cx - center.first), std::abs(cy - center.second)) != ring)
                        continue;
                    auto bucketIt = it->second.find(SpatialCellKey(cx, cy));
                    if (bucketIt == it->second.end())
                        continue;
                    for (const Spawn& s : bucketIt->second)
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
                }
            }
            if (best && bestDist <= static_cast<float>(ring) * kSpatialCellSize)
                break;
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
        for (auto const& bucketKv : it->second)
        {
            for (const Spawn& s : bucketKv.second)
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
                if (MapEntry const* m = sMapStorage.LookupEntry<MapEntry>(map))
                    name += SafeFormat(" [{}]", m->name);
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

    bool IsQuestLootItem(uint32_t itemId)
    {
        return g_questLootItems.count(itemId) != 0;
    }

    bool HasEligibleCreatureLootForItem(Player* bot, uint32_t lootId, uint32_t itemId,
                                        WorldObject const* lootTarget)
    {
        return HasEligibleLootForItem(bot, LootTemplates_Creature, g_creatureLootRules, lootId, itemId, lootTarget);
    }

    bool HasEligibleGameObjectLootForItem(Player* bot, uint32_t lootId, uint32_t itemId,
                                          WorldObject const* lootTarget)
    {
        return HasEligibleLootForItem(bot, LootTemplates_Gameobject, g_objectLootRules, lootId, itemId, lootTarget);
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
        auto const center = SpatialCoords(bot->GetPositionX(), bot->GetPositionY());
        int const maxRing = std::max({ center.first, kSpatialGridDim - 1 - center.first,
                                       center.second, kSpatialGridDim - 1 - center.second });
        std::vector<std::pair<float, const Mob*>> fit;
        for (const auto& band : { std::pair<int32_t, int32_t>{ 4, 1 }, std::pair<int32_t, int32_t>{ 8, 2 } })
        {
            for (int ring = 0; ring <= maxRing; ++ring)
            {
                for (int cx = std::max(0, center.first - ring); cx <= std::min(kSpatialGridDim - 1, center.first + ring); ++cx)
                {
                    for (int cy = std::max(0, center.second - ring); cy <= std::min(kSpatialGridDim - 1, center.second + ring); ++cy)
                    {
                        if (std::max(std::abs(cx - center.first), std::abs(cy - center.second)) != ring)
                            continue;
                        auto bucketIt = it->second.find(SpatialCellKey(cx, cy));
                        if (bucketIt == it->second.end())
                            continue;
                        for (const Mob& m : bucketIt->second)
                        {
                            if (m.maxLevel < level - band.first || m.minLevel > level + band.second)
                                continue;
                            FactionTemplateEntry const* theirs = sObjectMgr.GetFactionTemplateEntry(m.faction);
                            if (!theirs || !theirs->IsHostileTo(*mine))
                                continue;
                            const float d = bot->GetDistance(m.x, m.y, m.z);
                            if (d < 40.0f)
                                continue;
                            fit.emplace_back(d, &m);
                        }
                    }
                }
                if (fit.size() >= 400)
                    break;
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
        if (!bot || !bot->IsInWorld() || !bot->GetMap() || range <= 0.0f)
            return "";
        struct Giver
        {
            float       distance = 0.0f;
            uint32_t    entry    = 0;
            std::string quests;
            uint32_t    count    = 0;
        };
        FactionTemplateEntry const* mine = OwnFaction(bot);
        if (!mine)
            return "";

        std::list<Creature*> nearby;
        MaNGOS::AnyUnitInObjectRangeCheck check(bot, range);
        MaNGOS::CreatureListSearcher<MaNGOS::AnyUnitInObjectRangeCheck> searcher(nearby, check);
        Cell::VisitGridObjects(bot, searcher, range);

        std::unordered_map<uint32_t, float> nearestByEntry;
        for (Creature* c : nearby)
        {
            if (!c || !c->IsAlive() || !c->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_QUESTGIVER))
                continue;
            CreatureInfo const* t = c->GetCreatureInfo();
            FactionTemplateEntry const* theirs = t ? sObjectMgr.GetFactionTemplateEntry(t->faction) : nullptr;
            if (!theirs || mine->IsHostileTo(*theirs) || theirs->IsHostileTo(*mine))
                continue;
            uint32_t const entry = c->GetEntry();
            float const dist = bot->GetDistance(c);
            auto it = nearestByEntry.find(entry);
            if (it == nearestByEntry.end() || dist < it->second)
                nearestByEntry[entry] = dist;
        }

        QuestRelationsMap& relations = sObjectMgr.GetCreatureQuestRelationsMap();
        std::vector<Giver> givers;
        for (auto const& kv : nearestByEntry)
        {
            uint32_t const entry = kv.first;
            auto const bounds = relations.equal_range(entry);
            if (bounds.first == bounds.second)
                continue;

            Giver giver{ kv.second, entry, {}, 0 };
            for (auto q = bounds.first; q != bounds.second; ++q)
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
