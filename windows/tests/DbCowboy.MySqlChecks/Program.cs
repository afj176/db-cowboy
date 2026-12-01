using System.Data;
using DbCowboy;

static void Require(bool condition, string detail)
{
    if (!condition) throw new InvalidOperationException(detail);
}

var endpoint = MySqlWorkspace.Parse("mariadb://cowboy:p%40ss@db.example.org:3307/inventory");
Require(endpoint.Host == "db.example.org" && endpoint.Port == 3307 && endpoint.Tls && endpoint.User == "cowboy" &&
    endpoint.Password == "p@ss" && endpoint.Database == "inventory", "MySQL URI parsing and verified TLS defaults failed.");
Require(!MySqlWorkspace.Parse("mysql://cowboy@127.0.0.1/inventory").Tls, "The local MySQL fixture did not use its loopback default.");
foreach (var uri in new[] { "mysql://cowboy@remote.example/inventory?tls=disable", "mysql://remote.example/inventory",
    "mysql://cowboy@127.0.0.1/inventory/extra", "postgres://cowboy@localhost/inventory" })
{
    try { MySqlWorkspace.Parse(uri); throw new InvalidOperationException("An invalid MySQL URI was accepted."); }
    catch (ArgumentException) { }
}

foreach (var sql in new[] { "SELECT '; UPDATE'", "SELECT 'it''s text'", "WITH sample AS (SELECT 1) SELECT * FROM sample;",
    "-- a comment\nSELECT 1; # after the query", "SELECT 1 AS `INTO`" })
    MySqlWorkspace.ValidateQuery(sql, "");
foreach (var sql in new[] { "SELECT 1; SELECT 2", "UPDATE shipments SET note='changed'", "SELECT 1 INTO OUTFILE 'disabled'",
    "SELECT * FROM shipments FOR UPDATE", "WITH sample AS (SELECT 1) DELETE FROM shipments", "SELECT 1 /*! INTO @a */",
    "SELECT 1 /*M! INTO @a */", "SELECT /*+ SET_VAR(max_execution_time=1000) */ 1", "SELECT GET_LOCK('disabled', 1)", "SELECT @var := 1",
    "SELECT 1 --not-a-comment; DELETE FROM shipments", "SELECT -(1" })
{
    try { MySqlWorkspace.ValidateQuery(sql, ""); throw new InvalidOperationException($"Unsafe MySQL statement accepted: {sql}"); }
    catch (ArgumentException) { }
}
MySqlWorkspace.ValidateQuery("SELECT 'a\\b'", "NO_BACKSLASH_ESCAPES");

var fixture = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_MYSQL_URI");
// Saved connections: the address keeps everything but the password, and the password goes back in unchanged.
foreach (var (full, saved, secret) in new[]
{
    ("mysql://cowboy:p%40ss%3Aw%2Frd@db.example.org:3307/inventory?tls=verify-full", "mysql://cowboy@db.example.org:3307/inventory?tls=verify-full", "p@ss:w/rd"),
    ("mariadb://cowboy@127.0.0.1/inventory", "mariadb://cowboy@127.0.0.1/inventory", "")
})
{
    var (address, password) = MySqlWorkspace.SplitPassword(full);
    Require(address == saved && password == secret && MySqlWorkspace.Parse(address).Password == "" &&
        MySqlWorkspace.Parse(EngineAddress.WithPassword(address, password)) == MySqlWorkspace.Parse(full),
        $"A saved MySQL address must drop only the password: {address}");
}

if (fixture is null)
{
    Require(args.Contains("--parser-only"), "Set DBCOWBOY_TEST_MYSQL_URI or pass --parser-only.");
    Console.WriteLine("MySQL and MariaDB endpoint and read-only query checks passed.");
    return;
}
using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(45));
var session = new MySqlWorkspace(fixture);
var overview = await session.Discover(deadline.Token);
bool checkHistory = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_MARIADB_HISTORY") == "1";
var expected = fixture.StartsWith("mariadb:", StringComparison.Ordinal) ? "MariaDB" : "MySQL";
Require(overview.Engine == expected && overview.Relations.Count == (checkHistory ? 6 : 4),
    "MySQL or MariaDB engine detection and schema browsing failed.");
