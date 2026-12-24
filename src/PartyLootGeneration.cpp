/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-quest-party-loot
 *
 * ComfyCraft-style independent per-player quest loot via LootScript::OnBeforeLootGenerated:
 *   - Per-looter independent quest & quest-starter rolls with weighted PRD
 *   - Personal corpse / GameObject copies (lootOwner + freeforall)
 *   - Dual normal + quest-starter item preservation
 *   - Grouped quest-drop extraction so quest items roll per-player
 */

#include "QuestPartyConfig.h"
#include "LootPrdMgr.h"
#include "LootTemplateCache.h"

#include "Conditions.h"
#include "Database/SQLStorages.h"
#include "Group/Group.h"
#include "LootMgr.h"
#include "Maps/Map.h"
#include "ObjectMgr.h"
#include "Objects/ItemPrototype.h"
#include "Objects/Player.h"
#include "QuestDef.h"
#include "ScriptObjects.h"
#include "Spells/SpellAuraDefines.h"
#include "Spells/SpellAuras.h"
#include "Util.h"
#include "Utilities/Random.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

using namespace QuestPartyLoot;

namespace
{
    uint64 MakePlayerItemKey(uint32 guidLow, uint32 itemId)
    {
        return (static_cast<uint64>(guidLow) << 32) | static_cast<uint64>(itemId);
    }

