-- Revert of data/sql/db-characters/tofubots_adjustments_01_bot_toggles.sql. Schema: acore_characters.
-- Run only after the module is removed from the build (else the updater creates the table again at the next start). Every stored toggle is lost.
DROP TABLE IF EXISTS `tofubots_bot_toggles`;
