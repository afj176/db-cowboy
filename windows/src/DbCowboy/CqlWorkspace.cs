using System.Collections;
using System.Data;
using System.Globalization;
using System.Net.Security;
using System.Security.Authentication;
using Cassandra;

namespace DbCowboy;

internal sealed class CqlWorkspace
{
    internal sealed record Endpoint(string Host, int Port, string Keyspace, string User, string Password, bool Tls, string Engine);
    internal sealed record Table(string Name, int DefaultTtl, int GraceSeconds)
    {
        public override string ToString() => Name;
    }
    internal sealed record Catalogue(string Version, string ClusterName, IReadOnlyList<Table> Tables);
    internal sealed record Page(DataTable Rows, byte[]? Continuation);
    private readonly Endpoint endpoint;
    public string Identity => $"{(endpoint.Host.Contains(':') ? $"[{endpoint.Host}]" : endpoint.Host)}:{endpoint.Port}/{endpoint.Keyspace}";
    public string Engine => endpoint.Engine;
    public string Keyspace => endpoint.Keyspace;

    public CqlWorkspace(string address) { endpoint = Parse(address); }

    internal static Endpoint Parse(string address)
    {
        if (!Uri.TryCreate(address, UriKind.Absolute, out var uri) || uri.Scheme is not ("cassandra" or "scylla") ||
            uri.HostNameType == UriHostNameType.Unknown || uri.Port is 0 or > 65535 || uri.Fragment.Length != 0 ||
            uri.Query is not ("" or "?tls=verify-full" or "?tls=disable"))
            throw new ArgumentException("Enter a cassandra:// or scylla:// connection URI.");
        var credentials = uri.UserInfo.Split(':', 2);
        var user = Uri.UnescapeDataString(credentials[0]);
        var password = credentials.Length > 1 ? Uri.UnescapeDataString(credentials[1]) : "";
        var path = uri.AbsolutePath;
        var keyspace = path.StartsWith('/') ? Uri.UnescapeDataString(path[1..]) : "";
        if (keyspace.Length == 0 || keyspace.Contains('/') || keyspace.Any(char.IsControl) ||
            user.Any(char.IsControl) || password.Contains('\0') || (user.Length == 0 && password.Length > 0))
            throw new ArgumentException("Include a keyspace and any CQL credentials in the URI.");
        if (uri.Query == "?tls=disable" && !uri.IsLoopback) throw new ArgumentException("Use verified TLS for a remote CQL endpoint.");
        return new Endpoint(uri.IdnHost.Trim('[', ']'), uri.Port < 0 ? 9042 : uri.Port, keyspace, user, password,
            !uri.IsLoopback || uri.Query == "?tls=verify-full", uri.Scheme == "scylla" ? "ScyllaDB" : "Cassandra");
    }

    /// <summary>The address to save, checked by <see cref="Parse"/>, and the password it carried.</summary>
    internal static (string Address, string Password) SplitPassword(string address)
    {
        address = address.Trim();
        return (EngineAddress.WithoutPassword(address), Parse(address).Password);
    }

    async Task<T> Read<T>(Func<ISession, Task<T>> operation, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        var builder = Cluster.Builder().AddContactPoint(endpoint.Host).WithPort(endpoint.Port)
            .WithMaxProtocolVersion((byte)4)
            .WithSocketOptions(new SocketOptions().SetConnectTimeoutMillis(5_000).SetReadTimeoutMillis(10_000));
        if (endpoint.User.Length > 0) builder.WithCredentials(endpoint.User, endpoint.Password);
        if (endpoint.Tls)
            builder.WithSSL(new SSLOptions(SslProtocols.Tls12 | SslProtocols.Tls13, true,
                (_, _, _, error) => error == SslPolicyErrors.None).SetHostNameResolver(_ => endpoint.Host));
        using var cluster = builder.Build();
        using var session = await cluster.ConnectAsync().WaitAsync(token).ConfigureAwait(false);
        return await operation(session).ConfigureAwait(false);
    }

