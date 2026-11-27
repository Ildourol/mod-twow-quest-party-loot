/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-quest-party-loot
 */

#include "Chat/Chat.h"
#include "Config/Config.h"
#include "Group/Group.h"
#include "Log.h"
#include "LootMgr.h"
#include "Maps/Map.h"
#include "ObjectMgr.h"
#include "Objects/Creature.h"
#include "Objects/GameObject.h"
#include "Objects/Item.h"
#include "Objects/ItemPrototype.h"
#include "ObjectGuid.h"
#include "Objects/Player.h"
#include "ScriptObjects.h"
#include "WorldSession.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

namespace
{
    struct QuestPartySettings
    {
        std::atomic<bool> enabled{true};
        std::atomic<bool> loginMessage{false};
        std::atomic<bool> announce{true};
        std::atomic<bool> debug{false};

        std::atomic<float> distance{100.0f};
        std::atomic<bool> includeRaid{true};
        std::atomic<bool> requireAlive{true};

        std::atomic<bool> shareQuestItems{true};
        std::atomic<bool> onlyQuestItems{true};
        std::atomic<bool> allowSellableItems{false};
        std::atomic<bool> allowGameObjectLoot{true};
        std::atomic<bool> allowItemLoot{false};
        std::atomic<bool> skipCoreQuestItems{true};
        std::atomic<uint32> maxSharedPerLoot{10};
    };

    QuestPartySettings g_settings;

    void DebugLog(char const* message)
    {
        if (g_settings.debug.load(std::memory_order_relaxed))
            sLog.outString("[mod-twow-quest-party-loot] %s", message);
    }

    void LoadConfig()
    {
        g_settings.enabled.store(sConfig.GetBoolDefault("QuestParty.Enable", true), std::memory_order_relaxed);
        g_settings.loginMessage.store(sConfig.GetBoolDefault("QuestParty.Message", false), std::memory_order_relaxed);
        g_settings.announce.store(sConfig.GetBoolDefault("QuestParty.Announce", true), std::memory_order_relaxed);
        g_settings.debug.store(sConfig.GetBoolDefault("QuestParty.Debug", false), std::memory_order_relaxed);

        float dist = sConfig.GetFloatDefault("QuestParty.Distance", 100.0f);
        if (!std::isfinite(dist) || dist < 0.0f)
            dist = 0.0f;
        else if (dist > 250.0f)
            dist = 250.0f;
        g_settings.distance.store(dist, std::memory_order_relaxed);

        g_settings.includeRaid.store(sConfig.GetBoolDefault("QuestParty.IncludeRaid", true), std::memory_order_relaxed);
        g_settings.requireAlive.store(sConfig.GetBoolDefault("QuestParty.RequireAlive", true), std::memory_order_relaxed);

        g_settings.shareQuestItems.store(sConfig.GetBoolDefault("QuestParty.ShareQuestItems", true), std::memory_order_relaxed);
        g_settings.onlyQuestItems.store(sConfig.GetBoolDefault("QuestParty.OnlyQuestItems", true), std::memory_order_relaxed);
        g_settings.allowSellableItems.store(sConfig.GetBoolDefault("QuestParty.AllowSellableItems", false), std::memory_order_relaxed);
        g_settings.allowGameObjectLoot.store(sConfig.GetBoolDefault("QuestParty.AllowGameObjectLoot", true), std::memory_order_relaxed);
        g_settings.allowItemLoot.store(sConfig.GetBoolDefault("QuestParty.AllowItemLoot", false), std::memory_order_relaxed);
        g_settings.skipCoreQuestItems.store(sConfig.GetBoolDefault("QuestParty.SkipCoreQuestItems", true), std::memory_order_relaxed);

        int32 maxShared = sConfig.GetIntDefault("QuestParty.MaxSharedPerLoot", 10);
        int32 clampedMax = std::clamp<int32>(maxShared, 1, 100);
        g_settings.maxSharedPerLoot.store(static_cast<uint32>(clampedMax), std::memory_order_relaxed);
    }

    void LogConfig()
    {
        bool enabled = g_settings.enabled.load(std::memory_order_relaxed);
        sLog.outString("[mod-twow-quest-party-loot] %s", enabled ? "Enabled" : "Disabled");
        if (!enabled)
            return;

        sLog.outString(
            "[mod-twow-quest-party-loot] ShareQuestItems=%d OnlyQuestItems=%d AllowSellable=%d "
            "SkipCoreQuestItems=%d AllowGO=%d AllowItem=%d MaxShared=%u Distance=%.1f IncludeRaid=%d RequireAlive=%d",
            g_settings.shareQuestItems.load(std::memory_order_relaxed) ? 1 : 0,
            g_settings.onlyQuestItems.load(std::memory_order_relaxed) ? 1 : 0,
            g_settings.allowSellableItems.load(std::memory_order_relaxed) ? 1 : 0,
            g_settings.skipCoreQuestItems.load(std::memory_order_relaxed) ? 1 : 0,
            g_settings.allowGameObjectLoot.load(std::memory_order_relaxed) ? 1 : 0,
            g_settings.allowItemLoot.load(std::memory_order_relaxed) ? 1 : 0,
            g_settings.maxSharedPerLoot.load(std::memory_order_relaxed),
            g_settings.distance.load(std::memory_order_relaxed),
            g_settings.includeRaid.load(std::memory_order_relaxed) ? 1 : 0,
            g_settings.requireAlive.load(std::memory_order_relaxed) ? 1 : 0);
    }

