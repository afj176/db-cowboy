CREATE SCHEMA "cowboy spatial";
CREATE EXTENSION postgis WITH SCHEMA "cowboy spatial";
CREATE TABLE public.cowboy_fixture_spatial (
    id integer PRIMARY KEY,
    planar "cowboy spatial".geometry(Polygon, 4326),
    geodesic "cowboy spatial".geography(Point, 4326)
);
INSERT INTO public.cowboy_fixture_spatial VALUES
    (1, 'SRID=4326;POLYGON((0 0, 4 0, 4 4, 0 4, 0 0))', 'SRID=4326;POINT(10 20)'),
    (2, 'SRID=4326;POLYGON EMPTY', NULL);
