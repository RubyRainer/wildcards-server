DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261130100000');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261130100000');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: card rarities, racial cards, the Card Reader and the stat card auras
-- --------------------------------------------------------------------------------------------------

-- ---- Rarity: the higher the spell, the rarer the card; a few signature spells are legendary ----
UPDATE `wildcards_ability` SET `rarity` = CASE
    WHEN `min_level` >= 40 THEN 2
    WHEN `min_level` >= 20 THEN 1
    ELSE 0 END
WHERE `kind` = 0;

UPDATE `wildcards_ability` SET `rarity` = 3 WHERE `spell_id` IN (
    871,    -- Shield Wall
    1719,   -- Recklessness
    20230,  -- Retaliation
    642,    -- Divine Shield
    633,    -- Lay on Hands
    12051,  -- Evocation
    740,    -- Tranquility
    1856,   -- Vanish
    6789,   -- Death Coil
    1122,   -- Inferno
    5384,   -- Feign Death
    29166,  -- Innervate
    20608   -- Reincarnation
);

-- ---- Racial cards: the other races' racials, as rare cards for everyone ----
DELETE FROM `wildcards_ability` WHERE `kind` = 1;
INSERT INTO `wildcards_ability` (`card_id`, `spell_id`, `class_id`, `kind`, `rarity`, `min_level`, `weight`, `class_only`, `enabled`, `comment`) VALUES
(901, 20580, 0, 1, 1, 1, 70, 0, 1, 'Shadowmeld (night elf)'),
(902, 20594, 0, 1, 1, 1, 70, 0, 1, 'Stoneform (dwarf)'),
(903, 20589, 0, 1, 1, 1, 70, 0, 1, 'Escape Artist (gnome)'),
(904, 7744,  0, 1, 1, 1, 70, 0, 1, 'Will of the Forsaken (undead)'),
(905, 20577, 0, 1, 1, 1, 50, 0, 1, 'Cannibalize (undead)'),
(906, 20549, 0, 1, 1, 1, 70, 0, 1, 'War Stomp (tauren)'),
(907, 20572, 0, 1, 1, 1, 70, 0, 1, 'Blood Fury (orc)'),
(908, 20554, 0, 1, 1, 1, 70, 0, 1, 'Berserking (troll)'),
(909, 20600, 0, 1, 1, 1, 70, 0, 1, 'Perception (human)'),
(910, 2481,  0, 1, 1, 1, 40, 0, 1, 'Find Treasure (dwarf)'),
(911, 20573, 0, 1, 1, 1, 50, 0, 1, 'Hardiness (orc)'),
(912, 20550, 0, 1, 1, 1, 60, 0, 1, 'Endurance (tauren)'),
(913, 20555, 0, 1, 1, 1, 50, 0, 1, 'Regeneration (troll)'),
(914, 20597, 0, 1, 1, 1, 50, 0, 1, 'Sword Specialization (human)'),
(915, 20864, 0, 1, 1, 1, 50, 0, 1, 'Mace Specialization (human)'),
(916, 20591, 0, 1, 1, 1, 50, 0, 1, 'Expansive Mind (gnome)'),
(917, 20595, 0, 1, 1, 1, 40, 0, 1, 'Gun Specialization (dwarf)'),
(918, 26290, 0, 1, 1, 1, 40, 0, 1, 'Bow Specialization (troll)'),
(919, 20582, 0, 1, 1, 1, 60, 0, 1, 'Quickness (night elf)'),
(920, 20574, 0, 1, 1, 1, 50, 0, 1, 'Axe Specialization (orc)');

