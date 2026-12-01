using System.Globalization;
using StackExchange.Redis;

namespace DbCowboy;

/// <summary>
/// The reads behind the Redis slow log and latency, streams, Pub/Sub, key shape, console, cluster and live server
/// views. Every command here only reads; the console sends only what COMMAND INFO says reads.
/// </summary>
internal sealed partial class RedisWorkspace
{
    /// <summary>A reply as plain data: bulk strings as UTF-8 text, numbers as text, arrays as items.</summary>
    internal static RedisNode ToNode(RedisResult result)
    {
        if (result.IsNull) return RedisNode.Nil;
        switch (result.Resp2Type)
        {
            case ResultType.Array:
                return new RedisNode(null, ((RedisResult[]?)result ?? []).Select(ToNode).ToArray());
            case ResultType.Error:
                return RedisNode.Failure(result.ToString() ?? "");
            case ResultType.BulkString:
                return RedisNode.Of((string?)result ?? "");
            default:
                return RedisNode.Of(result.ToString() ?? "");
        }
    }

    /// <summary>Runs a read and returns an error reply as a failed node rather than throwing.</summary>
    async Task<RedisNode> Try(string command, CancellationToken token, params object[] arguments)
    {
        try { return ToNode(await Execute(command, token, arguments).ConfigureAwait(false)); }
        catch (RedisServerException error) { return RedisNode.Failure(error.Message); }
    }

    async Task<Dictionary<string, string>> Info(CancellationToken token, string? section = null) =>
        ParseInfo(await (section is null ? Node().InfoRawAsync() : Node().InfoRawAsync(section)).WaitAsync(token).ConfigureAwait(false) ?? "");

    /// <summary>Up to <see cref="RedisMemory.SampleSize"/> keys from SCAN with their types.</summary>
    async Task<List<(byte[] Key, string Type)>> SampleTypes(CancellationToken token)
    {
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
        var types = await Task.WhenAll(keys.Select(key => database.ExecuteAsync("TYPE", (RedisKey)key))).WaitAsync(token).ConfigureAwait(false);
        return keys.Zip(types.Select(t => t.ToString() ?? "")).ToList();
    }

    /// <summary>SLOWLOG GET 128, LATENCY LATEST and each event's LATENCY HISTORY (README, Redis slow log and latency).</summary>
    public async Task<RedisLatency.Reading> Latency(CancellationToken token)
    {
        var reading = new RedisLatency.Reading { Server = RedisLive.Product(await Info(token, "server").ConfigureAwait(false)) };
        var slow = await Try("SLOWLOG", token, "GET", RedisLatency.SlowLogCount).ConfigureAwait(false);
        if (slow.Error) reading.SlowNote = slow.Denied ? RedisLatency.SlowLogDenied : $"Redis couldn't read the slow log: {slow.Text}";
        else
        {
            reading.Slow.AddRange(slow.All.Select(RedisLatency.ParseSlow).OfType<RedisLatency.SlowEntry>());
            var length = await Try("SLOWLOG", token, "LEN").ConfigureAwait(false);
            if (!length.Error) reading.SlowLength = length.Number;
        }
        // The settings need CONFIG GET, which a read-only account usually lacks; LATENCY DOCTOR says when monitoring is off.
        var slower = await Try("CONFIG", token, "GET", "slowlog-log-slower-than").ConfigureAwait(false);
        if (!slower.Error) reading.SlowerThan = slower.Get("slowlog-log-slower-than").Value;
        var threshold = await Try("CONFIG", token, "GET", "latency-monitor-threshold").ConfigureAwait(false);
        if (!threshold.Error) reading.Threshold = threshold.Get("latency-monitor-threshold").Value;
        var latest = await Try("LATENCY", token, "LATEST").ConfigureAwait(false);
        if (latest.Error) reading.LatencyNote = latest.Denied ? RedisLatency.LatencyDenied : $"Redis couldn't read latency events: {latest.Text}";
        else
        {
            reading.Events.AddRange(latest.All.Select(RedisLatency.ParseEvent).OfType<RedisLatency.Event>().OrderBy(e => e.Name, StringComparer.Ordinal));
            foreach (var e in reading.Events.Take(12))
            {
                var history = await Try("LATENCY", token, "HISTORY", e.Name).ConfigureAwait(false);
                if (history.Error) continue;
                reading.History[e.Name] = history.All.Where(p => p.All.Count >= 2).Select(p => (p.All[0].Number, p.All[1].Number)).ToList();
            }
            if (reading.Threshold.Length == 0)
            {
                var doctor = await Try("LATENCY", token, "DOCTOR").ConfigureAwait(false);
                if (!doctor.Error) reading.Threshold = RedisLatency.ThresholdFromDoctor(doctor.Value);
            }
        }
        return reading;
    }

