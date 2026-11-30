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
-- Wild Cards of Azeroth: Wild Card gear and Wild Card Packs
-- --------------------------------------------------------------------------------------------------
-- Twelve pieces of gear whose stats grow with the wearer: the server puts
-- "+N Stamina"-style enchantments on them for the player's level and raises
-- them every level (WildCards.cpp, Wild Card gear). They come in Wild Card
-- Packs, which creatures drop now and then and Champions give out.

DROP TEMPORARY TABLE IF EXISTS `wc_item`;
CREATE TEMPORARY TABLE `wc_item` AS SELECT * FROM `item_template` WHERE `entry` = 0 LIMIT 0;

-- One piece per slot, each looking like the first epic of its kind.
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `subclass` = 4 AND `inventory_type` = 1) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990200, `name` = 'Wild Card Helm', `armor` = 70 WHERE `entry` <> 990200 AND `inventory_type` = 1;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `subclass` = 4 AND `inventory_type` = 3) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990201, `name` = 'Wild Card Pauldrons', `armor` = 60 WHERE `entry` <> 990201 AND `inventory_type` = 3;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `subclass` = 4 AND `inventory_type` = 5) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990202, `name` = 'Wild Card Breastplate', `armor` = 90 WHERE `entry` <> 990202 AND `inventory_type` = 5;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `subclass` = 4 AND `inventory_type` = 10) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990203, `name` = 'Wild Card Gauntlets', `armor` = 50 WHERE `entry` <> 990203 AND `inventory_type` = 10;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `subclass` = 4 AND `inventory_type` = 6) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990204, `name` = 'Wild Card Girdle', `armor` = 45 WHERE `entry` <> 990204 AND `inventory_type` = 6;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `subclass` = 4 AND `inventory_type` = 7) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990205, `name` = 'Wild Card Legplates', `armor` = 80 WHERE `entry` <> 990205 AND `inventory_type` = 7;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `subclass` = 4 AND `inventory_type` = 8) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990206, `name` = 'Wild Card Sabatons', `armor` = 55 WHERE `entry` <> 990206 AND `inventory_type` = 8;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `subclass` = 4 AND `inventory_type` = 9) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990207, `name` = 'Wild Card Bracers', `armor` = 40 WHERE `entry` <> 990207 AND `inventory_type` = 9;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `inventory_type` = 16) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990208, `name` = 'Wild Card Cloak', `armor` = 25 WHERE `entry` <> 990208 AND `inventory_type` = 16;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `inventory_type` = 2) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990209, `name` = 'Wild Card Pendant', `armor` = 0 WHERE `entry` <> 990209 AND `inventory_type` = 2;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `inventory_type` = 11) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990210, `name` = 'Wild Card Signet', `armor` = 0 WHERE `entry` <> 990210 AND `inventory_type` = 11;
INSERT INTO `wc_item` SELECT i.* FROM `item_template` i WHERE i.`entry` = (SELECT MIN(`entry`) FROM `item_template` WHERE `quality` = 4 AND `class` = 4 AND `inventory_type` = 12) ORDER BY i.`patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990211, `name` = 'Wild Card Talisman', `armor` = 0 WHERE `entry` <> 990211 AND `inventory_type` = 12;

-- Grown-with-you gear: no stats of its own (the server's enchantments are
-- them), no requirements, no wear, bound when picked up.
UPDATE `wc_item` SET `patch` = 0, `description` = 'Wild Card gear: its stats grow every level.', `quality` = 4,
    `flags` = 0, `buy_count` = 1, `buy_price` = 0, `sell_price` = 0, `allowable_class` = -1, `allowable_race` = -1,
    `item_level` = 1, `required_level` = 1, `required_skill` = 0, `required_skill_rank` = 0, `required_spell` = 0,
    `required_honor_rank` = 0, `required_city_rank` = 0, `required_reputation_faction` = 0, `required_reputation_rank` = 0,
    `max_count` = 1, `stackable` = 1,
    `stat_type1` = 0, `stat_value1` = 0, `stat_type2` = 0, `stat_value2` = 0, `stat_type3` = 0, `stat_value3` = 0,
    `stat_type4` = 0, `stat_value4` = 0, `stat_type5` = 0, `stat_value5` = 0, `stat_type6` = 0, `stat_value6` = 0,
    `stat_type7` = 0, `stat_value7` = 0, `stat_type8` = 0, `stat_value8` = 0, `stat_type9` = 0, `stat_value9` = 0,
    `stat_type10` = 0, `stat_value10` = 0, `block` = 0,
    `holy_res` = 0, `fire_res` = 0, `nature_res` = 0, `frost_res` = 0, `shadow_res` = 0, `arcane_res` = 0,
    `spellid_1` = 0, `spellid_2` = 0, `spellid_3` = 0, `spellid_4` = 0, `spellid_5` = 0,
    `bonding` = 1, `start_quest` = 0, `lock_id` = 0, `random_property` = 0, `set_id` = 0, `max_durability` = 0,
    `area_bound` = 0, `map_bound` = 0, `duration` = 0, `disenchant_id` = 0, `extra_flags` = 0, `other_team_entry` = 0;

DELETE FROM `item_template` WHERE `entry` BETWEEN 990200 AND 990211;
INSERT INTO `item_template` SELECT * FROM `wc_item`;

-- The Wild Card Pack: right-click to open, one piece inside.
DELETE FROM `wc_item`;
INSERT INTO `wc_item` SELECT * FROM `item_template` WHERE `entry` = 4632 ORDER BY `patch` DESC LIMIT 1;
UPDATE `wc_item` SET `entry` = 990300, `patch` = 0, `name` = 'Wild Card Pack', `description` = 'Right-click to open: a piece of Wild Card gear that grows with you.',
    `display_id` = 31755, `quality` = 4, `flags` = 4, `lock_id` = 0, `buy_price` = 0, `sell_price` = 0, `max_count` = 0, `stackable` = 20,
    `required_level` = 0, `item_level` = 1, `bonding` = 0, `min_money_loot` = 0, `max_money_loot` = 0;
DELETE FROM `item_template` WHERE `entry` = 990300;
INSERT INTO `item_template` SELECT * FROM `wc_item`;
DROP TEMPORARY TABLE IF EXISTS `wc_item`;

DELETE FROM `item_loot_template` WHERE `entry` = 990300;
INSERT INTO `item_loot_template` (`entry`, `item`, `ChanceOrQuestChance`, `groupid`, `mincountOrRef`, `maxcount`, `condition_id`, `patch_min`, `patch_max`)
SELECT 990300, `entry`, 0, 1, 1, 1, 0, 0, 10 FROM `item_template` WHERE `entry` BETWEEN 990200 AND 990211;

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