var shipments = overview.Relations.Single(relation => relation.Name == "shipments");
var notes = overview.Relations.Single(relation => relation.Name == "lane`notes");
var indexes = (await session.Indexes(shipments, deadline.Token)).Table.Rows.Cast<DataRow>().ToArray();
var prefix = indexes.Where(row => (string)row["Key_name"] == "shipment_prefix").OrderBy(row => (string)row["Seq_in_index"]).ToArray();
Require(prefix.Length == 2 && (string)prefix[0]["Column_name"] == "note" && (string)prefix[0]["Sub_part"] == "12" &&
    (string)prefix[1]["Column_name"] == "id", "Index term order or prefix length was lost.");
Require(expected == "MariaDB" ? (string)prefix[0]["Ignored"] == "YES" :
    indexes.Any(row => (string)row["Key_name"] == "shipment_lower" && (string)row["Visible"] == "NO" &&
        row["Expression"] is string expression && expression.Contains("lower", StringComparison.OrdinalIgnoreCase)),
    "Engine-specific index visibility or expression was lost.");
var keyMappings = (await session.ForeignKeys(notes, deadline.Token)).Table.Rows.Cast<DataRow>()
    .Select(row => string.Join(":", row.ItemArray)).ToArray();
Require(keyMappings.SequenceEqual(["lane_lookup:1:zone:cowboy_fixture:lanes:zone:CASCADE:RESTRICT",
    "lane_lookup:2:code:cowboy_fixture:lanes:code:CASCADE:RESTRICT"]), "Foreign-key metadata lost table scope, key order, or referential actions.");
Require(!shipments.HasVersionHistory, "A regular table was marked as system-versioned.");
if (checkHistory)
{
    var explicitTable = overview.Relations.Single(relation => relation.Name == "temporal`orders");
    var implicitTable = overview.Relations.Single(relation => relation.Name == "temporal_implicit");
    Require(explicitTable.HasVersionHistory && implicitTable.HasVersionHistory, "MariaDB versioned table discovery failed.");
    var snapshot = await session.VersionHistory(explicitTable, deadline.Token);
    var history = snapshot.Preview;
    var implicitHistory = (await session.VersionHistory(implicitTable, deadline.Token)).Preview;
    Require(history.Table.Columns.Cast<DataColumn>().Select(column => column.ColumnName)
            .SequenceEqual(["id", "note", "payload", "optional_note", "row_number_in_preview", "Valid from", "Valid until"]) &&
        history.Table.Rows.Count == 3 && (string)history.Table.Rows[0][1] == "After update" &&
        history.Table.Rows.Cast<DataRow>().Select(row => (string)row[1]).ToHashSet()
            .SetEquals(["After update", "Before update", "Deleted row"]) &&
        implicitHistory.Table.Rows.Count == 2 && (string)implicitHistory.Table.Rows[0][1] == "Current value" &&
        (string)implicitHistory.Table.Rows[1][1] == "Initial value", "MariaDB lost versions, period columns or history order.");
    var pair = snapshot.Pairs.Single();
    var changes = snapshot.Difference(pair).Rows;
    Require((string)history.Table.Rows[pair.Older][1] == "Before update" && changes.Count == 3 &&
        (string)changes[0][1] == "Before update" && (string)changes[0][2] == "After update" &&
        (string)changes[1][3] == "Changed beyond this preview" && changes[2].IsNull(1) &&
        (string)changes[2][2] == "NULL", "MariaDB comparison lost the row identity, a long-value change, or SQL NULL.");
    var currentRows = await session.Browse(explicitTable, 0, deadline.Token);
    Require(currentRows.Table.Rows.Count == 1 && (string)currentRows.Table.Rows[0][1] == "After update",
        "The current rows view included historical versions.");
    if (Environment.GetEnvironmentVariable("DBCOWBOY_TEST_MARIADB_HISTORY_LIMITED_URI") is { } limitedURI)
    {
        var limited = new MySqlWorkspace(limitedURI);
        var table = (await limited.Discover(deadline.Token)).Relations.Single(relation => relation.Name == "limited_history");
        try
        {
            await limited.VersionHistory(table, deadline.Token);
            throw new InvalidOperationException("Ordinary columns were exposed as validity periods.");
        }
        catch (InvalidOperationException error) when (error.Message.Contains("cannot verify the system-period columns")) { }
    }
}
var columns = await session.Structure(shipments, deadline.Token);
Require(columns.Table.Rows.Cast<DataRow>().Any(row => (string)row["Column"] == "note_copy" &&
    ((string)row["Extra"]).Contains("GENERATED", StringComparison.OrdinalIgnoreCase)), "Generated column metadata was lost.");
