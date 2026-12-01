using System.Data;
using Cassandra;
using DbCowboy;

/// <summary>
/// Reviewed row edits for Cassandra and ScyllaDB. <see cref="Offline"/> needs no server; <see cref="RunAll"/> runs on
/// cowboy_edits (.github/fixtures/cql-edits.cql) when DBCOWBOY_TEST_EDITS=1. The writer's address is the reader's with
/// cowboy_writer / cowboy-cql-writer and keyspace cowboy_edits.
/// </summary>
static class CqlEditChecks
{
    static void Require(bool condition, string detail)
    {
        if (!condition) throw new InvalidOperationException("Row edits: " + detail);
    }

    static void Refused(Action action, string expected, string what)
    {
        try { action(); }
        catch (Exception error) when (error is FormatException or InvalidOperationException)
        {
            Require(error.Message.Contains(expected, StringComparison.Ordinal), $"{what} failed with the wrong message: {error.Message}");
            return;
        }
        throw new InvalidOperationException($"Row edits: {what} was accepted.");
    }

    static readonly CqlEdits.UserTypes Types = new()
    {
        ["address"] = [new("street", CqlEdits.ParseType("text")), new("city", CqlEdits.ParseType("text")), new("zip", CqlEdits.ParseType("int"))]
    };

    static string N(string input, string type) => CqlEdits.Normalize(input, CqlEdits.ParseType(type), Types);

