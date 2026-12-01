using System.Data;
using MySqlConnector;

namespace DbCowboy;

// Reviewed row edits for MySQL and MariaDB (README, MySQL and MariaDB). Browsing stays in its read-only transaction;
// only ApplyChanges writes, on a connection of its own, in one transaction for the whole batch.
internal sealed partial class MySqlWorkspace : IEngineEditor
{
    static readonly HashSet<string> BinaryTypes = new(StringComparer.OrdinalIgnoreCase)
    {
        "binary", "varbinary", "tinyblob", "blob", "mediumblob", "longblob", "bit", "vector", "geometry", "point",
        "linestring", "polygon", "multipoint", "multilinestring", "multipolygon", "geometrycollection", "geomcollection"
    };
    static readonly HashSet<string> InexactTypes = new(StringComparer.OrdinalIgnoreCase) { "float", "double", "real" };

    string engineName = "MySQL";
    public string EngineName => engineName;
    public string Target => Identity;

    /// <summary>The form a value is captured and compared in: hexadecimal for binary columns, server text otherwise.</summary>
    static string TextForm(string expression, bool hex) =>
        hex ? $"HEX({expression})" : $"CAST({expression} AS CHAR CHARACTER SET utf8mb4)";

    /// <summary>A null-safe exact comparison with a captured value, in the form it was captured in.</summary>
    static string Matches(string expression, bool hex, string parameter) =>
        hex ? $"HEX({expression}) <=> {parameter}" : $"CAST({expression} AS CHAR CHARACTER SET utf8mb4) COLLATE utf8mb4_bin <=> {parameter}";

    public Task<EngineTableEdits> InspectEdits(string table, CancellationToken token) =>
        Read(token, (connection, transaction) => Inspect(connection, transaction, table, token));

