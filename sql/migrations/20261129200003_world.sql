DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261129200003');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261129200003');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth: friendly factions
-- --------------------------------------------------------------------------------------------------
-- The server forces each player friendly with the other side's city factions
-- (WildCards.cpp, ApplyFriendlyFactions), so Horde can walk into Stormwind and
-- Alliance into Orgrimmar. Some quests send one side to kill NPCs of those
-- factions; move those NPCs (none of them vendors, trainers or quest givers)
-- to their side's generic faction, which stays hostile to the other side.
-- Lord Gregor Lescovar (1754) keeps his: his quest script sets his faction.

-- Alliance NPCs that Horde quests target -> Alliance Generic (84)
UPDATE `creature_template` SET `faction` = 84 WHERE `entry` IN (
    12856,  -- Ashenvale Outrunner
    3374,   -- Bael'dun Excavator
    3375,   -- Bael'dun Foreman
    4051,   -- Cenarion Botanist
    4053,   -- Daughter of Cenarius
    12423,  -- Guard Roberts
    2387,   -- Hillsbrad Councilman
    2266,   -- Hillsbrad Farmer
    2360,   -- Hillsbrad Farmhand
    2269,   -- Hillsbrad Miner
    2267,   -- Hillsbrad Peasant
    3129,   -- Kul Tiras Marine
    3128,   -- Kul Tiras Sailor
    3192,   -- Lieutenant Benedict
    12427,  -- Mountaineer Dolf
    12429,  -- Sentinel Shaya
    4057);  -- Son of Cenarius

-- Horde NPCs that Alliance quests target -> Horde Generic (83)
UPDATE `creature_template` SET `faction` = 83 WHERE `entry` IN (
    12428,  -- Deathguard Kel
    12430,  -- Grunt Kor'ja
    10556); -- Lazy Peon

-- --------------------------------------------------------------------------------------------------
-- Class trainers with nothing left to teach stop offering training
-- --------------------------------------------------------------------------------------------------
-- Cards teach class abilities now (20261129200000); a class trainer whose list
-- emptied would open an empty training window.

UPDATE `creature_template` c
SET c.`npc_flags` = c.`npc_flags` & ~16
WHERE c.`trainer_type` = 0 AND c.`trainer_class` > 0 AND (c.`npc_flags` & 16) <> 0
  AND NOT EXISTS (SELECT 1 FROM `npc_trainer` t WHERE t.`entry` = c.`entry`)
  AND NOT EXISTS (SELECT 1 FROM `npc_trainer_template` t WHERE c.`trainer_id` > 0 AND t.`entry` = c.`trainer_id`);

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
