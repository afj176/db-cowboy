using System.Data;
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
    (session.Engine != "Cassandra" || serverStatus.Activity.Rows.Count >= 1),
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
Require(CqlSearch.Dimensions("vector<float, 768>") == 768 && CqlSearch.Dimensions("list<float>") == 0 && CqlSearch.ScoreFunction("DOT_PRODUCT") == "similarity_dot_product" &&
    CqlSearch.Literal([1, -0.5]) == "[1, -0.5]", "CQL vector helpers were wrong.");
Console.WriteLine($"{session.Engine} keyspace, partition metadata, native paging, TTL, typed values, server status, data model, tracing and search passed.");
