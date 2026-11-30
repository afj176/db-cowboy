CREATE SCHEMA cowboy_vector;
CREATE EXTENSION vector WITH SCHEMA cowboy_vector;

CREATE TABLE public.dbcowboy_vector_lab (
    id integer PRIMARY KEY,
    label text NOT NULL,
    model text,
    model_revision text,
    pipeline text,
    embedding cowboy_vector.vector,
    half_embedding cowboy_vector.halfvec(3)
);

INSERT INTO public.dbcowboy_vector_lab VALUES
    (1, 'Anchor', 'a', 'r1', 'clean', '[1,0,0]', '[1,0,0]'),
    (2, 'Near', 'a', 'r1', 'clean', '[0.9,0.1,0]', '[0.9,0.1,0]'),
    (3, 'Other model', 'b', NULL, 'clean', '[1,0,0]', '[1,0,0]'),
    (4, 'Missing', 'a', 'r1', 'clean', NULL, NULL),
    (5, 'Zero', 'a', 'r1', 'clean', '[0,0,0]', '[0,0,0]'),
    (6, 'Other dimensions', 'a', 'r1', 'clean', '[1,0]', NULL);

GRANT USAGE ON SCHEMA cowboy_vector TO dbcowboy_restricted;
GRANT SELECT (id, label, embedding) ON public.dbcowboy_vector_lab TO dbcowboy_restricted;
GRANT SELECT (embedding) ON public.dbcowboy_vector_lab TO dbcowboy_empty;

CREATE TABLE public.dbcowboy_vector_ann (
    id integer PRIMARY KEY,
    embedding cowboy_vector.vector(3) NOT NULL
);
INSERT INTO public.dbcowboy_vector_ann
SELECT i, ARRAY[1.0, i / 3000.0, (i / 3000.0) ^ 2]::real[]::cowboy_vector.vector
FROM generate_series(1, 3000) i;
CREATE INDEX dbcowboy_vector_ann_cosine ON public.dbcowboy_vector_ann
    USING hnsw (embedding cowboy_vector.vector_cosine_ops);
ANALYZE public.dbcowboy_vector_ann;

CREATE TABLE public.dbcowboy_extension_array (embeddings cowboy_vector.vector[]);
CREATE VIEW public.dbcowboy_vector_readonly AS SELECT id, half_embedding FROM public.dbcowboy_vector_lab;

CREATE TABLE public.dbcowboy_sparse_vector_draft (id integer PRIMARY KEY, embedding cowboy_vector.sparsevec(5000));
INSERT INTO public.dbcowboy_sparse_vector_draft VALUES (1, '{1:1,5000:0.5}/5000'), (2, '{42:2}/5000');

CREATE TABLE public.dbcowboy_vector_documents (id integer PRIMARY KEY, title text NOT NULL);
INSERT INTO public.dbcowboy_vector_documents VALUES (1, 'Anchor document'), (2, 'Shared document'),
    (3, 'Left document'), (4, 'Right document');
CREATE TABLE public.dbcowboy_vector_pipeline (
    id integer PRIMARY KEY,
    document_id integer NOT NULL REFERENCES public.dbcowboy_vector_documents,
    pipeline text NOT NULL,
    embedding cowboy_vector.vector(3) NOT NULL
);
INSERT INTO public.dbcowboy_vector_pipeline VALUES
    (1, 1, 'left', '[1,0,0]'), (2, 2, 'left', '[0.9,0.1,0]'), (3, 3, 'left', '[0,1,0]'),
    (4, 1, 'right', '[1,0,0]'), (5, 2, 'right', '[0,1,0]'), (6, 4, 'right', '[0.9,0.1,0]'),
    (7, 1, 'right', '[0.9,0.1,0]');
