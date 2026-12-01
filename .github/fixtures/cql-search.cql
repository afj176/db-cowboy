-- Search fixture for Cassandra 5.0+, after cql.cql (which makes cowboy_reader): storage-attached indexes and vector
-- columns in their own keyspace. cargo has a cosine SAI index (north [1,0,0], east [0,1,0], northeast [0.7071,0.7071,0]);
-- loose has a vector column without one, which ANN can't search.
CREATE KEYSPACE cowboy_search WITH replication = {'class': 'SimpleStrategy', 'replication_factor': 1};
CREATE TABLE cowboy_search.cargo (id text PRIMARY KEY, title text, kind text, embedding vector<float, 3>);
CREATE INDEX cargo_embedding ON cowboy_search.cargo (embedding) USING 'sai' WITH OPTIONS = {'similarity_function': 'COSINE'};
CREATE INDEX cargo_kind ON cowboy_search.cargo (kind) USING 'sai';
INSERT INTO cowboy_search.cargo (id, title, kind, embedding) VALUES ('north', 'cold crate north', 'cold', [1, 0, 0]);
INSERT INTO cowboy_search.cargo (id, title, kind, embedding) VALUES ('east', 'dry crate east', 'dry', [0, 1, 0]);
INSERT INTO cowboy_search.cargo (id, title, kind, embedding) VALUES ('northeast', 'cold pallet northeast', 'cold', [0.7071, 0.7071, 0]);
CREATE TABLE cowboy_search.loose (id int PRIMARY KEY, embedding vector<float, 2>);
INSERT INTO cowboy_search.loose (id, embedding) VALUES (1, [1, 0]);
GRANT SELECT ON KEYSPACE cowboy_search TO cowboy_reader;