    /// <summary>Types, literals, toJson() values and statements, without a server.</summary>
    public static void Offline()
    {
        Require(CqlEdits.ParseType("frozen<map<text, frozen<address>>>") is { Name: "map" } map && map.Arguments[1].Name == "address" && map.Arguments[1].IsUserType &&
            CqlEdits.ParseType("vector<float, 3>") is { Name: "vector", Size: 3 } && CqlEdits.ParseType("tuple<int, text, blob>").Arguments.Count == 3 &&
            CqlEdits.ParseType("frozen<\"Odd Type\">").Name == "Odd Type" && CqlEdits.ParseType("list<frozen<set<int>>>").ToString() == "list<set<int>>",
            "Column types were read wrongly.");
        foreach (var (input, type, expected) in new[]
        {
            ("42", "int", "42"), ("-9223372036854775808", "bigint", "-9223372036854775808"), ("12345678901234567890123", "varint", "12345678901234567890123"),
            ("19.990", "decimal", "19.990"), ("NaN", "double", "NaN"), ("2.5e-3", "float", "2.5e-3"), ("TRUE", "boolean", "true"),
            ("5B6962DD-3F90-4C93-8F61-EABFB4A03E57", "uuid", "5b6962dd-3f90-4c93-8f61-eabfb4a03e57"), ("0xCAFE", "blob", "0xcafe"), ("0x", "blob", "0x"),
            ("2024-03-01 10:15:30.125+0000", "timestamp", "'2024-03-01 10:15:30.125+0000'"), ("'2024-03-01T10:15:30Z'", "timestamp", "'2024-03-01T10:15:30+0000'"),
            ("1709288130125", "timestamp", "1709288130125"), ("2024-03-01", "date", "'2024-03-01'"), ("08:30:00.25", "time", "'08:30:00.25'"),
            ("10.0.0.1", "inet", "'10.0.0.1'"), ("::1", "inet", "'::1'"), ("1h30m", "duration", "1h30m"), ("P1DT2H", "duration", "P1DT2H"),
            (" [3,1 , 2] ", "list<int>", "[3, 1, 2]"), ("{'b','a'}", "set<text>", "{'b', 'a'}"), ("{}", "set<text>", "{}"),
            ("{'boxes':4,'it''s':1}", "map<text, int>", "{'boxes': 4, 'it''s': 1}"), ("(7, 'seven')", "frozen<tuple<int, text>>", "(7, 'seven')"),
            ("(7, null)", "tuple<int, text>", "(7, null)"), ("{ZIP: 85638, street: '1 Main', city: null}", "frozen<address>", "{street: '1 Main', city: null, zip: 85638}"),
            ("[{'a': 1}, {}]", "frozen<list<frozen<map<text, int>>>>", "[{'a': 1}, {}]"), ("[0.5, 1, -2]", "vector<float, 3>", "[0.5, 1, -2]"),
            ("{'2024-03-01': [1]}", "map<date, frozen<list<int>>>", "{'2024-03-01': [1]}")
        })
            Require(N(input, type) == expected, $"{input} as {type} became {N(input, type)}, not {expected}.");
        foreach (var (input, type, expected) in new[]
        {
            ("12; DROP TABLE x", "int", "unexpected text"), ("2147483648", "int", "whole number from"), ("1.5", "int", "whole number"), ("0xABC", "blob", "two hex digits"),
            ("[1, 'two']", "list<int>", "isn't quoted"), ("['a'", "list<text>", "] or a comma"), ("{'a': 1}", "set<text>", "} or a comma"), ("abc", "list<text>", "[ to start"),
            ("(1)", "tuple<int, text>", "2 values"), ("{zip: 1, zip: 2}", "address", "given twice"), ("{planet: 'x'}", "address", "no field planet"),
            ("[1, 2]", "vector<float, 3>", "exactly 3"), ("null", "int", "choose SQL NULL"), ("[null]", "list<int>", "whole number"),
            ("5b6962dd-3f90-4c93-8f61-eabfb4a03e57", "timeuuid", "version 1"), ("yesterday", "date", "2024-03-01"), ("999.1.1.1", "inet", "IP address"),
            ("unquoted", "map<text, int>", "{ to start"), ("{'a': 1}", "map<text, int>", ""), ("'x') IF EXISTS; --", "list<text>", "[ to start")
        })
        {
            if (expected.Length == 0) { N(input, type); continue; }
            Refused(() => N(input, type), expected, $"{input} as {type}");
        }
        Require(CqlEdits.Literal("O'Hara ' OR 1=1", CqlEdits.ParseType("text"), Types) == "'O''Hara '' OR 1=1'" && CqlEdits.Literal(null, CqlEdits.ParseType("int"), Types) == "null" &&
            CqlEdits.EditForm("'O''Hara'", CqlEdits.ParseType("varchar")) == "O'Hara" && CqlEdits.EditForm("null", CqlEdits.ParseType("int")) is null &&
            CqlEdits.EditForm("[1]", CqlEdits.ParseType("list<int>")) == "[1]", "Text values were not quoted exactly, or edit forms were wrong.");
        Refused(() => CqlEdits.Literal("café", CqlEdits.ParseType("ascii"), Types), "only ASCII", "Non-ASCII text in an ascii column");

        // What toJson() writes, as literals.
        foreach (var (json, type, expected) in new[]
        {
            ("\"2024-03-01 10:15:31.000Z\"", "timestamp", "'2024-03-01 10:15:31.000+0000'"), ("2.75", "double", "2.75"), ("19.99", "decimal", "19.99"),
            ("12345678901234567890", "varint", "12345678901234567890"), ("\"0x00ff10\"", "blob", "0x00ff10"), ("NaN", "float", "NaN"), ("true", "boolean", "true"),
            ("\"08:30:00.000000000\"", "time", "'08:30:00.000000000'"), ("\"2024-03-01\"", "date", "'2024-03-01'"), ("\"O'Neil\"", "text", "'O''Neil'"),
            ("{\"boxes\": 4, \"crates\": 1}", "map<text, int>", "{'boxes': 4, 'crates': 1}"), ("{\"1\": \"one\"}", "map<int, text>", "{1: 'one'}"),
            ("{\"5b6962dd-3f90-4c93-8f61-eabfb4a03e57\": 1}", "map<uuid, int>", "{5b6962dd-3f90-4c93-8f61-eabfb4a03e57: 1}"),
            ("[7, \"seven\"]", "frozen<tuple<int, text>>", "(7, 'seven')"), ("[\"cold\", \"fragile\"]", "set<text>", "{'cold', 'fragile'}"),
            ("{\"street\": \"O'Neil\", \"city\": null, \"zip\": 1}", "address", "{street: 'O''Neil', city: null, zip: 1}"),
            ("[{\"a\": 1}, {\"b\": 2}]", "frozen<list<frozen<map<text, int>>>>", "[{'a': 1}, {'b': 2}]"), ("null", "int", "null"), ("\"1h30m\"", "duration", "1h30m")
        })
            Require(CqlEdits.FromJson(json, CqlEdits.ParseType(type), Types) == expected, $"toJson {json} as {type} became {CqlEdits.FromJson(json, CqlEdits.ParseType(type), Types)}.");
        Refused(() => CqlEdits.FromJson("\"0x00'); DROP\"", CqlEdits.ParseType("blob"), Types), "two hex digits", "A malformed blob from the server");

        // Statements: an insert IF NOT EXISTS, edits IF their originals, a static-only edit by partition, deletes IF the originals or IF EXISTS.
        var shape = new CqlEdits.Shape("legs", CqlEdits.Shape.Ordered(
            [("region", "partition_key", 0, "text"), ("depot", "partition_key", 1, "text"), ("day", "clustering", 0, "date"), ("seq", "clustering", 1, "int"),
             ("note", "regular", -1, "text"), ("eta", "regular", -1, "time"), ("crew", "static", -1, "text")]), Types);
        Require(shape.Columns.Select(c => c.Name).SequenceEqual(["region", "depot", "day", "seq", "crew", "eta", "note"]), "Columns were not in SELECT * order.");
        var table = new EngineTableEdits("legs", [.. shape.Columns.Select(c => new EngineColumn(c.Name, c.TypeName, !c.Key, false, false, false))],
            ["region", "depot", "day", "seq"], "", "");
        List<KeyValuePair<string, object?>> Row(string? note, string? eta, string? crew) =>
            [new("region", "west"), new("depot", "alpha"), new("day", "'2024-03-01'"), new("seq", "1"), new("crew", crew), new("eta", eta), new("note", note)];
        var insert = new EngineChange(EngineChangeKind.Insert, table, new Dictionary<string, string?> { ["seq"] = "3", ["region"] = "west", ["depot"] = "alpha", ["day"] = "2024-03-02", ["note"] = "it's" }, []);
        Require(CqlEdits.Statement("ks", shape, insert) == "INSERT INTO \"ks\".\"legs\" (\"region\", \"depot\", \"day\", \"seq\", \"note\") VALUES ('west', 'alpha', '2024-03-02', 3, 'it''s') IF NOT EXISTS",
            $"The insert was wrong: {CqlEdits.Statement("ks", shape, insert)}");
        Require(CqlEdits.CheckInsert(shape, ["region", "note"]) is { } missing && missing.Contains("set depot, day, seq", StringComparison.Ordinal), "An insert without its key was allowed.");
        var edit = new EngineChange(EngineChangeKind.Update, table, new Dictionary<string, string?> { ["note"] = "North!", ["eta"] = null }, Row("North", "'08:30:00.000000000'", "Ada"));
        Require(CqlEdits.Statement("ks", shape, edit) == "UPDATE \"ks\".\"legs\" SET \"eta\" = null, \"note\" = 'North!' WHERE \"region\" = 'west' AND \"depot\" = 'alpha' AND \"day\" = '2024-03-01' AND \"seq\" = 1 IF \"eta\" = '08:30:00.000000000' AND \"note\" = 'North'",
            $"The edit was wrong: {CqlEdits.Statement("ks", shape, edit)}");
        var guarded = edit with { Values = new Dictionary<string, string?> { ["eta"] = "09:00:00" }, Original = Row("North", null, "Ada") };
        Require(CqlEdits.Statement("ks", shape, guarded).EndsWith("IF \"eta\" = null AND \"note\" = 'North'", StringComparison.Ordinal),
            $"An edit of an empty column didn't also check one that holds a value: {CqlEdits.Statement("ks", shape, guarded)}");
        var crew = edit with { Values = new Dictionary<string, string?> { ["crew"] = "Bo" } };
        Require(CqlEdits.Statement("ks", shape, crew) == "UPDATE \"ks\".\"legs\" SET \"crew\" = 'Bo' WHERE \"region\" = 'west' AND \"depot\" = 'alpha' IF \"crew\" = 'Ada'" &&
            CqlEdits.ReviewValues("Cassandra", shape, crew).Contains("every row of the partition", StringComparison.Ordinal),
            $"A static-only edit didn't name just the partition: {CqlEdits.Statement("ks", shape, crew)}");
        Refused(() => CqlEdits.Statement("ks", shape, edit with { Values = new Dictionary<string, string?> { ["seq"] = "2" } }), "part of the primary key", "An edit of a key column");
        var delete = new EngineChange(EngineChangeKind.Delete, table, new Dictionary<string, string?>(), Row("North", null, "Ada"));
        Require(CqlEdits.Statement("ks", shape, delete) == "DELETE FROM \"ks\".\"legs\" WHERE \"region\" = 'west' AND \"depot\" = 'alpha' AND \"day\" = '2024-03-01' AND \"seq\" = 1 IF \"eta\" = null AND \"note\" = 'North'" &&
            CqlEdits.Statement("ks", shape, delete with { Original = Row(null, null, "Ada") }).EndsWith("IF EXISTS", StringComparison.Ordinal),
            $"The delete was wrong: {CqlEdits.Statement("ks", shape, delete)}");
        Require(CqlEdits.ReviewValues("ScyllaDB", shape, edit) == "Row: region = 'west', depot = 'alpha', day = '2024-03-01', seq = 1\neta = '08:30:00.000000000' → null\nnote = 'North' → 'North!'" &&
            CqlEdits.ReviewValues("ScyllaDB", shape, delete).Contains("writing a tombstone", StringComparison.Ordinal) &&
            CqlEdits.ReviewValues("ScyllaDB", shape, insert).Contains("upsert", StringComparison.Ordinal) &&
            CqlEdits.Guidance("Cassandra").Contains("can't be atomic", StringComparison.Ordinal) && CqlEdits.Guidance("Cassandra").Contains("tombstone", StringComparison.Ordinal),
            $"The review wording was wrong: {CqlEdits.ReviewValues("ScyllaDB", shape, edit)}");
        Require(CqlEdits.Conflict(shape, edit, 1, 3, "note = North!") ==
            "Change 2 of 3 (Update on legs, region = 'west', depot = 'alpha', day = '2024-03-01', seq = 1) was not applied: the row changed or was deleted since it was staged (now note = North!). The change before it was written and stays written. 2 unapplied changes stay staged.",
            $"The conflict message was wrong: {CqlEdits.Conflict(shape, edit, 1, 3, "note = North!")}");
    }

