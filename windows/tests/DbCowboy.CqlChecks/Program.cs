using System.Data;
using Cassandra;
using DbCowboy;

static void Require(bool condition, string detail)
{
    if (!condition) throw new InvalidOperationException(detail);
}

var endpoint = CqlWorkspace.Parse("scylla://cowboy:p%40ss@db.example.org:9142/warehouse");
Require(endpoint.Engine == "ScyllaDB" && endpoint.Tls && endpoint.Host == "db.example.org" && endpoint.Port == 9142 &&
    endpoint.Keyspace == "warehouse" && endpoint.Password == "p@ss", "CQL URI and verified TLS defaults failed.");
foreach (var uri in new[] { "cassandra://db.example.org/main?tls=disable", "scylla://localhost/no/such", "redis://localhost/keyspace" })
{
    try { CqlWorkspace.Parse(uri); throw new InvalidOperationException("An invalid CQL endpoint was accepted."); }
    catch (ArgumentException) { }
}
foreach (var sql in new[] { "SELECT * FROM shipments; -- note", "/* lead */ SELECT 'test;data' FROM shipments",
    "SELECT $$quoted;test$$ FROM shipments" }) CqlWorkspace.Validate(sql);
foreach (var sql in new[] { "INSERT INTO shipments (depot,sequence) VALUES ('a',1)", "SELECT * FROM shipments; TRUNCATE shipments",
    "SELECTED * FROM shipments", "BEGIN BATCH", "SELECT * FROM shipments; SELECT * FROM shipments" })
{
    try { CqlWorkspace.Validate(sql); throw new InvalidOperationException("A blocked CQL statement was accepted."); }
    catch (ArgumentException) { }
}

var address = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_CQL_URI");
// Saved connections: the address keeps everything but the password, and the password goes back in unchanged.
foreach (var (full, saved, secret) in new[]
{
    ("scylla://cowboy:p%40ss%3Aw%2Frd@db.example.org:9142/fleet?tls=verify-full", "scylla://cowboy@db.example.org:9142/fleet?tls=verify-full", "p@ss:w/rd"),
    ("cassandra://127.0.0.1/fleet", "cassandra://127.0.0.1/fleet", "")
})
{
    var (stored, password) = CqlWorkspace.SplitPassword(full);
    Require(stored == saved && password == secret && CqlWorkspace.Parse(stored).Password == "" &&
        CqlWorkspace.Parse(EngineAddress.WithPassword(stored, password)) == CqlWorkspace.Parse(full),
        $"A saved CQL address must drop only the password: {stored}");
}

// The WHERE check: what Cassandra would refuse, explained before the query is sent.
CqlModel.Column Key(string name, string kind, int position, string order = "none") => new(name, kind, position, "int", order);
var composite = new CqlModel.Model("legs", [Key("a", "partition_key", 0), Key("b", "partition_key", 1), Key("c1", "clustering", 0, "asc"),
    Key("c2", "clustering", 1, "desc"), Key("s", "static", -1), Key("note", "regular", -1), Key("tagged", "regular", -1)], ["tagged"]);
foreach (var (cql, expected) in new[]
{
    ("SELECT * FROM legs WHERE a = 1 AND b = 2", ""), ("SELECT * FROM fleet.legs WHERE a = 1 AND b IN (2, 3) AND c1 = 1 AND c2 > 3", ""),
    ("SELECT * FROM legs", ""), ("SELECT * FROM legs WHERE token(a, b) > 0", ""), ("SELECT * FROM legs WHERE note = 'x' ALLOW FILTERING", ""),
    ("SELECT * FROM legs WHERE tagged = 1", ""), ("SELECT * FROM other WHERE note = 1", ""), ("SELECT * FROM legs WHERE (c1, c2) > (1, 2)", ""),
    ("SELECT * FROM legs WHERE a = 1", "partition key needs every column: b"),
    ("SELECT * FROM \"legs\" WHERE a = 1 AND b = 2 AND c2 = 3", "has to be restricted before c2"),
    ("SELECT * FROM legs WHERE a = 1 AND b = 2 AND c1 > 1 AND c2 = 3", "After a range on c1"),
    ("SELECT * FROM legs WHERE c1 = 1", "Without the partition key"),
    ("select * from LEGS where A = 1 and B = 2 and NOTE = 'where c1 = 1' -- and c2 = 2", "note isn't part of the primary key")
})
{
    var problem = CqlModel.Check(composite, cql);
    Require(expected.Length == 0 ? problem.Length == 0 : problem.Contains(expected, StringComparison.Ordinal), $"The CQL WHERE check was wrong for {cql}: {problem}");
}
Require(CqlModel.IndexTarget("values(tags)") == "tags" && CqlModel.IndexTarget("\"Note\"") == "Note" && CqlModel.Target("SELECT x FROM \"Fleet\".legs") == ("Fleet", "legs"),
    "CQL index targets or query targets were read wrongly.");
