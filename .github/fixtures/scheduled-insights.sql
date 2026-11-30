CREATE EXTENSION pg_cron;
SELECT cron.schedule_in_database('cowboy fixture', '0 0 1 1 *', 'SELECT 42', current_database(), active := false);
INSERT INTO cron.job_run_details (jobid, database, username, command, status, return_message, start_time, end_time)
SELECT jobid, database, username, command, 'failed', 'fixture failure',
    '2025-01-01 00:00:00+00', '2025-01-01 00:00:01+00'
FROM cron.job WHERE jobname = 'cowboy fixture';

CREATE SCHEMA cowboy_partitions;
CREATE EXTENSION pg_partman WITH SCHEMA cowboy_partitions;
CREATE TABLE public.cowboy_fixture_partitioned (id bigint NOT NULL) PARTITION BY RANGE (id);
SELECT cowboy_partitions.create_partition('public.cowboy_fixture_partitioned', 'id', '100', p_premake := 2);

CREATE EXTENSION age;
LOAD 'age';
SET search_path = ag_catalog, pg_catalog;
SELECT ag_catalog.create_graph('cowboy_fixture_graph');
SELECT ag_catalog.create_vlabel('cowboy_fixture_graph', 'Depot');
SELECT ag_catalog.create_elabel('cowboy_fixture_graph', 'ROUTES_TO');
