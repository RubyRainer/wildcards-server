DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261130120001');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261130120001');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: the card shrines each character has drawn from
-- --------------------------------------------------------------------------------------------------

CREATE TABLE IF NOT EXISTS `character_wildcards_shrines` (
  `guid` int(10) unsigned NOT NULL,
  `shrine` int(10) unsigned NOT NULL COMMENT 'gameobject guid of the Card Shrine',
  PRIMARY KEY (`guid`, `shrine`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 COLLATE=utf8mb3_general_ci;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