    async Task<EngineTableEdits> Inspect(MySqlConnection connection, MySqlTransaction? transaction, string table, CancellationToken token)
    {
        await using (var version = new MySqlCommand("SELECT VERSION()", connection, transaction))
            engineName = ((string?)await version.ExecuteScalarAsync(token).ConfigureAwait(false) ?? "").Contains("MariaDB", StringComparison.OrdinalIgnoreCase) ? "MariaDB" : "MySQL";
        string type = "", engine = "", options = "";
        await using (var command = new MySqlCommand("""
            SELECT TABLE_TYPE, COALESCE(ENGINE, ''), COALESCE(CREATE_OPTIONS, '') FROM information_schema.TABLES
            WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(@table AS BINARY)
            """, connection, transaction))
        {
            command.Parameters.AddWithValue("@table", table);
            await using var reader = await command.ExecuteReaderAsync(token).ConfigureAwait(false);
            if (await reader.ReadAsync(token).ConfigureAwait(false)) { type = reader.GetString(0); engine = reader.GetString(1); options = reader.GetString(2); }
        }
        var columns = new List<EngineColumn>();
        await using (var command = new MySqlCommand("""
            SELECT COLUMN_NAME, COLUMN_TYPE, DATA_TYPE, IS_NULLABLE, COLUMN_DEFAULT IS NOT NULL, EXTRA FROM information_schema.COLUMNS
            WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(@table AS BINARY)
            ORDER BY ORDINAL_POSITION
            """, connection, transaction))
        {
            command.Parameters.AddWithValue("@table", table);
            await using var reader = await command.ExecuteReaderAsync(token).ConfigureAwait(false);
            while (await reader.ReadAsync(token).ConfigureAwait(false))
            {
                var extra = reader.IsDBNull(5) ? "" : reader.GetString(5);
                columns.Add(new EngineColumn(reader.GetString(0), reader.GetString(1), reader.GetString(3) == "YES",
                    extra.Contains("GENERATED", StringComparison.OrdinalIgnoreCase) && !extra.Contains("DEFAULT_GENERATED", StringComparison.OrdinalIgnoreCase),
                    reader.GetInt64(4) != 0 || extra.Contains("DEFAULT_GENERATED", StringComparison.OrdinalIgnoreCase),
                    extra.Contains("auto_increment", StringComparison.OrdinalIgnoreCase), BinaryTypes.Contains(reader.GetString(2))));
            }
        }
        if (type.Length == 0) return new(table, [], [], $"{table} is no longer in this database. Refresh the schema.", "");
        if (type.Contains("VIEW", StringComparison.OrdinalIgnoreCase))
            return new(table, columns, [], $"{table} is a view. Views are read-only here; edit the table it reads from.", "");
        if (type is not ("BASE TABLE" or "SYSTEM VERSIONED"))
            return new(table, columns, [], $"{table} is a {type.ToLowerInvariant()}, not a base table, so it is read-only here.", "");
        bool transactional = engine.Equals("InnoDB", StringComparison.OrdinalIgnoreCase) || engine.Equals("RocksDB", StringComparison.OrdinalIgnoreCase) ||
            (engine.Equals("Aria", StringComparison.OrdinalIgnoreCase) && options.Contains("transactional=1", StringComparison.OrdinalIgnoreCase));
        if (!transactional)
            return new(table, columns, [], $"{table} uses the {engine} storage engine, which can't roll back a batch, so it is read-only here. Row edits need a transactional engine such as InnoDB.", "");

        // The key: the PRIMARY KEY, else the first UNIQUE key whose columns are all NOT NULL (no expression parts).
        var indexes = new List<(string Name, string? Column)>();
        await using (var command = new MySqlCommand("""
            SELECT INDEX_NAME, COLUMN_NAME FROM information_schema.STATISTICS
            WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(@table AS BINARY) AND NON_UNIQUE = 0
            ORDER BY INDEX_NAME <> 'PRIMARY', INDEX_NAME, SEQ_IN_INDEX
            """, connection, transaction))
        {
            command.Parameters.AddWithValue("@table", table);
            await using var reader = await command.ExecuteReaderAsync(token).ConfigureAwait(false);
            while (await reader.ReadAsync(token).ConfigureAwait(false)) indexes.Add((reader.GetString(0), reader.IsDBNull(1) ? null : reader.GetString(1)));
        }
        foreach (var index in indexes.GroupBy(i => i.Name))
        {
            var names = index.Select(i => i.Column).ToList();
            if (names.Any(n => n is null || columns.FirstOrDefault(c => c.Name == n) is not { Nullable: false })) continue;
            return new(table, columns, names!, "", "");
        }
        return new(table, columns, [], "",
            $"{table} has no primary key or unique key on NOT NULL columns, so its rows can't be edited or deleted here. You can still stage inserts.");
    }

    /// <summary>The key columns the browse query appends (and the grid hides) so a row can be found again exactly.</summary>
    internal async Task<IReadOnlyList<(string Name, bool Hex)>> EditKey(MySqlConnection connection, MySqlTransaction transaction, string table, CancellationToken token)
    {
        var edits = await Inspect(connection, transaction, table, token).ConfigureAwait(false);
        return edits.Editable ? edits.Key.Select(k => (k, edits.Column(k)!.Hex)).ToList() : [];
    }

