using System.Collections;
using System.Data;
using System.Globalization;
using System.Net.Security;
using System.Security.Authentication;
using Cassandra;

namespace DbCowboy;

internal sealed partial class CqlWorkspace
{
    internal sealed record Endpoint(string Host, int Port, string Keyspace, string User, string Password, bool Tls, string Engine);
    internal sealed record Table(string Name, int DefaultTtl, int GraceSeconds)
    {
        public override string ToString() => Name;
    }
    internal sealed record Catalogue(string Version, string ClusterName, IReadOnlyList<Table> Tables);
    internal sealed record Page(DataTable Rows, byte[]? Continuation)
    {
        /// <summary>For browsed rows: each row's primary key as row edits find it again (CqlWorkspace.Edits.cs).</summary>
        public IReadOnlyDictionary<DataRow, object?[]>? Keys { get; init; }
    }
    private readonly Endpoint endpoint;
    public string Identity => $"{(endpoint.Host.Contains(':') ? $"[{endpoint.Host}]" : endpoint.Host)}:{endpoint.Port}/{endpoint.Keyspace}";
    public string Engine => endpoint.Engine;
    public string Keyspace => endpoint.Keyspace;
    /// <summary>The consistency level for reads of table data (rows, queries, traces, write times); see <see cref="CqlCells.Levels"/>.</summary>
    public string ReadConsistency { get; set; } = "LOCAL_ONE";

