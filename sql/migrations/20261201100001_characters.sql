DROP PROCEDURE IF EXISTS add_migration;
DELIMITER ??
CREATE PROCEDURE `add_migration`()
BEGIN
DECLARE v INT DEFAULT 1;
SET v = (SELECT COUNT(*) FROM `migrations` WHERE `id`='20261201100001');
IF v = 0 THEN
INSERT INTO `migrations` VALUES ('20261201100001');
-- Add your query below.

-- --------------------------------------------------------------------------------------------------
-- Wild Cards of Azeroth 0.3: team picks, Sealed Card Packs, bounties
-- --------------------------------------------------------------------------------------------------
-- team_picks: team cards waiting (a party member levelled up).
-- pack_*: Sealed Card Packs opened whose offers are still waiting, by tier.
-- bounties: bounty board quests turned in (every third gives a card pick).

ALTER TABLE `character_wildcards_state`
    ADD COLUMN IF NOT EXISTS `team_picks` smallint(5) unsigned NOT NULL DEFAULT 0 AFTER `ultimate_picks`,
    ADD COLUMN IF NOT EXISTS `pack_common` smallint(5) unsigned NOT NULL DEFAULT 0 AFTER `team_picks`,
    ADD COLUMN IF NOT EXISTS `pack_rare` smallint(5) unsigned NOT NULL DEFAULT 0 AFTER `pack_common`,
    ADD COLUMN IF NOT EXISTS `pack_epic` smallint(5) unsigned NOT NULL DEFAULT 0 AFTER `pack_rare`,
    ADD COLUMN IF NOT EXISTS `bounties` int(10) unsigned NOT NULL DEFAULT 0 AFTER `respecs`;

-- End of migration.
END IF;
END??
DELIMITER ;
CALL add_migration();
DROP PROCEDURE IF EXISTS add_migration;
