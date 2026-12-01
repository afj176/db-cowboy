using System.Data;
using System.Globalization;
using System.Text.Json;
using MySqlConnector;

namespace DbCowboy;

/// <summary>
/// Reads for the MySQL and MariaDB extras (README, MySQL and MariaDB extras): column histograms, time travel,
/// replication, schema objects and activity. Every read runs in the workspace's read-only transaction; a part the
/// account or server can't provide is noted with what it needs, and the rest is still read.
/// </summary>
internal sealed partial class MySqlWorkspace
{
    /// <summary>Errors that mean a privilege is missing: no access to the database, table or column, or a global privilege.</summary>
    static bool Denied(MySqlException error) => error.Number is 1044 or 1142 or 1143 or 1227;

    static async Task<List<string[]>> Rows(MySqlConnection connection, MySqlTransaction transaction, string sql, CancellationToken token,
        int limit = 10_000, params (string Name, object Value)[] parameters)
    {
        await using var command = Command(connection, transaction, sql);
        foreach (var (name, value) in parameters) command.Parameters.AddWithValue(name, value);
        await using var reader = await command.ExecuteReaderAsync(token).ConfigureAwait(false);
        var rows = new List<string[]>();
        while (rows.Count < limit && await reader.ReadAsync(token).ConfigureAwait(false))
        {
            var row = new string[reader.FieldCount];
            for (int i = 0; i < row.Length; i++)
                row[i] = reader.IsDBNull(i) ? "" : reader.GetValue(i) is byte[] bytes ? System.Text.Encoding.UTF8.GetString(bytes)
                    : Convert.ToString(reader.GetValue(i), CultureInfo.InvariantCulture) ?? "";
            rows.Add(row);
        }
        return rows;
    }

    static async Task<(string Version, bool MariaDb)> ServerVersion(MySqlConnection connection, MySqlTransaction transaction, CancellationToken token)
    {
        var version = (await Rows(connection, transaction, "SELECT VERSION()", token).ConfigureAwait(false))[0][0];
        return (version, version.Contains("MariaDB", StringComparison.OrdinalIgnoreCase));
    }

