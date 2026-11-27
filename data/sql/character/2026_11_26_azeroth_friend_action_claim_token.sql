-- --------------------------------------------------------
-- mod-twow-azeroth-friend: additive claim_token columns for azeroth_friend_actions
-- MySQL 8 compatible, idempotent
-- --------------------------------------------------------

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_actions'
      AND COLUMN_NAME = 'claim_token');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_actions` ADD COLUMN `claim_token` VARCHAR(64) NULL DEFAULT NULL AFTER `status`',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

SET @has_col := (SELECT COUNT(*) FROM information_schema.COLUMNS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_actions'
      AND COLUMN_NAME = 'claimed_at');
SET @sql := IF(@has_col = 0,
    'ALTER TABLE `azeroth_friend_actions` ADD COLUMN `claimed_at` TIMESTAMP NULL DEFAULT NULL AFTER `claim_token`',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;

SET @has_idx := (SELECT COUNT(*) FROM information_schema.STATISTICS
    WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'azeroth_friend_actions'
      AND INDEX_NAME = 'idx_actions_claim_token');
SET @sql := IF(@has_idx = 0,
    'ALTER TABLE `azeroth_friend_actions` ADD KEY `idx_actions_claim_token` (`bot_guid`, `status`, `claim_token`)',
    'DO 0');
PREPARE stmt FROM @sql; EXECUTE stmt; DEALLOCATE PREPARE stmt;
