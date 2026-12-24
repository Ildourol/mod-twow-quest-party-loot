#include "LootTemplateCache.h"

#include "Conditions.h"
#include "Database/DatabaseEnv.h"
#include "Database/QueryResult.h"
#include "Database/SQLStorages.h"
#include "Log.h"
#include "LootMgr.h"
#include "ObjectMgr.h"

#include <limits>
#include <memory>
#include <mutex>
#include <utility>

namespace
{
    std::mutex s_cacheMutex;
    std::shared_ptr<QuestPartyLoot::CacheSnapshot const> s_snapshot =
        std::make_shared<QuestPartyLoot::CacheSnapshot const>();

    void LoadStoreFromDb(char const* tableName, LootStore const& store,
        std::unordered_map<uint32, QuestPartyLoot::CachedLootTemplate>& outMap)
    {
        std::unique_ptr<QueryResult> result(WorldDatabase.PQuery(
            "SELECT entry, item, ChanceOrQuestChance, groupid, mincountOrRef, maxcount, condition_id FROM %s",
            tableName));
        if (!result)
            return;

        do
        {
            Field* fields = result->Fetch();

            uint32 const entry               = fields[0].GetUInt32();
            uint32 const item                = fields[1].GetUInt32();
            float  const chanceOrQuestChance = fields[2].GetFloat();
            uint8  const group               = fields[3].GetUInt8();
            int32  const mincountOrRef       = fields[4].GetInt32();
            uint32 const maxcount            = fields[5].GetUInt32();
            uint32 const conditionId         = fields[6].GetUInt32();

            if (maxcount > std::numeric_limits<uint8>::max())
                continue;

            if (mincountOrRef < 0 && conditionId)
                continue;

            if (conditionId)
            {
                ConditionEntry const* condition = sConditionStorage.LookupEntry<ConditionEntry>(conditionId);
                if (!condition)
                    continue;

                if (mincountOrRef < 0 && !ConditionEntry::CanBeUsedWithoutPlayer(conditionId))
                    continue;
            }

            LootStoreItem storeItem(item, chanceOrQuestChance, static_cast<int8>(group),
                conditionId, mincountOrRef, static_cast<uint8>(maxcount));

            if (!storeItem.IsValid(store, entry))
                continue;

            QuestPartyLoot::CachedLootTemplate& tmpl = outMap[entry];
            if (storeItem.group > 0 && storeItem.mincountOrRef > 0)
            {
                if (storeItem.group > tmpl.groups.size())
                    tmpl.groups.resize(storeItem.group);

                QuestPartyLoot::CachedLootGroup& grp = tmpl.groups[storeItem.group - 1];
                if (storeItem.chance != 0.0f)
                    grp.explicitlyChanced.push_back(storeItem);
                else
                {
                    grp.equalChanced.push_back(storeItem);
                    if (storeItem.conditionId != 0)
                        grp.hasConditionalEqualChanced = true;
                }
            }
            else
            {
                tmpl.entries.push_back(storeItem);
            }
        }
        while (result->NextRow());
    }
}

namespace QuestPartyLoot::Templates
{
    void LoadAll()
    {
        auto next = std::make_shared<CacheSnapshot>();

        LoadStoreFromDb("creature_loot_template", LootTemplates_Creature, next->creature);
        LoadStoreFromDb("gameobject_loot_template", LootTemplates_Gameobject, next->gameobject);
        LoadStoreFromDb("reference_loot_template", LootTemplates_Reference, next->reference);

        size_t const creatureCount = next->creature.size();
        size_t const goCount = next->gameobject.size();
        size_t const refCount = next->reference.size();

        {
            std::lock_guard<std::mutex> guard(s_cacheMutex);
            s_snapshot = std::move(next);
        }

        sLog.outString(">> [mod-twow-quest-party-loot] Cached loot templates: %zu creature, %zu gameobject, %zu reference.",
            creatureCount, goCount, refCount);
    }

    std::shared_ptr<CacheSnapshot const> GetSnapshot()
    {
        std::lock_guard<std::mutex> guard(s_cacheMutex);
        return s_snapshot;
    }

    CachedLootTemplate const* Find(CacheSnapshot const& snap, StoreKind kind, uint32 lootId)
    {
        std::unordered_map<uint32, CachedLootTemplate> const* target = nullptr;
        switch (kind)
        {
            case StoreKind::Creature:   target = &snap.creature;   break;
            case StoreKind::GameObject: target = &snap.gameobject; break;
            case StoreKind::Reference:  target = &snap.reference;  break;
            default:                    return nullptr;
        }

        auto const itr = target->find(lootId);
        return itr == target->end() ? nullptr : &itr->second;
    }
}
