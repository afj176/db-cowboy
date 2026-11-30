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
Console.WriteLine($"{session.Engine} keyspace, partition metadata, native paging, TTL, typed values and server status passed.");
