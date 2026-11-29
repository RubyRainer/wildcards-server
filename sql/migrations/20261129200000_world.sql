DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261129200000');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261129200000');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: the ability card pool
-- --------------------------------------------------------------------------------------------------
-- Every level up deals cards from this pool. A card names the first rank of a
-- spell; picking it teaches the best rank the player's level allows, and
-- picking it again later ranks it up. Offers favour the player's own class.

CREATE TABLE IF NOT EXISTS `wildcards_ability` (
  `card_id` int unsigned NOT NULL AUTO_INCREMENT,
  `spell_id` mediumint unsigned NOT NULL COMMENT 'First rank of the spell',
  `class_id` tinyint unsigned NOT NULL DEFAULT 0 COMMENT 'Class that normally has it (0 = none)',
  `kind` tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 class ability, 1 racial, 2 custom, 3 ultimate',
  `rarity` tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 common, 1 rare, 2 epic, 3 legendary',
  `min_level` tinyint unsigned NOT NULL DEFAULT 1 COMMENT 'Level of the first rank',
  `weight` smallint unsigned NOT NULL DEFAULT 100,
  `class_only` tinyint unsigned NOT NULL DEFAULT 0 COMMENT '1 = only offered to its own class (needs a stance, form, totem, pet or ranged weapon)',
  `enabled` tinyint unsigned NOT NULL DEFAULT 1,
  `comment` varchar(100) NOT NULL DEFAULT '',
  PRIMARY KEY (`card_id`),
  UNIQUE KEY `spell` (`spell_id`)
) ENGINE=MyISAM DEFAULT CHARSET=utf8mb3 COLLATE=utf8mb3_general_ci;

-- The 1.12.1 row of every spell.
DROP TEMPORARY TABLE IF EXISTS `wc_st`;
CREATE TEMPORARY TABLE `wc_st` AS
SELECT s.* FROM `spell_template` s
JOIN (SELECT `entry`, MAX(`build`) AS `b` FROM `spell_template` WHERE `build` <= 5875 GROUP BY `entry`) m
  ON m.`entry` = s.`entry` AND m.`b` = s.`build`;
ALTER TABLE `wc_st` ADD PRIMARY KEY (`entry`);

-- Class trainer ids and what each class trainer teaches (a trainer spell
-- usually casts a "learn" effect that teaches the real spell).
DROP TEMPORARY TABLE IF EXISTS `wc_trainer`;
CREATE TEMPORARY TABLE `wc_trainer` AS
SELECT DISTINCT `entry`, `trainer_id`, `trainer_class` FROM `creature_template`
WHERE `trainer_type` = 0 AND `trainer_class` > 0;

DROP TEMPORARY TABLE IF EXISTS `wc_taught`;
CREATE TEMPORARY TABLE `wc_taught` AS
SELECT DISTINCT c.`trainer_class` AS `class_id`,
       IF(ts.`effect1` = 36, ts.`effectTriggerSpell1`, ts.`entry`) AS `spell_id`,
       t.`reqskill` AS `reqskill`
FROM `wc_trainer` c
JOIN `npc_trainer_template` t ON t.`entry` = c.`trainer_id`
JOIN `wc_st` ts ON ts.`entry` = t.`spell`;
INSERT INTO `wc_taught`
SELECT DISTINCT c.`trainer_class`, IF(ts.`effect1` = 36, ts.`effectTriggerSpell1`, ts.`entry`), t.`reqskill`
FROM `wc_trainer` c
JOIN `npc_trainer` t ON t.`entry` = c.`entry`
JOIN `wc_st` ts ON ts.`entry` = t.`spell`;

-- Hunter pet care stays with the trainers: a hunter who tames a pet must be
-- able to call, feed and revive it without waiting for a card.
DROP TEMPORARY TABLE IF EXISTS `wc_keep`;
-- (Same collation as spell_template.name, so the two can be compared.)
CREATE TEMPORARY TABLE `wc_keep` (`name` varchar(100) CHARACTER SET utf8mb3 COLLATE utf8mb3_unicode_ci NOT NULL PRIMARY KEY);
INSERT INTO `wc_keep` VALUES ('Tame Beast'), ('Beast Training'), ('Call Pet'), ('Dismiss Pet'), ('Revive Pet'), ('Feed Pet');