var card = CqlModel.Report(composite, 60, 0);
Require(card.Figure!.Marks.Any(mark => mark.Key == "query") && card.Sections[0].Table.Rows.Count >= 8 &&
    CqlModel.PartitionQuery(composite) == "SELECT * FROM legs WHERE a = ? AND b = ?", "The CQL data model card was incomplete.");
var traced = CqlTrace.Report(new("10.0.0.1", 1200, "Execute CQL3 query", "now",
    [new("10.0.0.1", "Native-1", 10, "Parsing"), new("10.0.0.2", "Read-1", 300, "Read 3 live rows and 412 tombstone cells"),
     new("10.0.0.2", "Read-1", 500, "Merged data from memtables and 2 sstables"), new("10.0.0.1", "Native-1", 900, "Sending response")]));
Require(traced.Facts.Any(f => f is { Name: "Tombstones read", Value: "412" }) && traced.Facts.Any(f => f is { Name: "SSTables merged", Value: "2" }) &&
    traced.Figure!.Marks.Any(mark => mark.Role == "accent") && traced.Sections[0].Table.Rows.Count == 4, "The CQL trace report was wrong.");

// Cells, cluster, hot spots, health, options and schema objects: the parts that don't need a server.
Require(CqlCells.Literal("timestamp", "2024-03-01T06:30:00.0000000+00:00") == "1709274600000" && CqlCells.Literal("timestamp", "1709274600000") == "1709274600000" &&
    CqlCells.Literal("date", "1709251200") == "'2024-03-01'" && CqlCells.Literal("date", "2024-03-01") == "'2024-03-01'" &&
    CqlCells.Literal("blob", "0xFF0009 · 3 bytes") == "0xFF0009" && CqlCells.Literal("blob", "0xFF00… · 40 bytes") is null &&
    CqlCells.Literal("text", "O'Hara") == "'O''Hara'" && CqlCells.Literal("int", "12; DROP") is null && CqlCells.Literal("boolean", "True") == "true" &&
    CqlCells.Literal("uuid", "a29acc73-5787-48ec-bfcb-c5a8acc2e4ac") == "a29acc73-5787-48ec-bfcb-c5a8acc2e4ac" && CqlCells.Literal("frozen<list<int>>", "[1]") is null,
    "CQL key literals were wrong.");
Require(CqlCells.Unreadable("counter").Contains("Counters") && CqlCells.Unreadable("set<text>").Contains("collection") && CqlCells.Unreadable("address").Contains("user-defined") &&
    CqlCells.Unreadable("frozen<address>").Length == 0 && CqlCells.Unreadable("vector<float, 3>").Length == 0 && CqlCells.Unreadable("text").Length == 0,
    "CQL write time eligibility was wrong.");
var lookup = CqlCells.Lookup("fleet", composite, name => name switch { "a" => "1", "b" => "2", "c1" => "3", "c2" => "4", "note" => "x", _ => null });
Require(lookup.Problem.Length == 0 && lookup.Statement == "SELECT WRITETIME(\"s\"), TTL(\"s\"), \"s\", WRITETIME(\"note\"), TTL(\"note\"), \"note\", WRITETIME(\"tagged\"), TTL(\"tagged\"), \"tagged\" FROM \"fleet\".\"legs\" WHERE \"a\" = 1 AND \"b\" = 2 AND \"c1\" = 3 AND \"c2\" = 4" &&
    lookup.Key == "a = 1, b = 2, c1 = 3, c2 = 4" && lookup.Others.Count == 4, $"The CQL write time lookup was wrong: {lookup.Statement} {lookup.Problem}");
