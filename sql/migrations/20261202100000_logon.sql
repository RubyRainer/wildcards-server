DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261202100000');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261202100000');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth 0.4: which GM Menu tabs each co-host may use
-- --------------------------------------------------------------------------------------------------
-- The lobby agent writes a row when the host makes someone a co-host (in the
-- game's lobby window or on the server's admin page); tabs is a comma list of
-- players, teleport, items, cards, world, advanced. mangosd checks it for
-- every GM command a co-host runs (WildCards::CoHostMayUse). No row: every tab.

CREATE TABLE IF NOT EXISTS `wildcards_cohost` (
    `id` int(10) unsigned NOT NULL COMMENT 'account id',
    `tabs` varchar(120) NOT NULL DEFAULT '',
    PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb3 COMMENT='Wild Cards: GM Menu tabs a co-host may use';

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
