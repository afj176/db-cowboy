using System.Data;
using System.Globalization;

namespace DbCowboy;

/// <summary>
/// The cluster card (README, Cassandra cluster): every node from system.local and system.peers_v2 (or system.peers)
/// with its data center, rack, release, token count, host ID and schema version, a warning when nodes disagree about
/// the schema, and on ScyllaDB 6.0+ how each table's tablets are spread over the nodes (system.tablets). Hot spots
/// (ScyllaDB's large partition, row and cell records) and node health (Cassandra 4.0+ virtual tables, ScyllaDB's
/// runtime_info) read the servers' own instrumentation tables.
/// </summary>
internal static class CqlCluster
{
    public sealed record Node(string Address, string DataCenter, string Rack, string Version, int Tokens, string HostId, string SchemaVersion, bool Local);

    /// <summary>One table's tablets and how many tablet replicas each node (by host ID) holds.</summary>
    public sealed record TabletTable(string Keyspace, string Table, int Tablets, IReadOnlyDictionary<string, int> Replicas);

    public sealed class Reading
    {
        public string Engine { get; set; } = "";
        public string Keyspace { get; set; } = "";
        public List<Node> Nodes { get; } = [];
        public List<TabletTable> Tablets { get; } = [];
        /// <summary>Why there are no tablets to show: Cassandra, no grant, or no keyspace uses them.</summary>
        public string TabletNote { get; set; } = "";
    }

    public const string CassandraTablets = "Tablets are a ScyllaDB 6.0+ feature. Cassandra places data by token ranges: each node owns the ranges after its tokens.";
    public const string NoTablets = "No keyspace on this cluster uses tablets. ScyllaDB 6.0+ gives tablets to new NetworkTopologyStrategy keyspaces when enable_tablets is on.";

    static string Short(string id) => id.Length > 8 ? id[..8] : id;

    /// <summary>The schema version most nodes report, and the nodes that report another one.</summary>
    public static (string Common, IReadOnlyList<Node> Disagreeing) Schema(IReadOnlyList<Node> nodes)
    {
        var common = nodes.GroupBy(n => n.SchemaVersion).OrderByDescending(g => g.Count()).ThenBy(g => g.Key, StringComparer.Ordinal).FirstOrDefault()?.Key ?? "";
        return (common, nodes.Where(n => n.SchemaVersion != common).ToList());
    }

