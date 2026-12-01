using System.Data;
using System.Globalization;
using System.Text.RegularExpressions;
using MySqlConnector;

namespace DbCowboy;

internal sealed partial class MySqlWorkspace
{
    const int pageSize = 100;
    const int resultLimit = 2_000;
    internal sealed record Endpoint(string Host, uint Port, string Database, string User, string Password, bool Tls);
    internal sealed record Relation(string Name, string Kind, string Engine)
    {
        public bool HasVersionHistory => Kind == "SYSTEM VERSIONED";
        public bool HasTableMetadata => Kind is "BASE TABLE" or "SYSTEM VERSIONED";
        public override string ToString() => $"{Name} · {Kind}";
    }
    internal sealed record Overview(string Engine, string Version, IReadOnlyList<Relation> Relations);
    internal sealed record Result(DataTable Table, bool More)
    {
        /// <summary>For browsed rows of an editable table: each row's key in the form row edits find it by.</summary>
        public IReadOnlyDictionary<DataRow, object?[]>? Keys { get; init; }
    }
    internal sealed record VersionPair(int Newer, int Older, string Changes);
    internal sealed record History(Result Preview, IReadOnlyList<VersionPair> Pairs)
    {
        public DataTable Difference(VersionPair pair)
        {
            var result = new DataTable { Locale = CultureInfo.InvariantCulture };
            foreach (var title in new[] { "Column", "Older value", "Newer value", "Preview" }) result.Columns.Add(title, typeof(string));
            var oldRow = Preview.Table.Rows[pair.Older];
            var newRow = Preview.Table.Rows[pair.Newer];
            for (int column = 0; column < pair.Changes.Length; column++)
                if (pair.Changes[column] == '1')
                    result.Rows.Add(Preview.Table.Columns[column].ColumnName, oldRow[column], newRow[column],
                        Equals(oldRow[column], newRow[column]) ? "Changed beyond this preview" : "");
            return result;
        }
    }

    readonly Endpoint endpoint;
    public string Identity => $"{(endpoint.Host.Contains(':') ? $"[{endpoint.Host}]" : endpoint.Host)}:{endpoint.Port}/{endpoint.Database}";

    public MySqlWorkspace(string address) { endpoint = Parse(address); }

    internal static Endpoint Parse(string address)
    {
        if (!Uri.TryCreate(address, UriKind.Absolute, out var uri) || uri.Scheme is not ("mysql" or "mariadb") ||
            uri.HostNameType == UriHostNameType.Unknown || uri.Port == 0 || uri.Fragment.Length != 0 ||
            uri.Query is not ("" or "?tls=verify-full" or "?tls=disable"))
            throw new ArgumentException("Use a mysql:// or mariadb:// URI with an optional TLS setting.");
        var credentials = uri.UserInfo.Split(':', 2);
        var user = Uri.UnescapeDataString(credentials[0]);
        var password = credentials.Length == 2 ? Uri.UnescapeDataString(credentials[1]) : "";
        var path = uri.AbsolutePath;
        var name = path.StartsWith('/') ? Uri.UnescapeDataString(path[1..]) : "";
        if (name.Length == 0 || user.Length == 0 || name.Contains('/') || name.Contains('\0') || user.Contains('\0') || password.Contains('\0'))
            throw new ArgumentException("Include one valid database name and username in the URI.");
        if (uri.Query == "?tls=disable" && !uri.IsLoopback)
            throw new ArgumentException("Use verified TLS for a remote MySQL or MariaDB server.");
        return new Endpoint(uri.IdnHost.Trim('[', ']'), (uint)(uri.Port < 0 ? 3306 : uri.Port), name, user, password,
            uri.Query == "?tls=verify-full" || !uri.IsLoopback);
    }

    /// <summary>The address to save, checked by <see cref="Parse"/>, and the password it carried.</summary>
    internal static (string Address, string Password) SplitPassword(string address)
    {
        address = address.Trim();
        return (EngineAddress.WithoutPassword(address), Parse(address).Password);
    }

