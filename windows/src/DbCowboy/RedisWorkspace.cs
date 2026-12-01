using System.Globalization;
using System.Text;
using System.Text.Json;
using StackExchange.Redis;

namespace DbCowboy;

internal sealed partial class RedisWorkspace : IDisposable
{
    const int ScanCount = 100;
    const string HashScan = "HSCAN";
    const int MaxPreview = 2048;
    const int EntryPageSize = 100;
    const int ValueLimit = 4096;
    static readonly UTF8Encoding Utf8 = new(false, true);

    internal sealed record Endpoint(string Host, int Port, int Database, string? User, string? Password, bool Tls)
    {
        public string Identity => $"{(Host.Contains(':') ? $"[{Host}]" : Host)}:{Port} · DB {Database}";
    }

    internal sealed record ScanPage<T>(IReadOnlyList<T> Items, string Cursor, bool Limited);
    internal sealed record KeyGroup(string Label, IReadOnlyList<byte[]> Keys);
    internal sealed record Entry(string Name, string Value);
    internal sealed record Inspection(string Type, long TtlMilliseconds, long? Count, IReadOnlyList<Entry> Entries, string Cursor, bool Limited);

    internal static string DescribeExpiration(long milliseconds)
    {
        if (milliseconds == -2) return "Key unavailable";
        if (milliseconds == -1) return "No expiration";
        var seconds = milliseconds / 1_000;
        if (seconds >= 86_400) return FormattableString.Invariant($"{seconds / 86_400} d {seconds / 3_600 % 24} h");
        if (seconds >= 3_600) return FormattableString.Invariant($"{seconds / 3_600} h {seconds / 60 % 60} m");
        if (seconds >= 60) return FormattableString.Invariant($"{seconds / 60} m {seconds % 60} s");
        if (seconds > 0) return FormattableString.Invariant($"{seconds} s");
        return "Less than 1 s";
    }

    internal static IEnumerable<KeyGroup> GroupKeys(IReadOnlyList<byte[]> keys) =>
        keys.GroupBy(key =>
        {
            var separator = Array.IndexOf(key, (byte)':');
            return separator > 0 ? Convert.ToHexString(key.AsSpan(0, separator)) : "";
        }).Select(group => new KeyGroup(
            group.Key.Length == 0 ? "Other keys" : Display(Convert.FromHexString(group.Key)) + ":*",
            group.ToArray()));

    readonly ConnectionMultiplexer connection;
    readonly IDatabase database;
    /// <summary>The endpoint with its password, for the connection reviewed edits apply on (RedisWorkspace.Edits.cs).</summary>
    readonly Endpoint signIn;
    public Endpoint Target { get; }

    RedisWorkspace(ConnectionMultiplexer connection, Endpoint target, bool cluster)
    {
        this.connection = connection;
        database = connection.GetDatabase(target.Database);
        signIn = target;
        Target = target with { Password = null };
        Cluster = cluster;
    }

    /// <summary>
    /// Connected to a Redis Cluster node (README, Redis cluster). Key reads go to the node that owns each key's slot;
    /// commands without a key, such as SCAN and INFO, go to the node in the URI, so key browsing lists that node's keys.
    /// </summary>
    public bool Cluster { get; }

    /// <summary>The server in the connection URI.</summary>
    IServer Node() => connection.GetServer(Target.Host, Target.Port);

    internal static Endpoint Parse(string address)
    {
        if (!Uri.TryCreate(address, UriKind.Absolute, out var uri) ||
            uri.Scheme is not ("redis" or "rediss") || uri.HostNameType == UriHostNameType.Unknown ||
            uri.Query.Length != 0 || uri.Fragment.Length != 0 || uri.Port == 0)
            throw new ArgumentException("Enter a redis:// or rediss:// URI with an optional database number.");

        var path = uri.AbsolutePath.Length > 0 ? uri.AbsolutePath[1..] : "";
        int number = 0;
        if (path.Length != 0 && (!int.TryParse(path, NumberStyles.None, CultureInfo.InvariantCulture, out number) ||
            uri.AbsolutePath != $"/{path}"))
            throw new ArgumentException("The Redis database must be a nonnegative number.");
        var credentials = uri.UserInfo.Split(':', 2);
        if (credentials.Length == 1 && credentials[0].Length != 0)
            throw new ArgumentException("Include a password after the colon in the Redis URI.");

        string? user = credentials[0].Length == 0 ? null : Uri.UnescapeDataString(credentials[0]);
        string? password = credentials.Length == 2 ? Uri.UnescapeDataString(credentials[1]) : null;
        // AUTH over plain TCP sends the password in clear text; only allow that on this machine.
        if (password is not null && uri.Scheme == "redis" && !uri.IsLoopback)
            throw new ArgumentException("Use rediss:// to send a Redis password to a remote server.");
        return new Endpoint(uri.IdnHost.Trim('[', ']'), uri.Port == -1 ? 6379 : uri.Port,
            number, user, password, uri.Scheme == "rediss");
    }

    /// <summary>The address to save, checked by <see cref="Parse"/>, and the password it carried.</summary>
    internal static (string Address, string Password) SplitPassword(string address)
    {
        address = address.Trim();
        return (EngineAddress.WithoutPassword(address), Parse(address).Password ?? "");
    }

