/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-quest-party-loot
 *
 * Forced quest drops, personal loot, and corpse unlootedCount handling
 * implemented via native Tortoise vMaNGOS LootScript hooks.
 */

#include "Config/Config.h"
#include "Database/DatabaseEnv.h"
#include "Database/QueryResult.h"
#include "Group/Group.h"
#include "Log.h"
#include "LootMgr.h"
#include "Maps/Map.h"
#include "ObjectMgr.h"
#include "Objects/ItemPrototype.h"
#include "Objects/Player.h"
#include "ScriptObjects.h"
#include "Util.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace
{
    struct GenerationSettings
    {
        bool   enabled                = true;
        bool   debug                  = false;

        float  distance               = 100.0f;
        bool   includeRaid            = true;
        bool   requireAlive           = true;
        bool   corpseQuestCopies      = true;

        bool   forceQuestDrop         = false;
        float  forceQuestDropChance   = 100.0f;

        bool   personalLoot           = false;
        bool   personalLootRequireGroup = true;
        bool   personalLootWorldOnly  = true;
        uint32 personalLootMaxQuality = 2;
    };

    std::mutex g_settingsMutex;
    GenerationSettings g_settings;

    std::once_flag g_questLootCacheOnce;
    std::unordered_map<uint32, std::vector<LootStoreItem>> g_creatureQuestLootCache;

    void EnsureCreatureQuestLootCache();

    float ClampFiniteFloat(float value, float minVal, float maxVal, float fallback)
    {
        if (!std::isfinite(value))
            return fallback;
        return std::max(minVal, std::min(value, maxVal));
    }

    void LoadConfig()
    {
        GenerationSettings next;
        next.enabled                = sConfig.GetBoolDefault("QuestParty.Enable", true);
        next.debug                  = sConfig.GetBoolDefault("QuestParty.Debug", false);

        next.distance               = ClampFiniteFloat(sConfig.GetFloatDefault("QuestParty.Distance", 100.0f), 0.0f, 250.0f, 100.0f);
        next.includeRaid            = sConfig.GetBoolDefault("QuestParty.IncludeRaid", true);
        next.requireAlive           = sConfig.GetBoolDefault("QuestParty.RequireAlive", true);
        next.corpseQuestCopies      = sConfig.GetBoolDefault("QuestParty.CorpseQuestCopies", true);

        next.forceQuestDrop         = sConfig.GetBoolDefault("QuestParty.ForceQuestDrop", false);
        next.forceQuestDropChance   = ClampFiniteFloat(sConfig.GetFloatDefault("QuestParty.ForceQuestDropChance", 100.0f), 0.0f, 100.0f, 100.0f);

        next.personalLoot             = sConfig.GetBoolDefault("QuestParty.PersonalLoot", false);
        next.personalLootRequireGroup = sConfig.GetBoolDefault("QuestParty.PersonalLoot.RequireGroup", true);
        next.personalLootWorldOnly    = sConfig.GetBoolDefault("QuestParty.PersonalLoot.WorldOnly", true);

        int32 rawMaxQuality = sConfig.GetIntDefault("QuestParty.PersonalLoot.MaxQuality", 2);
        next.personalLootMaxQuality = static_cast<uint32>(std::max<int32>(0, std::min<int32>(rawMaxQuality, 7)));

        // Publish the enabled setting only after the cache is ready. Loot
        // generation can then read it without querying on a map thread.
        if (next.enabled && next.forceQuestDrop)
            EnsureCreatureQuestLootCache();

        std::lock_guard<std::mutex> lock(g_settingsMutex);
        g_settings = next;
    }

    GenerationSettings GetSettingsCopy()
    {
        std::lock_guard<std::mutex> lock(g_settingsMutex);
        return g_settings;
    }

    void EnsureCreatureQuestLootCache()
    {
        std::call_once(g_questLootCacheOnce, []()
        {
            std::unique_ptr<QueryResult> result(WorldDatabase.Query(
                "SELECT entry, item, ChanceOrQuestChance, groupid, mincountOrRef, maxcount, condition_id "
                "FROM creature_loot_template "
                "WHERE ChanceOrQuestChance < 0 AND mincountOrRef > 0 AND groupid = 0"));
            if (!result)
                return;

            uint32 loaded = 0;
            do
            {
                Field* fields = result->Fetch();
                uint32 entry = fields[0].GetUInt32();
                uint32 itemId = fields[1].GetUInt32();
                float chanceOrQuestChance = fields[2].GetFloat();
                uint8 groupId = fields[3].GetUInt8();
                int32 minCount = fields[4].GetInt32();
                uint32 maxCount = fields[5].GetUInt32();
                uint16 conditionId = fields[6].GetUInt16();

                if (!sObjectMgr.GetItemPrototype(itemId))
                    continue;
                if (maxCount > std::numeric_limits<uint8>::max())
                    continue;
                if (minCount < 1 || static_cast<uint32>(minCount) > maxCount)
                    continue;

                g_creatureQuestLootCache[entry].emplace_back(
                    itemId, chanceOrQuestChance, static_cast<int8>(groupId), conditionId, minCount, static_cast<uint8>(maxCount));
                ++loaded;
            } while (result->NextRow());

            sLog.outString("[mod-twow-quest-party-loot] Cached %u forced-quest creature loot entries.", loaded);
        });
    }

    bool IsGroupAllowed(Group const* group, GenerationSettings const& settings)
    {
        if (!group)
            return false;

        return settings.includeRaid || !group->isRaidGroup();
    }

    bool IsNearby(Player const* looter, Player const* member, WorldObject const* looted, GenerationSettings const& settings)
    {
        if (!looter || !member || !member->IsInMap(looter))
            return false;

        if (settings.distance <= 0.0f)
            return true;

        WorldObject const* anchor = looted ? looted : static_cast<WorldObject const*>(looter);
        return member->IsInMap(anchor) && member->GetDistance(anchor) <= settings.distance;
    }

    bool IsEligibleReceiver(Player const* looter, Player const* member, WorldObject const* looted, GenerationSettings const& settings)
    {
        if (!looter || !member)
            return false;

        if (looter->GetObjectGuid() == member->GetObjectGuid())
            return false;

        if (!member->IsInWorld() || !member->GetSession())
            return false;

        if (settings.requireAlive && !member->IsAlive())
            return false;

        if (member->IsGameMaster())
            return false;

        if (looted && !member->IsAtGroupRewardDistance(looted))
            return false;

        return IsNearby(looter, member, looted, settings);
    }

    bool AnyoneNeedsItem(Player const* lootOwner, uint32 itemId, WorldObject const* looted, GenerationSettings const& settings)
    {
        if (!lootOwner)
            return false;

        Group const* group = lootOwner->GetGroup();
        if (group && !IsGroupAllowed(group, settings))
            return false;

        if ((!settings.requireAlive || lootOwner->IsAlive()) && lootOwner->HasQuestForItem(itemId))
            return true;
        if (!group)
            return false;

        for (GroupReference* itr = const_cast<Group*>(group)->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* member = itr->getSource();
            if (!IsEligibleReceiver(lootOwner, member, looted, settings))
                continue;

            if (member->HasQuestForItem(itemId))
                return true;
        }

        return false;
    }

    bool HasQuestLootItem(Loot const& loot, uint32 itemId)
    {
        for (LootItem const& item : loot.m_questItems)
        {
            if (item.itemid == itemId)
                return true;
        }
        return false;
    }

    float GetQualityDropRate(uint32 quality)
    {
        static eConfigFloatValues const qualityToRate[MAX_ITEM_QUALITY] =
        {
            CONFIG_FLOAT_RATE_DROP_ITEM_POOR,
            CONFIG_FLOAT_RATE_DROP_ITEM_NORMAL,
            CONFIG_FLOAT_RATE_DROP_ITEM_UNCOMMON,
            CONFIG_FLOAT_RATE_DROP_ITEM_RARE,
            CONFIG_FLOAT_RATE_DROP_ITEM_EPIC,
            CONFIG_FLOAT_RATE_DROP_ITEM_LEGENDARY,
            CONFIG_FLOAT_RATE_DROP_ITEM_ARTIFACT,
        };

        if (quality >= MAX_ITEM_QUALITY)
            return 1.0f;

        return sWorld.getConfig(qualityToRate[quality]);
    }

    void ApplyForcedQuestDrops(Loot& loot, uint32 lootId, LootStore const& lootStore,
        Player const* lootOwner, WorldObject const* looted, GenerationSettings const& settings)
    {
        if (!lootStore.HaveQuestLootFor(lootId))
            return;

        auto it = g_creatureQuestLootCache.find(lootId);
        if (it == g_creatureQuestLootCache.end())
            return;

        for (LootStoreItem const& candidate : it->second)
        {
            if (loot.m_questItems.size() >= MAX_NR_QUEST_ITEMS)
                break;

            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(candidate.itemid);
            if (!proto)
                continue;

            float const qualityModifier = lootStore.IsRatesAllowed() ? GetQualityDropRate(proto->Quality) : 1.0f;
            float const effectiveChance = std::max(0.0f, std::min(candidate.chance * qualityModifier, 100.0f));
            if (effectiveChance >= settings.forceQuestDropChance)
                continue;

            if (HasQuestLootItem(loot, candidate.itemid))
                continue;

            if (!candidate.AllowedForTeam(loot))
                continue;

            if (!AnyoneNeedsItem(lootOwner, candidate.itemid, looted, settings))
                continue;

            if (settings.forceQuestDropChance < 100.0f)
            {
                float const remaining = 100.0f - effectiveChance;
                float const boostChance = (remaining > 0.0f)
                    ? ((settings.forceQuestDropChance - effectiveChance) / remaining * 100.0f)
                    : 100.0f;
                if (!roll_chance_f(boostChance))
                    continue;
            }

            loot.AddItem(candidate);

            if (settings.debug)
            {
                sLog.outDetail("[mod-twow-quest-party-loot] Forced quest drop item %u for lootId %u (owner=%s).",
                    candidate.itemid, lootId, lootOwner->GetName());
            }
        }
    }

    void ApplyPersonalLoot(Loot& loot, Player const* lootOwner, GenerationSettings const& settings)
    {
        if (settings.personalLootWorldOnly && lootOwner->GetMap() && lootOwner->GetMap()->IsDungeon())
            return;

        Group const* group = lootOwner->GetGroup();
        if (settings.personalLootRequireGroup && !IsGroupAllowed(group, settings))
            return;
        if (group && !IsGroupAllowed(group, settings))
            return;

        bool const preserveGroupRoll = group &&
            (group->GetLootMethod() == GROUP_LOOT ||
             group->GetLootMethod() == NEED_BEFORE_GREED ||
             group->GetLootMethod() == MASTER_LOOT);

        for (LootItem& item : loot.items)
        {
            if (item.freeforall || item.needs_quest || item.conditionId != 0 || !item.lootOwner.IsEmpty())
                continue;

            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(item.itemid);
            if (!proto || (proto->Flags & ITEM_FLAG_PARTY_LOOT) ||
                proto->Quality > settings.personalLootMaxQuality)
                continue;

            if (preserveGroupRoll && proto->Quality >= uint32(group->GetLootThreshold()))
                continue;

            item.freeforall = true;

            // Loot::AddItem incremented unlootedCount for a single-owner drop;
            // FillFFALoot will count it per eligible player, so revert the initial count
            // to keep Loot::isLooted() and Creature::AllLootRemovedFromCorpse() accurate.
            if (loot.unlootedCount > 0)
                --loot.unlootedCount;
        }
    }

    void ApplyCorpseQuestCopies(Loot& loot)
    {
        for (LootItem& item : loot.m_questItems)
            if (ItemPrototype const* proto = sObjectMgr.GetItemPrototype(item.itemid))
                if (proto->Quality == ITEM_QUALITY_NORMAL)
                    item.freeforall = true;
    }

    class QuestPartyLootGenerationWorldScript final : public WorldScript
    {
    public:
        QuestPartyLootGenerationWorldScript()
            : WorldScript("QuestPartyLootGenerationWorldScript",
                { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP })
        {
        }

        void OnAfterConfigLoad(bool reload) override
        {
            if (reload)
                LoadConfig();
        }

        void OnStartup() override
        {
            LoadConfig();
        }
    };

    class QuestPartyLootGenerationLootScript final : public LootScript
    {
    public:
        QuestPartyLootGenerationLootScript()
            : LootScript("QuestPartyLootGenerationLootScript")
        {
        }

        bool OnBeforeLootGenerated(Loot& loot, uint32 lootId, LootTemplate const& lootTemplate,
            LootStore const& lootStore, Player const* lootOwner, bool personal,
            bool /*noEmptyError*/, WorldObject const* looted) override
        {
            GenerationSettings const settings = GetSettingsCopy();
            if (!settings.enabled || (!settings.forceQuestDrop && !settings.personalLoot && !settings.corpseQuestCopies))
                return false;

            if (!lootOwner || &lootStore != &LootTemplates_Creature)
                return false;

            // 1. Run core loot template processing first so normal rolls and OnBeforeLootItemAdded run.
            loot.ProcessLootTemplate(lootTemplate, lootStore, lootOwner);

            // 2. Apply forced quest drops for needs_quest items that missed their normal roll.
            if (settings.forceQuestDrop)
                ApplyForcedQuestDrops(loot, lootId, lootStore, lootOwner, looted, settings);

            if (settings.corpseQuestCopies && !personal && IsGroupAllowed(lootOwner->GetGroup(), settings))
                ApplyCorpseQuestCopies(loot);

            // 3. Convert eligible non-quest, non-conditional items to FFA personal loot before FillNotNormalLootFor.
            if (settings.personalLoot && !personal)
                ApplyPersonalLoot(loot, lootOwner, settings);

            return true;
        }
    };
}

void AddQuestPartyLootGenerationScripts()
{
    new QuestPartyLootGenerationWorldScript();
    new QuestPartyLootGenerationLootScript();
}
