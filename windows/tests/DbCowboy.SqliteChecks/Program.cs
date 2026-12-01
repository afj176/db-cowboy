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
    // JSON columns, R*Tree, table traits, triggers and views: a separate file with one of each, analysed.
    var extrasFile = Path.Combine(Path.GetTempPath(), $"dbcowboy-extras-{Guid.NewGuid():N}.db");
    try
    {
        bool rtreeBuilt;
        using (var seed = new SqliteConnection(new SqliteConnectionStringBuilder { DataSource = extrasFile, Pooling = false }.ToString()))
        {
            seed.Open();
            using var command = seed.CreateCommand();
            command.CommandText = """
                CREATE TABLE orders (id INTEGER PRIMARY KEY AUTOINCREMENT, customer TEXT NOT NULL, payload TEXT, total REAL,
                  total_cents INTEGER GENERATED ALWAYS AS (CAST(total * 100 AS INTEGER)) VIRTUAL,
                  label TEXT GENERATED ALWAYS AS (upper(customer)) STORED);
                INSERT INTO orders (customer, payload, total) VALUES
                  ('ada', '{"items":[{"sku":"A-1","qty":2},{"sku":"B-7","qty":1}],"ship":{"city":"Leeds","express":true},"note":null}', 12.5),
                  ('bo', '{"items":[],"ship":{"city":"York","express":false}}', 3),
                  ('cy', '[1,2,3]', 7),
                  ('di', NULL, 1);
                CREATE TABLE plain (id INTEGER PRIMARY KEY, word TEXT, number TEXT);
                INSERT INTO plain (word, number) VALUES ('hello', '5'), ('x', '6'), ('y', '7');
                CREATE TABLE readings (sensor TEXT, at INTEGER, value REAL, PRIMARY KEY (sensor, at)) STRICT, WITHOUT ROWID;
                INSERT INTO readings VALUES ('s1', 1, 0.5), ('s1', 2, 0.7), ('s2', 1, 0.1);
                CREATE TABLE "kind""s" (k TEXT) STRICT;
                CREATE INDEX orders_customer ON orders (customer);
                CREATE INDEX orders_total ON orders (total, customer);
                CREATE VIEW big_orders AS SELECT id, customer FROM orders WHERE total > 5;
                CREATE VIEW big_names AS SELECT b.customer, p.word FROM big_orders b JOIN plain p ON p.id = b.id;
                CREATE TRIGGER orders_audit AFTER INSERT ON orders FOR EACH ROW WHEN NEW.total > 100 BEGIN INSERT INTO plain (word) VALUES (NEW.customer); END;
                CREATE TRIGGER "keep readings" BEFORE DELETE ON readings BEGIN SELECT RAISE(ABORT, 'readings are kept'); END;
                CREATE TRIGGER big_orders_insert INSTEAD OF INSERT ON big_orders BEGIN
                  INSERT INTO orders (customer, total) VALUES (NEW.customer, 10);
                  UPDATE plain SET word = CASE WHEN id = 1 THEN 'x' ELSE word END WHERE id = 1;
                END;
                CREATE TRIGGER orders_touch AFTER UPDATE OF total, customer ON orders BEGIN UPDATE "plain" SET number = '0' WHERE id = NEW.id; END;
                ANALYZE;
                CREATE INDEX plain_word ON plain (word);
                """;
            command.ExecuteNonQuery();
            try
            {
                command.CommandText = """
                    CREATE VIRTUAL TABLE zones USING rtree(id, minX, maxX, minY, maxY, +name);
                    INSERT INTO zones VALUES (1, 0, 10, 0, 10, 'north'), (2, 5, 15, 5, 15, 'middle'), (3, 20, 30, 0, 5, 'east');
                    CREATE VIRTUAL TABLE spans USING rtree_i32(id, lo, hi);
                    INSERT INTO spans VALUES (1, 0, 4), (2, 2, 6), (3, 10, 12);
                    CREATE VIRTUAL TABLE cubes USING rtree(id, x0, x1, y0, y1, z0, z1);
                    INSERT INTO cubes VALUES (7, 0, 1, 0, 1, 0, 1);
                    """;
                command.ExecuteNonQuery();
                rtreeBuilt = true;
            }
            catch (SqliteException error) when (error.Message.Contains("no such module", StringComparison.OrdinalIgnoreCase))
            {
                // No R*Tree in this build: write the definition alone, as a file made elsewhere would have it.
                command.CommandText = """
                    PRAGMA writable_schema=ON;
                    INSERT INTO sqlite_schema VALUES ('table', 'zones', 'zones', 0, 'CREATE VIRTUAL TABLE zones USING rtree(id, minX, maxX, minY, maxY, +name)');
                    PRAGMA writable_schema=OFF;
                    """;
                command.ExecuteNonQuery();
                rtreeBuilt = false;
            }
        }
        var extrasBefore = File.ReadAllBytes(extrasFile);
        var extras = new SqliteWorkspace(extrasFile);

        // JSON: only orders.payload holds objects or arrays; plain.number holds numbers that are valid JSON but not structured.
        var json = extras.Json(null, null, 0, CancellationToken.None);
        Require(json.Available && json.Columns.Where(SqliteJson.IsJson).Select(c => c.Label).SequenceEqual(["orders.payload"]) &&
            json.Columns.Any(c => c is { Label: "plain.number", Sampled: 3, Valid: 3, Structured: 0 }) &&
            json.Columns.Any(c => c is { Label: "orders.payload", Sampled: 3, Valid: 3, Structured: 3 }),
            $"SQLite JSON columns were found wrongly: {string.Join(" / ", json.Columns.Select(c => $"{c.Label}:{c.Sampled}:{c.Valid}:{c.Structured}"))}");
        var value = extras.Json("orders", "payload", 0, CancellationToken.None);
        var sku = value.Nodes.FirstOrDefault(n => n.Path == "$.items[0].sku");
        Require(value.MoreValues && value.Nodes[0] is { Path: "$", Type: "object" } && sku is { Atom: "A-1", Type: "text", Key: "sku" } &&
            value.Nodes.Any(n => n is { Path: "$.ship.express", Type: "true" }) && value.Nodes.Any(n => n is { Path: "$.note", Type: "null" }) &&
            !value.Truncated && value.ValueBytes > 50,
            $"The SQLite JSON tree was wrong: {string.Join(" / ", value.Nodes.Select(n => $"{n.Id}<{n.Parent}:{n.Path}:{n.Type}:{n.Atom}"))}");
        var expression = SqliteJson.Extract("payload", sku!.Path);
        Require(expression == "\"payload\" ->> '$.items[0].sku'" &&
            (string)extras.Query($"SELECT {expression} FROM orders WHERE id = 1", false, CancellationToken.None).Table.Rows[0][0] == "A-1",
            "The copied ->> expression didn't read the node's value.");
        var byId = value.Nodes.ToDictionary(n => n.Id);
        var tree = SqliteJson.Tree(value.Nodes, 860);
        Require(tree.Marks.Count(m => m.Kind == "Dot") == value.Nodes.Count && tree.Marks.Any(m => m.Kind == "Dot" && m.Key == "$.items[0].sku") &&
            SqliteJson.NodeLabel(value.Nodes.First(n => n.Path == "$.items[1]"), byId) == "[1]" &&
            SqliteJson.NodeLabel(value.Nodes[0], byId) == "$" && tree.Marks.Count(m => m.Kind == "Line") == 2 * (value.Nodes.Count - 1),
            "The SQLite JSON tree figure was drawn wrongly.");
        var third = extras.Json("orders", "payload", 2, CancellationToken.None);
        var jsonReport = SqliteJson.Report(third);
        Require(!third.MoreValues && third.Nodes[0].Type == "array" && third.Nodes.Count == 4 &&
            jsonReport.Sections[0].Table.Rows.Count == 4 && jsonReport.Sections[1].Table.Rows.Count >= 2 && jsonReport.Figure is not null,
            "The last SQLite JSON value or its report was wrong.");

        // R*Tree: definitions always; entries, overlap and coverage only when this build has the module.
        var parsed = SqliteRtree.Parse("t", "rtree", "CREATE VIRTUAL TABLE t USING rtree(id, \"min x\", maxX, [min y], maxY, +label, +\"two words\")");
        Require(parsed is { Id: "id", Problem: "" } && parsed.Dimensions.SequenceEqual([("min x", "maxX"), ("min y", "maxY")]) &&
            parsed.Auxiliary.SequenceEqual(["label", "two words"]) && SqliteRtree.Parse("u", "rtree", "CREATE VIRTUAL TABLE u USING rtree(id, a)").Problem.Length > 0,
            "R*Tree definitions were parsed wrongly.");
        var boxes = new List<SqliteRtree.Entry> { new(1, [0, 0], [10, 10]), new(2, [5, 5], [15, 15]), new(3, [20, 0], [30, 5]) };
        var (pairs, coverage, overlapped) = SqliteRtree.Overlap(boxes, 0, 1);
        var boxFigure = SqliteRtree.Boxes(boxes, parsed, 0, 1, 860, 320);
        Require(pairs == 1 && Math.Abs(coverage - 225.0 / 450) < .03 && Math.Abs(overlapped - 25.0 / 225) < .03 &&
            boxFigure.Marks.Count(m => m.Role == "accent") == 1 && boxFigure.Marks.Count(m => m.Kind == "Line") == 12,
            $"R*Tree overlap was measured wrongly: {pairs} pairs, {coverage:P1} covered, {overlapped:P1} overlapped.");
        // What a build without R*Tree or JSON shows, whichever build runs this.
        var withoutRtree = new SqliteRtree.Reading { Compiled = false, Chosen = parsed };
        withoutRtree.Tables.Add(parsed);
        var withoutJson = SqliteJson.Report(new SqliteJson.Reading { Available = false });
        Require(SqliteRtree.Report(withoutRtree) is { Figure: null } missing && missing.FigureCaption.Contains("no R*Tree module") &&
            missing.Sections[1].Table.Rows.Count == 1 && withoutJson.FigureCaption.Contains("no JSON functions") &&
            withoutJson.Facts.Any(f => f is { Name: "JSON in this build", Value: "No" }),
            "A build without R*Tree or JSON didn't say so.");
        var rtree = extras.Rtree("zones", 0, 1, CancellationToken.None);
        if (rtreeBuilt)
        {
            var zones = rtree.Tables.Single(t => t.Name == "zones");
            Require(rtree.Compiled && rtree.Tables.Select(t => t.Name).SequenceEqual(["cubes", "spans", "zones"]) &&
                zones is { Rows: 3, Module: "rtree" } && zones.Auxiliary.SequenceEqual(["name"]) &&
                rtree.Chosen == zones && rtree.Entries.Count == 3 && rtree.Entries[1].Min.SequenceEqual([5.0, 5.0]) &&
                SqliteRtree.Report(rtree).Facts.Any(f => f is { Name: "Overlapping pairs", Value: "1" }),
                $"R*Tree entries were read wrongly: {string.Join(" / ", rtree.Tables.Select(t => $"{t.Name}:{t.Rows}:{t.Problem}"))}");
            var cubes = extras.Rtree("cubes", 0, 2, CancellationToken.None);
            var spans = extras.Rtree("spans", 0, 1, CancellationToken.None);
            Require(cubes is { X: 0, Y: 2 } && cubes.Entries is [{ Id: 7 }] && extras.Rtree("cubes", 1, 1, CancellationToken.None).Y == 2 &&
                spans.Chosen is { Module: "rtree_i32", Dimensions.Count: 1 } && spans.Entries.Count == 3 &&
                SqliteRtree.Report(spans).Figure!.Marks.Count(m => m.Role == "accent") == 2,
                "Other R*Tree dimensions or a one-dimensional table were drawn wrongly.");
        }
        else
        {
            var rtreeReport = SqliteRtree.Report(rtree);
            Require(!rtree.Compiled && rtree.Tables is [{ Name: "zones", Rows: -1 }] && rtree.Entries.Count == 0 && rtreeReport.Figure is null &&
                rtreeReport.FigureCaption.Contains("no R*Tree module"), "A build without R*Tree didn't say so.");
        }

        // Table traits and index statistics.
        var traits = extras.Traits(CancellationToken.None);
        var orders = traits.Tables.Single(t => t.Name == "orders");
        var readings = traits.Tables.Single(t => t.Name == "readings");
        var totalIndex = traits.Indexes.FirstOrDefault(i => i.Index == "orders_total");
        Require(traits.TableList && traits.Analyzed &&
            orders is { Autoincrement: true, Sequence: 4, Strict: false, WithoutRowid: false } && orders.VirtualColumns.SequenceEqual(["total_cents"]) &&
            orders.StoredColumns.SequenceEqual(["label"]) && readings is { Strict: true, WithoutRowid: true, Autoincrement: false } &&
            traits.Tables.Any(t => t is { Name: "kind\"s", Strict: true }) && traits.Tables.Single(t => t.Name == "plain") is { Strict: false, WithoutRowid: false, Autoincrement: false } &&
            SqliteTraits.Badges(readings).Select(b => b.Text).SequenceEqual(["STRICT", "WITHOUT ROWID"]) &&
            totalIndex is { Rows: 4, Columns: "total, customer" } && totalIndex.PerValue.SequenceEqual([1.0, 1.0]) &&
            traits.Indexes.Any(i => i.Index == "orders_customer") && traits.Unanalyzed.Any(u => u.Index == "plain_word"),
            $"SQLite table traits were wrong: {string.Join(" / ", traits.Tables.Select(t => $"{t.Name}:{t.Type}:{t.Strict}:{t.WithoutRowid}:{t.Autoincrement}:{t.Sequence}"))}; " +
            $"indexes {string.Join(" / ", traits.Indexes.Select(i => $"{i.Index}:{i.Rows}:{string.Join(',', i.PerValue)}"))}");
        if (rtreeBuilt) Require(traits.Tables.Any(t => t is { Name: "zones", Type: "virtual" }) && traits.Tables.Any(t => t is { Name: "zones_node", Type: "shadow" }),
            "Virtual and shadow tables weren't told apart.");
        var stat = new SqliteTraits.IndexStat("t", "i", "a", 1000, [250, 1]);
        Require(SqliteTraits.ParseStat("1000 250 1 unordered") is (1000, [250.0, 1.0]) && SqliteTraits.Selectivity(stat).Verdict.StartsWith("Low") &&
            SqliteTraits.Selectivity(stat).Verdict.EndsWith("the full key finds one row") &&
            SqliteTraits.Selectivity(stat with { PerValue = [1] }).Verdict.StartsWith("Unique") &&
            SqliteTraits.Selectivity(stat with { PerValue = [5] }).Verdict == "High" &&
            SqliteTraits.Options("CREATE TABLE t (a) strict, without  rowid") == (true, true) &&
            SqliteTraits.DeclaresAutoincrement("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT)") &&
            !SqliteTraits.DeclaresAutoincrement("CREATE TABLE \"autoincrement\" (a DEFAULT 'AUTOINCREMENT')"),
            "SQLite index statistics or CREATE TABLE options were read wrongly.");
        var traitsReport = SqliteTraits.Report(traits);
        Require(traitsReport.Figure!.Marks.Any(m => m.Kind == "Label" && m.Text == "AUTOINCREMENT" && m.Key == "orders") &&
            traitsReport.Sections[0].Table.Rows.Count == traits.Indexes.Count + traits.Unanalyzed.Count,
            "The SQLite table traits report was wrong.");
        var unanalysed = sqlite.Traits(CancellationToken.None);
        Require(!unanalysed.Analyzed && unanalysed.Indexes.Count == 0 && unanalysed.Unanalyzed.Count > 0 &&
            SqliteTraits.Report(unanalysed).Facts.Any(f => f.Value == "ANALYZE hasn't run on this file") &&
            unanalysed.Tables.Single(t => t.Name == "shipping lanes").WithoutRowid &&
            unanalysed.Tables.Single(t => t.Name == "ship\"ments").StoredColumns.SequenceEqual(["copy"]),
            "A file without ANALYZE didn't say so.");

        // Triggers and views.
        var logic = extras.TriggersAndViews(CancellationToken.None);
        var audit = logic.Triggers.Single(t => t.Name == "orders_audit");
        var keep = logic.Triggers.Single(t => t.Name == "keep readings");
        var instead = logic.Triggers.Single(t => t.Name == "big_orders_insert");
        var touch = logic.Triggers.Single(t => t.Name == "orders_touch");
        Require(logic.Triggers.Count == 4 &&
            audit is { Timing: "AFTER", Event: "INSERT", Table: "orders", ForEachRow: true, When: "NEW.total > 100" } && audit.Writes.SequenceEqual(["plain"]) &&
            audit.Body.StartsWith("INSERT INTO plain", StringComparison.Ordinal) &&
            keep is { Timing: "BEFORE", Event: "DELETE", Table: "readings", ForEachRow: false } && keep.Writes.Count == 0 &&
            instead is { Timing: "INSTEAD OF", Event: "INSERT", Table: "big_orders" } && instead.Writes.SequenceEqual(["orders", "plain"]) && instead.Body.EndsWith("WHERE id = 1;", StringComparison.Ordinal) &&
            touch is { Timing: "AFTER", Event: "UPDATE", Columns: "total, customer" } && touch.Writes.SequenceEqual(["plain"]),
            $"SQLite triggers were read wrongly: {string.Join(" / ", logic.Triggers.Select(t => $"{t.Name}:{t.Timing}:{t.Event}:{t.Columns}:{t.Table}:{t.When}:{string.Join(',', t.Writes)}"))}");
        var bigOrders = logic.Views.Single(v => v.Name == "big_orders");
        var bigNames = logic.Views.Single(v => v.Name == "big_names");
        Require(bigOrders.Reads.SequenceEqual(["orders"]) && bigOrders.Through.Count == 0 && bigOrders.Problem == "" &&
            bigOrders.Select.StartsWith("SELECT id, customer FROM orders", StringComparison.Ordinal) &&
            bigNames.Reads.OrderBy(t => t).SequenceEqual(["orders", "plain"]) && bigNames.Through.SequenceEqual(["big_orders"]),
            $"SQLite view reads were wrong: {string.Join(" / ", logic.Views.Select(v => $"{v.Name}:{string.Join(',', v.Reads)}:{string.Join(',', v.Through)}:{v.Problem}"))}");
        var logicReport = SqliteTriggers.Report(logic);
        Require(logicReport.Figure!.Marks.Count(m => m.Kind == "Dot") >= 8 && logicReport.Sections[0].Table.Rows.Count == 4 &&
            logicReport.Sections[1].Table.Rows.Count == 2 && sqlite.TriggersAndViews(CancellationToken.None) is { Triggers.Count: 0, Views: [{ Name: "outbound" }] },
            "The SQLite triggers and views report was wrong.");
        Require(File.ReadAllBytes(extrasFile).SequenceEqual(extrasBefore), "Reading JSON, R*Tree, traits, triggers or views changed the SQLite file.");
        Console.WriteLine(rtreeBuilt ? "This SQLite build has R*Tree; entries were read and drawn." : "This SQLite build has no R*Tree; the definitions-only path was checked.");
    }
    finally
    {
        File.Delete(extrasFile);
    }

    // Recent files: newest first, one per path, at most twelve; a drop opens the first dropped file.
    var now = DateTimeOffset.Now;
    var recent = SqliteRecent.Add([], @"C:\data\a.db", 10, now.AddHours(-3));
    recent = SqliteRecent.Add(recent, @"C:\data\b.db", 2048, now.AddHours(-2));
    recent = SqliteRecent.Add(recent, @"C:\DATA\A.db", 4096, now);
    for (int i = 0; i < 20; i++) recent = SqliteRecent.Add(recent, $@"C:\old\{i}.db", i, now.AddDays(-10 - i));
    var roundTrip = System.Text.Json.JsonSerializer.Deserialize<List<SqliteRecentFile>>(System.Text.Json.JsonSerializer.Serialize(recent))!;
    Require(recent.Count == SqliteRecent.Kept && recent[0] is { Path: @"C:\DATA\A.db", Bytes: 4096 } && recent[1].Path == @"C:\data\b.db" &&
        recent.Count(f => f.Path.EndsWith("a.db", StringComparison.OrdinalIgnoreCase)) == 1 && roundTrip.SequenceEqual(recent) &&
        System.Text.Json.JsonSerializer.Serialize(recent[0]).Contains("\"opened\"") &&
        SqliteRecent.Label(recent[0], now) == $"A.db · 4.0 KB · today {now.ToLocalTime():HH:mm}" &&
        SqliteRecent.Label(recent[1], now, "Bees").StartsWith("Bees (b.db) · 2.0 KB", StringComparison.Ordinal) &&
        SqliteRecent.Dropped([@"C:\nowhere\missing.db", fixture]) == fixture && SqliteRecent.Dropped([@"C:\nowhere\missing.db"]) is null,
        $"SQLite recent files were kept wrongly: {string.Join(" / ", recent.Select(f => SqliteRecent.Label(f, now)))}");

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
    // Reviewed row edits (README, SQLite) on a file of their own; not for the startup fixtures.
    if (startupDirectory is null && Environment.GetEnvironmentVariable("DBCOWBOY_TEST_EDITS") == "1") SqliteEditChecks.RunAll();
}
finally
{
    File.Delete(alias);
    File.Delete(fixture);
}
