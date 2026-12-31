-- 2026_12_31_azeroth_friend_living_brain.sql
-- Idempotent MariaDB / MySQL schema for Azeroth Friend Living AI Companions.
-- Extends (does not replace) 2026_12_29_azeroth_friend_aimmo_bridge.sql.
-- Safe to re-run; contains zero DROP or destructive statements.

CREATE TABLE IF NOT EXISTS `azeroth_friend_personality` (
    `bot_guid` INT UNSIGNED NOT NULL,
    `owner_guid` INT UNSIGNED NOT NULL DEFAULT 0,
    `autonomy_level` TINYINT UNSIGNED NOT NULL DEFAULT 2,
    `mood` VARCHAR(24) NOT NULL DEFAULT 'neutral',
    `confidence` FLOAT NOT NULL DEFAULT 0.60,
    `courage` FLOAT NOT NULL DEFAULT 0.50,
    `curiosity` FLOAT NOT NULL DEFAULT 0.50,
    `sociability` FLOAT NOT NULL DEFAULT 0.50,
    `loyalty` FLOAT NOT NULL DEFAULT 0.70,
    `patience` FLOAT NOT NULL DEFAULT 0.50,
    `ambition` FLOAT NOT NULL DEFAULT 0.50,
    `caution` FLOAT NOT NULL DEFAULT 0.50,
    `generosity` FLOAT NOT NULL DEFAULT 0.50,
    `competitiveness` FLOAT NOT NULL DEFAULT 0.50,
    `humour` FLOAT NOT NULL DEFAULT 0.50,
    `independence` FLOAT NOT NULL DEFAULT 0.50,
    `discipline` FLOAT NOT NULL DEFAULT 0.50,
    `exploration_pref` FLOAT NOT NULL DEFAULT 0.50,
    `risk_tolerance` FLOAT NOT NULL DEFAULT 0.50,
    `needs_json` LONGTEXT NOT NULL,
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`bot_guid`),
    KEY `idx_afp_owner` (`owner_guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_relationships` (
    `bot_guid` INT UNSIGNED NOT NULL,
    `peer_guid` INT UNSIGNED NOT NULL,
    `peer_kind` VARCHAR(24) NOT NULL DEFAULT 'player',
    `familiarity` FLOAT NOT NULL DEFAULT 0.00,
    `trust` FLOAT NOT NULL DEFAULT 0.50,
    `loyalty` FLOAT NOT NULL DEFAULT 0.50,
    `friendship` FLOAT NOT NULL DEFAULT 0.00,
    `respect` FLOAT NOT NULL DEFAULT 0.50,
    `shared_experiences` INT UNSIGNED NOT NULL DEFAULT 0,
    `cooperation_count` INT UNSIGNED NOT NULL DEFAULT 0,
    `last_interaction_at` TIMESTAMP NULL DEFAULT NULL,
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`bot_guid`, `peer_guid`),
    KEY `idx_afrel_bot_trust` (`bot_guid`, `trust`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_brain_memories` (
    `id` BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    `bot_guid` INT UNSIGNED NOT NULL,
    `peer_guid` INT UNSIGNED NOT NULL DEFAULT 0,
    `category` ENUM('working','episodic','semantic','social','tactical') NOT NULL DEFAULT 'episodic',
    `provenance` ENUM('verified_event','player_info','interpretation','llm_hypothesis') NOT NULL DEFAULT 'verified_event',
    `confidence` FLOAT NOT NULL DEFAULT 1.00,
    `importance` TINYINT UNSIGNED NOT NULL DEFAULT 2,
    `summary` VARCHAR(320) NOT NULL DEFAULT '',
    `tags` VARCHAR(160) NOT NULL DEFAULT '',
    `expires_at` TIMESTAMP NULL DEFAULT NULL,
    `created_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (`id`),
    KEY `idx_afbm_bot_cat_time` (`bot_guid`, `category`, `created_at`),
    KEY `idx_afbm_bot_peer_time` (`bot_guid`, `peer_guid`, `created_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_tactical_learning` (
    `bot_guid` INT UNSIGNED NOT NULL,
    `context_key` VARCHAR(96) NOT NULL,
    `success_count` INT UNSIGNED NOT NULL DEFAULT 0,
    `failure_count` INT UNSIGNED NOT NULL DEFAULT 0,
    `confidence` FLOAT NOT NULL DEFAULT 0.50,
    `preferred_strategy` VARCHAR(64) NOT NULL DEFAULT '',
    `last_outcome` VARCHAR(24) NOT NULL DEFAULT 'unknown',
    `last_failure_reason` VARCHAR(160) NOT NULL DEFAULT '',
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`bot_guid`, `context_key`),
    KEY `idx_aftl_bot_conf` (`bot_guid`, `confidence`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `azeroth_friend_ambitions` (
    `id` BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    `bot_guid` INT UNSIGNED NOT NULL,
    `horizon` ENUM('immediate','short_term','long_term') NOT NULL DEFAULT 'short_term',
    `goal_type` VARCHAR(32) NOT NULL DEFAULT 'quest',
    `target_ref` VARCHAR(64) NOT NULL DEFAULT '',
    `title` VARCHAR(120) NOT NULL DEFAULT '',
    `status` ENUM('active','suspended','completed','failed','cancelled') NOT NULL DEFAULT 'active',
    `priority` TINYINT UNSIGNED NOT NULL DEFAULT 50,
    `progress_pct` TINYINT UNSIGNED NOT NULL DEFAULT 0,
    `failure_count` INT UNSIGNED NOT NULL DEFAULT 0,
    `cooldown_until` TIMESTAMP NULL DEFAULT NULL,
    `resume_note` VARCHAR(160) NOT NULL DEFAULT '',
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`id`),
    KEY `idx_afa_bot_status_prio` (`bot_guid`, `status`, `priority`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