    public Task<EngineChange> SnapshotRow(EngineTableEdits table, EngineChangeKind kind, IReadOnlyList<object?> key, CancellationToken token) =>
        Read(token, async (connection, transaction) =>
        {
            if (!table.CanChangeRows) throw new InvalidOperationException(table.ChangeReason);
            if (key.Count != table.Key.Count) throw new InvalidOperationException("Read the table again before staging a change to this row.");
            var columns = table.Key.Concat(table.Columns.Select(c => c.Name).Where(n => !table.Key.Contains(n))).ToList();
            await using var command = new MySqlCommand("", connection, transaction);
            var where = new List<string>();
            for (int i = 0; i < table.Key.Count; i++)
            {
                var info = table.Column(table.Key[i])!;
                command.Parameters.AddWithValue($"@k{i}", key[i] ?? DBNull.Value);
                // The typed equality uses the key's index; the text form makes the match exact.
                if (!InexactTypes.Contains(info.Type.Split('(', ' ')[0])) where.Add(info.Hex ? $"{Quote(info.Name)} = UNHEX(@k{i})" : $"{Quote(info.Name)} = @k{i}");
                where.Add(Matches(Quote(info.Name), info.Hex, $"@k{i}"));
            }
            command.CommandText = $"SELECT {string.Join(", ", columns.Select(c => TextForm(Quote(c), table.Column(c)!.Hex)))} " +
                $"FROM {Quote(endpoint.Database)}.{Quote(table.Table)} WHERE {string.Join(" AND ", where)} LIMIT 2";
            var original = new List<KeyValuePair<string, object?>>();
            await using var reader = await command.ExecuteReaderAsync(token).ConfigureAwait(false);
            if (!await reader.ReadAsync(token).ConfigureAwait(false))
                throw new InvalidOperationException("This row is no longer in the table. Read the table again.");
            for (int i = 0; i < columns.Count; i++)
            {
                object? value = reader.IsDBNull(i) ? null : reader.GetString(i);
                if (value is string hex && table.Column(columns[i])!.Hex) value = Convert.FromHexString(hex);
                original.Add(new(columns[i], value));
            }
            if (await reader.ReadAsync(token).ConfigureAwait(false))
                throw new InvalidOperationException("More than one row has this key. Read the table again.");
            return new EngineChange(kind, table, new Dictionary<string, string?>(), original);
        });

    public string? CheckValue(EngineColumn column, string? value) =>
        column.Generated ? $"{column.Name} is a generated column and can't be assigned."
        : value is not null && column.Hex && !EngineEdits.TryHex(value, out _) ? $"{column.Name} is binary: type its bytes as hexadecimal digits, like CAFE01."
        : null;

    public IReadOnlyList<EngineStatement> Plan(EngineChange change)
    {
        var table = $"{Quote(endpoint.Database)}.{Quote(change.Table.Table)}";
        var parameters = new List<KeyValuePair<string, object?>>();
        string Parameter(object? value) { var name = "@p" + parameters.Count; parameters.Add(new(name, value)); return name; }
        string Assign(string column, string? value)
        {
            var info = change.Table.Column(column) ?? throw new InvalidOperationException($"{column} is no longer a column of {change.Table.Table}.");
            if (CheckValue(info, value) is { } problem) throw new InvalidOperationException(problem);
            if (value is not null && info.Hex) { EngineEdits.TryHex(value, out var hex); return $"UNHEX({Parameter(hex)})"; }
            return Parameter(value);
        }
        string Where()
        {
            if (change.Original.Count == 0) throw new InvalidOperationException("An original row snapshot is required.");
            var terms = new List<string>();
            // The key finds the row through its index; every column, key included, must still hold its original value.
            foreach (var key in change.Table.Key)
            {
                var info = change.Table.Column(key)!;
                if (InexactTypes.Contains(info.Type.Split('(', ' ')[0])) continue;
                var value = change.OriginalValue(key);
                terms.Add(info.Hex ? $"{Quote(key)} = UNHEX({Parameter(value is byte[] b ? Convert.ToHexString(b) : value)})" : $"{Quote(key)} = {Parameter(value)}");
            }
            foreach (var (column, value) in change.Original)
            {
                var hex = change.Table.Column(column)?.Hex == true;
                terms.Add(Matches(Quote(column), hex, Parameter(value is byte[] bytes ? Convert.ToHexString(bytes) : value)));
            }
            return string.Join(" AND ", terms);
        }
        string sql = change.Kind switch
        {
            EngineChangeKind.Insert when change.Values.Count == 0 => $"INSERT INTO {table} () VALUES ()",
            EngineChangeKind.Insert => $"INSERT INTO {table} ({string.Join(", ", change.Values.Keys.Select(Quote))}) VALUES ({string.Join(", ", change.Values.Select(v => Assign(v.Key, v.Value)))})",
            EngineChangeKind.Update => $"UPDATE {table} SET {string.Join(", ", change.Values.Select(v => $"{Quote(v.Key)} = {Assign(v.Key, v.Value)}"))} WHERE {Where()}",
            _ => $"DELETE FROM {table} WHERE {Where()}"
        };
        return [new EngineStatement(sql, parameters)];
    }

