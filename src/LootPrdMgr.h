#pragma once

#include "Common.h"
#include "QuestPartyConfig.h"

class Player;
class WorldObject;

namespace QuestPartyLoot
{
    struct PrdRollResult
    {
        bool   hit             = false;
        bool   pityForced      = false;
        bool   prdBoosted      = false;
        float  effectiveChance = 0.0f;
        float  missedBefore    = 0.0f;
        uint32 failsBefore     = 0;
    };

    namespace Prd
    {
        bool IsEnabled();
        bool LoadFromDb(bool fallbackFromConfig);
        bool SetEnabled(bool on, char const* changedBy);
        bool IsLogging();
        void SetLogging(bool on);
        void GetCounts(uint32& players, uint32& items);
        float GetMissed(uint32 playerGuidLow, uint32 itemId);
        uint32 GetFailCount(uint32 playerGuidLow, uint32 itemId);
        void ResetPlayer(uint32 playerGuidLow, bool clearDb);
        void LoadPlayerFromDb(uint32 playerGuidLow);
        void HandleLogout(uint32 playerGuidLow);
        PrdRollResult RollQuestDrop(Player const* looter, uint32 itemId, float baseChance,
            WorldObject const* lootTarget, Settings const& cfg);
        void AddPrdScripts();
    }
}
