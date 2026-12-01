using System.Data;
using DbCowboy;
using MySqlConnector;

/// <summary>
/// Reviewed row edits on cowboy_edits (.github/fixtures/mysql-edits.sql), run when DBCOWBOY_TEST_EDITS=1. The writer's
/// address is the reader's with cowboy_writer / cowboy-mysql-writer and database cowboy_edits.
/// </summary>
static class MySqlEditChecks
{
    static void Require(bool condition, string detail)
    {
        if (!condition) throw new InvalidOperationException("Row edits: " + detail);
    }

    /// <summary>The reader's URI with another account and database.</summary>
    internal static string Derive(string readerUri, string? user, string? password, string database)
    {
        var uri = new UriBuilder(readerUri) { Path = "/" + database };
        if (user is not null) { uri.UserName = Uri.EscapeDataString(user); uri.Password = Uri.EscapeDataString(password ?? ""); }
        return uri.Uri.AbsoluteUri;
    }

    static MySqlConnection Plain(string uri)
    {
        var endpoint = MySqlWorkspace.Parse(uri);
        var connection = new MySqlConnection(new MySqlConnectionStringBuilder
        {
            Server = endpoint.Host, Port = endpoint.Port, UserID = endpoint.User, Password = endpoint.Password, Database = endpoint.Database,
            SslMode = MySqlSslMode.None, Pooling = false, AllowZeroDateTime = true
        }.ConnectionString);
        connection.Open();
        return connection;
    }

    static void Run(MySqlConnection connection, string sql)
    {
        using var command = new MySqlCommand(sql, connection);
        command.ExecuteNonQuery();
    }

    static string? Scalar(MySqlConnection connection, string sql)
    {
        using var command = new MySqlCommand(sql, connection);
        return command.ExecuteScalar() is { } value and not DBNull ? Convert.ToString(value, System.Globalization.CultureInfo.InvariantCulture) : null;
    }

    /// <summary>The fixture's rows again, through the writer (DELETE and INSERT: the writer has no DROP for TRUNCATE).</summary>
    static void Reset(MySqlConnection writer)
    {
        foreach (var table in new[] { "parcels", "routes", "badges", "loose_notes", "archive_log" }) Run(writer, $"DELETE FROM `{table}`");
        Run(writer, """
            INSERT INTO parcels (id,label,weight,price,shipped_at,meta,tag,note) VALUES
              (1,'Saddle',2.5,19.99,'2024-03-01 10:15:30.125','{"color": "brown", "sizes": [1, 2]}',X'00FF10',NULL),
              (2,'Lasso',0.1,5.00,'2024-03-02 08:00:00.000','{"length": 12}',X'CAFE','coiled'),
              (3,'Spurs',NULL,NULL,NULL,NULL,NULL,DEFAULT)
            """);
        Run(writer, "INSERT INTO routes VALUES (1,1,'North'),(1,2,'North east'),(2,1,'South')");
        Run(writer, "INSERT INTO badges VALUES ('B-1','Ada'),('B-2',NULL)");
        Run(writer, "INSERT INTO loose_notes VALUES ('first'),('second')");
        Run(writer, "INSERT INTO archive_log VALUES (1,'old')");
    }

    static async Task<object?[]> KeyOf(MySqlWorkspace session, string table, Func<DataRow, bool> pick, CancellationToken token)
    {
        var browsed = await session.Browse(new MySqlWorkspace.Relation(table, "BASE TABLE", "InnoDB"), 0, token);
        Require(browsed.Keys is not null, $"{table} was browsed without its row keys.");
        var row = browsed.Table.Rows.Cast<DataRow>().Single(pick);
        return browsed.Keys![row];
    }

    static async Task<EngineChange> Stage(MySqlWorkspace session, EngineTableEdits table, EngineChangeKind kind, object?[] key,
        Dictionary<string, string?> values, CancellationToken token) =>
        (await session.SnapshotRow(table, kind, key, token)) with { Values = values };