    float ClampChance(float chance)
    {
        if (!std::isfinite(chance) || chance <= 0.0f)
            return 0.0f;
        return std::min(chance, 100.0f);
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

    float GetGatheringItemChanceMod(Player const* looter, uint32 itemId)
    {
        if (!looter)
            return 0.0f;

        float chanceMod = 0.0f;
        Unit::AuraList const& auras = looter->GetAurasByType(SPELL_AURA_MOD_GATHERING_ITEM_CHANCE);
        for (Aura const* aura : auras)
        {
            if (aura && aura->GetModifier()->m_miscvalue == static_cast<int32>(itemId))
                chanceMod += aura->GetModifier()->m_amount;
        }
        return chanceMod;
    }

    float GetQuestContextMultiplier(WorldObject const* anchor, Settings const& cfg)
    {
        Map const* map = anchor ? anchor->GetMap() : nullptr;
        if (!map)
            return cfg.dropRateWorld;
        if (map->IsRaid())
            return cfg.dropRateRaid;
        if (map->IsDungeon())
            return cfg.dropRateDungeon;
        return cfg.dropRateWorld;
    }

    bool IsPureTeamCondition(uint32 conditionId, ConditionEntry const*& outCond)
    {
        outCond = conditionId ? sConditionStorage.LookupEntry<ConditionEntry>(conditionId) : nullptr;
        if (!outCond)
            return false;

        Team const team = outCond->GetTeam();
        return team == ALLIANCE || team == HORDE;
    }

    bool AllowedForTeamRespectingConfig(LootStoreItem const& li, Loot const& loot, Settings const& cfg)
    {
        if (!li.conditionId)
            return true;

        if (cfg.allowCrossFactionQuestStarters)
        {
            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(li.itemid);
            ConditionEntry const* cond = nullptr;
            if (proto && proto->StartQuest != 0 && IsPureTeamCondition(li.conditionId, cond))
                return true;
        }

        return li.AllowedForTeam(loot);
    }

    bool IsLooterEligible(Player const* member, WorldObject const* anchor, StoreKind kind,
        WorldObject const* looted, Settings const& cfg)
    {
        if (!member || !member->IsInWorld() || !member->GetSession() || member->IsGameMaster())
            return false;

        if (!cfg.playerBots && QuestPartyLoot::Config::IsBotPlayer(member))
            return false;

        if (cfg.requireAlive && !member->IsAlive())
            return false;

        if (!member->IsInMap(anchor))
            return false;

        if (cfg.distance > 0.0f && member->GetDistance(anchor) > cfg.distance)
            return false;

        if (kind == StoreKind::Creature && looted && cfg.respectRewardDistance &&
            !member->IsAtGroupRewardDistance(looted))
            return false;

        return true;
    }

    std::vector<Player*> CollectEligibleLooters(Player const* lootOwner, WorldObject const* anchor,
        StoreKind kind, WorldObject const* looted, Settings const& cfg)
    {
        std::vector<Player*> result;
        if (!lootOwner)
            return result;

        Group const* group = lootOwner->GetGroup();
        if (!group)
        {
            if (cfg.solo && IsLooterEligible(lootOwner, anchor, kind, looted, cfg))
                result.push_back(const_cast<Player*>(lootOwner));
            return result;
        }

        bool const isRaid = group->isRaidGroup();
        if ((isRaid && !cfg.raid) || (!isRaid && !cfg.party))
            return result;

        for (GroupReference* itr = const_cast<Group*>(group)->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* member = itr->getSource();
            if (IsLooterEligible(member, anchor, kind, looted, cfg))
                result.push_back(member);
        }

        return result;
    }

    uint32 GetRemainingQuestItemNeed(Player const* looter, uint32 itemId,
        std::unordered_map<uint64, uint32> const& alreadyGrantedOnLoot)
    {
        if (!looter)
            return 0;

        uint32 maxNeed = 0;
        bool const inRaid = looter->GetGroup() && looter->GetGroup()->isRaidGroup() && !looter->InBattleGround();

        for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
        {
            uint32 const questId = looter->GetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_ID_OFFSET);
            if (!questId)
                continue;

            QuestStatusData const* qs = looter->GetQuestStatusData(questId);
            if (!qs || qs->m_status != QUEST_STATUS_INCOMPLETE)
                continue;

            Quest const* qinfo = sObjectMgr.GetQuestTemplate(questId);
            if (!qinfo)
                continue;

            if (inRaid && !qinfo->IsAllowedInRaid())
                continue;

            for (int j = 0; j < QUEST_ITEM_OBJECTIVES_COUNT; ++j)
            {
                if (qinfo->ReqItemId[j] == itemId && qs->m_itemcount[j] < qinfo->ReqItemCount[j])
                {
                    uint32 const need = static_cast<uint32>(qinfo->ReqItemCount[j] - qs->m_itemcount[j]);
                    maxNeed = std::max(maxNeed, need);
                }
            }

            for (int j = 0; j < QUEST_SOURCE_ITEM_IDS_COUNT; ++j)
            {
                if (qinfo->ReqSourceId[j] != itemId)
                    continue;

                ItemPrototype const* pProto = sObjectMgr.GetItemPrototype(itemId);
                if (!pProto)
                    continue;

                uint32 targetCount = qinfo->ReqSourceCount[j]
                    ? static_cast<uint32>(qinfo->ReqSourceCount[j])
                    : (pProto->MaxCount ? static_cast<uint32>(pProto->MaxCount) : static_cast<uint32>(pProto->Stackable));
                if (pProto->MaxCount)
                    targetCount = std::min(targetCount, static_cast<uint32>(pProto->MaxCount));

                uint32 const have = looter->GetItemCount(itemId, true);
                if (have < targetCount)
                    maxNeed = std::max(maxNeed, targetCount - have);
            }
        }

        if (maxNeed == 0)
            return 0;

        auto const it = alreadyGrantedOnLoot.find(MakePlayerItemKey(looter->GetGUIDLow(), itemId));
        uint32 const granted = (it != alreadyGrantedOnLoot.end()) ? it->second : 0;
        return (maxNeed > granted) ? (maxNeed - granted) : 0;
    }