Require(CqlCells.Lookup("fleet", composite, name => name == "a" ? "1" : null).Problem.Contains("doesn't include b"), "A CQL write time lookup without the whole key was allowed.");
var cellReport = CqlCells.Report("legs", "a = 1", [new("note", "Regular", "text", "x", 1700000000000000, 60, ""), new("tagged", "Regular", "int", "NULL", null, null, "")], 1700000060000000);
Require(cellReport.Facts.Any(f => f is { Name: "Newest write", Value: "note: 2023-11-14 22:13:20 UTC" }) && cellReport.Sections[0].Table.Rows[0]["TTL"] as string == "1 min 0 s left" &&
    CqlCells.Describe(new("note", "Regular", "text", "x", 1700000000000000, null, ""), 1700000060000000) == "Written 2023-11-14 22:13:20 UTC (1 min 0 s ago) · No TTL" &&
    CqlCells.Levels[0].Name == "LOCAL_ONE" && CqlCells.Explain("QUORUM").Contains("majority"), "The CQL cell report or consistency levels were wrong.");
var split = new CqlCluster.Reading { Engine = "Cassandra", Keyspace = "fleet" };
split.Nodes.AddRange([new("10.0.0.1", "dc1", "r1", "5.0.2", 16, "h1", "s1", true), new("10.0.0.2", "dc1", "r2", "5.0.2", 16, "h2", "s1", false),
    new("10.0.0.3", "dc2", "r1", "5.0.2", 16, "h3", "s2", false)]);
var splitReport = CqlCluster.Report(split);
Require(splitReport.FigureCaption.StartsWith("Warning: nodes disagree about the schema. 10.0.0.3 reports", StringComparison.Ordinal) &&
    splitReport.Figure!.Marks.Count(m => m.Role == "accent") == 1 && splitReport.Sections[0].Table.Rows.Count == 3 &&
    splitReport.Facts.Any(f => f is { Name: "Data centers", Value: "dc1 (2), dc2 (1)" }), "The CQL cluster card missed a schema disagreement.");
Require(CqlCluster.HotSpots(new CqlCluster.Spots { Engine = "Cassandra", Keyspace = "fleet" }).FigureCaption == CqlCluster.ScyllaOnly &&
    CqlCluster.HitRatio("0.877193") == "87.7%" && CqlCluster.HitRatio("NaN") == "" &&
    CqlSchema.Entry("{class: org.apache.cassandra.db.compaction.TimeWindowCompactionStrategy, compaction_window_size: 6}", "compaction_window_size") == "6" &&
    CqlSchema.ShortClass("org.apache.cassandra.io.compress.LZ4Compressor") == "LZ4Compressor" && CqlSchema.Pairs(["a", "b"], ["int", "map<text, int>"]) == "a int, b map<text, int>",
    "CQL hot spot, cache or option helpers were wrong.");

// Reviewed row edits: types, literals and statements (README, Cassandra and ScyllaDB row edits).
CqlEditChecks.Offline();

if (address is null)
{
    Require(args.Contains("--parser-only"), "Set DBCOWBOY_TEST_CQL_URI or pass --parser-only.");
    Console.WriteLine("CQL endpoint parsing and read-only checks passed.");
    return;
}
using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(45));
var session = new CqlWorkspace(address);
var catalog = await session.Discover(deadline.Token);
var table = catalog.Tables.Single(item => item.Name == "shipments");
Require(table.DefaultTtl == 3600 && table.GraceSeconds == 864000 && catalog.Version.Length > 0 &&
    (session.Engine != "Cassandra" || catalog.ClusterName.Length > 0), "CQL default TTL, GC grace or node metadata failed.");
if (session.Engine == "ScyllaDB")
{
    bool readable = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_SCYLLA_VERSION") is not null;
    Require(catalog.Version.StartsWith(readable ? "6.2" : "Cassandra compatibility ", StringComparison.Ordinal),
        "ScyllaDB version visibility was reported incorrectly.");
}
var columns = await session.Columns(table, null, deadline.Token);
Require(columns.Rows.Rows.Cast<DataRow>().Any(row => (string)row["column_name"] == "depot" && (string)row["kind"] == "partition_key") &&
    columns.Rows.Rows.Cast<DataRow>().Any(row => (string)row["column_name"] == "sequence" && (string)row["kind"] == "clustering"),
    "CQL partition or clustering key metadata failed.");
