CREATE SCHEMA "cowboy insights";
CREATE EXTENSION pg_trgm WITH SCHEMA "cowboy insights";
CREATE EXTENSION pg_buffercache WITH SCHEMA "cowboy insights";
CREATE EXTENSION pg_stat_statements WITH SCHEMA "cowboy insights";
CREATE EXTENSION postgres_fdw WITH SCHEMA "cowboy insights";

CREATE SERVER cowboy_fixture_remote FOREIGN DATA WRAPPER postgres_fdw
    OPTIONS (host 'unused.example', port '5432', dbname 'fixture');
CREATE USER MAPPING FOR CURRENT_USER SERVER cowboy_fixture_remote
    OPTIONS (user 'fixture', password 'fixture-mapping-secret');
CREATE FOREIGN TABLE public.cowboy_fixture_foreign (id integer)
    SERVER cowboy_fixture_remote OPTIONS (schema_name 'public', table_name 'shipments');

SELECT count(*) AS fixture_statement FROM public.shipments;
