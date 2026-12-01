using System.Globalization;

namespace DbCowboy;

/// <summary>
/// A table's options and the keyspace's other schema objects (README, Cassandra schema): compaction, compression,
/// caching, TTL, tombstone and retry settings from system_schema.tables (and system_schema.scylla_tables on ScyllaDB),
/// each with a plain explanation; user-defined types, materialized views, functions and aggregates; and the server's own
/// DESCRIBE output where it has one (Cassandra 4.0+, ScyllaDB).
/// </summary>
internal static class CqlSchema
{
    /// <summary>What each table option does, in a line.</summary>
    public static readonly IReadOnlyDictionary<string, string> Explanations = new Dictionary<string, string>(StringComparer.Ordinal)
    {
        ["compaction"] = "How SSTables are merged: SizeTiered suits heavy writes, Leveled suits reads, TimeWindow suits time series with TTLs, Unified (Cassandra 5.0) adapts between them.",
        ["compression"] = "How SSTable data is compressed on disk and in what chunk size; smaller chunks read less to fetch one row, larger ones compress better.",
        ["caching"] = "What this table keeps in the key cache (ALL or NONE) and how many rows per partition go in the row cache.",
        ["bloom_filter_fp_chance"] = "Chance that an SSTable's bloom filter wrongly says it may hold a partition. Lower costs memory but saves disk reads.",
        ["gc_grace_seconds"] = "How long tombstones are kept before compaction may drop them. Repair must reach every replica within this time, or deleted data can come back.",
        ["default_time_to_live"] = "Seconds until newly written cells expire when a write sets no TTL; 0 means they don't expire.",
        ["speculative_retry"] = "When a read asks one more replica because the first is slow: at a latency percentile (99p), after a fixed time, ALWAYS or NONE.",
        ["additional_write_policy"] = "When a write is also sent to another replica because one is slow (Cassandra 4.0+), like speculative_retry for writes.",
        ["memtable_flush_period_in_ms"] = "Flush the memtable to an SSTable at least this often; 0 flushes only when memory or the commit log need it.",
        ["memtable"] = "Which memtable configuration from cassandra.yaml this table uses (Cassandra 5.0).",
        ["read_repair"] = "BLOCKING repairs replicas that disagree before answering a read at QUORUM or above; NONE leaves it to repair (Cassandra 4.0+).",
        ["read_repair_chance"] = "Old chance-based read repair across data centers; removed in Cassandra 4.0.",
        ["dclocal_read_repair_chance"] = "Old chance-based read repair within the data center; removed in Cassandra 4.0.",
        ["crc_check_chance"] = "Chance that a read verifies the checksum of the compressed chunk it reads.",
        ["min_index_interval"] = "The densest the partition index summary gets: one entry per this many partitions.",
        ["max_index_interval"] = "The sparsest the partition index summary may get when memory is short.",
        ["comment"] = "A free-text description of the table.",
        ["cdc"] = "Whether change data capture keeps a log of changes to this table.",
        ["extensions"] = "Server extensions to the table's schema; ScyllaDB keeps tombstone_gc here.",
        ["flags"] = "How the table is stored: compound (has clustering columns or several columns), counter, dense, super.",
        ["id"] = "The table's ID, which also names its data directory.",
        ["incremental_backups"] = "Whether each flushed SSTable is also hard-linked into the backups directory (Cassandra 5.0).",
        ["allow_auto_snapshot"] = "Whether a snapshot is taken automatically before the table is dropped or truncated (Cassandra 5.0).",
        ["partitioner"] = "A per-table partitioner, when it differs from the cluster's (ScyllaDB).",
        ["version"] = "The version of this table's schema (ScyllaDB).",
        ["committed_by_group0"] = "Whether the schema change went through ScyllaDB's Raft group 0 (ScyllaDB).",
        ["tombstone_gc"] = "When ScyllaDB may drop tombstones: after gc_grace_seconds (timeout), after repair, immediately, or never (ScyllaDB)."
    };

    static readonly string[] Order = ["compaction", "compression", "caching", "bloom_filter_fp_chance", "gc_grace_seconds", "default_time_to_live",
        "speculative_retry", "additional_write_policy", "memtable_flush_period_in_ms", "memtable", "read_repair", "crc_check_chance",
        "min_index_interval", "max_index_interval", "comment", "cdc"];

    public sealed record Option(string Name, string Value, string Source);

    public sealed class Options
    {
        public string Engine { get; set; } = "";
        public string Keyspace { get; set; } = "";
        public string Table { get; set; } = "";
        public List<Option> Values { get; } = [];
        public string Replication { get; set; } = "";
        public string DurableWrites { get; set; } = "";
        public string Tablets { get; set; } = "";
    }