-- Every rank of every active class ability (not passives, armour or weapon
-- proficiencies, dual wield, or tradeskill recipes such as poisons).
DROP TEMPORARY TABLE IF EXISTS `wc_active`;
CREATE TEMPORARY TABLE `wc_active` AS
SELECT DISTINCT t.`class_id`, s.`entry`, s.`name`, GREATEST(s.`spellLevel`, 1) AS `lvl`,
  -- `stances` lists the forms a spell may be cast in; it only *requires* one
  -- when SPELL_ATTR_EX2_ALLOW_WHILE_NOT_SHAPESHIFTED (0x80000) is missing
  -- (priest spells list Shadowform but work without it).
  IF((s.`stances` <> 0 AND (s.`attributesEx2` & 0x80000) = 0)
     OR s.`totem1` <> 0 OR s.`totem2` <> 0
     OR 56 IN (s.`effect1`, s.`effect2`, s.`effect3`)
     OR 36 IN (s.`effectApplyAuraName1`, s.`effectApplyAuraName2`, s.`effectApplyAuraName3`)
     OR 5 IN (s.`effectImplicitTargetA1`, s.`effectImplicitTargetA2`, s.`effectImplicitTargetA3`)
     OR (s.`equippedItemClass` = 2 AND (s.`equippedItemSubClassMask` & 327692) <> 0
         AND (s.`equippedItemSubClassMask` & ~327692) = 0)
     OR s.`name` IN ('Enslave Demon', 'Pick Lock', 'Auto Shot', 'Eyes of the Beast', 'Mend Pet', 'Health Funnel'),
     1, 0) AS `class_only`
FROM `wc_taught` t
JOIN `wc_st` s ON s.`entry` = t.`spell_id`
WHERE t.`reqskill` = 0
  AND (s.`attributes` & 0x40) = 0
  AND s.`effect1` NOT IN (40, 44, 60, 118)
  AND s.`name` NOT LIKE 'zzOLD%'
  AND s.`name` NOT IN (SELECT `name` FROM `wc_keep`);

DROP TEMPORARY TABLE IF EXISTS `wc_active2`;
CREATE TEMPORARY TABLE `wc_active2` AS SELECT * FROM `wc_active`;

-- One card per class ability: its lowest-level rank.
INSERT IGNORE INTO `wildcards_ability` (`spell_id`, `class_id`, `min_level`, `class_only`, `comment`)
SELECT a.`entry`, a.`class_id`, a.`lvl`, a.`class_only`, LEFT(a.`name`, 100)
FROM `wc_active` a
WHERE NOT EXISTS (
  SELECT 1 FROM `wc_active2` b
  WHERE b.`class_id` = a.`class_id` AND b.`name` = a.`name`
    AND (b.`lvl` < a.`lvl` OR (b.`lvl` = a.`lvl` AND b.`entry` < a.`entry`)));

-- --------------------------------------------------------------------------------------------------
-- Class trainers no longer teach class abilities: cards do. They still teach
-- armour and weapon proficiencies, passives and hunter pet care.
-- --------------------------------------------------------------------------------------------------

DROP TEMPORARY TABLE IF EXISTS `wc_active_ids`;
CREATE TEMPORARY TABLE `wc_active_ids` (`entry` int unsigned NOT NULL PRIMARY KEY);
INSERT IGNORE INTO `wc_active_ids` SELECT `entry` FROM `wc_active`;

DELETE t FROM `npc_trainer_template` t
JOIN `wc_st` ts ON ts.`entry` = t.`spell`
JOIN `wc_active_ids` a ON a.`entry` = IF(ts.`effect1` = 36, ts.`effectTriggerSpell1`, ts.`entry`)
WHERE t.`entry` IN (SELECT `trainer_id` FROM `wc_trainer`);

DELETE t FROM `npc_trainer` t
JOIN `wc_st` ts ON ts.`entry` = t.`spell`
JOIN `wc_active_ids` a ON a.`entry` = IF(ts.`effect1` = 36, ts.`effectTriggerSpell1`, ts.`entry`)
WHERE t.`entry` IN (SELECT `entry` FROM `wc_trainer`);

-- --------------------------------------------------------------------------------------------------
-- Every class has mana: warriors and rogues get a paladin's base mana, so
-- off-class spells that cost mana can be cast (Intellect then adds to it).
-- --------------------------------------------------------------------------------------------------

UPDATE `player_classlevelstats` w
JOIN `player_classlevelstats` p ON p.`class` = 2 AND p.`level` = w.`level`
SET w.`basemana` = p.`basemana`
WHERE w.`class` IN (1, 4) AND w.`basemana` = 0;

DROP TEMPORARY TABLE IF EXISTS `wc_st`, `wc_trainer`, `wc_taught`, `wc_keep`, `wc_active`, `wc_active2`, `wc_active_ids`;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
