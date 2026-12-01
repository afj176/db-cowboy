using System.Data;
using DbCowboy;
using Microsoft.Data.Sqlite;

/// <summary>
/// Reviewed row edits on a SQLite file this check builds (rowid and WITHOUT ROWID tables, a view, a virtual table,
/// generated columns, typed values), run when DBCOWBOY_TEST_EDITS=1.
/// </summary>
static class SqliteEditChecks
{
    static void Require(bool condition, string detail)
    {
        if (!condition) throw new InvalidOperationException("SQLite row edits: " + detail);
    }

    static SqliteConnection Plain(string path)
    {
        var connection = new SqliteConnection(new SqliteConnectionStringBuilder { DataSource = path, Pooling = false }.ToString());
        connection.Open();
        return connection;
    }

    static string? Scalar(string path, string sql)
    {
        using var connection = Plain(path);
        using var command = connection.CreateCommand();
        command.CommandText = sql;
        return command.ExecuteScalar() is { } value and not DBNull ? Convert.ToString(value, System.Globalization.CultureInfo.InvariantCulture) : null;
    }

    static void Run(string path, string sql)
    {
        using var connection = Plain(path);
        using var command = connection.CreateCommand();
        command.CommandText = sql;
        command.ExecuteNonQuery();
    }

    static object?[] KeyOf(SqliteWorkspace session, string table, Func<DataRow, bool> pick)
    {
        var browsed = session.Browse(new SqliteWorkspace.Relation(table, "table", ""), 0, CancellationToken.None);
        Require(browsed.Keys is not null, $"{table} was browsed without its row keys.");
        return browsed.Keys![browsed.Table.Rows.Cast<DataRow>().Single(pick)];
    }

    static EngineChange Stage(SqliteWorkspace session, EngineTableEdits table, EngineChangeKind kind, object?[] key, Dictionary<string, string?> values) =>
        session.SnapshotRow(table, kind, key, CancellationToken.None).GetAwaiter().GetResult() with { Values = values };

    static void ExpectFailure(Action action, string expected, string what)
    {
        try { action(); }
        catch (InvalidOperationException error) when (error.Message.Contains(expected, StringComparison.Ordinal)) { return; }
        catch (InvalidOperationException error) { throw new InvalidOperationException($"SQLite row edits: {what} failed with the wrong message: {error.Message}"); }
        throw new InvalidOperationException($"SQLite row edits: {what} did not fail.");
    }

    public static void RunAll()
    {
        var path = Path.Combine(Path.GetTempPath(), $"dbcowboy-sqlite-edits-{Guid.NewGuid():N}.db");
        try { Check(path); }
        finally
        {
            if (File.Exists(path)) File.SetAttributes(path, FileAttributes.Normal);
            foreach (var suffix in new[] { "", "-journal", "-wal", "-shm" }) File.Delete(path + suffix);
        }
    }

