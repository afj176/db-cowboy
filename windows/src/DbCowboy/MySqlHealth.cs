using System.Data;
using System.Globalization;

namespace DbCowboy;

/// <summary>
/// Health from the server's own instrumentation (README, MySQL and MariaDB health): the statements that took the most
/// time from performance_schema's statement digests, statements that scan whole tables, indexes no query has used
/// since the server started, indexes another index already covers, table I/O, lock waits, and the latest deadlock
/// from SHOW ENGINE INNODB STATUS. Like Statement digests, the lists cover the connected database only; the counters
/// are the server's. Each part says what it needs when the server or account can't provide it.
/// </summary>
internal static class MySqlHealth
{
    public const string DigestQuery = """
        SELECT SCHEMA_NAME, DIGEST_TEXT, COUNT_STAR, SUM_TIMER_WAIT, AVG_TIMER_WAIT, SUM_ROWS_EXAMINED, SUM_ROWS_SENT,
               SUM_NO_INDEX_USED, SUM_NO_GOOD_INDEX_USED, SUM_CREATED_TMP_DISK_TABLES
        FROM performance_schema.events_statements_summary_by_digest
        WHERE DIGEST_TEXT IS NOT NULL AND CAST(SCHEMA_NAME AS BINARY) = CAST(DATABASE() AS BINARY)
        ORDER BY SUM_TIMER_WAIT DESC, DIGEST LIMIT 50
        """;

    public const string UnusedIndexQuery = """
        SELECT OBJECT_SCHEMA, OBJECT_NAME, INDEX_NAME FROM performance_schema.table_io_waits_summary_by_index_usage
        WHERE INDEX_NAME IS NOT NULL AND INDEX_NAME <> 'PRIMARY' AND COUNT_STAR = 0
          AND CAST(OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY)
        ORDER BY OBJECT_NAME, INDEX_NAME LIMIT 200
        """;

    public const string TableIoQuery = """
        SELECT OBJECT_SCHEMA, OBJECT_NAME, COUNT_READ, COUNT_WRITE, SUM_TIMER_WAIT FROM performance_schema.table_io_waits_summary_by_table
        WHERE CAST(OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND COUNT_STAR > 0
        ORDER BY SUM_TIMER_WAIT DESC LIMIT 25
        """;

    public const string IndexColumnsQuery = """
        SELECT TABLE_SCHEMA, TABLE_NAME, INDEX_NAME, NON_UNIQUE, SEQ_IN_INDEX, COALESCE(COLUMN_NAME, ''), COALESCE(SUB_PART, 0), INDEX_TYPE
        FROM information_schema.STATISTICS
        WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY)
        ORDER BY TABLE_NAME, INDEX_NAME, SEQ_IN_INDEX LIMIT 20000
        """;

    /// <summary>MySQL 8's lock waits; MariaDB keeps them in information_schema instead.</summary>
    public const string MySqlLockWaitQuery = """
        SELECT w.REQUESTING_ENGINE_TRANSACTION_ID, w.BLOCKING_ENGINE_TRANSACTION_ID, l.OBJECT_SCHEMA, l.OBJECT_NAME, l.INDEX_NAME, l.LOCK_MODE
        FROM performance_schema.data_lock_waits w JOIN performance_schema.data_locks l ON l.ENGINE_LOCK_ID = w.REQUESTING_ENGINE_LOCK_ID
        WHERE CAST(l.OBJECT_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) LIMIT 50
        """;

    public const string MariaDbLockWaitQuery = """
        SELECT w.requesting_trx_id, w.blocking_trx_id, DATABASE(), l.lock_table, l.lock_index, l.lock_mode
        FROM information_schema.INNODB_LOCK_WAITS w JOIN information_schema.INNODB_LOCKS l ON l.lock_id = w.requested_lock_id
        WHERE l.lock_table LIKE CONCAT('`', REPLACE(DATABASE(), '`', '``'), '`.%') LIMIT 50
        """;

    public sealed record Digest(string Schema, string Text, long Count, double Total, double Average, long Examined, long Sent,
        long NoIndex, long NoGoodIndex, long TmpDisk);
    public sealed record IndexColumn(string Schema, string Table, string Index, bool Unique, int Position, string Column, long SubPart, string Type);

    /// <summary>What was read; each part is null when it couldn't be, with the reason in its note.</summary>
    public sealed class Reading
    {
        public bool PerformanceSchema { get; set; }
        public Dictionary<string, string> Status { get; } = new(StringComparer.OrdinalIgnoreCase);
        public List<Digest>? Digests { get; set; }
        public string DigestNote { get; set; } = "";
        public DataTable? Unused { get; set; }
        public string UnusedNote { get; set; } = "";
        public List<IndexColumn>? Indexes { get; set; }
        public string IndexNote { get; set; } = "";
        public DataTable? TableIo { get; set; }
        public string TableIoNote { get; set; } = "";
        public DataTable? LockWaits { get; set; }
        public string LockNote { get; set; } = "";
        public string? InnoDbStatus { get; set; }
        public string InnoDbNote { get; set; } = "";
    }

