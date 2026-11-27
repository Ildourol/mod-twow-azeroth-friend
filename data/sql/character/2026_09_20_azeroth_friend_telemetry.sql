-- ---------------------------------------------------------------------------
-- mod-twow-azeroth-friend: telemetry counter table (MySQL 8 compatible)
-- ---------------------------------------------------------------------------

CREATE TABLE IF NOT EXISTS `azeroth_friend_telemetry` (
    `id` INT UNSIGNED NOT NULL,
    `co_processed_events` INT UNSIGNED NOT NULL DEFAULT 0,
    `sensory_reused_events` INT UNSIGNED NOT NULL DEFAULT 0,
    `tokens_saved` INT UNSIGNED NOT NULL DEFAULT 0,
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