    /// <summary>
    /// The streams in a sample of keys and, for the chosen one (or the first), XINFO STREAM, its groups, their
    /// consumers, the XPENDING summary and XINFO STREAM FULL's pending entries (README, Redis streams).
    /// </summary>
    public async Task<RedisStreams.Reading> Streams(string chosen, CancellationToken token)
    {
        var info = await Info(token, "server").ConfigureAwait(false);
        var reading = new RedisStreams.Reading { Server = RedisLive.Product(info) };
        reading.Major = int.TryParse(info.GetValueOrDefault("redis_version", "").Split('.')[0], NumberStyles.Integer, CultureInfo.InvariantCulture, out var major) ? major : 0;
        var sample = await SampleTypes(token).ConfigureAwait(false);
        reading.Sampled = sample.Count;
        var streams = sample.Where(s => s.Type == "stream").Take(RedisStreams.StreamLimit).Select(s => s.Key).ToList();
        var lengths = await Task.WhenAll(streams.Select(k => database.ExecuteAsync("XLEN", (RedisKey)k))).WaitAsync(token).ConfigureAwait(false);
        var named = streams.Zip(lengths).Select(p => (Raw: p.First, Key: Display(p.First), Length: (long)p.Second)).OrderBy(p => p.Key, StringComparer.Ordinal).ToList();
        reading.Streams.AddRange(named.Select(p => (p.Key, p.Length)));
        var pick = named.FirstOrDefault(p => p.Key == chosen);
        if (pick.Raw is null) pick = named.FirstOrDefault();
        if (pick.Raw is null) return reading;
        reading.Key = pick.Key;
        RedisKey key = pick.Raw;
        var stream = await Try("XINFO", token, "STREAM", key).ConfigureAwait(false);
        if (stream.Error) { reading.Note = stream.Denied ? "Reading streams needs the XINFO permission for this account." : $"Redis couldn't describe {reading.Key}: {stream.Text}"; return reading; }
        RedisStreams.ReadInfo(reading, stream);
        foreach (var group in (await Try("XINFO", token, "GROUPS", key).ConfigureAwait(false)).All.Select(RedisStreams.ParseGroup))
        {
            reading.Groups.Add(group);
            foreach (var consumer in (await Try("XINFO", token, "CONSUMERS", key, group.Name).ConfigureAwait(false)).All)
                reading.Consumers.Add(RedisStreams.ParseConsumer(group.Name, consumer));
            var summary = await Try("XPENDING", token, key, group.Name).ConfigureAwait(false);
            if (!summary.Error) reading.Summaries.Add(RedisStreams.ParseSummary(group.Name, summary));
        }
        var full = await Try("XINFO", token, "STREAM", key, "FULL", "COUNT", 10).ConfigureAwait(false);
        if (full.Error) reading.FullNote = $"XINFO STREAM FULL isn't available here ({full.Text}); the pending entries aren't listed.";
        else RedisStreams.ReadFull(reading, full);
        return reading;
    }

    /// <summary>PUBSUB CHANNELS with NUMSUB, NUMPAT and SHARDCHANNELS (README, Redis Pub/Sub).</summary>
    public async Task<RedisPubSub.Overview> PubSub(CancellationToken token)
    {
        var overview = new RedisPubSub.Overview { Server = RedisLive.Product(await Info(token, "server").ConfigureAwait(false)) };
        var channels = await Try("PUBSUB", token, "CHANNELS").ConfigureAwait(false);
        if (channels.Error) { overview.Note = channels.Denied ? RedisPubSub.ListDenied : $"Redis couldn't list channels: {channels.Text}"; return overview; }
        var names = channels.All.Select(c => c.Value).Order(StringComparer.Ordinal).Take(RedisPubSub.ChannelLimit).ToList();
        foreach (var chunk in names.Chunk(100))
        {
            var counts = await Try("PUBSUB", token, ["NUMSUB", .. chunk]).ConfigureAwait(false);
            var items = counts.All;
            for (int i = 0; i + 1 < items.Count; i += 2) overview.Channels.Add((items[i].Value, items[i + 1].Number));
        }
        var patterns = await Try("PUBSUB", token, "NUMPAT").ConfigureAwait(false);
        if (!patterns.Error) overview.Patterns = patterns.Number;
        var shards = await Try("PUBSUB", token, "SHARDCHANNELS").ConfigureAwait(false);
        if (!shards.Error) overview.ShardChannels.AddRange(shards.All.Select(c => c.Value).Order(StringComparer.Ordinal).Take(RedisPubSub.ChannelLimit));
        return overview;
    }

