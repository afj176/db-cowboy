CREATE TABLE public.dbcowboy_ci_fixture (marker uuid PRIMARY KEY);
INSERT INTO public.dbcowboy_ci_fixture VALUES ('71d11840-fd52-460a-871b-e4134b17c232');

CREATE ROLE dbcowboy_restricted LOGIN PASSWORD 'cowboy-discovery-fixture';
CREATE ROLE dbcowboy_empty LOGIN PASSWORD 'cowboy-discovery-fixture';
CREATE SCHEMA cowboy_visible;
CREATE SCHEMA cowboy_hidden;
GRANT USAGE ON SCHEMA cowboy_visible TO dbcowboy_restricted;
CREATE TABLE cowboy_visible.parent (id integer PRIMARY KEY);
CREATE TABLE cowboy_hidden.parent (id integer PRIMARY KEY);
CREATE TABLE cowboy_visible.child (
    id integer PRIMARY KEY,
    visible_id integer CONSTRAINT visible_link REFERENCES cowboy_visible.parent,
    hidden_id integer CONSTRAINT hidden_link REFERENCES cowboy_hidden.parent
);
CREATE TABLE cowboy_visible.column_only (discovery_hint text, withheld text PRIMARY KEY);
INSERT INTO cowboy_visible.parent VALUES (1);
INSERT INTO cowboy_hidden.parent VALUES (99);
INSERT INTO cowboy_visible.child VALUES (10, 1, 99);
INSERT INTO cowboy_visible.column_only VALUES ('available', 'unavailable');
GRANT SELECT ON cowboy_visible.parent, cowboy_visible.child, cowboy_hidden.parent TO dbcowboy_restricted;
GRANT INSERT, UPDATE (visible_id) ON cowboy_visible.child TO dbcowboy_restricted;
GRANT SELECT (discovery_hint) ON cowboy_visible.column_only TO dbcowboy_restricted;

CREATE TYPE public."shipment condition" AS ENUM ('ready', 'on hold');
CREATE TABLE public.row_editor_fixture (
    id integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    label text NOT NULL DEFAULT 'Default label',
    payload jsonb,
    keywords text[],
    condition public."shipment condition" NOT NULL DEFAULT 'ready',
    reference_table regclass NOT NULL DEFAULT 'public.dbcowboy_ci_fixture'::regclass,
    display_label text GENERATED ALWAYS AS (upper(label)) STORED
);
CREATE TABLE public.depots (code text PRIMARY KEY);
INSERT INTO public.depots VALUES ('DEN');
CREATE TABLE public.shipments (
    id integer PRIMARY KEY,
    destination text NOT NULL,
    depot text NOT NULL DEFAULT 'DEN',
    CONSTRAINT shipment_depot FOREIGN KEY (depot) REFERENCES public.depots(code)
);
INSERT INTO public.shipments (id, destination) VALUES
    (101, 'Durango'), (102, 'Laramie'), (103, 'Flagstaff');
CREATE INDEX shipment_destination_idx ON public.shipments (destination);

CREATE TABLE public.shipment_archive (id integer PRIMARY KEY) PARTITION BY RANGE (id);
CREATE TABLE public.shipment_archive_a PARTITION OF public.shipment_archive FOR VALUES FROM (0) TO (100)
    PARTITION BY RANGE (id);
CREATE TABLE public.shipment_archive_a_low PARTITION OF public.shipment_archive_a FOR VALUES FROM (0) TO (50);
CREATE TABLE public.shipment_archive_b PARTITION OF public.shipment_archive FOR VALUES FROM (100) TO (200);
INSERT INTO public.shipment_archive VALUES (25), (125);

CREATE SCHEMA "routes.archive";
CREATE TABLE "routes.archive"."route.zone" (
    a integer,
    b integer,
    PRIMARY KEY (a, b)
);
CREATE TABLE public.route_assignments (
    id integer PRIMARY KEY,
    zone_b integer,
    "Zone A" integer,
    previous_assignment integer,
    CONSTRAINT route_zone_fk FOREIGN KEY ("Zone A", zone_b) REFERENCES "routes.archive"."route.zone" (a, b),
    CONSTRAINT previous_assignment_fk FOREIGN KEY (previous_assignment) REFERENCES public.route_assignments (id)
);
CREATE TABLE public.route_audit (
    assignment integer REFERENCES public.route_assignments(id)
);
INSERT INTO "routes.archive"."route.zone" VALUES (2, 7);
INSERT INTO public.route_assignments (id, zone_b, "Zone A") VALUES (10, 7, 2);

CREATE TABLE "routes.archive"."route.label" ("Path key" text[] PRIMARY KEY);
CREATE TABLE public.route_labels (
    id integer PRIMARY KEY,
    label text[] REFERENCES "routes.archive"."route.label"("Path key")
);
INSERT INTO "routes.archive"."route.label" VALUES (ARRAY['north,west', E'can''t\\reroute']);
INSERT INTO public.route_labels VALUES (1, ARRAY['north,west', E'can''t\\reroute']), (2, NULL);

CREATE TABLE public.route_checkpoints (
    checkpoint integer,
    route integer,
    PRIMARY KEY (route, checkpoint)
);
INSERT INTO public.route_checkpoints (route, checkpoint)
    SELECT route, checkpoint
    FROM generate_series(1, 3) route CROSS JOIN generate_series(1, 100) checkpoint
    ORDER BY checkpoint DESC, route DESC;