    // ---- Against cowboy_edits ----

    /// <summary>The reader's URI with another account and keyspace.</summary>
    static string Derive(string readerUri, string? user, string? password, string keyspace)
    {
        var uri = new UriBuilder(readerUri) { Path = "/" + keyspace };
        if (user is not null) { uri.UserName = Uri.EscapeDataString(user); uri.Password = Uri.EscapeDataString(password ?? ""); }
        return uri.Uri.AbsoluteUri;
    }

    static readonly string[] Fixture =
    [
        "INSERT INTO parcels (id, label, weight, price, shipped, tag, fragile, ref, serial) VALUES (1, 'Saddle', 2.5, 19.99, '2024-03-01 10:15:30.125+0000', 0x00ff10, true, 5b6962dd-3f90-4c93-8f61-eabfb4a03e57, 12345678901234567890)",
        "INSERT INTO parcels (id, label, weight, price, tag) VALUES (2, 'Lasso', 0.1, 5.00, 0xcafe)",
        "INSERT INTO parcels (id, label) VALUES (3, 'O''Hara spurs')",
        "INSERT INTO legs (region, depot, day, seq, note, eta, crew) VALUES ('west', 'alpha', '2024-03-01', 1, 'North', '08:30:00', 'Ada')",
        "INSERT INTO legs (region, depot, day, seq, note) VALUES ('west', 'alpha', '2024-03-01', 2, 'North east')",
        "INSERT INTO legs (region, depot, day, seq, note) VALUES ('east', 'beta', '2024-03-02', 1, 'South')",
        "INSERT INTO manifests (id, tags, stops, counts, origin, dest, pair, history) VALUES ('m-1', {'cold', 'fragile'}, [3, 1, 2], {'boxes': 4, 'crates': 1}, " +
            "{street: '1 Main St', city: 'Tombstone', zip: 85638}, {street: '2 Oak Ave', city: 'Dodge', zip: 67801}, (7, 'seven'), [{'a': 1}, {'b': 2}])",
        "INSERT INTO manifests (id, tags) VALUES ('m-2', {'loose'})",
        "UPDATE tallies SET visits = visits + 3 WHERE name = 'alpha'"
    ];

