#include "QuestPartyConfig.h"
#include "LootPrdMgr.h"
#include "LootTemplateCache.h"

#include "Config/Config.h"
#include "Log.h"
#include "Objects/Player.h"
#include "ScriptMgr.h"
#include "ScriptObjects.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <string>
#include <utility>

namespace
{
    std::mutex s_configMutex;
    QuestPartyLoot::Settings s_settings;

    float ClampFiniteFloat(float value, float minVal, float maxVal, float fallback)
    {
        if (!std::isfinite(value))
            return fallback;
        return std::min(std::max(value, minVal), maxVal);
    }

    uint32 ClampUInt32(int32 value, int32 minVal, int32 maxVal)
    {
        if (value < minVal)
            return static_cast<uint32>(minVal);
        if (value > maxVal)
            return static_cast<uint32>(maxVal);
        return static_cast<uint32>(value);
    }

    std::unordered_set<uint32> ParseItemIdSet(std::string const& raw)
    {
        std::unordered_set<uint32> result;
        char const* ptr = raw.c_str();
        while (*ptr != '\0')
        {
            while (*ptr != '\0' && (std::isspace(static_cast<unsigned char>(*ptr)) || *ptr == ',' || *ptr == ';'))
                ++ptr;

            if (*ptr == '\0')
                break;

            char const* tokenStart = ptr;
            while (*ptr != '\0' && !std::isspace(static_cast<unsigned char>(*ptr)) && *ptr != ',' && *ptr != ';')
                ++ptr;

            std::string token(tokenStart, ptr);
            bool allDigits = !token.empty();
            for (char ch : token)
            {
                if (!std::isdigit(static_cast<unsigned char>(ch)))
                {
                    allDigits = false;
                    break;
                }
            }

            if (!allDigits)
                continue;

            char* endPtr = nullptr;
            unsigned long parsed = std::strtoul(token.c_str(), &endPtr, 10);
            if (endPtr != token.c_str() && *endPtr == '\0' && parsed > 0 && parsed <= std::numeric_limits<uint32>::max())
                result.insert(static_cast<uint32>(parsed));
        }
        return result;
    }

    // Read core config outside namespace QuestPartyLoot::Config so the core sConfig
    // macro (which references unqualified Config / Config::Lock) resolves to global ::Config.
    QuestPartyLoot::Settings ReadSettingsFromCoreConfig()
    {
        QuestPartyLoot::Settings next;

        // General
        next.enabled = sConfig.GetBoolDefault("QuestParty.Enable", true);
        next.debug   = sConfig.GetBoolDefault("QuestParty.Debug", false);

        // Per-player quest loot
        next.solo                           = sConfig.GetBoolDefault("QuestParty.Solo", true);
        next.party                          = sConfig.GetBoolDefault("QuestParty.Party", true);
        next.raid                           = sConfig.GetBoolDefault("QuestParty.Raid", false);
        next.playerBots                     = sConfig.GetBoolDefault("QuestParty.PlayerBots", true);
        next.gameObjects                    = sConfig.GetBoolDefault("QuestParty.GameObjects", true);
        next.distance                       = ClampFiniteFloat(sConfig.GetFloatDefault("QuestParty.Distance", 100.0f), 0.0f, 250.0f, 100.0f);
        next.requireAlive                   = sConfig.GetBoolDefault("QuestParty.RequireAlive", true);
        next.respectRewardDistance          = sConfig.GetBoolDefault("QuestParty.RespectRewardDistance", true);
        next.allowQuestStartItems           = sConfig.GetBoolDefault("QuestParty.AllowQuestStartItems", true);
        next.allowCrossFactionQuestStarters = sConfig.GetBoolDefault("QuestParty.AllowCrossFactionQuestStarters", false);
        next.excludedQuestItems             = ParseItemIdSet(sConfig.GetStringDefault("QuestParty.ExcludedQuestItems", ""));

        // Quest drop rates & multipliers
        next.dropRateWorld        = ClampFiniteFloat(sConfig.GetFloatDefault("QuestParty.DropRate.World", 1.0f), 0.0f, 100.0f, 1.0f);
        next.dropRateDungeon      = ClampFiniteFloat(sConfig.GetFloatDefault("QuestParty.DropRate.Dungeon", 1.0f), 0.0f, 100.0f, 1.0f);
        next.dropRateRaid         = ClampFiniteFloat(sConfig.GetFloatDefault("QuestParty.DropRate.Raid", 1.0f), 0.0f, 100.0f, 1.0f);
        next.forceQuestDrop       = sConfig.GetBoolDefault("QuestParty.ForceQuestDrop", false);
        next.forceQuestDropChance = ClampFiniteFloat(sConfig.GetFloatDefault("QuestParty.ForceQuestDropChance", 100.0f), 0.0f, 100.0f, 100.0f);
        next.gatheringAuraBonus   = sConfig.GetBoolDefault("QuestParty.GatheringAuraBonus", true);

        // Bad-luck protection (PRD)
        next.prdEnable            = sConfig.GetBoolDefault("QuestParty.PRD.Enable", true);
        next.prdUseDatabaseSwitch = sConfig.GetBoolDefault("QuestParty.PRD.UseDatabaseSwitch", true);
        next.prdResetOnLogout     = sConfig.GetBoolDefault("QuestParty.PRD.ResetOnLogout", true);
        next.prdPersistent        = sConfig.GetBoolDefault("QuestParty.PRD.Persistent", false);
        next.prdMaxFailedAttempts = ClampUInt32(sConfig.GetIntDefault("QuestParty.PRD.MaxFailedAttempts", 0), 0, std::numeric_limits<int32>::max());
        next.prdLogRolls          = sConfig.GetBoolDefault("QuestParty.PRD.LogRolls", false);

        return next;
    }