var indexes = (await session.Indexes(table, null, deadline.Token)).Rows;
Require(indexes.Rows.Count == 1 && (string)indexes.Rows[0]["Index"] == "shipment_note_idx" &&
    ((string)indexes.Rows[0]["Kind"]).Length > 0 && ((string)indexes.Rows[0]["Target and options"]).Contains("target: note"),
    "CQL index name, kind or options were lost.");
var emptyIndexes = await session.Indexes(catalog.Tables.Single(item => item.Name == "warehouses"), null, deadline.Token);
Require(emptyIndexes.Rows.Columns.Count == 3 && emptyIndexes.Rows.Rows.Count == 0 && emptyIndexes.Continuation is null,
    "CQL index results escaped their selected table.");
var first = await session.Browse(table, null, deadline.Token);
Require(first.Rows.Rows.Count == 100 && first.Continuation?.Length > 0 && first.Rows.Rows[0].IsNull("note") &&
    (string)first.Rows.Rows[0]["packet"] == "0xFF0009 · 3 bytes" &&
    ((string)first.Rows.Rows[0]["tags"]).Contains("checked"), "CQL first page or typed previews failed.");
var second = await session.Browse(table, first.Continuation, deadline.Token);
Require(second.Rows.Rows.Count == 5 && second.Continuation is null &&
    (string)second.Rows.Rows[0]["sequence"] == "101", "CQL native page state failed.");
var query = await session.Query("SELECT ttl(note) AS remaining, note FROM shipments WHERE depot = 'western' AND sequence = 2", null, deadline.Token);
Require(query.Rows.Rows.Count == 1 && (string)query.Rows.Rows[0]["note"] == "Shipment 2" &&
    int.TryParse((string)query.Rows.Rows[0]["remaining"], out var ttl) && ttl > 0, "CQL fault or TTL query failed.");
// Server status: the node and cluster from the system tables, and the clients table where the server has one.
var serverStatus = await session.ServerStatus(deadline.Token);
Require(serverStatus.Facts.Any(fact => fact.Name == "Engine" && fact.Value == session.Engine) &&
    serverStatus.Facts.Any(fact => fact.Name == "Nodes" && fact.Value == "1") && serverStatus.ActivityNote.Length > 0 &&
    serverStatus.Activity.Rows.Count >= 1,
    $"CQL server status failed: {serverStatus.ActivityNote}");
// The data model of the fixture table, and a traced read of one partition.
var shape = await session.Model(table, deadline.Token);
Require(shape.Partition.Select(c => c.Name).SequenceEqual(["depot"]) && shape.Clustering.Single() is { Name: "sequence", Order: "asc" } &&
    shape.Regular.Select(c => c.Name).SequenceEqual(["note", "packet", "tags"]) && shape.Indexed.SequenceEqual(["note"]) &&
    CqlModel.Check(shape, "SELECT * FROM shipments WHERE sequence = 3").Contains("Without the partition key") &&
    CqlModel.Check(shape, "SELECT * FROM shipments WHERE note = 'Shipment 3'").Length == 0, $"The CQL data model was read wrongly: {string.Join(" / ", shape.Columns)} idx {string.Join(",", shape.Indexed)} chk {CqlModel.Check(shape, "SELECT * FROM shipments WHERE sequence = 3")}");
var trace = await session.Trace("SELECT * FROM shipments WHERE depot = 'western' LIMIT 5", deadline.Token);
Require(trace.Events.Count > 0 && trace.DurationMicros > 0 && CqlTrace.Report(trace).Figure is not null, "The CQL trace was empty.");
// Search: Cassandra's cowboy_search keyspace (cql-search.cql) has SAI indexes and vector columns; ScyllaDB 6 has
// neither, so its fixture keyspace lists the ordinary index on note and explains vectors.
var plainSearch = await session.SearchTargets(deadline.Token);
Require(plainSearch.Vectors.Count == 0 && plainSearch.Indexes.Any(i => i.Table == "shipments" && i.Target == "note" && !CqlSearch.Sai(i.Class)) &&
    CqlSearch.Report(plainSearch, null, "").FigureCaption == CqlSearch.NoVectors,
    $"{session.Engine} indexes were read wrongly: {string.Join(" / ", plainSearch.Indexes.Select(i => $"{i.Table}.{i.Name}:{i.Target}:{i.Class}"))}");