    /// <summary>The fixture's rows again, through the writer: TRUNCATE (MODIFY allows it), then the rows of cql-edits.cql.</summary>
    static void Reset(ISession writer)
    {
        foreach (var table in new[] { "parcels", "legs", "manifests", "tallies" }) writer.Execute(new SimpleStatement($"TRUNCATE {table}"));
        foreach (var statement in Fixture) writer.Execute(new SimpleStatement(statement).SetConsistencyLevel(ConsistencyLevel.One));
    }

    static string? Json(ISession session, string column, string table, string where) =>
        session.Execute(new SimpleStatement($"SELECT toJson({column}) FROM {table} WHERE {where}").SetConsistencyLevel(ConsistencyLevel.Serial)).FirstOrDefault() is { } row
            ? row.IsNull(0) ? "null" : row.GetValue<string>(0) : "no row";

    static async Task<object?[]> KeyOf(CqlWorkspace session, string table, Func<DataRow, bool> pick, CancellationToken token)
    {
        var browsed = await session.Browse(new CqlWorkspace.Table(table, 0, 0), null, token);
        Require(browsed.Keys is not null && browsed.Keys.Count == browsed.Rows.Rows.Count, $"{table} was browsed without its row keys.");
        return browsed.Keys![browsed.Rows.Rows.Cast<DataRow>().Single(pick)];
    }

