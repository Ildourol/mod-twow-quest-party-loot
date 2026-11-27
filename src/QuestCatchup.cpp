/*
 * Ported from AzerothCore mod-quest-catchup to Turtle WoW vMaNGOS.
 * Original author: Jellypowered (MIT License).
 */

#include "Chat/Chat.h"
#include "Config/Config.h"
#include "Group/Group.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Objects/Item.h"
#include "Objects/Player.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "ScriptObjects.h"
#include "Spells/SpellEntry.h"
#include "Spells/SpellMgr.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace QC
{
    bool Enabled = true;
    bool DryRun = true;
    bool LogCompleted = true;
    bool RepairBrokenQuests = true;
    bool RewardsEnabled = false;

    struct SyncStats
    {
        uint32 completed = 0;
        uint32 accepted = 0;
        uint32 repaired = 0;
        uint32 dryRunTotal = 0;
        std::set<uint32> rewardSpellIds;
        std::vector<uint32> acceptQuestIds;
        std::vector<uint32> completeQuestIds;
    };

    void LoadConfig(bool reload)
    {
        Enabled = sConfig.GetBoolDefault("QuestCatchup.Enabled", true);
        DryRun = sConfig.GetBoolDefault("QuestCatchup.DryRun", true);
        LogCompleted = sConfig.GetBoolDefault("QuestCatchup.LogCompleted", true);
        RepairBrokenQuests = sConfig.GetBoolDefault("QuestCatchup.RepairBrokenQuests", true);
        RewardsEnabled = sConfig.GetBoolDefault("QuestCatchup.RewardsEnabled", false);

        sLog.outDetail("[QuestCatchup] Configuration %s: Enabled=%u, DryRun=%u, LogCompleted=%u, RepairBrokenQuests=%u, RewardsEnabled=%u",
            reload ? "reloaded" : "loaded",
            Enabled ? 1u : 0u,
            DryRun ? 1u : 0u,
            LogCompleted ? 1u : 0u,
            RepairBrokenQuests ? 1u : 0u,
            RewardsEnabled ? 1u : 0u);
    }

    bool IsBotPlayer(Player* player)
    {
        if (!player)
            return false;

        if (player->GetSession() && player->GetSession()->IsHeadless())
            return true;

        return sScriptMgr.IsBotManaged(player);
    }

    bool IsQuestRepeatableOrScheduled(Quest const* quest)
    {
        if (!quest)
            return true;

        return quest->IsRepeatable() ||
               quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_DAILY) ||
               quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_YEARLY_RESET);
    }

    bool IsQuestEligible(Quest const* quest, Player const* player)
    {
        if (!quest || !player || !quest->IsActive())
            return false;

        // Catch-up only copies one-time progression quests.
        if (IsQuestRepeatableOrScheduled(quest))
            return false;

        // Turtle WoW hardcore mode gates.
        if (quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_HARDCORE_ONLY) && !player->IsHardcore())
            return false;
        if (quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_NOT_HARDCORE) && player->IsHardcore())
            return false;

        // Gate 1: Level check
        if (quest->GetMinLevel() > 0 && quest->GetMinLevel() > player->GetLevel())
            return false;

        // Gate 2: Race check
        if (!quest->SatisfiesRaceRequirements(player->GetRaceMask()))
            return false;

        // Gate 3: Class check (0 = any class allowed)
        uint32 requiredClasses = quest->GetRequiredClasses();
        if (requiredClasses && !(requiredClasses & player->GetClassMask()))
            return false;

        return true;
    }

    bool IsSameGroupMember(Player const* caller, Player const* other)
    {
        if (!caller || !other)
            return false;

        Group const* group = caller->GetGroup();
        return group && group == other->GetGroup() && group->IsMember(other->GetObjectGuid());
    }

    bool CanReadSourcePlayer(ChatHandler* handler, Player* caller, Player* source)
    {
        if (!handler || !caller || !source)
            return false;

        if (caller == source)
            return true;

        if (caller->GetSession() && source->GetSession() &&
            caller->GetSession()->GetSecurity() < source->GetSession()->GetSecurity())
            return false;

        if (handler->GetSession() && handler->GetSession()->GetSecurity() >= SEC_MODERATOR)
            return true;

        return IsSameGroupMember(caller, source);
    }

    bool CanModifyTargetPlayer(ChatHandler* handler, Player* caller, Player* target)
    {
        if (!handler || !caller || !target)
            return false;

        if (caller == target)
            return true;

        if (caller->GetSession() && target->GetSession() &&
            caller->GetSession()->GetSecurity() < target->GetSession()->GetSecurity())
            return false;

        if (handler->GetSession() && handler->GetSession()->GetSecurity() >= SEC_MODERATOR)
            return true;

        // Non-GM players may only modify bots in their own group that they own or lead.
        if (!IsBotPlayer(target) || !IsSameGroupMember(caller, target))
            return false;

        bool const sameAccount = caller->GetSession() && target->GetSession() &&
            caller->GetSession()->GetAccountId() == target->GetSession()->GetAccountId();
        Group const* group = caller->GetGroup();
        bool const isGroupLeader = group && group->IsLeader(caller->GetObjectGuid());
        return sameAccount || isGroupLeader;
    }

    void RollbackTurnInItems(Player* target, std::vector<std::pair<uint32, uint32>> const& grantedItems)
    {
        if (!target)
            return;

        for (auto const& granted : grantedItems)
        {
            if (granted.first && granted.second)
                target->DestroyItemCount(granted.first, granted.second, true);
        }
    }

    bool GiveTurnInItems(Player* target, Quest const* quest, std::vector<std::pair<uint32, uint32>>& grantedItems)
    {
        grantedItems.clear();
        if (!target || !quest || !quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_DELIVER))
            return true;

        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            uint32 itemId = quest->ReqItemId[i];
            uint32 requiredCount = quest->ReqItemCount[i];
            if (!itemId || !requiredCount)
                continue;

            uint32 currentCount = target->GetItemCount(itemId);
            if (currentCount >= requiredCount)
                continue;

            uint32 toGive = requiredCount - currentCount;
            ItemPosCountVec dest;
            if (target->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, itemId, toGive) != EQUIP_ERR_OK)
            {
                RollbackTurnInItems(target, grantedItems);
                grantedItems.clear();
                return false;
            }
            Item* item = target->StoreNewItem(dest, itemId, true);
            if (!item)
            {
                RollbackTurnInItems(target, grantedItems);
                grantedItems.clear();
                return false;
            }
            target->SendNewItem(item, toGive, true, false);
            grantedItems.emplace_back(itemId, toGive);
        }
        return true;
    }

    SyncStats SyncQuestsToPlayer(Player* source, Player* target, bool dryRunMode)
    {
        SyncStats stats;
        if (!source || !target || source == target)
            return stats;

        std::set<uint32> completedQuests;
        std::set<uint32> inProgressQuests;

        for (auto const& pair : source->getQuestStatusMap())
        {
            uint32 questId = pair.first;
            QuestStatusData const& statusData = pair.second;
            if (source->GetQuestRewardStatus(questId))
                completedQuests.insert(questId);
            else if ((statusData.m_status == QUEST_STATUS_INCOMPLETE || statusData.m_status == QUEST_STATUS_COMPLETE) && !statusData.m_rewarded)
                inProgressQuests.insert(questId);
        }

        // Sync completed quests in passes so prerequisite chains resolve regardless of quest ID order.
        std::vector<uint32> remainingCompleted(completedQuests.begin(), completedQuests.end());
        bool madeProgress = true;
        while (madeProgress && !remainingCompleted.empty())
        {
            madeProgress = false;
            std::vector<uint32> nextRemaining;
            nextRemaining.reserve(remainingCompleted.size());

            for (uint32 questId : remainingCompleted)
            {
                Quest const* quest = sObjectMgr.GetQuestTemplate(questId);
                if (!quest)
                    continue;

                bool isRewarded = target->GetQuestRewardStatus(questId);
                if (isRewarded)
                {
                    if (!RepairBrokenQuests || IsQuestRepeatableOrScheduled(quest))
                        continue;

                    QuestStatusData const* qStatus = target->GetQuestStatusData(questId);
                    if (!qStatus)
                        continue;

                    bool needsRepair = false;
                    if (quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_DELIVER))
                    {
                        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                        {
                            if (quest->ReqItemCount[i] != 0 && qStatus->m_itemcount[i] < quest->ReqItemCount[i])
                            {
                                needsRepair = true;
                                break;
                            }
                        }
                    }

                    if (!needsRepair && (quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_KILL_OR_CAST) || quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_SPEAKTO)))
                    {
                        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
                        {
                            if (quest->ReqCreatureOrGOId[i] != 0 &&
                                quest->ReqCreatureOrGOCount[i] != 0 &&
                                qStatus->m_creatureOrGOcount[i] < quest->ReqCreatureOrGOCount[i])
                            {
                                needsRepair = true;
                                break;
                            }
                        }
                    }

                    if (!needsRepair)
                        continue;

                    if (LogCompleted)
                    {
                        sLog.outDetail("[QuestCatchup] Repairing broken quest %u \"%s\" for %s (source: %s)",
                            questId, quest->GetTitle().c_str(), target->GetName(), source->GetName());
                    }
                }

                if (!IsQuestEligible(quest, target))
                    continue;
                if (!isRewarded && !target->CanTakeQuest(quest, false, true))
                {
                    nextRemaining.push_back(questId);
                    continue;
                }

                if (dryRunMode)
                {
                    ++stats.dryRunTotal;
                    stats.completeQuestIds.push_back(questId);
                    continue;
                }

                bool const grantRewards = RewardsEnabled && !isRewarded;
                std::vector<std::pair<uint32, uint32>> grantedItems;
                if (grantRewards && !GiveTurnInItems(target, quest, grantedItems))
                    continue;
                if (grantRewards)
                {
                    bool const hadStatusEntry = target->GetQuestStatusData(questId) != nullptr;
                    QuestStatus const previousStatus = target->GetQuestStatus(questId);
                    target->SetQuestStatus(questId, QUEST_STATUS_COMPLETE);
                    if (!target->CanRewardQuest(quest, 0, false))
                    {
                        target->SetQuestStatus(questId, previousStatus);
                        if (!hadStatusEntry)
                            target->getQuestStatusMap().erase(questId);
                        RollbackTurnInItems(target, grantedItems);
                        continue;
                    }
                }

                if (quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_KILL_OR_CAST) || quest->HasSpecialFlag(QUEST_SPECIAL_FLAG_SPEAKTO))
                {
                    for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
                    {
                        if (quest->ReqCreatureOrGOId[i] != 0 && quest->ReqCreatureOrGOCount[i] != 0)
                            target->getQuestStatusMap()[questId].m_creatureOrGOcount[i] = quest->ReqCreatureOrGOCount[i];
                    }
                }

                if (grantRewards)
                {
                    target->CompleteQuest(questId);
                    if (!quest->HasQuestFlag(QUEST_FLAGS_AUTO_REWARDED))
                        target->RewardQuest(quest, 0, target, false);
                    if (uint32 displaySpell = quest->GetRewSpell())
                        stats.rewardSpellIds.insert(displaySpell);
                    if (uint32 castSpell = quest->GetRewSpellCast())
                        stats.rewardSpellIds.insert(castSpell);
                }
                else
                {
                    target->SetQuestStatus(questId, QUEST_STATUS_COMPLETE);
                    target->RemoveTimedQuest(questId);
                    target->RemoveQuest(questId);

                    QuestStatusData& qStatus = target->getQuestStatusMap()[questId];
                    qStatus.m_rewarded = true;
                    for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                        qStatus.m_itemcount[i] = quest->ReqItemCount[i];
                    if (qStatus.uState != QUEST_NEW)
                        qStatus.uState = QUEST_CHANGED;
                }

                madeProgress = true;
                stats.completeQuestIds.push_back(questId);
                if (isRewarded && RepairBrokenQuests)
                    ++stats.repaired;
                else
                    ++stats.completed;

                if (LogCompleted)
                {
                    sLog.outDetail("[QuestCatchup] %s quest %u \"%s\" for %s (source: %s)",
                        (isRewarded && RepairBrokenQuests) ? "Repaired" : "Completed",
                        questId, quest->GetTitle().c_str(), target->GetName(), source->GetName());
                }
            }

            if (dryRunMode)
                break;
            remainingCompleted.swap(nextRemaining);
        }

        // Accept in-progress quests
        for (uint32 questId : inProgressQuests)
        {
            Quest const* quest = sObjectMgr.GetQuestTemplate(questId);
            if (!quest)
                continue;

            if (target->GetQuestStatus(questId) != QUEST_STATUS_NONE || target->GetQuestRewardStatus(questId))
                continue;

            if (!IsQuestEligible(quest, target))
                continue;

            if (!target->CanTakeQuest(quest, false) || !target->CanAddQuest(quest, false))
                continue;

            if (dryRunMode)
            {
                ++stats.dryRunTotal;
                stats.acceptQuestIds.push_back(questId);
                continue;
            }

            target->AddQuest(quest, source);
            stats.acceptQuestIds.push_back(questId);
            ++stats.accepted;

            if (LogCompleted)
            {
                sLog.outDetail("[QuestCatchup] Accepted quest %u \"%s\" for %s (source: %s)",
                    questId, quest->GetTitle().c_str(), target->GetName(), source->GetName());
            }
        }

        return stats;
    }

    size_t CountRewardedQuests(Player* player)
    {
        if (!player)
            return 0;

        size_t count = 0;
        for (auto const& pair : player->getQuestStatusMap())
        {
            if (player->GetQuestRewardStatus(pair.first))
                ++count;
        }
        return count;
    }

    size_t CountInProgressQuests(Player* player)
    {
        if (!player)
            return 0;

        size_t count = 0;
        for (auto const& pair : player->getQuestStatusMap())
        {
            if ((pair.second.m_status == QUEST_STATUS_INCOMPLETE || pair.second.m_status == QUEST_STATUS_COMPLETE) && !pair.second.m_rewarded)
                ++count;
        }
        return count;
    }

    bool HandleCatchupCommand(ChatHandler* handler, char* /*args*/)
    {
        if (!handler)
            return true;

        if (!Enabled)
        {
            handler->SendSysMessage("Quest Catchup module is currently disabled. Contact an administrator.");
            return true;
        }

        WorldSession* session = handler->GetSession();
        Player* caller = session ? session->GetPlayer() : nullptr;
        if (!caller)
            return true;

        Player* sourceTarget = caller->GetSelectedPlayer();
        if (!sourceTarget)
        {
            handler->SendSysMessage("You must select a player target to use this command.");
            return true;
        }

        if (!CanReadSourcePlayer(handler, caller, sourceTarget))
        {
            handler->SendSysMessage("You do not have permission to catch up quests from that target.");
            return true;
        }

        SyncStats stats = SyncQuestsToPlayer(sourceTarget, caller, DryRun);

        size_t targetRewardedCount = CountRewardedQuests(sourceTarget);
        size_t targetInProgressCount = CountInProgressQuests(sourceTarget);

        handler->PSendSysMessage("Quest Catchup for %s:", caller->GetName());
        handler->PSendSysMessage("  Target has completed: %u quests", static_cast<uint32>(targetRewardedCount));
        handler->PSendSysMessage("  Target has in-progress: %u quests", static_cast<uint32>(targetInProgressCount));

        if (DryRun)
        {
            handler->PSendSysMessage("  Eligible for you: %u quests", stats.dryRunTotal);
            handler->PSendSysMessage("  [DRY RUN] Would complete/accept: %u quests", stats.dryRunTotal);
            if (!stats.rewardSpellIds.empty())
            {
                handler->PSendSysMessage("  Spells/Abilities:");
                for (uint32 spellId : stats.rewardSpellIds)
                {
                    if (SpellEntry const* spell = sSpellMgr.GetSpellEntry(spellId))
                        handler->PSendSysMessage("    - %s (ID: %u)", spell->SpellName[0].c_str(), spellId);
                }
            }
            handler->PSendSysMessage("  Set QuestCatchup.DryRun=0 in config to actually complete them.");
        }
        else
        {
            handler->PSendSysMessage("  Eligible for you: %u quests", stats.completed + stats.repaired + stats.accepted);
            handler->PSendSysMessage("  Completed: %u quests", stats.completed);
            if (stats.repaired > 0)
                handler->PSendSysMessage("  Repaired: %u quests", stats.repaired);
            if (stats.accepted > 0)
                handler->PSendSysMessage("  Accepted in-progress: %u quests", stats.accepted);

            if (!stats.rewardSpellIds.empty())
            {
                handler->PSendSysMessage("  Gained spells/abilities:");
                for (uint32 spellId : stats.rewardSpellIds)
                {
                    if (SpellEntry const* spell = sSpellMgr.GetSpellEntry(spellId))
                        handler->PSendSysMessage("    - %s (ID: %u)", spell->SpellName[0].c_str(), spellId);
                }
            }
        }

        if (LogCompleted)
        {
            sLog.outString("[QuestCatchup] === Quest Catchup: %s (source: %s) ===", caller->GetName(), sourceTarget->GetName());
            sLog.outString("[QuestCatchup]   Target completed: %u, in-progress: %u",
                static_cast<uint32>(targetRewardedCount), static_cast<uint32>(targetInProgressCount));
            if (DryRun)
                sLog.outString("[QuestCatchup]   [DRY RUN] Would complete/accept: %u quests", stats.dryRunTotal);
            else
                sLog.outString("[QuestCatchup]   Completed: %u, Repaired: %u, Accepted: %u", stats.completed, stats.repaired, stats.accepted);
        }

        return true;
    }

    bool HandleSyncCommand(ChatHandler* handler, char* args)
    {
        if (!handler)
            return true;

        if (!Enabled)
        {
            handler->SendSysMessage("Quest Catchup module is currently disabled. Contact an administrator.");
            return true;
        }

        WorldSession* session = handler->GetSession();
        Player* caller = session ? session->GetPlayer() : nullptr;
        if (!caller)
            return true;

        std::string argStr = args ? args : "";
        std::transform(argStr.begin(), argStr.end(), argStr.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        size_t firstNonSpace = argStr.find_first_not_of(" \t\r\n");
        if (firstNonSpace != std::string::npos)
            argStr.erase(0, firstNonSpace);
        size_t lastNonSpace = argStr.find_last_not_of(" \t\r\n");
        if (lastNonSpace != std::string::npos)
            argStr.erase(lastNonSpace + 1);
        else
            argStr.clear();

        bool dryRunOverride = false;
        if (!argStr.empty())
        {
            if (argStr == "doveride" || argStr == "dryrunoverride")
                dryRunOverride = true;
            else
            {
                handler->SendSysMessage("Syntax: .qsync [doveride|dryrunoverride]");
                return true;
            }
        }

        Group* group = caller->GetGroup();
        if (!group)
        {
            handler->SendSysMessage("You are not in a group.");
            return true;
        }

        bool const effectiveDryRun = DryRun && !dryRunOverride;
        bool const showDetailedSummary = LogCompleted || dryRunOverride;

        std::vector<Player*> onlineMembers;
        uint32 const groupSize = group->GetMembersCount();
        for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* member = itr->getSource();
            if (member && member->IsInWorld() && member->IsInMap(caller))
                onlineMembers.push_back(member);
        }
        uint32 const onlineCount = static_cast<uint32>(onlineMembers.size());
        uint32 const skippedOffline = groupSize > onlineCount ? groupSize - onlineCount : 0u;

        if (onlineMembers.size() < 2)
        {
            handler->SendSysMessage("No group members available to sync.");
            return true;
        }

        uint32 totalSyncs = 0;
        uint32 totalCompleted = 0;
        uint32 totalRepaired = 0;
        uint32 totalAccepted = 0;
        uint32 totalDryRun = 0;
        uint32 skippedPermission = 0;
        std::set<uint32> allRewardSpellIds;
        std::map<uint32, std::set<std::string>> acceptByQuest;
        std::map<uint32, std::set<std::string>> completeByQuest;

        for (Player* target : onlineMembers)
        {
            if (!CanModifyTargetPlayer(handler, caller, target))
            {
                ++skippedPermission;
                continue;
            }

            for (Player* member : onlineMembers)
            {
                if (target == member || !CanReadSourcePlayer(handler, caller, member))
                    continue;

                SyncStats stats = SyncQuestsToPlayer(member, target, effectiveDryRun);

                ++totalSyncs;
                totalCompleted += stats.completed;
                totalRepaired += stats.repaired;
                totalAccepted += stats.accepted;
                totalDryRun += stats.dryRunTotal;
                for (uint32 spellId : stats.rewardSpellIds)
                    allRewardSpellIds.insert(spellId);

                if (showDetailedSummary)
                {
                    for (uint32 questId : stats.acceptQuestIds)
                        acceptByQuest[questId].insert(target->GetName());
                    for (uint32 questId : stats.completeQuestIds)
                        completeByQuest[questId].insert(target->GetName());
                }
            }
        }

        auto countUniqueActions = [](std::map<uint32, std::set<std::string>> const& byQuest)
        {
            uint32 total = 0;
            for (auto const& pair : byQuest)
                total += static_cast<uint32>(pair.second.size());
            return total;
        };

        auto formatNameList = [](std::set<std::string> const& names)
        {
            std::ostringstream out;
            bool first = true;
            for (std::string const& name : names)
            {
                if (!first)
                    out << ", ";
                out << name;
                first = false;
            }
            return out.str();
        };

        uint32 uniqueAccepts = countUniqueActions(acceptByQuest);
        uint32 uniqueCompletes = countUniqueActions(completeByQuest);

        handler->PSendSysMessage("Quest Sync (%s of %u):",
            group->isRaidGroup() ? "Raid" : "Party",
            static_cast<uint32>(onlineMembers.size()));

        if (skippedOffline > 0)
        {
            handler->PSendSysMessage("  Members: %u (%u online, %u skipped)",
                static_cast<uint32>(onlineMembers.size()) + skippedOffline,
                static_cast<uint32>(onlineMembers.size()),
                skippedOffline);
        }
        else
        {
            handler->PSendSysMessage("  Members: %u", static_cast<uint32>(onlineMembers.size()));
        }

        if (skippedPermission > 0)
            handler->PSendSysMessage("  Skipped targets without permission: %u", skippedPermission);

        handler->PSendSysMessage("  Total syncs: %u", totalSyncs);

        if (effectiveDryRun)
        {
            handler->PSendSysMessage("  [DRY RUN] Raw sync matches: %u", totalDryRun);
            handler->PSendSysMessage("  [DRY RUN] Unique quest actions: %u", uniqueAccepts + uniqueCompletes);
            if (uniqueAccepts > 0)
                handler->PSendSysMessage("    Accepts: %u", uniqueAccepts);
            if (uniqueCompletes > 0)
                handler->PSendSysMessage("    Completes: %u", uniqueCompletes);
        }
        else
        {
            handler->PSendSysMessage("  Quests completed: %u", totalCompleted);
            if (totalRepaired > 0)
                handler->PSendSysMessage("  Quests repaired: %u", totalRepaired);
            if (totalAccepted > 0)
                handler->PSendSysMessage("  Quests accepted: %u", totalAccepted);
        }

        if (effectiveDryRun || dryRunOverride)
        {
            if (!acceptByQuest.empty())
            {
                handler->PSendSysMessage("  [Accept]");
                for (auto const& pair : acceptByQuest)
                {
                    Quest const* quest = sObjectMgr.GetQuestTemplate(pair.first);
                    std::string questName = quest ? quest->GetTitle() : "Unknown Quest";
                    handler->PSendSysMessage("    [%u] [%s] [Targets: %s]", pair.first, questName.c_str(), formatNameList(pair.second).c_str());
                }
            }
            if (!completeByQuest.empty())
            {
                handler->PSendSysMessage("  [Complete]");
                for (auto const& pair : completeByQuest)
                {
                    Quest const* quest = sObjectMgr.GetQuestTemplate(pair.first);
                    std::string questName = quest ? quest->GetTitle() : "Unknown Quest";
                    handler->PSendSysMessage("    [%u] [%s] [Targets: %s]", pair.first, questName.c_str(), formatNameList(pair.second).c_str());
                }
            }
        }

        if (!allRewardSpellIds.empty())
        {
            handler->PSendSysMessage("  Spells gained:");
            for (uint32 spellId : allRewardSpellIds)
            {
                if (SpellEntry const* spell = sSpellMgr.GetSpellEntry(spellId))
                    handler->PSendSysMessage("    - %s (ID: %u)", spell->SpellName[0].c_str(), spellId);
            }
        }

        if (effectiveDryRun)
            handler->PSendSysMessage("  Set QuestCatchup.DryRun=0 in config or use .qsync doveride to actually perform those actions.");

        if (LogCompleted)
        {
            sLog.outString("[QuestCatchup] === Quest Sync (%s of %u) by %s ===",
                group->isRaidGroup() ? "Raid" : "Party",
                static_cast<uint32>(onlineMembers.size()),
                caller->GetName());
            sLog.outString("[QuestCatchup]   Total syncs: %u, Completed: %u, Repaired: %u, Accepted: %u, DryRun: %u",
                totalSyncs, totalCompleted, totalRepaired, totalAccepted, totalDryRun);
        }

        return true;
    }
}