    bool IsEligibleForQuestStarter(Player const* looter, ItemPrototype const* proto, LootStoreItem const& li,
        Loot const& loot, Settings const& cfg, uint32 alreadyGranted, bool& outBypassedTeamCondition)
    {
        outBypassedTeamCondition = false;

        if (!cfg.allowQuestStartItems || !looter || !proto || proto->StartQuest == 0)
            return false;

        if (alreadyGranted > 0)
            return false;

        if (looter->GetQuestRewardStatus(proto->StartQuest))
            return false;

        if (looter->GetQuestStatus(proto->StartQuest) != QUEST_STATUS_NONE)
            return false;

        if (looter->GetItemCount(proto->ItemId, true) != 0)
            return false;

        Quest const* qInfo = sObjectMgr.GetQuestTemplate(proto->StartQuest);
        if (!qInfo)
            return false;

        if (!cfg.allowCrossFactionQuestStarters && qInfo->GetRequiredRaces() != 0 && (qInfo->GetRequiredRaces() & looter->GetRaceMask()) == 0)
            return false;

        if (qInfo->GetRequiredClasses() != 0 && (qInfo->GetRequiredClasses() & looter->GetClassMask()) == 0)
            return false;

        if (li.conditionId != 0)
        {
            ConditionEntry const* cond = nullptr;
            if (cfg.allowCrossFactionQuestStarters && IsPureTeamCondition(li.conditionId, cond))
            {
                outBypassedTeamCondition = true;
            }
            else if (!IsConditionSatisfied(li.conditionId, looter, looter->GetMap(),
                loot.GetLootTarget(), CONDITION_FROM_LOOT))
            {
                return false;
            }
        }

        return true;
    }

    bool RollNormalEntry(LootStoreItem const& li, bool rate, Player const* lootOwner, Settings const& cfg)
    {
        if (li.chance >= 100.0f)
            return true;

        if (li.mincountOrRef < 0)
            return roll_chance_f(li.chance * (rate ? sWorld.getConfig(CONFIG_FLOAT_RATE_DROP_ITEM_REFERENCED) : 1.0f));

        ItemPrototype const* proto = sObjectMgr.GetItemPrototype(li.itemid);
        float const qualityModifier = (proto && rate) ? GetQualityDropRate(proto->Quality) : 1.0f;
        float const gatheringMod = cfg.gatheringAuraBonus
            ? (100.0f + GetGatheringItemChanceMod(lootOwner, li.itemid)) / 100.0f
            : 1.0f;

        return roll_chance_f(li.chance * qualityModifier * gatheringMod);
    }

    struct GenerationContext
    {
        Loot& loot;
        StoreKind kind;
        bool rate;
        Player const* lootOwner;
        WorldObject const* anchor;
        WorldObject const* looted;
        Settings const& cfg;
        std::shared_ptr<CacheSnapshot const> snap;
        std::vector<Player*> eligibleLooters;
        std::unordered_map<uint64, uint32> alreadyGrantedOnLoot;
        std::vector<Player*> membersWithPersonalCopies;
    };

    void RecordPersonalCopyRecipient(GenerationContext& ctx, Player* looter)
    {
        if (!looter)
            return;

        for (Player const* existing : ctx.membersWithPersonalCopies)
        {
            if (existing->GetObjectGuid() == looter->GetObjectGuid())
                return;
        }
        ctx.membersWithPersonalCopies.push_back(looter);
    }