    static async Task<EngineChange> Stage(CqlWorkspace session, EngineTableEdits table, EngineChangeKind kind, object?[] key, Dictionary<string, string?> values,
        CancellationToken token) => (await session.SnapshotRow(table, kind, key, token)) with { Values = values };

    static async Task<EnginePartialApplyException> Stops(Func<Task> apply, string what)
    {
        try { await apply(); }
        catch (EnginePartialApplyException error) { return error; }
        throw new InvalidOperationException($"Row edits: {what} did not stop.");
    }

    public static async Task<string> RunAll(string readerUri)
    {
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(120));
        var token = deadline.Token;
        var writerUri = Derive(readerUri, "cowboy_writer", "cowboy-cql-writer", "cowboy_edits");
        var endpoint = CqlWorkspace.Parse(writerUri);
        using var cluster = Cluster.Builder().AddContactPoint(endpoint.Host).WithPort(endpoint.Port).WithMaxProtocolVersion((byte)4)
            .WithCredentials(endpoint.User, endpoint.Password).Build();
        using var plain = cluster.Connect("cowboy_edits");
        Reset(plain);
        var session = new CqlWorkspace(writerUri);
        var catalog = await session.Discover(token);
        Require(catalog.Tables.Select(t => t.Name).SequenceEqual(["legs", "manifests", "parcels", "tallies"]), "cowboy_edits is not the fixture's keyspace.");

        // What can be edited, and why not.
        var parcels = await session.InspectEdits("parcels", token);
        var legs = await session.InspectEdits("legs", token);
        var manifests = await session.InspectEdits("manifests", token);
        var tallies = await session.InspectEdits("tallies", token);
        Require(parcels is { Editable: true, CanInsert: true, CanChangeRows: true } && parcels.Key.SequenceEqual(["id"]) &&
            parcels.Column("id") is { Optional: false } && parcels.Column("serial") is { Type: "varint", Optional: true } &&
            legs.Key.SequenceEqual(["region", "depot", "day", "seq"]) && legs.Columns.Select(c => c.Name).SequenceEqual(["region", "depot", "day", "seq", "crew", "eta", "note"]) &&
            manifests.Editable && manifests.Column("origin")!.Type == "frozen<address>",
            "The tables' keys or columns were read wrongly.");
        Require(!tallies.Editable && tallies.ReadOnlyReason.Contains("counter table", StringComparison.Ordinal) && !tallies.CanInsert, $"The counter table was not refused: {tallies.ReadOnlyReason}");
        Require(session.CheckValue(parcels.Column("weight")!, "heavy") is { } heavy && heavy.Contains("weight is double", StringComparison.Ordinal) &&
            session.CheckValue(parcels.Column("weight")!, "1.25") is null && session.CheckValue(manifests.Column("origin")!, "{zip: 1}") is null &&
            session.CheckValue(manifests.Column("origin")!, "{zip: 'one'}") is { } zip && zip.Contains("For example: {street: 'text'}", StringComparison.Ordinal),
            "Typed values were not checked against their column types.");
        Require(session.CheckChange(new EngineChange(EngineChangeKind.Insert, legs, new Dictionary<string, string?> { ["region"] = "west", ["note"] = "x" }, [])) is { } keyless &&
            keyless.Contains("every primary key column", StringComparison.Ordinal), "An insert without its whole key could be staged.");

