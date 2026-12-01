-- MariaDB-only extras, run after mysql-extras.sql: a sequence, column histograms the reader may read, and a
-- system-versioned table whose history was written at fixed moments, for the time travel view.
USE cowboy_extras;
CREATE SEQUENCE parcel_numbers START WITH 1000 INCREMENT BY 10 MAXVALUE 99999 CACHE 20;
CREATE TABLE prices (
  id int PRIMARY KEY,
  zone varchar(10) NOT NULL,
  price decimal(8,2) NOT NULL
) ENGINE=InnoDB WITH SYSTEM VERSIONING;
SET @@timestamp = UNIX_TIMESTAMP('2024-01-01 00:00:00');
INSERT INTO prices VALUES (1, 'north', 5.00), (2, 'east', 6.00);
SET @@timestamp = UNIX_TIMESTAMP('2024-06-01 00:00:00');
UPDATE prices SET price = 5.50 WHERE id = 1;
INSERT INTO prices VALUES (3, 'south', 7.00);
SET @@timestamp = UNIX_TIMESTAMP('2025-01-01 00:00:00');
DELETE FROM prices WHERE id = 2;
SET @@timestamp = DEFAULT;
-- Histograms need SELECT on mysql.column_stats; routine bodies need SHOW CREATE ROUTINE (MariaDB 11.3+).
GRANT SELECT ON mysql.column_stats TO 'cowboy_reader'@'%';
GRANT SHOW CREATE ROUTINE ON cowboy_extras.* TO 'cowboy_reader'@'%';
