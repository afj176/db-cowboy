CREATE EXTENSION IF NOT EXISTS pgmq;
SELECT pgmq.create('cowboy_fixture_queue');
SELECT pgmq.send('cowboy_fixture_queue', '{"sample":1}'::jsonb);
SELECT pgmq.send('cowboy_fixture_queue', '{"sample":2}'::jsonb);
SELECT msg_id FROM pgmq.read('cowboy_fixture_queue', 600, 1);
