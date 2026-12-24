-- --------------------------------------------------------
-- mod-twow-azeroth-friend: Event status enum extension
-- --------------------------------------------------------

ALTER TABLE `azeroth_friend_events`
    MODIFY COLUMN `status` ENUM('pending', 'processing', 'completed', 'expired', 'skipped', 'superseded', 'ignored_addon') NOT NULL DEFAULT 'pending';

UPDATE `azeroth_friend_events`
SET `status` = 'skipped',
    `processed_at` = NOW()
WHERE `status` = 'processing' AND `created_at` < DATE_SUB(NOW(), INTERVAL 1 HOUR);
