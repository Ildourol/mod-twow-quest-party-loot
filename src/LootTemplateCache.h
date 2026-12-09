#pragma once

#include "Common.h"
#include "LootMgr.h"

#include <memory>
#include <unordered_map>
#include <vector>

namespace QuestPartyLoot
{
    enum class StoreKind : uint8
    {
        Creature   = 0,
        GameObject = 1,
        Reference  = 2,
    };

    struct CachedLootGroup
    {
        std::vector<LootStoreItem> explicitlyChanced;
        std::vector<LootStoreItem> equalChanced;
        bool hasConditionalEqualChanced = false;
    };

    struct CachedLootTemplate
    {
        std::vector<LootStoreItem> entries;
        std::vector<CachedLootGroup> groups;
    };

    struct CacheSnapshot
    {
        std::unordered_map<uint32, CachedLootTemplate> creature;
        std::unordered_map<uint32, CachedLootTemplate> gameobject;
        std::unordered_map<uint32, CachedLootTemplate> reference;
    };

    namespace Templates
    {
        void LoadAll();
        std::shared_ptr<CacheSnapshot const> GetSnapshot();
        CachedLootTemplate const* Find(CacheSnapshot const& snap, StoreKind kind, uint32 lootId);
    }
}