    class QuestPartyConfigWorldScript : public WorldScript
    {
    public:
        QuestPartyConfigWorldScript()
            : WorldScript("QuestPartyConfigWorldScript", { WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_AFTER_CONFIG_LOAD })
        {
        }

        void OnStartup() override
        {
            QuestPartyLoot::Config::Load();
            QuestPartyLoot::Templates::LoadAll();
            QuestPartyLoot::Prd::LoadFromDb(true);
            QuestPartyLoot::Prd::SetLogging(QuestPartyLoot::Config::GetCopy().prdLogRolls);
            QuestPartyLoot::Config::LogSummary();
        }

        void OnAfterConfigLoad(bool reload) override
        {
            if (!reload)
                return;

            QuestPartyLoot::Config::Load();
            QuestPartyLoot::Prd::LoadFromDb(true);
            QuestPartyLoot::Prd::SetLogging(QuestPartyLoot::Config::GetCopy().prdLogRolls);
            QuestPartyLoot::Config::LogSummary();
        }
    };
}

namespace QuestPartyLoot::Config
{
    void Load()
    {
        Settings next = ReadSettingsFromCoreConfig();

        std::lock_guard<std::mutex> guard(s_configMutex);
        s_settings = std::move(next);
    }

    void LogSummary()
    {
        Settings cfg = GetCopy();
        sLog.outString(
            ">> [mod-twow-quest-party-loot] enabled=%s (solo=%s, party=%s, raid=%s, bots=%s, go=%s), "
            "PRD=%s (active=%s, persistent=%s, maxFails=%u)",
            cfg.enabled ? "on" : "off",
            cfg.solo ? "on" : "off",
            cfg.party ? "on" : "off",
            cfg.raid ? "on" : "off",
            cfg.playerBots ? "on" : "off",
            cfg.gameObjects ? "on" : "off",
            cfg.prdEnable ? "on" : "off",
            Prd::IsEnabled() ? "on" : "off",
            cfg.prdPersistent ? "on" : "off",
            cfg.prdMaxFailedAttempts);
    }

    Settings GetCopy()
    {
        std::lock_guard<std::mutex> guard(s_configMutex);
        return s_settings;
    }

    bool IsItemExcluded(Settings const& cfg, uint32 itemId)
    {
        return cfg.excludedQuestItems.find(itemId) != cfg.excludedQuestItems.end();
    }

    bool IsBotPlayer(Player const* player)
    {
        if (!player)
            return false;

        return (player->GetSession() && player->GetSession()->IsHeadless()) ||
               sScriptMgr.IsBotManaged(const_cast<Player*>(player));
    }

    bool IsHeadlessSession(Player const* player)
    {
        return !player || !player->GetSession() || player->GetSession()->IsHeadless();
    }

    void AddConfigScripts()
    {
        new QuestPartyConfigWorldScript();
    }
}
