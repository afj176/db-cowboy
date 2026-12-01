-- Vector fixture for MariaDB 11.7+, after mysql-search.sql: a table with a cosine vector index (north [1,0,0],
-- east [0,1,0], northeast [0.7071,0.7071,0]) and one with a vector column and no index.
USE cowboy_search;
CREATE TABLE cargo (
  id varchar(20) PRIMARY KEY,
  title varchar(100) NOT NULL,
  embedding VECTOR(3) NOT NULL,
  VECTOR INDEX cargo_embedding (embedding) DISTANCE=cosine
);
INSERT INTO cargo VALUES
  ('north', 'cold crate north', VEC_FromText('[1,0,0]')),
  ('east', 'dry crate east', VEC_FromText('[0,1,0]')),
  ('northeast', 'cold pallet northeast', VEC_FromText('[0.7071,0.7071,0]'));
CREATE TABLE loose (id int PRIMARY KEY, embedding VECTOR(2));
INSERT INTO loose VALUES (1, VEC_FromText('[1,0]')), (2, VEC_FromText('[0,1]')), (3, NULL);
