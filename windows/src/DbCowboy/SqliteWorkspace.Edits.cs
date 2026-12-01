using Microsoft.Data.Sqlite;
using static SQLitePCL.raw;

namespace DbCowboy;

// Reviewed row edits for SQLite (README, SQLite). Every read keeps its read-only connection; only ApplyChanges opens
// the same file read-write, for one BEGIN IMMEDIATE transaction, and closes it again.
internal sealed partial class SqliteWorkspace : IEngineEditor
{
    static readonly string[] RowidNames = ["rowid", "_rowid_", "oid"];

    public string EngineName => "SQLite";
    public string Target => FilePath;

    public Task<EngineTableEdits> InspectEdits(string table, CancellationToken token) =>
        Task.Run(() => Read(token, database => InspectEdits(database, table)), token);

    static bool IsRowid(string name) => RowidNames.Contains(name);

    /// <summary>How a key column is named in SQL: the rowid by its bare name, any other column quoted.</summary>
    static string KeyTerm(EngineTableEdits table, string key) => table.Column(key) is null && IsRowid(key) ? key : Identifier(key);

    static EngineTableEdits InspectEdits(SqliteConnection database, string table)
    {
        string type = ""; bool withoutRowid = false;
        using (var command = Command(database, $"PRAGMA main.table_list({Identifier(table)})"))
        using (var rows = command.ExecuteReader())
            while (rows.Read())
                if (rows.GetString(0) == "main" && rows.GetString(1) == table) { type = rows.GetString(2); withoutRowid = rows.GetInt64(4) != 0; }
        var columns = new List<EngineColumn>();
        var primary = new List<(long Order, string Name)>();
        using (var command = Command(database, $"PRAGMA main.table_xinfo({Identifier(table)})"))
        using (var rows = command.ExecuteReader())
            while (rows.Read())
            {
                var hidden = rows.GetInt32(6);
                if (hidden == 1) continue;
                var name = rows.GetString(1);
                var declared = rows.GetString(2);
                var pk = rows.GetInt64(5);
                if (pk > 0) primary.Add((pk, name));
                columns.Add(new EngineColumn(name, declared.Length == 0 ? "any type" : declared, !rows.GetBoolean(3), hidden is 2 or 3,
                    !rows.IsDBNull(4), false));
            }
        // A rowid table's INTEGER PRIMARY KEY is its rowid: an insert may leave it out and SQLite picks the next one.
        if (!withoutRowid && primary.Count == 1 && columns.FindIndex(c => c.Name == primary[0].Name) is var at and >= 0 &&
            columns[at].Type.Equals("INTEGER", StringComparison.OrdinalIgnoreCase))
            columns[at] = columns[at] with { AutoIncrement = true };
        switch (type)
        {
            case "": return new(table, [], [], $"{table} is no longer in this file. Refresh the schema.", "");
            case "view": return new(table, columns, [], $"{table} is a view. Views are read-only here; edit the table it reads from.", "");
            case "virtual": return new(table, columns, [], $"{table} is a virtual table. Virtual tables are read-only here.", "");
            case "shadow": return new(table, columns, [], $"{table} holds the data of a virtual table, so it is read-only here.", "");
            case not "table": return new(table, columns, [], $"{table} is not a base table, so it is read-only here.", "");
        }
        if (withoutRowid) return new(table, columns, [.. primary.OrderBy(p => p.Order).Select(p => p.Name)], "", "");
        if (RowidNames.FirstOrDefault(name => !columns.Any(c => c.Name.Equals(name, StringComparison.OrdinalIgnoreCase))) is { } rowid)
            return new(table, columns, [rowid], "", "");
        return new(table, columns, [], "",
            $"Every name SQLite gives {table}'s rowid (rowid, _rowid_, oid) is also a column, so its rows can't be edited or deleted here. You can still stage inserts.");
    }

    static object? Typed(SqliteDataReader reader, int column) => sqlite3_column_type(reader.Handle!, column) switch
    {
        SQLITE_INTEGER => reader.GetInt64(column),
        SQLITE_FLOAT => reader.GetDouble(column),
        SQLITE_TEXT => reader.GetString(column),
        SQLITE_BLOB => sqlite3_column_blob(reader.Handle!, column).ToArray(),
        _ => null
    };

