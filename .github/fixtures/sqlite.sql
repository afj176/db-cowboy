CREATE TABLE "ship""ments" (
  id INTEGER PRIMARY KEY,
  note TEXT,
  packet BLOB,
  copy TEXT GENERATED ALWAYS AS (note || ' copy') STORED
);
CREATE VIEW outbound AS SELECT id, note FROM "ship""ments";
CREATE UNIQUE INDEX "shipment""sort" ON "ship""ments" (lower(note) COLLATE NOCASE DESC, id) WHERE note IS NOT NULL;
CREATE TABLE "shipping lanes" (zone TEXT, code TEXT, PRIMARY KEY (zone, code)) WITHOUT ROWID;
CREATE TABLE "lane notes" (
  zone TEXT, code TEXT, backup_zone TEXT, backup_code TEXT,
  FOREIGN KEY (zone, code) REFERENCES "shipping lanes" (zone, code) ON UPDATE CASCADE ON DELETE RESTRICT,
  FOREIGN KEY (backup_zone, backup_code) REFERENCES "shipping lanes" ON DELETE SET NULL
);
WITH RECURSIVE seq(id) AS (VALUES(1) UNION ALL SELECT id + 1 FROM seq WHERE id < 121)
INSERT INTO "ship""ments" (id, note, packet)
SELECT id, CASE WHEN id = 1 THEN NULL ELSE 'Shipment ' || id END, X'FF0009' FROM seq;
-- For the space analyzer: rows that spill onto overflow pages (a rowid table and a WITHOUT ROWID table), and free
-- pages left behind by a dropped table.
WITH RECURSIVE seq(id) AS (VALUES(1) UNION ALL SELECT id + 1 FROM seq WHERE id < 40)
INSERT INTO "shipping lanes" (zone, code) SELECT 'zone ' || id, replace(hex(zeroblob(1500 + id * 97)), '00', 'c') FROM seq;
WITH RECURSIVE seq(id) AS (VALUES(1) UNION ALL SELECT id + 1 FROM seq WHERE id < 60)
INSERT INTO "lane notes" (zone, code, backup_zone) SELECT NULL, NULL, replace(hex(zeroblob(4000 + id * 211)), '00', 'n') FROM seq;
CREATE TABLE scratch (data BLOB);
WITH RECURSIVE seq(id) AS (VALUES(1) UNION ALL SELECT id + 1 FROM seq WHERE id < 200)
INSERT INTO scratch SELECT zeroblob(2000) FROM seq;
DROP TABLE scratch;
