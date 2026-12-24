-- ---------------------------------------------------------------------------
-- mod-twow-azeroth-friend: add 'automatic' to action_mode ENUM (MySQL 8 safe)
-- ---------------------------------------------------------------------------

SET @col_exists = (
    SELECT COUNT(*)
    FROM INFORMATION_SCHEMA.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE()
      AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'action_mode'
);

SET @has_automatic = (
    SELECT COUNT(*)
    FROM INFORMATION_SCHEMA.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE()
      AND TABLE_NAME = 'azeroth_friend_bots'
      AND COLUMN_NAME = 'action_mode'
      AND COLUMN_TYPE LIKE '%''automatic''%'
);

SET @query = IF(@col_exists = 0,
    'ALTER TABLE `azeroth_friend_bots` ADD COLUMN `action_mode` ENUM(\'combat\', \'travel\', \'idle\', \'social\', \'automatic\') NOT NULL DEFAULT \'travel\' AFTER `bridge_enabled`',
    IF(@has_automatic = 0,
        'ALTER TABLE `azeroth_friend_bots` MODIFY COLUMN `action_mode` ENUM(\'combat\', \'travel\', \'idle\', \'social\', \'automatic\') NOT NULL DEFAULT \'travel\'',
        'DO 0'
    )
);

PREPARE stmt FROM @query;
EXECUTE stmt;
DEALLOCATE PREPARE stmt;