    public Task<EngineChange> SnapshotRow(EngineTableEdits table, EngineChangeKind kind, IReadOnlyList<object?> key, CancellationToken token) =>
        Task.Run(() => Read(token, database =>
        {
            if (!table.CanChangeRows) throw new InvalidOperationException(table.ChangeReason);
            if (key.Count != table.Key.Count) throw new InvalidOperationException("Read the table again before staging a change to this row.");
            var columns = table.Key.Concat(table.Columns.Select(c => c.Name).Where(n => !table.Key.Contains(n))).ToList();
            using var command = Command(database, "");
            var where = new List<string>();
            for (int i = 0; i < key.Count; i++)
            {
                command.Parameters.AddWithValue($"$k{i}", key[i] ?? DBNull.Value);
                where.Add($"{KeyTerm(table, table.Key[i])} IS $k{i}");
            }
            command.CommandText = $"SELECT {string.Join(", ", columns.Select(c => KeyTerm(table, c)))} FROM main.{Identifier(table.Table)} " +
                $"WHERE {string.Join(" AND ", where)} LIMIT 2";
            using var reader = command.ExecuteReader();
            if (!reader.Read()) throw new InvalidOperationException("This row is no longer in the table. Read the table again.");
            var original = columns.Select((name, i) => new KeyValuePair<string, object?>(name, Typed(reader, i))).ToList();
            if (reader.Read()) throw new InvalidOperationException("More than one row has this key. Read the table again.");
            return new EngineChange(kind, table, new Dictionary<string, string?>(), original);
        }), token);

    public string? CheckValue(EngineColumn column, string? value) =>
        column.Generated ? $"{column.Name} is a generated column and can't be assigned." : null;

    public IReadOnlyList<EngineStatement> Plan(EngineChange change)
    {
        var table = $"main.{Identifier(change.Table.Table)}";
        var parameters = new List<KeyValuePair<string, object?>>();
        string Parameter(object? value) { var name = "$p" + parameters.Count; parameters.Add(new(name, value)); return name; }
        string Assign(string column, string? value)
        {
            var info = change.Table.Column(column) ?? throw new InvalidOperationException($"{column} is no longer a column of {change.Table.Table}.");
            if (CheckValue(info, value) is { } problem) throw new InvalidOperationException(problem);
            // Typed text: the column's affinity decides how SQLite stores it.
            return Parameter(value);
        }
        string Where()
        {
            if (change.Original.Count == 0) throw new InvalidOperationException("An original row snapshot is required.");
            return string.Join(" AND ", change.Original.Select(pair =>
                change.Table.Key.Contains(pair.Key) && change.Table.Column(pair.Key) is null
                    ? $"{pair.Key} = {Parameter(pair.Value)}"
                    : $"{Identifier(pair.Key)} IS {Parameter(pair.Value)}"));
        }
        string sql = change.Kind switch
        {
            EngineChangeKind.Insert when change.Values.Count == 0 => $"INSERT INTO {table} DEFAULT VALUES",
            EngineChangeKind.Insert => $"INSERT INTO {table} ({string.Join(", ", change.Values.Keys.Select(Identifier))}) VALUES ({string.Join(", ", change.Values.Select(v => Assign(v.Key, v.Value)))})",
            EngineChangeKind.Update => $"UPDATE {table} SET {string.Join(", ", change.Values.Select(v => $"{Identifier(v.Key)} = {Assign(v.Key, v.Value)}"))} WHERE {Where()}",
            _ => $"DELETE FROM {table} WHERE {Where()}"
        };
        return [new EngineStatement(sql, parameters)];
    }

    public Task ApplyChanges(IReadOnlyList<EngineChange> changes, CancellationToken token) => Task.Run(() => Apply(changes, token), token);

