-- ---------------------------------------------------------------------------
-- mod-twow-azeroth-friend: Suggestion Result Table (MySQL 8 compatible)
-- Stores the latest AI-suggested actions and summary per bot/owner/revision
-- so C++ LiveStateService can deliver FRIEND_GOAL telemetry without queued say.
-- ---------------------------------------------------------------------------

CREATE TABLE IF NOT EXISTS `azeroth_friend_suggestion_result` (
    `bot_guid` INT UNSIGNED NOT NULL PRIMARY KEY,
    `owner_guid` INT UNSIGNED NOT NULL,
    `control_revision` INT UNSIGNED NOT NULL DEFAULT 0,
    `suggested_actions` TEXT NULL,
    `action_summary` TEXT NULL,
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    KEY `idx_owner_revision` (`owner_guid`, `control_revision`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
