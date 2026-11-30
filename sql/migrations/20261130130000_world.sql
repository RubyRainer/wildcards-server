DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261130130000');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261130130000');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: Wild Card Packs
-- --------------------------------------------------------------------------------------------------
-- A pack holds two or three random pieces of the game's own gear for the
-- level of whoever opens it (filled by the server when it is opened,
-- WildCards::FillPackLoot). Creatures drop one now and then, Champions and
-- Card Guardians hand them out.

DROP TEMPORARY TABLE IF EXISTS `wc_item`;
CREATE TEMPORARY TABLE `wc_item` AS SELECT * FROM `item_template` WHERE `entry` = 4632 ORDER BY `patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990300, `patch` = 0, `name` = 'Wild Card Pack',
    `description` = 'Right-click to open: two or three pieces of gear for your level.',
    `display_id` = 31755, `quality` = 4, `flags` = 4, `lock_id` = 0, `buy_price` = 0, `sell_price` = 0, `max_count` = 0, `stackable` = 20,
    `required_level` = 0, `item_level` = 1, `bonding` = 0, `min_money_loot` = 0, `max_money_loot` = 0;
DELETE FROM `item_template` WHERE `entry` = 990300;
INSERT INTO `item_template` SELECT * FROM `wc_item`;
DROP TEMPORARY TABLE IF EXISTS `wc_item`;

-- Now and then a creature (level 5 and up) drops one: 1 in 300.
DELETE FROM `creature_loot_template` WHERE `item` = 990300;
INSERT IGNORE INTO `creature_loot_template` (`entry`, `item`, `ChanceOrQuestChance`, `groupid`, `mincountOrRef`, `maxcount`, `condition_id`, `patch_min`, `patch_max`)
SELECT DISTINCT `loot_id`, 990300, 0.33, 0, 1, 1, 0, 0, 10 FROM `creature_template` WHERE `loot_id` > 0 AND `level_min` >= 5;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
