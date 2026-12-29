-- 2026_12_29_azeroth_friend_aimmo_bridge.sql
-- MariaDB character database tables for AzerothFriend AI-MMO bridge state.
-- Idempotent creation only; safe to re-run.

CREATE TABLE IF NOT EXISTS `azeroth_friend_drives` (
    `bot_guid` INT UNSIGNED NOT NULL,
    `life_arc` VARCHAR(32) NOT NULL DEFAULT 'leveler',
    `drives_json` LONGTEXT NOT NULL,
    `persona_json` LONGTEXT NOT NULL,
    `twink_tag` VARCHAR(16) NOT NULL DEFAULT '',
    `xp_locked` TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `lease_gen` INT UNSIGNED NOT NULL DEFAULT 0,
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`bot_guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_budget_daily` (
    `budget_day` DATE NOT NULL,
    `budget_usd` DECIMAL(10,4) NOT NULL DEFAULT 0.0000,
    `reserved_usd` DECIMAL(10,4) NOT NULL DEFAULT 0.0000,
    `spent_usd` DECIMAL(10,4) NOT NULL DEFAULT 0.0000,
    `calls_completed` INT UNSIGNED NOT NULL DEFAULT 0,
    `input_tokens` BIGINT UNSIGNED NOT NULL DEFAULT 0,
    `output_tokens` BIGINT UNSIGNED NOT NULL DEFAULT 0,
    `breaker_trips` INT UNSIGNED NOT NULL DEFAULT 0,
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`budget_day`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_receipts` (
    `id` BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    `bot_guid` INT UNSIGNED NOT NULL,
    `activity_id` BIGINT UNSIGNED NOT NULL DEFAULT 0,
    `boot_nonce` BIGINT UNSIGNED NOT NULL DEFAULT 0,
    `generation` INT UNSIGNED NOT NULL DEFAULT 0,
    `adapter` VARCHAR(48) NOT NULL DEFAULT '',
    `status` VARCHAR(24) NOT NULL DEFAULT 'completed',
    `note` VARCHAR(255) NOT NULL DEFAULT '',
    `created_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (`id`),
    KEY `idx_afr_bot_time` (`bot_guid`, `created_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_market_ewma` (
    `item_entry` INT UNSIGNED NOT NULL,
    `ewma_signal` DOUBLE NOT NULL DEFAULT 0,
    `pricing_bias_pct` SMALLINT NOT NULL DEFAULT 0,
    `player_sales` INT UNSIGNED NOT NULL DEFAULT 0,
    `player_expired` INT UNSIGNED NOT NULL DEFAULT 0,
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`item_entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_activity_hourly` (
    `hour_bucket` DATETIME NOT NULL,
    `decisions_ok` INT UNSIGNED NOT NULL DEFAULT 0,
    `fallbacks` INT UNSIGNED NOT NULL DEFAULT 0,
    `completions` INT UNSIGNED NOT NULL DEFAULT 0,
    `failures` INT UNSIGNED NOT NULL DEFAULT 0,
    `suppressed_chat` INT UNSIGNED NOT NULL DEFAULT 0,
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`hour_bucket`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_diary` (
    `id` BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    `bot_guid` INT UNSIGNED NOT NULL,
    `peer_guid` INT UNSIGNED NOT NULL DEFAULT 0,
    `zone_name` VARCHAR(64) NOT NULL DEFAULT '',
    `mood` VARCHAR(24) NOT NULL DEFAULT 'neutral',
    `entry_type` VARCHAR(32) NOT NULL DEFAULT 'social',
    `importance` TINYINT UNSIGNED NOT NULL DEFAULT 2,
    `tags` VARCHAR(160) NOT NULL DEFAULT '',
    `title` VARCHAR(64) NOT NULL DEFAULT '',
    `body` TEXT NOT NULL,
    `created_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (`id`),
    KEY `idx_afd_bot_time` (`bot_guid`, `created_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
