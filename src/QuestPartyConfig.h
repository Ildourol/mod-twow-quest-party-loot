#pragma once

#include "Common.h"

#include <unordered_set>

class Player;

namespace QuestPartyLoot
{
    struct Settings
    {
        // General
        bool   enabled                          = true;
        bool   debug                            = false;

        // Per-player quest loot (ComfyCraft-style independent rolls)
        bool   solo                             = true;
        bool   party                            = true;
        bool   raid                             = false;
        bool   playerBots                       = true;
        bool   gameObjects                      = true;
        float  distance                         = 100.0f;
        bool   requireAlive                     = true;
        bool   respectRewardDistance            = true;
        bool   allowQuestStartItems             = true;
        bool   allowCrossFactionQuestStarters   = false;
        std::unordered_set<uint32> excludedQuestItems;

        // Quest drop rates & multipliers
        float  dropRateWorld                    = 1.0f;
        float  dropRateDungeon                  = 1.0f;
        float  dropRateRaid                     = 1.0f;
        bool   forceQuestDrop                   = false;
        float  forceQuestDropChance             = 100.0f;
        bool   gatheringAuraBonus               = true;

        // Bad-luck protection (ComfyCraft weighted PRD)
        bool   prdEnable                        = true;
        bool   prdUseDatabaseSwitch             = true;
        bool   prdResetOnLogout                 = true;
        bool   prdPersistent                    = false;
        uint32 prdMaxFailedAttempts             = 0;
        bool   prdLogRolls                      = false;
    };

    namespace Config
    {
        void Load();
        void LogSummary();
        Settings GetCopy();
        bool IsItemExcluded(Settings const& cfg, uint32 itemId);
        bool IsBotPlayer(Player const* player);
        bool IsHeadlessSession(Player const* player);
        void AddConfigScripts();
    }
}
