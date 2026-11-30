CREATE EXTENSION IF NOT EXISTS citus;
SELECT citus_set_coordinator_host('localhost', 5432);
CREATE TABLE public.cowboy_fixture_citus (id integer PRIMARY KEY);
SELECT citus_add_local_table_to_metadata('public.cowboy_fixture_citus');
