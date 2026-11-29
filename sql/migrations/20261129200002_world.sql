DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261129200002');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261129200002');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: class trainers whose whole list was class abilities
-- --------------------------------------------------------------------------------------------------
-- 20261129200000 took class abilities off the trainers. Some trainer lists
-- (mage, priest, warlock...) held nothing else and are now empty; point their
-- trainers at no list so the world server doesn't warn about every one.

UPDATE `creature_template` c
LEFT JOIN (SELECT DISTINCT `entry` FROM `npc_trainer_template`) t ON t.`entry` = c.`trainer_id`
SET c.`trainer_id` = 0
WHERE c.`trainer_type` = 0 AND c.`trainer_class` > 0 AND c.`trainer_id` > 0 AND t.`entry` IS NULL;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
