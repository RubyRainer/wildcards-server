DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261129200001');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261129200001');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: what each character has picked
-- --------------------------------------------------------------------------------------------------

-- Ability cards a character owns and the rank it reached.
CREATE TABLE IF NOT EXISTS `character_wildcards` (
  `guid` int unsigned NOT NULL,
  `card_id` int unsigned NOT NULL,
  `spell_id` mediumint unsigned NOT NULL COMMENT 'Rank the card has taught',
  `picks` tinyint unsigned NOT NULL DEFAULT 1 COMMENT 'Times picked (first pick plus rank-ups)',
  PRIMARY KEY (`guid`, `card_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 COLLATE=utf8mb3_general_ci;

-- Stat card bonuses, summed per stat (percent, can be negative from cursed cards).
CREATE TABLE IF NOT EXISTS `character_wildcards_stats` (
  `guid` int unsigned NOT NULL,
  `stat_id` tinyint unsigned NOT NULL,
  `total` float NOT NULL DEFAULT 0,
  `cards` smallint unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`, `stat_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 COLLATE=utf8mb3_general_ci;

-- Cards a character banished: never dealt to them again.
CREATE TABLE IF NOT EXISTS `character_wildcards_banished` (
  `guid` int unsigned NOT NULL,
  `card_id` int unsigned NOT NULL,
  PRIMARY KEY (`guid`, `card_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 COLLATE=utf8mb3_general_ci;

-- Picks waiting, rerolls and banishes left, the post-60 XP bank, and the
-- offer on the table (kept so relogging can't re-deal it).
CREATE TABLE IF NOT EXISTS `character_wildcards_state` (
  `guid` int unsigned NOT NULL,
  `ability_picks` smallint unsigned NOT NULL DEFAULT 0,
  `stat_picks` smallint unsigned NOT NULL DEFAULT 0,
  `rerolls` smallint unsigned NOT NULL DEFAULT 0,
  `banishes` smallint unsigned NOT NULL DEFAULT 0,
  `xp_bank` int unsigned NOT NULL DEFAULT 0,
  `bonus_picks` int unsigned NOT NULL DEFAULT 0 COMMENT 'Bonus picks earned past the level cap',
  `offer_kind` tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 none, 1 ability, 2 stat',
  `offer` varchar(1000) NOT NULL DEFAULT '',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 COLLATE=utf8mb3_general_ci;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
