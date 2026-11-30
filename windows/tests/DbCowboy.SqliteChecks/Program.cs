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
            WITH RECURSIVE seq(id) AS (VALUES(1) UNION ALL SELECT id+1 FROM seq WHERE id < 40)
            INSERT INTO "shipping lanes" (zone, code) SELECT 'zone ' || id, replace(hex(zeroblob(1500 + id * 97)), '00', 'c') FROM seq;
            WITH RECURSIVE seq(id) AS (VALUES(1) UNION ALL SELECT id+1 FROM seq WHERE id < 60)
            INSERT INTO "lane notes" (zone, code, backup_zone) SELECT NULL, NULL, replace(hex(zeroblob(4000 + id * 211)), '00', 'n') FROM seq;
            CREATE TABLE scratch (data BLOB);
            WITH RECURSIVE seq(id) AS (VALUES(1) UNION ALL SELECT id+1 FROM seq WHERE id < 200)
            INSERT INTO scratch SELECT zeroblob(2000) FROM seq;
            DROP TABLE scratch;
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

    // Space: dbstat measures each table and index; the dropped scratch table left free pages behind.
    var measure = sqlite.Space(CancellationToken.None);
    var report = SqliteSpace.Report(measure);
    Require(measure.Measured && measure.FreePages > 50 && measure.PageCount > measure.FreePages &&
        measure.Items.Any(item => item is { Name: "ship\"ments", Kind: "table", Table: "ship\"ments", Pages: > 0 }) &&
        measure.Items.Any(item => item is { Name: "shipment\"sort", Kind: "index", Table: "ship\"ments" }) &&
        measure.Items.Any(item => item.Kind == "internal") &&
        measure.Items.Any(item => item is { Name: "shipping lanes", Pages: >= 40 }) && measure.Items.Any(item => item is { Name: "lane notes", Pages: >= 150 }) &&
        report.Figure!.Marks.Any(mark => mark.Kind == "Rect" && mark.Role == "accent") &&
        report.Figure.Marks.Any(mark => mark.Kind == "Rect" && mark.Key == "ship\"ments") &&
        report.FigureCaption.Contains("VACUUM") && report.Sections[0].Table.Rows.Count == measure.Items.Count &&
        File.ReadAllBytes(fixture).SequenceEqual(beforeCheck),
        $"The SQLite space analyzer was wrong (measured {measure.Measured}): {string.Join(" / ", measure.Items.Select(item => $"{item.Name}:{item.Kind}:{item.Pages}"))}, free {measure.FreePages}");
    // Capabilities: the bundled build's features, the file's settings, and clean quick and foreign-key checks.
    var capable = sqlite.Capabilities(CancellationToken.None);
    var capableReport = SqliteCapabilities.Report(capable, "fixture.db");
    Require(capable.Version.Length > 0 && capable.Options.Contains("ENABLE_FTS5") && capable.Settings["journal_mode"] == "delete" &&
        capable.Settings["encoding"] == "UTF-8" && capable.VirtualTables.Count == 0 && capable.QuickCheck.SequenceEqual(["ok"]) &&
        capable.ForeignKeyProblems.Count == 0 && SqliteCapabilities.Has(capable, SqliteCapabilities.Features[0]) &&
        SqliteCapabilities.Has(capable, SqliteCapabilities.Features[2]) && !SqliteCapabilities.Has(capable, SqliteCapabilities.Features[6]) &&
        capableReport.Figure!.Marks.Count(mark => mark.Kind == "Rect") == SqliteCapabilities.Features.Count &&
        SqliteCapabilities.ModuleOf("CREATE VIRTUAL TABLE docs USING FTS5(body)") == "fts5" &&
        SqliteCapabilities.Readable(capable, "fts5") == "Yes" && SqliteCapabilities.Readable(capable, "vec0").StartsWith("Needs", StringComparison.Ordinal) &&
        File.ReadAllBytes(fixture).SequenceEqual(beforeCheck),
        "SQLite capabilities were read wrongly.");
    // Full-text search: a separate file with an FTS5 table (external content), an FTS4 table and a contentless one.
    var searchFile = Path.Combine(Path.GetTempPath(), $"dbcowboy-fts-{Guid.NewGuid():N}.db");
    try
    {
        using (var seed = new SqliteConnection(new SqliteConnectionStringBuilder { DataSource = searchFile, Pooling = false }.ToString()))
        {
            seed.Open();
            using var command = seed.CreateCommand();
            command.CommandText = """"
                CREATE TABLE notes (id INTEGER PRIMARY KEY, title TEXT, body TEXT);
                INSERT INTO notes (title, body) VALUES
                  ('Harbour delay', 'The parcel shipment waits at the harbour for customs.'),
                  ('Rail freight', 'A shipment of parcels left by rail; the parcel count matched.'),
                  ('Warehouse', 'Nothing to report from the warehouse.'),
                  ('Customs', 'Customs cleared the parcel shipment after a shipment check and a parcel check.');
                CREATE VIRTUAL TABLE "note ""search""" USING fts5(title, body, content='notes', content_rowid='id', tokenize = 'porter unicode61');
                INSERT INTO "note ""search""" (rowid, title, body) SELECT id, title, body FROM notes;
                CREATE VIRTUAL TABLE old_search USING fts4(body);
                CREATE VIRTUAL TABLE bare USING fts5(body, content='');
                """";
            command.ExecuteNonQuery();
        }
        var searchBefore = File.ReadAllBytes(searchFile);
        var searching = new SqliteWorkspace(searchFile);
        var fts = searching.SearchTables(CancellationToken.None);
        var noted = fts.Tables.FirstOrDefault(t => t.Name == "note \"search\"");
        Require(fts.Fts5 && fts.Tables.Count == 3 && noted is { Module: "fts5", Tokenizer: "porter unicode61", Content: "notes", Rows: 4 } &&
            noted.Columns.SequenceEqual(["title", "body"]) && fts.Tables.Any(t => t is { Name: "old_search", Module: "fts4", Tokenizer: "simple", Content: null }) &&
            fts.Tables.Any(t => t is { Name: "bare", Content: "" }),
            $"SQLite full-text tables were read wrongly: {string.Join(" / ", fts.Tables.Select(t => $"{t.Name}:{t.Module}:{t.Tokenizer}:{t.Content}:{t.Rows}"))}");
        // Porter stemming finds "parcels" for "parcel"; the customs note mentions both words most, so it ranks first.
        var found = searching.FullText("note \"search\"", "parcel shipment", 20, CancellationToken.None);
        var searchReport = SqliteSearch.Report(fts, found, "");
        Require(found.Hits.Count == 3 && found.Hits[0].Label == "Customs" && found.Hits.All(h => h.Score < 0) &&
            found.Hits.Zip(found.Hits.Skip(1)).All(p => p.First.Score <= p.Second.Score) && found.Hits.Any(h => h.Label == "Rail freight") &&
            found.Hits[0].Snippet.Contains("[parcel]") && found.Hits[0].Fields.Any(f => f is ("body", var body) && body.StartsWith("Customs cleared", StringComparison.Ordinal)) &&
            searchReport.Sections[0].Title == "Matches" && searchReport.Sections[0].Table.Rows.Count == 3 &&
            searchReport.Figure!.Marks.Count(m => m.Kind == "Rect" && m.Role is "accent" or "teal") == 3 && searchReport.FigureCaption.Contains("bm25"),
            $"SQLite full-text search was wrong: {string.Join(" / ", found.Hits.Select(h => $"{h.Label}:{h.Score}:{h.Snippet}"))}");
        Require(searching.FullText("note \"search\"", "title:warehouse", 20, CancellationToken.None).Hits is [{ Label: "Warehouse" }] &&
            searching.FullText("note \"search\"", "zebra", 20, CancellationToken.None).Hits.Count == 0,
            "SQLite full-text column filters or empty searches were wrong.");
        try
        {
            searching.FullText("note \"search\"", "AND OR (", 20, CancellationToken.None);
            throw new InvalidOperationException("SQLite accepted a malformed full-text search.");
        }
        catch (ArgumentException error) when (error.Message.StartsWith("SQLite couldn't read that search", StringComparison.Ordinal)) { }
        Require(SearchHits.ParseVector("[1, -2.5e-1, 3]").SequenceEqual([1, -0.25, 3]) && SearchHits.ParseVector("0.5 0.25").Length == 2 &&
            SearchHits.VectorText([0.5, -1]) == "[0.5,-1]" && SearchHits.Float32([1.0]).SequenceEqual(new byte[] { 0, 0, 0x80, 0x3F }),
            "Pasted vectors were read wrongly.");
        foreach (var bad in new[] { "", "[1, x]", "[1, NaN]" })
        {
            try { SearchHits.ParseVector(bad); throw new InvalidOperationException($"A malformed vector was accepted: {bad}"); }
            catch (ArgumentException) { }
        }
        Require(File.ReadAllBytes(searchFile).SequenceEqual(searchBefore), "Searching changed the SQLite file.");
    }
    finally
    {
        File.Delete(searchFile);
    }
    // The treemap covers the whole area with tiles in proportion to their values.
    var tiles = Figures.Squarify([new("a", 6, "teal"), new("b", 6, "teal"), new("c", 4, "teal"), new("d", 3, "teal"), new("e", 2, "teal"), new("f", 2, "teal"), new("g", 1, "teal")], 24, 0, 0, 600, 400);
    Require(tiles.Count == 7 && Math.Abs(tiles.Sum(t => t.W * t.H) - 240000) < 1 &&
        tiles.All(t => Math.Abs(t.W * t.H - t.Tile.Value / 24 * 240000) < 1 && t.X >= -0.01 && t.Y >= -0.01 && t.X + t.W <= 600.01 && t.Y + t.H <= 400.01),
        "The squarified treemap did not tile the area in proportion.");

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
