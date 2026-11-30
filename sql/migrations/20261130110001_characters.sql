DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261130110001');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261130110001');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: every character becomes a Hero
-- --------------------------------------------------------------------------------------------------
-- No more classes. Characters made before keep their level, gear and cards;
-- at their next login the server unlearns the class spells they didn't get
-- from cards and turns each into an ability pick (WildCards::ConvertToHero).

CREATE TABLE IF NOT EXISTS `character_wildcards_hero` (
  `guid` int(10) unsigned NOT NULL COMMENT 'Character to turn into a Hero at its next login',
  `old_class` tinyint(3) unsigned NOT NULL DEFAULT 0 COMMENT 'Its class before: its starting spells become picks',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 COLLATE=utf8mb3_general_ci;

INSERT IGNORE INTO `character_wildcards_hero` (`guid`, `old_class`) SELECT `guid`, `class` FROM `characters`;
UPDATE `characters` SET `class` = 1 WHERE `class` <> 1;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