    void RollForQuestLooters(GenerationContext& ctx, LootStoreItem const& li, bool grouped,
        size_t& outNeeders, std::vector<Player*>& outNonNeeders)
    {
        outNeeders = 0;
        outNonNeeders.clear();

        ItemPrototype const* proto = sObjectMgr.GetItemPrototype(li.itemid);
        if (!proto)
            return;

        float const contextMult = GetQuestContextMultiplier(ctx.anchor, ctx.cfg);
        float const qualityModifier = (!grouped && ctx.rate)
            ? (proto->Class == ITEM_CLASS_RECIPE ? 1.0f : GetQualityDropRate(proto->Quality))
            : 1.0f;

        for (Player* looter : ctx.eligibleLooters)
        {
            uint64 const key = MakePlayerItemKey(looter->GetGUIDLow(), li.itemid);
            auto const grantedIt = ctx.alreadyGrantedOnLoot.find(key);
            uint32 const alreadyGranted = (grantedIt != ctx.alreadyGrantedOnLoot.end()) ? grantedIt->second : 0;

            uint32 remainingNeed = GetRemainingQuestItemNeed(looter, li.itemid, ctx.alreadyGrantedOnLoot);
            bool isObjectiveNeed = remainingNeed > 0;
            bool isStarterEligible = false;
            bool bypassedTeamCondition = false;

            if (isObjectiveNeed)
            {
                if (li.conditionId != 0 && !IsConditionSatisfied(li.conditionId, looter, looter->GetMap(),
                    ctx.loot.GetLootTarget(), CONDITION_FROM_LOOT))
                {
                    isObjectiveNeed = false;
                    remainingNeed = 0;
                }
            }
            else if (!li.needs_quest)
            {
                isStarterEligible = IsEligibleForQuestStarter(
                    looter, proto, li, ctx.loot, ctx.cfg, alreadyGranted, bypassedTeamCondition);
            }

            if (!isObjectiveNeed && !isStarterEligible)
            {
                outNonNeeders.push_back(looter);
                continue;
            }

            ++outNeeders;

            if (ctx.loot.m_questItems.size() >= MAX_NR_QUEST_ITEMS)
                continue;

            float const gatheringMod = ctx.cfg.gatheringAuraBonus
                ? (100.0f + GetGatheringItemChanceMod(looter, li.itemid)) / 100.0f
                : 1.0f;

            float baseChance = li.chance * qualityModifier * contextMult * gatheringMod;
            if (ctx.cfg.forceQuestDrop)
                baseChance = std::max(baseChance, ctx.cfg.forceQuestDropChance);
            baseChance = ClampChance(baseChance);

            PrdRollResult const rollRes = Prd::RollQuestDrop(looter, li.itemid, baseChance, ctx.anchor, ctx.cfg);
            if (!rollRes.hit)
                continue;

            uint32 const minC = static_cast<uint32>(std::max<int32>(1, li.mincountOrRef));
            uint32 const maxC = std::max(minC, static_cast<uint32>(li.maxcount));
            uint32 count = (maxC > minC) ? urand(minC, maxC) : minC;

            if (isObjectiveNeed)
                count = std::min(count, remainingNeed);
            else if (isStarterEligible)
                count = 1;

            if (count == 0)
                continue;

            if (!proto->Discovered)
                proto->Discovered = true;

            LootItem item(li);
            item.count = static_cast<uint8>(std::min<uint32>(count, 255));
            item.needs_quest = isObjectiveNeed;
            item.freeforall = true;
            item.lootOwner = looter->GetObjectGuid();
            if (bypassedTeamCondition)
                item.conditionId = 0;

            ctx.loot.m_questItems.push_back(item);
            ctx.alreadyGrantedOnLoot[key] += count;
            RecordPersonalCopyRecipient(ctx, looter);
        }
    }

    LootStoreItem const* RollGroup(GenerationContext& ctx, CachedLootGroup const& grp)
    {
        if (!grp.explicitlyChanced.empty())
        {
            bool const extractGroupedQuest = !ctx.eligibleLooters.empty();
            float roll = rand_chance_f();
            for (LootStoreItem const& i : grp.explicitlyChanced)
            {
                if (i.needs_quest && extractGroupedQuest && !QuestPartyLoot::Config::IsItemExcluded(ctx.cfg, i.itemid))
                    continue;
                if (!AllowedForTeamRespectingConfig(i, ctx.loot, ctx.cfg))
                    continue;

                float const gatheringMod = ctx.cfg.gatheringAuraBonus
                    ? (100.0f + GetGatheringItemChanceMod(ctx.lootOwner, i.itemid)) / 100.0f
                    : 1.0f;

                float const effectiveChance = i.chance * gatheringMod;
                if (effectiveChance >= 100.0f)
                    return &i;

                roll -= effectiveChance;
                if (roll < 0.0f)
                    return &i;
            }
        }

        if (!grp.equalChanced.empty())
        {
            if (!grp.hasConditionalEqualChanced || ctx.loot.GetTeam() == TEAM_CROSSFACTION)
                return &grp.equalChanced[irand(0, static_cast<int32>(grp.equalChanced.size()) - 1)];

            std::vector<size_t> indexesOk;
            indexesOk.reserve(grp.equalChanced.size());
            for (size_t i = 0; i < grp.equalChanced.size(); ++i)
            {
                if (AllowedForTeamRespectingConfig(grp.equalChanced[i], ctx.loot, ctx.cfg))
                    indexesOk.push_back(i);
            }

            if (!indexesOk.empty())
                return &grp.equalChanced[indexesOk[urand(0, static_cast<uint32>(indexesOk.size()) - 1)]];
        }

        return nullptr;
    }

