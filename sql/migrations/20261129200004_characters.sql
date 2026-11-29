DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261129200004');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261129200004');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: the host's settings for this world
-- --------------------------------------------------------------------------------------------------
-- Set in game with `.wc set <name> <value>` (the GM menu's World tab); they
-- override mangosd.conf at every start: xprate, cards, statevery, curse, friendly.

CREATE TABLE IF NOT EXISTS `wildcards_settings` (
  `name` varchar(32) NOT NULL,
  `value` varchar(64) NOT NULL DEFAULT '',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 COLLATE=utf8mb3_general_ci;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