    static async Task ExpectFailure(Func<Task> action, string expected, string what)
    {
        try { await action(); }
        catch (InvalidOperationException error) when (error.Message.Contains(expected, StringComparison.Ordinal)) { return; }
        catch (InvalidOperationException error) { throw new InvalidOperationException($"Row edits: {what} failed with the wrong message: {error.Message}"); }
        throw new InvalidOperationException($"Row edits: {what} did not fail.");
    }

    public static async Task<string> RunAll(string readerUri)
    {
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(90));
        var token = deadline.Token;
        var writerUri = Derive(readerUri, "cowboy_writer", "cowboy-mysql-writer", "cowboy_edits");
        var readerEdits = Derive(readerUri, null, null, "cowboy_edits");
        using var writer = Plain(writerUri);
        Reset(writer);
        var session = new MySqlWorkspace(writerUri);
        var catalog = await session.Discover(token);
        Require(catalog.Relations.Select(r => r.Name).Order(StringComparer.Ordinal)
            .SequenceEqual(["archive_log", "badges", "loose_notes", "parcel_labels", "parcels", "routes"]), "cowboy_edits is not the fixture's database.");

        // What can be edited, and why not.
        var parcels = await session.InspectEdits("parcels", token);
        var routes = await session.InspectEdits("routes", token);
        var badges = await session.InspectEdits("badges", token);
        var loose = await session.InspectEdits("loose_notes", token);
        var myisam = await session.InspectEdits("archive_log", token);
        var view = await session.InspectEdits("parcel_labels", token);
        Require(parcels is { Editable: true, CanInsert: true, CanChangeRows: true } && parcels.Key.SequenceEqual(["id"]) &&
            parcels.Column("id") is { AutoIncrement: true, Optional: true } && parcels.Column("label") is { Optional: false, Generated: false } &&
            parcels.Column("note") is { HasDefault: true } && parcels.Column("tag") is { Hex: true } && parcels.Column("meta") is { Hex: false } &&
            parcels.GeneratedColumns.Select(c => c.Name).SequenceEqual(["label_upper", "label_length"]),
            "parcels' key, auto_increment, default, binary or generated columns were read wrongly.");
        Require(routes.Key.SequenceEqual(["zone", "code"]) && badges.Key.SequenceEqual(["code"]) && badges.CanChangeRows,
            "The composite primary key or the UNIQUE NOT NULL key was not used.");
        Require(loose is { Editable: true, CanInsert: true, CanChangeRows: false } && loose.ChangeReason.Contains("no primary key or unique key"),
            $"A table without a key was not limited to inserts: {loose.ChangeReason}");
        Require(!myisam.Editable && myisam.ReadOnlyReason.Contains("MyISAM") && !myisam.CanInsert, $"The MyISAM table was not refused: {myisam.ReadOnlyReason}");
        Require(!view.Editable && view.ReadOnlyReason.Contains("is a view"), $"The view was not refused: {view.ReadOnlyReason}");
        await ExpectFailure(() => session.SnapshotRow(myisam, EngineChangeKind.Delete, [1], token), "MyISAM", "Staging on the MyISAM table");
        Require(session.CheckValue(parcels.Column("label_upper")!, "X")!.Contains("generated column") &&
            session.CheckValue(parcels.Column("tag")!, "zz") is not null && session.CheckValue(parcels.Column("tag")!, "0a0b") is null,
            "A generated column was assignable, or a binary value was not checked as hexadecimal.");
        try
        {
            session.Plan(new EngineChange(EngineChangeKind.Insert, parcels, new Dictionary<string, string?> { ["label"] = "x", ["label_length"] = "3" }, []));
            throw new InvalidOperationException("Row edits: a generated column was assigned.");
        }
        catch (InvalidOperationException error) when (error.Message.Contains("generated column")) { }