    static string Identifier(string name) => $"\"{name.Replace("\"", "\"\"")}\"";

    /// <summary>
    /// Cluster, version, data center and node count from the system tables, and the connected clients from
    /// system_views.clients (Cassandra 4.0+) or system.clients (ScyllaDB).
    /// </summary>
    public Task<ServerOverview> ServerStatus(CancellationToken token) => Read(async session =>
    {
        var local = (await session.ExecuteAsync(new SimpleStatement(
            "SELECT cluster_name, release_version, data_center, rack, partitioner, cql_version FROM system.local WHERE key = 'local'")
            .SetConsistencyLevel(ConsistencyLevel.LocalOne)).WaitAsync(token).ConfigureAwait(false)).FirstOrDefault();
        int peers = 0;
        foreach (var table in new[] { "system.peers_v2", "system.peers" })
        {
            try
            {
                peers = (await session.ExecuteAsync(new SimpleStatement($"SELECT peer FROM {table}").SetConsistencyLevel(ConsistencyLevel.LocalOne))
                    .WaitAsync(token).ConfigureAwait(false)).Count();
                break;
            }
            catch (InvalidQueryException) { }
        }
        string Value(string column) => local is null ? "" : Convert.ToString(local.GetValue<object>(column), System.Globalization.CultureInfo.InvariantCulture) ?? "";
        var facts = ServerFacts.Kept(
            ("Engine", endpoint.Engine),
            ("Cluster", Value("cluster_name")),
            ("Version", Value("release_version")),
            ("Data center", string.Join(" · ", new[] { Value("data_center"), Value("rack") }.Where(part => part.Length > 0))),
            ("Nodes", $"{peers + 1:N0}"),
            ("Partitioner", Value("partitioner").Split('.').Last()),
            ("CQL", Value("cql_version")));
        var activity = ServerFacts.Table("Address", "User", "Driver", "Requests", "Stage", "Keyspace");
        string note = "Clients connected to this node.";
        var read = false;
        foreach (var (table, columns) in new[]
        {
            ("system_views.clients", "address, port, username, driver_name, driver_version, request_count, connection_stage, keyspace_name"),
            ("system.clients", "address, port, username, driver_name, driver_version, request_count, connection_stage, keyspace_name")
        })
        {
            try
            {
                foreach (var row in (await session.ExecuteAsync(new SimpleStatement($"SELECT {columns} FROM {table}").SetConsistencyLevel(ConsistencyLevel.LocalOne))
                    .WaitAsync(token).ConfigureAwait(false)).Take(200))
                {
                    string Field(string name) => Convert.ToString(row.GetValue<object>(name), System.Globalization.CultureInfo.InvariantCulture) ?? "";
                    activity.Rows.Add($"{Field("address")}:{Field("port")}", Field("username"),
                        string.Join(" ", new[] { Field("driver_name"), Field("driver_version") }.Where(part => part.Length > 0)),
                        Field("request_count"), Field("connection_stage"), Field("keyspace_name"));
                }
                read = true;
                break;
            }
            catch (InvalidQueryException) { }
            catch (UnauthorizedException) { note = "This account may not read the clients table."; read = true; break; }
        }
        if (!read) note = "This server has no clients table to read (it needs Cassandra 4.0 or later, or ScyllaDB).";
        return new ServerOverview(facts, activity, note);
    }, token);

    public Task<Catalogue> Discover(CancellationToken token) => Read(async session =>
    {
        var check = await Execute(session, new SimpleStatement("SELECT keyspace_name FROM system_schema.keyspaces WHERE keyspace_name = ?",
            endpoint.Keyspace), token).ConfigureAwait(false);
        if (!check.Any()) throw new ArgumentException("The requested keyspace is unavailable.");
        var local = (await Execute(session, new SimpleStatement("SELECT cluster_name, release_version FROM system.local"), token)
            .ConfigureAwait(false)).First();
        var version = local.GetValue<string>("release_version");
        if (Engine == "ScyllaDB")
        {
            version = "Cassandra compatibility " + version;
            try
            {
                var release = (await Execute(session, new SimpleStatement("SELECT version FROM system.versions WHERE key = 'local'"), token)
                    .ConfigureAwait(false)).FirstOrDefault();
                if (release?.GetValue<string>("version") is { Length: > 0 } native) version = native;
            }
            catch (Exception error) when (error is UnauthorizedException or InvalidQueryException)
            {
                // A read-only account may have access only to the Cassandra compatibility release.
            }
        }
        var tables = await Execute(session, new SimpleStatement(
            "SELECT table_name, default_time_to_live, gc_grace_seconds FROM system_schema.tables WHERE keyspace_name = ?", endpoint.Keyspace),
            token).ConfigureAwait(false);
        return new Catalogue(version, local.GetValue<string>("cluster_name") ?? "",
            tables.Select(row => new Table(row.GetValue<string>("table_name"), row.GetValue<int>("default_time_to_live"),
                row.GetValue<int>("gc_grace_seconds"))).OrderBy(table => table.Name, StringComparer.Ordinal).ToArray());
    }, token);

    public Task<Page> Columns(Table table, byte[]? paging, CancellationToken token) => Metadata(table,
        "SELECT column_name, kind, position, type, clustering_order FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?", paging, token);

    public Task<Page> Indexes(Table table, byte[]? paging, CancellationToken token) => Metadata(table,
        """SELECT index_name AS "Index", kind AS "Kind", options AS "Target and options" FROM system_schema.indexes WHERE keyspace_name = ? AND table_name = ?""",
        paging, token);

    Task<Page> Metadata(Table table, string query, byte[]? paging, CancellationToken token) => Read(async session =>
    {
        var result = await Execute(session, Paged(query, paging, endpoint.Keyspace, table.Name), token).ConfigureAwait(false);
        return Materialize(result);
    }, token);

    /// <summary>The table's keys, columns and indexed columns from system_schema, for the data model card.</summary>
    public Task<CqlModel.Model> Model(Table table, CancellationToken token) => Read(async session =>
    {
        var columns = new List<CqlModel.Column>();
        foreach (var row in await Execute(session, new SimpleStatement(
            "SELECT column_name, kind, position, type, clustering_order FROM system_schema.columns WHERE keyspace_name = ? AND table_name = ?",
            endpoint.Keyspace, table.Name), token).ConfigureAwait(false))
            columns.Add(new(row.GetValue<string>("column_name"), row.GetValue<string>("kind"), row.GetValue<int>("position"),
                row.GetValue<string>("type"), (row.GetValue<string>("clustering_order") ?? "none").ToLowerInvariant()));
        var indexed = new List<string>();
        foreach (var row in await Execute(session, new SimpleStatement(
            "SELECT options FROM system_schema.indexes WHERE keyspace_name = ? AND table_name = ?", endpoint.Keyspace, table.Name), token).ConfigureAwait(false))
            if (row.GetValue<IDictionary<string, string>>("options") is { } options && options.TryGetValue("target", out var target))
                indexed.Add(CqlModel.IndexTarget(target));
        return new CqlModel.Model(table.Name, columns, indexed.Distinct().OrderBy(name => name, StringComparer.Ordinal).ToArray());
    }, token);

    /// <summary>The keyspace's indexes and vector columns, with each table's key for labels (README, Cassandra search).</summary>
    public Task<CqlSearch.Reading> SearchTargets(CancellationToken token) => Read(async session =>
    {
        var reading = new CqlSearch.Reading { Keyspace = endpoint.Keyspace };
        var columns = new List<(string Table, string Column, string Kind, int Position, string Type)>();
        foreach (var row in await Execute(session, new SimpleStatement(
            "SELECT table_name, column_name, kind, position, type FROM system_schema.columns WHERE keyspace_name = ?", endpoint.Keyspace), token).ConfigureAwait(false))
            columns.Add((row.GetValue<string>("table_name"), row.GetValue<string>("column_name"), row.GetValue<string>("kind"), row.GetValue<int>("position"), row.GetValue<string>("type")));
        foreach (var row in await Execute(session, new SimpleStatement(
            "SELECT table_name, index_name, kind, options FROM system_schema.indexes WHERE keyspace_name = ?", endpoint.Keyspace), token).ConfigureAwait(false))
        {
            var options = row.GetValue<IDictionary<string, string>>("options") ?? new Dictionary<string, string>();
            reading.Indexes.Add(new(row.GetValue<string>("table_name"), row.GetValue<string>("index_name"), row.GetValue<string>("kind") ?? "",
                options.TryGetValue("target", out var target) ? CqlModel.IndexTarget(target) : "", options.TryGetValue("class_name", out var type) ? type : "",
                string.Join(", ", options.Where(o => o.Key is not ("target" or "class_name")).OrderBy(o => o.Key, StringComparer.Ordinal).Select(o => $"{o.Key}={o.Value}"))));
        }
        reading.Indexes.Sort((a, b) => a.Table != b.Table ? string.CompareOrdinal(a.Table, b.Table) : string.CompareOrdinal(a.Name, b.Name));
        foreach (var table in columns.GroupBy(c => c.Table).OrderBy(g => g.Key, StringComparer.Ordinal))
        {
            reading.Keys[table.Key] = table.Where(c => c.Kind == "partition_key").OrderBy(c => c.Position)
                .Concat(table.Where(c => c.Kind == "clustering").OrderBy(c => c.Position)).Select(c => c.Column).ToList();
            reading.Others[table.Key] = table.Where(c => c.Kind is "regular" or "static" && CqlSearch.Dimensions(c.Type) == 0).Select(c => c.Column).Order(StringComparer.Ordinal).ToList();
            foreach (var column in table.Where(c => CqlSearch.Dimensions(c.Type) > 0).OrderBy(c => c.Column, StringComparer.Ordinal))
            {
                var index = reading.Indexes.FirstOrDefault(i => i.Table == table.Key && i.Target == column.Column && CqlSearch.Sai(i.Class));
                var similarity = index is null ? "" : index.Options.Split(", ").Select(o => o.Split('=', 2)).FirstOrDefault(o => o[0] == "similarity_function")?[1] ?? "COSINE";
                reading.Vectors.Add(new(table.Key, column.Column, CqlSearch.Dimensions(column.Type), index?.Name ?? "", similarity.ToUpperInvariant()));
            }
        }
        return reading;
    }, token);

    /// <summary>
    /// The rows nearest a vector by ORDER BY … ANN OF, scored by the similarity the column's SAI index uses
    /// (README, Cassandra search). Read at LOCAL_ONE, as ANN requires.
    /// </summary>
    public Task<SearchHits.Search> SearchVector(CqlSearch.Reading reading, CqlSearch.VectorColumn target, string text, int limit, CancellationToken token) => Read(async session =>
    {
        if (target.Index.Length == 0) throw new ArgumentException($"{target.Table}.{target.Column} has no storage-attached index; ANN OF needs one.");
        var values = SearchHits.ParseVector(text);
        if (target.Dimensions > 0 && values.Length != target.Dimensions)
            throw new ArgumentException($"{target.Column} holds vectors of {target.Dimensions:N0} numbers; this one has {values.Length:N0}.");
        var literal = CqlSearch.Literal(values);
        var keys = reading.Keys.TryGetValue(target.Table, out var k) ? k : [];
        var shown = (reading.Others.TryGetValue(target.Table, out var o) ? o : []).Take(4).ToList();
        var selected = keys.Concat(shown).ToList();
        var watch = System.Diagnostics.Stopwatch.StartNew();
        RowSet rows;
        try
        {
            rows = await Execute(session, new SimpleStatement(
                $"SELECT {CqlSearch.ScoreFunction(target.Similarity)}({Identifier(target.Column)}, {literal}) AS score{string.Concat(selected.Select(c => ", " + Identifier(c)))} " +
                $"FROM {Identifier(endpoint.Keyspace)}.{Identifier(target.Table)} ORDER BY {Identifier(target.Column)} ANN OF {literal} LIMIT {Math.Clamp(limit, 1, 100)}"), token).ConfigureAwait(false);
        }
        catch (InvalidQueryException error)
        {
            throw new ArgumentException($"The server couldn't run that search: {error.Message}");
        }
        var hits = new List<SearchHits.Hit>();
        foreach (var row in rows)
        {
            string Value(string column) => row.GetValue<object>(column) is { } value ? Convert.ToString(value, CultureInfo.InvariantCulture) ?? "" : "";
            var label = string.Join(" · ", keys.Select(Value));
            var fields = shown.Select(c => (c, Value(c))).Select(f => (f.c, f.Item2.Length > 160 ? f.Item2[..160] + "…" : f.Item2)).ToList();
            hits.Add(new(label, Convert.ToDouble(row.GetValue<object>("score"), CultureInfo.InvariantCulture), "", fields, label));
        }
        return new SearchHits.Search("Vector", $"{target.Table}.{target.Column}", text.Trim(), CqlSearch.ScoreFunction(target.Similarity).Replace('_', ' '), false, hits, watch.Elapsed.TotalMilliseconds);
    }, token);

    /// <summary>
    /// Runs one read-only query with tracing on and reads back what the server recorded in system_traces (README,
    /// Cassandra tracing). The driver waits for the trace to be written.
    /// </summary>
    public Task<CqlTrace.Trace> Trace(string sql, CancellationToken token)
    {
        Validate(sql);
        return Read(async session =>
        {
            await Execute(session, new SimpleStatement($"USE {Identifier(endpoint.Keyspace)}"), token).ConfigureAwait(false);
            var statement = Paged(sql, null);
            statement.EnableTracing();
            var rows = await Execute(session, statement, token).ConfigureAwait(false);
            QueryTrace? trace;
            try { trace = await rows.Info.GetQueryTraceAsync().WaitAsync(TimeSpan.FromSeconds(10), token).ConfigureAwait(false); }
            catch (UnauthorizedException)
            {
                throw new InvalidOperationException("The query ran, but reading its trace needs SELECT on system_traces.sessions and system_traces.events for this account.");
            }
            if (trace is null) throw new InvalidOperationException("The server did not record a trace for this query.");
            var events = trace.Events.Select(e => new CqlTrace.Event(e.Source?.ToString() ?? "", e.ThreadName ?? "", e.SourceElapsedMicros, e.Description ?? "")).ToArray();
            // The driver reports the start as a Windows file time.
            var started = DateTimeOffset.FromFileTime(trace.StartedAt).ToLocalTime().ToString("T", CultureInfo.CurrentCulture);
            return new CqlTrace.Trace(trace.Coordinator?.ToString() ?? "", trace.DurationMicros, trace.RequestType ?? "", started, events);
        }, token);
    }

    public Task<Page> Browse(Table table, byte[]? paging, CancellationToken token) => Read(async session =>
        Materialize(await Execute(session, Paged($"SELECT * FROM {Identifier(endpoint.Keyspace)}.{Identifier(table.Name)}", paging), token)
            .ConfigureAwait(false)), token);

    public Task<Page> Query(string sql, byte[]? paging, CancellationToken token)
    {
        Validate(sql);
        return Read(async session =>
        {
            await Execute(session, new SimpleStatement($"USE {Identifier(endpoint.Keyspace)}"), token).ConfigureAwait(false);
            return Materialize(await Execute(session, Paged(sql, paging), token).ConfigureAwait(false));
        }, token);
    }

    static SimpleStatement Paged(string sql, byte[]? paging, params object[] values)
    {
        var statement = new SimpleStatement(sql, values);
        statement.SetPageSize(100).SetAutoPage(false);
        if (paging is { Length: > 0 }) statement.SetPagingState(paging);
        return statement;
    }

    static Task<RowSet> Execute(ISession session, SimpleStatement statement, CancellationToken token) =>
        session.ExecuteAsync(statement.SetConsistencyLevel(ConsistencyLevel.LocalOne)).WaitAsync(token);

    static Page Materialize(RowSet rows)
    {
        var table = new DataTable { Locale = CultureInfo.InvariantCulture };
        var used = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var column in rows.Columns)
        {
            var name = column.Name;
            for (int suffix = 2; !used.Add(name); suffix++) name = $"{column.Name} ({suffix})";
            table.Columns.Add(name, typeof(string));
        }
        foreach (var row in rows)
        {
            var values = new object[table.Columns.Count];
            for (var index = 0; index < values.Length; index++)
                values[index] = row.IsNull(index) ? DBNull.Value : Display(row.GetValue<object>(index), 0);
            table.Rows.Add(values);
        }
        return new Page(table, rows.PagingState);
    }

    static string Display(object? value, int depth)
    {
        if (depth > 4) return "…";
        if (value is byte[] bytes)
            return $"0x{Convert.ToHexString(bytes.AsSpan(0, Math.Min(bytes.Length, 32)))}{(bytes.Length > 32 ? "…" : "")} · {bytes.Length} bytes";
        if (value is IDictionary map)
        {
            var entries = new List<string>();
            var iterator = map.GetEnumerator();
            using var disposal = iterator as IDisposable;
            while (entries.Count < 12 && iterator.MoveNext())
                entries.Add($"{Display(iterator.Key, depth + 1)}: {Display(iterator.Value, depth + 1)}");
            return "{" + string.Join(", ", entries) + (map.Count > 12 ? ", …}" : "}");
        }
        if (value is IEnumerable sequence && value is not string)
        {
            var items = sequence.Cast<object?>().Take(13).Select(item => Display(item, depth + 1)).ToArray();
            return "[" + string.Join(", ", items.Take(12)) + (items.Length == 13 ? ", …]" : "]");
        }
        var text = value switch
        {
            DateTimeOffset date => date.ToString("O", CultureInfo.InvariantCulture),
            DateTime date => date.ToString("O", CultureInfo.InvariantCulture),
            IFormattable form => form.ToString(null, CultureInfo.InvariantCulture),
            _ => value?.ToString() ?? "NULL"
        };
        if (text.Length > 2400) text = char.IsHighSurrogate(text[2399]) ? text[..2399] + "…" : text[..2400] + "…";
        return text.Replace("\0", "\\0", StringComparison.Ordinal);
    }

    internal static void Validate(string source)
    {
        const string message = "Run one read-only CQL SELECT statement.";
        if (string.IsNullOrWhiteSpace(source) || source.Length > 128 * 1024 || source.Contains('\0')) throw new ArgumentException(message);
        var started = false;
        var ended = false;
        for (int index = 0; index < source.Length;)
        {
            var remaining = source.AsSpan(index);
            var character = source[index];
            if (character is '\t' or '\r' or '\n' or ' ' or '\f') { index++; continue; }
            if (remaining.StartsWith("--") || remaining.StartsWith("//"))
            {
                while (index < source.Length && source[index] is not ('\n' or '\r')) index++;
                continue;
            }
            if (remaining.StartsWith("/*"))
            {
                var close = source.IndexOf("*/", index + 2, StringComparison.Ordinal);
                if (close < 0) throw new ArgumentException(message);
                index = close + 2;
                continue;
            }
            if (ended) throw new ArgumentException(message);
            if (!started)
            {
                if (!remaining.StartsWith("SELECT", StringComparison.OrdinalIgnoreCase) ||
                    (remaining.Length > 6 && (char.IsLetterOrDigit(remaining[6]) || remaining[6] == '_')))
                    throw new ArgumentException(message);
                index += 6;
                started = true;
                continue;
            }
            if (character == ';') { ended = true; index++; continue; }
            if (remaining.StartsWith("$$"))
            {
                var end = source.IndexOf("$$", index + 2, StringComparison.Ordinal);
                if (end < 0) throw new ArgumentException(message);
                index = end + 2;
                continue;
            }
            if (character is '\'' or '"')
            {
                bool closed = false;
                for (++index; index < source.Length;)
                {
                    if (source[index++] != character) continue;
                    if (index < source.Length && source[index] == character) { index++; continue; }
                    closed = true;
                    break;
                }
                if (!closed) throw new ArgumentException(message);
                continue;
            }
            index++;
        }
        if (!started) throw new ArgumentException(message);
    }
}