var first = await session.Browse(shipments, 0, deadline.Token);
var second = await session.Browse(shipments, 1, deadline.Token);
Require(first.More && first.Table.Rows.Count == 100 && first.Table.Rows[0].IsNull(1) &&
    (string)first.Table.Rows[0][2] == "X'FF0009' · 3 bytes" && !second.More && second.Table.Rows.Count == 21 &&
    (string)second.Table.Rows[0][0] == "101", "MySQL or MariaDB pagination and typed previews failed.");
var result = await session.Query("WITH sample AS (SELECT id,note FROM outbound WHERE id=2) SELECT id AS value,note AS value FROM sample", false, deadline.Token);
Require(result.Table.Columns.Contains("value (2)") && (string)result.Table.Rows[0][1] == "Shipment 2",
    "MySQL or MariaDB read-only SQL and duplicate aliases failed.");
var plan = await session.Query("SELECT * FROM shipments WHERE id=9", true, deadline.Token);
Require(plan.Table.Rows.Count == 1 && ((string)plan.Table.Rows[0][0]).Contains("query_block", StringComparison.Ordinal),
    "MySQL or MariaDB query plan preview failed.");
// The drawn plan: a primary-key read is a lookup; a filter on an unindexed column scans the whole table.
var lookupSteps = PlanSteps.MySql((string)plan.Table.Rows[0][0]);
var scanPlan = await session.Query("SELECT id FROM shipments WHERE note_copy = 'Shipment 2 copy'", true, deadline.Token);
var scanSteps = PlanSteps.MySql((string)scanPlan.Table.Rows[0][0]);
Require(lookupSteps.Count > 0 && lookupSteps[0].Label.StartsWith("Query block", StringComparison.Ordinal) &&
    !lookupSteps.Any(step => step.FullScan) &&
    scanSteps.Any(step => step is { FullScan: true, Label: "Full table scan" } && step.Detail.StartsWith("shipments", StringComparison.Ordinal)),
    $"The MySQL or MariaDB plan steps were wrong: {string.Join(" / ", lookupSteps.Concat(scanSteps).Select(step => $"{step.Depth}:{step.Label}:{step.Detail}"))}");
// Recorded plans of both servers' shapes: a filesort around a scan, and a two-table join.
var sorted = PlanSteps.MySql("""{"query_block":{"select_id":1,"cost_info":{"query_cost":"5.55"},"ordering_operation":{"using_filesort":true,"table":{"table_name":"shipments","access_type":"ALL","rows_examined_per_scan":53,"cost_info":{"prefix_cost":"5.55"},"attached_condition":"(`shipments`.`state` = 'x')"}}}}""");
var joined = PlanSteps.MySql("""{"query_block":{"select_id":1,"nested_loop":[{"table":{"table_name":"a","access_type":"ALL","rows":12}},{"table":{"table_name":"b","access_type":"eq_ref","key":"PRIMARY","rows":1}}]}}""");
Require(sorted is [{ Label: "Query block 1", Cost: 5.55 }, { Label: "Sort", Depth: 1 }, { Label: "Full table scan", Depth: 2, Rows: 53, FullScan: true } scan] &&
    scan.Note.StartsWith("Filter:", StringComparison.Ordinal) &&
    joined is [_, { Label: "Nested loop join", Depth: 1 }, { Label: "Full table scan", Detail: "a", Rows: 12 }, { Label: "Index lookup", Detail: "b · key PRIMARY", Depth: 2 }] &&
    PlanSteps.Summary(joined).First() == "Full scans: a.",
    "Recorded MySQL and MariaDB plans were not read as steps.");