    /// <summary>A live subscription: its feed of messages, and Stop to unsubscribe.</summary>
    internal sealed class Listener(RedisPubSub.Feed feed, Func<Task> stop)
    {
        public RedisPubSub.Feed Feed { get; } = feed;

        public async Task Stop()
        {
            if (!Feed.Listening) return;
            Feed.Listening = false;
            try { await stop().ConfigureAwait(false); }
            catch (RedisException) { }
        }
    }

    /// <summary>
    /// Subscribes to channels (SUBSCRIBE) and patterns (PSUBSCRIBE) on the client's subscription connection, which
    /// is separate from the one that reads keys, and collects what arrives until Stop.
    /// </summary>
    public async Task<Listener> Listen(string text, CancellationToken token)
    {
        var (channels, patterns) = RedisPubSub.Targets(text);
        var feed = new RedisPubSub.Feed(string.Join(" ", channels.Concat(patterns)));
        var subscriber = connection.GetSubscriber();
        var subscribed = new List<RedisChannel>();
        try
        {
            foreach (var name in channels)
            {
                var channel = RedisChannel.Literal(name);
                await subscriber.SubscribeAsync(channel, (from, message) =>
                    feed.Add(new(DateTimeOffset.Now, (string?)from ?? "", "", Display((byte[]?)message ?? [])))).WaitAsync(token).ConfigureAwait(false);
                subscribed.Add(channel);
            }
            foreach (var name in patterns)
            {
                var channel = RedisChannel.Pattern(name);
                await subscriber.SubscribeAsync(channel, (from, message) =>
                    feed.Add(new(DateTimeOffset.Now, (string?)from ?? "", name, Display((byte[]?)message ?? [])))).WaitAsync(token).ConfigureAwait(false);
                subscribed.Add(channel);
            }
        }
        catch (Exception error) when (error is RedisServerException or RedisConnectionException or OperationCanceledException)
        {
            foreach (var channel in subscribed) await subscriber.UnsubscribeAsync(channel).ConfigureAwait(false);
            if (error is RedisServerException server && Denied(server)) throw new ArgumentException(RedisPubSub.ListenDenied);
            throw;
        }
        return new Listener(feed, async () => { foreach (var channel in subscribed) await subscriber.UnsubscribeAsync(channel).ConfigureAwait(false); });
    }

