import Foundation

struct ExtensionInsight: Sendable {
    struct Destination: Identifiable, Sendable {
        let name: String
        let title: String
        var id: String { name }
    }

    static func destinations(for installed: [String]) -> [Destination] {
        let names = Set(installed)
        var choices = names.compactMap { name -> Destination? in
            guard let page = page(for: name) else { return nil }
            return Destination(name: name, title: name.hasSuffix("_fdw") ? "\(page.title) · \(name)" : page.title)
        }
        if names.contains("vector") || names.contains("vectorscale") {
            choices.append(Destination(name: "vector", title: "Vector Lab"))
        }
        return choices.sorted { $0.title < $1.title }
    }

    struct Chart: Sendable {
        struct Bar: Sendable {
            let label: String
            let value: Double
            let display: String
        }

        let title: String
        let labelColumns: [Int]
        let valueColumn: Int
        var displayColumn: Int? = nil
        var milliseconds = false

        func bars(_ rows: [[String]]) -> [Bar] {
            Array(rows.compactMap { row -> Bar? in
                guard row.indices.contains(valueColumn), labelColumns.allSatisfy(row.indices.contains),
                      let value = Double(row[valueColumn]), value.isFinite, value >= 0 else { return nil }
                let label = labelColumns.map { row[$0] }.joined(separator: ".")
                let display: String
                if let displayColumn, row.indices.contains(displayColumn) {
                    display = row[displayColumn]
                } else if milliseconds {
                    display = value.formatted(.number.precision(.fractionLength(0...2))) + " ms"
                } else {
                    display = row[valueColumn]
                }
                return Bar(label: label, value: value, display: display)
            }.prefix(15))
        }
    }

    struct Section: Sendable {
        let title: String
        let sql: String
        var chart: Chart? = nil
    }

    let title: String
    let note: String
    let sections: [Section]