-- ---- The Card Reader: unlearns a card for gold (the addon's Card Reader panel) ----
DROP TEMPORARY TABLE IF EXISTS `wc_creature`;
CREATE TEMPORARY TABLE `wc_creature` AS SELECT * FROM `creature_template` WHERE `entry` = 14822 ORDER BY `patch` DESC LIMIT 1;
UPDATE `wc_creature` SET `entry` = 990001, `patch` = 0, `name` = 'Card Reader', `subname` = 'Wild Cards', `faction` = 35,
    `npc_flags` = 1, `gossip_menu_id` = 0, `level_min` = 60, `level_max` = 60, `script_name` = '', `ai_name` = '',
    `movement_type` = 0, `loot_id` = 0, `gold_min` = 0, `gold_max` = 0, `vendor_id` = 0, `trainer_id` = 0;
DELETE FROM `creature_template` WHERE `entry` = 990001;
INSERT INTO `creature_template` SELECT * FROM `wc_creature`;
DROP TEMPORARY TABLE IF EXISTS `wc_creature`;

-- One in each capital's inn, a few steps in front of the innkeeper.
DELETE FROM `creature` WHERE `guid` BETWEEN 990001 AND 990006;
INSERT INTO `creature` (`guid`, `id`, `map`, `position_x`, `position_y`, `position_z`, `orientation`, `spawntimesecsmin`, `spawntimesecsmax`, `wander_distance`, `health_percent`, `mana_percent`, `movement_type`, `spawn_flags`, `visibility_mod`, `patch_min`, `patch_max`)
SELECT 990000 + `n`, 990001, c.`map`, c.`position_x` + 3 * COS(c.`orientation`), c.`position_y` + 3 * SIN(c.`orientation`), c.`position_z`,
       c.`orientation` + PI(), 300, 300, 0, 100, 100, 0, 0, 0, 0, 10
FROM `creature` c JOIN (
    SELECT 1 `n`, 6740 `inn` UNION ALL SELECT 2, 5111 UNION ALL SELECT 3, 6735 UNION ALL
    SELECT 4, 6929 UNION ALL SELECT 5, 6741 UNION ALL SELECT 6, 6746
) i ON i.`inn` = c.`id`
GROUP BY i.`n`;

-- ---- Stat card auras: server-side passive spells the stat cards apply with their totals ----
-- Each holds one or more auras; the server casts it with the player's total as its amount.
DROP TEMPORARY TABLE IF EXISTS `wc_spell`;
CREATE TEMPORARY TABLE `wc_spell` AS SELECT * FROM `spell_template` WHERE `entry` = 23727 ORDER BY `build` DESC LIMIT 1;
UPDATE `wc_spell` SET `build` = 5875, `attributes` = 192, `attributesEx` = 0, `attributesEx2` = 0, `attributesEx3` = 0, `attributesEx4` = 0,
    `durationIndex` = 21, `procFlags` = 0, `procChance` = 101, `procCharges` = 0, `spellFamilyName` = 0, `spellFamilyFlags` = 0,
    `effectBasePoints1` = 0, `effectBaseDice1` = 0, `effectDieSides1` = 0, `effectRealPointsPerLevel1` = 0,
    `effectBasePoints2` = 0, `effectBaseDice2` = 0, `effectDieSides2` = 0, `effectRealPointsPerLevel2` = 0,
    `effectBasePoints3` = 0, `effectBaseDice3` = 0, `effectDieSides3` = 0, `effectRealPointsPerLevel3` = 0,
    `effectImplicitTargetA1` = 1, `effectImplicitTargetA2` = 1, `effectImplicitTargetA3` = 1,
    `effectImplicitTargetB1` = 0, `effectImplicitTargetB2` = 0, `effectImplicitTargetB3` = 0,
    `effect1` = 6, `effect2` = 0, `effect3` = 0, `effectApplyAuraName2` = 0, `effectApplyAuraName3` = 0,
    `effectMiscValue1` = 0, `effectMiscValue2` = 0, `effectMiscValue3` = 0,
    `description` = '', `auraDescription` = '', `script_name` = '';
DELETE FROM `spell_template` WHERE `entry` BETWEEN 60100 AND 60130;

UPDATE `wc_spell` SET `entry` = 60101, `name` = 'Wild Cards: Dodge', `effectApplyAuraName1` = 49;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60102, `name` = 'Wild Cards: Hit Chance', `effectApplyAuraName1` = 54, `effect2` = 6, `effectApplyAuraName2` = 55;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60103, `name` = 'Wild Cards: Spell Critical', `effectApplyAuraName1` = 57, `effect2` = 0, `effectApplyAuraName2` = 0;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60104, `name` = 'Wild Cards: Spell Damage', `effectApplyAuraName1` = 79, `effectMiscValue1` = 126;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60105, `name` = 'Wild Cards: Healing', `effectApplyAuraName1` = 136, `effectMiscValue1` = 127;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60106, `name` = 'Wild Cards: Haste', `effectApplyAuraName1` = 138, `effectMiscValue1` = 0,
    `effect2` = 6, `effectApplyAuraName2` = 140, `effect3` = 6, `effectApplyAuraName3` = 65;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60107, `name` = 'Wild Cards: Movement Speed', `effectApplyAuraName1` = 129,
    `effect2` = 0, `effectApplyAuraName2` = 0, `effect3` = 0, `effectApplyAuraName3` = 0;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;

-- School sets: 60110 + school, damage done in that school.
UPDATE `wc_spell` SET `entry` = 60110, `name` = 'Wild Cards: Physical Set', `effectApplyAuraName1` = 79, `effectMiscValue1` = 1;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60111, `name` = 'Wild Cards: Holy Set', `effectMiscValue1` = 2;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60112, `name` = 'Wild Cards: Fire Set', `effectMiscValue1` = 4;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60113, `name` = 'Wild Cards: Nature Set', `effectMiscValue1` = 8;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60114, `name` = 'Wild Cards: Frost Set', `effectMiscValue1` = 16;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60115, `name` = 'Wild Cards: Shadow Set', `effectMiscValue1` = 32;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
UPDATE `wc_spell` SET `entry` = 60116, `name` = 'Wild Cards: Arcane Set', `effectMiscValue1` = 64;
INSERT INTO `spell_template` SELECT * FROM `wc_spell`;
DROP TEMPORARY TABLE IF EXISTS `wc_spell`;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
