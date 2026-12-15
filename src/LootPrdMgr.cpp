#include "LootPrdMgr.h"

#include "Database/DatabaseEnv.h"
#include "Database/QueryResult.h"
#include "Log.h"
#include "Objects/Object.h"
#include "Objects/Player.h"
#include "ScriptObjects.h"
#include "Util.h"
#include "Utilities/Random.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace
{
    struct PrdEntry
    {
        float  missedChance = 0.0f;
        uint32 failCount    = 0;
    };

    std::atomic<bool> s_prdEnabled{ true };
    std::atomic<bool> s_prdLogging{ false };
    std::atomic<bool> s_prdTableChecked{ false };
    std::atomic<bool> s_prdTablePresent{ false };

    std::mutex s_luckLock;
    std::unordered_map<uint32, std::unordered_map<uint32, PrdEntry>> s_missed;
    std::map<float, float> s_prdStep;

    bool ProbeCharacterTable(char const* tableName)
    {
        std::unique_ptr<QueryResult> probe(CharacterDatabase.PQuery(
            "SELECT COUNT(*) FROM information_schema.tables "
            "WHERE table_schema = DATABASE() AND table_name = '%s'",
            tableName));
        if (!probe)
            return false;

        return probe->Fetch()[0].GetUInt32() > 0;
    }

    bool HasPrdPersistenceTable(bool refresh = false)
    {
        if (!refresh && s_prdTableChecked.load(std::memory_order_acquire))
            return s_prdTablePresent.load(std::memory_order_acquire);

        bool const present = ProbeCharacterTable("quest_loot_prd");
        s_prdTablePresent.store(present, std::memory_order_release);
        s_prdTableChecked.store(true, std::memory_order_release);
        return present;
    }

    double PrdExpectedRolls(double step)
    {
        double expected = 0.0;
        double alive = 1.0;
        for (uint32 n = 1; alive > 1e-9; ++n)
        {
            expected += alive;
            alive *= 1.0 - std::min(1.0, step * n / 100.0);
        }
        return expected;
    }

    // Called with s_luckLock held and base > 0.0f.
    float PrdStep(float base)
    {
        auto const itr = s_prdStep.find(base);
        if (itr != s_prdStep.end())
            return itr->second;

        double lo = 0.0;
        double hi = static_cast<double>(base);
        double const target = 100.0 / static_cast<double>(base);
        for (int i = 0; i < 40; ++i)
        {
            double const mid = (lo + hi) / 2.0;
            if (PrdExpectedRolls(mid) > target)
                lo = mid;
            else
                hi = mid;
        }

        float const step = static_cast<float>((lo + hi) / 2.0);
        s_prdStep[base] = step;
        return step;
    }

    class PrdPlayerScript : public PlayerScript
    {
    public:
        PrdPlayerScript()
            : PlayerScript("QuestPartyPrdPlayerScript", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT })
        {
        }

        void OnLogin(Player* player) override
        {
            if (!player)
                return;

            if (QuestPartyLoot::Config::GetCopy().prdPersistent)
                QuestPartyLoot::Prd::LoadPlayerFromDb(player->GetGUIDLow());
        }

        void OnLogout(Player* player) override
        {
            if (!player)
                return;

            QuestPartyLoot::Prd::HandleLogout(player->GetGUIDLow());
        }
    };
}

namespace QuestPartyLoot::Prd
{
    bool IsEnabled()
    {
        return s_prdEnabled.load(std::memory_order_relaxed);
    }

    bool LoadFromDb(bool fallbackFromConfig)
    {
        HasPrdPersistenceTable(true);
        Settings const cfg = Config::GetCopy();
        if (!cfg.prdUseDatabaseSwitch)
        {
            s_prdEnabled.store(cfg.prdEnable, std::memory_order_relaxed);
            return cfg.prdEnable;
        }

        bool on = fallbackFromConfig ? cfg.prdEnable : false;
        if (ProbeCharacterTable("loot_luck"))
        {
            std::unique_ptr<QueryResult> result(CharacterDatabase.Query("SELECT `prd` FROM `loot_luck` WHERE `id` = 1"));
            if (result)
                on = result->Fetch()[0].GetUInt32() != 0;
        }

        s_prdEnabled.store(on, std::memory_order_relaxed);
        return on;
    }

