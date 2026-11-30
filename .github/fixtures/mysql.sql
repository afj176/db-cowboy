CREATE DATABASE cowboy_fixture CHARACTER SET utf8mb4;
USE cowboy_fixture;
CREATE TABLE digits (n int PRIMARY KEY);
INSERT INTO digits VALUES (0),(1),(2),(3),(4),(5),(6),(7),(8),(9);
CREATE TABLE shipments (
  id int PRIMARY KEY,
  note varchar(120),
  packet varbinary(20),
  note_copy varchar(128) GENERATED ALWAYS AS (concat(note, ' copy')) STORED
) ENGINE=InnoDB;
INSERT INTO shipments (id,note,packet)
SELECT id, IF(id = 1, NULL, concat('Shipment ', id)), X'FF0009'
FROM (SELECT 1 + a.n*100 + b.n*10 + c.n AS id FROM digits a CROSS JOIN digits b CROSS JOIN digits c) numbers
WHERE id <= 121;
DROP TABLE digits;
CREATE VIEW outbound AS SELECT id,note FROM shipments;
CREATE INDEX shipment_prefix ON shipments (note(12), id);
/*!80013 CREATE INDEX shipment_lower ON shipments ((lower(note))) INVISIBLE */;
/*M!100600 ALTER TABLE shipments ALTER INDEX shipment_prefix IGNORED */;
CREATE TABLE lanes (zone int NOT NULL, code int NOT NULL, PRIMARY KEY (zone, code)) ENGINE=InnoDB;
CREATE TABLE `lane``notes` (
  zone int NOT NULL, code int NOT NULL,
  CONSTRAINT lane_lookup FOREIGN KEY (zone, code) REFERENCES lanes (zone, code) ON UPDATE CASCADE ON DELETE RESTRICT
) ENGINE=InnoDB;
-- Covered by the primary key (zone, code): the health view reports it as redundant.
CREATE INDEX lanes_zone ON lanes (zone);
CREATE USER 'cowboy_reader'@'%' IDENTIFIED BY 'cowboy-mysql-fixture';
GRANT SELECT, SHOW VIEW ON cowboy_fixture.* TO 'cowboy_reader'@'%';
