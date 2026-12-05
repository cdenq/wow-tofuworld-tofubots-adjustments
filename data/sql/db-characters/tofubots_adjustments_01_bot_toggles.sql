-- mod-tofubots-adjustments: per-character bot toggles (for example "dailies", the dailies strategy toggle of src/BotDailies.cpp).
-- Schema: acore_characters. Applied by the worldserver updater as module SQL (state MODULE). Re-runnable: creates the table only when it is missing.
-- Rows: one per character and toggle that is on; value is '1'. Written by the module when a toggle changes, deleted with the character, orphans purged at startup.
-- Check: SHOW TABLES FROM acore_characters LIKE 'tofubots_bot_toggles'; returns one row.
-- Revert: revert/revert_tofubots_adjustments_01_bot_toggles.sql (outside data/sql so the updater never applies it).
CREATE TABLE IF NOT EXISTS `tofubots_bot_toggles` (
    `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
    `toggle` VARCHAR(32) NOT NULL,
    `value` VARCHAR(64) NOT NULL DEFAULT '1',
    PRIMARY KEY (`guid`, `toggle`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofubots-adjustments: per-character bot toggles';
