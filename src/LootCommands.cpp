/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-quest-party-loot
 */

#include "Chat/Chat.h"
#include "LootPrdMgr.h"
#include "LootTemplateCache.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "QuestPartyConfig.h"
#include "ScriptObjects.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    using namespace QuestPartyLoot;

    std::string ToLowerTrimmed(char const* raw)
    {
        std::string s = raw ? raw : "";
        std::transform(s.begin(), s.end(), s.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        size_t first = s.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return "";
        size_t last = s.find_last_not_of(" \t\r\n");
        return s.substr(first, last - first + 1);
    }

    std::vector<std::string> SplitTokens(char const* raw)
    {
        std::vector<std::string> tokens;
        std::istringstream iss(raw ? raw : "");
        std::string tok;
        while (iss >> tok)
            tokens.push_back(tok);
        return tokens;
    }

    bool ParseUInt32(std::string const& s, uint32& out)
    {
        if (s.empty())
            return false;
        char* end = nullptr;
        unsigned long val = std::strtoul(s.c_str(), &end, 10);
        if (!end || *end != '\0')
            return false;
        out = static_cast<uint32>(val);
        return true;
    }

    Player* GetCaller(ChatHandler* handler)
    {
        if (!handler)
            return nullptr;
        WorldSession* session = handler->GetSession();
        return session ? session->GetPlayer() : nullptr;
    }

    Player* ResolveTargetPlayer(ChatHandler* handler, std::string const* optionalName)
    {
        if (optionalName && !optionalName->empty())
            return ObjectAccessor::FindPlayerByName(optionalName->c_str());

        if (Player* caller = GetCaller(handler))
        {
            if (Player* selected = caller->GetSelectedPlayer())
                return selected;
            return caller;
        }
        return nullptr;
    }

    bool HandleLootLuckCommand(ChatHandler* handler, char* args)
    {
        if (!handler)
            return true;

        std::vector<std::string> const tokens = SplitTokens(args);
        Settings const cfg = QuestPartyLoot::Config::GetCopy();

        if (tokens.empty())
        {
            Prd::LoadFromDb(true);
            uint32 players = 0;
            uint32 items = 0;
            Prd::GetCounts(players, items);
            handler->PSendSysMessage(
                "LootLuck: PRD is %s, roll logging is %s. Tracking %u item count(s) across %u player(s).",
                Prd::IsEnabled() ? "on" : "off",
                Prd::IsLogging() ? "on" : "off",
                items, players);
            return true;
        }

        std::string const sub = ToLowerTrimmed(tokens[0].c_str());

        if (sub == "on" || sub == "off")
        {
            bool const enable = (sub == "on");
            Player* caller = GetCaller(handler);
            char const* changedBy = caller ? caller->GetName() : "console";
            bool const persisted = Prd::SetEnabled(enable, changedBy);
            uint32 players = 0;
            uint32 items = 0;
            Prd::GetCounts(players, items);
            handler->PSendSysMessage(
                "LootLuck: PRD set to %s (%s). Tracking %u item count(s) across %u player(s).",
                Prd::IsEnabled() ? "on" : "off",
                persisted ? "persisted to tw_char.loot_luck" : "in-memory only",
                items, players);
            return true;
        }

        if (sub == "log")
        {
            if (tokens.size() < 2)
            {
                handler->SendSysMessage("Syntax: .lootluck log <on|off>");
                return true;
            }
            std::string const state = ToLowerTrimmed(tokens[1].c_str());
            if (state != "on" && state != "off")
            {
                handler->SendSysMessage("Syntax: .lootluck log <on|off>");
                return true;
            }
            Prd::SetLogging(state == "on");
            handler->PSendSysMessage("LootLuck: roll logging is now %s.", Prd::IsLogging() ? "on" : "off");
            return true;
        }

        if (sub == "stats")
        {
            uint32 players = 0;
            uint32 items = 0;
            Prd::GetCounts(players, items);
            handler->PSendSysMessage(
                "LootLuck Stats: PRD=%s | DbSwitch=%s | ResetOnLogout=%s | PersistentDB=%s | MaxFails=%u | Log=%s | Players=%u | Items=%u",
                Prd::IsEnabled() ? "on" : "off",
                cfg.prdUseDatabaseSwitch ? "on" : "off",
                cfg.prdResetOnLogout ? "on" : "off",
                cfg.prdPersistent ? "on" : "off",
                cfg.prdMaxFailedAttempts,
                Prd::IsLogging() ? "on" : "off",
                players, items);
            return true;
        }

        if (sub == "missed")
        {
            uint32 itemId = 0;
            Player* target = nullptr;
            if (tokens.size() == 2 && ParseUInt32(tokens[1], itemId))
            {
                target = ResolveTargetPlayer(handler, nullptr);
            }
            else if (tokens.size() >= 3 && ParseUInt32(tokens[2], itemId))
            {
                target = ResolveTargetPlayer(handler, &tokens[1]);
            }
            else
            {
                handler->SendSysMessage("Syntax: .lootluck missed [playerName] <itemId>");
                return true;
            }

            if (!target)
            {
                handler->SendSysMessage("LootLuck: target player not found. From console, specify <playerName> <itemId>.");
                return true;
            }

            uint32 const guidLow = target->GetGUIDLow();
            float const missed = Prd::GetMissed(guidLow, itemId);
            uint32 const fails = Prd::GetFailCount(guidLow, itemId);
            handler->PSendSysMessage(
                "LootLuck: %s (GUID %u) item %u -> missed=%.2f%%, failCount=%u.",
                target->GetName(), guidLow, itemId, missed, fails);
            return true;
        }

        if (sub == "reset")
        {
            std::string const* nameArg = (tokens.size() >= 2) ? &tokens[1] : nullptr;
            Player* target = ResolveTargetPlayer(handler, nameArg);
            if (!target)
            {
                handler->SendSysMessage("LootLuck: target player not found. Syntax: .lootluck reset [playerName]");
                return true;
            }

            uint32 const guidLow = target->GetGUIDLow();
            Prd::ResetPlayer(guidLow, true);
            handler->PSendSysMessage("LootLuck: reset PRD counters for %s (GUID %u).", target->GetName(), guidLow);
            return true;
        }

        handler->SendSysMessage("Syntax: .lootluck [on | off | log on | log off | stats | missed [playerName] <itemId> | reset [playerName]]");
        return true;
    }

    bool HandleQplCommand(ChatHandler* handler, char* args)
    {
        if (!handler)
            return true;

        std::string const sub = ToLowerTrimmed(args);
        if (sub.empty() || sub == "status")
        {
            Settings const cfg = QuestPartyLoot::Config::GetCopy();
            uint32 players = 0;
            uint32 items = 0;
            Prd::GetCounts(players, items);
            std::shared_ptr<CacheSnapshot const> snap = Templates::GetSnapshot();
            uint32 const cCount = snap ? static_cast<uint32>(snap->creature.size()) : 0u;
            uint32 const gCount = snap ? static_cast<uint32>(snap->gameobject.size()) : 0u;
            uint32 const rCount = snap ? static_cast<uint32>(snap->reference.size()) : 0u;

            handler->PSendSysMessage(
                "QPL Status: Enable=%u | Solo=%u Party=%u Raid=%u Bots=%u GO=%u | PRD=%s (%u players, %u items) | Templates(C=%u, GO=%u, Ref=%u)",
                cfg.enabled ? 1u : 0u,
                cfg.solo ? 1u : 0u,
                cfg.party ? 1u : 0u,
                cfg.raid ? 1u : 0u,
                cfg.playerBots ? 1u : 0u,
                cfg.gameObjects ? 1u : 0u,
                Prd::IsEnabled() ? "on" : "off",
                players, items,
                cCount, gCount, rCount);
            return true;
        }

        if (sub == "reload")
        {
            QuestPartyLoot::Config::Load();
            Templates::LoadAll();
            Prd::LoadFromDb(true);
            Settings const cfg = QuestPartyLoot::Config::GetCopy();
            Prd::SetLogging(cfg.prdLogRolls);

            std::shared_ptr<CacheSnapshot const> snap = Templates::GetSnapshot();
            uint32 const cCount = snap ? static_cast<uint32>(snap->creature.size()) : 0u;
            uint32 const gCount = snap ? static_cast<uint32>(snap->gameobject.size()) : 0u;
            uint32 const rCount = snap ? static_cast<uint32>(snap->reference.size()) : 0u;

            handler->PSendSysMessage(
                "QPL Reloaded: PRD=%s | Templates(C=%u, GO=%u, Ref=%u)",
                Prd::IsEnabled() ? "on" : "off",
                cCount, gCount, rCount);
            return true;
        }

        handler->SendSysMessage("Syntax: .qpl [status | reload]");
        return true;
    }

    class QuestPartyLootCommandScript final : public CommandScript
    {
    public:
        QuestPartyLootCommandScript()
            : CommandScript("QuestPartyLootCommandScript")
        {
        }

        std::vector<ChatCommand> GetCommands() const override
        {
            static ChatCommand commandTable[] =
            {
                { "lootluck", SEC_DEVELOPER, true, nullptr, "Syntax: .lootluck [on | off | log on | log off | stats | missed [playerName] <itemId> | reset [playerName]]", nullptr, 0, "", 0, &HandleLootLuckCommand },
                { "qpl",      SEC_DEVELOPER, true, nullptr, "Syntax: .qpl [status | reload]",                                                                                  nullptr, 0, "", 0, &HandleQplCommand },
            };

            return { commandTable[0], commandTable[1] };
        }
    };
} // namespace

void AddQuestPartyLootCommandScripts()
{
    new QuestPartyLootCommandScript();
}