    /// <summary>"2.4 s", "18 ms" or "640 µs" from picoseconds, the unit performance_schema timers use.</summary>
    public static string Picos(double picos) => double.IsFinite(picos) ? Figures.Micros(picos / 1_000_000) : "";

    static string Short(string text, int length = 90)
    {
        var single = string.Join(' ', text.Split((char[])['\n', '\r', '\t'], StringSplitOptions.RemoveEmptyEntries)).Trim();
        return single.Length > length ? single[..length] + "…" : single;
    }

    /// <summary>
    /// Indexes another index on the same table already covers: its columns are a leading prefix of the other's (or the
    /// same columns), and it doesn't enforce uniqueness the other lacks. Full-text and spatial indexes are left out.
    /// </summary>
    public static List<(string Schema, string Table, string Redundant, string Covering)> Redundant(IEnumerable<IndexColumn> columns)
    {
        var result = new List<(string, string, string, string)>();
        foreach (var table in columns.Where(c => c.Type is "BTREE" or "HASH").GroupBy(c => (c.Schema, c.Table)))
        {
            var indexes = table.GroupBy(c => c.Index).Select(g => (Name: g.Key, Unique: g.First().Unique,
                Columns: g.OrderBy(c => c.Position).Select(c => c.Column + (c.SubPart > 0 ? $"({c.SubPart})" : "")).ToList())).ToList();
            foreach (var index in indexes)
            {
                if (index.Name == "PRIMARY" || index.Columns.Any(c => c.Length == 0)) continue;
                var covering = indexes.Where(other => other.Name != index.Name && other.Columns.Count >= index.Columns.Count &&
                        other.Columns.Take(index.Columns.Count).SequenceEqual(index.Columns) && (!index.Unique || other.Unique && other.Columns.Count == index.Columns.Count))
                    // Of two identical indexes, only the later name is reported, so one of them stays.
                    .Where(other => other.Columns.Count > index.Columns.Count || other.Name == "PRIMARY" || other.Unique && !index.Unique ||
                        other.Unique == index.Unique && string.CompareOrdinal(other.Name, index.Name) < 0)
                    .OrderByDescending(other => other.Columns.Count).ThenBy(other => other.Name == "PRIMARY" ? 0 : 1)
                    .ThenBy(other => other.Name, StringComparer.Ordinal).FirstOrDefault();
                if (covering.Name is not null)
                    result.Add((table.Key.Schema, table.Key.Table, index.Name, $"{covering.Name} ({string.Join(", ", covering.Columns)})"));
            }
        }
        return result;
    }

    /// <summary>The LATEST DETECTED DEADLOCK section of SHOW ENGINE INNODB STATUS, or empty when there has been none.</summary>
    public static string LatestDeadlock(string status)
    {
        const string heading = "LATEST DETECTED DEADLOCK";
        var start = status.IndexOf(heading, StringComparison.Ordinal);
        if (start < 0) return "";
        var body = status.IndexOf('\n', status.IndexOf('\n', start) + 1);
        if (body < 0) return "";
        var end = status.IndexOf("\n------------\nTRANSACTIONS", body, StringComparison.Ordinal);
        return status[(body + 1)..(end < 0 ? status.Length : end)].Trim();
    }