if (session.Engine == "Cassandra")
{
    var searching = new CqlWorkspace(address.Replace("/cowboy_cql_fixture", "/cowboy_search", StringComparison.Ordinal));
    var targets = await searching.SearchTargets(deadline.Token);
    Require(targets.Vectors.Count == 2 && targets.Vectors[0] is { Table: "cargo", Column: "embedding", Dimensions: 3, Index: "cargo_embedding", Similarity: "COSINE" } &&
        targets.Vectors[1] is { Table: "loose", Dimensions: 2, Index: "" } && targets.Indexes.Count(i => CqlSearch.Sai(i.Class)) == 2 &&
        targets.Keys["cargo"].SequenceEqual(["id"]) && targets.Others["cargo"].SequenceEqual(["kind", "title"]),
        $"Cassandra vector columns were read wrongly: {string.Join(" / ", targets.Vectors.Select(v => $"{v.Table}.{v.Column}:{v.Dimensions}:{v.Index}:{v.Similarity}"))}");
    var near = await searching.SearchVector(targets, targets.Vectors[0], "[0, 1, 0]", 3, deadline.Token);
    var nearReport = CqlSearch.Report(targets, near, "");
    Require(near is { Kind: "Vector", Measure: "similarity cosine", LowerIsCloser: false } && near.Hits.Select(h => h.Label).SequenceEqual(["east", "northeast", "north"]) &&
        Math.Abs(near.Hits[0].Score - 1) < 1e-4 && near.Hits[2].Score < near.Hits[1].Score && near.Hits[0].Fields.Any(f => f is ("title", "dry crate east")) &&
        nearReport.Sections[0].Table.Rows.Count == 3 && nearReport.Sections[1].Table.Rows.Count == 2,
        $"Cassandra vector search was wrong: {string.Join(", ", near.Hits.Select(h => $"{h.Label}={h.Score}"))}");
    foreach (var (column, vector) in new[] { (targets.Vectors[0], "[1, 0]"), (targets.Vectors[1], "[1, 0]") })
    {
        try { await searching.SearchVector(targets, column, vector, 3, deadline.Token); throw new InvalidOperationException($"Cassandra accepted an impossible search on {column.Table}."); }
        catch (ArgumentException) { }
    }
}
// The cluster card, hot spots, node health, table options, schema objects and write times read the cowboy_extras
// keyspace (cql-extras.cql); ScyllaDB has tablets in cowboy_tablets and large partition records after a flush.
var scylla = session.Engine == "ScyllaDB";
var topology = await session.Topology(deadline.Token);
var local = topology.Nodes.Single();
var clusterCard = CqlCluster.Report(topology);
Require(local.Local && local.Tokens > 0 && local.HostId.Length == 36 && local.SchemaVersion.Length == 36 && local.DataCenter == "datacenter1" &&
    clusterCard.FigureCaption.Contains("report the same schema version") && clusterCard.Figure is not null &&
    (scylla ? topology.Tablets.Any(t => t is { Keyspace: "cowboy_tablets", Table: "parcels", Tablets: > 0 } && t.Replicas.ContainsKey(local.HostId)) &&
        clusterCard.Sections[1].Table.Rows.Count == topology.Tablets.Count
        : topology.Tablets.Count == 0 && topology.TabletNote == CqlCluster.CassandraTablets),
    $"The CQL cluster card was wrong: {string.Join(" / ", topology.Nodes)} tablets {topology.Tablets.Count} {topology.TabletNote}");
