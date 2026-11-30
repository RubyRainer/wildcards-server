DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261130140000');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261130140000');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: packs hold the game's own gear
-- --------------------------------------------------------------------------------------------------
-- An early build put a set of "Wild Card" gear in the packs; packs now hold
-- random gear for the opener's level instead, so that set goes.

DELETE FROM `item_template` WHERE `entry` BETWEEN 990200 AND 990211;
DELETE FROM `item_loot_template` WHERE `entry` = 990300;
UPDATE `item_template` SET `description` = 'Right-click to open: two or three pieces of gear for your level.' WHERE `entry` = 990300;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