async Task ExpectDigestError(string expectedError)
{
    try { await session.StatementDigests(deadline.Token); }
    catch (InvalidOperationException error) when (error.Message.Contains(expectedError)) { return; }
    throw new InvalidOperationException("An unavailable Performance Schema returned statement digests.");
}
if (Environment.GetEnvironmentVariable("DBCOWBOY_TEST_MYSQL_DIGEST_URI") is { } digestURI)
{
    var digests = await new MySqlWorkspace(digestURI).StatementDigests(deadline.Token);
    var rows = digests.Table.Rows.Cast<DataRow>().ToArray();
    Require(digests.Table.Columns.Cast<DataColumn>().Select(column => column.ColumnName).SequenceEqual(
            ["Normalized statement", "Calls", "Total ms", "Average ms", "Rows examined", "Errors", "Last seen"]) &&
        rows.Any(row => row[0] is string sql && sql.Contains("shipments") && sql.Contains("note") &&
            sql.Contains('?') && !sql.Contains("42") && ulong.Parse((string)row[1]) > 0) &&
        rows.All(row => !((string)row[0]).Contains("outside_digest_probe")),
        "Statement digests lost normalization, timing metadata, or schema isolation.");
    await ExpectDigestError("cannot read statement digests");
    // Health with statement and index statistics: the digest reader may read them, though not InnoDB status.
    var healthy = await new MySqlWorkspace(digestURI).Health(deadline.Token);
    var report = MySqlHealth.Report(healthy);
    Require(healthy.PerformanceSchema && healthy.Digests is { Count: > 0 } found && found.Any(d => d.Text.Contains("shipments")) &&
        found.All(d => !d.Text.Contains("outside_digest_probe")) && healthy.Unused is not null && healthy.TableIo is not null &&
        healthy.LockWaits is not null && healthy.InnoDbNote.Contains("PROCESS") && report.Figure is not null &&
        report.Sections.Single(section => section.Title == "Top statements").Table.Rows.Count == found.Count,
        $"MySQL health with statement statistics failed: {healthy.DigestNote} {healthy.UnusedNote} {healthy.TableIoNote} {healthy.LockNote}");
}
else if (Environment.GetEnvironmentVariable("DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED") == "1")
    await ExpectDigestError("Performance Schema is disabled");
// Health: redundant indexes come from information_schema, so every account sees them; statement statistics need
// performance_schema (off on MariaDB by default) and a grant this account lacks.
var health = await session.Health(deadline.Token);
var redundant = MySqlHealth.Redundant(health.Indexes ?? []);
Require(redundant.Any(item => item is { Table: "lanes", Redundant: "lanes_zone" } && item.Covering.StartsWith("PRIMARY", StringComparison.Ordinal)) &&
    health.Digests is null && health.DigestNote.Length > 0 && health.Status.ContainsKey("Select_scan") &&
    (Environment.GetEnvironmentVariable("DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED") == "1"
        ? !health.PerformanceSchema && health.DigestNote.Contains("performance_schema is off")
        : health.PerformanceSchema && health.DigestNote.Contains("can't read")) &&
    MySqlHealth.Report(health).Sections.Count == 7,
    $"MySQL health notes or redundant indexes were wrong: {health.DigestNote} / {health.IndexNote} / {string.Join(", ", redundant)}");
// Redundant indexes: a leading prefix is covered; uniqueness is kept; of two identical indexes the later name goes.
MySqlHealth.IndexColumn Column(string index, bool unique, int position, string column) => new("s", "t", index, unique, position, column, 0, "BTREE");
var rules = MySqlHealth.Redundant([Column("PRIMARY", true, 1, "a"), Column("PRIMARY", true, 2, "b"), Column("by_a", false, 1, "a"),
    Column("unique_a", true, 1, "a"), Column("by_b", false, 1, "b"), Column("copy_b", false, 1, "b"), Column("by_ba", false, 1, "b"), Column("by_ba", false, 2, "a")]);
