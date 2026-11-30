-- Run as the fixture administrator on an isolated server with Performance Schema enabled.
CREATE USER 'cowboy_digest_reader'@'%' IDENTIFIED BY 'cowboy-mysql-fixture';
GRANT SELECT ON cowboy_fixture.* TO 'cowboy_digest_reader'@'%';
GRANT SELECT ON performance_schema.events_statements_summary_by_digest TO 'cowboy_digest_reader'@'%';
-- The health view's index and table statistics. PROCESS stays ungranted, so the latest deadlock says what it needs.
GRANT SELECT ON performance_schema.table_io_waits_summary_by_index_usage TO 'cowboy_digest_reader'@'%';
GRANT SELECT ON performance_schema.table_io_waits_summary_by_table TO 'cowboy_digest_reader'@'%';
GRANT SELECT ON performance_schema.data_lock_waits TO 'cowboy_digest_reader'@'%';
GRANT SELECT ON performance_schema.data_locks TO 'cowboy_digest_reader'@'%';
CREATE DATABASE cowboy_outside_fixture;
USE cowboy_outside_fixture;
CREATE TABLE outside_digest_probe (id int PRIMARY KEY);
SELECT id FROM outside_digest_probe;
USE cowboy_fixture;
SELECT note FROM shipments WHERE id = 42;
