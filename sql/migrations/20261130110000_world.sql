DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261130110000');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261130110000');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: Heroes
-- --------------------------------------------------------------------------------------------------
-- Every new character is a Hero: a warrior underneath, with no warrior spells
-- of its own (two random starting cards instead) and no stance, so its first
-- action bar is the plain one.

DELETE FROM `playercreateinfo_spell` WHERE `class` = 1 AND `spell` IN (78, 2457);   -- Heroic Strike, Battle Stance
DELETE FROM `playercreateinfo_action` WHERE `class` = 1 AND `type` = 0 AND `action` = 78;
UPDATE `playercreateinfo_action` SET `button` = `button` - 72 WHERE `class` = 1 AND `button` BETWEEN 72 AND 83;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
