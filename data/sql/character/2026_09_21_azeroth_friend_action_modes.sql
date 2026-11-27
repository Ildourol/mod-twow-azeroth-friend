-- ---------------------------------------------------------------------------
-- mod-twow-azeroth-friend: action_mode column (MySQL 8 / ANSI_QUOTES safe)
-- ---------------------------------------------------------------------------

SET @col_exists = (
    SELECT COUNT(*)
    FROM INFORMATION_SCHEMA.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE()
      AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'action_mode'
);

SET @query = IF(@col_exists = 0,
    'ALTER TABLE `azeroth_friend_bots` ADD COLUMN `action_mode` ENUM(\'combat\', \'travel\', \'idle\', \'social\') NOT NULL DEFAULT \'travel\' AFTER `bridge_enabled`',
    'DO 0'
);

PREPARE stmt FROM @query;
EXECUTE stmt;
DEALLOCATE PREPARE stmt;