class QuestCatchupWorldScript : public WorldScript
{
public:
    QuestCatchupWorldScript()
        : WorldScript("QuestCatchupWorldScript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP })
    {
    }

    void OnAfterConfigLoad(bool reload) override
    {
        if (reload)
            QC::LoadConfig(true);
    }

    void OnStartup() override
    {
        QC::LoadConfig(false);
    }
};

class QuestCatchupCommandScript : public CommandScript
{
public:
    QuestCatchupCommandScript() : CommandScript("QuestCatchupCommandScript") {}

    std::vector<ChatCommand> GetCommands() const override
    {
        static ChatCommand commandTable[] =
        {
            { "qcatchup", SEC_PLAYER, false, nullptr, "Syntax: .qcatchup",                          nullptr, 0, "", 0, &QC::HandleCatchupCommand },
            { "qc",       SEC_PLAYER, false, nullptr, "Syntax: .qc",                                nullptr, 0, "", 0, &QC::HandleCatchupCommand },
            { "qsync",    SEC_PLAYER, false, nullptr, "Syntax: .qsync [doveride|dryrunoverride]",   nullptr, 0, "", 0, &QC::HandleSyncCommand },
        };

        return { commandTable[0], commandTable[1], commandTable[2] };
    }
};

void AddQuestPartyCatchupScripts()
{
    new QuestCatchupWorldScript();
    new QuestCatchupCommandScript();
}
