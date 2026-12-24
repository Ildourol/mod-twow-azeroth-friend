-- --------------------------------------------------------
-- mod-twow-azeroth-friend: action execution layer (MySQL 8 compatible)
-- --------------------------------------------------------

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_actions'
      AND COLUMN_NAME = 'failure_reason');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_actions` ADD COLUMN `failure_reason` VARCHAR(255) DEFAULT NULL AFTER `status`',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_actions'
      AND COLUMN_NAME = 'result_json');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_actions` ADD COLUMN `result_json` LONGTEXT DEFAULT NULL AFTER `failure_reason`',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_actions'
      AND COLUMN_NAME = 'updated_at');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_actions` ADD COLUMN `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

UPDATE `azeroth_friend_actions`
SET `status` = 'interrupted',
    `failure_reason` = 'module restart while step in progress'
WHERE `status` = 'in_progress';

CREATE TABLE IF NOT EXISTS `azeroth_friend_action_catalog` (
    `id` BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    `bot_guid` INT UNSIGNED NOT NULL DEFAULT 0,
    `action_name` VARCHAR(96) NOT NULL,
    `category` VARCHAR(48) NOT NULL DEFAULT 'general',
    `source` ENUM('curated', 'playerbots', 'strategy', 'command') NOT NULL DEFAULT 'curated',
    `params_schema` VARCHAR(128) DEFAULT NULL,
    `description` VARCHAR(255) DEFAULT NULL,
    `safe` TINYINT(1) NOT NULL DEFAULT 1,
    `exported_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`id`),
    UNIQUE KEY `idx_catalog_unique` (`bot_guid`, `source`, `action_name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
