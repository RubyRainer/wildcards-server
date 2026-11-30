DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261130100001');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261130100001');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: talent and ultimate picks, Card Reader respecs
-- --------------------------------------------------------------------------------------------------
-- Every level from 10 deals a talent offer and levels 20, 40 and 60 an
-- ultimate offer; characters already past those levels get those picks now.

ALTER TABLE `character_wildcards_state`
    ADD COLUMN IF NOT EXISTS `talent_picks` smallint(5) unsigned NOT NULL DEFAULT 0 AFTER `stat_picks`,
    ADD COLUMN IF NOT EXISTS `ultimate_picks` smallint(5) unsigned NOT NULL DEFAULT 0 AFTER `talent_picks`,
    ADD COLUMN IF NOT EXISTS `respecs` smallint(5) unsigned NOT NULL DEFAULT 0 COMMENT 'Cards unlearned at a Card Reader (the price rises)' AFTER `bonus_picks`;

UPDATE `character_wildcards_state` s JOIN `characters` c ON c.`guid` = s.`guid`
SET s.`talent_picks` = GREATEST(CAST(c.`level` AS SIGNED) - 9, 0),
    s.`ultimate_picks` = (c.`level` >= 20) + (c.`level` >= 40) + (c.`level` >= 60);

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
