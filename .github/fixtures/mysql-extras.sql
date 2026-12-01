-- Fixture for the MySQL and MariaDB extras (README, MySQL and MariaDB extras): column histograms, schema objects and
-- activity, in their own database so the main fixture's tables stay as they are. MariaDB's sequence and
-- system-versioned history are in mariadb-extras.sql, run after this file.
CREATE DATABASE cowboy_extras CHARACTER SET utf8mb4;
USE cowboy_extras;
CREATE TABLE parcels (
  id int PRIMARY KEY,
  weight int NOT NULL,
  zone varchar(10) NOT NULL,
  details json,
  label varchar(40) GENERATED ALWAYS AS (concat(zone, '-', id)) VIRTUAL,
  heavy tinyint GENERATED ALWAYS AS (weight > 50) STORED,
  KEY parcels_zone (zone)
) ENGINE=InnoDB;
INSERT INTO parcels (id, weight, zone, details)
SELECT id, FLOOR(id * id / 400), ELT(1 + id % 4, 'north', 'east', 'south', 'west'), JSON_OBJECT('fragile', id % 2 = 0)
FROM (WITH RECURSIVE n AS (SELECT 1 AS id UNION ALL SELECT id + 1 FROM n WHERE id < 200) SELECT id FROM n) AS numbers;
-- Invisible to the optimizer: INVISIBLE on MySQL, IGNORED on MariaDB.
CREATE INDEX parcels_weight ON parcels (weight);
/*!80000 ALTER TABLE parcels ALTER INDEX parcels_weight INVISIBLE */;
/*M!100600 ALTER TABLE parcels ALTER INDEX parcels_weight IGNORED */;
-- Histograms: MySQL keeps them in the data dictionary, MariaDB in mysql.column_stats.
/*!80000 ANALYZE TABLE parcels UPDATE HISTOGRAM ON weight, zone WITH 8 BUCKETS */;
/*M!100000 SET SESSION histogram_size = 8 */;
/*M!100000 ANALYZE TABLE parcels PERSISTENT FOR COLUMNS (weight, zone) INDEXES () */;
CREATE FUNCTION is_heavy(weight int) RETURNS tinyint DETERMINISTIC RETURN weight > 50;
CREATE PROCEDURE parcels_in_zone(IN wanted varchar(10), OUT total int) READS SQL DATA
  SELECT COUNT(*) INTO total FROM parcels WHERE zone = wanted;
CREATE TRIGGER parcels_weight_check BEFORE INSERT ON parcels FOR EACH ROW SET NEW.weight = GREATEST(NEW.weight, 0);
CREATE EVENT parcels_tidy ON SCHEDULE EVERY 1 DAY STARTS '2030-01-01 00:00:00' DISABLE
  DO DELETE FROM parcels WHERE weight < 0;
-- What the reader needs to see these: SHOW VIEW and SELECT for tables, TRIGGER for triggers, EVENT for events,
-- SHOW_ROUTINE (MySQL 8.0.20+) for routine bodies, and SELECT on performance_schema.threads for activity.
GRANT SELECT, SHOW VIEW, TRIGGER, EVENT ON cowboy_extras.* TO 'cowboy_reader'@'%';
/*!80020 GRANT SHOW_ROUTINE ON *.* TO 'cowboy_reader'@'%' */;
GRANT SELECT ON performance_schema.threads TO 'cowboy_reader'@'%';
