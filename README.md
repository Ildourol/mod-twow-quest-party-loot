# Quest Party Loot

![Fantasy adventurers and equipment around a campfire](readme-cover.png)

Shares eligible quest drops with nearby party members who still need them. Optional direct-drop boosts and personal loot are disabled by default. Items at or above the group loot threshold continue to follow the applicable group loot rules.

## Install

1. Place this repository at `modules/mod-twow-quest-party-loot` in your `tortoise-wow` source tree. Select static linkage with `-DMODULE_MOD_TWOW_QUEST_PARTY_LOOT=static` in your normal server build.
2. Install [the configuration template](conf/mod-twow-quest-party-loot.conf.dist) as `modules/mod-twow-quest-party-loot.conf` beside your active world server configuration. Review its defaults before startup.
3. Back up the affected database. Apply the relevant [SQL files](data/sql) in filename order to the World database if you manage module SQL manually. If you use the core module updater, include this module and verify the migrations in the startup log.
4. Deploy the rebuilt world server and start it after completing the database and configuration setup.

## Use

Use `.qcatchup` (or `.qc`) with a selected player and `.qsync` to preview synchronization within the same map instance. Live sync and reward grants depend on permissions and the template settings.

Based on Quest Loot Party by pangolp and AzerothCore contributors, and Quest Catchup by Jellypowered and AzerothCore contributors. See [AGPL terms](LICENSE) and the [Quest Catchup MIT notice](LICENSE-QuestCatchup).