    bool SetEnabled(bool on, char const* changedBy)
    {
        s_prdEnabled.store(on, std::memory_order_relaxed);

        if (!Config::GetCopy().prdUseDatabaseSwitch || !ProbeCharacterTable("loot_luck"))
            return false;

        std::string safeBy = changedBy ? changedBy : "";
        CharacterDatabase.escape_string(safeBy);
        CharacterDatabase.DirectPExecute(
            "REPLACE INTO `loot_luck` (`id`, `prd`, `changed_at`, `changed_by`) VALUES (1, %u, NOW(), '%s')",
            on ? 1u : 0u, safeBy.c_str());
        return true;
    }

    bool IsLogging()
    {
        return s_prdLogging.load(std::memory_order_relaxed);
    }

    void SetLogging(bool on)
    {
        s_prdLogging.store(on, std::memory_order_relaxed);
    }

    void GetCounts(uint32& players, uint32& items)
    {
        std::lock_guard<std::mutex> guard(s_luckLock);
        players = static_cast<uint32>(s_missed.size());
        items = 0;
        for (auto const& itr : s_missed)
            items += static_cast<uint32>(itr.second.size());
    }

    float GetMissed(uint32 playerGuidLow, uint32 itemId)
    {
        std::lock_guard<std::mutex> guard(s_luckLock);
        auto const playerItr = s_missed.find(playerGuidLow);
        if (playerItr == s_missed.end())
            return 0.0f;
        auto const itemItr = playerItr->second.find(itemId);
        return itemItr == playerItr->second.end() ? 0.0f : itemItr->second.missedChance;
    }

    uint32 GetFailCount(uint32 playerGuidLow, uint32 itemId)
    {
        std::lock_guard<std::mutex> guard(s_luckLock);
        auto const playerItr = s_missed.find(playerGuidLow);
        if (playerItr == s_missed.end())
            return 0;
        auto const itemItr = playerItr->second.find(itemId);
        return itemItr == playerItr->second.end() ? 0 : itemItr->second.failCount;
    }

    void ResetPlayer(uint32 playerGuidLow, bool clearDb)
    {
        {
            std::lock_guard<std::mutex> guard(s_luckLock);
            s_missed.erase(playerGuidLow);
        }

        if (clearDb && HasPrdPersistenceTable(true))
            CharacterDatabase.PExecute("DELETE FROM `quest_loot_prd` WHERE `guid` = %u", playerGuidLow);
    }

    void LoadPlayerFromDb(uint32 playerGuidLow)
    {
        if (!HasPrdPersistenceTable(true))
            return;

        std::unique_ptr<QueryResult> result(CharacterDatabase.PQuery(
            "SELECT `item_id`, `missed_chance`, `fail_count` FROM `quest_loot_prd` WHERE `guid` = %u",
            playerGuidLow));

        std::lock_guard<std::mutex> guard(s_luckLock);
        s_missed.erase(playerGuidLow);
        if (!result)
            return;

        auto& playerMap = s_missed[playerGuidLow];
        do
        {
            Field* fields = result->Fetch();
            uint32 const itemId = fields[0].GetUInt32();
            float const missedChance = fields[1].GetFloat();
            uint32 const failCount = fields[2].GetUInt32();

            PrdEntry entry;
            entry.missedChance = (std::isfinite(missedChance) && missedChance > 0.0f) ? missedChance : 0.0f;
            entry.failCount = failCount;
            if (entry.missedChance > 0.0f || entry.failCount > 0)
                playerMap[itemId] = entry;
        }
        while (result->NextRow());

        if (playerMap.empty())
            s_missed.erase(playerGuidLow);
    }

    void HandleLogout(uint32 playerGuidLow)
    {
        Settings const cfg = Config::GetCopy();
        if (cfg.prdPersistent || cfg.prdResetOnLogout)
        {
            std::lock_guard<std::mutex> guard(s_luckLock);
            s_missed.erase(playerGuidLow);
        }
    }