        // Browsing keeps each row's key beside the grid, not in it.
        var browsedParcels = await session.Browse(catalog.Relations.Single(r => r.Name == "parcels"), 0, token);
        Require(browsedParcels.Keys is { Count: 3 } && browsedParcels.Table.Columns.Cast<DataColumn>().All(c => !c.ColumnName.StartsWith("__dbcowboy", StringComparison.Ordinal)) &&
            browsedParcels.Keys[browsedParcels.Table.Rows[1]].SequenceEqual(["2"]), "Browsed rows did not carry their keys beside the grid.");
        Require((await session.Browse(catalog.Relations.Single(r => r.Name == "archive_log"), 0, token)).Keys is null &&
            (await session.Browse(catalog.Relations.Single(r => r.Name == "parcel_labels"), 0, token)).Keys is null, "A read-only table carried row keys.");

        // A batch across two tables (and the unique-key table): insert with auto_increment and binary, an update whose
        // originals are float, datetime, JSON and binary (no false conflict), an update to the value a row already has
        // (found rows), a composite-key delete and update.
        var lasso = await KeyOf(session, "parcels", r => (string)r["label"] == "Lasso", token);
        var saddle = await KeyOf(session, "parcels", r => (string)r["label"] == "Saddle", token);
        var northEast = await KeyOf(session, "routes", r => (string)r["name"] == "North east", token);
        var south = await KeyOf(session, "routes", r => (string)r["name"] == "South", token);
        var badge = await KeyOf(session, "badges", r => (string)r["code"] == "B-2", token);
        var batch = new EngineChangeBatch();
        Require(batch.Add(new EngineChange(EngineChangeKind.Insert, parcels,
            new Dictionary<string, string?> { ["label"] = "Bridle", ["weight"] = "1.25", ["meta"] = """{"a": 1}""", ["tag"] = "0a0b" }, [])) is null, "An insert was not staged.");
        var lassoEdit = await Stage(session, parcels, EngineChangeKind.Update, lasso, new() { ["note"] = "rope" }, token);
        Require(lassoEdit.OriginalValue("weight") as string == "0.1" && lassoEdit.OriginalValue("shipped_at") as string == "2024-03-02 08:00:00.000" &&
            lassoEdit.OriginalValue("tag") is byte[] { Length: 2 } tag && tag[0] == 0xCA && lassoEdit.Original[0].Key == "id",
            $"The original row was not captured in server text form: {lassoEdit.ReviewOriginal()}");
        Require(batch.Add(lassoEdit) is null && batch.Add(lassoEdit with { Values = new Dictionary<string, string?> { ["note"] = "again" } }) is not null,
            "A row with a pending edit could be staged again.");
        Require(batch.Add(await Stage(session, parcels, EngineChangeKind.Update, saddle, new() { ["label"] = "Saddle" }, token)) is null &&
            batch.Add(await Stage(session, routes, EngineChangeKind.Delete, northEast, [], token)) is null &&
            batch.Add(await Stage(session, routes, EngineChangeKind.Update, south, new() { ["name"] = "South west" }, token)) is null &&
            batch.Add(await Stage(session, badges, EngineChangeKind.Update, badge, new() { ["holder"] = "Grace" }, token)) is null,
            "The batch was not staged.");
        Require(batch.Summary == "6 pending changes · 1 insert · 4 edits · 1 delete · nothing has been written yet", $"The summary line was wrong: {batch.Summary}");
        var plan = session.Plan(batch.Changes[1]).Single();
        Require(plan.Sql.StartsWith("UPDATE `cowboy_edits`.`parcels` SET `note` = @p0 WHERE `id` = @p1 AND CAST(`id` AS CHAR CHARACTER SET utf8mb4) COLLATE utf8mb4_bin <=> @p2", StringComparison.Ordinal) &&
            plan.Sql.Contains("HEX(`tag`) <=> @") && plan.Parameters[0].Value as string == "rope" && plan.Review().Contains("@p0 = \"rope\""),
            $"The reviewed statement was not the one that runs: {plan.Sql}");
        var insertPlan = session.Plan(batch.Changes[0]).Single();
        Require(insertPlan.Sql == "INSERT INTO `cowboy_edits`.`parcels` (`label`, `weight`, `meta`, `tag`) VALUES (@p0, @p1, @p2, UNHEX(@p3))" &&
            insertPlan.Parameters[3].Value as string == "0A0B", $"The insert statement was wrong: {insertPlan.Sql}");
        Require(Scalar(writer, "SELECT note FROM parcels WHERE id = 2") == "coiled", "Staging wrote to the database.");
        await session.ApplyChanges(batch.Changes, token);
        Require(Scalar(writer, "SELECT CONCAT_WS('|', HEX(tag), CAST(weight AS CHAR), label_upper, label_length, note) FROM parcels WHERE label = 'Bridle'") == "0A0B|1.25|BRIDLE|6|none" &&
            Scalar(writer, "SELECT note FROM parcels WHERE id = 2") == "rope" && Scalar(writer, "SELECT label FROM parcels WHERE id = 1") == "Saddle" &&
            Scalar(writer, "SELECT COUNT(*) FROM routes WHERE zone = 1 AND code = 2") == "0" && Scalar(writer, "SELECT name FROM routes WHERE zone = 2 AND code = 1") == "South west" &&
            Scalar(writer, "SELECT holder FROM badges WHERE code = 'B-2'") == "Grace",
            "The applied batch did not write what was staged.");