    /// <summary>The value of one entry of a map as the workspace prints it: {class: …, max_threshold: 32}.</summary>
    public static string Entry(string map, string key)
    {
        var inner = map.Trim().TrimStart('{').TrimEnd('}');
        foreach (var part in inner.Split(", "))
        {
            var colon = part.IndexOf(": ", StringComparison.Ordinal);
            if (colon > 0 && part[..colon].Trim('\'') == key) return part[(colon + 2)..].Trim('\'');
        }
        return "";
    }

    /// <summary>A Java class name without its package: TimeWindowCompactionStrategy.</summary>
    public static string ShortClass(string name) => name.Contains('.') ? name[(name.LastIndexOf('.') + 1)..] : name;

    public static InsightReport OptionsReport(Options options)
    {
        string Value(string name) => options.Values.FirstOrDefault(o => o.Name == name)?.Value ?? "";
        var compaction = Value("compaction");
        var compression = Value("compression");
        var compressor = ShortClass(Entry(compression, "class").OrIfEmpty(Entry(compression, "sstable_compression")));
        var chunk = Entry(compression, "chunk_length_in_kb");
        var ttl = (int)Math.Max(0, ServerFacts.Number(Value("default_time_to_live")) is var t && double.IsFinite(t) ? t : 0);
        var grace = ServerFacts.Number(Value("gc_grace_seconds"));
        var facts = ServerFacts.Kept(
            ("Table", $"{options.Keyspace}.{options.Table}"),
            ("Compaction", ShortClass(Entry(compaction, "class"))),
            ("Compression", compression.Length == 0 ? "" : compressor.Length == 0 ? "Off" : compressor + (chunk.Length > 0 ? $", {chunk} KB chunks" : "")),
            ("Caching", Value("caching").Length == 0 ? "" : $"keys {Entry(Value("caching"), "keys")}, rows per partition {Entry(Value("caching"), "rows_per_partition")}"),
            ("Default TTL", ttl > 0 ? ServerFacts.Uptime(ttl) : Value("default_time_to_live").Length > 0 ? "None" : ""),
            ("Tombstones kept for", double.IsFinite(grace) ? ServerFacts.Uptime(grace) : ""),
            ("Speculative retry", Value("speculative_retry")),
            ("Replication", options.Replication),
            ("Durable writes", options.DurableWrites),
            ("Tablets", options.Tablets));
        var table = ServerFacts.Table("Option", "Value", "What it does");
        var rank = Order.Select((name, i) => (name, i)).ToDictionary(p => p.name, p => p.i, StringComparer.Ordinal);
        foreach (var o in options.Values.Where(o => o.Name is not ("keyspace_name" or "table_name"))
                     .OrderBy(o => rank.TryGetValue(o.Name, out var r) ? r : 1000).ThenBy(o => o.Source, StringComparer.Ordinal).ThenBy(o => o.Name, StringComparer.Ordinal))
            table.Rows.Add(o.Source.Length > 0 ? $"{o.Name} ({o.Source})" : o.Name, o.Value, Explanations.TryGetValue(o.Name, out var why) ? why : "");
        var parts = ServerFacts.Table("Setting", "Value");
        foreach (var name in new[] { "compaction", "compression", "caching" })
        {
            var map = Value(name).Trim().TrimStart('{').TrimEnd('}');
            if (map.Length == 0) continue;
            foreach (var part in map.Split(", "))
            {
                var colon = part.IndexOf(": ", StringComparison.Ordinal);
                if (colon > 0) parts.Rows.Add($"{name}.{part[..colon].Trim('\'')}", part[(colon + 2)..].Trim('\''));
            }
        }
        var caption = options.Engine == "ScyllaDB"
            ? "Options from system_schema.tables, with ScyllaDB's own from system_schema.scylla_tables. Change them with ALTER TABLE … WITH; DB Cowboy only reads them."
            : "Options from system_schema.tables. Change them with ALTER TABLE … WITH; DB Cowboy only reads them.";
        return new InsightReport(facts, null, caption,
        [
            new("Options", "Every option the server stores for this table, the important ones first.", table),
            new("Compaction and compression", "The sub-options of the compaction, compression and caching maps.", parts)
        ]);
    }

    // ---- Types, views and functions ----