    public static InsightReport Report(Reading reading)
    {
        var nodes = reading.Nodes.OrderBy(n => n.DataCenter, StringComparer.Ordinal).ThenBy(n => n.Rack, StringComparer.Ordinal).ThenBy(n => n.Address, StringComparer.Ordinal).ToList();
        var (common, disagreeing) = Schema(nodes);
        var centers = nodes.Select(n => n.DataCenter).Distinct().ToList();
        var versions = nodes.Select(n => n.Version).Distinct().ToList();
        var facts = ServerFacts.Kept(
            ("Engine", reading.Engine),
            ("Nodes", nodes.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Data centers", string.Join(", ", centers.Select(dc => $"{dc} ({nodes.Count(n => n.DataCenter == dc)})"))),
            ("Releases", string.Join(", ", versions)),
            ("Schema", nodes.Count == 0 ? "" : disagreeing.Count == 0 ? $"All nodes agree ({Short(common)})" :
                $"{nodes.Select(n => n.SchemaVersion).Distinct().Count()} versions: {string.Join(", ", disagreeing.Select(n => n.Address))} disagree"),
            ("Tokens per node", string.Join(", ", nodes.Select(n => n.Tokens).Distinct().Select(t => t.ToString(CultureInfo.InvariantCulture)))),
            ("Tablets", reading.Tablets.Count == 0 ? "" : $"{reading.Tablets.Sum(t => t.Tablets):N0} in {reading.Tablets.Count:N0} tables"));

        // The card: one row of node cards per data center, then each table's tablets split by node.
        var marks = new List<FigureMark>();
        const double width = 860, left = 130, cardWidth = 230, cardHeight = 60, gap = 10;
        int perRow = (int)((width - left + gap) / (cardWidth + gap));
        double y = 0;
        foreach (var (dc, index) in centers.Select((dc, i) => (dc, i)))
        {
            var here = nodes.Where(n => n.DataCenter == dc).Take(60).ToList();
            marks.Add(new("Text", 0, y + 4, left - 10, 0, "ink", dc.Length > 0 ? dc : "(no data center)", Size: 12.5, Bold: true));
            marks.Add(new("Text", 0, y + 22, left - 10, 0, "muted", $"{here.Count} node{(here.Count == 1 ? "" : "s")}", Size: 11.5));
            for (int i = 0; i < here.Count; i++)
            {
                var n = here[i];
                double x = left + i % perRow * (cardWidth + gap), top = y + i / perRow * (cardHeight + gap);
                var off = n.SchemaVersion != common;
                var tip = $"{n.Address}{(n.Local ? " (the node this connection reads)" : "")} · {n.DataCenter} / {n.Rack} · release {n.Version} · {n.Tokens} tokens · host {n.HostId} · schema {n.SchemaVersion}" +
                          (off ? " · disagrees with the other nodes" : "");
                marks.Add(new("Rect", x, top, cardWidth, cardHeight, off ? "accent" : Figures.Series(index % 6), Tip: tip));
                marks.Add(new("Text", x + 10, top + 6, cardWidth - 16, 0, "on", n.Address + (n.Local ? "  · this node" : ""), Tip: tip, Size: 12.5, Bold: true));
                marks.Add(new("Text", x + 10, top + 24, cardWidth - 16, 0, "on", $"{n.Rack} · {n.Version} · {n.Tokens} tokens", Tip: tip, Size: 11));
                marks.Add(new("Text", x + 10, top + 40, cardWidth - 16, 0, "on", $"host {Short(n.HostId)} · schema {Short(n.SchemaVersion)}", Tip: tip, Size: 11));
            }
            y += Math.Max(1, (here.Count + perRow - 1) / perRow) * (cardHeight + gap) + 8;
        }
        var labels = nodes.ToDictionary(n => n.HostId, n => n.Address, StringComparer.OrdinalIgnoreCase);
        var hosts = reading.Tablets.SelectMany(t => t.Replicas.Keys).Distinct(StringComparer.OrdinalIgnoreCase).Order(StringComparer.OrdinalIgnoreCase).ToList();
        string Host(string id) => labels.TryGetValue(id, out var address) ? address : Short(id);
        if (reading.Tablets.Count > 0)
        {
            marks.Add(new("Text", 0, y + 6, width, 0, "ink", "Tablet replicas per node, by table", Size: 12.5, Bold: true));
            var rows = reading.Tablets.Take(30).Select(t =>
            {
                var total = Math.Max(1, t.Replicas.Values.Sum());
                return new Figures.BarRow($"{t.Keyspace}.{t.Table}",
                    hosts.Where(t.Replicas.ContainsKey).Select(h => new Figures.Segment((double)t.Replicas[h] / total, Figures.Series(hosts.IndexOf(h) % 6),
                        $"{Host(h)}: {t.Replicas[h]:N0} of {total:N0} tablet replicas")).ToList(),
                    $"{t.Tablets:N0} tablet{(t.Tablets == 1 ? "" : "s")}");
            }).ToList();
            var bars = Figures.Bars(rows, width, 240);
            marks.AddRange(bars.Marks.Select(m => m with { Y = m.Y + y + 28 }));
            y += 28 + bars.Height;
        }
        var figure = nodes.Count == 0 ? null : new Figure(width, y + 4, marks);

        var table = ServerFacts.Table("Address", "Data center", "Rack", "Release", "Tokens", "Host ID", "Schema version", "Agrees");
        foreach (var n in nodes)
            table.Rows.Add(n.Address + (n.Local ? " (this node)" : ""), n.DataCenter, n.Rack, n.Version, n.Tokens.ToString(CultureInfo.InvariantCulture), n.HostId, n.SchemaVersion,
                n.SchemaVersion == common ? "Yes" : "No");
        var tablets = ServerFacts.Table("Keyspace", "Table", "Tablets", "Replicas by node");
        foreach (var t in reading.Tablets)
            tablets.Rows.Add(t.Keyspace, t.Table, t.Tablets.ToString("N0", CultureInfo.InvariantCulture),
                string.Join(", ", t.Replicas.OrderBy(r => Host(r.Key), StringComparer.Ordinal).Select(r => $"{Host(r.Key)}: {r.Value:N0}")));
        var caption = disagreeing.Count > 0
            ? $"Warning: nodes disagree about the schema. {string.Join(", ", disagreeing.Select(n => n.Address))} {(disagreeing.Count == 1 ? "reports" : "report")} a different schema version from the rest. A few seconds of disagreement after a schema change is normal; if it lasts, those nodes are missing schema changes and queries can fail on them."
            : $"Each card is a node, grouped by data center. All {nodes.Count:N0} node{(nodes.Count == 1 ? "" : "s")} report the same schema version.";
        if (reading.Tablets.Count > 0) caption += " Each tablet bar shows how a table's tablet replicas are spread over the nodes.";
        var tabletNote = reading.Tablets.Count > 0 ? $"From system.tablets: one row per tablet, with the nodes (and shards) holding its replicas. Tables in {reading.Keyspace} are listed with the rest of the cluster's." : reading.TabletNote;
        return new InsightReport(facts, figure, caption,
        [
            new("Nodes", "From system.local (this node) and system.peers_v2 or system.peers (the others), as this node sees them.", table),
            new("Tablets", tabletNote, tablets)
        ]);
    }

    // ---- Hot spots ----

    public sealed record Spot(string Kind, string Table, long Size, string Partition, string Clustering, string Column, long Rows, string Written);

    public sealed class Spots
    {
        public string Engine { get; set; } = "";
        public string Keyspace { get; set; } = "";
        public List<Spot> Items { get; } = [];
        /// <summary>Records for other keyspaces on this node.</summary>
        public int Elsewhere { get; set; }
        public string Note { get; set; } = "";
    }

    public const string ScyllaOnly = "system.large_partitions, large_rows and large_cells are ScyllaDB tables. Cassandra reports large partitions as warnings in its log during compaction (compaction_large_partition_warning_threshold), and nodetool tablehistograms shows partition sizes.";

    public static InsightReport HotSpots(Spots spots)
    {
        var partitions = spots.Items.Where(s => s.Kind == "partition").OrderByDescending(s => s.Size).ToList();
        var rows = spots.Items.Where(s => s.Kind == "row").OrderByDescending(s => s.Size).ToList();
        var cells = spots.Items.Where(s => s.Kind == "cell").OrderByDescending(s => s.Size).ToList();
        var scylla = spots.Engine == "ScyllaDB";
        var largest = partitions.FirstOrDefault();
        var facts = ServerFacts.Kept(
            ("Keyspace", spots.Keyspace),
            ("Large partitions", scylla ? partitions.Count.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Large rows", scylla ? rows.Count.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Large cells", scylla ? cells.Count.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Largest partition", largest is null ? "" : $"{ServerFacts.Bytes(largest.Size)} in {largest.Table} ({largest.Partition})"),
            ("In other keyspaces", spots.Elsewhere > 0 ? spots.Elsewhere.ToString("N0", CultureInfo.InvariantCulture) : ""));
        var byTable = spots.Items.GroupBy(s => s.Table).Select(g => (Table: g.Key, Size: g.Max(s => s.Size), Count: g.Count())).OrderByDescending(t => t.Size).Take(20).ToList();
        var top = Math.Max(1, byTable.Select(t => t.Size).DefaultIfEmpty(0).Max());
        var figure = byTable.Count == 0 ? null : Figures.Bars(byTable.Select(t => new Figures.BarRow(t.Table,
            [new Figures.Segment((double)t.Size / top, "accent", $"{t.Table}: largest record {ServerFacts.Bytes(t.Size)}")],
            $"{ServerFacts.Bytes(t.Size)} · {t.Count:N0}")).ToList(), 860);
        var caption = !scylla ? ScyllaOnly
            : spots.Note.Length > 0 ? spots.Note
            : spots.Items.Count == 0 ? $"Nothing in {spots.Keyspace} is over ScyllaDB's warning thresholds on this node."
            : "Each bar is a table's largest recorded partition, row or cell. ScyllaDB records them when it writes an SSTable holding one over its warning thresholds; a record goes when its SSTable is compacted away.";
        var partitionTable = ServerFacts.Table("Table", "Partition key", "Size", "Rows", "Written");
        foreach (var s in partitions) partitionTable.Rows.Add(s.Table, s.Partition, ServerFacts.Bytes(s.Size), s.Rows > 0 ? s.Rows.ToString("N0", CultureInfo.InvariantCulture) : "", s.Written);
        var rowTable = ServerFacts.Table("Table", "Partition key", "Clustering key", "Size", "Written");
        foreach (var s in rows) rowTable.Rows.Add(s.Table, s.Partition, s.Clustering, ServerFacts.Bytes(s.Size), s.Written);
        var cellTable = ServerFacts.Table("Table", "Partition key", "Clustering key", "Column", "Size", "Written");
        foreach (var s in cells) cellTable.Rows.Add(s.Table, s.Partition, s.Clustering, s.Column, ServerFacts.Bytes(s.Size), s.Written);
        string Note(string table, string threshold) => !scylla ? ScyllaOnly : spots.Note.Length > 0 ? spots.Note :
            $"From system.{table}: records over {threshold}.";
        return new InsightReport(facts, figure, caption,
        [
            new("Partitions", Note("large_partitions", "compaction_large_partition_warning_threshold_mb or compaction_rows_count_warning_threshold"), partitionTable),
            new("Rows", Note("large_rows", "compaction_large_row_warning_threshold_mb"), rowTable),
            new("Cells", Note("large_cells", "compaction_large_cell_warning_threshold_mb or compaction_collection_elements_count_warning_threshold"), cellTable)
        ]);
    }

    // ---- Node health ----

    /// <summary>What a node's virtual tables said, each table with a note when it couldn't be read.</summary>
    public sealed class Health
    {
        public string Engine { get; set; } = "";
        public DataTable? Pools { get; set; }
        public DataTable? Caches { get; set; }
        public DataTable? Tasks { get; set; }
        public DataTable? Clients { get; set; }
        public DataTable? Runtime { get; set; }
        public Dictionary<string, string> Notes { get; } = new(StringComparer.Ordinal);
    }

    static string Field(DataRow row, string column) =>
        row.Table.Columns.Contains(column) && row[column] is string text && text != "NULL" ? text : "";

    static double Number(DataRow row, string column) => ServerFacts.Number(Field(row, column)) is var n && double.IsFinite(n) ? n : 0;

    /// <summary>The note for a virtual table this account couldn't read, naming the grant.</summary>
    public static string Denied(string table) => $"This account may not read {table}. A superuser can allow it with GRANT SELECT ON {table} TO <role>.";

    public static string Missing(string table, string engine) => engine == "ScyllaDB"
        ? $"ScyllaDB has no {table}."
        : $"This server has no {table}; it needs Cassandra 4.0 or later.";

    public static InsightReport NodeHealth(Health health)
    {
        var scylla = health.Engine == "ScyllaDB";
        var pools = health.Pools?.Rows.Cast<DataRow>().ToList() ?? [];
        var caches = health.Caches?.Rows.Cast<DataRow>().ToList() ?? [];
        var tasks = health.Tasks?.Rows.Cast<DataRow>().ToList() ?? [];
        var clients = health.Clients?.Rows.Cast<DataRow>().ToList() ?? [];
        var runtime = health.Runtime?.Rows.Cast<DataRow>().ToList() ?? [];
        string Runtime(string group, string item) => runtime.FirstOrDefault(r => Field(r, "group") == group && Field(r, "item") == item) is { } r ? Field(r, "value") : "";
        var pending = pools.Sum(r => Number(r, "pending_tasks"));
        var blocked = pools.Sum(r => Number(r, "blocked_tasks"));
        var keyCache = caches.FirstOrDefault(r => Field(r, "name") == "keys");
        var scyllaHits = ServerFacts.Number(Runtime("cache", "hits"));
        var scyllaMisses = ServerFacts.Number(Runtime("cache", "misses"));
        var facts = ServerFacts.Kept(
            ("Engine", health.Engine),
            ("Pending tasks", health.Pools is null ? "" : $"{pending:N0}" + (pending > 0 ? " in " + string.Join(", ", pools.Where(r => Number(r, "pending_tasks") > 0).Select(r => Field(r, "name"))) : "")),
            ("Blocked tasks", health.Pools is null ? "" : $"{blocked:N0}"),
            ("Key cache hit rate", keyCache is null ? "" : HitRatio(Field(keyCache, "hit_ratio"))),
            ("Row cache hit rate", caches.FirstOrDefault(r => Field(r, "name") == "rows") is { } rowCache ? HitRatio(Field(rowCache, "hit_ratio")) : ""),
            ("Cache hit rate", ServerFacts.HitRate(scyllaHits, scyllaMisses)),
            ("Memory used", ServerFacts.Number(Runtime("memory", "used")) is var used && double.IsFinite(used) ? $"{ServerFacts.Bytes(used)} of {ServerFacts.Bytes(ServerFacts.Number(Runtime("memory", "total")))}" : ""),
            ("Uptime", Runtime("generic", "uptime")),
            ("Running compactions", health.Tasks is null ? "" : tasks.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Client connections", health.Clients is null ? "" : clients.Count.ToString("N0", CultureInfo.InvariantCulture)));

        // The figure: cache hit rates, and thread pools that have work waiting.
        var bars = new List<Figures.BarRow>();
        foreach (var c in caches)
        {
            var ratio = ServerFacts.Number(Field(c, "hit_ratio"));
            var requests = Number(c, "request_count");
            bars.Add(new($"{Field(c, "name")} cache", [new(double.IsFinite(ratio) ? ratio : 0, "teal", $"{Field(c, "name")} cache: {HitRatio(Field(c, "hit_ratio")).OrIfEmpty("no requests yet")}")],
                requests > 0 ? $"{HitRatio(Field(c, "hit_ratio"))} of {requests:N0}" : "no requests"));
        }
        if (double.IsFinite(scyllaHits) && double.IsFinite(scyllaMisses) && scyllaHits + scyllaMisses > 0)
            bars.Add(new("Row cache", [new(scyllaHits / (scyllaHits + scyllaMisses), "teal", $"Row cache: {ServerFacts.HitRate(scyllaHits, scyllaMisses)} hits")], ServerFacts.HitRate(scyllaHits, scyllaMisses) + " hits"));
        foreach (var (name, label) in new[] { ("memory", "Memory"), ("cache", "Cache memory") })
        {
            var usedBytes = ServerFacts.Number(Runtime(name, name == "memory" ? "used" : "memory_used"));
            var total = ServerFacts.Number(Runtime(name, name == "memory" ? "total" : "memory_total"));
            if (double.IsFinite(usedBytes) && double.IsFinite(total) && total > 0)
                bars.Add(new(label, [new(usedBytes / total, "series:1", $"{label}: {ServerFacts.Bytes(usedBytes)} of {ServerFacts.Bytes(total)}")], ServerFacts.Bytes(usedBytes)));
        }
        foreach (var p in pools.Where(r => Number(r, "pending_tasks") > 0 || Number(r, "blocked_tasks") > 0 || Number(r, "active_tasks") > 0).OrderByDescending(r => Number(r, "pending_tasks")).Take(12))
        {
            double active = Number(p, "active_tasks"), waiting = Number(p, "pending_tasks"), stuck = Number(p, "blocked_tasks");
            double limit = Math.Max(1, Math.Max(Number(p, "active_tasks_limit"), active + waiting + stuck));
            bars.Add(new(Field(p, "name"), [new(active / limit, "series:0", $"{active:N0} active"), new(waiting / limit, "warn", $"{waiting:N0} pending"), new(stuck / limit, "accent", $"{stuck:N0} blocked")],
                $"{active:N0} · {waiting:N0} · {stuck:N0}"));
        }
        var figure = bars.Count == 0 ? null : Figures.Bars(bars, 860);
        var caption = scylla
            ? "ScyllaDB has no thread pool or compaction virtual tables; its cache and memory counters come from system.runtime_info, and connected clients from system.clients."
            : "Caches are drawn by hit rate. A thread pool with pending or blocked tasks is where this node is falling behind (bars: active, pending, blocked). Read from Cassandra 4.0+ virtual tables in system_views.";

        var poolTable = ServerFacts.Table("Pool", "Active", "Pending", "Blocked now", "Blocked all time", "Completed");
        foreach (var p in pools.OrderByDescending(r => Number(r, "pending_tasks")).ThenByDescending(r => Number(r, "blocked_tasks")).ThenBy(r => Field(r, "name"), StringComparer.Ordinal))
            poolTable.Rows.Add(Field(p, "name"), Field(p, "active_tasks"), Field(p, "pending_tasks"), Field(p, "blocked_tasks"), Field(p, "blocked_tasks_all_time"), Field(p, "completed_tasks"));
        var cacheTable = ServerFacts.Table("Cache", "Hit rate", "Requests", "Entries", "Size", "Capacity");
        foreach (var c in caches)
            cacheTable.Rows.Add(Field(c, "name"), HitRatio(Field(c, "hit_ratio")), Field(c, "request_count"), Field(c, "entry_count"),
                ServerFacts.Bytes(Number(c, "size_bytes")), ServerFacts.Bytes(Number(c, "capacity_bytes")));
        var taskTable = ServerFacts.Table("Keyspace", "Table", "Kind", "Progress");
        foreach (var t in tasks)
        {
            double done = Number(t, "progress"), total = Number(t, "total");
            var unit = Field(t, "unit");
            string Amount(double v) => unit == "bytes" ? ServerFacts.Bytes(v) : $"{v:N0} {unit}".Trim();
            taskTable.Rows.Add(Field(t, "keyspace_name"), Field(t, "table_name"), Field(t, "kind"),
                total > 0 ? $"{done / total:P0} · {Amount(done)} of {Amount(total)}" : Amount(done));
        }
        var clientTable = ServerFacts.Table("User", "Driver", "Connections", "Requests");
        foreach (var g in clients.GroupBy(r => (User: Field(r, "username"), Driver: $"{Field(r, "driver_name")} {Field(r, "driver_version")}".Trim()))
                     .OrderByDescending(g => g.Count()).ThenBy(g => g.Key.User, StringComparer.Ordinal))
            clientTable.Rows.Add(g.Key.User, g.Key.Driver, g.Count().ToString("N0", CultureInfo.InvariantCulture),
                health.Clients!.Columns.Contains("request_count") ? g.Sum(r => Number(r, "request_count")).ToString("N0", CultureInfo.InvariantCulture) : "");
        var runtimeTable = ServerFacts.Table("Group", "Item", "Value");
        foreach (var r in runtime) runtimeTable.Rows.Add(Field(r, "group"), Field(r, "item"), Field(r, "value"));
        string Note(string key, string fallback) => health.Notes.TryGetValue(key, out var note) ? note : fallback;
        var sections = new List<InsightSection>
        {
            new("Thread pools", Note("pools", "From system_views.thread_pools: work each stage is doing, waiting for, and refused."), poolTable),
            new("Caches", Note("caches", "From system_views.caches: key, row, counter and chunk caches."), cacheTable),
            new("Compactions", Note("tasks", tasks.Count == 0 ? "No compactions or other SSTable tasks are running on this node." : "From system_views.sstable_tasks: compactions and other SSTable work running now."), taskTable),
            new("Clients", Note("clients", "Connections to this node by user and driver; the Server view lists each one."), clientTable)
        };
        if (scylla || health.Runtime is not null || health.Notes.ContainsKey("runtime"))
            sections.Add(new("Runtime", Note("runtime", "From system.runtime_info: ScyllaDB's cache, memory, memtable and gossip counters."), runtimeTable));
        return new InsightReport(facts, figure, caption, sections);
    }

    /// <summary>"87.7%" from a hit ratio between 0 and 1, or empty when the cache has had no requests (NaN).</summary>
    public static string HitRatio(string ratio) =>
        ServerFacts.Number(ratio) is var value && double.IsFinite(value) ? (value * 100).ToString("0.#", CultureInfo.InvariantCulture) + "%" : "";
}