        // Conflict: a row changes between staging and apply, so the whole batch rolls back and nothing is written.
        var spurs = await KeyOf(session, "parcels", r => (string)r["label"] == "Spurs", token);
        var north = await KeyOf(session, "routes", r => (string)r["name"] == "North", token);
        var conflicted = new[]
        {
            await Stage(session, parcels, EngineChangeKind.Update, spurs, new() { ["note"] = "shiny" }, token),
            await Stage(session, routes, EngineChangeKind.Update, north, new() { ["name"] = "Due north" }, token)
        };
        Run(writer, "UPDATE routes SET name = 'North!' WHERE zone = 1 AND code = 1");
        await ExpectFailure(() => session.ApplyChanges(conflicted, token), "a row may have changed; the entire batch was rolled back", "A conflicting batch");
        Require(Scalar(writer, "SELECT note FROM parcels WHERE label = 'Spurs'") == "none" && Scalar(writer, "SELECT name FROM routes WHERE zone = 1 AND code = 1") == "North!",
            "A conflicting batch wrote part of itself.");

        // The reader can read the row but not write it: the permission message, nothing written.
        var reader = new MySqlWorkspace(readerEdits);
        var readerParcels = await reader.InspectEdits("parcels", token);
        var denied = await Stage(reader, readerParcels, EngineChangeKind.Update, await KeyOf(reader, "parcels", r => (string)r["label"] == "Spurs", token), new() { ["note"] = "mine" }, token);
        await ExpectFailure(() => reader.ApplyChanges([denied], token), "can't write to the table", "Applying as the reader");
        Require(Scalar(writer, "SELECT note FROM parcels WHERE label = 'Spurs'") == "none", "The reader's batch wrote something.");

        // A batch holds at most 1,000 changes.
        var full = new EngineChangeBatch();
        for (int i = 0; i < EngineChangeBatch.Limit; i++) full.Add(new EngineChange(EngineChangeKind.Insert, loose, new Dictionary<string, string?> { ["body"] = "n" }, []));
        Require(full.Add(new EngineChange(EngineChangeKind.Insert, loose, new Dictionary<string, string?>(), [])) is { } limit && limit.Contains("1,000"),
            "A batch took more than 1,000 changes.");

        Reset(writer);
        return "reviewed row edits";
    }
}
