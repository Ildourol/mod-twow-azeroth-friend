-- ---------------------------------------------------------------------------
-- mod-twow-azeroth-friend: long_term_goal column (MySQL 8 / AutoUpdater safe)
-- ---------------------------------------------------------------------------

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'long_term_goal');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_bots` ADD COLUMN `long_term_goal` TEXT NULL AFTER `current_goal`',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;
