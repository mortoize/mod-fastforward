-- Additive migration. Never reimport base/ff_prep.sql on a populated server.
CREATE TABLE IF NOT EXISTS `ff_preparation_jobs` (
    `id` INT UNSIGNED NOT NULL AUTO_INCREMENT,
    `request_id` VARCHAR(64) CHARACTER SET `ascii` COLLATE `ascii_bin` NOT NULL,
    `payload` VARCHAR(255) CHARACTER SET `ascii` COLLATE `ascii_bin` NOT NULL,
    `account_id` INT UNSIGNED NOT NULL,
    `character_guid` INT UNSIGNED NOT NULL DEFAULT 0,
    `class` TINYINT UNSIGNED NOT NULL,
    `level` TINYINT UNSIGNED NOT NULL,
    `gear` TINYINT UNSIGNED NOT NULL COMMENT '0 normal, 1 heroic, 2 pre-raid',
    `spec` VARCHAR(32) CHARACTER SET `ascii` COLLATE `ascii_bin` NOT NULL,
    `state` VARCHAR(16) CHARACTER SET `ascii` COLLATE `ascii_bin` NOT NULL,
    `error` TEXT NOT NULL,
    `report` TEXT NOT NULL,
    `blueprint` TEXT NOT NULL COMMENT 'Immutable versioned talent, gear and utility snapshot',
    `issuer` VARCHAR(96) CHARACTER SET `ascii` NOT NULL,
    `plan_hash` BIGINT UNSIGNED NOT NULL DEFAULT 0,
    `created_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP(),
    `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP() ON UPDATE
        CURRENT_TIMESTAMP(),
    PRIMARY KEY (`id`),
    UNIQUE KEY `uq_ff_preparation_request` (`request_id`),
    KEY `ix_ff_preparation_target` (`character_guid`,`state`),
    KEY `ix_ff_preparation_reservation` (`account_id`,`class`,`state`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `ff_preparation_items` (
    `job_id` INT UNSIGNED NOT NULL,
    `item_guid` INT UNSIGNED NOT NULL,
    `item_entry` INT UNSIGNED NOT NULL,
    `slot` TINYINT UNSIGNED NOT NULL,
    `origin` TINYINT UNSIGNED NOT NULL COMMENT '0 preserved original, 1 generated equipment, 2 class supply',
    `created_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP(),
    PRIMARY KEY (`job_id`,`item_guid`,`origin`),
    KEY `ix_ff_item_provenance` (`item_guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