    static ConsistencyLevel Level(string name) => name switch
    {
        "ONE" => ConsistencyLevel.One,
        "TWO" => ConsistencyLevel.Two,
        "THREE" => ConsistencyLevel.Three,
        "QUORUM" => ConsistencyLevel.Quorum,
        "LOCAL_QUORUM" => ConsistencyLevel.LocalQuorum,
        "ALL" => ConsistencyLevel.All,
        _ => ConsistencyLevel.LocalOne
    };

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
        using var session = await cluster.ConnectAsync().Observed(token).ConfigureAwait(false);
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
            .SetConsistencyLevel(ConsistencyLevel.LocalOne)).Observed(token).ConfigureAwait(false)).FirstOrDefault();
        int peers = 0;
        foreach (var table in new[] { "system.peers_v2", "system.peers" })
        {
            try
            {
                peers = (await session.ExecuteAsync(new SimpleStatement($"SELECT peer FROM {table}").SetConsistencyLevel(ConsistencyLevel.LocalOne))
                    .Observed(token).ConfigureAwait(false)).Count();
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
            // ScyllaDB's system.clients has no request_count or keyspace_name.
            ("system.clients", "address, port, username, driver_name, driver_version, connection_stage")
        })
        {
            try
            {
                foreach (var row in (await session.ExecuteAsync(new SimpleStatement($"SELECT {columns} FROM {table}").SetConsistencyLevel(ConsistencyLevel.LocalOne))
                    .Observed(token).ConfigureAwait(false)).Take(200))
                {
                    string Field(string name) => row.GetColumn(name) is null ? "" : Convert.ToString(row.GetValue<object>(name), System.Globalization.CultureInfo.InvariantCulture) ?? "";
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
    public Task<CqlModel.Model> Model(Table table, CancellationToken token) => Read(session => ReadModel(session, table.Name, token), token);

    async Task<CqlModel.Model> ReadModel(ISession session, string tableName, CancellationToken token)
    {
        var table = new Table(tableName, 0, 0);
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
    }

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
            var rows = await Execute(session, statement, token, Level(ReadConsistency)).ConfigureAwait(false);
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

    /// <summary>A value as the workspace shows it, or empty when the column is missing or null.</summary>
    static string Text(Row row, string column) =>
        row.GetColumn(column) is null || row.IsNull(column) ? "" : Display(row.GetValue<object>(column), 0);

    static int Count(Row row, string column) =>
        row.GetColumn(column) is null || row.IsNull(column) ? 0 : row.GetValue<object>(column) is IEnumerable items ? items.Cast<object>().Count() : 0;

    /// <summary>
    /// Every node with its data center, rack, release, tokens, host ID and schema version, and on ScyllaDB the tablets
    /// of each table from system.tablets (README, Cassandra cluster).
    /// </summary>
    public Task<CqlCluster.Reading> Topology(CancellationToken token) => Read(async session =>
    {
        var reading = new CqlCluster.Reading { Engine = endpoint.Engine, Keyspace = endpoint.Keyspace };
        foreach (var row in await Execute(session, new SimpleStatement(
            "SELECT broadcast_address, listen_address, data_center, rack, release_version, tokens, host_id, schema_version FROM system.local WHERE key = 'local'"), token).ConfigureAwait(false))
            reading.Nodes.Add(new(Text(row, "broadcast_address").OrIfEmpty(Text(row, "listen_address")).OrIfEmpty(endpoint.Host), Text(row, "data_center"), Text(row, "rack"),
                Text(row, "release_version"), Count(row, "tokens"), Text(row, "host_id"), Text(row, "schema_version"), true));
        foreach (var table in new[] { "system.peers_v2", "system.peers" })
        {
            try
            {
                foreach (var row in (await Execute(session, new SimpleStatement(
                    $"SELECT peer, data_center, rack, release_version, tokens, host_id, schema_version FROM {table}"), token).ConfigureAwait(false)).Take(1000))
                    reading.Nodes.Add(new(Text(row, "peer"), Text(row, "data_center"), Text(row, "rack"), Text(row, "release_version"), Count(row, "tokens"),
                        Text(row, "host_id"), Text(row, "schema_version"), false));
                break;
            }
            catch (InvalidQueryException) { }
        }
        if (endpoint.Engine != "ScyllaDB") { reading.TabletNote = CqlCluster.CassandraTablets; return reading; }
        try
        {
            var tablets = new Dictionary<(string, string), (int Count, Dictionary<string, int> Replicas)>();
            foreach (var row in (await Execute(session, new SimpleStatement("SELECT keyspace_name, table_name, replicas FROM system.tablets"), token).ConfigureAwait(false)).Take(200_000))
            {
                var key = (Text(row, "keyspace_name"), Text(row, "table_name"));
                if (!tablets.TryGetValue(key, out var entry)) tablets[key] = entry = (0, new(StringComparer.OrdinalIgnoreCase));
                entry.Count++;
                if (!row.IsNull("replicas") && row.GetValue<object>("replicas") is IEnumerable replicas)
                    foreach (var replica in replicas)
                        if (replica is System.Runtime.CompilerServices.ITuple { Length: > 0 } pair && pair[0]?.ToString() is { } host)
                            entry.Replicas[host] = entry.Replicas.GetValueOrDefault(host) + 1;
                tablets[key] = entry;
            }
            reading.Tablets.AddRange(tablets.OrderBy(t => t.Key.Item1, StringComparer.Ordinal).ThenBy(t => t.Key.Item2, StringComparer.Ordinal)
                .Select(t => new CqlCluster.TabletTable(t.Key.Item1, t.Key.Item2, t.Value.Count, t.Value.Replicas)));
            if (reading.Tablets.Count == 0) reading.TabletNote = CqlCluster.NoTablets;
        }
        catch (UnauthorizedException) { reading.TabletNote = CqlCluster.Denied("system.tablets"); }
        catch (InvalidQueryException) { reading.TabletNote = "This ScyllaDB has no system.tablets; tablets need ScyllaDB 6.0 or later."; }
        return reading;
    }, token);

    /// <summary>ScyllaDB's records of large partitions, rows and cells in this keyspace (README, Cassandra hot spots).</summary>
    public Task<CqlCluster.Spots> HotSpots(CancellationToken token) => Read(async session =>
    {
        var spots = new CqlCluster.Spots { Engine = endpoint.Engine, Keyspace = endpoint.Keyspace };
        if (endpoint.Engine != "ScyllaDB") return spots;
        var denied = new List<string>();
        foreach (var (table, kind, size) in new[] { ("large_partitions", "partition", "partition_size"), ("large_rows", "row", "row_size"), ("large_cells", "cell", "cell_size") })
        {
            try
            {
                foreach (var row in (await Execute(session, new SimpleStatement($"SELECT * FROM system.{table}"), token).ConfigureAwait(false)).Take(5000))
                {
                    if (Text(row, "keyspace_name") != endpoint.Keyspace) { spots.Elsewhere++; continue; }
                    spots.Items.Add(new(kind, Text(row, "table_name"), (long)ServerFacts.Number(Text(row, size)), Text(row, "partition_key"), Text(row, "clustering_key"),
                        Text(row, "column_name"), (long)Math.Max(0, ServerFacts.Number(Text(row, "rows")) is var n && double.IsFinite(n) ? n : 0), Text(row, "compaction_time")));
                }
            }
            catch (UnauthorizedException) { denied.Add("system." + table); }
            catch (InvalidQueryException) { spots.Note = $"This ScyllaDB has no system.{table}."; }
        }
        if (denied.Count > 0) spots.Note = CqlCluster.Denied(string.Join(", ", denied));
        return spots;
    }, token);

    /// <summary>
    /// Thread pools, caches, running compactions and clients from Cassandra 4.0+ virtual tables, or ScyllaDB's
    /// system.clients and system.runtime_info (README, Cassandra node health).
    /// </summary>
    public Task<CqlCluster.Health> Health(CancellationToken token) => Read(async session =>
    {
        var health = new CqlCluster.Health { Engine = endpoint.Engine };
        var scylla = endpoint.Engine == "ScyllaDB";
        async Task<System.Data.DataTable?> Table(string key, string source, string columns)
        {
            try { return Materialize(await Execute(session, new SimpleStatement($"SELECT {columns} FROM {source}"), token).ConfigureAwait(false)).Rows; }
            catch (UnauthorizedException) { health.Notes[key] = CqlCluster.Denied(source); }
            catch (InvalidQueryException) { health.Notes[key] = CqlCluster.Missing(source, endpoint.Engine); }
            return null;
        }
        if (scylla)
        {
            health.Notes["pools"] = "ScyllaDB has no thread pool table: it runs one thread per core and schedules work itself.";
            health.Notes["caches"] = "ScyllaDB has no caches table; its row cache counters are under Runtime.";
            health.Notes["tasks"] = "ScyllaDB has no virtual table of running compactions; nodetool compactionstats lists them.";
            // ScyllaDB's system.clients has no request counts.
            health.Clients = await Table("clients", "system.clients", "username, driver_name, driver_version, shard_id").ConfigureAwait(false);
            health.Runtime = await Table("runtime", "system.runtime_info", "group, item, value").ConfigureAwait(false);
        }
        else
        {
            health.Pools = await Table("pools", "system_views.thread_pools", "name, active_tasks, active_tasks_limit, blocked_tasks, blocked_tasks_all_time, completed_tasks, pending_tasks").ConfigureAwait(false);
            health.Caches = await Table("caches", "system_views.caches", "name, capacity_bytes, entry_count, hit_ratio, request_count, size_bytes").ConfigureAwait(false);
            health.Tasks = await Table("tasks", "system_views.sstable_tasks", "keyspace_name, table_name, kind, progress, total, unit").ConfigureAwait(false);
            health.Clients = await Table("clients", "system_views.clients", "username, driver_name, driver_version, request_count").ConfigureAwait(false);
        }
        return health;
    }, token);

    /// <summary>A table's options from system_schema.tables (and scylla_tables), with its keyspace's replication (README, Cassandra schema).</summary>
    public Task<CqlSchema.Options> Options(Table table, CancellationToken token) => Read(async session =>
    {
        var options = new CqlSchema.Options { Engine = endpoint.Engine, Keyspace = endpoint.Keyspace, Table = table.Name };
        async Task Add(string source, string label)
        {
            var rows = await Execute(session, new SimpleStatement($"SELECT * FROM {source} WHERE keyspace_name = ? AND table_name = ?", endpoint.Keyspace, table.Name), token)
                .ConfigureAwait(false);
            var row = rows.FirstOrDefault();
            if (row is null) return;
            foreach (var column in rows.Columns)
                if (column.Name is not ("keyspace_name" or "table_name"))
                    options.Values.Add(new(column.Name, Text(row, column.Name), label));
        }
        await Add("system_schema.tables", "").ConfigureAwait(false);
        if (options.Values.Count == 0) throw new ArgumentException($"{table.Name} is no longer in system_schema.tables.");
        var keyspace = (await Execute(session, new SimpleStatement("SELECT replication, durable_writes FROM system_schema.keyspaces WHERE keyspace_name = ?", endpoint.Keyspace), token)
            .ConfigureAwait(false)).FirstOrDefault();
        if (keyspace is not null) { options.Replication = Text(keyspace, "replication"); options.DurableWrites = Text(keyspace, "durable_writes").ToLowerInvariant() == "true" ? "Yes" : "No"; }
        if (endpoint.Engine == "ScyllaDB")
        {
            try
            {
                await Add("system_schema.scylla_tables", "ScyllaDB").ConfigureAwait(false);
                var tablets = (await Execute(session, new SimpleStatement("SELECT initial_tablets FROM system_schema.scylla_keyspaces WHERE keyspace_name = ?", endpoint.Keyspace), token)
                    .ConfigureAwait(false)).FirstOrDefault();
                options.Tablets = tablets is null || tablets.IsNull("initial_tablets") ? "Off: this keyspace uses vnodes" :
                    Text(tablets, "initial_tablets") is "0" ? "On" : $"On, starting with {Text(tablets, "initial_tablets")}";
            }
            catch (InvalidQueryException) { }
        }
        return options;
    }, token);

    /// <summary>The keyspace's types, materialized views, functions and aggregates, and its DESCRIBE output (README, Cassandra schema).</summary>
    public Task<CqlSchema.Objects> Objects(CancellationToken token) => Read(async session =>
    {
        var objects = new CqlSchema.Objects { Engine = endpoint.Engine, Keyspace = endpoint.Keyspace };
        Task<RowSet> Schema(string query) => Execute(session, new SimpleStatement(query, endpoint.Keyspace), token);
        static IReadOnlyList<string> List(Row row, string column) =>
            row.GetColumn(column) is null || row.IsNull(column) ? [] : (row.GetValue<object>(column) as IEnumerable)?.Cast<object>().Select(o => o?.ToString() ?? "").ToList() ?? [];
        foreach (var row in await Schema("SELECT type_name, field_names, field_types FROM system_schema.types WHERE keyspace_name = ?").ConfigureAwait(false))
            objects.Types.Add(new(Text(row, "type_name"), CqlSchema.Pairs(List(row, "field_names"), List(row, "field_types"))));
        foreach (var row in await Schema("SELECT view_name, base_table_name, where_clause, include_all_columns FROM system_schema.views WHERE keyspace_name = ?").ConfigureAwait(false))
            objects.Views.Add(new(Text(row, "view_name"), Text(row, "base_table_name"), Text(row, "where_clause"), !row.IsNull("include_all_columns") && row.GetValue<bool>("include_all_columns")));
        foreach (var row in await Schema("SELECT function_name, argument_names, argument_types, return_type, language, called_on_null_input, body FROM system_schema.functions WHERE keyspace_name = ?").ConfigureAwait(false))
            objects.Functions.Add(new(Text(row, "function_name"), CqlSchema.Pairs(List(row, "argument_names"), List(row, "argument_types")), Text(row, "return_type"),
                Text(row, "language"), !row.IsNull("called_on_null_input") && row.GetValue<bool>("called_on_null_input"), Text(row, "body")));
        foreach (var row in await Schema("SELECT aggregate_name, argument_types, state_func, state_type, final_func, initcond, return_type FROM system_schema.aggregates WHERE keyspace_name = ?").ConfigureAwait(false))
            objects.Aggregates.Add(new(Text(row, "aggregate_name"), string.Join(", ", List(row, "argument_types")), Text(row, "state_func"), Text(row, "state_type"),
                Text(row, "final_func"), Text(row, "initcond"), Text(row, "return_type")));
        try
        {
            foreach (var row in (await Execute(session, new SimpleStatement($"DESCRIBE KEYSPACE {Identifier(endpoint.Keyspace)}"), token).ConfigureAwait(false)).Take(2000))
                objects.Describe.Add(new(Text(row, "type"), Text(row, "name"), row.GetColumn("create_statement") is null || row.IsNull("create_statement") ? "" : row.GetValue<string>("create_statement")));
        }
        catch (Exception error) when (error is SyntaxError or InvalidQueryException) { objects.DescribeNote = CqlSchema.NoDescribe; }
        catch (UnauthorizedException) { objects.DescribeNote = "This account may not run DESCRIBE on this keyspace."; }
        return objects;
    }, token);

    /// <summary>
    /// Each cell's write time and remaining TTL for one row of a result, found again by its primary key (README,
    /// Cassandra cells). <paramref name="value"/> gives a column's shown text, or null when the result lacks it.
    /// </summary>
    public Task<(string Key, IReadOnlyList<CqlCells.Cell> Cells)> CellTimes(string table, Func<string, string?> value, CancellationToken token) => Read<(string, IReadOnlyList<CqlCells.Cell>)>(async session =>
    {
        var model = await ReadModel(session, table, token).ConfigureAwait(false);
        if (model.Columns.Count == 0) throw new ArgumentException($"{table} is not a table in {endpoint.Keyspace}.");
        var plan = CqlCells.Lookup(endpoint.Keyspace, model, value);
        if (plan.Problem.Length > 0) throw new ArgumentException(plan.Problem);
        var row = (await Execute(session, new SimpleStatement(plan.Statement), token, Level(ReadConsistency)).ConfigureAwait(false)).FirstOrDefault()
                  ?? throw new InvalidOperationException("No row has this key any more; it may have been deleted or expired since it was read.");
        var cells = plan.Others.Where(c => c.Kind is "Partition key" or "Clustering").ToList();
        for (int i = 0; i < plan.Read.Count; i++)
        {
            var c = plan.Read[i];
            long? written = row.IsNull(i * 3) ? null : row.GetValue<long>(i * 3);
            int? ttl = row.IsNull(i * 3 + 1) ? null : row.GetValue<int>(i * 3 + 1);
            cells.Add(new(c.Name, c.Kind == "static" ? "Static" : "Regular", c.Type, row.IsNull(i * 3 + 2) ? "NULL" : Display(row.GetValue<object>(i * 3 + 2), 0), written, ttl, ""));
        }
        cells.AddRange(plan.Others.Where(c => c.Kind is not ("Partition key" or "Clustering")));
        return (plan.Key, cells);
    }, token);

    public Task<Page> Browse(Table table, byte[]? paging, CancellationToken token) => Read(async session =>
    {
        // Row edits find a browsed row again by its primary key, so the key is read too, exactly, with toJson() after
        // the table's own columns (in SELECT *'s order) and kept beside the grid instead of in it.
        var shape = await EditShape(session, table.Name, token).ConfigureAwait(false);
        if (shape is null)
            return Materialize(await Execute(session, Paged($"SELECT * FROM {Identifier(endpoint.Keyspace)}.{Identifier(table.Name)}", paging), token,
                Level(ReadConsistency)).ConfigureAwait(false));
        var select = string.Join(", ", shape.Columns.Select(c => Identifier(c.Name)).Concat(shape.PrimaryKey.Select(c => $"toJson({Identifier(c.Name)})")));
        return Materialize(await Execute(session, Paged($"SELECT {select} FROM {Identifier(endpoint.Keyspace)}.{Identifier(table.Name)}", paging), token,
            Level(ReadConsistency)).ConfigureAwait(false), shape);
    }, token);

    public Task<Page> Query(string sql, byte[]? paging, CancellationToken token)
    {
        Validate(sql);
        return Read(async session =>
        {
            await Execute(session, new SimpleStatement($"USE {Identifier(endpoint.Keyspace)}"), token).ConfigureAwait(false);
            return Materialize(await Execute(session, Paged(sql, paging), token, Level(ReadConsistency)).ConfigureAwait(false));
        }, token);
    }

    static SimpleStatement Paged(string sql, byte[]? paging, params object[] values)
    {
        var statement = new SimpleStatement(sql, values);
        statement.SetPageSize(100).SetAutoPage(false);
        if (paging is { Length: > 0 }) statement.SetPagingState(paging);
        return statement;
    }

    static Task<RowSet> Execute(ISession session, SimpleStatement statement, CancellationToken token, ConsistencyLevel level = ConsistencyLevel.LocalOne) =>
        session.ExecuteAsync(statement.SetConsistencyLevel(level)).Observed(token);

    /// <summary>
    /// The rows as display strings. With a shape, the last columns are the primary key read with toJson(): kept per
    /// row in <see cref="Page.Keys"/> in the form row edits use, not shown.
    /// </summary>
    static Page Materialize(RowSet rows, CqlEdits.Shape? shape = null)
    {
        var table = new DataTable { Locale = CultureInfo.InvariantCulture };
        var used = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var keys = shape is null ? null : new Dictionary<DataRow, object?[]>();
        foreach (var column in rows.Columns.SkipLast(shape?.PrimaryKey.Count ?? 0))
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
            var added = table.Rows.Add(values);
            if (keys is not null && RowKey(row, values.Length, shape!) is { } key) keys[added] = key;
        }
        return new Page(table, rows.PagingState) { Keys = keys };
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

internal static class DriverTasks
{
    /// <summary>
    /// Waits for a driver task until the token is cancelled. A cancelled wait leaves the task running against a cluster
    /// that is about to be disposed, and its later failure ("Control Connection has been disposed") would otherwise
    /// reach the finalizer unobserved, so it is observed here.
    /// </summary>
    public static Task<T> Observed<T>(this Task<T> task, CancellationToken token)
    {
        if (!task.IsCompleted)
            _ = task.ContinueWith(static done => _ = done.Exception, CancellationToken.None,
                TaskContinuationOptions.OnlyOnFaulted | TaskContinuationOptions.ExecuteSynchronously, TaskScheduler.Default);
        return task.WaitAsync(token);
    }
}