        // Browsing keeps each row's key beside the grid, exactly, not in it.
        var browsedLegs = await session.Browse(catalog.Tables.Single(t => t.Name == "legs"), null, token);
        Require(browsedLegs.Keys is { Count: 3 } && browsedLegs.Rows.Columns.Cast<DataColumn>().Select(c => c.ColumnName).SequenceEqual(["region", "depot", "day", "seq", "crew", "eta", "note"]) &&
            browsedLegs.Keys.Values.Any(k => k.SequenceEqual(new object?[] { "west", "alpha", "'2024-03-01'", "2" })),
            $"Browsed rows did not carry their keys beside the grid: {string.Join(" / ", browsedLegs.Keys?.Values.Select(k => string.Join(",", k)) ?? [])}");

        // A batch across three tables: an insert, edits whose originals are a timestamp with milliseconds, a varint, a
        // double, a UDT and collections (no false conflict), a static-only edit, an edit of empty columns, a delete.
        var saddle = await KeyOf(session, "parcels", r => (string)r["label"] == "Saddle", token);
        var lasso = await KeyOf(session, "parcels", r => (string)r["label"] == "Lasso", token);
        var northEast = await KeyOf(session, "legs", r => Equals(r["note"], "North east"), token);
        var north = await KeyOf(session, "legs", r => Equals(r["note"], "North"), token);
        var south = await KeyOf(session, "legs", r => Equals(r["note"], "South"), token);
        var m1 = await KeyOf(session, "manifests", r => (string)r["id"] == "m-1", token);
        var m2 = await KeyOf(session, "manifests", r => (string)r["id"] == "m-2", token);
        var batch = new EngineChangeBatch();
        var bridle = new EngineChange(EngineChangeKind.Insert, parcels, new Dictionary<string, string?>
            { ["id"] = "4", ["label"] = "Bridle", ["weight"] = "1.25", ["shipped"] = "2024-03-05 08:00:00.000+0000", ["tag"] = "0x0A0B" }, []);
        Require(session.CheckChange(bridle) is null && batch.Add(bridle) is null, "An insert was not staged.");
        var saddleEdit = await Stage(session, parcels, EngineChangeKind.Update, saddle, new() { ["serial"] = "1", ["shipped"] = "2024-03-01 10:15:31.000+0000" }, token);
        Require(saddleEdit.OriginalValue("shipped") as string == "'2024-03-01 10:15:30.125+0000'" && saddleEdit.OriginalValue("serial") as string == "12345678901234567890" &&
            saddleEdit.OriginalValue("weight") as string == "2.5" && saddleEdit.OriginalValue("tag") as string == "0x00ff10" && saddleEdit.OriginalValue("label") as string == "Saddle" &&
            saddleEdit.Original[0].Key == "id", $"The original row was not captured as exact literals: {saddleEdit.ReviewOriginal()}");
        Require(batch.Add(saddleEdit) is null && batch.Add(saddleEdit with { Values = new Dictionary<string, string?> { ["label"] = "again" } }) is not null,
            "A row with a pending edit could be staged again.");
        var m1Edit = await Stage(session, manifests, EngineChangeKind.Update, m1, new() { ["tags"] = "{'cold'}", ["dest"] = "{street: '3 Elm', city: 'Abilene', zip: 67410}" }, token);
        Require(m1Edit.OriginalValue("dest") as string == "{street: '2 Oak Ave', city: 'Dodge', zip: 67801}" && m1Edit.OriginalValue("pair") as string == "(7, 'seven')" &&
            m1Edit.OriginalValue("history") as string == "[{'a': 1}, {'b': 2}]" && m1Edit.OriginalValue("counts") as string == "{'boxes': 4, 'crates': 1}",
            $"Collections, tuples and user-defined types were not captured as literals: {m1Edit.ReviewOriginal()}");
        Require(batch.Add(await Stage(session, parcels, EngineChangeKind.Update, lasso, new() { ["weight"] = "0.2", ["price"] = "5.50" }, token)) is null &&
            batch.Add(await Stage(session, legs, EngineChangeKind.Update, northEast, new() { ["note"] = "NE" }, token)) is null &&
            batch.Add(await Stage(session, legs, EngineChangeKind.Update, north, new() { ["crew"] = "Bo" }, token)) is null &&
            batch.Add(await Stage(session, legs, EngineChangeKind.Delete, south, [], token)) is null &&
            batch.Add(m1Edit) is null &&
            batch.Add(await Stage(session, manifests, EngineChangeKind.Update, m2, new() { ["dest"] = "{street: 'x', zip: 2}" }, token)) is null,
            "The batch was not staged.");
        Require(batch.Summary == "8 pending changes · 1 insert · 6 edits · 1 delete · nothing has been written yet", $"The summary line was wrong: {batch.Summary}");
        var plans = batch.Changes.Select(c => session.Plan(c).Single().Sql).ToList();
        Require(plans[0] == "INSERT INTO \"cowboy_edits\".\"parcels\" (\"id\", \"label\", \"shipped\", \"tag\", \"weight\") VALUES (4, 'Bridle', '2024-03-05 08:00:00.000+0000', 0x0a0b, 1.25) IF NOT EXISTS" &&
            plans[1] == "UPDATE \"cowboy_edits\".\"parcels\" SET \"serial\" = 1, \"shipped\" = '2024-03-01 10:15:31.000+0000' WHERE \"id\" = 1 IF \"serial\" = 12345678901234567890 AND \"shipped\" = '2024-03-01 10:15:30.125+0000'" &&
            plans[4] == "UPDATE \"cowboy_edits\".\"legs\" SET \"crew\" = 'Bo' WHERE \"region\" = 'west' AND \"depot\" = 'alpha' IF \"crew\" = 'Ada'" &&
            plans[5] == "DELETE FROM \"cowboy_edits\".\"legs\" WHERE \"region\" = 'east' AND \"depot\" = 'beta' AND \"day\" = '2024-03-02' AND \"seq\" = 1 IF \"eta\" = null AND \"note\" = 'South'" &&
            plans[7] == "UPDATE \"cowboy_edits\".\"manifests\" SET \"dest\" = {street: 'x', zip: 2} WHERE \"id\" = 'm-2' IF \"dest\" = null AND \"tags\" = {'loose'}" &&
            session.Plan(batch.Changes[1]).Single().Review() == plans[1],
            $"The reviewed statements were not the ones that run:\n{string.Join("\n", plans)}");
        Require(session.ReviewValues(batch.Changes[1]).Contains("serial = 12345678901234567890 → 1", StringComparison.Ordinal) &&
            session.ApplyGuidance.StartsWith(session.Engine + " applies the changes one at a time", StringComparison.Ordinal), "The review's values or guidance were wrong.");
        Require(Json(plain, "label", "parcels", "id = 4") == "no row", "Staging wrote to the database.");
        await session.ApplyChanges(batch.Changes, token);
        Require(Json(plain, "label", "parcels", "id = 4") == "\"Bridle\"" && Json(plain, "tag", "parcels", "id = 4") == "\"0x0a0b\"" &&
            Json(plain, "serial", "parcels", "id = 1") == "1" && Json(plain, "shipped", "parcels", "id = 1") == "\"2024-03-01 10:15:31.000Z\"" &&
            Json(plain, "weight", "parcels", "id = 2") == "0.2" && Json(plain, "price", "parcels", "id = 2") is "5.50" or "5.5" && // ScyllaDB's toJson() drops trailing zeros
            Json(plain, "note", "legs", "region = 'west' AND depot = 'alpha' AND day = '2024-03-01' AND seq = 2") == "\"NE\"" &&
            Json(plain, "crew", "legs", "region = 'west' AND depot = 'alpha'") == "\"Bo\"" &&
            Json(plain, "note", "legs", "region = 'east' AND depot = 'beta' AND day = '2024-03-02' AND seq = 1") == "no row" &&
            Json(plain, "tags", "manifests", "id = 'm-1'") == "[\"cold\"]" && Json(plain, "dest", "manifests", "id = 'm-1'") == "{\"street\": \"3 Elm\", \"city\": \"Abilene\", \"zip\": 67410}" &&
            Json(plain, "dest", "manifests", "id = 'm-2'") == "{\"street\": \"x\", \"city\": null, \"zip\": 2}",
            "The applied batch did not write what was staged.");

