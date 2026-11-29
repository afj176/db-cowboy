CREATE EXTENSION IF NOT EXISTS timescaledb;
CREATE TABLE public.cowboy_fixture_hypertable (recorded_at timestamptz NOT NULL, value integer);
SELECT create_hypertable('public.cowboy_fixture_hypertable', by_range('recorded_at'));
INSERT INTO public.cowboy_fixture_hypertable VALUES ('2026-01-01 00:00:00+00', 42);

CREATE PROCEDURE public.cowboy_fixture_job(job_id integer, config jsonb) LANGUAGE SQL AS 'SELECT 1';
SELECT add_job('public.cowboy_fixture_job', '1 day', scheduled => false);
