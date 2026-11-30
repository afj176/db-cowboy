using System.Data;
using System.Runtime.InteropServices;
using DbCowboy;
using Microsoft.Data.Sqlite;

static void Require(bool condition, string detail)
{
    if (!condition) throw new InvalidOperationException(detail);
}

[DllImport("kernel32.dll", EntryPoint = "CreateHardLinkW", CharSet = CharSet.Unicode, SetLastError = true)]
[return: MarshalAs(UnmanagedType.Bool)]
static extern bool CreateHardLink(string newName, string existingName, nint securityAttributes);

var fixture = Path.Combine(Path.GetTempPath(), $"dbcowboy-sqlite-{Guid.NewGuid():N}.db");
var alias = fixture + ".alias.csv";
var startupDirectory = args is ["--startup-fixtures", var path] && Path.IsPathFullyQualified(path) ? path : null;
if (args.Length != 0 && startupDirectory is null)
    throw new ArgumentException("Use --startup-fixtures with an existing absolute directory.");
try
{
    using (var seed = new SqliteConnection(new SqliteConnectionStringBuilder { DataSource = fixture, Pooling = false }.ToString()))
    {
        seed.Open();
        using var command = seed.CreateCommand();
        command.CommandText = """
            CREATE TABLE "ship""ments" (id INTEGER PRIMARY KEY, note TEXT, packet BLOB, copy TEXT GENERATED ALWAYS AS (note || ' copy') STORED);
            CREATE VIEW outbound AS SELECT id, note FROM "ship""ments";
            CREATE UNIQUE INDEX "shipment""sort" ON "ship""ments" (lower(note) COLLATE NOCASE DESC, id) WHERE note IS NOT NULL;
            CREATE TABLE "shipping lanes" (zone TEXT, code TEXT, PRIMARY KEY (zone, code)) WITHOUT ROWID;
            CREATE TABLE "lane notes" (
                zone TEXT, code TEXT, backup_zone TEXT, backup_code TEXT,
                FOREIGN KEY (zone, code) REFERENCES "shipping lanes" (zone, code) ON UPDATE CASCADE ON DELETE RESTRICT,
                FOREIGN KEY (backup_zone, backup_code) REFERENCES "shipping lanes" ON DELETE SET NULL
            );
            WITH RECURSIVE seq(id) AS (VALUES(1) UNION ALL SELECT id+1 FROM seq WHERE id < 121)
            INSERT INTO "ship""ments" (id, note, packet)
              SELECT id, CASE WHEN id = 1 THEN NULL ELSE 'Shipment ' || id END, X'FF0009' FROM seq;
            """;
        command.ExecuteNonQuery();
    }

    var sqlite = new SqliteWorkspace(fixture);
    Require(CreateHardLink(alias, fixture, 0), $"Cannot create fixture hard link. Win32 error {Marshal.GetLastWin32Error()}.");
    Require(sqlite.ProtectsExportDestination(fixture) && sqlite.ProtectsExportDestination(alias) &&
        sqlite.ProtectsExportDestination(fixture + "-wal") && !sqlite.ProtectsExportDestination(fixture + ".csv"),
        "SQLite export destination protection rejected the wrong file.");
    var overview = sqlite.Discover(CancellationToken.None);
    Require(overview.FileBytes > 0 && overview.JournalMode == "delete" && overview.Relations.Count == 4,
        "SQLite file facts or schema discovery failed.");
    var beforeCheck = File.ReadAllBytes(fixture);
    var healthy = sqlite.CheckIntegrity(CancellationToken.None);
    Require(!healthy.MoreRows && healthy.Table.Rows.Count == 1 && (string)healthy.Table.Rows[0][0] == "ok" &&
        File.ReadAllBytes(fixture).SequenceEqual(beforeCheck), "SQLite did not report a healthy file without changing it.");
    var table = overview.Relations.Single(relation => relation.Name == "ship\"ments");
    var structure = sqlite.Structure(table, CancellationToken.None);
    Require(structure.Rows.Cast<DataRow>().Any(row => (string)row["Storage"] == "Stored generated"), "SQLite generated column metadata failed.");
    var indexes = sqlite.Indexes(table, CancellationToken.None);
    Require(!indexes.MoreRows && indexes.Table.Rows.Count == 2 && indexes.Table.Rows[0].ItemArray.SequenceEqual(
        new object[] { "shipment\"sort", "1", "(expression)", "DESC", "NOCASE", "Yes", "Explicit", "Yes" }) &&
        (string)indexes.Table.Rows[1]["Column or expression"] == "id", "SQLite index terms, partial flag, or collation failed.");
    var lanes = overview.Relations.Single(relation => relation.Name == "shipping lanes");
    var primary = sqlite.Indexes(lanes, CancellationToken.None).Table;
    Require(primary.Rows.Count == 2 && primary.Rows.Cast<DataRow>().All(row => (string)row["Origin"] == "Primary key"),
        "SQLite WITHOUT ROWID primary key metadata failed.");
    var notes = overview.Relations.Single(relation => relation.Name == "lane notes");
    var keys = sqlite.ForeignKeys(notes, CancellationToken.None).Table.Rows.Cast<DataRow>().ToArray();
    Require(keys.Length == 4 && keys.Where(row => (string)row["On delete"] == "RESTRICT")
        .Select(row => $"{row["Position"]}:{row["Column"]}:{row["Target column"]}:{row["On update"]}")
        .SequenceEqual(["1:zone:zone:CASCADE", "2:code:code:CASCADE"]) &&
        keys.Where(row => (string)row["On delete"] == "SET NULL").All(row => (string)row["Target column"] == "(parent primary key)") &&
        File.ReadAllBytes(fixture).SequenceEqual(beforeCheck), "SQLite foreign-key metadata lost mappings or changed the file.");
    var first = sqlite.Browse(table, 0, CancellationToken.None);
    var second = sqlite.Browse(table, 1, CancellationToken.None);
    Require(first.MoreRows && first.Table.Rows.Count == 100 && !second.MoreRows && second.Table.Rows.Count == 21 &&
        (string)second.Table.Rows[0][0] == "101" && first.Table.Rows[0].IsNull("note") &&
        (string)first.Table.Rows[0]["packet"] == "X'FF0009' · 3 bytes", "SQLite paging, primary key order or value handling failed.");
    var query = sqlite.Query("SELECT id AS value, note AS value FROM outbound WHERE id = 2; -- one statement", false, CancellationToken.None);
    Require(query.Table.Columns.Contains("value (2)") && (string)query.Table.Rows[0][1] == "Shipment 2", "SQLite SELECT or duplicate aliases failed.");
    Require(sqlite.Query("SELECT * FROM outbound WHERE id = 9", true, CancellationToken.None).Table.Rows.Count == 1, "SQLite query plan failed.");
    // The drawn plan: a rowid read is a lookup; a filter on an unindexed column scans the table.
    var lookupSteps = PlanSteps.Sqlite(sqlite.Query("SELECT * FROM outbound WHERE id = 9", true, CancellationToken.None).Table);
    var scanSteps = PlanSteps.Sqlite(sqlite.Query("SELECT id FROM \"ship\"\"ments\" WHERE packet IS NULL ORDER BY copy", true, CancellationToken.None).Table);
    Require(lookupSteps is [{ Label: "Index lookup", FullScan: false }] &&
        scanSteps.Any(step => step is { Label: "Full table scan", FullScan: true }) &&
        scanSteps.Any(step => step.Label == "Sort with a temporary b-tree"),
        $"The SQLite plan steps were wrong: {string.Join(" / ", lookupSteps.Concat(scanSteps).Select(step => $"{step.Depth}:{step.Label}:{step.Detail}"))}");

    foreach (var sql in new[] { "DELETE FROM \"ship\"\"ments\"", "PRAGMA query_only=OFF", "PRAGMA main.integrity_check", "ATTACH ':memory:' AS other",
        "SELECT load_extension('omitted')", "CREATE TEMP TABLE disabled(id)", "SELECT 1; SELECT 2" })
    {
        try
        {
            sqlite.Query(sql, false, CancellationToken.None);
            throw new InvalidOperationException($"SQLite accepted an unsupported statement: {sql}");
        }
        catch (ArgumentException) { }
        catch (SqliteException ex) when (ex.SqliteErrorCode == 23) { }
    }
    using var cancellation = new CancellationTokenSource(TimeSpan.FromMilliseconds(50));
    try
    {
        sqlite.Query("WITH RECURSIVE t(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM t) SELECT max(x) FROM t", false, cancellation.Token);
        throw new InvalidOperationException("A canceled SQLite statement ran to completion.");
    }
    catch (OperationCanceledException) { }
    if (startupDirectory is not null) File.Copy(fixture, Path.Combine(startupDirectory, "shipments.db"));
    using (var seed = new SqliteConnection(new SqliteConnectionStringBuilder { DataSource = fixture, Pooling = false }.ToString()))
    {
        seed.Open();
        using var command = seed.CreateCommand();
        command.CommandText = """
            DROP INDEX "shipment""sort";
            UPDATE "ship""ments" SET note=NULL;
            PRAGMA writable_schema=ON;
            UPDATE sqlite_schema SET sql=replace(sql, 'note TEXT,', 'note TEXT NOT NULL,') WHERE name='ship"ments';
            PRAGMA writable_schema=OFF;
            """;
        command.ExecuteNonQuery();
    }
    var faultyBefore = File.ReadAllBytes(fixture);
    var faulty = sqlite.CheckIntegrity(CancellationToken.None);
    var diagnostics = faulty.Table.Rows.Cast<DataRow>().Select(row => (string)row[0]).ToArray();
    var bytesUnchanged = File.ReadAllBytes(fixture).SequenceEqual(faultyBefore);
    Require(faulty.MoreRows && faulty.Table.Rows.Count == 20 &&
        diagnostics.All(row => row.Contains("NULL value in ")) && bytesUnchanged,
        $"Unexpected SQLite integrity result. Rows {diagnostics.Length}, limited {faulty.MoreRows}, unchanged {bytesUnchanged}, first {diagnostics.FirstOrDefault()}.");
    if (startupDirectory is not null) File.Copy(fixture, Path.Combine(startupDirectory, "faulty.db"));
    File.Delete(fixture);
    File.Copy(alias, fixture);
    try
    {
        sqlite.Discover(CancellationToken.None);
        throw new Exception("The SQLite workspace followed a replacement file without reopening.");
    }
    catch (InvalidOperationException error) when (error.Message.Contains("Reopen it to continue.")) { }
    Require(sqlite.ProtectsExportDestination(alias) && sqlite.ProtectsExportDestination(fixture),
        "Replacing the open path removed export protection for the original file.");
    var replacement = new SqliteWorkspace(fixture);
    Require(replacement.Discover(CancellationToken.None).Relations.Count == 4 && !replacement.ProtectsExportDestination(alias),
        "An explicit reopen did not adopt the replacement file.");
    Console.WriteLine("SQLite file discovery, metadata, typed previews, paging, query plans and read-only checks passed.");
}
finally
{
    File.Delete(alias);
    File.Delete(fixture);
}