    void Apply(IReadOnlyList<EngineChange> changes, CancellationToken token)
    {
        if (changes.Count == 0) return;
        if (changes.Count > EngineChangeBatch.Limit) throw new InvalidOperationException($"Apply at most {EngineChangeBatch.Limit:N0} changes in one batch.");
        token.ThrowIfCancellationRequested();
        RequireOriginalFile();
        if ((File.GetAttributes(FilePath) & FileAttributes.ReadOnly) != 0)
            throw new InvalidOperationException("The SQLite file is read-only, so the batch can't be applied. Nothing was written.");
        if (!DirectoryWritable(Path.GetDirectoryName(FilePath)!))
            throw new InvalidOperationException("The folder that holds the SQLite file isn't writable, and SQLite needs it for its journal, so the batch can't be applied. Nothing was written.");
        using var database = new SqliteConnection(new SqliteConnectionStringBuilder
        {
            DataSource = FilePath,
            Mode = SqliteOpenMode.ReadWrite,
            Cache = SqliteCacheMode.Private,
            Pooling = false,
            DefaultTimeout = 5
        }.ToString());
        database.Open();
        RequireOriginalFile();
        if (sqlite3_db_readonly(database.Handle!, "main") == 1)
            throw new InvalidOperationException("SQLite opened the file read-only (for example a WAL file on read-only storage), so the batch can't be applied. Nothing was written.");
        using (var setup = Command(database, "PRAGMA trusted_schema=OFF; PRAGMA busy_timeout=5000"))
            setup.ExecuteNonQuery();
        sqlite3_progress_handler(database.Handle!, 2_000, _ => token.IsCancellationRequested ? 1 : 0, null!);
        EngineChange? running = null;
        try
        {
            // BEGIN IMMEDIATE: the write lock is taken now, waiting up to 5 seconds for another writer.
            using var transaction = database.BeginTransaction(deferred: false);
            foreach (var staged in changes.Select(c => c.Table).DistinctBy(t => t.Table))
            {
                var now = InspectEdits(database, staged.Table);
                if (!now.Editable) throw new InvalidOperationException(now.ReadOnlyReason + " Nothing was written.");
                if (!staged.SameShape(now))
                    throw new InvalidOperationException($"{staged.Table} changed after the batch was staged. Discard the staged changes and read the table again. Nothing was written.");
            }
            foreach (var change in changes)
            {
                running = change;
                foreach (var statement in Plan(change))
                {
                    using var command = Command(database, statement.Sql);
                    command.Transaction = transaction;
                    foreach (var (name, value) in statement.Parameters) command.Parameters.AddWithValue(name, value ?? DBNull.Value);
                    var rows = command.ExecuteNonQuery();
                    if (rows != 1) throw new InvalidOperationException(EngineEdits.Mismatch(change, rows));
                }
            }
            running = null;
            token.ThrowIfCancellationRequested();
            transaction.Commit();
        }
        catch (SqliteException error) when (token.IsCancellationRequested) { throw new OperationCanceledException("Apply cancelled; the entire batch was rolled back.", error, token); }
        catch (SqliteException error) { throw new InvalidOperationException(Explain(error, running), error); }
    }

    static bool DirectoryWritable(string directory)
    {
        try
        {
            using var probe = new FileStream(Path.Combine(directory, $".dbcowboy-write-check-{Guid.NewGuid():N}"), FileMode.CreateNew,
                FileAccess.Write, FileShare.None, 1, FileOptions.DeleteOnClose);
            return true;
        }
        catch (Exception error) when (error is UnauthorizedAccessException or IOException) { return false; }
    }

    static string Explain(SqliteException error, EngineChange? change)
    {
        var table = change?.Table.Table ?? "the table";
        var what = change is null ? "The batch" : $"{change.Kind} on {table}";
        return error.SqliteErrorCode switch
        {
            SQLITE_BUSY or SQLITE_LOCKED => "Another connection was writing to the file for more than 5 seconds; the entire batch was rolled back.",
            SQLITE_READONLY or SQLITE_PERM or SQLITE_AUTH or SQLITE_CANTOPEN =>
                $"This account can't write to the table {table}; the entire batch was rolled back. ({error.Message})",
            _ => $"{what} failed: {error.Message} The entire batch was rolled back."
        };
    }
}