    public static async Task<RedisWorkspace> Connect(string address, CancellationToken token)
    {
        var target = Parse(address);
        var options = new ConfigurationOptions
        {
            EndPoints = { { target.Host, target.Port } },
            User = target.User,
            Password = target.Password,
            Ssl = target.Tls,
            Protocol = RedisProtocol.Resp2,
            DefaultDatabase = target.Database,
            AbortOnConnectFail = true,
            ConnectRetry = 0,
            ConnectTimeout = 5_000,
            SyncTimeout = 5_000,
            AsyncTimeout = 5_000,
            BacklogPolicy = BacklogPolicy.FailFast,
            // The library counts INFO and CLIENT LIST as admin commands. This workspace sends only the reads written
            // in this class, never a command the user types, and the server's ACL still decides what is allowed.
            AllowAdmin = true
        };
        var pending = ConnectionMultiplexer.ConnectAsync(options);
        ConnectionMultiplexer? connected = null;
        try
        {
            connected = await pending.WaitAsync(token).ConfigureAwait(false);
            var server = connected.GetServer(options.EndPoints[0]);
            if (server.ServerType is not (ServerType.Standalone or ServerType.Cluster))
                throw new ArgumentException("Choose a standalone Redis endpoint or a Redis Cluster node for key browsing.");
            if (server.ServerType == ServerType.Cluster && target.Database != 0)
                throw new ArgumentException("A Redis Cluster has only database 0. Connect without a database number, or with /0.");
            var session = new RedisWorkspace(connected, target, server.ServerType == ServerType.Cluster);
            await session.Execute("PING", token).ConfigureAwait(false);
            return session;
        }
        catch
        {
            if (connected is not null) connected.Dispose();
            else if (token.IsCancellationRequested) _ = DisposeConnectionWhenReady(pending);
            throw;
        }
    }

    static async Task DisposeConnectionWhenReady(Task<ConnectionMultiplexer> pending)
    {
        try { (await pending.ConfigureAwait(false)).Dispose(); }
        catch (RedisException) { }
    }