Require(rules.Select(item => item.Redundant + ">" + item.Covering).OrderBy(item => item, StringComparer.Ordinal).SequenceEqual(
        ["by_a>PRIMARY (a, b)", "by_b>by_ba (b, a)", "copy_b>by_ba (b, a)"]),
    $"Redundant index rules were wrong: {string.Join(" / ", rules)}");
var innodbStatus = string.Join('\n', "x", "------------------------", "LATEST DETECTED DEADLOCK", "------------------------",
    "2026-11-30 10:00:00 0x1", "*** (1) TRANSACTION:", "------------", "TRANSACTIONS", "");
Require(MySqlHealth.LatestDeadlock(innodbStatus) == "2026-11-30 10:00:00 0x1" + '\n' + "*** (1) TRANSACTION:" &&
    MySqlHealth.LatestDeadlock("no deadlock here") == "", "The latest deadlock was not cut from InnoDB status.");
// Plugins: every server lists InnoDB and an active authentication plugin; MariaDB also lists plugins it could install,
// and MySQL components need a grant this account lacks.
var plugins = await session.Plugins(deadline.Token);
var pluginReport = MySqlPlugins.Report(plugins);
var mariaDb = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_MYSQL_DIGEST_DISABLED") == "1";
Require(plugins.MariaDb == mariaDb && plugins.ListsAvailable == mariaDb &&
    plugins.Plugins.Any(p => p is { Name: "InnoDB", Type: "STORAGE ENGINE", Status: "ACTIVE" }) &&
    plugins.Plugins.Any(p => p is { Type: "AUTHENTICATION", Status: "ACTIVE" }) &&
    (!mariaDb || plugins.Plugins.Any(p => p.Status == "NOT INSTALLED" && p.Library.Length > 0)) &&
    plugins.Engines!.Rows.Cast<DataRow>().Any(row => (string)row["Engine"] == "InnoDB" && (string)row["Support"] == "DEFAULT") &&
    (mariaDb || (plugins.Components is null && plugins.ComponentNote.Contains("mysql.component"))) &&
    pluginReport.Figure is not null && pluginReport.Sections[0].Table.Rows.Count == plugins.Plugins.Count(p => p.Status != "NOT INSTALLED") &&
    pluginReport.Sections.Any(section => section.Title == "Available") == mariaDb,
    $"MySQL or MariaDB plugins were read wrongly: {plugins.Plugins.Count} plugins, {plugins.ComponentNote}");
// Server status: the version and connections, and at least this account's own running statement.
var serverStatus = await session.ServerStatus(deadline.Token);
Require(serverStatus.Facts.Any(fact => fact.Name == "Version" && fact.Value.Length > 0) &&
    serverStatus.Facts.Any(fact => fact.Name == "Connections") &&
    serverStatus.Activity.Columns.Contains("Statement") && serverStatus.Activity.Rows.Count >= 1,
    "MySQL or MariaDB server status or activity failed.");
