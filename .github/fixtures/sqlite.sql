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
