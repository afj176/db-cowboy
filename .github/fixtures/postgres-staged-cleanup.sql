SELECT NOT EXISTS (SELECT FROM public.row_editor_fixture WHERE starts_with(label, 'startup-'))
   AND NOT EXISTS (SELECT FROM pg_catalog.pg_tables WHERE schemaname = 'public' AND starts_with(tablename, 'startup_batch_'));
