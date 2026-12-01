-- Fixture for the Cassandra and ScyllaDB extras (README, Cassandra cluster, schema and cells), after cql.cql (which
-- makes cowboy_reader). cowboy_extras has a user-defined type, a materialized view (Cassandra needs
-- materialized_views_enabled), rows written with explicit timestamps and TTLs, a counter, a table with non-default
-- options, and a 60-row partition that ScyllaDB records in system.large_partitions once
-- compaction_rows_count_warning_threshold is under 60 and the table is flushed. cowboy_tablets uses
-- NetworkTopologyStrategy, so ScyllaDB 6 gives it tablets. User-defined functions are in cql-extras-udf.cql.
CREATE KEYSPACE cowboy_extras WITH replication = {'class': 'SimpleStrategy', 'replication_factor': 1};
CREATE TYPE cowboy_extras.address (street text, city text, zip int);
CREATE TABLE cowboy_extras.depots (region text, name text, manager text, capacity int, address frozen<address>, tags set<text>,
  PRIMARY KEY ((region), name));
CREATE MATERIALIZED VIEW cowboy_extras.depots_by_manager AS SELECT region, name, manager FROM cowboy_extras.depots
  WHERE manager IS NOT NULL AND region IS NOT NULL AND name IS NOT NULL PRIMARY KEY (manager, region, name);
INSERT INTO cowboy_extras.depots (region, name, manager, capacity, address, tags)
  VALUES ('west', 'alpha', 'Rosa', 40, {street: '1 Main St', city: 'Reno', zip: 89501}, {'cold', 'dry'}) USING TIMESTAMP 1700000000000000;
INSERT INTO cowboy_extras.depots (region, name, capacity) VALUES ('west', 'beta', 12) USING TIMESTAMP 1700000000000000;
UPDATE cowboy_extras.depots USING TTL 86400 AND TIMESTAMP 1700000100000000 SET manager = 'Lee' WHERE region = 'west' AND name = 'beta';
CREATE TABLE cowboy_extras.depot_visits (name text PRIMARY KEY, visits counter);
UPDATE cowboy_extras.depot_visits SET visits = visits + 3 WHERE name = 'alpha';
CREATE TABLE cowboy_extras.events (day date, at timestamp, kind text, PRIMARY KEY ((day), at)) WITH CLUSTERING ORDER BY (at DESC)
  AND compaction = {'class': 'TimeWindowCompactionStrategy', 'compaction_window_unit': 'HOURS', 'compaction_window_size': 6}
  AND caching = {'keys': 'ALL', 'rows_per_partition': '10'} AND bloom_filter_fp_chance = 0.05 AND gc_grace_seconds = 3600
  AND default_time_to_live = 604800 AND speculative_retry = '95PERCENTILE' AND memtable_flush_period_in_ms = 60000
  AND comment = 'Six-hour windows, kept a week';
INSERT INTO cowboy_extras.events (day, at, kind) VALUES ('2024-03-01', '2024-03-01 06:30:00+0000', 'arrival') USING TIMESTAMP 1709274600000000;
CREATE TABLE cowboy_extras.readings (probe text, step int, celsius double, PRIMARY KEY ((probe), step));
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 1, 2.1);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 2, 2.2);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 3, 2.3);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 4, 2.4);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 5, 2.5);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 6, 2.6);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 7, 2.7);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 8, 2.8);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 9, 2.9);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 10, 3.0);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 11, 3.1);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 12, 3.2);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 13, 3.3);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 14, 3.4);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 15, 3.5);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 16, 3.6);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 17, 3.7);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 18, 3.8);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 19, 3.9);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 20, 4.0);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 21, 4.1);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 22, 4.2);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 23, 4.3);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 24, 4.4);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 25, 4.5);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 26, 4.6);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 27, 4.7);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 28, 4.8);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 29, 4.9);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 30, 5.0);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 31, 5.1);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 32, 5.2);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 33, 5.3);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 34, 5.4);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 35, 5.5);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 36, 5.6);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 37, 5.7);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 38, 5.8);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 39, 5.9);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 40, 6.0);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 41, 6.1);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 42, 6.2);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 43, 6.3);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 44, 6.4);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 45, 6.5);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 46, 6.6);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 47, 6.7);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 48, 6.8);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 49, 6.9);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 50, 7.0);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 51, 7.1);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 52, 7.2);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 53, 7.3);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 54, 7.4);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 55, 7.5);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 56, 7.6);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 57, 7.7);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 58, 7.8);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 59, 7.9);
INSERT INTO cowboy_extras.readings (probe, step, celsius) VALUES ('probe-1', 60, 8.0);
GRANT SELECT ON KEYSPACE cowboy_extras TO cowboy_reader;
CREATE KEYSPACE cowboy_tablets WITH replication = {'class': 'NetworkTopologyStrategy', 'datacenter1': 1};
CREATE TABLE cowboy_tablets.parcels (id int PRIMARY KEY, label text);
INSERT INTO cowboy_tablets.parcels (id, label) VALUES (1, 'first parcel');
GRANT SELECT ON KEYSPACE cowboy_tablets TO cowboy_reader;
