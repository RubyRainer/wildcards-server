DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261201100002');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261201100002');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: Card Vendors and Sealed Card Packs
-- --------------------------------------------------------------------------------------------------
-- A Card Vendor stands beside every Card Reader. It sells Common, Rare and
-- Epic Sealed Card Packs (the addon's Card Vendor panel; prices grow with the
-- buyer's level, WildCards::PackPrice). A pack can be traded and mailed;
-- opening it deals four ability cards, at least one of its rarity
-- (WildCards::OpenCardPack).

-- ---- The packs ----
DROP TEMPORARY TABLE IF EXISTS `wc_item`;
CREATE TEMPORARY TABLE `wc_item` AS SELECT * FROM `item_template` WHERE `entry` = 4632 ORDER BY `patch` DESC LIMIT 1;
UPDATE `wc_item` SET `patch` = 0, `flags` = 4, `lock_id` = 0, `buy_price` = 0, `sell_price` = 0, `max_count` = 0, `stackable` = 20,
    `required_level` = 0, `item_level` = 1, `bonding` = 0, `min_money_loot` = 0, `max_money_loot` = 0;
DELETE FROM `item_template` WHERE `entry` BETWEEN 990310 AND 990312;

UPDATE `wc_item` SET `entry` = 990310, `name` = 'Common Sealed Card Pack', `display_id` = 31756, `quality` = 1,
    `description` = 'Right-click to open: deals you four ability cards. Can be traded and mailed.';
INSERT INTO `item_template` SELECT * FROM `wc_item`;
UPDATE `wc_item` SET `entry` = 990311, `name` = 'Rare Sealed Card Pack', `display_id` = 31767, `quality` = 3,
    `description` = 'Right-click to open: deals you four ability cards, at least one of them Rare. Can be traded and mailed.';
INSERT INTO `item_template` SELECT * FROM `wc_item`;
UPDATE `wc_item` SET `entry` = 990312, `name` = 'Epic Sealed Card Pack', `display_id` = 31760, `quality` = 4,
    `description` = 'Right-click to open: deals you four ability cards, at least one of them Epic. Can be traded and mailed.';
INSERT INTO `item_template` SELECT * FROM `wc_item`;
DROP TEMPORARY TABLE IF EXISTS `wc_item`;

-- ---- The Card Vendor (a Darkmoon Faire card dealer's look) ----
DROP TEMPORARY TABLE IF EXISTS `wc_creature`;
CREATE TEMPORARY TABLE `wc_creature` AS SELECT * FROM `creature_template` WHERE `entry` = 14847 ORDER BY `patch` DESC LIMIT 1;
UPDATE `wc_creature` SET `entry` = 990002, `patch` = 0, `name` = 'Card Vendor', `subname` = 'Sealed Card Packs', `faction` = 35,
    `npc_flags` = 1, `gossip_menu_id` = 0, `level_min` = 60, `level_max` = 60, `script_name` = '', `ai_name` = '',
    `movement_type` = 0, `loot_id` = 0, `gold_min` = 0, `gold_max` = 0, `vendor_id` = 0, `trainer_id` = 0;
DELETE FROM `creature_template` WHERE `entry` = 990002;
INSERT INTO `creature_template` SELECT * FROM `wc_creature`;
DROP TEMPORARY TABLE IF EXISTS `wc_creature`;

-- Beside each Card Reader, a few steps to its right.
DELETE FROM `creature` WHERE `guid` BETWEEN 990011 AND 990016;
INSERT INTO `creature` (`guid`, `id`, `map`, `position_x`, `position_y`, `position_z`, `orientation`, `spawntimesecsmin`, `spawntimesecsmax`, `wander_distance`, `health_percent`, `mana_percent`, `movement_type`, `spawn_flags`, `visibility_mod`, `patch_min`, `patch_max`)
SELECT r.`guid` + 10, 990002, r.`map`, r.`position_x` + 3 * COS(r.`orientation` - PI() / 2), r.`position_y` + 3 * SIN(r.`orientation` - PI() / 2), r.`position_z`,
       r.`orientation`, 300, 300, 0, 100, 100, 0, 0, 0, 0, 10
FROM `creature` r WHERE r.`guid` BETWEEN 990001 AND 990006;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
