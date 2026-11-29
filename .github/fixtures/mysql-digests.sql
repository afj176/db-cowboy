-- Run as the fixture administrator on an isolated server with Performance Schema enabled.
CREATE USER 'cowboy_digest_reader'@'%' IDENTIFIED BY 'cowboy-mysql-fixture';
GRANT SELECT ON cowboy_fixture.* TO 'cowboy_digest_reader'@'%';
GRANT SELECT ON performance_schema.events_statements_summary_by_digest TO 'cowboy_digest_reader'@'%';
CREATE DATABASE cowboy_outside_fixture;
USE cowboy_outside_fixture;
CREATE TABLE outside_digest_probe (id int PRIMARY KEY);
SELECT id FROM outside_digest_probe;
USE cowboy_fixture;
SELECT note FROM shipments WHERE id = 42;