    static func page(for name: String) -> Self? {
        switch name {
        case "pg_stat_statements":
            return Self(title: "Query stats", note: "Statement text follows PostgreSQL role visibility. Constants may appear as placeholders.", sections: [
                Section(title: "Top statements", sql: """
                    SELECT s.query, s.calls, coalesce((to_jsonb(s)->>'total_exec_time')::double precision, (to_jsonb(s)->>'total_time')::double precision) AS total_ms,
                    coalesce((to_jsonb(s)->>'mean_exec_time')::double precision, (to_jsonb(s)->>'mean_time')::double precision) AS mean_ms,
                    s.rows, round(100.0 * s.shared_blks_hit / nullif(s.shared_blks_hit + s.shared_blks_read, 0), 1) AS cache_hit_percent
                    FROM @ext@.pg_stat_statements s WHERE s.dbid = (SELECT oid FROM pg_database WHERE datname = current_database())
                    ORDER BY total_ms DESC NULLS LAST, s.queryid LIMIT 15
                    """, chart: Chart(title: "Total execution time by statement", labelColumns: [0], valueColumn: 2, milliseconds: true)),
                Section(title: "Totals", sql: """
                    SELECT count(*) AS statements, coalesce(sum(calls), 0) AS calls,
                    coalesce(sum(coalesce((to_jsonb(s)->>'total_exec_time')::double precision, (to_jsonb(s)->>'total_time')::double precision)), 0) AS total_ms
                    FROM @ext@.pg_stat_statements s WHERE s.dbid = (SELECT oid FROM pg_database WHERE datname = current_database())
                    """)
            ])
        case "pg_buffercache":
            return Self(title: "Buffer cache", note: "Totals cover the server. Relations cover this database and shared catalogs. Cache pages can change during a read.", sections: [
                Section(title: "Relations", sql: """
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
                    """, chart: Chart(title: "Cached size by relation", labelColumns: [0, 1], valueColumn: 3, displayColumn: 5)),
                Section(title: "Server totals", sql: """
                    SELECT count(*) AS buffers, count(relfilenode) AS occupied,
                    count(*) FILTER (WHERE isdirty) AS dirty_buffers, current_setting('block_size')::integer AS block_bytes,
                    pg_size_pretty(count(*) * current_setting('block_size')::bigint) AS cache_capacity
                    FROM @ext@.pg_buffercache
                    """)
            ])
        case "pg_trgm":
            return Self(title: "Text similarity", note: "Compare text in PostgreSQL. A middle dot represents a trigram padding space.", sections: [
                Section(title: "Compare", sql: """
                    WITH input AS (
                     SELECT @ext@.similarity($1, $2) AS similarity, @ext@.word_similarity($1, $2) AS word_similarity,
                            @ext@.show_trgm($1) AS first_trigrams, @ext@.show_trgm($2) AS second_trigrams,
                            current_setting('pg_trgm.similarity_threshold', true)::real AS threshold
                    )
                    SELECT i.similarity, i.word_similarity, i.threshold, i.similarity >= i.threshold AS matches_threshold,
                           array_to_string(i.first_trigrams, chr(31)) AS first_trigrams, array_to_string(i.second_trigrams, chr(31)) AS second_trigrams,
                           (SELECT count(*) FROM (SELECT unnest(i.first_trigrams) INTERSECT SELECT unnest(i.second_trigrams)) shared) AS shared_trigrams
                    FROM input i
                    """)
            ])
        case "postgis":
            return Self(title: "PostGIS", note: "Spatial columns visible to this connection. Plot a sample in the layer’s coordinate system.", sections: [
                Section(title: "Spatial columns", sql: """
                    SELECT f_table_schema AS schema, f_table_name AS relation, f_geometry_column AS column_name,
                     type, srid, 'geometry' AS kind FROM @ext@.geometry_columns
                    UNION ALL SELECT f_table_schema, f_table_name, f_geography_column, type, srid, 'geography'
                    FROM @ext@.geography_columns ORDER BY 1,2,3 LIMIT 200
                    """)
            ])
        case "timescaledb":
            return Self(title: "Hypertables", note: "Inspect chunks, compression, and background jobs visible to this role.", sections: [
                Section(title: "Hypertables", sql: """
                    SELECT h.hypertable_schema AS schema, h.hypertable_name AS relation, h.num_chunks,
                     h.compression_enabled, h.num_dimensions,
                     (SELECT count(*) FROM timescaledb_information.chunks c
                      WHERE (c.hypertable_schema,c.hypertable_name)=(h.hypertable_schema,h.hypertable_name) AND c.is_compressed) AS compressed_chunks
                    FROM timescaledb_information.hypertables h ORDER BY num_chunks DESC, 1, 2 LIMIT 50
                    """, chart: Chart(title: "Chunks by hypertable", labelColumns: [0, 1], valueColumn: 2)),
                Section(title: "Background jobs", sql: """
                    SELECT j.job_id, j.proc_name, j.hypertable_schema, j.hypertable_name, j.scheduled,
                    s.last_run_status, s.last_run_started_at, s.next_start, j.job_id >= 1000 AS user_policy
                    FROM timescaledb_information.jobs j LEFT JOIN timescaledb_information.job_stats s USING (job_id)
                    ORDER BY j.job_id LIMIT 100
                    """)
            ])
        case "pg_cron":
            return Self(title: "Scheduled jobs", note: "Job and run visibility follows PostgreSQL row-level security.", sections: [
                Section(title: "Jobs", sql: """
                    SELECT j.jobid AS job_id, to_jsonb(j)->>'jobname' AS name, j.schedule, j.database, j.username,
                    coalesce((to_jsonb(j)->>'active')::boolean, true) AS active, j.command
                    FROM cron.job j ORDER BY j.jobid LIMIT 100
                    """),
                Section(title: "Recent runs", sql: """
                    SELECT jobid AS job_id, runid AS run_id, status, username, start_time, end_time,
                    extract(epoch FROM end_time - start_time) * 1000 AS duration_ms, left(return_message, 300) AS message
                    FROM cron.job_run_details ORDER BY runid DESC LIMIT 100
                    """)
            ])
        case "postgres_fdw", "file_fdw", "mysql_fdw", "tds_fdw", "oracle_fdw":
            return Self(title: "Foreign data", note: "Inspect server and table definitions visible to this role. Option names are shown alongside recognized connection options.", sections: [
                Section(title: "Servers", sql: """
                    SELECT s.srvname AS server,
                     (SELECT string_agg(CASE WHEN option_name IN ('host','port','dbname') THEN option_name || '=' || option_value ELSE option_name END, ', ' ORDER BY option_name)
                      FROM pg_options_to_table(s.srvoptions)) AS options,
                     (SELECT count(*) FROM pg_foreign_table t WHERE t.ftserver = s.oid AND has_table_privilege(t.ftrelid, 'SELECT')) AS readable_tables
                    FROM pg_foreign_server s JOIN pg_foreign_data_wrapper w ON w.oid = s.srvfdw
                    WHERE w.fdwname = $1 AND has_server_privilege(s.oid, 'USAGE') ORDER BY 1 LIMIT 100
                    """),
                Section(title: "Tables", sql: """
                    SELECT n.nspname AS schema, c.relname AS relation, s.srvname AS server,
                     (SELECT string_agg(CASE WHEN option_name IN ('schema_name','table_name','dbname') THEN option_name || '=' || option_value ELSE option_name END, ', ' ORDER BY option_name)
                      FROM pg_options_to_table(t.ftoptions)) AS options
                    FROM pg_foreign_table t JOIN pg_class c ON c.oid = t.ftrelid JOIN pg_namespace n ON n.oid = c.relnamespace
                    JOIN pg_foreign_server s ON s.oid = t.ftserver JOIN pg_foreign_data_wrapper w ON w.oid = s.srvfdw
                    WHERE w.fdwname = $1 AND has_schema_privilege(n.oid, 'USAGE') AND has_table_privilege(c.oid, 'SELECT') ORDER BY 1,2 LIMIT 100
                    """)
            ])
        case "pg_partman":
            return Self(title: "Partition sets", note: "Review configured partition sets and their direct child counts.", sections: [
                Section(title: "Partition sets", sql: """
                    SELECT parent_table, control, partition_interval, premake, coalesce(retention, 'keep all') AS retention,
                     (SELECT count(*) FROM pg_inherits i WHERE i.inhparent = to_regclass(parent_table)) AS child_partitions
                    FROM @ext@.part_config ORDER BY parent_table LIMIT 100
                    """)
            ])
        case "pgmq":
            return Self(title: "Queues", note: "Queue depth includes messages currently hidden from other consumers.", sections: [
                Section(title: "Queue metrics", sql: """
                    SELECT m.queue_name, m.queue_length, m.oldest_msg_age_sec, m.total_messages,
                     (to_jsonb(m)->>'queue_visible_length')::bigint AS visible_messages,
                     CASE WHEN to_jsonb(m) ? 'queue_visible_length' THEN greatest(0, m.queue_length - (to_jsonb(m)->>'queue_visible_length')::bigint) END AS in_flight
                    FROM @ext@.metrics_all() m ORDER BY m.queue_length DESC, m.queue_name LIMIT 100
                    """, chart: Chart(title: "Messages by queue", labelColumns: [0], valueColumn: 1))
            ])
        case "citus":
            return Self(title: "Citus", note: "Inspect the cluster topology and managed tables.", sections: [
                Section(title: "Nodes", sql: """
                    SELECT nodename, nodeport, CASE WHEN groupid = 0 THEN 'coordinator' ELSE 'worker' END AS role,
                    noderole, isactive, shouldhaveshards FROM pg_catalog.pg_dist_node ORDER BY groupid, nodename, nodeport LIMIT 100
                    """),
                Section(title: "Citus tables", sql: """
                    SELECT table_name, citus_table_type, distribution_column, shard_count, table_size
                    FROM @ext@.citus_tables ORDER BY table_name LIMIT 50
                    """)
            ])
        case "age":
            return Self(title: "Graphs", note: "Inspect graph labels defined in Apache AGE.", sections: [
                Section(title: "Graphs", sql: """
                    SELECT g.name::text AS graph,
                     (SELECT string_agg(l.name::text, ', ' ORDER BY l.name) FROM ag_catalog.ag_label l
                      WHERE l.graph = g.graphid AND l.kind = 'v' AND l.name::text <> '_ag_label_vertex') AS vertices,
                     (SELECT string_agg(l.name::text, ', ' ORDER BY l.name) FROM ag_catalog.ag_label l
                      WHERE l.graph = g.graphid AND l.kind = 'e' AND l.name::text <> '_ag_label_edge') AS edges
                    FROM ag_catalog.ag_graph g ORDER BY g.name LIMIT 100
                    """)
            ])
        default: return nil
        }
    }
}