        // Conflict: the second of three changes meets a row that changed since staging. The first stays written, the
        // second and third are not applied and stay staged.
        var spurs = await KeyOf(session, "parcels", r => (string)r["label"] == "O'Hara spurs", token);
        var lassoAgain = await KeyOf(session, "parcels", r => (string)r["label"] == "Lasso", token);
        var m1Again = await KeyOf(session, "manifests", r => (string)r["id"] == "m-1", token);
        var conflicted = new[]
        {
            await Stage(session, parcels, EngineChangeKind.Update, spurs, new() { ["fragile"] = "false" }, token),
            await Stage(session, parcels, EngineChangeKind.Update, lassoAgain, new() { ["label"] = "Lariat" }, token),
            await Stage(session, manifests, EngineChangeKind.Delete, m1Again, [], token)
        };
        plain.Execute("UPDATE parcels SET label = 'Lasso!' WHERE id = 2");
        var stopped = await Stops(() => session.ApplyChanges(conflicted, token), "A batch meeting a changed row");
        Require(stopped.Applied == 1 && stopped.Message.StartsWith("Change 2 of 3 (Update on parcels, id = 2) was not applied: the row changed or was deleted since it was staged (now label = Lasso!).", StringComparison.Ordinal) &&
            stopped.Message.EndsWith("The change before it was written and stays written. 2 unapplied changes stay staged.", StringComparison.Ordinal),
            $"The conflict message was wrong: {stopped.Message}");
        Require(Json(plain, "fragile", "parcels", "id = 3") == "false" && Json(plain, "label", "parcels", "id = 2") == "\"Lasso!\"" &&
            Json(plain, "id", "manifests", "id = 'm-1'") == "\"m-1\"", "The conflicting batch wrote past its conflict, or not the change before it.");
        // An insert whose key exists, and a delete of a row someone changed.
        var taken = await Stops(() => session.ApplyChanges([new EngineChange(EngineChangeKind.Insert, parcels, new Dictionary<string, string?> { ["id"] = "4", ["label"] = "Twin" }, [])], token), "An insert of an existing key");
        Require(taken.Applied == 0 && taken.Message.Contains("a row with this key already exists", StringComparison.Ordinal) && taken.Message.Contains("Nothing was written.", StringComparison.Ordinal),
            $"The existing-key insert message was wrong: {taken.Message}");
        plain.Execute("UPDATE manifests SET stops = [9] WHERE id = 'm-1'");
        var gone = await Stops(() => session.ApplyChanges([conflicted[2]], token), "A delete of a changed row");
        Require(gone.Applied == 0 && gone.Message.Contains("(now ", StringComparison.Ordinal) && gone.Message.Contains("stops = [9]", StringComparison.Ordinal) &&
            Json(plain, "id", "manifests", "id = 'm-1'") == "\"m-1\"", $"A delete of a changed row was not refused: {gone.Message}");