var extras = new CqlWorkspace(address.Replace("/cowboy_cql_fixture", "/cowboy_extras", StringComparison.Ordinal));
var extraCatalog = await extras.Discover(deadline.Token);
Require(extraCatalog.Tables.Select(t => t.Name).SequenceEqual(["depot_visits", "depots", "events", "readings"]), $"cowboy_extras tables: {string.Join(", ", extraCatalog.Tables)}");
var spots = await extras.HotSpots(deadline.Token);
var spotReport = CqlCluster.HotSpots(spots);
Require(scylla ? spots.Note.Length == 0 && spots.Items.Any(s => s is { Kind: "partition", Table: "readings", Partition: "probe-1", Rows: 60 } && s.Size > 0) &&
        spotReport.Sections[0].Table.Rows.Count >= 1 && spotReport.Figure is not null
    : spotReport.FigureCaption == CqlCluster.ScyllaOnly && spots.Items.Count == 0,
    $"CQL hot spots were wrong: {spots.Note} {string.Join(" / ", spots.Items)}");
var health = await extras.Health(deadline.Token);
var healthReport = CqlCluster.NodeHealth(health);
Require(scylla ? health.Runtime is { Rows.Count: > 0 } && health.Clients is { Rows.Count: > 0 } && healthReport.Sections.Any(s => s.Title == "Runtime" && s.Table.Rows.Count > 0) &&
        healthReport.Facts.Any(f => f.Name == "Memory used") && health.Notes["pools"].Contains("one thread per core")
    : health.Pools is { Rows.Count: > 5 } && health.Caches is not null && health.Caches.Rows.Cast<DataRow>().Any(r => (string)r["name"] == "keys") && health.Tasks is not null &&
        health.Clients is { Rows.Count: > 0 } && health.Notes.Count == 0 && healthReport.Figure is not null && healthReport.Facts.Any(f => f.Name == "Pending tasks"),
    $"CQL node health was wrong: {string.Join(" / ", health.Notes.Select(n => n.Key + ": " + n.Value))}");
var eventsTable = extraCatalog.Tables.Single(t => t.Name == "events");
var options = await extras.Options(eventsTable, deadline.Token);
var optionReport = CqlSchema.OptionsReport(options);
string Fact(InsightReport report, string name) => report.Facts.FirstOrDefault(f => f.Name == name)?.Value ?? "";
Require(Fact(optionReport, "Compaction") == "TimeWindowCompactionStrategy" && Fact(optionReport, "Default TTL") == "7 days 0 h" && Fact(optionReport, "Tombstones kept for") == "1 h 0 min" &&
    Fact(optionReport, "Caching") == "keys ALL, rows per partition 10" && Fact(optionReport, "Speculative retry").StartsWith("95", StringComparison.Ordinal) &&
    options.Values.Any(o => o is { Name: "bloom_filter_fp_chance", Value: "0.05" }) && options.Values.Any(o => o is { Name: "memtable_flush_period_in_ms", Value: "60000" }) &&
    options.Values.Any(o => o.Name == "comment" && o.Value == "Six-hour windows, kept a week") && options.Replication.Contains("SimpleStrategy") && options.DurableWrites == "Yes" &&
    optionReport.Sections[0].Table.Rows.Cast<DataRow>().First()["Option"] as string == "compaction" &&
    optionReport.Sections[1].Table.Rows.Cast<DataRow>().Any(r => (string)r["Setting"] == "compaction.compaction_window_unit" && (string)r["Value"] == "HOURS") &&
    (!scylla || options.Values.Any(o => o.Source == "ScyllaDB") && Fact(optionReport, "Tablets") == "Off: this keyspace uses vnodes"),
    $"CQL table options were wrong: {string.Join(" / ", optionReport.Facts)} {string.Join(" / ", options.Values)}");
