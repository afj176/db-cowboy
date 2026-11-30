-- Run against a disposable copy of sqlite.sql's database.
DROP INDEX "shipment""sort";
UPDATE "ship""ments" SET note=NULL;
PRAGMA writable_schema=ON;
UPDATE sqlite_schema SET sql=replace(sql, 'note TEXT,', 'note TEXT NOT NULL,') WHERE name='ship"ments';
PRAGMA writable_schema=OFF;