    static void Check(string path)
    {
        Run(path, """
            CREATE TABLE crates (id INTEGER PRIMARY KEY, label TEXT NOT NULL, weight REAL, count INTEGER DEFAULT 1, data BLOB,
              label_upper TEXT GENERATED ALWAYS AS (upper(label)) VIRTUAL, total REAL GENERATED ALWAYS AS (weight * count) STORED);
            INSERT INTO crates (id, label, weight, count, data) VALUES (1, 'alpha', 0.1, 3, X'00FF'), (2, 'beta', 2.5, NULL, NULL), (3, 'gamma', NULL, 'seven', 'text');
            CREATE TABLE lanes (zone TEXT, code INTEGER, name TEXT, PRIMARY KEY (zone, code)) WITHOUT ROWID;
            INSERT INTO lanes VALUES ('n', 1, 'North'), ('s', 1, 'South');
            CREATE VIEW crate_labels AS SELECT id, label FROM crates;
            CREATE VIRTUAL TABLE notes USING fts5(body);
            INSERT INTO notes VALUES ('hello');
            """);
        var session = new SqliteWorkspace(path);
        var none = CancellationToken.None;

        // Edits off: reading, inspecting, browsing and snapshotting leave the file exactly as it was.
        var untouched = File.ReadAllBytes(path);
        var stamp = File.GetLastWriteTimeUtc(path);
        var overview = session.Discover(none);
        foreach (var relation in overview.Relations) session.Browse(relation, 0, none);
        var crates = session.InspectEdits("crates", none).GetAwaiter().GetResult();
        var lanes = session.InspectEdits("lanes", none).GetAwaiter().GetResult();
        var view = session.InspectEdits("crate_labels", none).GetAwaiter().GetResult();
        var virtualTable = session.InspectEdits("notes", none).GetAwaiter().GetResult();
        var shadow = session.InspectEdits("notes_data", none).GetAwaiter().GetResult();
        Stage(session, crates, EngineChangeKind.Update, KeyOf(session, "crates", r => (string)r["label"] == "alpha"), new() { ["label"] = "unused" });
        Require(File.ReadAllBytes(path).SequenceEqual(untouched) && File.GetLastWriteTimeUtc(path) == stamp, "Reading with edits off changed the file.");

        Require(crates is { Editable: true, CanInsert: true, CanChangeRows: true } && crates.Key.SequenceEqual(["rowid"]) &&
            crates.Column("id") is { AutoIncrement: true, Optional: true } && crates.Column("label") is { Optional: false } &&
            crates.Column("count") is { HasDefault: true } && crates.GeneratedColumns.Select(c => c.Name).SequenceEqual(["label_upper", "total"]),
            "The rowid table's key, INTEGER PRIMARY KEY, default or generated columns were read wrongly.");
        Require(lanes.Key.SequenceEqual(["zone", "code"]) && lanes.CanChangeRows, "The WITHOUT ROWID table did not use its primary key.");
        Require(!view.Editable && view.ReadOnlyReason.Contains("is a view") && !virtualTable.Editable && virtualTable.ReadOnlyReason.Contains("virtual table") &&
            !shadow.Editable, $"A view, virtual table or its shadow table was not refused: {view.ReadOnlyReason} / {virtualTable.ReadOnlyReason} / {shadow.ReadOnlyReason}");
        Require(session.Browse(overview.Relations.Single(r => r.Name == "crate_labels"), 0, none).Keys is null &&
            session.Browse(overview.Relations.Single(r => r.Name == "notes"), 0, none).Keys is null, "A read-only relation carried row keys.");
        Require(session.CheckValue(crates.Column("total")!, "1")!.Contains("generated column"), "A generated column was assignable.");
        try
        {
            session.Plan(new EngineChange(EngineChangeKind.Insert, crates, new Dictionary<string, string?> { ["label"] = "x", ["label_upper"] = "X" }, []));
            throw new InvalidOperationException("SQLite row edits: a generated column was assigned.");
        }
        catch (InvalidOperationException error) when (error.Message.Contains("generated column")) { }

        // A batch: inserts whose text becomes REAL and INTEGER by affinity, an update whose originals are a REAL 0.1,
        // a BLOB and text in an INTEGER column (no false conflict), a delete, and a WITHOUT ROWID update.
        var alpha = KeyOf(session, "crates", r => (string)r["label"] == "alpha");
        Require(alpha is [long], "A rowid key was not read as an integer.");
        var batch = new EngineChangeBatch();
        Require(batch.Add(new EngineChange(EngineChangeKind.Insert, crates, new Dictionary<string, string?> { ["label"] = "delta", ["weight"] = "4.5", ["count"] = "2" }, [])) is null &&
            batch.Add(new EngineChange(EngineChangeKind.Insert, lanes, new Dictionary<string, string?> { ["zone"] = "e", ["code"] = "5", ["name"] = null }, [])) is null,
            "Inserts were not staged.");
        var alphaEdit = Stage(session, crates, EngineChangeKind.Update, alpha, new() { ["label"] = "alpha two" });
        Require(alphaEdit.OriginalValue("weight") is 0.1 && alphaEdit.OriginalValue("data") is byte[] { Length: 2 } && alphaEdit.OriginalValue("count") is 3L &&
            alphaEdit.Original[0].Key == "rowid", $"The original row was not captured typed: {alphaEdit.ReviewOriginal()}");
        Require(batch.Add(alphaEdit) is null && batch.Add(alphaEdit) is not null, "A row with a pending edit could be staged again.");
        var gamma = Stage(session, crates, EngineChangeKind.Delete, KeyOf(session, "crates", r => (string)r["label"] == "gamma"), []);
        Require(gamma.OriginalValue("count") is "seven" && gamma.OriginalValue("data") is "text", "Text in INTEGER and BLOB columns was not kept as text.");
        Require(batch.Add(gamma) is null &&
            batch.Add(Stage(session, lanes, EngineChangeKind.Update, KeyOf(session, "lanes", r => r["name"] as string == "South"), new() { ["name"] = "South west" })) is null,
            "The batch was not staged.");
        Require(batch.Summary == "5 pending changes · 2 inserts · 2 edits · 1 delete · nothing has been written yet", $"The summary line was wrong: {batch.Summary}");
        var plan = session.Plan(alphaEdit).Single();
        Require(plan.Sql == "UPDATE main.\"crates\" SET \"label\" = $p0 WHERE rowid = $p1 AND \"id\" IS $p2 AND \"label\" IS $p3 AND \"weight\" IS $p4 AND \"count\" IS $p5 AND \"data\" IS $p6 AND \"label_upper\" IS $p7 AND \"total\" IS $p8" &&
            plan.Review().Contains("$p6 = X'00FF'"), $"The reviewed statement was not the one that runs: {plan.Sql}");
        Require(File.ReadAllBytes(path).SequenceEqual(untouched), "Staging wrote to the file.");
        session.ApplyChanges(batch.Changes, none).GetAwaiter().GetResult();
        Require(Scalar(path, "SELECT typeof(weight) || '|' || typeof(count) || '|' || label_upper || '|' || total FROM crates WHERE label = 'delta'") == "real|integer|DELTA|9.0" &&
            Scalar(path, "SELECT label_upper FROM crates WHERE id = 1") == "ALPHA TWO" && Scalar(path, "SELECT count(*) FROM crates WHERE label = 'gamma'") == "0" &&
            Scalar(path, "SELECT typeof(code) || '|' || coalesce(name, 'null') FROM lanes WHERE zone = 'e'") == "integer|null" &&
            Scalar(path, "SELECT name FROM lanes WHERE zone = 's'") == "South west", "The applied batch did not write what was staged, typed by affinity.");
        Require(session.Discover(none).Relations.Count == overview.Relations.Count, "The workspace's read-only connection could not read after the apply.");

        // Conflict: a separate plain connection changes a row between staging and apply; the batch rolls back.
        var conflicted = new[]
        {
            Stage(session, crates, EngineChangeKind.Update, KeyOf(session, "crates", r => (string)r["label"] == "beta"), new() { ["label"] = "beta two" }),
            Stage(session, lanes, EngineChangeKind.Delete, KeyOf(session, "lanes", r => r["name"] as string == "North"), [])
        };
        Run(path, "UPDATE lanes SET name = 'North!' WHERE zone = 'n'");
        var beforeConflict = File.ReadAllBytes(path);
        ExpectFailure(() => session.ApplyChanges(conflicted, none).GetAwaiter().GetResult(), "a row may have changed; the entire batch was rolled back", "A conflicting batch");
        Require(File.ReadAllBytes(path).SequenceEqual(beforeConflict) && Scalar(path, "SELECT label FROM crates WHERE id = 2") == "beta",
            "A conflicting batch changed the file.");

        // A read-only file is refused before anything is opened for writing.
        var beta = Stage(session, crates, EngineChangeKind.Update, KeyOf(session, "crates", r => (string)r["label"] == "beta"), new() { ["label"] = "beta three" });
        File.SetAttributes(path, FileAttributes.ReadOnly);
        var readOnly = File.ReadAllBytes(path);
        ExpectFailure(() => session.ApplyChanges([beta], none).GetAwaiter().GetResult(), "The SQLite file is read-only", "Applying to a read-only file");
        File.SetAttributes(path, FileAttributes.Normal);
        Require(File.ReadAllBytes(path).SequenceEqual(readOnly), "A read-only file was changed.");

        // The file the workspace opened must still be the one at its path.
        var moved = path + ".moved";
        File.Move(path, moved);
        File.Copy(moved, path);
        ExpectFailure(() => session.ApplyChanges([beta], none).GetAwaiter().GetResult(), "Reopen it to continue", "Applying to a replaced file");
        Require(Scalar(path, "SELECT label FROM crates WHERE id = 2") == "beta" && Scalar(moved, "SELECT label FROM crates WHERE id = 2") == "beta",
            "A replaced file was written.");
        File.Delete(moved);

        var full = new EngineChangeBatch();
        for (int i = 0; i < EngineChangeBatch.Limit; i++) full.Add(new EngineChange(EngineChangeKind.Insert, crates, new Dictionary<string, string?>(), []));
        Require(full.Add(new EngineChange(EngineChangeKind.Insert, crates, new Dictionary<string, string?>(), [])) is { } limit && limit.Contains("1,000"),
            "A batch took more than 1,000 changes.");
        Console.WriteLine("SQLite reviewed row edits passed.");
    }
}