    PrdRollResult RollQuestDrop(Player const* looter, uint32 itemId, float baseChance,
        WorldObject const* lootTarget, Settings const& cfg)
    {
        PrdRollResult out;
        if (!looter)
            return out;

        if (!std::isfinite(baseChance) || baseChance <= 0.0f)
            return out;

        uint32 const guidLow = looter->GetGUIDLow();

        if (baseChance >= 100.0f)
        {
            out.hit = true;
            out.effectiveChance = 100.0f;

            {
                std::lock_guard<std::mutex> guard(s_luckLock);
                auto playerItr = s_missed.find(guidLow);
                if (playerItr != s_missed.end())
                {
                    auto itemItr = playerItr->second.find(itemId);
                    if (itemItr != playerItr->second.end())
                    {
                        out.missedBefore = itemItr->second.missedChance;
                        out.failsBefore = itemItr->second.failCount;
                        playerItr->second.erase(itemItr);
                        if (playerItr->second.empty())
                            s_missed.erase(playerItr);
                    }
                }
            }

            if (cfg.prdPersistent && HasPrdPersistenceTable(false))
                CharacterDatabase.PExecute("DELETE FROM `quest_loot_prd` WHERE `guid` = %u AND `item_id` = %u", guidLow, itemId);

            return out;
        }

        bool const prdActive = IsEnabled();
        bool persistDelete = false;
        bool persistSave = false;
        PrdEntry persistedEntry;

        if (prdActive)
        {
            std::lock_guard<std::mutex> guard(s_luckLock);
            auto& counts = s_missed[guidLow];
            PrdEntry& entry = counts[itemId];

            out.missedBefore = entry.missedChance;
            out.failsBefore = entry.failCount;

            float const effectiveMisses = out.missedBefore / baseChance;

            if (cfg.prdMaxFailedAttempts > 0 && out.failsBefore >= cfg.prdMaxFailedAttempts)
            {
                out.hit = true;
                out.pityForced = true;
                out.effectiveChance = 100.0f;
            }
            else
            {
                out.effectiveChance = std::min(100.0f, PrdStep(baseChance) * (effectiveMisses + 1.0f));
                out.hit = roll_chance_f(out.effectiveChance);
                if (out.hit && out.effectiveChance > baseChance + 0.01f)
                    out.prdBoosted = true;
            }

            if (out.hit)
            {
                counts.erase(itemId);
                if (counts.empty())
                    s_missed.erase(guidLow);
                persistDelete = cfg.prdPersistent;
            }
            else
            {
                entry.failCount += 1;
                entry.missedChance += baseChance;
                persistedEntry = entry;
                persistSave = cfg.prdPersistent;
            }
        }
        else
        {
            out.effectiveChance = std::min(baseChance, 100.0f);
            out.hit = roll_chance_f(out.effectiveChance);
        }

        if (persistDelete && HasPrdPersistenceTable(false))
        {
            CharacterDatabase.PExecute(
                "DELETE FROM `quest_loot_prd` WHERE `guid` = %u AND `item_id` = %u",
                guidLow, itemId);
        }
        else if (persistSave && HasPrdPersistenceTable(false))
        {
            CharacterDatabase.PExecute(
                "REPLACE INTO `quest_loot_prd` (`guid`, `item_id`, `missed_chance`, `fail_count`, `updated_at`) "
                "VALUES (%u, %u, %.4f, %u, NOW())",
                guidLow, itemId, persistedEntry.missedChance, persistedEntry.failCount);
        }

        uint32 const targetEntry = lootTarget ? lootTarget->GetEntry() : 0;
        char const* pityTag = out.pityForced ? ", pity" : (out.prdBoosted ? ", prd-boost" : "");
        char const* prdState = prdActive ? "on" : "off";
        char const* resultStr = out.hit ? "drop" : "miss";

        if (IsLogging())
        {
            sLog.Out(LOG_LOOTS, LOG_LVL_BASIC,
                "Quest roll: %s, item %u from %u, table %.2f%%, rolled at %.2f%% (PRD %s, missed %.1f, fails %u%s): %s",
                looter->GetName(), itemId, targetEntry, baseChance, out.effectiveChance,
                prdState, out.missedBefore, out.failsBefore, pityTag, resultStr);
        }

        if (cfg.debug)
        {
            sLog.outDetail(
                "[mod-twow-quest-party-loot] Quest roll: %s, item %u from %u, table %.2f%%, rolled at %.2f%% (PRD %s, missed %.1f, fails %u%s): %s",
                looter->GetName(), itemId, targetEntry, baseChance, out.effectiveChance,
                prdState, out.missedBefore, out.failsBefore, pityTag, resultStr);
        }

        return out;
    }

    void AddPrdScripts()
    {
        new PrdPlayerScript();
    }
}
