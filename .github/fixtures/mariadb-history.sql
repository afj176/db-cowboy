USE cowboy_fixture;

CREATE TABLE `temporal``orders` (
    id int PRIMARY KEY,
    note varchar(120),
    payload text,
    optional_note varchar(120),
    row_number_in_preview int,
    `valid``from` timestamp(6) GENERATED ALWAYS AS ROW START,
    `valid until` timestamp(6) GENERATED ALWAYS AS ROW END INVISIBLE,
    PERIOD FOR SYSTEM_TIME (`valid``from`, `valid until`)
) ENGINE=InnoDB WITH SYSTEM VERSIONING;
INSERT INTO `temporal``orders` (id,note,payload,optional_note,row_number_in_preview)
VALUES (1,'Before update',CONCAT(REPEAT('x',5000),'old'),NULL,90), (2,'Deleted row','other',NULL,0);
UPDATE `temporal``orders` SET note='After update',payload=CONCAT(REPEAT('x',5000),'new'),optional_note='NULL' WHERE id=1;
DELETE FROM `temporal``orders` WHERE id=2;

CREATE TABLE temporal_implicit (
    id int PRIMARY KEY,
    note varchar(120)
) ENGINE=InnoDB WITH SYSTEM VERSIONING;
INSERT INTO temporal_implicit VALUES (1, 'Initial value');
UPDATE temporal_implicit SET note='Current value' WHERE id=1;

CREATE DATABASE cowboy_history_visibility;
USE cowboy_history_visibility;
CREATE TABLE limited_history (
    id int PRIMARY KEY,
    row_start varchar(32),
    row_end varchar(32),
    real_start timestamp(6) GENERATED ALWAYS AS ROW START INVISIBLE,
    real_end timestamp(6) GENERATED ALWAYS AS ROW END INVISIBLE,
    PERIOD FOR SYSTEM_TIME (real_start, real_end)
) ENGINE=InnoDB WITH SYSTEM VERSIONING;
INSERT INTO limited_history (id,row_start,row_end) VALUES (1,'ordinary value','ordinary value');
CREATE USER 'cowboy_history_limited'@'%' IDENTIFIED BY 'cowboy-mysql-fixture';
GRANT SELECT (id,row_start,row_end) ON limited_history TO 'cowboy_history_limited'@'%';