    public static InsightReport Report(Reading reading)
    {
        string Get(string name) => reading.Status.TryGetValue(name, out var value) ? value : "";
        double Number(string name) => ServerFacts.Number(Get(name));
        var requests = Number("Innodb_buffer_pool_read_requests");
        var reads = Number("Innodb_buffer_pool_reads");
        var tmp = Number("Created_tmp_tables");
        var tmpDisk = Number("Created_tmp_disk_tables");
        var deadlock = reading.InnoDbStatus is { } innodb ? LatestDeadlock(innodb) : null;
        var redundant = reading.Indexes is null ? null : Redundant(reading.Indexes);
        var facts = ServerFacts.Kept(
            ("performance_schema", reading.PerformanceSchema ? "On" : "Off"),
            ("Statement digests", reading.Digests is { } digests ? digests.Count.ToString("N0", CultureInfo.InvariantCulture) + (digests.Count == 50 ? "+" : "") : ""),
            ("Buffer pool hit rate", double.IsFinite(requests) && double.IsFinite(reads) ? ServerFacts.HitRate(requests - reads, reads) : ""),
            ("Full table scans", Get("Select_scan")),
            ("Joins without an index", Get("Select_full_join")),
            ("Temporary tables on disk", double.IsFinite(tmp) && tmp > 0 && double.IsFinite(tmpDisk) ? $"{tmpDisk:N0} of {tmp:N0} ({tmpDisk / tmp:P0})" : ""),
            ("Slow queries", Get("Slow_queries")),
            ("Unused indexes", reading.Unused?.Rows.Count.ToString("N0", CultureInfo.InvariantCulture) ?? ""),
            ("Redundant indexes", redundant?.Count.ToString("N0", CultureInfo.InvariantCulture) ?? ""),
            ("Latest deadlock", deadlock is null ? "" : deadlock.Length == 0 ? "None since the server started" : Short(deadlock.Split('\n')[0], 60)));

        // The figure: the ten statements that took the most time, as a share of the total.
        Figure? figure = null;
        string caption;
        if (reading.Digests is { Count: > 0 } top)
        {
            var total = top.Sum(d => d.Total);
            var rows = top.Take(10).Select((d, i) => new Figures.BarRow(Short(d.Text, 34),
                [new Figures.Segment(total > 0 ? d.Total / top[0].Total : 0, d.NoIndex > 0 ? "accent" : Figures.Series(0),
                    $"{Short(d.Text, 200)} · {d.Count:N0} runs · {Picos(d.Total)} in all")],
                $"{Picos(d.Total)} · {(total > 0 ? d.Total / total : 0):P0}", i.ToString(CultureInfo.InvariantCulture))).ToList();
            figure = Figures.Bars(rows, 860, 260, 130);
            caption = "The statements that took the most time since the server started, longest first. Copper bars ran without an index. Click one to copy it into the editor.";
        }
        else caption = reading.Digests is null ? reading.DigestNote : "No statements have been recorded yet.";

        var statements = ServerFacts.Table("Statement", "Schema", "Runs", "Total time", "Average", "Rows examined", "Rows sent", "Without index", "Disk temp tables");
        var scans = ServerFacts.Table("Statement", "Schema", "Runs", "Without index", "Without a good index", "Rows examined");
        foreach (var d in reading.Digests ?? [])
        {
            statements.Rows.Add(Short(d.Text, 400), d.Schema, d.Count.ToString("N0", CultureInfo.InvariantCulture), Picos(d.Total), Picos(d.Average),
                d.Examined.ToString("N0", CultureInfo.InvariantCulture), d.Sent.ToString("N0", CultureInfo.InvariantCulture),
                d.NoIndex.ToString("N0", CultureInfo.InvariantCulture), d.TmpDisk.ToString("N0", CultureInfo.InvariantCulture));
            if (d.NoIndex > 0 || d.NoGoodIndex > 0)
                scans.Rows.Add(Short(d.Text, 400), d.Schema, d.Count.ToString("N0", CultureInfo.InvariantCulture),
                    d.NoIndex.ToString("N0", CultureInfo.InvariantCulture), d.NoGoodIndex.ToString("N0", CultureInfo.InvariantCulture),
                    d.Examined.ToString("N0", CultureInfo.InvariantCulture));
        }
        var redundantTable = ServerFacts.Table("Schema", "Table", "Index", "Covered by");
        foreach (var (schema, table, index, covering) in redundant ?? []) redundantTable.Rows.Add(schema, table, index, covering);
        var deadlockTable = ServerFacts.Table("Latest deadlock");
        foreach (var line in (deadlock ?? "").Split('\n').Where(line => line.Length > 0).Take(400)) deadlockTable.Rows.Add(line.TrimEnd());
        string Note(string note, string fallback) => note.Length > 0 ? note : fallback;
        return new InsightReport(facts, figure, caption,
        [
            new("Top statements", Note(reading.DigestNote, "This database's statement digests since the server started (or since they were last reset), by total time."), statements),
            new("Full scans", Note(reading.DigestNote, "Statements that read rows without using an index. An index on their filter columns usually fixes this."), scans),
            new("Unused indexes", Note(reading.UnusedNote, "Indexes no query has used since the server started. Check after the server has run a normal workload; a recent restart makes every index look unused."), reading.Unused ?? ServerFacts.Table("Schema", "Table", "Index")),
            new("Redundant indexes", Note(reading.IndexNote, "Indexes whose columns lead another index on the same table, so the other index can serve their queries."), redundantTable),
            new("Table I/O", Note(reading.TableIoNote, "Tables by the time spent reading and writing their rows."), reading.TableIo ?? ServerFacts.Table("Schema", "Table", "Reads", "Writes", "Time")),
            new("Lock waits", Note(reading.LockNote, "Transactions waiting for a lock another transaction holds, right now."), reading.LockWaits ?? ServerFacts.Table("Waiting", "Blocking", "Schema", "Table", "Index", "Mode")),
            new("Latest deadlock", Note(reading.InnoDbNote, deadlock is { Length: 0 } ? "InnoDB has not detected a deadlock since the server started." : "From SHOW ENGINE INNODB STATUS."), deadlockTable)
        ]);
    }
}