    void ProcessGroup(GenerationContext& ctx, CachedLootGroup const& grp)
    {
        if (!ctx.eligibleLooters.empty())
        {
            for (LootStoreItem const& i : grp.explicitlyChanced)
            {
                if (!i.needs_quest)
                    continue;
                if (QuestPartyLoot::Config::IsItemExcluded(ctx.cfg, i.itemid))
                    continue;
                if (!AllowedForTeamRespectingConfig(i, ctx.loot, ctx.cfg))
                    continue;

                size_t needers = 0;
                std::vector<Player*> nonNeeders;
                RollForQuestLooters(ctx, i, true, needers, nonNeeders);
            }
        }

        if (LootStoreItem const* picked = RollGroup(ctx, grp))
            ctx.loot.AddItem(*picked);
    }

    void ProcessTemplate(GenerationContext& ctx, CachedLootTemplate const& tmpl, uint8 groupId, uint32 depth)
    {
        if (depth >= 16)
            return;

        if (groupId != 0)
        {
            if (groupId <= tmpl.groups.size())
                ProcessGroup(ctx, tmpl.groups[groupId - 1]);
            return;
        }

        for (LootStoreItem const& li : tmpl.entries)
        {
            if (li.mincountOrRef < 0)
            {
                if (!AllowedForTeamRespectingConfig(li, ctx.loot, ctx.cfg))
                    continue;
                if (!RollNormalEntry(li, ctx.rate, ctx.lootOwner, ctx.cfg))
                    continue;

                CachedLootTemplate const* refTmpl = Templates::Find(
                    *ctx.snap, StoreKind::Reference, static_cast<uint32>(-li.mincountOrRef));
                if (!refTmpl)
                    continue;

                for (uint32 loop = 0; loop < li.maxcount; ++loop)
                    ProcessTemplate(ctx, *refTmpl, li.group, depth + 1);
                continue;
            }

            if (!AllowedForTeamRespectingConfig(li, ctx.loot, ctx.cfg))
                continue;

            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(li.itemid);
            bool const excluded = QuestPartyLoot::Config::IsItemExcluded(ctx.cfg, li.itemid);

            if (!ctx.eligibleLooters.empty() && !excluded)
            {
                size_t needers = 0;
                std::vector<Player*> nonNeeders;
                RollForQuestLooters(ctx, li, false, needers, nonNeeders);

                if (!li.needs_quest)
                {
                    if (needers > 0)
                    {
                        if (!nonNeeders.empty() && RollNormalEntry(li, ctx.rate, ctx.lootOwner, ctx.cfg))
                        {
                            Group const* group = ctx.lootOwner->GetGroup();
                            bool const overThreshold = group &&
                                (group->GetLootMethod() == GROUP_LOOT ||
                                 group->GetLootMethod() == NEED_BEFORE_GREED ||
                                 group->GetLootMethod() == MASTER_LOOT) &&
                                proto && proto->Quality >= static_cast<uint32>(group->GetLootThreshold());

                            if (overThreshold)
                            {
                                ctx.loot.AddItem(li);
                            }
                            else
                            {
                                Player* chosenNonNeeder = nullptr;
                                for (Player* p : nonNeeders)
                                {
                                    if (p->GetObjectGuid() == ctx.lootOwner->GetObjectGuid())
                                    {
                                        chosenNonNeeder = p;
                                        break;
                                    }
                                }
                                if (!chosenNonNeeder)
                                    chosenNonNeeder = nonNeeders[urand(0, static_cast<uint32>(nonNeeders.size()) - 1)];

                                size_t const before = ctx.loot.items.size();
                                uint8 const beforeCount = ctx.loot.unlootedCount;
                                ctx.loot.AddItem(li);
                                if (ctx.loot.items.size() > before)
                                {
                                    LootItem& added = ctx.loot.items.back();
                                    added.lootOwner = chosenNonNeeder->GetObjectGuid();
                                    if (!added.freeforall)
                                    {
                                        added.freeforall = true;
                                        if (ctx.loot.unlootedCount > beforeCount)
                                            --ctx.loot.unlootedCount;
                                    }
                                }
                            }
                        }
                    }
                    else if (RollNormalEntry(li, ctx.rate, ctx.lootOwner, ctx.cfg))
                    {
                        ctx.loot.AddItem(li);
                    }
                }
                continue;
            }

            if (RollNormalEntry(li, ctx.rate, ctx.lootOwner, ctx.cfg))
                ctx.loot.AddItem(li);
        }

        for (CachedLootGroup const& grp : tmpl.groups)
            ProcessGroup(ctx, grp);
    }

