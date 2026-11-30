DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261130120000');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261130120000');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: card shrines and world bosses
-- --------------------------------------------------------------------------------------------------

-- ---- Card Shrines: one beside every flight master; each deals a character one card, once ----
DELETE FROM `gameobject_template` WHERE `entry` = 990100;
INSERT INTO `gameobject_template` (`entry`, `patch`, `type`, `displayId`, `name`, `icon`, `faction`, `flags`, `size`,
    `data0`, `data1`, `data2`, `data3`, `data4`, `data5`, `data6`, `data7`, `data8`, `data9`, `data10`, `data11`, `data12`,
    `data13`, `data14`, `data15`, `data16`, `data17`, `data18`, `data19`, `data20`, `data21`, `data22`, `data23`,
    `mingold`, `maxgold`, `script_name`)
VALUES (990100, 0, 10, 1027, 'Card Shrine', '', 0, 0, 1.3,
    0, 0, 0, 3000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, '');

DELETE FROM `gameobject` WHERE `id` = 990100;
SET @n := 0;
INSERT INTO `gameobject` (`guid`, `id`, `map`, `position_x`, `position_y`, `position_z`, `orientation`,
    `rotation0`, `rotation1`, `rotation2`, `rotation3`, `spawntimesecsmin`, `spawntimesecsmax`, `animprogress`, `state`,
    `spawn_flags`, `visibility_mod`, `patch_min`, `patch_max`)
SELECT 4000000 + (@n := @n + 1), 990100, f.`map`,
       f.`position_x` + 6 * COS(f.`orientation` + 1.4), f.`position_y` + 6 * SIN(f.`orientation` + 1.4), f.`position_z`,
       f.`orientation`, 0, 0, SIN(f.`orientation` / 2), COS(f.`orientation` / 2), 30, 30, 100, 1, 0, 0, 0, 10
FROM (
    SELECT c.`guid`, c.`map`, c.`position_x`, c.`position_y`, c.`position_z`, c.`orientation`
    FROM `creature` c
    JOIN (SELECT `entry`, MAX(`npc_flags`) `flags` FROM `creature_template` GROUP BY `entry`) t ON t.`entry` = c.`id`
    WHERE (t.`flags` & 8) AND c.`map` IN (0, 1)
    GROUP BY c.`id`
    ORDER BY c.`guid`
) f;

-- ---- Wild Card Champions: world bosses at six levels (a Doomguard's look) ----
DROP TEMPORARY TABLE IF EXISTS `wc_creature`;
CREATE TEMPORARY TABLE `wc_creature` AS SELECT * FROM `creature_template` WHERE `entry` = 11859 ORDER BY `patch` DESC LIMIT 1;
UPDATE `wc_creature` SET `patch` = 0, `name` = 'Wild Card Champion', `subname` = 'World Boss', `rank` = 1,
    `health_multiplier` = 14, `damage_multiplier` = 2.2, `armor_multiplier` = 1.2, `faction` = 14,
    `loot_id` = 0, `pickpocket_loot_id` = 0, `skinning_loot_id` = 0, `spell_list_id` = 0, `script_name` = '', `ai_name` = '',
    `display_scale1` = 1.4, `xp_multiplier` = 4, `gossip_menu_id` = 0, `npc_flags` = 0, `movement_type` = 0;
DELETE FROM `creature_template` WHERE `entry` BETWEEN 990010 AND 990015;
UPDATE `wc_creature` SET `entry` = 990010, `level_min` = 12, `level_max` = 12, `gold_min` = 3000, `gold_max` = 6000;
INSERT INTO `creature_template` SELECT * FROM `wc_creature`;
UPDATE `wc_creature` SET `entry` = 990011, `level_min` = 22, `level_max` = 22, `gold_min` = 10000, `gold_max` = 20000;
INSERT INTO `creature_template` SELECT * FROM `wc_creature`;
UPDATE `wc_creature` SET `entry` = 990012, `level_min` = 32, `level_max` = 32, `gold_min` = 25000, `gold_max` = 50000;
INSERT INTO `creature_template` SELECT * FROM `wc_creature`;
UPDATE `wc_creature` SET `entry` = 990013, `level_min` = 42, `level_max` = 42, `gold_min` = 50000, `gold_max` = 100000;
INSERT INTO `creature_template` SELECT * FROM `wc_creature`;
UPDATE `wc_creature` SET `entry` = 990014, `level_min` = 52, `level_max` = 52, `gold_min` = 80000, `gold_max` = 160000;
INSERT INTO `creature_template` SELECT * FROM `wc_creature`;
UPDATE `wc_creature` SET `entry` = 990015, `level_min` = 60, `level_max` = 60, `gold_min` = 120000, `gold_max` = 240000;
INSERT INTO `creature_template` SELECT * FROM `wc_creature`;
DROP TEMPORARY TABLE IF EXISTS `wc_creature`;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