        // The reader can read the row but not write it: the permission message, nothing written.
        var reader = new CqlWorkspace(Derive(readerUri, null, null, "cowboy_edits"));
        var readerParcels = await reader.InspectEdits("parcels", token);
        var denied = await Stage(reader, readerParcels, EngineChangeKind.Update, await KeyOf(reader, "parcels", r => (string)r["label"] == "Bridle", token), new() { ["label"] = "Mine" }, token);
        var refused = await Stops(() => reader.ApplyChanges([denied], token), "Applying as the reader");
        Require(refused.Applied == 0 && refused.Message.StartsWith("This account can't write to the table parcels", StringComparison.Ordinal) &&
            refused.Message.Contains("Nothing was written.", StringComparison.Ordinal) && Json(plain, "label", "parcels", "id = 4") == "\"Bridle\"",
            $"The reader's batch was not refused with the permission message: {refused.Message}");

        // A batch holds at most 1,000 changes.
        var full = new EngineChangeBatch();
        for (int i = 0; i < EngineChangeBatch.Limit; i++) full.Add(new EngineChange(EngineChangeKind.Insert, parcels, new Dictionary<string, string?> { ["id"] = i.ToString() }, []));
        Require(full.Add(new EngineChange(EngineChangeKind.Insert, parcels, new Dictionary<string, string?>(), [])) is { } limit && limit.Contains("1,000"), "A batch took more than 1,000 changes.");

        Reset(plain);
        return "reviewed row edits";
    }
}