    public sealed record UserType(string Name, string Fields);
    public sealed record View(string Name, string Base, string Where, bool AllColumns);
    public sealed record Function(string Name, string Arguments, string Returns, string Language, bool CalledOnNull, string Body);
    public sealed record Aggregate(string Name, string Arguments, string StateFunction, string StateType, string FinalFunction, string InitialState, string Returns);
    public sealed record Statement(string Kind, string Name, string Text);

    public sealed class Objects
    {
        public string Engine { get; set; } = "";
        public string Keyspace { get; set; } = "";
        public List<UserType> Types { get; } = [];
        public List<View> Views { get; } = [];
        public List<Function> Functions { get; } = [];
        public List<Aggregate> Aggregates { get; } = [];
        public List<Statement> Describe { get; } = [];
        public string DescribeNote { get; set; } = "";
    }

    public const string ScyllaFunctions = "ScyllaDB 6 keeps user-defined functions and aggregates behind the experimental udf feature (Lua or WebAssembly) and enable_user_defined_functions.";
    public const string CassandraFunctions = "Cassandra creates user-defined functions only when user_defined_functions_enabled is true in cassandra.yaml.";
    public const string NoDescribe = "This server has no server-side DESCRIBE; it needs Cassandra 4.0 or later, or ScyllaDB 5.4 or later.";

    /// <summary>"street text, city text" from parallel lists of names and types.</summary>
    public static string Pairs(IReadOnlyList<string> names, IReadOnlyList<string> types) =>
        string.Join(", ", names.Select((name, i) => i < types.Count ? $"{name} {types[i]}" : name).Concat(types.Skip(names.Count)));

    public static InsightReport ObjectsReport(Objects objects)
    {
        var facts = ServerFacts.Kept(
            ("Keyspace", objects.Keyspace),
            ("User-defined types", objects.Types.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Materialized views", objects.Views.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Functions", objects.Functions.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Aggregates", objects.Aggregates.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("DESCRIBE", objects.Describe.Count > 0 ? $"{objects.Describe.Count:N0} statements" : ""));
        var types = ServerFacts.Table("Type", "Fields");
        foreach (var t in objects.Types) types.Rows.Add(t.Name, t.Fields);
        var views = ServerFacts.Table("View", "Base table", "Where", "Columns");
        foreach (var v in objects.Views) views.Rows.Add(v.Name, v.Base, v.Where, v.AllColumns ? "All" : "Selected");
        var functions = ServerFacts.Table("Function", "Returns", "Language", "On null input", "Body");
        foreach (var f in objects.Functions) functions.Rows.Add($"{f.Name}({f.Arguments})", f.Returns, f.Language, f.CalledOnNull ? "Called" : "Returns null", f.Body);
        var aggregates = ServerFacts.Table("Aggregate", "State function", "State type", "Final function", "Initial state", "Returns");
        foreach (var a in objects.Aggregates) aggregates.Rows.Add($"{a.Name}({a.Arguments})", a.StateFunction, a.StateType, a.FinalFunction, a.InitialState, a.Returns);
        var describe = ServerFacts.Table("Kind", "Name", "Statement");
        foreach (var s in objects.Describe) describe.Rows.Add(s.Kind, s.Name, s.Text);
        var functionNote = objects.Engine == "ScyllaDB" ? ScyllaFunctions : CassandraFunctions;
        var caption = $"{objects.Keyspace}: {objects.Types.Count:N0} types, {objects.Views.Count:N0} materialized views, {objects.Functions.Count:N0} functions and {objects.Aggregates.Count:N0} aggregates, from system_schema." +
            (objects.Views.Count > 0 ? " A materialized view is kept up to date by the server from its base table; reads from it need no ALLOW FILTERING." : "");
        return new InsightReport(facts, null, caption,
        [
            new("Types", objects.Types.Count == 0 ? "This keyspace has no user-defined types." : "From system_schema.types. Columns of these types need frozen<…> to be used in keys or collections.", types),
            new("Views", objects.Views.Count == 0 ? "This keyspace has no materialized views. Cassandra creates them only when materialized_views_enabled is true." : "From system_schema.views: each view's base table and the rows it selects.", views),
            new("Functions", objects.Functions.Count == 0 ? $"This keyspace has no user-defined functions. {functionNote}" : "From system_schema.functions.", functions),
            new("Aggregates", objects.Aggregates.Count == 0 ? $"This keyspace has no user-defined aggregates. {functionNote}" : "From system_schema.aggregates: the state function runs once per row, the final function once at the end.", aggregates),
            new("DESCRIBE", objects.DescribeNote.Length > 0 ? objects.DescribeNote : "The server's own DESCRIBE KEYSPACE output: the CQL that recreates each object.", describe)
        ]);
    }
}
