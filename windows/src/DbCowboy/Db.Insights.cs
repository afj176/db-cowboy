using System.Data;
using System.Globalization;

namespace DbCowboy;

/// <summary>Size and maintenance facts for one table, read from the catalog and the statistics views.</summary>
public sealed record TableFacts(string TotalSize, string TableSize, string IndexSize, long Indexes, long StorageRelations,
    long? LiveRows, long? DeadRows, string? LastAnalyzed, string? LastVacuumed);

public sealed record SizedRelation(string Schema, string Name, long Bytes, string Size, long Rows);

/// <summary>An index the statistics collector has never seen used since the counters were last reset.</summary>
public sealed record IdleIndex(string Schema, string Table, string Index, string Size);

public sealed record DatabaseInsights(IReadOnlyList<SizedRelation> LargestTables, IReadOnlyList<IdleIndex> IdleIndexes, string? StatsReset);

/// <summary>
/// Read-only catalog summaries. Every query runs in a read-only transaction, is bounded with LIMIT and
/// only reports relations the role may read. Nothing here estimates bloat or guesses: the numbers are
/// what Postgres itself records.
/// </summary>
public sealed partial class Db
{
    static long Whole(object value) => value == DBNull.Value ? 0 : (long)double.Parse((string)value, CultureInfo.InvariantCulture);
    static string? Optional(object value) => value == DBNull.Value ? null : (string)value;

    public async Task<TableFacts?> TableFacts(Relation relation, CancellationToken ct)
    {
        var result = await Query(
            """
            WITH RECURSIVE tree AS (
                SELECT oid, relkind FROM pg_catalog.pg_class WHERE oid = pg_catalog.to_regclass(@relation)
                UNION ALL
                SELECT child.oid, child.relkind
                FROM tree JOIN pg_catalog.pg_inherits link ON link.inhparent = tree.oid
                JOIN pg_catalog.pg_class child ON child.oid = link.inhrelid
                WHERE tree.relkind = 'p'
            ), storage AS (
                SELECT oid FROM tree WHERE relkind IN ('r', 'm', 'f')
            ), facts AS (
                SELECT pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_total_relation_size(storage.oid)), 0)) AS total_size,
                       pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_table_size(storage.oid)), 0)) AS table_size,
                       pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_indexes_size(storage.oid)), 0)) AS index_size,
                       (SELECT count(*) FROM pg_catalog.pg_index i JOIN storage part ON part.oid = i.indrelid) AS indexes,
                       count(*) AS storage_relations, sum(stats.n_live_tup) AS live_rows, sum(stats.n_dead_tup) AS dead_rows,
                       pg_catalog.to_char(max(greatest(stats.last_analyze, stats.last_autoanalyze)), 'YYYY-MM-DD HH24:MI') AS last_analyzed,
                       pg_catalog.to_char(max(greatest(stats.last_vacuum, stats.last_autovacuum)), 'YYYY-MM-DD HH24:MI') AS last_vacuumed
                FROM storage LEFT JOIN pg_catalog.pg_stat_all_tables stats ON stats.relid = storage.oid
            )
            SELECT * FROM facts WHERE EXISTS (SELECT FROM tree)
            """, ct, true, ("relation", relation.Qualified));
        if (result.Table.Rows.Count == 0) return null;
        var row = result.Table.Rows[0];
        long Count(int column) => long.Parse((string)row[column], CultureInfo.InvariantCulture);
        return new TableFacts((string)row[0], (string)row[1], (string)row[2], Count(3), Count(4),
            row.IsNull(5) ? null : Count(5), row.IsNull(6) ? null : Count(6), Optional(row[7]), Optional(row[8]));
    }

    /// <summary>The largest tables and the non-unique indexes that have never been scanned.</summary>
    public async Task<DatabaseInsights> Insights(CancellationToken ct)
    {
        var tables = await Query(
            """
            SELECT n.nspname, c.relname, pg_total_relation_size(c.oid), pg_size_pretty(pg_total_relation_size(c.oid)), greatest(c.reltuples, 0)::bigint
            FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
            WHERE c.relkind IN ('r', 'm') AND n.nspname NOT IN ('pg_catalog', 'information_schema') AND n.nspname !~ '^pg_toast'
              AND has_schema_privilege(n.oid, 'USAGE') AND has_table_privilege(c.oid, 'SELECT')
            ORDER BY 3 DESC, 1, 2 LIMIT 6
            """, ct, true);
        // Unique and primary-key indexes enforce constraints whether or not they are scanned, so they are left out.
        var idle = await Query(
            """
            SELECT n.nspname, t.relname, i.relname, pg_size_pretty(pg_relation_size(i.oid))
            FROM pg_stat_user_indexes s
            JOIN pg_index x ON x.indexrelid = s.indexrelid
            JOIN pg_class i ON i.oid = s.indexrelid
            JOIN pg_class t ON t.oid = s.relid
            JOIN pg_namespace n ON n.oid = t.relnamespace
            WHERE s.idx_scan = 0 AND NOT x.indisunique AND NOT x.indisprimary AND x.indisvalid AND has_table_privilege(t.oid, 'SELECT')
            ORDER BY pg_relation_size(i.oid) DESC, 1, 2, 3 LIMIT 6
            """, ct, true);
        var reset = await Query("SELECT to_char(stats_reset, 'YYYY-MM-DD HH24:MI') FROM pg_stat_database WHERE datname = current_database()", ct, true);
        return new(
            tables.Table.Rows.Cast<DataRow>().Select(r => new SizedRelation((string)r[0], (string)r[1], Whole(r[2]), (string)r[3], Whole(r[4]))).ToList(),
            idle.Table.Rows.Cast<DataRow>().Select(r => new IdleIndex((string)r[0], (string)r[1], (string)r[2], (string)r[3])).ToList(),
            reset.Table.Rows.Count == 0 ? null : Optional(reset.Table.Rows[0][0]));
    }

    /// <summary>Every index on a table with its method, size and how often it has been scanned.</summary>
    public Task<QueryResult> IndexUsage(Relation relation, CancellationToken ct) => Query(
        """
        SELECT i.relname AS "Index", am.amname AS "Method", pg_size_pretty(pg_relation_size(i.oid)) AS "Size",
               coalesce(s.idx_scan, 0) AS "Scans", coalesce(s.idx_tup_read, 0) AS "Entries read",
               CASE WHEN x.indisprimary THEN 'primary key' WHEN x.indisunique THEN 'unique' ELSE '' END AS "Enforces",
               CASE WHEN x.indisvalid THEN 'yes' ELSE 'no' END AS "Valid",
               pg_get_indexdef(i.oid) AS "Definition"
        FROM pg_index x
        JOIN pg_class i ON i.oid = x.indexrelid
        JOIN pg_am am ON am.oid = i.relam
        LEFT JOIN pg_stat_all_indexes s ON s.indexrelid = i.oid
        WHERE x.indrelid = to_regclass(@r) AND pg_catalog.has_table_privilege(x.indrelid, 'SELECT')
        ORDER BY 1
        """, ct, true, ("r", relation.Qualified));
}
