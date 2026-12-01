-- Reviewed row edits (MySQL 8.4, MariaDB 11.8 and 11.4). Loaded after mysql.sql, which creates cowboy_reader.
-- The checks reset these rows themselves through cowboy_writer (DELETE and INSERT, no TRUNCATE), so they can run
-- again on the same servers; the rows below are the starting state they reset to.
DROP DATABASE IF EXISTS cowboy_edits;
CREATE DATABASE cowboy_edits CHARACTER SET utf8mb4;
USE cowboy_edits;

-- A primary-key table with auto_increment, nullable columns, a default, generated columns (virtual and stored) and
-- values that only round-trip exactly in server text form: float, decimal, datetime with fractions, JSON, binary.
CREATE TABLE parcels (
  id int NOT NULL AUTO_INCREMENT PRIMARY KEY,
  label varchar(60) NOT NULL,
  weight float NULL,
  price decimal(10,2) NULL,
  shipped_at datetime(3) NULL,
  meta json NULL,
  tag varbinary(16) NULL,
  note varchar(80) NULL DEFAULT 'none',
  label_upper varchar(60) GENERATED ALWAYS AS (upper(label)) VIRTUAL,
  label_length int GENERATED ALWAYS AS (char_length(label)) STORED
) ENGINE=InnoDB;
INSERT INTO parcels (id,label,weight,price,shipped_at,meta,tag,note) VALUES
  (1,'Saddle',2.5,19.99,'2024-03-01 10:15:30.125','{"color": "brown", "sizes": [1, 2]}',X'00FF10',NULL),
  (2,'Lasso',0.1,5.00,'2024-03-02 08:00:00.000','{"length": 12}',X'CAFE','coiled'),
  (3,'Spurs',NULL,NULL,NULL,NULL,NULL,DEFAULT);

-- A composite primary key.
CREATE TABLE routes (
  zone int NOT NULL,
  code int NOT NULL,
  name varchar(40) NOT NULL,
  PRIMARY KEY (zone, code)
) ENGINE=InnoDB;
INSERT INTO routes VALUES (1,1,'North'),(1,2,'North east'),(2,1,'South');

-- No primary key, but a UNIQUE NOT NULL key the edits use instead.
CREATE TABLE badges (
  code varchar(20) NOT NULL,
  holder varchar(40) NULL,
  UNIQUE KEY badge_code (code)
) ENGINE=InnoDB;
INSERT INTO badges VALUES ('B-1','Ada'),('B-2',NULL);

-- No key at all: inserts only, update and delete are refused.
CREATE TABLE loose_notes (
  body varchar(40) NULL
) ENGINE=InnoDB;
INSERT INTO loose_notes VALUES ('first'),('second');

-- A non-transactional engine: refused.
CREATE TABLE archive_log (
  id int NOT NULL PRIMARY KEY,
  body varchar(40) NULL
) ENGINE=MyISAM;
INSERT INTO archive_log VALUES (1,'old');

-- A view: refused.
CREATE VIEW parcel_labels AS SELECT id, label FROM parcels;

CREATE USER IF NOT EXISTS 'cowboy_writer'@'%' IDENTIFIED BY 'cowboy-mysql-writer';
GRANT SELECT, INSERT, UPDATE, DELETE ON cowboy_edits.* TO 'cowboy_writer'@'%';
-- The reader can browse the database; applying edits as the reader fails with the permission message.
GRANT SELECT, SHOW VIEW ON cowboy_edits.* TO 'cowboy_reader'@'%';
