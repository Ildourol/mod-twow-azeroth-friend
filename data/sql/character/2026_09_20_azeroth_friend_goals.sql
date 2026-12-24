-- ---------------------------------------------------------------------------
-- mod-twow-azeroth-friend: goal & autonomy columns (MySQL 8 / AutoUpdater safe)
-- ---------------------------------------------------------------------------

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'autonomy_enabled');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_bots` ADD COLUMN `autonomy_enabled` TINYINT UNSIGNED NOT NULL DEFAULT 0',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'goal_status');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_bots` ADD COLUMN `goal_status` VARCHAR(16) NOT NULL DEFAULT ''paused''',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'goal_progress');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_bots` ADD COLUMN `goal_progress` TEXT NULL',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'goal_result');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_bots` ADD COLUMN `goal_result` TEXT NULL',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'control_revision');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_bots` ADD COLUMN `control_revision` BIGINT UNSIGNED NOT NULL DEFAULT 0',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;