    bool IsGroupAllowed(Group const* group)
    {
        if (!group)
            return false;
        return g_settings.includeRaid.load(std::memory_order_relaxed) || !group->isRaidGroup();
    }

    bool IsNearby(Player const* reference, Player const* member)
    {
        if (!reference || !member || !member->IsInMap(reference))
            return false;

        // 0 means anywhere on the same map/instance.
        float maxDist = g_settings.distance.load(std::memory_order_relaxed);
        if (maxDist <= 0.0f)
            return true;

        return member->GetDistance(reference) <= maxDist;
    }

    bool IsEligibleReceiver(Player const* looter, Player const* member)
    {
        if (!looter || !member)
            return false;
        if (looter->GetObjectGuid() == member->GetObjectGuid())
            return false;
        if (!member->IsInWorld() || !member->GetSession())
            return false;
        if (g_settings.requireAlive.load(std::memory_order_relaxed) && !member->IsAlive())
            return false;
        if (member->IsGameMaster())
            return false;

        return IsNearby(looter, member);
    }

    bool IsAllowedLootSource(ObjectGuid lootGuid)
    {
        if (lootGuid.GetHigh() == HIGHGUID_GAMEOBJECT)
            return g_settings.allowGameObjectLoot.load(std::memory_order_relaxed);
        if (lootGuid.GetHigh() == HIGHGUID_ITEM)
            return g_settings.allowItemLoot.load(std::memory_order_relaxed);
        return lootGuid.IsCreature();
    }

    Loot const* FindSourceLoot(Player* looter, ObjectGuid guid)
    {
        if (!looter)
            return nullptr;

        if (guid.IsCreature())
        {
            Map* map = looter->GetMap();
            if (Creature* creature = map ? map->GetCreature(guid) : nullptr)
                return &creature->loot;
        }
        else if (guid.IsGameObject())
        {
            Map* map = looter->GetMap();
            if (GameObject* object = map ? map->GetGameObject(guid) : nullptr)
                return &object->loot;
        }
        else if (guid.IsItem())
        {
            if (Item* item = looter->GetItemByGuid(guid))
                return &item->loot;
        }
        return nullptr;
    }

    bool IsAllowedLootType(Loot const& loot)
    {
        // Restrict sharing to standard corpse/chest/container loot so solo
        // profession actions (pickpocketing, skinning, fishing, disenchanting)
        // and PvP insignia are not duplicated to party members.
        return loot.loot_type == LOOT_CORPSE;
    }

    bool HasPersonalCopy(Loot const& loot, uint32 itemId)
    {
        auto matches = [itemId](LootItem const& item)
        {
            return item.itemid == itemId && item.freeforall;
        };
        return std::any_of(loot.items.begin(), loot.items.end(), matches) ||
            std::any_of(loot.m_questItems.begin(), loot.m_questItems.end(), matches);
    }

    bool IsLootConditionSatisfied(Loot const& loot, uint32 itemId, Player const* member)
    {
        if (!member || !member->GetMap())
            return false;

        auto hasLootedNonFfa = [itemId](LootItem const& item)
        {
            return item.itemid == itemId && !item.freeforall && item.is_looted;
        };

        bool const preferLootedNonFfa =
            std::any_of(loot.items.begin(), loot.items.end(), hasLootedNonFfa) ||
            std::any_of(loot.m_questItems.begin(), loot.m_questItems.end(), hasLootedNonFfa);

        bool foundCandidate = false;
        auto checkList = [&](LootItemList const& list)
        {
            for (LootItem const& item : list)
            {
                if (item.itemid != itemId)
                    continue;
                if (preferLootedNonFfa && (item.freeforall || !item.is_looted))
                    continue;

                foundCandidate = true;
                if (item.conditionId == 0 ||
                    sObjectMgr.IsConditionSatisfied(item.conditionId, member, member->GetMap(), loot.GetLootTarget(), CONDITION_FROM_LOOT))
                {
                    return true;
                }
            }
            return false;
        };

        if (checkList(loot.items) || checkList(loot.m_questItems))
            return true;

        return !foundCandidate;
    }

    bool IsShareableItem(ItemPrototype const* proto)
    {
        if (!proto)
            return false;

        // Preserve native per-recipient corpse loot: items flagged ITEM_FLAG_PARTY_LOOT
        // are already set freeforall by LootMgr and handed out per-player on the corpse.
        if (g_settings.skipCoreQuestItems.load(std::memory_order_relaxed) &&
            (proto->Flags & ITEM_FLAG_PARTY_LOOT) != 0)
        {
            return false;
        }

        if (g_settings.onlyQuestItems.load(std::memory_order_relaxed) &&
            proto->Class != ITEM_CLASS_QUEST &&
            proto->Bonding != BIND_QUEST_ITEM)
        {
            return false;
        }

        if (!g_settings.allowSellableItems.load(std::memory_order_relaxed) && proto->SellPrice > 0)
            return false;

        return true;
    }