    /// <summary>
    /// Column histograms (README, MySQL and MariaDB extras): MySQL 8.0+ from information_schema.COLUMN_STATISTICS,
    /// MariaDB from mysql.column_stats, which needs SELECT on it. Columns without one are listed with the statement that
    /// would build it.
    /// </summary>
    public Task<MySqlExtras.HistogramReading> Histograms(string chosen, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var reading = new MySqlExtras.HistogramReading { Chosen = chosen };
        (reading.Version, reading.MariaDb) = await ServerVersion(connection, transaction, token).ConfigureAwait(false);
        try
        {
            if (reading.MariaDb)
            {
                var percentage = (await Rows(connection, transaction, "SELECT @@analyze_sample_percentage", token).ConfigureAwait(false))[0][0];
                var share = ServerFacts.Number(percentage);
                var sampling = !double.IsFinite(share) ? "" : share == 0 ? "Chosen by the server (analyze_sample_percentage = 0)"
                    : $"{share:0.##}% of rows (analyze_sample_percentage)";
                foreach (var row in await Rows(connection, transaction, MySqlExtras.MariaDbHistogramQuery, token).ConfigureAwait(false))
                {
                    try
                    {
                        reading.Histograms.Add(MySqlExtras.ParseMariaDb(row[0], row[1], row[2], row[3], row[4], row[5],
                            double.TryParse(row[6], NumberStyles.Float, CultureInfo.InvariantCulture, out var nulls) ? nulls : 0, sampling));
                    }
                    catch (JsonException) { }
                }
            }
            else if (MySqlExtras.VersionNumber(reading.Version).Major < 8)
                reading.Note = $"Histograms need MySQL 8.0 or later; this server is MySQL {reading.Version}.";
            else
                foreach (var row in await Rows(connection, transaction, MySqlExtras.MySqlHistogramQuery, token).ConfigureAwait(false))
                {
                    try { reading.Histograms.Add(MySqlExtras.ParseMySql(row[0], row[1], row[2])); }
                    catch (JsonException) { }
                }
        }
        catch (MySqlException error) when (!token.IsCancellationRequested && Denied(error))
        {
            reading.Note = reading.MariaDb
                ? "Reading MariaDB's histograms needs SELECT on mysql.column_stats, which this account doesn't have."
                : $"This account can't read information_schema.COLUMN_STATISTICS: {error.Message}";
        }
        catch (MySqlException error) when (!token.IsCancellationRequested && error.Number is 1109 or 1146)
        {
            reading.Note = "This server keeps no column histograms; they need MySQL 8.0 or MariaDB 10.0 or later.";
        }
        var have = reading.Histograms.Select(h => (h.Table, h.Column)).ToHashSet();
        foreach (var row in await Rows(connection, transaction, MySqlExtras.HistogramColumnQuery, token).ConfigureAwait(false))
            if (!have.Contains((row[0], row[1])) && MySqlExtras.Histogrammable(reading.MariaDb, row[2].ToLowerInvariant()))
                reading.Without.Add((row[0], row[1], row[2]));
        foreach (var row in await Rows(connection, transaction, MySqlExtras.TableRowsQuery, token).ConfigureAwait(false))
            reading.TableRows[row[0]] = long.TryParse(row[1], CultureInfo.InvariantCulture, out var count) ? count : 0;
        return reading;
    });

    /// <summary>
    /// A system-versioned table as it was at a moment (README, MySQL and MariaDB extras): FOR SYSTEM_TIME AS OF, at a
    /// slider position between the earliest row_start and now, or at one of the recorded changes.
    /// </summary>
    public Task<MySqlExtras.TimeTravelReading> TimeTravel(string table, double fraction, string? moment, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var reading = new MySqlExtras.TimeTravelReading();
        (reading.Version, reading.MariaDb) = await ServerVersion(connection, transaction, token).ConfigureAwait(false);
        if (!reading.MariaDb)
        {
            reading.Note = "Time travel reads system-versioned tables (WITH SYSTEM VERSIONING), which MariaDB has and MySQL doesn't.";
            return reading;
        }
        foreach (var row in await Rows(connection, transaction,
            "SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE = 'SYSTEM VERSIONED' ORDER BY TABLE_NAME", token, 500).ConfigureAwait(false))
            reading.Tables.Add(row[0]);
        if (reading.Tables.Count == 0)
        {
            reading.Note = "This database has no system-versioned tables. A table keeps its history once it has ADD SYSTEM VERSIONING; DB Cowboy is read-only, so it doesn't add it.";
            return reading;
        }
        reading.Table = reading.Tables.Contains(table) ? table : reading.Tables[0];
        var name = $"{Quote(endpoint.Database)}.{Quote(reading.Table)}";
        (reading.Start, reading.End) = await ReadSystemPeriod(connection, transaction, name, reading.Table, token).ConfigureAwait(false);
        var type = await Rows(connection, transaction,
            "SELECT DATA_TYPE FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = @table AND COLUMN_NAME = @column", token, 1,
            ("@table", reading.Table), ("@column", reading.Start)).ConfigureAwait(false);
        if (type.Count > 0 && type[0][0].Contains("int", StringComparison.OrdinalIgnoreCase))
        {
            reading.Note = $"{reading.Table} records its history by transaction id, not by time, so it has no moments to travel between.";
            return reading;
        }
        string start = Quote(reading.Start), end = Quote(reading.End), format = MySqlExtras.MomentFormat;
        var range = (await Rows(connection, transaction,
            $"SELECT DATE_FORMAT(MIN({start}), '{format}'), DATE_FORMAT(NOW(6), '{format}'), TIMESTAMPDIFF(MICROSECOND, MIN({start}), NOW(6)) FROM {name} FOR SYSTEM_TIME ALL", token).ConfigureAwait(false))[0];
        if (range[0].Length == 0)
        {
            reading.Note = $"{reading.Table} has no rows and no history yet.";
            return reading;
        }
        (reading.Earliest, reading.Now, reading.Span) = (range[0], range[1], long.Parse(range[2], CultureInfo.InvariantCulture));
        foreach (var row in await Rows(connection, transaction,
            $"SELECT DATE_FORMAT(m, '{format}'), TIMESTAMPDIFF(MICROSECOND, @earliest, m) FROM (SELECT {start} AS m FROM {name} FOR SYSTEM_TIME ALL " +
            $"UNION SELECT {end} FROM {name} FOR SYSTEM_TIME ALL) AS changes WHERE m <= NOW(6) ORDER BY m", token, 1000, ("@earliest", reading.Earliest)).ConfigureAwait(false))
            reading.Changes.Add((row[0], long.Parse(row[1], CultureInfo.InvariantCulture)));
        if (moment is not null && MySqlExtras.IsMoment(moment))
        {
            var at = (await Rows(connection, transaction,
                $"SELECT DATE_FORMAT(@moment, '{format}'), TIMESTAMPDIFF(MICROSECOND, @earliest, @moment)", token, 1, ("@moment", moment), ("@earliest", reading.Earliest)).ConfigureAwait(false))[0];
            reading.Moment = at[0];
            reading.Fraction = reading.Span > 0 ? Math.Clamp(long.Parse(at[1], CultureInfo.InvariantCulture) / (double)reading.Span, 0, 1) : 1;
        }
        else
        {
            var offset = MySqlExtras.Offset(fraction, reading.Span);
            reading.Moment = (await Rows(connection, transaction, $"SELECT DATE_FORMAT(TIMESTAMPADD(MICROSECOND, @offset, @earliest), '{format}')", token, 1,
                ("@offset", offset), ("@earliest", reading.Earliest)).ConfigureAwait(false))[0][0];
            reading.Fraction = reading.Span > 0 ? offset / (double)reading.Span : 1;
        }
        var asOf = $"{name} FOR SYSTEM_TIME AS OF TIMESTAMP @moment";
        reading.Count = long.Parse((await Rows(connection, transaction, $"SELECT COUNT(*) FROM {asOf}", token, 1, ("@moment", reading.Moment)).ConfigureAwait(false))[0][0], CultureInfo.InvariantCulture);
        reading.CurrentCount = long.Parse((await Rows(connection, transaction, $"SELECT COUNT(*) FROM {name}", token, 1).ConfigureAwait(false))[0][0], CultureInfo.InvariantCulture);
        var keys = await Rows(connection, transaction,
            "SELECT COLUMN_NAME FROM information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = @table AND INDEX_NAME = 'PRIMARY' ORDER BY SEQ_IN_INDEX", token, 64,
            ("@table", reading.Table)).ConfigureAwait(false);
        var order = keys.Select(k => k[0]).Where(k => !k.Equals(reading.End, StringComparison.OrdinalIgnoreCase)).Select(Quote).ToList();
        await using var rows = Command(connection, transaction, $"SELECT * FROM {asOf}{(order.Count > 0 ? " ORDER BY " + string.Join(", ", order) : "")} LIMIT 201");
        rows.Parameters.AddWithValue("@moment", reading.Moment);
        var result = await Materialize(rows, 200, token).ConfigureAwait(false);
        (reading.Rows, reading.More) = (result.Table, result.More);
        return reading;
    });

    /// <summary>
    /// Replication (README, MySQL and MariaDB extras): the channels this server replicates from, the replicas reading
    /// from it, its binary log position and, on a Galera node, its wsrep status. Each part says which privilege it
    /// needs when the account lacks it.
    /// </summary>
    public Task<MySqlExtras.ReplicationReading> Replication(CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var reading = new MySqlExtras.ReplicationReading();
        (reading.Version, reading.MariaDb) = await ServerVersion(connection, transaction, token).ConfigureAwait(false);
        var (major, minor) = MySqlExtras.VersionNumber(reading.Version);
        bool replicaWords = !reading.MariaDb && (major > 8 || major == 8 && minor >= 1 || major == 8 && minor == 0 && PatchAtLeast(reading.Version, 22));
        foreach (var row in await Rows(connection, transaction,
            "SHOW GLOBAL VARIABLES WHERE Variable_name IN ('server_id','log_bin','read_only','super_read_only','binlog_format','gtid_mode','gtid_executed'," +
            "'gtid_binlog_pos','gtid_current_pos','gtid_slave_pos','wsrep_on')", token).ConfigureAwait(false))
            reading.Variables[row[0]] = row[1];
        if (reading.Variables.TryGetValue("wsrep_on", out var wsrep)) reading.Wsrep["wsrep_on"] = wsrep;
        try
        {
            await using var status = Command(connection, transaction, reading.MariaDb ? "SHOW ALL SLAVES STATUS" : replicaWords ? "SHOW REPLICA STATUS" : "SHOW SLAVE STATUS");
            reading.Channels = MySqlExtras.Channels((await Materialize(status, 100, token).ConfigureAwait(false)).Table);
        }
        catch (MySqlException error) when (!token.IsCancellationRequested && Denied(error))
        {
            reading.ChannelNote = reading.MariaDb
                ? "Reading replication channels needs the SLAVE MONITOR privilege (also called REPLICA MONITOR), which this account doesn't have."
                : "Reading replication channels needs the REPLICATION CLIENT privilege, which this account doesn't have.";
        }
        try
        {
            await using var hosts = Command(connection, transaction, replicaWords ? "SHOW REPLICAS" : "SHOW SLAVE HOSTS");
            reading.Replicas = (await Materialize(hosts, 200, token).ConfigureAwait(false)).Table;
        }
        catch (MySqlException error) when (!token.IsCancellationRequested && Denied(error))
        {
            reading.ReplicaNote = reading.MariaDb
                ? "Listing connected replicas needs the REPLICATION MASTER ADMIN privilege, which this account doesn't have."
                : "Listing connected replicas needs the REPLICATION SLAVE privilege, which this account doesn't have.";
        }
        if (reading.Variables.TryGetValue("log_bin", out var logBin) && logBin is "1" or "ON")
        {
            try
            {
                var sql = reading.MariaDb ? "SHOW BINLOG STATUS" : major > 8 || major == 8 && minor >= 2 ? "SHOW BINARY LOG STATUS" : "SHOW MASTER STATUS";
                try
                {
                    await using var log = Command(connection, transaction, sql);
                    reading.BinaryLog = (await Materialize(log, 10, token).ConfigureAwait(false)).Table;
                }
                catch (MySqlException error) when (!token.IsCancellationRequested && error.Number == 1064)
                {
                    // MariaDB before 10.5.2 knows only SHOW MASTER STATUS.
                    await using var log = Command(connection, transaction, "SHOW MASTER STATUS");
                    reading.BinaryLog = (await Materialize(log, 10, token).ConfigureAwait(false)).Table;
                }
            }
            catch (MySqlException error) when (!token.IsCancellationRequested && Denied(error))
            {
                reading.BinaryLogNote = reading.MariaDb
                    ? "Reading the binary log position needs the BINLOG MONITOR privilege, which this account doesn't have."
                    : "Reading the binary log position needs the REPLICATION CLIENT privilege, which this account doesn't have.";
            }
        }
        else reading.BinaryLogNote = "This server doesn't write a binary log (log_bin is off), so no replica can read from it.";
        if (reading.Galera)
            foreach (var row in await Rows(connection, transaction, "SHOW GLOBAL STATUS LIKE 'wsrep\\_%'", token, 500).ConfigureAwait(false))
                reading.Wsrep[row[0]] = row[1];
        return reading;
    });

    static bool PatchAtLeast(string version, int patch) =>
        System.Text.RegularExpressions.Regex.Match(version, @"^\d+\.\d+\.(\d+)") is { Success: true } match &&
        int.Parse(match.Groups[1].Value, CultureInfo.InvariantCulture) >= patch;

    /// <summary>
    /// Routines with parameters and bodies, triggers, events with their schedule, MariaDB sequences, invisible indexes,
    /// generated columns and JSON columns in this database, each with its definition (README, MySQL and MariaDB extras).
    /// </summary>
    public Task<MySqlExtras.ObjectReading> Objects(CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var reading = new MySqlExtras.ObjectReading();
        (reading.Version, reading.MariaDb) = await ServerVersion(connection, transaction, token).ConfigureAwait(false);
        async Task<string> Part(Func<Task> read)
        {
            try { await read().ConfigureAwait(false); return ""; }
            catch (MySqlException error) when (!token.IsCancellationRequested)
            {
                return Denied(error) ? $"This account can't read it: {error.Message}" : error.Message;
            }
        }
        reading.RoutineNote = await Part(async () =>
        {
            foreach (var row in await Rows(connection, transaction, MySqlExtras.ParameterQuery, token).ConfigureAwait(false))
                reading.Parameters.Add(new(row[0], int.Parse(row[1], CultureInfo.InvariantCulture), row[2], row[3], row[4]));
            var table = ServerFacts.Table("Name", "Kind", "Signature", "Deterministic", "Data access", "Security", "Definer", "Created", "Last altered", "Definition", "Comment");
            foreach (var row in await Rows(connection, transaction, MySqlExtras.RoutineQuery, token).ConfigureAwait(false))
            {
                var signature = MySqlExtras.Signature(row[0], row[1], row[2], reading.Parameters.Where(p => p.Routine == row[0]));
                table.Rows.Add(row[0], row[1], signature, row[4] == "YES" ? "Yes" : "No", row[5], row[6], row[7], row[8], row[9],
                    row[3].Length > 0 ? $"CREATE {signature}\n{row[3]}" : "Hidden: this account can't read the body", row[10]);
            }
            reading.Routines = table;
        }).ConfigureAwait(false);
        reading.TriggerNote = await Part(async () =>
        {
            var table = ServerFacts.Table("Name", "Table", "Fires", "Order", "Definer", "Created", "Definition");
            foreach (var row in await Rows(connection, transaction, MySqlExtras.TriggerQuery, token).ConfigureAwait(false))
                table.Rows.Add(row[0], row[1], $"{row[2]} {row[3]}", row[4], row[6], row[7],
                    $"CREATE TRIGGER {MySqlExtras.Ident(row[0])} {row[2]} {row[3]} ON {MySqlExtras.Ident(row[1])} FOR EACH ROW\n{row[5]}");
            reading.Triggers = table;
        }).ConfigureAwait(false);
        reading.EventNote = await Part(async () =>
        {
            reading.Scheduler = (await Rows(connection, transaction, "SELECT @@event_scheduler", token).ConfigureAwait(false))[0][0];
            var table = ServerFacts.Table("Name", "Schedule", "Status", "On completion", "Last run", "Definer", "Time zone", "Definition");
            foreach (var row in await Rows(connection, transaction, MySqlExtras.EventQuery, token).ConfigureAwait(false))
            {
                var schedule = MySqlExtras.Schedule(row[1], row[2], row[3], row[4], row[5], row[6]);
                table.Rows.Add(row[0], schedule, row[7], row[8], row[9].Length > 0 ? row[9] : "Never", row[11], row[12],
                    $"CREATE EVENT {MySqlExtras.Ident(row[0])} ON SCHEDULE {schedule} {(row[7] == "ENABLED" ? "ENABLE" : row[7] == "DISABLED" ? "DISABLE" : row[7])}\nDO {row[10]}");
            }
            reading.Events = table;
        }).ConfigureAwait(false);
        if (reading.MariaDb)
            reading.SequenceNote = await Part(async () =>
            {
                var table = ServerFacts.Table("Name", "Next value not cached", "Minimum", "Maximum", "Increment", "Cache", "Cycles", "Definition");
                foreach (var row in await Rows(connection, transaction, MySqlExtras.SequenceListQuery, token).ConfigureAwait(false))
                {
                    var name = $"{Quote(endpoint.Database)}.{Quote(row[0])}";
                    var create = await Rows(connection, transaction, $"SHOW CREATE SEQUENCE {name}", token, 1).ConfigureAwait(false);
                    var state = await Rows(connection, transaction,
                        $"SELECT next_not_cached_value, minimum_value, maximum_value, increment, cache_size, cycle_option FROM {name}", token, 1).ConfigureAwait(false);
                    var s = state.Count > 0 ? state[0] : new string[6];
                    table.Rows.Add(row[0], s[0], s[1], s[2], s[3], s[4], s[5] == "1" ? "Yes" : "No", create.Count > 0 ? create[0][1] : "");
                }
                reading.Sequences = table;
            }).ConfigureAwait(false);
        reading.InvisibleNote = await Part(async () =>
        {
            await using var read = Command(connection, transaction, reading.MariaDb ? MySqlExtras.MariaDbInvisibleQuery : MySqlExtras.MySqlInvisibleQuery);
            var table = (await Materialize(read, 1000, token).ConfigureAwait(false)).Table;
            table.Columns.Add("To use it again", typeof(string));
            foreach (DataRow row in table.Rows)
            {
                row["Unique"] = (string)row["Unique"] == "1" ? "Yes" : "No";
                row["To use it again"] = $"ALTER TABLE {MySqlExtras.Ident((string)row["Table"])} ALTER INDEX {MySqlExtras.Ident((string)row["Index"])} {(reading.MariaDb ? "NOT IGNORED" : "VISIBLE")};";
            }
            reading.Invisible = table;
        }).ConfigureAwait(false);
        if (reading.MariaDb && reading.InvisibleNote.Contains("IGNORED", StringComparison.Ordinal))
            reading.InvisibleNote = "Ignored indexes need MariaDB 10.6 or later.";
        reading.GeneratedNote = await Part(async () =>
        {
            await using var read = Command(connection, transaction, MySqlExtras.GeneratedQuery);
            reading.Generated = (await Materialize(read, 2000, token).ConfigureAwait(false)).Table;
        }).ConfigureAwait(false);
        reading.JsonNote = await Part(async () =>
        {
            await using var read = Command(connection, transaction, reading.MariaDb ? MySqlExtras.MariaDbJsonQuery : MySqlExtras.MySqlJsonQuery);
            reading.Json = (await Materialize(read, 2000, token).ConfigureAwait(false)).Table;
        }).ConfigureAwait(false);
        return reading;
    });

    /// <summary>
    /// What each connection is running, for how long and in what state (README, MySQL and MariaDB extras): from
    /// performance_schema.threads when the account may read it, which lists every connection, else from
    /// information_schema.PROCESSLIST, which without the PROCESS privilege lists only this account's.
    /// </summary>
    public Task<MySqlExtras.ActivityReading> Activity(bool hideSleeping, CancellationToken token) => Read(token, async (connection, transaction) =>
    {
        var reading = new MySqlExtras.ActivityReading { HideSleeping = hideSleeping };
        (reading.Version, _) = await ServerVersion(connection, transaction, token).ConfigureAwait(false);
        reading.Self = long.Parse((await Rows(connection, transaction, "SELECT CONNECTION_ID()", token).ConfigureAwait(false))[0][0], CultureInfo.InvariantCulture);
        var (source, note, connections) = await ReadConnections(connection, transaction, token).ConfigureAwait(false);
        (reading.Source, reading.Note) = (source, note);
        reading.Connections.AddRange(connections);
        return reading;
    });

    /// <summary>Every connection, for Activity and the Server view: where it was read from, a note on what that covers, and the list.</summary>
    static async Task<(string Source, string Note, List<MySqlExtras.Connection> Connections)> ReadConnections(MySqlConnection connection,
        MySqlTransaction transaction, CancellationToken token)
    {
        string why = "", source, note;
        List<string[]>? rows = null;
        source = note = "";
        var enabled = (await Rows(connection, transaction, "SELECT @@performance_schema", token).ConfigureAwait(false))[0][0];
        if (enabled is "1" or "ON")
        {
            try
            {
                rows = await Rows(connection, transaction, MySqlExtras.ThreadQuery, token, 1000).ConfigureAwait(false);
                source = "performance_schema.threads";
                note = "Every client connection and server thread, from performance_schema.threads.";
            }
            catch (MySqlException error) when (!token.IsCancellationRequested && Denied(error))
            {
                why = "Reading performance_schema.threads needs SELECT on it, so this list comes from information_schema.PROCESSLIST.";
            }
        }
        else why = "performance_schema is off, so this list comes from information_schema.PROCESSLIST.";
        if (rows is null)
        {
            rows = await Rows(connection, transaction, MySqlExtras.ProcessListQuery, token, 1000).ConfigureAwait(false);
            source = "information_schema.PROCESSLIST";
            note = why + " Without the PROCESS privilege it lists only this account's connections.";
        }
        var connections = rows.Select(row => new MySqlExtras.Connection(long.Parse(row[0], CultureInfo.InvariantCulture), row[1], row[2], row[3], row[4],
            long.TryParse(row[5], CultureInfo.InvariantCulture, out var seconds) ? seconds : 0, row[6], row[7], row[8])).ToList();
        return (source, note, connections);
    }
}
