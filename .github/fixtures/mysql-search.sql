-- Search fixture for MySQL and MariaDB: a FULLTEXT index in its own database, so the main fixture's tables stay as
-- they are. Vector tables for MariaDB 11.7+ are in mariadb-vectors.sql.
CREATE DATABASE cowboy_search CHARACTER SET utf8mb4;
USE cowboy_search;
CREATE TABLE notes (
  id int PRIMARY KEY,
  title varchar(100) NOT NULL,
  body text NOT NULL,
  FULLTEXT KEY notes_text (title, body)
) ENGINE=InnoDB;
INSERT INTO notes VALUES
  (1, 'Harbour delay', 'The parcel shipment waits at the harbour for customs.'),
  (2, 'Rail freight', 'A shipment of parcels left by rail; the parcel count matched.'),
  (3, 'Warehouse', 'Nothing to report from the warehouse.'),
  (4, 'Customs', 'Customs cleared the parcel shipment after a shipment check and a parcel check.');
GRANT SELECT ON cowboy_search.* TO 'cowboy_reader'@'%';
