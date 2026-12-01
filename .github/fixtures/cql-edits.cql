-- Reviewed row edits (Cassandra 5.0 and ScyllaDB 6.2). Loaded after cql.cql, which creates cowboy_reader. The checks
-- reset these tables themselves through cowboy_writer (TRUNCATE, then the rows below), so they can run again on the
-- same servers; the rows below are the starting state they reset to. No default TTL: the rows stay until a reset.
CREATE KEYSPACE cowboy_edits WITH replication = {'class': 'SimpleStrategy', 'replication_factor': 1};
CREATE TYPE cowboy_edits.address (street text, city text, zip int);

-- A simple primary key with scalar types that only round-trip as exact CQL literals: double, decimal, timestamp with
-- milliseconds, blob, boolean, uuid and a varint.
CREATE TABLE cowboy_edits.parcels (
  id int PRIMARY KEY,
  label text,
  weight double,
  price decimal,
  shipped timestamp,
  tag blob,
  fragile boolean,
  ref uuid,
  serial varint
);
INSERT INTO cowboy_edits.parcels (id, label, weight, price, shipped, tag, fragile, ref, serial)
VALUES (1, 'Saddle', 2.5, 19.99, '2024-03-01 10:15:30.125+0000', 0x00ff10, true, 5b6962dd-3f90-4c93-8f61-eabfb4a03e57, 12345678901234567890);
INSERT INTO cowboy_edits.parcels (id, label, weight, price, tag) VALUES (2, 'Lasso', 0.1, 5.00, 0xcafe);
INSERT INTO cowboy_edits.parcels (id, label) VALUES (3, 'O''Hara spurs');

-- A composite partition key, two clustering columns (one descending), a static column, a date and a time.
CREATE TABLE cowboy_edits.legs (
  region text,
  depot text,
  day date,
  seq int,
  note text,
  eta time,
  crew text static,
  PRIMARY KEY ((region, depot), day, seq)
) WITH CLUSTERING ORDER BY (day DESC, seq ASC);
INSERT INTO cowboy_edits.legs (region, depot, day, seq, note, eta, crew) VALUES ('west', 'alpha', '2024-03-01', 1, 'North', '08:30:00', 'Ada');
INSERT INTO cowboy_edits.legs (region, depot, day, seq, note) VALUES ('west', 'alpha', '2024-03-01', 2, 'North east');
INSERT INTO cowboy_edits.legs (region, depot, day, seq, note) VALUES ('east', 'beta', '2024-03-02', 1, 'South');

-- Collections (non-frozen and frozen), a frozen and a non-frozen user-defined type, a tuple and a nested frozen value.
CREATE TABLE cowboy_edits.manifests (
  id text PRIMARY KEY,
  tags set<text>,
  stops list<int>,
  counts map<text, int>,
  origin frozen<address>,
  dest address,
  pair frozen<tuple<int, text>>,
  history frozen<list<frozen<map<text, int>>>>
);
INSERT INTO cowboy_edits.manifests (id, tags, stops, counts, origin, dest, pair, history)
VALUES ('m-1', {'cold', 'fragile'}, [3, 1, 2], {'boxes': 4, 'crates': 1}, {street: '1 Main St', city: 'Tombstone', zip: 85638},
        {street: '2 Oak Ave', city: 'Dodge', zip: 67801}, (7, 'seven'), [{'a': 1}, {'b': 2}]);
INSERT INTO cowboy_edits.manifests (id, tags) VALUES ('m-2', {'loose'});

-- A counter table: refused, counters only change by increments.
CREATE TABLE cowboy_edits.tallies (name text PRIMARY KEY, visits counter);
UPDATE cowboy_edits.tallies SET visits = visits + 3 WHERE name = 'alpha';

-- The writer may read and modify cowboy_edits only (lightweight transactions need SELECT as well as MODIFY); the
-- reader may browse it, and applying edits as the reader fails with the permission message.
CREATE ROLE cowboy_writer WITH PASSWORD = 'cowboy-cql-writer' AND LOGIN = true;
GRANT SELECT ON KEYSPACE cowboy_edits TO cowboy_writer;
GRANT MODIFY ON KEYSPACE cowboy_edits TO cowboy_writer;
GRANT SELECT ON KEYSPACE cowboy_edits TO cowboy_reader;
