# Quest Party Loot

Minimal, non-intrusive Turtle WoW (`tortoise-wow`) module providing ComfyCraft-style independent per-player quest loot and weighted Pseudo-Random Distribution (PRD) bad-luck protection for solo players, small parties, and TortoiseBots.

## Features

- **Independent Per-Player Quest Loot**: Every eligible solo player, party member, or TortoiseBot rolls independently for quest items they need and receives their own `lootOwner` + `freeforall` personal copy on the corpse or GameObject, bypassing round-robin blocking so everyone can loot simultaneously.
- **Weighted PRD Bad-Luck Protection**: Uses ComfyCraft's weighted PRD curve (`count += base`, `PrdStep(base) * (count / base + 1.0f)`) with optional hard pity cap (`QuestParty.PRD.MaxFailedAttempts`) and optional `tw_char.quest_loot_prd` persistence across logouts.
- **Grouped & Dual-Item Handling**: Extracts `needs_quest` entries out of grouped shared rolls so quest items roll independently without stealing probability from sibling drops, and preserves normal drops for non-needing party members on dual-use items.
- **GameObject Multi-Looting**: Pre-populates personal quest entries on quest chests so multiple party members can loot their own copies.
- **Quest-Starter & Drop-Rate Support**: Optional independent rolls for quest-starting items (`StartQuest != 0`), configurable World/Dungeon/Raid multipliers, forced drop mode, and gathering aura bonuses.

## Installation

1. Place this module at `modules/mod-twow-quest-party-loot` in your `tortoise-wow` source tree and configure your build with `-DMODULE_MOD_TWOW_QUEST_PARTY_LOOT=static`.
2. Copy [the configuration template](conf/mod-twow-quest-party-loot.conf.dist) to `modules/mod-twow-quest-party-loot.conf` next to your world server configuration and review the settings before startup.
3. Back up your character database (`tw_char`), then apply `data/sql/character/20261128_01_quest_party_loot_tables.sql` (only required if using the DB `loot_luck` switch or persistent PRD).
4. Build and start your world server.

## Commands (`SEC_DEVELOPER`, console-safe)

- `.lootluck` — Reload `tw_char.loot_luck` and display PRD status and tracked counts.
- `.lootluck on | off` — Toggle PRD bad-luck protection at runtime (persists to `tw_char.loot_luck` when present).
- `.lootluck log on | off` — Toggle per-roll quest loot diagnostics in the server log.
- `.lootluck stats` — Display active PRD configuration and tracked player/item counts.
- `.lootluck missed [playerName] <itemId>` — Inspect a player's accumulated missed chance and fail count for an item.
- `.lootluck reset [playerName]` — Reset a player's PRD counters in memory and in `tw_char.quest_loot_prd`.
- `.qpl status` — Show module status, PRD counts, and cached template counts.
- `.qpl reload` — Reload module configuration, loot template caches, and PRD settings.

## TortoiseBots Note

- For TortoiseBots to physically walk up and loot their own personal quest items from corpses, keep `AiPlayerbot.SyncQuestWithPlayer = 0` in `aiplayerbot.conf` (when `SyncQuestWithPlayer = 1`, bots skip looting quest items because quests are auto-completed for them).

## Credits & Licenses

- ComfyCraft (`LootLuck` and per-player quest drop mechanics)
- See [LICENSE](LICENSE) (AGPL-3.0).

## Database Setup (VMaNGOS)

`Database.AutoUpdate.Enabled = 1` in `mangosd.conf` does **not** auto-import this module's SQL files. Import `data/sql/character/*.sql` into your `characters` database manually before starting `mangosd`.