    void AnnounceShare(Player* receiver, Player const* looter, ItemPrototype const* proto, uint32 amount)
    {
        if (!g_settings.announce.load(std::memory_order_relaxed) || !receiver || !looter || !proto)
            return;

        WorldSession* session = receiver->GetSession();
        if (!session || session->IsHeadless())
            return;

        ChatHandler(session).PSendSysMessage(
            "|cff4CFF00[Quest Loot Party]|r %s looted %s - you receive %u.",
            looter->GetName(), proto->Name1.c_str(), amount);
    }

    void ShareQuestItem(Player* looter, uint32 itemId, uint32 count, ObjectGuid lootGuid)
    {
        if (!g_settings.enabled.load(std::memory_order_relaxed) ||
            !g_settings.shareQuestItems.load(std::memory_order_relaxed) ||
            !looter || !count)
            return;

        Group* group = looter->GetGroup();
        if (!IsGroupAllowed(group))
            return;

        if (!looter->IsInWorld() || !IsAllowedLootSource(lootGuid))
            return;

        Loot const* loot = FindSourceLoot(looter, lootGuid);
        if (!loot || !IsAllowedLootType(*loot))
            return;

        if (g_settings.skipCoreQuestItems.load(std::memory_order_relaxed) &&
            HasPersonalCopy(*loot, itemId))
            return;

        ItemPrototype const* proto = sObjectMgr.GetItemPrototype(itemId);
        if (!IsShareableItem(proto))
        {
            if (proto && (proto->Flags & ITEM_FLAG_PARTY_LOOT) != 0 &&
                g_settings.skipCoreQuestItems.load(std::memory_order_relaxed))
            {
                DebugLog("Skipped item already marked ITEM_FLAG_PARTY_LOOT (native per-recipient corpse loot).");
            }
            return;
        }

        uint32 maxPerMember = std::min<uint32>(count, g_settings.maxSharedPerLoot.load(std::memory_order_relaxed));

        for (GroupReference* ref = group->GetFirstMember(); ref != nullptr; ref = ref->next())
        {
            Player* member = ref->getSource();
            if (!IsEligibleReceiver(looter, member))
                continue;

            if (!IsLootConditionSatisfied(*loot, itemId, member))
                continue;

            // Grant one at a time and re-check HasQuestForItem so a member
            // at N-1/N receives only the needed remainder even on stack loots.
            uint32 granted = 0;
            while (granted < maxPerMember && member->HasQuestForItem(itemId))
            {
                ItemPosCountVec dest;
                if (member->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, itemId, 1) != EQUIP_ERR_OK)
                    break;
                if (!member->AddItem(itemId, 1))
                    break;
                ++granted;
            }

            if (!granted)
                continue;

            AnnounceShare(member, looter, proto, granted);

            if (g_settings.debug.load(std::memory_order_relaxed))
            {
                sLog.outString("[mod-twow-quest-party-loot] Shared %ux item %u from %s to %s.",
                    granted, itemId, looter->GetName(), member->GetName());
            }
        }
    }

    class QuestPartyWorldScript : public WorldScript
    {
    public:
        QuestPartyWorldScript()
            : WorldScript("mod-twow-quest-party-loot_world",
                { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_AFTER_CONFIG_LOAD })
        {
        }

        void OnStartup() override
        {
            LoadConfig();
            LogConfig();
        }

        void OnAfterConfigLoad(bool reload) override
        {
            if (reload)
            {
                LoadConfig();
                LogConfig();
            }
        }
    };

    class QuestPartyPlayerScript : public PlayerScript
    {
    public:
        QuestPartyPlayerScript()
            : PlayerScript("mod-twow-quest-party-loot_player",
                { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOOT_ITEM })
        {
        }

        void OnLogin(Player* player) override
        {
            if (!player ||
                !g_settings.enabled.load(std::memory_order_relaxed) ||
                !g_settings.loginMessage.load(std::memory_order_relaxed))
                return;

            WorldSession* session = player->GetSession();
            if (!session || session->IsHeadless())
                return;

            char const* msg = sObjectMgr.GetModuleString("mod-twow-quest-party-loot", 1, session->GetSessionDbLocaleIndex());
            if (!msg || !*msg || std::strcmp(msg, "<error>") == 0)
                msg = "|cff4CFF00[Quest Loot Party]|r Party quest item sharing is active.";

            ChatHandler(session).SendSysMessage(msg);
        }

        void OnLootItem(Player* player, Item* item, uint32 count, ObjectGuid lootGuid) override
        {
            if (!player || !item)
                return;

            ShareQuestItem(player, item->GetEntry(), count, lootGuid);
        }
    };
} // namespace

void AddQuestPartySharingScripts()
{
    new QuestPartyWorldScript();
    new QuestPartyPlayerScript();
}
