#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct ExtensionInsight {
    struct Destination {
        std::string name, title;
        bool operator==(const Destination&) const = default;
    };

    static std::vector<Destination> destinations(const std::vector<std::string>& installed) {
        std::vector<Destination> choices;
        for (const auto& name : installed) {
            auto page = ExtensionInsight::page(name);
            if (!page) continue;
            choices.push_back({name, name.ends_with("_fdw") ? page->title + " · " + name : page->title});
        }
        const auto vectorInstalled = std::ranges::any_of(installed, [](const auto& name) {
            return name == "vector" || name == "vectorscale";
        });
        if (vectorInstalled) choices.push_back({"vector", "Vector Lab"});
        std::ranges::sort(choices, {}, &Destination::title);
        return choices;
    }

    struct Chart {
        struct Bar { std::string label, display; double value; };

        std::string title;
        std::vector<size_t> labelColumns;
        size_t valueColumn;
        std::optional<size_t> displayColumn = {};
        bool milliseconds = false;

        std::vector<Bar> bars(const std::vector<std::vector<std::string>>& rows) const {
            std::vector<Bar> output;
            for (const auto& row : rows) {
                if (output.size() == 15) break;
                if (row.size() <= valueColumn || std::ranges::any_of(labelColumns, [&](auto column) {
                    return row.size() <= column;
                })) continue;
                const auto& measurement = row[valueColumn];
                double value;
                const auto end = measurement.data() + measurement.size();
                const auto [parsed, error] = std::from_chars(measurement.data(), end, value);
                if (error != std::errc{} || parsed != end || !std::isfinite(value) || value < 0) continue;
                std::string label;
                for (const auto column : labelColumns) {
                    if (!label.empty()) label += '.';
                    label += row[column];
                }
                auto display = displayColumn && *displayColumn < row.size() ? row[*displayColumn] : measurement;
                if (milliseconds) display += " ms";
                output.push_back({std::move(label), std::move(display), value});
            }
            return output;
        }
    };

    struct Section {
        std::string title;
        std::string sql;
        std::optional<Chart> chart = {};
    };

    std::string title, note;
    std::vector<Section> sections;

    static std::optional<ExtensionInsight> page(std::string_view name) {
        if (name == "pg_stat_statements")
            return ExtensionInsight{"Query stats", "Statement text follows PostgreSQL role visibility. Constants may appear as placeholders.", {
                {"Top statements", R"sql(
                    SELECT s.query, s.calls, coalesce((to_jsonb(s)->>'total_exec_time')::double precision, (to_jsonb(s)->>'total_time')::double precision) AS total_ms,
                    coalesce((to_jsonb(s)->>'mean_exec_time')::double precision, (to_jsonb(s)->>'mean_time')::double precision) AS mean_ms,
                    s.rows, round(100.0 * s.shared_blks_hit / nullif(s.shared_blks_hit + s.shared_blks_read, 0), 1) AS cache_hit_percent
                    FROM @ext@.pg_stat_statements s WHERE s.dbid = (SELECT oid FROM pg_database WHERE datname = current_database())
                    ORDER BY total_ms DESC NULLS LAST, s.queryid LIMIT 15
                )sql", Chart{"Total execution time by statement", {0}, 2, {}, true}},
                {"Totals", R"sql(
                    SELECT count(*) AS statements, coalesce(sum(calls), 0) AS calls,
                    coalesce(sum(coalesce((to_jsonb(s)->>'total_exec_time')::double precision, (to_jsonb(s)->>'total_time')::double precision)), 0) AS total_ms
                    FROM @ext@.pg_stat_statements s WHERE s.dbid = (SELECT oid FROM pg_database WHERE datname = current_database())
                )sql"}
            }};
        if (name == "pg_buffercache")
            return ExtensionInsight{"Buffer cache", "Totals cover the server. Relations cover this database and shared catalogs. Cache pages can change during a read.", {
                {"Relations", R"sql(
                    SELECT n.nspname AS schema, c.relname AS relation, c.relkind AS kind, count(*) AS buffers,
                    count(*) FILTER (WHERE b.isdirty) AS dirty_buffers,
                    pg_size_pretty(count(*) * current_setting('block_size')::bigint) AS cached_size
                    FROM @ext@.pg_buffercache b
                    JOIN pg_database db ON db.datname = current_database()
                    JOIN pg_class c ON b.relfilenode = pg_relation_filenode(c.oid)
                     AND b.reltablespace = CASE WHEN c.reltablespace = 0 THEN db.dattablespace ELSE c.reltablespace END
                     AND b.reldatabase = CASE WHEN c.relisshared THEN 0::oid ELSE db.oid END
                    JOIN pg_namespace n ON n.oid = c.relnamespace
                    GROUP BY 1, 2, 3 ORDER BY buffers DESC, 1, 2 LIMIT 15
                )sql", Chart{"Cached size by relation", {0, 1}, 3, 5}},
                {"Server totals", R"sql(
                    SELECT count(*) AS buffers, count(relfilenode) AS occupied,
                    count(*) FILTER (WHERE isdirty) AS dirty_buffers, current_setting('block_size')::integer AS block_bytes,
                    pg_size_pretty(count(*) * current_setting('block_size')::bigint) AS cache_capacity
                    FROM @ext@.pg_buffercache
                )sql"}
            }};
        if (name == "pg_trgm")
            return ExtensionInsight{"Text similarity", "Compare text in PostgreSQL. A middle dot represents a trigram padding space.", {
                {"Compare", R"sql(
                    WITH input AS (
                     SELECT @ext@.similarity($1, $2) AS similarity, @ext@.word_similarity($1, $2) AS word_similarity,
                            @ext@.show_trgm($1) AS first_trigrams, @ext@.show_trgm($2) AS second_trigrams,
                            current_setting('pg_trgm.similarity_threshold', true)::real AS threshold
                    )
                    SELECT i.similarity, i.word_similarity, i.threshold, i.similarity >= i.threshold AS matches_threshold,
                           array_to_string(i.first_trigrams, chr(31)) AS first_trigrams, array_to_string(i.second_trigrams, chr(31)) AS second_trigrams,
                           (SELECT count(*) FROM (SELECT unnest(i.first_trigrams) INTERSECT SELECT unnest(i.second_trigrams)) shared) AS shared_trigrams
                    FROM input i
                )sql"}
            }};
        if (name == "postgis")
            return ExtensionInsight{"PostGIS", "Spatial columns visible to this connection. Plot a sample in the layer’s coordinate system.", {
                {"Spatial columns", R"sql(
                    SELECT f_table_schema AS schema, f_table_name AS relation, f_geometry_column AS column_name,
                     type, srid, 'geometry' AS kind FROM @ext@.geometry_columns
                    UNION ALL SELECT f_table_schema, f_table_name, f_geography_column, type, srid, 'geography'
                    FROM @ext@.geography_columns ORDER BY 1,2,3 LIMIT 200
                )sql"}
            }};
        if (name == "timescaledb")
            return ExtensionInsight{"Hypertables", "Inspect chunks, compression, and background jobs visible to this role.", {
                {"Hypertables", R"sql(
                    SELECT h.hypertable_schema AS schema, h.hypertable_name AS relation, h.num_chunks,
                     h.compression_enabled, h.num_dimensions,
                     (SELECT count(*) FROM timescaledb_information.chunks c
                      WHERE (c.hypertable_schema,c.hypertable_name)=(h.hypertable_schema,h.hypertable_name) AND c.is_compressed) AS compressed_chunks
                    FROM timescaledb_information.hypertables h ORDER BY num_chunks DESC, 1, 2 LIMIT 50
                )sql", Chart{"Chunks by hypertable", {0, 1}, 2}},
                {"Background jobs", R"sql(
                    SELECT j.job_id, j.proc_name, j.hypertable_schema, j.hypertable_name, j.scheduled,
                    s.last_run_status, s.last_run_started_at, s.next_start, j.job_id >= 1000 AS user_policy
                    FROM timescaledb_information.jobs j LEFT JOIN timescaledb_information.job_stats s USING (job_id)
                    ORDER BY j.job_id LIMIT 100
                )sql"}
            }};
        if (name == "pg_cron")
            return ExtensionInsight{"Scheduled jobs", "Job and run visibility follows PostgreSQL row-level security.", {
                {"Jobs", R"sql(
                    SELECT j.jobid AS job_id, to_jsonb(j)->>'jobname' AS name, j.schedule, j.database, j.username,
                    coalesce((to_jsonb(j)->>'active')::boolean, true) AS active, j.command
                    FROM cron.job j ORDER BY j.jobid LIMIT 100
                )sql"},
                {"Recent runs", R"sql(
                    SELECT jobid AS job_id, runid AS run_id, status, username, start_time, end_time,
                    extract(epoch FROM end_time - start_time) * 1000 AS duration_ms, left(return_message, 300) AS message
                    FROM cron.job_run_details ORDER BY runid DESC LIMIT 100
                )sql"}
            }};
        if (name == "postgres_fdw" || name == "file_fdw" || name == "mysql_fdw" || name == "tds_fdw" || name == "oracle_fdw")
            return ExtensionInsight{"Foreign data", "Inspect server and table definitions visible to this role. Option names are shown alongside recognized connection options.", {
                {"Servers", R"sql(
                    SELECT s.srvname AS server,
                     (SELECT string_agg(CASE WHEN option_name IN ('host','port','dbname') THEN option_name || '=' || option_value ELSE option_name END, ', ' ORDER BY option_name)
                      FROM pg_options_to_table(s.srvoptions)) AS options,
                     (SELECT count(*) FROM pg_foreign_table t WHERE t.ftserver = s.oid AND has_table_privilege(t.ftrelid, 'SELECT')) AS readable_tables
                    FROM pg_foreign_server s JOIN pg_foreign_data_wrapper w ON w.oid = s.srvfdw
                    WHERE w.fdwname = $1 AND has_server_privilege(s.oid, 'USAGE') ORDER BY 1 LIMIT 100
                )sql"},
                {"Tables", R"sql(
                    SELECT n.nspname AS schema, c.relname AS relation, s.srvname AS server,
                     (SELECT string_agg(CASE WHEN option_name IN ('schema_name','table_name','dbname') THEN option_name || '=' || option_value ELSE option_name END, ', ' ORDER BY option_name)
                      FROM pg_options_to_table(t.ftoptions)) AS options
                    FROM pg_foreign_table t JOIN pg_class c ON c.oid = t.ftrelid JOIN pg_namespace n ON n.oid = c.relnamespace
                    JOIN pg_foreign_server s ON s.oid = t.ftserver JOIN pg_foreign_data_wrapper w ON w.oid = s.srvfdw
                    WHERE w.fdwname = $1 AND has_schema_privilege(n.oid, 'USAGE') AND has_table_privilege(c.oid, 'SELECT') ORDER BY 1,2 LIMIT 100
                )sql"}
            }};
        if (name == "pg_partman")
            return ExtensionInsight{"Partition sets", "Review configured partition sets and their direct child counts.", {
                {"Partition sets", R"sql(
                    SELECT parent_table, control, partition_interval, premake, coalesce(retention, 'keep all') AS retention,
                     (SELECT count(*) FROM pg_inherits i WHERE i.inhparent = to_regclass(parent_table)) AS child_partitions
                    FROM @ext@.part_config ORDER BY parent_table LIMIT 100
                )sql"}
            }};
        if (name == "pgmq")
            return ExtensionInsight{"Queues", "Queue depth includes messages currently hidden from other consumers.", {
                {"Queue metrics", R"sql(
                    SELECT m.queue_name, m.queue_length, m.oldest_msg_age_sec, m.total_messages,
                     (to_jsonb(m)->>'queue_visible_length')::bigint AS visible_messages,
                     CASE WHEN to_jsonb(m) ? 'queue_visible_length' THEN greatest(0, m.queue_length - (to_jsonb(m)->>'queue_visible_length')::bigint) END AS in_flight
                    FROM @ext@.metrics_all() m ORDER BY m.queue_length DESC, m.queue_name LIMIT 100
                )sql", Chart{"Messages by queue", {0}, 1}}
            }};
        if (name == "citus")
            return ExtensionInsight{"Citus", "Inspect the cluster topology and managed tables.", {
                {"Nodes", R"sql(
                    SELECT nodename, nodeport, CASE WHEN groupid = 0 THEN 'coordinator' ELSE 'worker' END AS role,
                    noderole, isactive, shouldhaveshards FROM pg_catalog.pg_dist_node ORDER BY groupid, nodename, nodeport LIMIT 100
                )sql"},
                {"Citus tables", R"sql(
                    SELECT table_name, citus_table_type, distribution_column, shard_count, table_size
                    FROM @ext@.citus_tables ORDER BY table_name LIMIT 50
                )sql"}
            }};
        if (name == "age")
            return ExtensionInsight{"Graphs", "Inspect graph labels defined in Apache AGE.", {
                {"Graphs", R"sql(
                    SELECT g.name::text AS graph,
                     (SELECT string_agg(l.name::text, ', ' ORDER BY l.name) FROM ag_catalog.ag_label l
                      WHERE l.graph = g.graphid AND l.kind = 'v' AND l.name::text <> '_ag_label_vertex') AS vertices,
                     (SELECT string_agg(l.name::text, ', ' ORDER BY l.name) FROM ag_catalog.ag_label l
                      WHERE l.graph = g.graphid AND l.kind = 'e' AND l.name::text <> '_ag_label_edge') AS edges
                    FROM ag_catalog.ag_graph g ORDER BY g.name LIMIT 100
                )sql"}
            }};
        return std::nullopt;
    }
};