    /// <summary>
    /// A key's shape (README, Redis key shape): a sorted set's scores (a geo set's positions), a HyperLogLog's
    /// estimate, or a bitmap's set bits.
    /// </summary>
    public async Task<RedisTypes.Shape> Shape(byte[] raw, CancellationToken token)
    {
        RedisKey key = raw;
        var shape = new RedisTypes.Shape { Key = Display(raw) };
        shape.Type = (string?)await Execute("TYPE", token, key).ConfigureAwait(false) ?? "none";
        switch (shape.Type)
        {
            case "zset":
            {
                shape.Kind = "zset";
                shape.Count = (long)await Execute("ZCARD", token, key).ConfigureAwait(false);
                shape.Sampled = shape.Count > RedisTypes.ScoreSample;
                var reply = shape.Sampled
                    ? await Execute("ZRANDMEMBER", token, key, RedisTypes.ScoreSample, "WITHSCORES").ConfigureAwait(false)
                    : await Execute("ZRANGE", token, key, 0, -1, "WITHSCORES").ConfigureAwait(false);
                var items = (RedisResult[]?)reply ?? [];
                var raws = new List<byte[]>();
                for (int i = 0; i + 1 < items.Length; i += 2)
                {
                    raws.Add(Bytes(items[i]));
                    shape.Scores.Add((Display(Bytes(items[i])), double.Parse((string?)items[i + 1] ?? "nan", NumberStyles.Float, CultureInfo.InvariantCulture)));
                }
                if (RedisTypes.LooksGeo(shape.Scores.Select(s => s.Score).ToList()))
                {
                    shape.Kind = "geo";
                    var members = raws.Take(RedisTypes.GeoLimit).ToList();
                    var positions = (RedisResult[]?)await Execute("GEOPOS", token, [key, .. members.Select(m => (object)(RedisValue)m)]).ConfigureAwait(false) ?? [];
                    for (int i = 0; i < positions.Length && i < members.Count; i++)
                        if ((RedisResult[]?)positions[i] is [var lon, var lat])
                            shape.Places.Add(new(Display(members[i]), double.Parse((string?)lon ?? "0", NumberStyles.Float, CultureInfo.InvariantCulture),
                                double.Parse((string?)lat ?? "0", NumberStyles.Float, CultureInfo.InvariantCulture)));
                }
                break;
            }
            case "string":
            {
                shape.Bytes = (long)await Execute("STRLEN", token, key).ConfigureAwait(false);
                var head = Bytes(await Execute("GETRANGE", token, key, 0, 4).ConfigureAwait(false));
                var (hll, encoding) = RedisTypes.Hyperloglog(head);
                if (hll)
                {
                    shape.Kind = "hyperloglog";
                    shape.Encoding = encoding;
                    shape.Count = (long)await Execute("PFCOUNT", token, key).ConfigureAwait(false);
                    break;
                }
                shape.Kind = "bitmap";
                shape.Count = (long)await Execute("BITCOUNT", token, key).ConfigureAwait(false);
                shape.FirstSet = (long)await Execute("BITPOS", token, key, 1).ConfigureAwait(false);
                shape.FirstClear = (long)await Execute("BITPOS", token, key, 0).ConfigureAwait(false);
                var bytes = Bytes(await Execute("GETRANGE", token, key, 0, RedisTypes.BitmapBytes - 1).ConfigureAwait(false));
                shape.BitsRead = bytes.Length * 8L;
                shape.SetBits.AddRange(RedisTypes.Positions(bytes));
                break;
            }
            case "none":
                shape.Kind = "other";
                shape.Note = "The key has expired or been removed.";
                break;
            default:
                shape.Kind = "other";
                break;
        }
        return shape;
    }

    HashSet<string>? commandNames;
    readonly Dictionary<string, string> commandHelp = new(StringComparer.Ordinal);

    /// <summary>COMMAND LIST's names in lower case, for completion; empty when the server or account can't list them.</summary>
    public async Task<IReadOnlyCollection<string>> CommandNames(CancellationToken token)
    {
        if (commandNames is not null) return commandNames;
        var list = await Try("COMMAND", token, "LIST").ConfigureAwait(false);
        var names = list.Error ? [] : list.All.Select(n => n.Value.ToLowerInvariant()).ToHashSet(StringComparer.Ordinal);
        if (!list.Error) commandNames = names;
        return names;
    }

    /// <summary>Syntax help for the command a line starts with, from COMMAND DOCS (cached per command).</summary>
    public async Task<string> CommandHelp(string line, CancellationToken token)
    {
        List<string> words;
        try { words = RedisConsole.Tokenize(line); }
        catch (ArgumentException) { return ""; }
        if (words.Count == 0) return "";
        var name = RedisConsole.LookupName(words, await CommandNames(token).ConfigureAwait(false));
        if (commandHelp.TryGetValue(name, out var cached)) return cached;
        var docs = await Try("COMMAND", token, "DOCS", name).ConfigureAwait(false);
        var help = docs.Error ? "" : RedisConsole.Syntax(docs);
        commandHelp[name] = help;
        return help;
    }