// Search: the cowboy_search database (mysql-search.sql) has a FULLTEXT index; MariaDB 11.7+ also has vector tables
// (mariadb-vectors.sql), and anything older says what vectors need.
using (var searchDeadline = new CancellationTokenSource(TimeSpan.FromSeconds(30)))
{
    var searchSession = new MySqlWorkspace(fixture.Replace("/cowboy_fixture", "/cowboy_search", StringComparison.Ordinal));
    var targets = await searchSession.SearchTargets(searchDeadline.Token);
    var noteIndex = targets.FullTexts.SingleOrDefault();
    Require(noteIndex is { Table: "notes", Index: "notes_text" } && noteIndex.Columns.SequenceEqual(["title", "body"]) && targets.Keys["notes"].SequenceEqual(["id"]),
        $"{expected} FULLTEXT indexes were read wrongly: {string.Join(" / ", targets.FullTexts.Select(f => $"{f.Table}.{f.Index}"))}");
    var words = await searchSession.SearchFullText(noteIndex!, targets.Keys["notes"], "parcel shipment", 10, searchDeadline.Token);
    var must = await searchSession.SearchFullText(noteIndex!, targets.Keys["notes"], "+customs -harbour", 10, searchDeadline.Token);
    Require(words is { Kind: "Text", Measure: "relevance" } && words.Hits.Count == 3 && words.Hits[0].Label == "4" && words.Hits.All(h => h.Score > 0) &&
        words.Hits.Zip(words.Hits.Skip(1)).All(p => p.First.Score >= p.Second.Score) && words.Hits[0].Fields.Any(f => f is ("title", "Customs")) &&
        must.Hits is [{ Label: "4" }] && MySqlSearch.Mode("+a -b") == "IN BOOLEAN MODE" && MySqlSearch.Mode("plain words") == "IN NATURAL LANGUAGE MODE",
        $"{expected} full-text search was wrong: {string.Join(", ", words.Hits.Select(h => $"{h.Label}={h.Score}"))} / {string.Join(", ", must.Hits.Select(h => h.Label))}");
    if (targets.VectorNote.Length == 0)
    {
        Require(targets.Vectors.Count == 2 && targets.Vectors[0] is { Table: "cargo", Column: "embedding", Dimensions: 3, Index: "cargo_embedding", Distance: "cosine" } &&
            targets.Vectors[1] is { Table: "loose", Dimensions: 2, Index: "" },
            $"{expected} vector columns were read wrongly: {string.Join(" / ", targets.Vectors.Select(v => $"{v.Table}.{v.Column}:{v.Dimensions}:{v.Index}:{v.Distance}"))}");
        var near = await searchSession.SearchVector(targets, targets.Vectors[0], "[0, 1, 0]", 3, searchDeadline.Token);
        var loose = await searchSession.SearchVector(targets, targets.Vectors[1], "[1, 0.1]", 5, searchDeadline.Token);
        var report = MySqlSearch.Report(targets, near, "");
        Require(near is { Kind: "Vector", Measure: "cosine distance", LowerIsCloser: true } && near.Hits.Select(h => h.Label).SequenceEqual(["east", "northeast", "north"]) &&
            Math.Abs(near.Hits[0].Score) < 1e-6 && near.Hits.All(h => h.Fields.Any(f => f.Name == "title") && !h.Fields.Any(f => f.Name == "embedding")) &&
            loose.Hits.Select(h => h.Label).SequenceEqual(["1", "2"]) && report.Sections[0].Table.Rows.Count == 3 && report.Sections[2].Table.Rows.Count == 2,
            $"{expected} vector search was wrong: {string.Join(", ", near.Hits.Select(h => $"{h.Label}={h.Score}"))} / {string.Join(", ", loose.Hits.Select(h => h.Label))}");
        try { await searchSession.SearchVector(targets, targets.Vectors[0], "[1, 0]", 3, searchDeadline.Token); throw new InvalidOperationException("A 2-number vector searched a 3-dimensional column."); }
        catch (ArgumentException error) when (error.Message.Contains("3 numbers")) { }
    }
    else Require(targets.Vectors.Count == 0 && targets.VectorNote.Contains(expected == "MariaDB" ? "MariaDB 11.7" : "MySQL"),
        $"{expected} without vectors was reported wrongly: {targets.VectorNote}");
    Require(MySqlSearch.Dimensions("vector(768)") == 768 && MySqlSearch.IndexDistance("  VECTOR KEY `v` (`e`) `DISTANCE`='cosine'", "v") == "cosine" &&
        MySqlSearch.IndexDistance("  VECTOR KEY `v` (`e`) `M`=8", "v") == "euclidean" && MySqlSearch.VectorSupport("11.8.2-MariaDB", true) == "" &&
        MySqlSearch.VectorSupport("11.4.5-MariaDB", true).Contains("11.7") && MySqlSearch.VectorSupport("9.1.0", false).Contains("HeatWave"),
        "MySQL vector metadata was read wrongly.");
}
Console.WriteLine($"{expected} schema browsing, paging, generated columns, read-only SQL, query plans, server status, health, plugins and search passed.");