var objects = await extras.Objects(deadline.Token);
var objectReport = CqlSchema.ObjectsReport(objects);
Require(objects.Types.SequenceEqual([new CqlSchema.UserType("address", "street text, city text, zip int")]) &&
    objects.Views.Single() is { Name: "depots_by_manager", Base: "depots", AllColumns: false } view && view.Where.Contains("manager IS NOT", StringComparison.OrdinalIgnoreCase) &&
    (scylla ? objects.Functions.Count == 0 && objects.Aggregates.Count == 0 && objectReport.Sections[2].Note.Contains(CqlSchema.ScyllaFunctions)
        : objects.Functions.Single() is { Name: "capacity_add", Arguments: "total int, value int", Returns: "int", Language: "java", CalledOnNull: true } &&
          objects.Aggregates.Single() is { Name: "total_capacity", Arguments: "int", StateFunction: "capacity_add", StateType: "int", InitialState: "0" }) &&
    objects.DescribeNote.Length == 0 && objects.Describe.Any(d => d.Text.Contains("CREATE MATERIALIZED VIEW", StringComparison.Ordinal)),
    $"CQL schema objects were wrong: {string.Join(" / ", objects.Types)} {string.Join(" / ", objects.Views)} {string.Join(" / ", objects.Functions)} {objects.DescribeNote} {objects.Describe.Count}");
var depots = (await extras.Browse(extraCatalog.Tables.Single(t => t.Name == "depots"), null, deadline.Token)).Rows;
string? Shown(DataRow row, string column) => row.Table.Columns.Contains(column) ? row[column] is string text ? text : "NULL" : null;
var beta = depots.Rows.Cast<DataRow>().Single(r => (string)r["name"] == "beta");
var (betaKey, betaCells) = await extras.CellTimes("depots", c => Shown(beta, c), deadline.Token);
CqlCells.Cell Cell(IReadOnlyList<CqlCells.Cell> cells, string name) => cells.Single(c => c.Column == name);
Require(betaKey == "region = west, name = beta" && Cell(betaCells, "region").Kind == "Partition key" && Cell(betaCells, "manager") is { WriteTime: 1700000100000000, Ttl: > 0 and <= 86400, Value: "Lee" } &&
    Cell(betaCells, "capacity") is { WriteTime: 1700000000000000, Ttl: null } && Cell(betaCells, "address") is { WriteTime: null, Value: "NULL" } &&
    Cell(betaCells, "tags").Note.Contains("collection") && CqlCells.Report("depots", betaKey, betaCells, CqlCells.Now()).Sections[0].Table.Rows.Count == 6,
    $"CQL write times were wrong: {string.Join(" / ", betaCells)}");
var arrival = (await extras.Browse(eventsTable, null, deadline.Token)).Rows.Rows[0];
var (_, eventCells) = await extras.CellTimes("events", c => Shown(arrival, c), deadline.Token);
Require(Cell(eventCells, "kind") is { WriteTime: 1709274600000000, Ttl: > 0 and <= 604800 }, $"CQL write times by date and timestamp keys were wrong: {string.Join(" / ", eventCells)}");
try { await extras.CellTimes("depot_visits", c => c == "name" ? "alpha" : c == "visits" ? "3" : null, deadline.Token); throw new InvalidOperationException("A counter table offered write times."); }
catch (ArgumentException error) when (error.Message.Contains("no columns with a write time", StringComparison.Ordinal)) { }
// Read consistency: one node can answer QUORUM (a majority of one) but not TWO.
extras.ReadConsistency = "QUORUM";
Require((await extras.Query("SELECT name FROM depots WHERE region = 'west'", null, deadline.Token)).Rows.Rows.Count == 2, "A QUORUM read failed on one node.");
extras.ReadConsistency = "TWO";
try { await extras.Query("SELECT name FROM depots WHERE region = 'west'", null, deadline.Token); throw new InvalidOperationException("A read at TWO succeeded on one node."); }
catch (UnavailableException) { }
Require(CqlSearch.Dimensions("vector<float, 768>") == 768 && CqlSearch.Dimensions("list<float>") == 0 && CqlSearch.ScoreFunction("DOT_PRODUCT") == "similarity_dot_product" &&
    CqlSearch.Literal([1, -0.5]) == "[1, -0.5]", "CQL vector helpers were wrong.");
// DBCOWBOY_TEST_EDITS=1: reviewed row edits on cowboy_edits (cql-edits.cql) as cowboy_writer, and refused as the reader.
var editChecks = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_EDITS") == "1" ? ", " + await CqlEditChecks.RunAll(address) : "";
Console.WriteLine($"{session.Engine} keyspace, partition metadata, native paging, TTL, typed values, server status, data model, tracing, search, cluster, hot spots, node health, table options, schema objects, write times, read consistency{editChecks} passed.");