    class QuestPartyLootGenerationLootScript final : public LootScript
    {
    public:
        QuestPartyLootGenerationLootScript()
            : LootScript("QuestPartyLootGenerationLootScript")
        {
        }

        bool OnBeforeLootGenerated(Loot& loot, uint32 lootId, LootTemplate const& /*lootTemplate*/,
            LootStore const& lootStore, Player const* lootOwner, bool personal,
            bool /*noEmptyError*/, WorldObject const* looted) override
        {
            Settings const cfg = QuestPartyLoot::Config::GetCopy();
            if (!cfg.enabled || !lootOwner)
                return false;

            StoreKind kind;
            if (&lootStore == &LootTemplates_Creature)
            {
                kind = StoreKind::Creature;
            }
            else if (&lootStore == &LootTemplates_Gameobject)
            {
                if (!cfg.gameObjects)
                    return false;
                kind = StoreKind::GameObject;
            }
            else
            {
                return false;
            }

            std::shared_ptr<CacheSnapshot const> snap = Templates::GetSnapshot();
            CachedLootTemplate const* root = snap ? Templates::Find(*snap, kind, lootId) : nullptr;
            if (!root)
                return false;

            WorldObject const* anchor = looted ? looted : static_cast<WorldObject const*>(lootOwner);
            std::vector<Player*> eligibleLooters = CollectEligibleLooters(lootOwner, anchor, kind, looted, cfg);

            GenerationContext ctx
            {
                loot,
                kind,
                lootStore.IsRatesAllowed(),
                lootOwner,
                anchor,
                looted,
                cfg,
                snap,
                std::move(eligibleLooters),
                {},
                {}
            };

            ProcessTemplate(ctx, *root, 0, 0);

            if (kind == StoreKind::GameObject && personal)
            {
                for (Player* member : ctx.membersWithPersonalCopies)
                {
                    if (member->GetObjectGuid() != lootOwner->GetObjectGuid())
                        loot.FillNotNormalLootFor(member);
                }
            }
            else if (kind == StoreKind::Creature && !personal && looted && !cfg.respectRewardDistance)
            {
                for (Player* member : ctx.membersWithPersonalCopies)
                {
                    if (!member->IsAtGroupRewardDistance(looted))
                        loot.FillNotNormalLootFor(member);
                }
            }

            return true;
        }
    };
}

void AddQuestPartyLootGenerationScripts()
{
    new QuestPartyLootGenerationLootScript();
}
