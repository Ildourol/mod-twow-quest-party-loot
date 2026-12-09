-- ============================================================================
--  mod-twow-quest-party-loot: Character Database Tables (tw_char)
-- ============================================================================

CREATE TABLE IF NOT EXISTS `loot_luck` (
  `id`         TINYINT UNSIGNED NOT NULL,
  `prd`        TINYINT UNSIGNED NOT NULL DEFAULT 1,
  `changed_at` DATETIME NULL,
  `changed_by` VARCHAR(32) NOT NULL DEFAULT '',
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

INSERT IGNORE INTO `loot_luck` (`id`, `prd`) VALUES (1, 1);

CREATE TABLE IF NOT EXISTS `quest_loot_prd` (
  `guid`          INT UNSIGNED NOT NULL,
  `item_id`       INT UNSIGNED NOT NULL,
  `missed_chance` FLOAT NOT NULL DEFAULT 0,
  `fail_count`    INT UNSIGNED NOT NULL DEFAULT 0,
  `updated_at`    TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (`guid`, `item_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