    public Task<Overview> Discover(CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        await using var command = Command(connection, transaction,
            """
            SELECT table_name, table_type, COALESCE(engine, '')
            FROM information_schema.tables
            WHERE table_schema = @database
            ORDER BY table_type, table_name
            """);
        command.Parameters.AddWithValue("@database", endpoint.Database);
        var relations = new List<Relation>();
        await using (var reader = await command.ExecuteReaderAsync(token).ConfigureAwait(false))
            while (await reader.ReadAsync(token).ConfigureAwait(false))
                relations.Add(new Relation(reader.GetString(0), reader.GetString(1), reader.GetString(2)));
        await using var versionCommand = Command(connection, transaction, "SELECT VERSION()");
        var version = (string?)await versionCommand.ExecuteScalarAsync(token).ConfigureAwait(false) ?? connection.ServerVersion;
        var engine = version.Contains("MariaDB", StringComparison.OrdinalIgnoreCase) ? "MariaDB" : "MySQL";
        return new Overview(engine, version, relations);
    });

    public Task<Result> Structure(Relation relation, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        await using var command = Command(connection, transaction,
            """
            SELECT column_name AS `Column`, column_type AS `Type`, is_nullable AS `Nullable`,
                   column_default AS `Default`, column_key AS `Key`, extra AS `Extra`,
                   generation_expression AS `Expression`
            FROM information_schema.columns
            WHERE table_schema = @database AND table_name = @table
            ORDER BY ordinal_position
            """);
        command.Parameters.AddWithValue("@database", endpoint.Database);
        command.Parameters.AddWithValue("@table", relation.Name);
        return await Materialize(command, resultLimit, token).ConfigureAwait(false);
    });

    public Task<Result> Browse(Relation relation, int page, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        if (page < 0) throw new ArgumentOutOfRangeException(nameof(page));
        var keys = new List<string>();
        await using (var keyCommand = Command(connection, transaction,
            """
            SELECT column_name FROM information_schema.statistics
            WHERE table_schema = @database AND table_name = @table AND index_name = 'PRIMARY'
            ORDER BY seq_in_index
            """))
        {
            keyCommand.Parameters.AddWithValue("@database", endpoint.Database);
            keyCommand.Parameters.AddWithValue("@table", relation.Name);
            await using var reader = await keyCommand.ExecuteReaderAsync(token).ConfigureAwait(false);
            while (await reader.ReadAsync(token).ConfigureAwait(false)) keys.Add(Quote(reader.GetString(0)));
        }
        // Row edits find a row again by its key in server text form, so the key is read that way too, after the
        // table's own columns, and kept beside the grid instead of in it.
        var editKey = relation.HasTableMetadata ? await EditKey(connection, transaction, relation.Name, token).ConfigureAwait(false) : [];
        if (keys.Count == 0) keys.AddRange(editKey.Select(k => Quote(k.Name)));
        var order = keys.Count == 0 ? "" : $" ORDER BY {string.Join(", ", keys)}";
        var hidden = string.Concat(editKey.Select((k, i) => $", {TextForm("t." + Quote(k.Name), k.Hex)} AS `__dbcowboy_key{i}`"));
        await using var command = Command(connection, transaction,
            $"SELECT t.*{hidden} FROM {Quote(endpoint.Database)}.{Quote(relation.Name)} AS t{order} LIMIT @limit OFFSET @offset");
        command.Parameters.AddWithValue("@limit", pageSize + 1);
        command.Parameters.AddWithValue("@offset", (long)page * pageSize);
        return await Materialize(command, pageSize, token, editKey.Count).ConfigureAwait(false);
    });

    public Task<Result> Indexes(Relation relation, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        await using var command = Command(connection, transaction, $"SHOW INDEX FROM {Quote(endpoint.Database)}.{Quote(relation.Name)}");
        return await Materialize(command, resultLimit, token).ConfigureAwait(false);
    });

    public Task<Result> ForeignKeys(Relation relation, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        await using var command = Command(connection, transaction, """
            SELECT k.constraint_name AS `Constraint`, k.ordinal_position AS `Position`, k.column_name AS `Column`,
                   k.referenced_table_schema AS `Target schema`, k.referenced_table_name AS `Target table`,
                   k.referenced_column_name AS `Target column`, r.update_rule AS `On update`, r.delete_rule AS `On delete`
            FROM information_schema.key_column_usage k
            LEFT JOIN information_schema.referential_constraints r
              ON CAST(r.constraint_schema AS BINARY) = CAST(k.constraint_schema AS BINARY)
             AND CAST(r.table_name AS BINARY) = CAST(k.table_name AS BINARY)
             AND CAST(r.constraint_name AS BINARY) = CAST(k.constraint_name AS BINARY)
            WHERE CAST(k.table_schema AS BINARY) = CAST(DATABASE() AS BINARY)
              AND CAST(k.table_name AS BINARY) = CAST(@table AS BINARY) AND k.referenced_table_name IS NOT NULL
            ORDER BY CAST(k.constraint_name AS BINARY), k.ordinal_position
            LIMIT 2001
            """);
        command.Parameters.AddWithValue("@table", relation.Name);
        return await Materialize(command, resultLimit, token).ConfigureAwait(false);
    });

    public Task<Result> Query(string source, bool plan, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        await using var mode = Command(connection, transaction, "SELECT @@SESSION.sql_mode");
        var sqlMode = (string?)await mode.ExecuteScalarAsync(token).ConfigureAwait(false) ?? "";
        ValidateQuery(source, sqlMode);
        await using var command = Command(connection, transaction, plan ? $"EXPLAIN FORMAT=JSON {source}" : source);
        return await Materialize(command, resultLimit, token).ConfigureAwait(false);
    });

    public Task<History> VersionHistory(Relation relation, CancellationToken token)
    {
        if (!relation.HasVersionHistory) throw new ArgumentException("Select a MariaDB system-versioned table.");
        return Read(token, async (connection, transaction) =>
        {
            var table = $"{Quote(endpoint.Database)}.{Quote(relation.Name)}";
            var period = await ReadSystemPeriod(connection, transaction, table, relation.Name, token).ConfigureAwait(false);
            await using var columns = Command(connection, transaction, """
                SELECT COLUMN_NAME FROM information_schema.columns
                WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(@name AS BINARY)
                  AND EXTRA NOT LIKE '%INVISIBLE%'
                ORDER BY ORDINAL_POSITION
                """);
            columns.Parameters.AddWithValue("@name", relation.Name);
            var fields = new List<string>();
            await using (var reader = await columns.ExecuteReaderAsync(token).ConfigureAwait(false))
            {
                while (await reader.ReadAsync(token).ConfigureAwait(false))
                {
                    var name = reader.GetString(0);
                    if (!name.Equals(period.Start, StringComparison.OrdinalIgnoreCase) &&
                        !name.Equals(period.End, StringComparison.OrdinalIgnoreCase)) fields.Add(name);
                }
            }
            var start = "t." + Quote(period.Start);
            var end = "t." + Quote(period.End);
            var keys = new List<int>();
            await using (var command = Command(connection, transaction, """
                SELECT COLUMN_NAME FROM information_schema.statistics
                WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY)
                  AND CAST(TABLE_NAME AS BINARY) = CAST(@name AS BINARY) AND INDEX_NAME = 'PRIMARY'
                ORDER BY SEQ_IN_INDEX
                """))
            {
                command.Parameters.AddWithValue("@name", relation.Name);
                await using var reader = await command.ExecuteReaderAsync(token).ConfigureAwait(false);
                while (await reader.ReadAsync(token).ConfigureAwait(false))
                {
                    var name = reader.GetString(0);
                    if (name.Equals(period.Start, StringComparison.OrdinalIgnoreCase) || name.Equals(period.End, StringComparison.OrdinalIgnoreCase)) continue;
                    keys.Add(fields.FindIndex(field => field.Equals(name, StringComparison.OrdinalIgnoreCase)));
                }
            }
            if (keys.Count == 0 || keys.Contains(-1) || fields.Count > 4000)
            {
                var projection = fields.Select(name => "t." + Quote(name)).Append($"{start} AS 'Valid from'").Append($"{end} AS 'Valid until'");
                await using var simple = Command(connection, transaction,
                    $"SELECT {string.Join(", ", projection)} FROM {table} FOR SYSTEM_TIME ALL AS t ORDER BY {start} DESC, {end} DESC LIMIT 101");
                return new History(await Materialize(simple, 100, token).ConfigureAwait(false), []);
            }
            var source = fields.Select((name, index) => $"t.{Quote(name)} AS v{index}")
                .Append($"{start} AS period_start").Append($"{end} AS period_end");
            var order = "period_start DESC, period_end DESC, " + string.Join(", ", keys.Select(index => $"CAST(v{index} AS BINARY)"));
            var sourceOrder = $"{start} DESC, {end} DESC, " + string.Join(", ", keys.Select(index => $"CAST(t.{Quote(fields[index])} AS BINARY)"));
            var partition = string.Join(", ", keys.Select(index => $"CAST(numbered.v{index} AS BINARY)"));
            var output = fields.Select((name, index) => $"v{index} AS {Quote(name)}")
                .Append("period_start AS 'Valid from'").Append("period_end AS 'Valid until'");
            var flags = string.Join(", ", fields.Select((_, index) =>
                $"IF(CAST(v{index} AS BINARY) <=> LEAD(CAST(v{index} AS BINARY)) OVER versions_of_key, '0', '1')"));
            await using var history = Command(connection, transaction, $"""
                WITH preview AS (
                    SELECT {string.Join(", ", source)}
                    FROM {table} FOR SYSTEM_TIME ALL AS t ORDER BY {sourceOrder} LIMIT 101
                ), numbered AS (
                    SELECT preview.*, ROW_NUMBER() OVER (ORDER BY {order}) AS row_number_in_preview FROM preview
                )
                SELECT {string.Join(", ", output)},
                       LEAD(numbered.row_number_in_preview) OVER versions_of_key AS older_row, CONCAT({flags}) AS changed_fields
                FROM numbered
                WINDOW versions_of_key AS (PARTITION BY {partition} ORDER BY numbered.row_number_in_preview)
                ORDER BY numbered.row_number_in_preview
                """);
            var preview = await Materialize(history, 100, token).ConfigureAwait(false);
            var pairs = new List<VersionPair>();
            for (int index = 0; index < preview.Table.Rows.Count; index++)
            {
                var row = preview.Table.Rows[index];
                if (row[fields.Count + 2] is string older && int.TryParse(older, out int number) &&
                    number > index + 1 && number <= preview.Table.Rows.Count &&
                    row[fields.Count + 3] is string changes && changes.Length == fields.Count)
                    pairs.Add(new(index, number - 1, changes));
            }
            preview.Table.Columns.RemoveAt(fields.Count + 3);
            preview.Table.Columns.RemoveAt(fields.Count + 2);
            return new History(preview, pairs);
        });
    }

    static async Task<(string Start, string End)> ReadSystemPeriod(MySqlConnection connection,
        MySqlTransaction transaction, string table, string name, CancellationToken token)
    {
        try
        {
            await using var metadata = Command(connection, transaction, """
                SELECT COLUMN_NAME, IS_SYSTEM_TIME_PERIOD_START, IS_SYSTEM_TIME_PERIOD_END
                FROM information_schema.columns
                WHERE CAST(TABLE_SCHEMA AS BINARY) = CAST(DATABASE() AS BINARY) AND CAST(TABLE_NAME AS BINARY) = CAST(@name AS BINARY)
                  AND (IS_SYSTEM_TIME_PERIOD_START = 'YES' OR IS_SYSTEM_TIME_PERIOD_END = 'YES')
                """);
            metadata.Parameters.AddWithValue("@name", name);
            await using var reader = await metadata.ExecuteReaderAsync(token).ConfigureAwait(false);
            string? start = null, end = null;
            while (await reader.ReadAsync(token).ConfigureAwait(false))
            {
                if (reader.GetString(1) == "YES") start = reader.GetString(0);
                if (reader.GetString(2) == "YES") end = reader.GetString(0);
            }
            if (start is not null && end is not null) return (start, end);
            if (start is not null || end is not null)
                throw new InvalidOperationException("This account cannot read both system-period columns.");
        }
        catch (MySqlException error) when (error.Number == 1054)
        {
            // MariaDB before 11.4 does not expose the period flags.
        }

        // The absence of visible period flags also occurs with column-level grants.
        try
        {
            await using var definition = Command(connection, transaction, $"SHOW CREATE TABLE {table}");
            await using var reader = await definition.ExecuteReaderAsync(token).ConfigureAwait(false);
            if (!await reader.ReadAsync(token).ConfigureAwait(false))
                throw new InvalidOperationException("MariaDB did not return the versioned table definition.");
            return LegacySystemPeriod(reader.GetString(1));
        }
        catch (MySqlException error) when (error.Number is 1044 or 1142 or 1143)
        {
            throw new InvalidOperationException("This account cannot verify the system-period columns.", error);
        }
    }

    static readonly Regex SystemPeriod = new(
        "^[ \t]*PERIOD[ \t]+FOR[ \t]+SYSTEM_TIME[ \t]*\\([ \t]*(" + PeriodIdentifier +
        ")[ \t]*,[ \t]*(" + PeriodIdentifier + ")[ \t]*\\)[ \t]*,?[ \t]*\\r?$",
        RegexOptions.IgnoreCase | RegexOptions.Multiline | RegexOptions.CultureInvariant);
    const string PeriodIdentifier = """(?:\x60(?:[^\x60\r\n]|\x60\x60){1,128}\x60|"(?:[^"\r\n]|""){1,128}"|[^\x60"\s,()]{1,128})""";

    static (string, string) LegacySystemPeriod(string ddl)
    {
        var match = SystemPeriod.Match(ddl);
        static string Unquote(string value) => value[0] is '\x60' or '"'
            ? value[1..^1].Replace(new string(value[0], 2), value[..1], StringComparison.Ordinal)
            : value;
        if (!match.Success && ddl.Contains("PERIOD FOR SYSTEM_TIME", StringComparison.OrdinalIgnoreCase))
            throw new InvalidOperationException("MariaDB returned an unrecognized system-period definition.");
        return match.Success ? (Unquote(match.Groups[1].Value), Unquote(match.Groups[2].Value)) : ("ROW_START", "ROW_END");
    }

    public Task<Result> StatementDigests(CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        try
        {
            await using var enabled = Command(connection, transaction, "SELECT @@performance_schema");
            var state = Convert.ToString(await enabled.ExecuteScalarAsync(token).ConfigureAwait(false), CultureInfo.InvariantCulture);
            if (state is not ("1" or "ON" or "True"))
                throw new InvalidOperationException("Performance Schema is disabled on this server.");
            await using var command = Command(connection, transaction, """
                SELECT DIGEST_TEXT AS 'Normalized statement', COUNT_STAR AS 'Calls',
                       ROUND(SUM_TIMER_WAIT / 1000000000.0, 3) AS 'Total ms',
                       ROUND(AVG_TIMER_WAIT / 1000000000.0, 3) AS 'Average ms',
                       SUM_ROWS_EXAMINED AS 'Rows examined', SUM_ERRORS AS 'Errors', LAST_SEEN AS 'Last seen'
                FROM performance_schema.events_statements_summary_by_digest
                WHERE CAST(SCHEMA_NAME AS BINARY) = CAST(DATABASE() AS BINARY)
                  AND DIGEST IS NOT NULL AND DIGEST_TEXT IS NOT NULL
                ORDER BY SUM_TIMER_WAIT DESC, DIGEST
                LIMIT 101
                """);
            return await Materialize(command, 100, token).ConfigureAwait(false);
        }
        catch (MySqlException error) when (error.Number is 1044 or 1142 or 1143 or 1227)
        {
            throw new InvalidOperationException("This account cannot read statement digests. Ask for SELECT on performance_schema.events_statements_summary_by_digest.", error);
        }
        catch (MySqlException error) when (error.Number is 1109 or 1146 or 1193)
        {
            throw new InvalidOperationException("This server does not expose Performance Schema statement digests.", error);
        }
    });

    /// <summary>
    /// The server's version, uptime, connections, query rate and InnoDB buffer pool hit rate, and the connections that
    /// are running something now. Without the PROCESS privilege the list holds only this account's connections.
    /// </summary>
    public Task<ServerOverview> ServerStatus(CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var status = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        await using (var read = Command(connection, transaction, """
            SHOW GLOBAL STATUS WHERE Variable_name IN ('Uptime','Threads_connected','Threads_running','Questions',
              'Slow_queries','Innodb_buffer_pool_read_requests','Innodb_buffer_pool_reads','Aborted_connects')
            """))
        await using (var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false))
            while (await reader.ReadAsync(token).ConfigureAwait(false)) status[reader.GetString(0)] = reader.GetString(1);
        string version = "", comment = "", limit = "";
        await using (var read = Command(connection, transaction, "SELECT VERSION(), @@version_comment, @@max_connections"))
        await using (var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false))
            if (await reader.ReadAsync(token).ConfigureAwait(false))
            {
                version = reader.GetString(0);
                comment = reader.IsDBNull(1) ? "" : reader.GetString(1);
                limit = Convert.ToString(reader.GetValue(2), CultureInfo.InvariantCulture) ?? "";
            }
        string Get(string name) => status.TryGetValue(name, out var value) ? value : "";
        var uptime = ServerFacts.Number(Get("Uptime"));
        var questions = ServerFacts.Number(Get("Questions"));
        var requests = ServerFacts.Number(Get("Innodb_buffer_pool_read_requests"));
        var reads = ServerFacts.Number(Get("Innodb_buffer_pool_reads"));
        var facts = ServerFacts.Kept(
            ("Version", string.Join(" · ", new[] { version, comment }.Where(part => part.Length > 0))),
            ("Up for", ServerFacts.Uptime(uptime)),
            ("Connections", Get("Threads_connected").Length == 0 ? "" : $"{Get("Threads_connected")} of {limit} allowed"),
            ("Running now", Get("Threads_running")),
            ("Queries per second", uptime > 0 && double.IsFinite(questions) ? (questions / uptime).ToString("N1", CultureInfo.InvariantCulture) : ""),
            ("Slow queries", Get("Slow_queries")),
            ("Buffer pool hit rate", double.IsFinite(requests) && double.IsFinite(reads) ? ServerFacts.HitRate(requests - reads, reads) : ""),
            ("Failed connection attempts", Get("Aborted_connects")));
        // The same connections the Activity view reads (README, MySQL and MariaDB extras), running ones only.
        var (_, note, connections) = await ReadConnections(connection, transaction, token).ConfigureAwait(false);
        return new ServerOverview(facts, MySqlExtras.RunningTable(connections),
            "Connections running something now, longest first. Sleeping connections and server threads are hidden; Activity lists every connection. " + note);
    });

    /// <summary>
    /// Reads the server's health instrumentation (README, MySQL and MariaDB health). Each part is read on its own, so a
    /// missing privilege or a server with performance_schema off costs only that part, with the reason in its note.
    /// </summary>
    public Task<MySqlHealth.Reading> Health(CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var reading = new MySqlHealth.Reading();
        async Task<string> Part(Func<Task> read)
        {
            try { await read().ConfigureAwait(false); return ""; }
            catch (MySqlException error) when (!token.IsCancellationRequested)
            {
                // 1044, 1142, 1143: no access to the database, table or column; 1227: a privilege such as PROCESS is missing.
                return error.Number is 1044 or 1142 or 1143 or 1227 ? $"This account can't read it: {error.Message}" : error.Message;
            }
        }
        await using (var read = Command(connection, transaction, """
            SHOW GLOBAL STATUS WHERE Variable_name IN ('Innodb_buffer_pool_read_requests','Innodb_buffer_pool_reads','Select_scan',
              'Select_full_join','Created_tmp_tables','Created_tmp_disk_tables','Slow_queries')
            """))
        await using (var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false))
            while (await reader.ReadAsync(token).ConfigureAwait(false)) reading.Status[reader.GetString(0)] = reader.GetString(1);
        await using (var read = Command(connection, transaction, "SELECT @@performance_schema"))
            reading.PerformanceSchema = Convert.ToInt64(await read.ExecuteScalarAsync(token).ConfigureAwait(false), CultureInfo.InvariantCulture) == 1;
        const string off = "performance_schema is off on this server, so there are no statement or index statistics. Start the server with performance_schema=ON to collect them.";
        if (reading.PerformanceSchema)
        {
            reading.DigestNote = await Part(async () =>
            {
                await using var read = Command(connection, transaction, MySqlHealth.DigestQuery);
                await using var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false);
                var digests = new List<MySqlHealth.Digest>();
                static long Long(System.Data.Common.DbDataReader r, int i) => r.IsDBNull(i) ? 0 : Convert.ToInt64(r.GetValue(i), CultureInfo.InvariantCulture);
                static double Double(System.Data.Common.DbDataReader r, int i) => r.IsDBNull(i) ? 0 : Convert.ToDouble(r.GetValue(i), CultureInfo.InvariantCulture);
                while (await reader.ReadAsync(token).ConfigureAwait(false))
                    digests.Add(new(reader.IsDBNull(0) ? "" : reader.GetString(0), reader.GetString(1), Long(reader, 2), Double(reader, 3), Double(reader, 4),
                        Long(reader, 5), Long(reader, 6), Long(reader, 7), Long(reader, 8), Long(reader, 9)));
                reading.Digests = digests;
            }).ConfigureAwait(false);
            reading.UnusedNote = await Part(async () =>
            {
                await using var read = Command(connection, transaction, MySqlHealth.UnusedIndexQuery);
                var result = (await Materialize(read, 200, token).ConfigureAwait(false)).Table;
                foreach (var (column, name) in new[] { "Schema", "Table", "Index" }.Select((name, i) => (i, name))) result.Columns[column].ColumnName = name;
                reading.Unused = result;
            }).ConfigureAwait(false);
            reading.TableIoNote = await Part(async () =>
            {
                await using var read = Command(connection, transaction, MySqlHealth.TableIoQuery);
                await using var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false);
                var table = ServerFacts.Table("Schema", "Table", "Reads", "Writes", "Time");
                while (await reader.ReadAsync(token).ConfigureAwait(false))
                    table.Rows.Add(reader.GetString(0), reader.GetString(1), Convert.ToInt64(reader.GetValue(2), CultureInfo.InvariantCulture).ToString("N0", CultureInfo.InvariantCulture),
                        Convert.ToInt64(reader.GetValue(3), CultureInfo.InvariantCulture).ToString("N0", CultureInfo.InvariantCulture),
                        MySqlHealth.Picos(Convert.ToDouble(reader.GetValue(4), CultureInfo.InvariantCulture)));
                reading.TableIo = table;
            }).ConfigureAwait(false);
        }
        else reading.DigestNote = reading.UnusedNote = reading.TableIoNote = off;
        reading.IndexNote = await Part(async () =>
        {
            await using var read = Command(connection, transaction, MySqlHealth.IndexColumnsQuery);
            await using var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false);
            var columns = new List<MySqlHealth.IndexColumn>();
            while (await reader.ReadAsync(token).ConfigureAwait(false))
                columns.Add(new(reader.GetString(0), reader.GetString(1), reader.GetString(2), Convert.ToInt64(reader.GetValue(3), CultureInfo.InvariantCulture) == 0,
                    Convert.ToInt32(reader.GetValue(4), CultureInfo.InvariantCulture), reader.GetString(5), Convert.ToInt64(reader.GetValue(6), CultureInfo.InvariantCulture), reader.GetString(7)));
            reading.Indexes = columns;
        }).ConfigureAwait(false);
        string version;
        await using (var read = Command(connection, transaction, "SELECT VERSION()"))
            version = Convert.ToString(await read.ExecuteScalarAsync(token).ConfigureAwait(false), CultureInfo.InvariantCulture) ?? "";
        reading.LockNote = await Part(async () =>
        {
            // MySQL 8 keeps lock waits in performance_schema; MariaDB in information_schema.
            var mariaDb = version.Contains("MariaDB", StringComparison.OrdinalIgnoreCase);
            await using var read = Command(connection, transaction, mariaDb ? MySqlHealth.MariaDbLockWaitQuery : MySqlHealth.MySqlLockWaitQuery);
            var result = (await Materialize(read, 50, token).ConfigureAwait(false)).Table;
            foreach (var (column, name) in new[] { "Waiting", "Blocking", "Schema", "Table", "Index", "Mode" }.Select((name, i) => (i, name))) result.Columns[column].ColumnName = name;
            reading.LockWaits = result;
        }).ConfigureAwait(false);
        reading.InnoDbNote = await Part(async () =>
        {
            await using var read = Command(connection, transaction, "SHOW ENGINE INNODB STATUS");
            await using var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false);
            if (await reader.ReadAsync(token).ConfigureAwait(false)) reading.InnoDbStatus = reader.GetString(2);
        }).ConfigureAwait(false);
        if (reading.InnoDbNote.Length > 0) reading.InnoDbNote = "The latest deadlock needs the PROCESS privilege. " + reading.InnoDbNote;
        return reading;
    });

    /// <summary>
    /// Plugins, storage engines and components (README, MySQL plugins). MariaDB lists the plugins it could load too;
    /// components need SELECT on mysql.component, and their absence is noted rather than failing the view.
    /// </summary>
    public Task<MySqlPlugins.Reading> Plugins(CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var reading = new MySqlPlugins.Reading();
        await using (var read = Command(connection, transaction, "SELECT VERSION()"))
            reading.Version = Convert.ToString(await read.ExecuteScalarAsync(token).ConfigureAwait(false), CultureInfo.InvariantCulture) ?? "";
        reading.MariaDb = reading.Version.Contains("MariaDB", StringComparison.OrdinalIgnoreCase);
        reading.ListsAvailable = reading.MariaDb;
        await using (var read = Command(connection, transaction, MySqlPlugins.PluginQuery(reading.MariaDb)))
        await using (var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false))
            while (await reader.ReadAsync(token).ConfigureAwait(false))
                reading.Plugins.Add(new(reader.GetString(0), reader.GetString(1), reader.GetString(2), reader.GetString(3), reader.GetString(4),
                    reader.GetString(5), reader.GetString(6), reader.GetString(7), reader.GetString(8), reader.GetString(9)));
        try
        {
            await using var read = Command(connection, transaction, MySqlPlugins.EngineQuery);
            reading.Engines = (await Materialize(read, 100, token).ConfigureAwait(false)).Table;
        }
        catch (MySqlException error) when (!token.IsCancellationRequested) { reading.EngineNote = error.Message; }
        if (!reading.MariaDb)
        {
            try
            {
                await using var read = Command(connection, transaction, MySqlPlugins.ComponentQuery);
                reading.Components = (await Materialize(read, 200, token).ConfigureAwait(false)).Table;
            }
            catch (MySqlException error) when (!token.IsCancellationRequested && error.Number is 1142 or 1044 or 1146)
            {
                reading.ComponentNote = error.Number == 1146 ? "This server has no component table."
                    : "Listing components needs SELECT on mysql.component for this account.";
            }
        }
        return reading;
    });

    /// <summary>FULLTEXT indexes, VECTOR columns with their vector index and distance, and primary keys for labels (README, MySQL search).</summary>
    public Task<MySqlSearch.Reading> SearchTargets(CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var reading = new MySqlSearch.Reading();
        await using (var read = Command(connection, transaction, "SELECT VERSION()"))
            reading.Version = Convert.ToString(await read.ExecuteScalarAsync(token).ConfigureAwait(false), CultureInfo.InvariantCulture) ?? "";
        reading.MariaDb = reading.Version.Contains("MariaDB", StringComparison.OrdinalIgnoreCase);
        reading.VectorNote = MySqlSearch.VectorSupport(reading.Version, reading.MariaDb);
        await using (var read = Command(connection, transaction, MySqlSearch.FullTextQuery))
        await using (var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false))
            while (await reader.ReadAsync(token).ConfigureAwait(false) && reading.FullTexts.Count < 200)
                reading.FullTexts.Add(new(reader.GetString(0), reader.GetString(1), reader.GetString(2).Split('\n')));
        var vectors = new List<(string Table, string Column, string Type, string Index)>();
        await using (var read = Command(connection, transaction, MySqlSearch.VectorQuery))
        await using (var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false))
            while (await reader.ReadAsync(token).ConfigureAwait(false) && vectors.Count < 200)
                vectors.Add((reader.GetString(0), reader.GetString(1), reader.GetString(2), reader.GetString(3)));
        var created = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var (table, column, type, index) in vectors)
        {
            var distance = "";
            if (index.Length > 0)
            {
                if (!created.TryGetValue(table, out var definition))
                {
                    await using var show = Command(connection, transaction, $"SHOW CREATE TABLE {Quote(table)}");
                    await using var reader = await show.ExecuteReaderAsync(token).ConfigureAwait(false);
                    created[table] = definition = await reader.ReadAsync(token).ConfigureAwait(false) ? reader.GetString(1) : "";
                }
                distance = MySqlSearch.IndexDistance(definition, index);
            }
            reading.Vectors.Add(new(table, column, MySqlSearch.Dimensions(type), index, distance));
        }
        await using (var read = Command(connection, transaction, MySqlSearch.KeyQuery))
        await using (var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false))
            while (await reader.ReadAsync(token).ConfigureAwait(false))
                reading.Keys[reader.GetString(0)] = reader.GetString(1).Split('\n');
        return reading;
    });

    /// <summary>
    /// MATCH … AGAINST on a FULLTEXT index, most relevant first, in natural language mode, or boolean mode when the
    /// search uses its operators (README, MySQL search). The search text is a parameter.
    /// </summary>
    public Task<SearchHits.Search> SearchFullText(MySqlSearch.FullText target, IReadOnlyList<string> key, string text, int limit, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var query = text.Trim();
        if (query.Length == 0) throw new ArgumentException("Enter words to search for.");
        var match = $"MATCH({string.Join(", ", target.Columns.Select(Quote))}) AGAINST (@query {MySqlSearch.Mode(query)})";
        var labels = key.Count > 0 ? key : [target.Columns[0]];
        var shown = target.Columns.Concat(key).Distinct(StringComparer.Ordinal).Take(6).ToList();
        var watch = System.Diagnostics.Stopwatch.StartNew();
        await using var read = Command(connection, transaction,
            $"SELECT {match} AS `__score`, {string.Join(", ", shown.Concat(labels).Select(Quote))} FROM {Quote(target.Table)} WHERE {match} ORDER BY `__score` DESC LIMIT {Math.Clamp(limit, 1, 200)}");
        read.Parameters.AddWithValue("@query", query);
        var hits = new List<SearchHits.Hit>();
        try
        {
            await using var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false);
            while (await reader.ReadAsync(token).ConfigureAwait(false))
                hits.Add(Hit(reader, shown, labels.Count, Convert.ToDouble(reader.GetValue(0), CultureInfo.InvariantCulture)));
        }
        catch (MySqlException error) when (!token.IsCancellationRequested && error.Number is 1064 or 1191 or 1214)
        {
            throw new ArgumentException($"The server couldn't run that search: {error.Message}");
        }
        return new SearchHits.Search("Text", $"{target.Table} ({target.Index})", query, "relevance", false, hits, watch.Elapsed.TotalMilliseconds);
    });

    /// <summary>
    /// The rows nearest a vector on MariaDB, by VEC_DISTANCE_COSINE or VEC_DISTANCE_EUCLIDEAN as the column's vector
    /// index uses (cosine when it has none), closest first (README, MySQL search).
    /// </summary>
    public Task<SearchHits.Search> SearchVector(MySqlSearch.Reading reading, MySqlSearch.VectorColumn target, string text, int limit, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        if (reading.VectorNote.Length > 0) throw new ArgumentException(reading.VectorNote);
        var values = SearchHits.ParseVector(text);
        if (target.Dimensions > 0 && values.Length != target.Dimensions)
            throw new ArgumentException($"{target.Column} holds vectors of {target.Dimensions:N0} numbers; this one has {values.Length:N0}.");
        var distance = target.Index.Length > 0 ? target.Distance : "cosine";
        var key = reading.Keys.TryGetValue(target.Table, out var primary) ? primary : [];
        var others = new List<string>();
        await using (var columns = Command(connection, transaction,
            "SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = @table AND DATA_TYPE NOT IN ('vector', 'blob', 'longblob', 'mediumblob') ORDER BY ORDINAL_POSITION LIMIT 8"))
        {
            columns.Parameters.AddWithValue("@table", target.Table);
            await using var reader = await columns.ExecuteReaderAsync(token).ConfigureAwait(false);
            while (await reader.ReadAsync(token).ConfigureAwait(false)) others.Add(reader.GetString(0));
        }
        var labels = key.Count > 0 ? key : others.Take(1).ToList();
        var shown = others.Take(6).ToList();
        var watch = System.Diagnostics.Stopwatch.StartNew();
        await using var read = Command(connection, transaction,
            $"SELECT {MySqlSearch.DistanceFunction(distance)}({Quote(target.Column)}, VEC_FromText(@vector)) AS `__distance`" +
            $"{string.Concat(shown.Concat(labels).Select(c => ", " + Quote(c)))} FROM {Quote(target.Table)} WHERE {Quote(target.Column)} IS NOT NULL " +
            $"ORDER BY `__distance` LIMIT {Math.Clamp(limit, 1, 200)}");
        read.Parameters.AddWithValue("@vector", SearchHits.VectorText(values));
        var hits = new List<SearchHits.Hit>();
        await using (var reader = await read.ExecuteReaderAsync(token).ConfigureAwait(false))
            while (await reader.ReadAsync(token).ConfigureAwait(false))
                hits.Add(Hit(reader, shown, labels.Count, Convert.ToDouble(reader.GetValue(0), CultureInfo.InvariantCulture)));
        return new SearchHits.Search("Vector", $"{target.Table}.{target.Column}", text.Trim(), distance + " distance", true, hits, watch.Elapsed.TotalMilliseconds);
    });

    /// <summary>A hit from a search row: the score first, then the shown columns, then the label columns.</summary>
    static SearchHits.Hit Hit(MySqlDataReader reader, IReadOnlyList<string> shown, int labelCount, double score)
    {
        static string Value(MySqlDataReader reader, int i) => reader.IsDBNull(i) ? "" : Convert.ToString(reader.GetValue(i), CultureInfo.InvariantCulture) ?? "";
        var fields = shown.Select((name, i) => (name, Value(reader, 1 + i))).Select(f => (f.name, f.Item2.Length > 160 ? f.Item2[..160] + "…" : f.Item2)).ToList();
        var label = string.Join(" · ", Enumerable.Range(1 + shown.Count, labelCount).Select(i => Value(reader, i)));
        return new(label.Length > 60 ? label[..60] + "…" : label, score, "", fields, label);
    }

    async Task<T> Read<T>(CancellationToken token, Func<MySqlConnection, MySqlTransaction, Task<T>> action)
    {
        var options = new MySqlConnectionStringBuilder
        {
            Server = endpoint.Host,
            Port = endpoint.Port,
            UserID = endpoint.User,
            Password = endpoint.Password,
            Database = endpoint.Database,
            SslMode = endpoint.Tls ? MySqlSslMode.VerifyFull : MySqlSslMode.None,
            Pooling = false,
            ConnectionTimeout = 8,
            DefaultCommandTimeout = 15,
            AllowZeroDateTime = true
        };
        await using var connection = new MySqlConnection(options.ConnectionString);
        await connection.OpenAsync(token).ConfigureAwait(false);
        await using var transaction = await connection.BeginTransactionAsync(IsolationLevel.ReadCommitted, true, token).ConfigureAwait(false);
        return await action(connection, transaction).ConfigureAwait(false);
    }

    static MySqlCommand Command(MySqlConnection connection, MySqlTransaction transaction, string sql) =>
        new(sql, connection, transaction);

    static string Quote(string name) => $"`{name.Replace("`", "``")}`";

    /// <summary>
    /// The rows as display strings. The last <paramref name="hidden"/> columns are a row edit key: kept per row in
    /// <see cref="Result.Keys"/>, not shown.
    /// </summary>
    static async Task<Result> Materialize(MySqlCommand command, int maximum, CancellationToken token, int hidden = 0)
    {
        var table = new DataTable { Locale = CultureInfo.InvariantCulture };
        await using var reader = await command.ExecuteReaderAsync(token).ConfigureAwait(false);
        var headers = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var shown = reader.FieldCount - hidden;
        var keys = hidden > 0 ? new Dictionary<DataRow, object?[]>() : null;
        for (var column = 0; column < shown; column++)
        {
            var title = reader.GetName(column);
            if (title.Length == 0) title = $"Column {column + 1}";
            var name = title;
            for (int suffix = 2; !headers.Add(name); suffix++) name = $"{title} ({suffix})";
            table.Columns.Add(name, typeof(string));
        }
        while (await reader.ReadAsync(token).ConfigureAwait(false))
        {
            if (table.Rows.Count == maximum) return new Result(table, true) { Keys = keys };
            var values = new object[shown];
            for (var column = 0; column < values.Length; column++)
            {
                if (reader.IsDBNull(column)) { values[column] = DBNull.Value; continue; }
                if (reader.GetFieldType(column) == typeof(byte[]))
                {
                    var length = reader.GetBytes(column, 0, null, 0, 0);
                    var bytes = new byte[Math.Min(length, 32)];
                    reader.GetBytes(column, 0, bytes, 0, bytes.Length);
                    values[column] = $"X'{Convert.ToHexString(bytes)}'{(length > bytes.Length ? "…" : "")} · {length} bytes";
                    continue;
                }
                var value = Convert.ToString(reader.GetValue(column), CultureInfo.InvariantCulture) ?? "";
                if (value.Length > 4_000)
                {
                    var end = char.IsHighSurrogate(value[3_999]) ? 3_999 : 4_000;
                    value = value[..end] + "…";
                }
                values[column] = value.Replace("\0", "\\0", StringComparison.Ordinal);
            }
            var row = table.Rows.Add(values);
            if (keys is not null)
                keys[row] = Enumerable.Range(shown, hidden).Select(i => reader.IsDBNull(i) ? null : (object?)reader.GetString(i)).ToArray();
        }
        return new Result(table, false) { Keys = keys };
    }

    static readonly HashSet<string> Forbidden = new(StringComparer.OrdinalIgnoreCase)
    {
        "INTO", "LOCK", "UPDATE", "DELETE", "INSERT", "REPLACE", "CREATE", "ALTER", "DROP", "LOAD", "CALL", "SET",
        "GRANT", "REVOKE", "TRUNCATE", "HANDLER", "KILL", "USE", "ANALYZE", "OPTIMIZE", "REPAIR",
        "GET_LOCK", "RELEASE_LOCK", "RELEASE_ALL_LOCKS", "LOAD_FILE"
    };

    internal static void ValidateQuery(string sql, string sqlMode)
    {
        const string forbidden = "Run one read-only MySQL or MariaDB SELECT statement.";
        if (string.IsNullOrWhiteSpace(sql) || sql.Length > 128 * 1024 || sql.Contains('\0'))
            throw new ArgumentException(forbidden);
        var modes = sqlMode.Split(',');
        bool backslash = !modes.Contains("NO_BACKSLASH_ESCAPES", StringComparer.OrdinalIgnoreCase);
        bool ansiQuotes = modes.Contains("ANSI_QUOTES", StringComparer.OrdinalIgnoreCase);
        bool read = false, ended = false;
        string? first = null;
        int depth = 0;
        for (int i = 0; i < sql.Length;)
        {
            var character = sql[i];
            var next = i + 1 < sql.Length ? sql[i + 1] : '\0';
            if (character is ' ' or '\r' or '\n' or '\t' or '\v' or '\f') { i++; continue; }
            if (character == '#' || (character == '-' && next == '-' &&
                (i + 2 == sql.Length || sql[i + 2] <= ' ' || sql[i + 2] == '\u007f')))
            {
                while (i < sql.Length && sql[i] is not ('\r' or '\n')) i++;
                continue;
            }
            if (character == '/' && next == '*')
            {
                if (sql.AsSpan(i).StartsWith("/*!") || sql.AsSpan(i).StartsWith("/*+") ||
                    sql.AsSpan(i).StartsWith("/*M!", StringComparison.OrdinalIgnoreCase))
                    throw new ArgumentException("Executable comments are disabled in the read-only workspace.");
                var close = sql.IndexOf("*/", i + 2, StringComparison.Ordinal);
                if (close < 0) throw new ArgumentException(forbidden);
                i = close + 2;
                continue;
            }
            if (ended || (character == ':' && next == '=')) throw new ArgumentException(forbidden);
            if (character == ';') { ended = true; i++; continue; }
            if (character is '\'' or '"' or '`')
            {
                if (first is null) throw new ArgumentException(forbidden);
                var escapes = backslash && (character == '\'' || (character == '"' && !ansiQuotes));
                bool closed = false;
                i++;
                while (i < sql.Length)
                {
                    if (escapes && sql[i] == '\\') { i += 2; continue; }
                    if (sql[i++] != character) continue;
                    if (i < sql.Length && sql[i] == character) { i++; continue; }
                    closed = true;
                    break;
                }
                if (!closed) throw new ArgumentException(forbidden);
                continue;
            }
            if (char.IsLetterOrDigit(character) || character is '_' or '$')
            {
                var start = i++;
                while (i < sql.Length && (char.IsLetterOrDigit(sql[i]) || sql[i] is '_' or '$')) i++;
                var word = sql[start..i];
                if (first is null)
                {
                    first = word.ToUpperInvariant();
                    if (first is not ("WITH" or "SELECT")) throw new ArgumentException(forbidden);
                }
                if (Forbidden.Contains(word)) throw new ArgumentException(forbidden);
                if (depth == 0 && word.Equals("SELECT", StringComparison.OrdinalIgnoreCase)) read = true;
                continue;
            }
            if (first is null) throw new ArgumentException(forbidden);
            if (character == '(') depth++;
            if (character == ')' && --depth < 0) throw new ArgumentException(forbidden);
            i++;
        }
        if (!read || depth != 0) throw new ArgumentException(forbidden);
    }
}