    MySqlConnectionStringBuilder WriteOptions() => new()
    {
        Server = endpoint.Host,
        Port = endpoint.Port,
        UserID = endpoint.User,
        Password = endpoint.Password,
        Database = endpoint.Database,
        SslMode = endpoint.Tls ? MySqlSslMode.VerifyFull : MySqlSslMode.None,
        Pooling = false,
        ConnectionTimeout = 8,
        DefaultCommandTimeout = 30,
        AllowZeroDateTime = true,
        // Found rows, not changed rows: an UPDATE that sets a value it already had still counts as matching its row.
        UseAffectedRows = false
    };

    public async Task ApplyChanges(IReadOnlyList<EngineChange> changes, CancellationToken token)
    {
        if (changes.Count == 0) return;
        if (changes.Count > EngineChangeBatch.Limit) throw new InvalidOperationException($"Apply at most {EngineChangeBatch.Limit:N0} changes in one batch.");
        await using var connection = new MySqlConnection(WriteOptions().ConnectionString);
        await connection.OpenAsync(token).ConfigureAwait(false);
        await using (var setup = new MySqlCommand("SET SESSION innodb_lock_wait_timeout = 5", connection))
            await setup.ExecuteNonQueryAsync(token).ConfigureAwait(false);
        await using (var version = new MySqlCommand("SELECT VERSION()", connection))
            if (((string?)await version.ExecuteScalarAsync(token).ConfigureAwait(false) ?? "").Contains("MariaDB", StringComparison.OrdinalIgnoreCase))
            {
                // MariaDB limits every statement; MySQL's max_execution_time covers only SELECT, so the command timeout does.
                await using var limit = new MySqlCommand("SET SESSION max_statement_time = 30", connection);
                await limit.ExecuteNonQueryAsync(token).ConfigureAwait(false);
            }
        await using var transaction = await connection.BeginTransactionAsync(IsolationLevel.RepeatableRead, token).ConfigureAwait(false);
        EngineChange? running = null;
        try
        {
            foreach (var staged in changes.Select(c => c.Table).DistinctBy(t => t.Table))
            {
                var now = await Inspect(connection, transaction, staged.Table, token).ConfigureAwait(false);
                if (!now.Editable) throw new InvalidOperationException(now.ReadOnlyReason + " Nothing was written.");
                if (!staged.SameShape(now))
                    throw new InvalidOperationException($"{staged.Table} changed after the batch was staged. Discard the staged changes and read the table again. Nothing was written.");
            }
            foreach (var change in changes)
            {
                running = change;
                foreach (var statement in Plan(change))
                {
                    await using var command = new MySqlCommand(statement.Sql, connection, transaction);
                    foreach (var (name, value) in statement.Parameters) command.Parameters.AddWithValue(name, value ?? DBNull.Value);
                    var rows = await command.ExecuteNonQueryAsync(token).ConfigureAwait(false);
                    if (rows != 1) throw new InvalidOperationException(EngineEdits.Mismatch(change, rows));
                }
            }
            running = null;
            await transaction.CommitAsync(token).ConfigureAwait(false);
        }
        catch (Exception error)
        {
            try { await transaction.RollbackAsync(CancellationToken.None).ConfigureAwait(false); } catch (Exception) { }
            if (error is MySqlException server) throw new InvalidOperationException(Explain(server, running), server);
            throw;
        }
    }

    static string Explain(MySqlException error, EngineChange? change)
    {
        var table = change?.Table.Table ?? "the table";
        var what = change is null ? "The batch" : $"{change.Kind} on {table}";
        return error.Number switch
        {
            1142 or 1143 or 1044 or 1045 or 1227 =>
                $"This account can't write to the table {table}; the entire batch was rolled back. ({error.Message})",
            1205 => $"{what} waited more than 5 seconds for a row another session has locked; the entire batch was rolled back.",
            1213 => $"{what} hit a deadlock with another session; the entire batch was rolled back.",
            1969 or 3024 => $"{what} took longer than the statement time limit; the entire batch was rolled back.",
            _ => $"{what} failed: {error.Message} The entire batch was rolled back."
        };
    }
}
