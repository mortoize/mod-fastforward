-- Additive, rerunnable lifecycle migration. Existing preparations and item journals are retained.
DROP PROCEDURE IF EXISTS `ff_upgrade_permanent_reservations`;
DELIMITER $$
CREATE PROCEDURE `ff_upgrade_permanent_reservations`()
BEGIN
    IF NOT EXISTS (SELECT 1 FROM information_schema.columns WHERE table_schema = DATABASE()
        AND table_name = 'ff_preparation_jobs' AND column_name = 'revision') THEN
        ALTER TABLE `ff_preparation_jobs`
            ADD COLUMN `origin_kind` VARCHAR(16) NOT NULL DEFAULT 'unknown',
            ADD COLUMN `revision` INT UNSIGNED NOT NULL DEFAULT 0,
            ADD COLUMN `attempt_count` INT UNSIGNED NOT NULL DEFAULT 0,
            ADD COLUMN `state_changed_at` TIMESTAMP NULL DEFAULT NULL,
            ADD COLUMN `bound_at` TIMESTAMP NULL DEFAULT NULL,
            ADD COLUMN `used_at` TIMESTAMP NULL DEFAULT NULL,
            ADD COLUMN `completed_at` TIMESTAMP NULL DEFAULT NULL,
            ADD COLUMN `cancelled_at` TIMESTAMP NULL DEFAULT NULL,
            ADD COLUMN `wait_reason_code` VARCHAR(32) NOT NULL DEFAULT '',
            ADD COLUMN `account_name_at_create` VARCHAR(32) NOT NULL DEFAULT '',
            ADD COLUMN `character_name_at_bind` VARCHAR(12) NOT NULL DEFAULT '',
            ADD COLUMN `bound_character_creation_date` TIMESTAMP NULL DEFAULT NULL,
            ADD COLUMN `history_complete` TINYINT UNSIGNED NOT NULL DEFAULT 0,
            ADD COLUMN `history_available_from` TIMESTAMP NULL DEFAULT NULL,
            ADD INDEX `ix_ff_worker` (`state`,`id`);
    END IF;
END$$
DELIMITER ;
CALL `ff_upgrade_permanent_reservations`();
DROP PROCEDURE `ff_upgrade_permanent_reservations`;

CREATE TABLE IF NOT EXISTS `ff_preparation_events` (
    `event_id` INT UNSIGNED NOT NULL AUTO_INCREMENT,
    `job_id` INT UNSIGNED NOT NULL,
    `revision` INT UNSIGNED NOT NULL,
    `attempt` INT UNSIGNED NOT NULL,
    `event_code` VARCHAR(40) NOT NULL,
    `from_state` VARCHAR(16) NOT NULL,
    `to_state` VARCHAR(16) NOT NULL,
    `occurred_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    `actor_kind` VARCHAR(24) NOT NULL,
    `actor_account_id` INT UNSIGNED NULL,
    `source` VARCHAR(24) NOT NULL,
    `reason` VARCHAR(512) NOT NULL DEFAULT '',
    `operation_id` VARCHAR(64) CHARACTER SET ascii COLLATE ascii_bin NULL,
    `operation_payload` VARCHAR(768) NOT NULL DEFAULT '',
    PRIMARY KEY (`event_id`),
    UNIQUE KEY `uq_ff_revision` (`job_id`,`revision`),
    UNIQUE KEY `uq_ff_operation` (`operation_id`),
    KEY `ix_ff_history` (`job_id`,`event_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `ff_preparation_target_locks` (
    `target_key` VARCHAR(40) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
    `job_id` INT UNSIGNED NOT NULL,
    PRIMARY KEY (`target_key`),
    UNIQUE KEY `uq_ff_job_lock` (`job_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

START TRANSACTION;
-- Explicit updated_at assignment preserves the original ON UPDATE timestamp during the backfill.
UPDATE `ff_preparation_jobs` SET
    `origin_kind` = CASE
        WHEN `payload` REGEXP '^[0-9]+:[0-9]+:(60|70|80):(normal|heroic|pre-raid):[0-9]+:[a-z-]+:[a-z-]*$'
            AND CAST(SUBSTRING_INDEX(`payload`, ':', 1) AS UNSIGNED) = `account_id`
            AND CAST(SUBSTRING_INDEX(SUBSTRING_INDEX(`payload`, ':', 3), ':', -1) AS UNSIGNED) = `level`
            AND CAST(SUBSTRING_INDEX(SUBSTRING_INDEX(`payload`, ':', 5), ':', -1) AS UNSIGNED) = `class`
            AND SUBSTRING_INDEX(SUBSTRING_INDEX(`payload`, ':', 6), ':', -1) = `spec`
            AND `payload` = CONCAT(`account_id`, ':',
                CAST(SUBSTRING_INDEX(SUBSTRING_INDEX(`payload`, ':', 2), ':', -1) AS UNSIGNED), ':',
                `level`, ':', CASE `gear` WHEN 0 THEN 'normal' WHEN 1 THEN 'heroic'
                    WHEN 2 THEN 'pre-raid' ELSE '?' END, ':', `class`, ':', `spec`, ':',
                IF(`gear` = 2, CASE `level` WHEN 80 THEN 'icc' WHEN 70 THEN 'karazhan'
                    WHEN 60 THEN 'molten-core' ELSE '?' END, ''))
        THEN IF(CAST(SUBSTRING_INDEX(SUBSTRING_INDEX(`payload`, ':', 2), ':', -1) AS UNSIGNED) = 0,
            'reservation', IF(CAST(SUBSTRING_INDEX(SUBSTRING_INDEX(`payload`, ':', 2), ':', -1) AS UNSIGNED)
                = `character_guid`, 'apply', 'unknown'))
        ELSE 'unknown' END,
    `revision` = 1,
    `history_available_from` = CURRENT_TIMESTAMP,
    `updated_at` = `updated_at`
WHERE `revision` = 0;

-- Append only: never replace an existing audit event, including on repeated imports.
INSERT INTO `ff_preparation_events`
    (`job_id`,`revision`,`attempt`,`event_code`,`from_state`,`to_state`,`actor_kind`,`source`,`reason`)
SELECT `id`,1,0,'legacy_snapshot',`state`,`state`,'system','migration',
    'Partial legacy history; original transition times and binding identity may be unknown.'
FROM `ff_preparation_jobs` j WHERE NOT EXISTS
    (SELECT 1 FROM `ff_preparation_events` e WHERE e.`job_id` = j.`id`);

INSERT INTO `ff_preparation_target_locks` (`target_key`,`job_id`)
SELECT IF(`character_guid` = 0, CONCAT('r:',`account_id`,':',`class`), CONCAT('c:',`character_guid`)), `id`
FROM `ff_preparation_jobs` j WHERE `state` IN ('reserved','queued','applying','relocating')
    AND NOT EXISTS (SELECT 1 FROM `ff_preparation_target_locks` l WHERE l.`job_id` = j.`id`);
COMMIT;