    /// <summary>Reads INFO into its sections' name and value pairs.</summary>
    internal static Dictionary<string, string> ParseInfo(string text)
    {
        var values = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var line in text.Split('\n'))
        {
            var trimmed = line.TrimEnd('\r');
            if (trimmed.Length == 0 || trimmed[0] == '#') continue;
            var colon = trimmed.IndexOf(':');
            if (colon > 0) values[trimmed[..colon]] = trimmed[(colon + 1)..];
        }
        return values;
    }

    /// <summary>
    /// Version, uptime, memory, throughput, cache hit rate, persistence and replication from INFO, and the connected
    /// clients from CLIENT LIST when the account may run it.
    /// </summary>
    public async Task<ServerOverview> ServerStatus(CancellationToken token)
    {
        // The library's own server calls, which it allows without admin mode; the server's ACL still decides.
        var server = Node();
        var info = ParseInfo(await server.InfoRawAsync().WaitAsync(token).ConfigureAwait(false) ?? "");
        string Get(string name) => info.TryGetValue(name, out var value) ? value : "";
        var lastSave = long.TryParse(Get("rdb_last_save_time"), out var seconds) && seconds > 0
            ? DateTimeOffset.FromUnixTimeSeconds(seconds).ToLocalTime().ToString("g", System.Globalization.CultureInfo.CurrentCulture) : "";
        var facts = ServerFacts.Kept(
            ("Version", RedisLive.Product(info)),
            ("Mode", Get("redis_mode") + (Cluster ? " · key browsing lists this node's keys" : "")),
            ("Role", Get("role")),
            ("Up for", ServerFacts.Uptime(ServerFacts.Number(Get("uptime_in_seconds")))),
            ("Clients", Get("connected_clients")),
            ("Memory in use", Get("used_memory_human").Length == 0 ? "" :
                $"{Get("used_memory_human")} · peak {Get("used_memory_peak_human")}" + (Get("maxmemory_human") is { Length: > 0 } cap && cap != "0B" ? $" · limit {cap}" : "")),
            ("Fragmentation ratio", Get("mem_fragmentation_ratio")),
            ("Eviction policy", Get("maxmemory_policy")),
            ("Operations per second", Get("instantaneous_ops_per_sec")),
            ("Cache hit rate", ServerFacts.HitRate(ServerFacts.Number(Get("keyspace_hits")), ServerFacts.Number(Get("keyspace_misses")))),
            ("Last snapshot", lastSave),
            ("Persistence", RedisLive.Persistence(new RedisLive.Sample(DateTimeOffset.Now, info))));
        var activity = ServerFacts.Table("Client", "Address", "Name", "Database", "Seconds idle", "Last command");
        string note;
        try
        {
            foreach (var client in (await server.ClientListAsync().WaitAsync(token).ConfigureAwait(false)).Take(200))
                activity.Rows.Add(client.Id.ToString(System.Globalization.CultureInfo.InvariantCulture), client.Address?.ToString() ?? "",
                    client.Name ?? "", client.Database.ToString(System.Globalization.CultureInfo.InvariantCulture),
                    client.IdleSeconds.ToString(System.Globalization.CultureInfo.InvariantCulture), client.LastCommand ?? "");
            note = "Connected clients. The connection DB Cowboy is using is included.";
        }
        catch (RedisServerException error) when (error.Message.Contains("NOPERM", StringComparison.Ordinal) || error.Message.Contains("permission", StringComparison.OrdinalIgnoreCase))
        { note = "Listing clients needs the CLIENT LIST permission for this account."; }
        return new ServerOverview(facts, activity, note);
    }

    /// <summary>
    /// A sample of up to <see cref="RedisMemory.SampleSize"/> keys from SCAN, each measured with MEMORY USAGE and
    /// described by TYPE, OBJECT ENCODING, OBJECT IDLETIME (OBJECT FREQ under an LFU policy) and PTTL, sent together so
    /// the sample costs few round trips. Keys that vanish while being read are left out.
    /// </summary>
    public async Task<RedisMemory.Sample> Memory(CancellationToken token)
    {
        var server = Node();
        var info = ParseInfo(await server.InfoRawAsync().WaitAsync(token).ConfigureAwait(false) ?? "");
        var lfu = info.TryGetValue("maxmemory_policy", out var policy) && policy.Contains("lfu", StringComparison.Ordinal);
        var size = (long)await Execute("DBSIZE", token).ConfigureAwait(false);
        var seen = new HashSet<string>(StringComparer.Ordinal);
        var keys = new List<byte[]>();
        string cursor = "0";
        int rounds = 0;
        do
        {
            var (next, found) = ReadScan(await Execute("SCAN", token, cursor, "COUNT", 1000).ConfigureAwait(false));
            foreach (var key in found.Select(Bytes))
                if (keys.Count < RedisMemory.SampleSize && seen.Add(Convert.ToBase64String(key))) keys.Add(key);
            cursor = next;
        } while (cursor != "0" && keys.Count < RedisMemory.SampleSize && ++rounds < 200);
        var complete = cursor == "0";
        var measured = new List<RedisMemory.Key>();
        foreach (var batch in keys.Chunk(200))
        {
            token.ThrowIfCancellationRequested();
            var reads = batch.Select(raw =>
            {
                RedisKey key = raw;
                Task<RedisResult> Safe(string command, params object[] arguments) =>
                    database.ExecuteAsync(command, arguments).ContinueWith(task => task.IsCompletedSuccessfully ? task.Result : RedisResult.Create(RedisValue.Null),
                        TaskScheduler.Default);
                return (Raw: raw, Usage: Safe("MEMORY", "USAGE", key, "SAMPLES", 5), Type: Safe("TYPE", key), Encoding: Safe("OBJECT", "ENCODING", key),
                    Age: Safe("OBJECT", lfu ? "FREQ" : "IDLETIME", key), Ttl: Safe("PTTL", key));
            }).ToList();
            await Task.WhenAll(reads.SelectMany(r => new[] { r.Usage, r.Type, r.Encoding, r.Age, r.Ttl })).WaitAsync(token).ConfigureAwait(false);
            foreach (var read in reads)
            {
                var usage = read.Usage.Result;
                if (usage.IsNull) continue;
                var display = Display(read.Raw);
                long Number(RedisResult result) => result.IsNull ? -1 : (long)result;
                measured.Add(new(display, RedisMemory.PrefixOf(display), (string?)read.Type.Result ?? "none", (string?)read.Encoding.Result ?? "",
                    (long)usage, lfu ? -1 : Number(read.Age.Result), lfu ? Number(read.Age.Result) : -1, Number(read.Ttl.Result)));
            }
        }
        return new RedisMemory.Sample(size, measured, complete && measured.Count == keys.Count, lfu, info);
    }

    /// <summary>A reply as text: bulk strings, numbers and simple strings; nested replies as their parts joined.</summary>
    static string Text(RedisResult result)
    {
        if (result.IsNull) return "";
        if (result.Resp2Type == ResultType.Array)
            return "[" + string.Join(", ", ((RedisResult[]?)result ?? []).Select(Text)) + "]";
        if (result.Resp2Type == ResultType.BulkString) return Display((byte[]?)result ?? []);
        return result.ToString() ?? "";
    }

    /// <summary>The name and value pairs of a flat INFO-style reply (BF.INFO, TS.INFO, FT.INFO and the like).</summary>
    static List<(string Name, string Value)> Pairs(RedisResult result)
    {
        var items = (RedisResult[]?)result ?? [];
        var pairs = new List<(string, string)>();
        for (int i = 0; i + 1 < items.Length; i += 2) pairs.Add((Text(items[i]), Text(items[i + 1])));
        return pairs;
    }

    /// <summary>
    /// The loaded modules, Search indexes and the module keys in a sample of up to 2,000 keys (README, Redis modules).
    /// FT._LIST and FT.INFO need their own permissions; without them the indexes say so.
    /// </summary>
    public async Task<RedisModules.Reading> Modules(CancellationToken token)
    {
        var reading = new RedisModules.Reading();
        var server = Node();
        var info = await server.InfoRawAsync().WaitAsync(token).ConfigureAwait(false) ?? "";
        var values = ParseInfo(info);
        reading.Server = RedisLive.Product(values);
        reading.Modules.AddRange(RedisModules.ParseModules(await server.InfoRawAsync("modules").WaitAsync(token).ConfigureAwait(false) ?? ""));
        if (reading.Modules.Any(m => m.Name == "search"))
        {
            try
            {
                var names = ((RedisResult[]?)await Execute("FT._LIST", token).ConfigureAwait(false) ?? []).Select(Text).Order(StringComparer.Ordinal).Take(100).ToList();
                reading.Indexes = [];
                foreach (var name in names)
                {
                    var raw = (RedisResult[]?)await Execute("FT.INFO", token, name).ConfigureAwait(false) ?? [];
                    string on = "", prefixes = "", fields = "";
                    long documents = 0;
                    for (int i = 0; i + 1 < raw.Length; i += 2)
                    {
                        switch (Text(raw[i]))
                        {
                            case "index_definition":
                                foreach (var (key, value) in Pairs(raw[i + 1]))
                                    if (key == "key_type") on = value; else if (key == "prefixes") prefixes = value.Trim('[', ']');
                                break;
                            case "attributes":
                                fields = string.Join(", ", ((RedisResult[]?)raw[i + 1] ?? []).Select(attribute =>
                                {
                                    var parts = Pairs(attribute);
                                    string Part(string n) => parts.FirstOrDefault(p => p.Name == n).Value ?? "";
                                    return $"{Part("attribute")} {Part("type")}".Trim();
                                }));
                                break;
                            case "num_docs":
                                long.TryParse(Text(raw[i + 1]), NumberStyles.Float, CultureInfo.InvariantCulture, out documents);
                                break;
                        }
                    }
                    reading.Indexes.Add(new(name, on, prefixes, documents, fields));
                }
            }
            catch (RedisServerException error) when (error.Message.Contains("NOPERM", StringComparison.Ordinal) || error.Message.Contains("permission", StringComparison.OrdinalIgnoreCase))
            {
                reading.Indexes = null;
                reading.IndexNote = "Listing Search indexes needs the FT._LIST and FT.INFO permissions for this account.";
            }
        }
        else reading.IndexNote = "The Search module isn't loaded.";
        reading.DatabaseSize = (long)await Execute("DBSIZE", token).ConfigureAwait(false);
        var keys = new List<byte[]>();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        string cursor = "0";
        int rounds = 0;
        do
        {
            var (next, found) = ReadScan(await Execute("SCAN", token, cursor, "COUNT", 1000).ConfigureAwait(false));
            foreach (var key in found.Select(Bytes)) if (keys.Count < RedisMemory.SampleSize && seen.Add(Convert.ToBase64String(key))) keys.Add(key);
            cursor = next;
        } while (cursor != "0" && keys.Count < RedisMemory.SampleSize && ++rounds < 200);
        reading.Sampled = keys.Count;
        var types = await Task.WhenAll(keys.Select(key => database.ExecuteAsync("TYPE", (RedisKey)key))).WaitAsync(token).ConfigureAwait(false);
        foreach (var (key, type) in keys.Zip(types.Select(t => t.ToString() ?? "")).Where(pair => RedisModules.KeyTypes.ContainsKey(pair.Second)).Take(200))
        {
            string summary = "";
            if (RedisModules.SummaryCommand(type) is { } command)
            {
                try
                {
                    var reply = await Execute(command.Command, token, (RedisKey)key).ConfigureAwait(false);
                    summary = command.Fields.Length == 0 ? "Root " + Text(reply).Trim('[', ']') : RedisModules.Summarize(Pairs(reply), command.Fields);
                }
                catch (RedisServerException) { summary = $"Summarising needs {command.Command}."; }
            }
            reading.Keys.Add(new(Display(key), type, summary));
        }
        return reading;
    }

    static bool Denied(RedisServerException error) =>
        error.Message.Contains("NOPERM", StringComparison.Ordinal) || error.Message.Contains("permission", StringComparison.OrdinalIgnoreCase);

    /// <summary>
    /// Search indexes with their fields and vector fields, and the vector sets among a sample of up to 2,000 keys
    /// (README, Redis search). Vector set commands need their own permissions; without them the sets say so.
    /// </summary>
    public async Task<RedisSearch.Reading> SearchTargets(CancellationToken token)
    {
        var reading = new RedisSearch.Reading();
        var server = Node();
        var values = ParseInfo(await server.InfoRawAsync("server").WaitAsync(token).ConfigureAwait(false) ?? "");
        reading.Server = RedisLive.Product(values);
        var modules = RedisModules.ParseModules(await server.InfoRawAsync("modules").WaitAsync(token).ConfigureAwait(false) ?? "");
        if (modules.Any(m => m.Name == "search"))
        {
            try
            {
                var names = ((RedisResult[]?)await Execute("FT._LIST", token).ConfigureAwait(false) ?? []).Select(Text).Order(StringComparer.Ordinal).Take(100).ToList();
                foreach (var name in names)
                {
                    var raw = (RedisResult[]?)await Execute("FT.INFO", token, name).ConfigureAwait(false) ?? [];
                    string on = "", prefixes = "", fields = "";
                    long documents = 0;
                    var vectors = new List<RedisSearch.VectorField>();
                    for (int i = 0; i + 1 < raw.Length; i += 2)
                    {
                        switch (Text(raw[i]))
                        {
                            case "index_definition":
                                foreach (var (key, value) in Pairs(raw[i + 1]))
                                    if (key == "key_type") on = value; else if (key == "prefixes") prefixes = value.Trim('[', ']');
                                break;
                            case "attributes":
                                (fields, vectors) = RedisSearch.ReadAttributes(((RedisResult[]?)raw[i + 1] ?? [])
                                    .Select(attribute => (IReadOnlyList<string>)((RedisResult[]?)attribute ?? []).Select(Text).ToList()));
                                break;
                            case "num_docs":
                                long.TryParse(Text(raw[i + 1]), NumberStyles.Float, CultureInfo.InvariantCulture, out documents);
                                break;
                        }
                    }
                    reading.Indexes.Add(new(name, on, prefixes, documents, fields, vectors));
                }
            }
            catch (RedisServerException error) when (Denied(error))
            {
                reading.IndexNote = "Listing Search indexes needs the FT._LIST and FT.INFO permissions for this account.";
            }
        }
        else reading.IndexNote = "The Search module isn't loaded, so this server has no Search indexes.";
        var keys = new List<byte[]>();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        string cursor = "0";
        int rounds = 0;
        do
        {
            var (next, found) = ReadScan(await Execute("SCAN", token, cursor, "COUNT", 1000).ConfigureAwait(false));
            foreach (var key in found.Select(Bytes)) if (keys.Count < RedisMemory.SampleSize && seen.Add(Convert.ToBase64String(key))) keys.Add(key);
            cursor = next;
        } while (cursor != "0" && keys.Count < RedisMemory.SampleSize && ++rounds < 200);
        reading.Sampled = keys.Count;
        var types = await Task.WhenAll(keys.Select(key => database.ExecuteAsync("TYPE", (RedisKey)key))).WaitAsync(token).ConfigureAwait(false);
        try
        {
            foreach (var key in keys.Zip(types).Where(pair => pair.Second.ToString() == "vectorset").Select(pair => pair.First).Take(100))
            {
                var size = (long)await Execute("VCARD", token, (RedisKey)key).ConfigureAwait(false);
                var dimensions = (long)await Execute("VDIM", token, (RedisKey)key).ConfigureAwait(false);
                var quantization = Pairs(await Execute("VINFO", token, (RedisKey)key).ConfigureAwait(false)).FirstOrDefault(p => p.Name == "quant-type").Value ?? "";
                reading.Sets.Add(new(Display(key), size, dimensions, quantization, key));
            }
        }
        catch (RedisServerException error) when (Denied(error))
        {
            reading.Sets.Clear();
            reading.SetNote = "Reading vector sets needs the VCARD, VDIM, VINFO and VSIM permissions for this account.";
        }
        reading.Sets.Sort((a, b) => string.CompareOrdinal(a.Key, b.Key));
        return reading;
    }

    /// <summary>
    /// FT.SEARCH on a Search index (README, Redis search). Text is a Search query ranked by relevance; a vector in
    /// brackets finds the nearest documents by the index's first VECTOR field, closest first.
    /// </summary>
    public async Task<SearchHits.Search> SearchIndex(RedisSearch.Index index, string text, int limit, CancellationToken token)
    {
        var query = text.Trim();
        if (query.Length == 0) throw new ArgumentException("Enter a Search query, or a vector like [0.1, 0.2].");
        limit = Math.Clamp(limit, 1, 100);
        var watch = System.Diagnostics.Stopwatch.StartNew();
        bool vector = query.StartsWith('[');
        RedisSearch.VectorField? field = null;
        RedisResult reply;
        // Search indexes cover database 0, and FT.SEARCH run from another database looks its documents up there,
        // misses them and leaves the index returning them without fields afterwards. So it always runs on database 0.
        var indexed = connection.GetDatabase(0);
        try
        {
            if (vector)
            {
                field = index.Vectors.FirstOrDefault() ?? throw new ArgumentException($"{index.Name} has no vector field; search it with words instead.");
                var blob = RedisSearch.Blob(field, SearchHits.ParseVector(query));
                reply = await indexed.ExecuteAsync("FT.SEARCH", index.Name, RedisSearch.Knn(field, limit), "PARAMS", 2, "vector", blob,
                    "SORTBY", "__distance", "ASC", "LIMIT", 0, limit, "DIALECT", 2).WaitAsync(token).ConfigureAwait(false);
            }
            else reply = await indexed.ExecuteAsync("FT.SEARCH", index.Name, query, "WITHSCORES", "LIMIT", 0, limit, "DIALECT", 2).WaitAsync(token).ConfigureAwait(false);
        }
        catch (RedisServerException error) when (!Denied(error))
        {
            throw new ArgumentException($"Redis couldn't run that search: {error.Message}");
        }
        var items = (RedisResult[]?)reply ?? [];
        var hidden = index.Vectors.Select(v => v.Name).ToHashSet(StringComparer.Ordinal);
        var hits = new List<SearchHits.Hit>();
        for (int i = 1; i < items.Length;)
        {
            var key = Display(Bytes(items[i++]));
            double score = 0;
            if (!vector && i < items.Length)
                double.TryParse(Text(items[i++]), NumberStyles.Float, CultureInfo.InvariantCulture, out score);
            var fields = new List<(string, string)>();
            if (i < items.Length && items[i].Resp2Type == ResultType.Array)
            {
                foreach (var (name, value) in Pairs(items[i++]))
                {
                    if (name == "__distance") double.TryParse(value, NumberStyles.Float, CultureInfo.InvariantCulture, out score);
                    else if (!hidden.Contains(name)) fields.Add((name, value.Length > 160 ? value[..160] + "…" : value));
                }
            }
            hits.Add(new(key, score, "", fields, key));
        }
        return new SearchHits.Search(vector ? "Vector" : "Text", index.Name, query, vector ? RedisSearch.Measure(field!.Metric) : "relevance", vector, hits, watch.Elapsed.TotalMilliseconds);
    }

    /// <summary>
    /// VSIM on a vector set (README, Redis search): the elements most similar to a vector in brackets, or to one of the
    /// set's own elements by name, with their attributes when they have any.
    /// </summary>
    public async Task<SearchHits.Search> SearchVectorSet(RedisSearch.VectorSet set, string text, int limit, CancellationToken token)
    {
        var query = text.Trim();
        if (query.Length == 0) throw new ArgumentException("Enter a vector like [0.1, 0.2], or the name of an element in the set.");
        limit = Math.Clamp(limit, 1, 100);
        var watch = System.Diagnostics.Stopwatch.StartNew();
        var arguments = new List<object> { (RedisKey)set.Raw };
        if (query.StartsWith('['))
        {
            var values = SearchHits.ParseVector(query);
            if (set.Dimensions > 0 && values.Length != set.Dimensions)
                throw new ArgumentException($"{set.Key} holds vectors of {set.Dimensions:N0} numbers; this one has {values.Length:N0}.");
            arguments.AddRange(["VALUES", values.Length]);
            arguments.AddRange(values.Select(v => (object)v.ToString("R", CultureInfo.InvariantCulture)));
        }
        else arguments.AddRange(["ELE", query]);
        arguments.AddRange(["WITHSCORES", "COUNT", limit]);
        RedisResult reply;
        try
        {
            reply = await Execute("VSIM", token, [.. arguments]).ConfigureAwait(false);
        }
        catch (RedisServerException error) when (!Denied(error))
        {
            throw new ArgumentException($"Redis couldn't run that search: {error.Message}");
        }
        var hits = new List<SearchHits.Hit>();
        foreach (var (element, score) in Pairs(reply))
        {
            var fields = new List<(string, string)>();
            try
            {
                var attributes = await Execute("VGETATTR", token, (RedisKey)set.Raw, element).ConfigureAwait(false);
                if (!attributes.IsNull) fields.Add(("attributes", Text(attributes)));
            }
            catch (RedisServerException) { }
            hits.Add(new(element, double.TryParse(score, NumberStyles.Float, CultureInfo.InvariantCulture, out var value) ? value : 0, "", fields, element));
        }
        return new SearchHits.Search("Vector", set.Key, query, "similarity", false, hits, watch.Elapsed.TotalMilliseconds);
    }

    Task<RedisResult> Execute(string command, CancellationToken token, params object[] arguments)
    {
        token.ThrowIfCancellationRequested();
        // On a cluster a command without a key goes to the node in the URI rather than to any node.
        if (Cluster && !arguments.Any(a => a is RedisKey)) return Node().ExecuteAsync(command, arguments).WaitAsync(token);
        return database.ExecuteAsync(command, arguments).WaitAsync(token);
    }

    public async Task<ScanPage<byte[]>> ScanKeys(string pattern, string cursor, CancellationToken token)
    {
        var result = await Execute("SCAN", token, cursor, "MATCH", ScanPattern(pattern),
            "COUNT", ScanCount).ConfigureAwait(false);
        var (next, keys) = ReadScan(result);
        return new ScanPage<byte[]>(keys.Take(MaxPreview).Select(Bytes).ToArray(), next, keys.Length > MaxPreview);
    }

    public async Task<Inspection> Inspect(byte[] keyBytes, string filter, string cursor, CancellationToken token)
    {
        RedisKey key = keyBytes;
        var missing = new Inspection("none", -2, null, [], "0", false);
        for (int attempt = 0; attempt < 2; attempt++)
        {
            var type = (string?)await Execute("TYPE", token, key).ConfigureAwait(false) ?? "none";
            if (type == "none") return missing;
            Inspection preview;
            try { preview = await ReadEntries(key, type, filter, attempt == 0 ? cursor : "0", token).ConfigureAwait(false); }
            catch (RedisServerException error) when (error.Message.StartsWith("WRONGTYPE", StringComparison.Ordinal)) { continue; }
            var observedType = (string?)await Execute("TYPE", token, key).ConfigureAwait(false) ?? "none";
            if (observedType == "none") return missing;
            if (observedType != type) continue;
            var ttl = (long)await Execute("PTTL", token, key).ConfigureAwait(false);
            return ttl == -2 ? missing : preview with { TtlMilliseconds = ttl };
        }
        throw new InvalidDataException("The Redis key changed while it was being read. Refresh the key.");
    }

    async Task<Inspection> ReadEntries(RedisKey key, string type, string filter, string cursor, CancellationToken token)
    {
        const long ttl = -2; // The inspector attaches a fresh TTL after validating the result.
        var continuation = EntryContinuation(type, cursor);
        if (type == "hash")
        {
            var count = (long)await Execute("HLEN", token, key).ConfigureAwait(false);
            var scanned = await Execute(HashScan, token, key, continuation, "MATCH", ScanPattern(filter),
                "COUNT", ScanCount).ConfigureAwait(false);
            var (next, fields) = ReadScan(scanned);
            if (fields.Length % 2 != 0) throw new InvalidDataException("Redis returned an incomplete hash entry.");
            return new Inspection(type, ttl, count, PairEntries(fields), next == "0" ? next : $"hash:{next}", fields.Length / 2 > MaxPreview);
        }

        switch (type)
        {
            case "string":
                var length = (long)await Execute("STRLEN", token, key).ConfigureAwait(false);
                var data = Bytes(await Execute("GETRANGE", token, key, 0, ValueLimit - 1).ConfigureAwait(false));
                return new Inspection(type, ttl, length, [new Entry("Value", Display(data))], "0", length > data.LongLength);
            case "list":
                return await ReadSequence("LLEN", "LRANGE").ConfigureAwait(false);
            case "zset":
                return await ReadSequence("ZCARD", "ZRANGE", "WITHSCORES").ConfigureAwait(false);
            case "set":
                var size = (long)await Execute("SCARD", token, key).ConfigureAwait(false);
                var (next, members) = ReadScan(await Execute("SSCAN", token, key, continuation, "COUNT", ScanCount).ConfigureAwait(false));
                return new Inspection(type, ttl, size, SingleEntries(members), next == "0" ? next : $"set:{next}", members.Length > MaxPreview);
            case "stream":
                var streamCount = (long)await Execute("XLEN", token, key).ConfigureAwait(false);
                var start = continuation == "0" ? "-" : continuation;
                var messages = (RedisResult[]?)await Execute("XRANGE", token, key, start, "+", "COUNT", EntryPageSize + 1).ConfigureAwait(false) ?? [];
                var entries = new List<Entry>();
                var limited = false;
                foreach (var message in messages.Take(EntryPageSize))
                {
                    var pair = (RedisResult[]?)message ?? [];
                    if (pair.Length != 2) throw new InvalidDataException("Redis returned an incomplete stream entry.");
                    var fields = (RedisResult[]?)pair[1] ?? [];
                    if (fields.Length % 2 != 0) throw new InvalidDataException("Redis returned an incomplete stream field.");
                    limited |= fields.Length > 16;
                    var preview = PairEntries(fields, 8).Select(field => $"{field.Name} = {field.Value}");
                    entries.Add(new Entry(Display(Bytes(pair[0])), string.Join(" · ", preview)));
                }
                var nextStream = "0";
                if (messages.Length > EntryPageSize)
                {
                    var unread = (RedisResult[]?)messages[EntryPageSize] ?? [];
                    if (unread.Length != 2) throw new InvalidDataException("Redis returned an incomplete stream entry.");
                    nextStream = $"stream:{Display(Bytes(unread[0]))}";
                }
                return new Inspection(type, ttl, streamCount, entries, nextStream, limited);
            case "ReJSON-RL":
                // A JSON document, one entry per leaf by its path.
                var document = Text(await Execute("JSON.GET", token, key, "$").ConfigureAwait(false));
                var (leaves, cut) = RedisModules.FlattenJson(document.Length == 0 ? "null" : document, MaxPreview);
                return new Inspection(type, ttl, leaves.Count, leaves.Select(leaf => new Entry(leaf.Path, leaf.Value)).ToArray(), "0", cut);
            case "TSDB-TYPE":
                // A time series: its newest samples, newest first.
                var series = Pairs(await Execute("TS.INFO", token, key).ConfigureAwait(false));
                long.TryParse(series.FirstOrDefault(p => p.Name == "totalSamples").Value, NumberStyles.Integer, CultureInfo.InvariantCulture, out var samples);
                var points = (RedisResult[]?)await Execute("TS.REVRANGE", token, key, "-", "+", "COUNT", EntryPageSize).ConfigureAwait(false) ?? [];
                return new Inspection(type, ttl, samples, points.Select(point =>
                {
                    var pair = (RedisResult[]?)point ?? [];
                    var stamp = pair.Length > 0 && long.TryParse(Text(pair[0]), NumberStyles.Integer, CultureInfo.InvariantCulture, out var ms)
                        ? DateTimeOffset.FromUnixTimeMilliseconds(ms).ToString("yyyy-MM-dd HH:mm:ss.fff'Z'", CultureInfo.InvariantCulture) : "";
                    return new Entry(stamp, pair.Length > 1 ? Text(pair[1]) : "");
                }).ToArray(), "0", samples > points.Length);
            case "TopK-TYPE":
                var top = Pairs(await Execute("TOPK.LIST", token, key, "WITHCOUNT").ConfigureAwait(false));
                return new Inspection(type, ttl, top.Count, top.Select(item => new Entry(item.Name, item.Value)).ToArray(), "0", false);
            default:
                // Other module types show their INFO reply; core types the server added later show nothing.
                if (RedisModules.SummaryCommand(type) is { Fields.Length: > 0 } summary)
                {
                    var described = Pairs(await Execute(summary.Command, token, key).ConfigureAwait(false));
                    return new Inspection(type, ttl, null, described.Select(item => new Entry(item.Name, item.Value)).ToArray(), "0", false);
                }
                return new Inspection(type, ttl, null, [], "0", false);
        }

        async Task<Inspection> ReadSequence(string countCommand, string spanCommand, params object[] tail)
        {
            if (!long.TryParse(continuation, NumberStyles.None, CultureInfo.InvariantCulture, out var offset) || offset > long.MaxValue - EntryPageSize)
                throw new InvalidDataException("The Redis entry offset is invalid.");
            var count = (long)await Execute(countCommand, token, key).ConfigureAwait(false);
            var rows = (RedisResult[]?)await Execute(spanCommand, token, [key, offset, offset + EntryPageSize - 1, .. tail]).ConfigureAwait(false) ?? [];
            var entries = tail.Length == 0 ? SingleEntries(rows, offset) : PairEntries(rows);
            var next = entries.Count > 0 && count - offset > entries.Count
                ? FormattableString.Invariant($"{type}:{offset + entries.Count}") : "0";
            return new Inspection(type, ttl, count, entries, next, false);
        }
    }

    static string EntryContinuation(string type, string cursor)
    {
        if (cursor == "0") return cursor;
        int separator = cursor.IndexOf(':');
        if (separator < 0)
        {
            if (!ulong.TryParse(cursor, NumberStyles.None, CultureInfo.InvariantCulture, out _))
                throw new InvalidDataException("The Redis scan cursor is invalid.");
            return type is "set" or "hash" ? cursor : "0";
        }
        if (!cursor.AsSpan(0, separator).SequenceEqual(type.AsSpan())) return "0";
        var value = cursor[(separator + 1)..];
        if (type == "stream")
        {
            var parts = value.Split('-', 2);
            if (parts.Length != 2 || parts.Any(part => !ulong.TryParse(part, NumberStyles.None, CultureInfo.InvariantCulture, out _)))
                throw new InvalidDataException("The Redis stream entry ID is invalid.");
        }
        else if (!ulong.TryParse(value, NumberStyles.None, CultureInfo.InvariantCulture, out _))
            throw new InvalidDataException("The Redis entry cursor is invalid.");
        return value;
    }

    static (string Cursor, RedisResult[] Results) ReadScan(RedisResult result)
    {
        var outer = (RedisResult[]?)result;
        var cursor = outer is { Length: 2 } ? (string?)outer[0] : null;
        if (!ulong.TryParse(cursor, NumberStyles.None, CultureInfo.InvariantCulture, out _))
            throw new InvalidDataException("Redis returned an invalid scan cursor.");
        return (cursor!, (RedisResult[]?)outer![1] ?? []);
    }

    static IReadOnlyList<Entry> SingleEntries(RedisResult[] values, long offset = 0) =>
        values.Take(MaxPreview).Select((value, index) => new Entry((offset + index + 1).ToString(CultureInfo.InvariantCulture), Display(Bytes(value)))).ToArray();

    static IReadOnlyList<Entry> PairEntries(RedisResult[] values, int limit = MaxPreview) =>
        Enumerable.Range(0, Math.Min(values.Length / 2, limit))
            .Select(index => new Entry(Display(Bytes(values[index * 2])), Display(Bytes(values[index * 2 + 1])))).ToArray();

    static byte[] Bytes(RedisResult value) => (byte[]?)value ?? [];

    internal static string ScanPattern(string pattern) => pattern.Length == 0 ? "*" : pattern;

    public static string HashCommandPreview(byte[] key, string filter, string cursor) =>
        $"{HashScan} {CommandArgument(key)} {(cursor.StartsWith("hash:", StringComparison.Ordinal) ? cursor[5..] : cursor)} MATCH {CommandArgument(Encoding.UTF8.GetBytes(ScanPattern(filter)))} COUNT {ScanCount}";

    static string CommandArgument(ReadOnlySpan<byte> bytes, int limit = 128)
    {
        const string hex = "0123456789ABCDEF";
        var output = new StringBuilder().Append('"');
        foreach (byte value in bytes[..Math.Min(limit, bytes.Length)])
        {
            if (value is (byte)'"' or (byte)'\\') output.Append('\\').Append((char)value);
            else if (value is >= 32 and < 127) output.Append((char)value);
            else output.Append("\\x").Append(hex[value >> 4]).Append(hex[value & 15]);
        }
        output.Append('"');
        if (bytes.Length > limit) output.Append('…');
        return output.ToString();
    }

    public static (string Text, bool Escaped) ClipboardKey(byte[] key)
    {
        try
        {
            var text = Utf8.GetString(key);
            if (text.Length > 0 && !text.Any(char.IsControl)) return (text, false);
        }
        catch (DecoderFallbackException) { }
        return (CommandArgument(key, key.Length), true);
    }

    public static string Display(byte[] bytes)
    {
        const int limit = 240;
        string text;
        try
        {
            int length = Math.Min(bytes.Length, limit);
            if (length < bytes.Length)
                while (length > 0 && (bytes[length] & 0xc0) == 0x80) length--;
            text = Utf8.GetString(bytes.AsSpan(0, length));
            if (text.Length == 0 && bytes.Length == 0) return "\"\"";
            if (text.Any(char.IsControl)) text = JsonSerializer.Serialize(text);
        }
        catch (DecoderFallbackException) { return $"0x{Convert.ToHexString(bytes.AsSpan(0, Math.Min(bytes.Length, 120)))}{(bytes.Length > 120 ? "…" : "")}"; }
        return $"{text}{(bytes.Length > limit ? "…" : "")}";
    }

    public void Dispose() => connection.Dispose();
}