    /// <summary>
    /// Runs a console line (README, Redis console) when COMMAND INFO says the command only reads; refuses it
    /// otherwise. Search commands run on database 0.
    /// </summary>
    public async Task<RedisConsole.Run> RunCommand(string line, CancellationToken token)
    {
        var words = RedisConsole.Tokenize(line);
        if (words.Count == 0) throw new ArgumentException("Enter a command, such as GET shipment:summary.");
        var names = await CommandNames(token).ConfigureAwait(false);
        var lookup = RedisConsole.LookupName(words, names);
        var described = await Try("COMMAND", token, "INFO", lookup).ConfigureAwait(false);
        var info = described.Error || described.All.Count == 0 ? null : RedisConsole.ParseInfo(described.All[0]);
        var run = new RedisConsole.Run { Line = line, Arguments = words, Command = info, Refused = RedisConsole.Refusal(lookup, info) };
        run.Help = await CommandHelp(line, token).ConfigureAwait(false);
        if (run.Refused.Length > 0) return run;
        bool search = RedisConsole.SearchCommand(words[0]);
        run.Database = search ? 0 : Target.Database;
        // Key arguments go as keys, so on a cluster the command reaches the node that owns them.
        var arguments = new object[words.Count - 1];
        int last = info!.LastKey < 0 ? words.Count + info.LastKey : info.LastKey;
        for (int i = 1; i < words.Count; i++)
            arguments[i - 1] = info.FirstKey > 0 && info.Step > 0 && i >= info.FirstKey && i <= last && (i - info.FirstKey) % info.Step == 0
                ? (RedisKey)words[i] : words[i];
        var watch = System.Diagnostics.Stopwatch.StartNew();
        try
        {
            var target = search ? connection.GetDatabase(0) : database;
            var reply = Cluster && !arguments.Any(a => a is RedisKey)
                ? await Node().ExecuteAsync(words[0], arguments).WaitAsync(token).ConfigureAwait(false)
                : await target.ExecuteAsync(words[0], arguments).WaitAsync(token).ConfigureAwait(false);
            run.Reply = ToNode(reply);
        }
        catch (RedisServerException error) { run.Reply = RedisNode.Failure(error.Message); }
        catch (RedisCommandException error) { run.Reply = RedisNode.Failure(error.Message); }
        run.Milliseconds = watch.Elapsed.TotalMilliseconds;
        return run;
    }

    /// <summary>
    /// CLUSTER INFO, the shards (CLUSTER SHARDS, or CLUSTER NODES before Redis 7) and a key's slot and owner
    /// (README, Redis cluster). A standalone server says it isn't in cluster mode.
    /// </summary>
    public async Task<RedisCluster.Reading> ClusterState(string key, CancellationToken token)
    {
        var info = await Info(token, "server").ConfigureAwait(false);
        var reading = new RedisCluster.Reading { Server = RedisLive.Product(info), LookupKey = key.Trim() };
        var cluster = await Info(token, "cluster").ConfigureAwait(false);
        reading.Enabled = cluster.GetValueOrDefault("cluster_enabled") == "1";
        if (reading.LookupKey.Length > 0) reading.Slot = RedisCluster.KeySlot(reading.LookupKey);
        if (!reading.Enabled) return reading;
        var state = await Try("CLUSTER", token, "INFO").ConfigureAwait(false);
        if (state.Error) { reading.Note = state.Denied ? RedisCluster.Denied : $"Redis couldn't describe the cluster: {state.Text}"; return reading; }
        foreach (var (name, value) in ParseInfo(state.Value)) reading.Info[name] = value;
        var shards = await Try("CLUSTER", token, "SHARDS").ConfigureAwait(false);
        var myself = await Try("CLUSTER", token, "MYID").ConfigureAwait(false);
        if (!myself.Error) reading.Myself = myself.Value;
        if (!shards.Error)
        {
            reading.Source = "CLUSTER SHARDS";
            reading.Shards.AddRange(RedisCluster.ParseShards(shards));
        }
        else
        {
            var nodes = await Try("CLUSTER", token, "NODES").ConfigureAwait(false);
            if (nodes.Error) reading.Note = nodes.Denied ? RedisCluster.Denied : $"Redis couldn't list the cluster's nodes: {nodes.Text}";
            else
            {
                reading.Source = "CLUSTER NODES";
                var (parsed, me) = RedisCluster.ParseNodes(nodes.Value);
                reading.Shards.AddRange(parsed);
                if (reading.Myself.Length == 0) reading.Myself = me;
            }
        }
        if (reading.LookupKey.Length > 0)
        {
            var slot = await Try("CLUSTER", token, "KEYSLOT", reading.LookupKey).ConfigureAwait(false);
            if (!slot.Error) reading.Slot = (int)slot.Number;
            var count = await Try("CLUSTER", token, "COUNTKEYSINSLOT", reading.Slot).ConfigureAwait(false);
            if (!count.Error && RedisCluster.Owner(reading.Shards, reading.Slot)?.Nodes.Any(n => n.Id == reading.Myself) == true) reading.KeysInSlot = count.Number;
        }
        return reading;
    }

    /// <summary>One sample for the live server card: INFO's default sections, timed.</summary>
    public async Task<RedisLive.Sample> LiveSample(CancellationToken token) =>
        new(DateTimeOffset.Now, await Info(token).ConfigureAwait(false));
}
