using System.Text;
using DbCowboy;

static void Require(bool condition, string detail)
{
    if (!condition) throw new InvalidOperationException(detail);
}

var parsed = RedisWorkspace.Parse("rediss://cowboy:p%40ss@[::1]:6380/3");
foreach (var (milliseconds, expected) in new (long, string)[]
{
    (-2, "Key unavailable"), (-1, "No expiration"), (0, "Less than 1 s"), (999, "Less than 1 s"),
    (1_000, "1 s"), (61_999, "1 m 1 s"), (8_040_123, "2 h 14 m"), (93_600_000, "1 d 2 h")
})
    Require(RedisWorkspace.DescribeExpiration(milliseconds) == expected, $"Incorrect expiration for {milliseconds} ms.");
Require(parsed.Host == "::1" && parsed.Port == 6380 && parsed.Database == 3 && parsed.Tls &&
    parsed.User == "cowboy" && parsed.Password == "p@ss" && !parsed.Identity.Contains("p@ss"),
    "TLS, IPv6, database or credential parsing failed.");
Require(RedisWorkspace.Parse("redis://:secret@127.0.0.1/0").Password == "secret" &&
    RedisWorkspace.Parse("redis://cache.example.com:6379").Password is null &&
    RedisWorkspace.Parse("rediss://:secret@cache.example.com").Tls,
    "Loopback passwords, remote anonymous plain TCP and remote TLS passwords must stay accepted.");
foreach (var address in new[] { "redis://:secret@cache.example.com", "redis://reader:secret@10.0.0.5:6379/1", "http://localhost", "redis://localhost/-1", "redis://localhost/1/2", "redis://localhost//", "redis://localhost?tls=false", "redis://localhost:0" })
{
    try
    {
        RedisWorkspace.Parse(address);
        throw new InvalidOperationException($"Invalid Redis URI accepted: {address}");
    }
    catch (ArgumentException) { }
}
Require(RedisWorkspace.Display([255, 0, 9]) == "0xFF0009" && RedisWorkspace.Display([]) == "\"\"" &&
    RedisWorkspace.Display(Encoding.UTF8.GetBytes(new string('é', 121))).EndsWith('…'),
    "Binary, empty or multibyte preview formatting failed.");
Require(RedisWorkspace.HashCommandPreview([34, 92, 0, 255], "", "42") ==
    """HSCAN "\"\\\x00\xFF" 42 MATCH "*" COUNT 100""" &&
    RedisWorkspace.HashCommandPreview(new byte[129], "state:*", "0").Contains("\"… 0 MATCH \"state:*\""),
    "Hash command preview lost binary identity, cursor, filter, or truncation.");
var longKey = new string('x', 300);
Require(RedisWorkspace.ClipboardKey(Encoding.UTF8.GetBytes(longKey + "é")) == (longKey + "é", false) &&
    RedisWorkspace.ClipboardKey([.. Encoding.UTF8.GetBytes(longKey), 0, 255]) == ("\"" + longKey + "\\x00\\xFF\"", true) &&
    RedisWorkspace.ClipboardKey([]) == ("\"\"", true) && RedisWorkspace.ClipboardKey("a\nb"u8.ToArray()) == ("\"a\\x0Ab\"", true),
    "Clipboard formatting must retain full text keys and escape every binary or control byte.");
byte[][] namespacedKeys = ["shipment:101"u8.ToArray(), [255, 58, 49], "0xFF:1"u8.ToArray(),
    "shipment:west:102"u8.ToArray(), "standalone"u8.ToArray(), ":leading"u8.ToArray(), []];
var groups = RedisWorkspace.GroupKeys(namespacedKeys).ToArray();
Require(groups.Select(group => group.Label).SequenceEqual(["shipment:*", "0xFF:*", "0xFF:*", "Other keys"]) &&
    groups[0].Keys.SequenceEqual([namespacedKeys[0], namespacedKeys[3]]) &&
    groups[1].Keys.SequenceEqual([namespacedKeys[1]]) && groups[2].Keys.SequenceEqual([namespacedKeys[2]]) &&
    groups[3].Keys.SequenceEqual(namespacedKeys[4..]),
    "Grouping must retain raw keys and separate byte-distinct prefixes with the same displayed name.");

// Slow log and latency, streams, Pub/Sub, key shape, console, cluster and live server: the pure parts.
Require(RedisConsole.Tokenize("""GET "a b" 'c d' "x\"y" "\x41\n" plain""").SequenceEqual(["GET", "a b", "c d", "x\"y", "A\n", "plain"]) &&
    RedisConsole.Tokenize("   ").Count == 0, "The Redis console split a command line wrongly.");
try { RedisConsole.Tokenize("GET \"open"); throw new InvalidOperationException("An unclosed quote was accepted."); } catch (ArgumentException) { }
RedisConsole.Info Described(string name, string flags, string categories) => new(name, flags.Split(' ', StringSplitOptions.RemoveEmptyEntries), categories.Split(' ', StringSplitOptions.RemoveEmptyEntries), 1, 1, 1);
Require(RedisConsole.Refusal("get", Described("get", "readonly fast", "@read @string @fast")) == "" &&
    RedisConsole.Refusal("set", Described("set", "write denyoom", "@write @string")).Contains("writes data") &&
    RedisConsole.Refusal("flushall", Described("flushall", "write", "@keyspace @write @slow @dangerous")).Contains("writes data") &&
    RedisConsole.Refusal("slowlog|get", Described("slowlog|get", "admin loading stale", "@admin @slow @dangerous")).Contains("administrative") &&
    RedisConsole.Refusal("keys", Described("keys", "readonly", "@keyspace @read @slow @dangerous")).Contains("dangerous") &&
    RedisConsole.Refusal("eval", Described("eval", "noscript stale may_replicate", "@slow @scripting")).Contains("may_replicate") &&
    RedisConsole.Refusal("subscribe", Described("subscribe", "pubsub noscript", "@pubsub @slow")).Contains("Pub/Sub view") &&
    RedisConsole.Refusal("xread", Described("xread", "readonly blocking", "@read @stream @blocking")).Contains("block") &&
    RedisConsole.Refusal("select", Described("select", "loading stale fast", "@keyspace @fast")).Contains("connection") &&
    RedisConsole.Refusal("nope", null).Contains("doesn't know"),
    "The Redis console refused the wrong commands.");
Require(RedisConsole.Complete("xin", ["xinfo", "xinfo|groups", "xadd", "get"]).SequenceEqual(["XINFO"]) &&
    RedisConsole.Complete("XINFO GR", ["xinfo", "xinfo|groups", "xinfo|stream", "xinfo|help"]).SequenceEqual(["XINFO GROUPS"]) &&
    RedisConsole.LookupName(["XINFO", "groups", "k"], ["xinfo", "xinfo|groups"]) == "xinfo|groups" && RedisConsole.LookupName(["GET", "k"], ["get"]) == "get",
    "Redis console completion was wrong.");
RedisNode Doc(params (string Name, RedisNode Value)[] fields) => RedisNode.List(fields.SelectMany(f => new[] { RedisNode.Of(f.Name), f.Value }).ToArray());
var zrangeDocs = RedisNode.List(RedisNode.Of("zrange"), Doc(("summary", RedisNode.Of("Returns members in a sorted set within a range of indexes.")), ("since", RedisNode.Of("1.2.0")),
    ("arguments", RedisNode.List(
        Doc(("name", RedisNode.Of("key")), ("type", RedisNode.Of("key")), ("display_text", RedisNode.Of("key"))),
        Doc(("name", RedisNode.Of("start")), ("type", RedisNode.Of("string")), ("display_text", RedisNode.Of("start"))),
        Doc(("name", RedisNode.Of("sortby")), ("type", RedisNode.Of("oneof")), ("flags", RedisNode.List(RedisNode.Of("optional"))), ("arguments", RedisNode.List(
            Doc(("name", RedisNode.Of("byscore")), ("type", RedisNode.Of("pure-token")), ("token", RedisNode.Of("BYSCORE"))),
            Doc(("name", RedisNode.Of("bylex")), ("type", RedisNode.Of("pure-token")), ("token", RedisNode.Of("BYLEX")))))),
        Doc(("name", RedisNode.Of("limit")), ("type", RedisNode.Of("block")), ("token", RedisNode.Of("LIMIT")), ("flags", RedisNode.List(RedisNode.Of("optional"))), ("arguments", RedisNode.List(
            Doc(("name", RedisNode.Of("offset")), ("type", RedisNode.Of("integer")), ("display_text", RedisNode.Of("offset"))),
            Doc(("name", RedisNode.Of("count")), ("type", RedisNode.Of("integer")), ("display_text", RedisNode.Of("count")))))),
        Doc(("name", RedisNode.Of("member")), ("type", RedisNode.Of("string")), ("display_text", RedisNode.Of("member")), ("flags", RedisNode.List(RedisNode.Of("multiple"))))))));
Require(RedisConsole.Syntax(zrangeDocs) == "ZRANGE key start [BYSCORE | BYLEX] [LIMIT offset count] member [member ...] — Returns members in a sorted set within a range of indexes. (since 1.2.0)",
    $"Redis syntax help was wrong: {RedisConsole.Syntax(zrangeDocs)}");
var consoleRows = RedisConsole.Rows(RedisNode.List(RedisNode.Of("a"), RedisNode.List(RedisNode.Of(5), RedisNode.Nil), RedisNode.List()));
Require(consoleRows.SequenceEqual([("1", "text", "a"), ("2.1", "integer", "5"), ("2.2", "nil", "(nil)"), ("3", "array", "(empty)")]),
    "Redis console replies were numbered wrongly.");
Require(RedisCluster.KeySlot("123456789") == 12739 && RedisCluster.KeySlot("foo") == 12182 && RedisCluster.KeySlot("{user1000}.following") == RedisCluster.KeySlot("user1000") &&
    RedisCluster.KeySlot("foo{}{bar}") == RedisCluster.KeySlot("foo{}{bar}"u8) && RedisCluster.KeySlot("foo{}{bar}") != RedisCluster.KeySlot("bar") &&
    RedisCluster.HashTag("{cargo}:north") == "cargo" && RedisCluster.HashTag("a{}b") == "", "Redis Cluster key slots were wrong.");
var (nodeShards, nodeSelf) = RedisCluster.ParseNodes(
    "07c3 10.0.0.1:7000@17000 myself,master - 0 0 1 connected 0-5460 7000\n" +
    "a1b2 10.0.0.2:7001@17001 master - 0 0 2 connected 5461-16383\n" +
    "ffee 10.0.0.3:7002@17002 slave a1b2 0 0 2 connected\n" +
    "dead 10.0.0.4:7003@17003 master,fail - 0 0 3 disconnected\n");
Require(nodeSelf == "07c3" && nodeShards.Count == 3 && nodeShards[0].Ranges.SequenceEqual([(0, 5460), (7000, 7000)]) && nodeShards[0].SlotCount == 5462 &&
    nodeShards[1].Nodes.Count == 2 && nodeShards[1].Nodes[1] is { Role: "replica", Endpoint: "10.0.0.3:7002", Health: "online" } &&
    nodeShards[2].Nodes[0].Health == "failed" && RedisCluster.Owner(nodeShards, 7000)?.Primary?.Id == "07c3" && RedisCluster.Owner(nodeShards, 6000)?.Primary?.Id == "a1b2",
    "CLUSTER NODES was read wrongly.");
var nodeReport = RedisCluster.Report(new RedisCluster.Reading { Enabled = true, Source = "CLUSTER NODES", Myself = "07c3", LookupKey = "foo", Slot = 12182 }.Also(r => r.Shards.AddRange(nodeShards)));
Require(nodeReport.Figure!.Marks.Count(m => m.Kind == "Rect" && m.Role.StartsWith("series:")) >= 4 && nodeReport.Facts.Any(f => f.Name == "Key foo" && f.Value.Contains("10.0.0.2:7001")) &&
    nodeReport.Sections[0].Table.Rows.Count == 3, "The Redis Cluster report was wrong.");
Require(RedisStreams.State(2, 10 * 60_000).State == "Stuck" && RedisStreams.State(2, 1000).State == "Active" && RedisStreams.State(0, 2 * 3_600_000).State == "Idle" &&
    RedisStreams.State(0, 1000).State == "Active", "Redis stream consumer states were wrong.");
Require(RedisTypes.LooksGeo([3471579339700058, 3471579339700001]) && !RedisTypes.LooksGeo([1, 2, 3]) && !RedisTypes.LooksGeo([3471579339700058.5]) && !RedisTypes.LooksGeo([]) &&
    RedisTypes.Hyperloglog("HYLL\x01rest"u8) == (true, "sparse") && RedisTypes.Hyperloglog("HYLL\0"u8) == (true, "dense") && !RedisTypes.Hyperloglog("plain"u8).Hll &&
    RedisTypes.Positions([0b0101_1000, 0, 0b0010_0000]).SequenceEqual([1L, 3, 4, 18]), "Redis key shape detection was wrong.");
Require(RedisLive.Product(new Dictionary<string, string> { ["redis_version"] = "7.2.4", ["server_name"] = "valkey", ["valkey_version"] = "8.1.0" }) == "Valkey 8.1.0" &&
    RedisLive.Product(new Dictionary<string, string> { ["redis_version"] = "8.0.2" }) == "Redis 8.0.2" &&
    RedisLive.Product(new Dictionary<string, string> { ["redis_version"] = "8.0.2", ["server_name"] = "redis" }) == "Redis 8.0.2", "The Redis server name was wrong.");
var liveA = new RedisLive.Sample(DateTimeOffset.Now, new Dictionary<string, string> { ["keyspace_hits"] = "10", ["keyspace_misses"] = "10", ["used_memory"] = "1000" });
var liveB = new RedisLive.Sample(DateTimeOffset.Now.AddSeconds(2), new Dictionary<string, string> { ["keyspace_hits"] = "40", ["keyspace_misses"] = "20", ["used_memory"] = "1500" });
Require(Math.Abs(RedisLive.HitRate(null, liveA) - 0.5) < 1e-9 && Math.Abs(RedisLive.HitRate(liveA, liveB) - 0.75) < 1e-9 && double.IsNaN(RedisLive.HitRate(liveA, liveA)) &&
    RedisLive.Add(Enumerable.Repeat(liveA, RedisLive.Kept).ToList(), liveB) is { Count: RedisLive.Kept } kept && kept[^1] == liveB, "Redis live hit rates or history were wrong.");
var monitorOff = RedisLatency.Report(new RedisLatency.Reading { Threshold = RedisLatency.ThresholdFromDoctor("I'm sorry, Dave, I can't do that. Latency monitoring is disabled in this Redis instance."), SlowNote = RedisLatency.SlowLogDenied });
Require(monitorOff.Facts.Any(f => f.Name == "Latency monitor" && f.Value.StartsWith("Off")) && monitorOff.Sections[1].Note == RedisLatency.MonitorOff &&
    monitorOff.Sections[0].Note == RedisLatency.SlowLogDenied && monitorOff.Figure is null && RedisLatency.ThresholdFromDoctor("Dave, no latency spike was observed") == "",
    "The Redis latency report didn't say monitoring is off or the slow log is denied.");
Require(RedisPubSub.Targets("news  alerts:* news room[12]") is ({ Count: 1 } channels, { Count: 2 } patterns) && channels[0] == "news" && patterns.SequenceEqual(["alerts:*", "room[12]"]),
    "Redis Pub/Sub targets were split wrongly.");
try { RedisPubSub.Targets("  "); throw new InvalidOperationException("An empty Pub/Sub target was accepted."); } catch (ArgumentException) { }
Require(RedisFigures.Bins([1, 2, 3, 4], 2).Select(b => b.Count).SequenceEqual([2L, 2]) && RedisFigures.Bins([5, 5], 4) is [{ Count: 2 }] &&
    RedisFigures.Sparklines([new("Memory", [1, 2, 3], "3", "teal")], 600).Marks.Count(m => m.Kind == "Line") == 3,
    "Redis figure layouts were wrong.");

async Task CheckCluster(string address)
{
    // A one-node Redis Cluster holding all 16,384 slots (.github/fixtures/redis-cluster.sh).
    using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(30));
    using var node = await RedisWorkspace.Connect(address, limit.Token);
    var state = await node.ClusterState("{cargo}:north", limit.Token);
    var report = RedisCluster.Report(state);
    Require(node.Cluster && state.Enabled && state.Info.GetValueOrDefault("cluster_state") == "ok" && state.Source == "CLUSTER SHARDS" &&
        state.Shards is [{ Ranges: [(0, 16383)] } shard] && shard.Primary?.Endpoint.EndsWith(":" + node.Target.Port) == true && shard.Primary.Health == "online" &&
        state.Slot == RedisCluster.KeySlot("cargo") && state.KeysInSlot == 2 && state.Myself == shard.Primary.Id &&
        report.Facts.Any(f => f.Name == "Slots assigned" && f.Value.StartsWith("16,384")) && report.Figure is not null,
        $"The Redis Cluster view was wrong: {state.Note} {string.Join(", ", state.Info.Select(p => p.Key + "=" + p.Value))}");
    var listed = new HashSet<string>(StringComparer.Ordinal);
    var at = "0";
    do
    {
        var page = await node.ScanKeys("*", at, limit.Token);
        foreach (var key in page.Items) listed.Add(Encoding.UTF8.GetString(key));
        at = page.Cursor;
    } while (at != "0");
    var inspected = await node.Inspect("{cargo}:north"u8.ToArray(), "*", "0", limit.Token);
    var get = await node.RunCommand("GET {cargo}:east", limit.Token);
    Require(listed.SetEquals(["{cargo}:north", "{cargo}:east", "depot"]) && inspected is { Type: "string", Entries: [{ Value: "crate north" }] } && get.Reply.Value == "crate east",
        $"Keys on the Redis Cluster node weren't read: {string.Join(", ", listed)}");
    try { using var numbered = await RedisWorkspace.Connect(address.TrimEnd('/') + "/3", limit.Token); throw new InvalidOperationException("A cluster connection to database 3 was accepted."); }
    catch (ArgumentException error) when (error.Message.Contains("only database 0")) { }
}

var fixture = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_REDIS_URI");
// Saved connections: the address keeps everything but the password, and the password goes back in unchanged.
foreach (var (full, saved, secret) in new[]
{
    ("redis://:secret@127.0.0.1:6379/0", "redis://127.0.0.1:6379/0", "secret"),
    ("rediss://cowboy:p%40ss%3Aw%2Frd@cache.example.org:6380/2", "rediss://cowboy@cache.example.org:6380/2", "p@ss:w/rd"),
    ("redis://127.0.0.1", "redis://127.0.0.1", "")
})
{
    var (address, password) = RedisWorkspace.SplitPassword(full);
    Require(address == saved && password == secret &&
        RedisWorkspace.Parse(EngineAddress.WithPassword(address, password)) == RedisWorkspace.Parse(full),
        $"A saved Redis address must drop only the password: {address}");
}
Require(RedisWorkspace.Parse(RedisWorkspace.SplitPassword("redis://:secret@127.0.0.1/1").Address).Password is null,
    "A saved Redis address without a user must parse with no password.");

// Reviewed edits: the staging rules, summary and commands, without a server.
RedisEditChecks.Model();
var clusterFixture = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_REDIS_CLUSTER_URI");
if (clusterFixture is not null) await CheckCluster(clusterFixture);
if (fixture is null)
{
    Require(args.Contains("--parser-only") || clusterFixture is not null, "Set DBCOWBOY_TEST_REDIS_URI or pass --parser-only.");
    Console.WriteLine(clusterFixture is null ? "Redis endpoint and value preview checks passed." : "Redis endpoint, value preview and cluster checks passed.");
    return;
}

using var token = new CancellationTokenSource(TimeSpan.FromSeconds(35));
using var workspace = await RedisWorkspace.Connect(fixture, token.Token);
Require(workspace.Target.Database == 3 && workspace.Target.Password is null, "Redis workspace identity is incorrect.");
var found = new HashSet<string>(StringComparer.Ordinal);
var cursor = "0";
var pages = 0;
do
{
    var page = await workspace.ScanKeys("scan:*", cursor, token.Token);
    foreach (var key in page.Items) found.Add(Encoding.UTF8.GetString(key));
    cursor = page.Cursor;
    pages++;
} while (cursor != "0" && pages < 100);
Require(cursor == "0" && pages > 1 && found.Count == 280 && found.All(key => key.StartsWith("scan:")), "Redis SCAN, cursor handling or database selection failed.");
var binary = "shipment:bin\0key"u8.ToArray();
var binaryResult = await workspace.Inspect(binary, "*", "0", token.Token);
Require(binaryResult.Entries is [{ Value: "54 pending" }] && RedisWorkspace.ClipboardKey(binary) == ("\"shipment:bin\\x00key\"", true),
    "Redis could not inspect or copy a binary key.");

var hash = await workspace.Inspect("shipment:2048"u8.ToArray(), "*", "0", token.Token);
Require(hash.Type == "hash" && hash.Count == 4 && hash.TtlMilliseconds > 0 &&
    hash.Entries.Any(entry => entry.Name == "binary" && entry.Value == "0xFF0009") &&
    hash.Entries.Any(entry => entry.Name == "empty" && entry.Value == "\"\""), "Redis hash metadata or binary field preview failed.");
var filtered = await workspace.Inspect("shipment:2048"u8.ToArray(), "dest*", "0", token.Token);
Require(filtered.Entries is [{ Name: "destination", Value: "Salt Lake City" }], "Redis field filtering failed.");

foreach (var (key, type, value) in new[] {
    ("summary", "string", "54 pending"), ("stops", "list", "Boise"), ("tags", "set", "cold"),
    ("priority", "zset", "2"), ("events", "stream", "state = received")
})
{
    var result = await workspace.Inspect(Encoding.UTF8.GetBytes($"shipment:{key}"), "*", "0", token.Token);
    Require(result.Type == type && result.TtlMilliseconds == -1 && result.Entries.Any(entry => entry.Value == value), $"Redis {type} preview failed.");
}
var missing = await workspace.Inspect("unrelated"u8.ToArray(), "*", "0", token.Token);
Require(missing.Type == "none" && missing.TtlMilliseconds == -2, "The connection read beyond the selected Redis database.");
foreach (var (key, type, middle, end) in new[] {
    ("page:list", "list", "101", "205"), ("page:zset", "zset", "cargo-101", "cargo-205"),
    ("page:stream", "stream", "1-101", "1-205")
})
{
    var raw = Encoding.UTF8.GetBytes(key);
    var first = await workspace.Inspect(raw, "*", "0", token.Token);
    Require(first.Type == type && first.Count == 205 && first.Entries.Count == 100 && first.Cursor.StartsWith(type + ":") &&
        first.Limited == (type == "stream") && !first.Entries[0].Value.Contains("omitted"), $"Redis {type} first page failed.");
    var next = await workspace.Inspect(raw, "*", first.Cursor, token.Token);
    Require(next.Entries.Count == 100 && next.Entries[0].Name == middle && !next.Limited, $"Redis {type} second page failed.");
    var last = await workspace.Inspect(raw, "*", next.Cursor, token.Token);
    Require(last.Entries.Count == 5 && last.Entries[^1].Name == end && last.Cursor == "0", $"Redis {type} last page failed.");
    var reset = await workspace.Inspect(raw, "*", type == "list" ? "zset:100" : "list:100", token.Token);
    Require(reset.Entries[0] == first.Entries[0], "A Redis continuation for a different data type must restart at the first page.");
}
// Server status from INFO, and the connected clients (the fixture account may run CLIENT LIST).
var parsedInfo = RedisWorkspace.ParseInfo("# Server\r\nredis_version:8.0.2\r\nuptime_in_seconds:90\r\n\r\n# Stats\r\nkeyspace_hits:3\r\n");
Require(parsedInfo["redis_version"] == "8.0.2" && parsedInfo["keyspace_hits"] == "3" && parsedInfo.Count == 3, "Redis INFO was not read.");
var serverStatus = await workspace.ServerStatus(token.Token);
Require(serverStatus.Facts.Any(fact => fact.Name == "Version" && fact.Value.Length > 0) &&
    serverStatus.Facts.Any(fact => fact.Name == "Memory in use") && serverStatus.Activity.Rows.Count >= 1,
    "Redis server status or client list failed.");
// Memory: every key in the fixture database is measured, grouped by prefix, with its type, encoding and expiry.
var memory = await workspace.Memory(token.Token);
var memoryReport = RedisMemory.Report(memory);
var prefixes = memory.Keys.GroupBy(key => key.Prefix).ToDictionary(group => group.Key, group => group.ToList());
Require(memory.Complete && memory.Keys.Count == memory.DatabaseSize && memory.DatabaseSize > 280 && !memory.Lfu &&
    prefixes["scan"].Count == 280 && prefixes["scan"].All(key => key is { Type: "string", Encoding: "embstr", Bytes: > 0, TtlMilliseconds: -1, Idle: >= 0 }) &&
    prefixes["shipment"].Any(key => key is { Display: "shipment:2048", Type: "hash", TtlMilliseconds: > 0 }) &&
    prefixes["page"].Any(key => key is { Display: "page:stream", Type: "stream" }) && !memory.Keys.Any(key => key.Display == "unrelated") &&
    memoryReport.Figure!.Marks.Any(mark => mark.Kind == "Rect" && mark.Key == "scan") &&
    memoryReport.Sections[0].Table.Rows.Count == prefixes.Count && memoryReport.Facts.Any(fact => fact.Name == "Keys with an expiry"),
    $"The Redis memory sample was wrong: {memory.Keys.Count} of {memory.DatabaseSize}, {string.Join(", ", prefixes.Keys)}");
Require(RedisMemory.Pattern("a*b?[c]") == @"a\*b\?\[c\]:*" && RedisMemory.PrefixOf("user:1:name") == "user" && RedisMemory.PrefixOf(":lead") == "" &&
    RedisMemory.PrefixOf("plain") == "", "Redis prefix patterns were not escaped.");
// Modules: Redis 8 ships JSON, Search, time series and Bloom; the fixture adds a key of each and a Search index.
var modules = await workspace.Modules(token.Token);
var modulesReport = RedisModules.Report(modules);
if (modules.Modules.Any(m => m.Name == "ReJSON"))
{
    Require(modules.Modules.Any(m => m.Name == "search" && m.Using.Contains("ReJSON")) && modules.Modules.All(m => m.Version.Length > 0) &&
        modules.Indexes?.FirstOrDefault(i => i.Name == "module_index") is { On: "JSON", Documents: 1 } index && index.Prefixes.Contains("module:") && index.Fields.Contains("name") &&
        modules.Keys.Any(k => k is { Key: "module:json", Type: "ReJSON-RL", Summary: "Root object" }) &&
        modules.Keys.Any(k => k.Key == "module:temps" && k.Summary.Contains("totalSamples 2")) &&
        modules.Keys.Any(k => k.Key == "module:seen" && k.Summary.Contains("Number of items inserted 1")) &&
        modulesReport.Figure is not null && modulesReport.Sections[2].Table.Rows.Count == modules.Keys.Count,
        $"Redis modules were read wrongly: {string.Join(", ", modules.Keys.Select(k => $"{k.Key}={k.Summary}"))} / {modules.IndexNote}");
    // The inspector opens module keys: JSON by path, a time series newest first, a Bloom filter's info.
    var json = await workspace.Inspect(System.Text.Encoding.UTF8.GetBytes("module:json"), "*", "0", token.Token);
    var temps = await workspace.Inspect(System.Text.Encoding.UTF8.GetBytes("module:temps"), "*", "0", token.Token);
    var seen = await workspace.Inspect(System.Text.Encoding.UTF8.GetBytes("module:seen"), "*", "0", token.Token);
    Require(json.Entries.Select(e => $"{e.Name}={e.Value}").SequenceEqual(["$.name=\"Durango\"", "$.stops[0]=1", "$.stops[1]=2", "$.cold=true", "$.route.from=\"Boise\""]) &&
        temps.Count == 2 && temps.Entries[0].Name == "2023-11-14 22:14:20.000Z" && temps.Entries[0].Value == "4.25" &&
        seen.Entries.Any(e => e.Name == "Capacity"), "Redis module keys did not open in the inspector.");
}
// Without JSON (Homebrew Redis loads only vector sets, Redis 7 loads nothing) the fixture adds no module keys but a vector set.
else Require(modules.Keys.All(k => k.Type == "vectorset") && (modules.Indexes ?? []).Count == 0 && (modules.Modules.Count > 0 || modulesReport.FigureCaption.Contains("no modules")), "A server without JSON reported module keys.");
Require(RedisModules.ParseModules("# Modules\r\nmodule:name=search,ver=80001,api=1,filters=0,usedby=[],using=[ReJSON|x],options=[handle-io-errors]\r\n")
        is [{ Name: "search", Version: "8.0.1", UsedBy: "", Using: "ReJSON, x" }] &&
    RedisModules.FlattenJson("""[{"a b":[],"c":{}}]""", 10).Leaves.SequenceEqual([("$[\"a b\"]", "[]"), ("$.c", "{}")]),
    "Redis module lines or JSON paths were read wrongly.");
// Search: the fixture's cargo_index (text, tag and a 3-dimensional cosine vector field) and vectors:cargo.
var targets = await workspace.SearchTargets(token.Token);
var hasSearch = modules.Modules.Any(m => m.Name == "search");
var hasSets = targets.Sets.Count > 0;
Require(hasSets ? targets.Sets is [{ Key: "vectors:cargo", Size: 3, Dimensions: 3 } set] && set.Quantization.Length > 0 && targets.SetNote.Length == 0
        : targets.SetNote.Length == 0 && !modules.Keys.Any(k => k.Type == "vectorset"),
    $"Redis vector sets were read wrongly: {string.Join(", ", targets.Sets.Select(v => $"{v.Key}:{v.Size}:{v.Dimensions}"))} {targets.SetNote}");
if (hasSets)
{
    var near = await workspace.SearchVectorSet(targets.Sets[0], "[1, 0.1, 0]", 5, token.Token);
    var byName = await workspace.SearchVectorSet(targets.Sets[0], "north", 2, token.Token);
    Require(near is { Kind: "Vector", Measure: "similarity", LowerIsCloser: false } && near.Hits.Select(h => h.Label).SequenceEqual(["north", "northeast", "east"]) &&
        near.Hits[0].Fields.Any(f => f.Name == "attributes" && f.Value.Contains("cold")) && near.Hits.Zip(near.Hits.Skip(1)).All(p => p.First.Score >= p.Second.Score) &&
        byName.Hits.Select(h => h.Label).SequenceEqual(["north", "northeast"]),
        $"Redis vector set search was wrong: {string.Join(", ", near.Hits.Select(h => $"{h.Label}={h.Score}"))}");
    try { await workspace.SearchVectorSet(targets.Sets[0], "[1, 0]", 5, token.Token); throw new InvalidOperationException("A 2-number vector searched a 3-dimensional set."); }
    catch (ArgumentException error) when (error.Message.Contains("3 numbers")) { }
}
if (hasSearch)
{
    var cargo = targets.Indexes.FirstOrDefault(i => i.Name == "cargo_index");
    Require(cargo is { On: "HASH", Documents: 3, Vectors: [{ Name: "embedding", DataType: "FLOAT32", Dimensions: 3, Metric: "COSINE", Algorithm: "FLAT" }] } &&
        cargo.Fields.Contains("title TEXT") && cargo.Fields.Contains("kind TAG") && targets.Indexes.Any(i => i is { Name: "module_index", Vectors.Count: 0 }),
        $"Redis Search indexes were read wrongly: {string.Join(" / ", targets.Indexes.Select(i => $"{i.Name}:{i.On}:{i.Documents}:{i.Fields}"))}");
    var words = await workspace.SearchIndex(cargo!, "cold", 10, token.Token);
    var tagged = await workspace.SearchIndex(cargo!, "@kind:{dry}", 10, token.Token);
    var knn = await workspace.SearchIndex(cargo!, "[0, 1, 0]", 3, token.Token);
    var report = RedisSearch.Report(targets, knn, "");
    Require(words is { Kind: "Text", Measure: "relevance" } && words.Hits.Count == 2 && words.Hits.All(h => h.Score > 0 && h.Label.StartsWith("cargo:", StringComparison.Ordinal)) &&
        words.Hits.All(h => h.Fields.Any(f => f.Name == "title") && !h.Fields.Any(f => f.Name == "embedding")) &&
        tagged.Hits is [{ Label: "cargo:east" }] &&
        knn is { Kind: "Vector", Measure: "cosine distance", LowerIsCloser: true } && knn.Hits.Select(h => h.Label).SequenceEqual(["cargo:east", "cargo:northeast", "cargo:north"]) &&
        Math.Abs(knn.Hits[0].Score) < 1e-6 && Math.Abs(knn.Hits[2].Score - 1) < 1e-6 &&
        report.Sections[0].Title == "Neighbours" && report.Sections[0].Table.Rows.Count == 3 && report.Sections[1].Table.Rows.Count == targets.Indexes.Count &&
        report.Figure!.Marks.Count(m => m.Kind == "Rect" && m.Role == "accent") == 1,
        $"Redis Search was wrong: {string.Join(", ", knn.Hits.Select(h => $"{h.Label}={h.Score}"))} / {string.Join(", ", words.Hits.Select(h => h.Label))}");
    foreach (var bad in new[] { "[1, 2]", "@kind:{" })
    {
        try { await workspace.SearchIndex(cargo!, bad, 3, token.Token); throw new InvalidOperationException($"Redis accepted a bad search: {bad}"); }
        catch (ArgumentException) { }
    }
    try { await workspace.SearchIndex(targets.Indexes.First(i => i.Name == "module_index"), "[1, 2, 3]", 3, token.Token); throw new InvalidOperationException("A vector searched an index without vectors."); }
    catch (ArgumentException error) when (error.Message.Contains("no vector field")) { }
}
else Require(targets.IndexNote.Contains("isn't loaded") && targets.Indexes.Count == 0, "A server without Search listed Search indexes.");
Require(RedisSearch.ReadAttributes([["identifier", "t", "attribute", "t", "type", "TEXT", "WEIGHT", "1", "SORTABLE"], ["identifier", "v", "attribute", "v", "type", "VECTOR", "algorithm", "HNSW", "data_type", "FLOAT64", "dim", "4", "distance_metric", "L2"]])
        is ("t TEXT, v VECTOR", [{ Name: "v", DataType: "FLOAT64", Dimensions: 4, Metric: "L2", Algorithm: "HNSW" } v]) &&
    RedisSearch.Blob(v, [1, 2, 3, 4]).Length == 32 && RedisSearch.Measure("IP") == "inner product distance",
    "Redis Search attributes were read wrongly.");
// Slow log and latency: the fixture's two busy scripts are in the slow log and the latency monitor's "command" event.
var latency = await workspace.Latency(token.Token);
var latencyReport = RedisLatency.Report(latency);
Require(latency.SlowNote.Length == 0 && latency.LatencyNote.Length == 0 && latency.Slow.Count(e => e.Arguments is ["EVAL", ..] && e.Micros >= 20_000) >= 2 &&
    latency.Slow.All(e => e.Client.Length > 0) && latency.SlowLength >= latency.Slow.Count &&
    latency.Events.Any(e => e.Name == "command" && e.Max >= 20) && latency.History["command"].Count >= 2 && latency.Threshold != "0" &&
    latencyReport.Figure!.Marks.Any(m => m.Kind == "Dot" && m.Key == "command") && latencyReport.Facts.Any(f => f.Name == "Latency monitor" && f.Value.StartsWith("On")) &&
    latencyReport.Sections[0].Table.Rows.Count == latency.Slow.Count,
    $"The Redis slow log or latency monitor was read wrongly: {latency.SlowNote} {latency.LatencyNote} {string.Join(", ", latency.Events.Select(e => e.Name))}");
// Streams: stream:orders has groups shippers (lag 2, alice holding two entries, bob none) and audit (lag 5).
var streams = await workspace.Streams("stream:orders", token.Token);
var streamsReport = RedisStreams.Report(streams);
Require(streams.Key == "stream:orders" && streams.Streams.Any(s => s is ("stream:orders", 5)) && streams.Streams.Any(s => s.Key == "page:stream") &&
    streams.Info["length"] == "5" && streams.Info["first-entry"] == "1-1" && streams.Info["last-entry"] == "1-5" &&
    streams.Groups.Any(g => g is { Name: "shippers", Consumers: 2, Pending: 2, LastDelivered: "1-3", EntriesRead: 3, Lag: 2 }) &&
    streams.Groups.Any(g => g is { Name: "audit", Pending: 0, Lag: 5 }) &&
    streams.Consumers.Any(c => c is { Group: "shippers", Name: "alice", Pending: 2 }) && streams.Consumers.Any(c => c is { Name: "bob", Pending: 0 }) &&
    streams.Summaries.Any(m => m is { Group: "shippers", Count: 2, Lowest: "1-1", Highest: "1-2" } && m.Consumers.SequenceEqual([("alice", 2L)])) &&
    streams.Pending.Select(p => p.Id).SequenceEqual(["1-1", "1-2"]) && streams.Pending.All(p => p is { Consumer: "alice", Deliveries: 1 }) &&
    streamsReport.Figure!.Marks.Any(m => m.Key == "audit") && streamsReport.Sections[1].Table.Rows.Count == 2,
    $"Redis streams were read wrongly: {string.Join(", ", streams.Groups)} / {streams.FullNote}");
var firstStream = await workspace.Streams("", token.Token);
Require(firstStream.Key == firstStream.Streams[0].Key, "The Redis streams view didn't open the first stream.");
// Key shape: a sorted set's histogram, a geo set's positions, a HyperLogLog's estimate and a bitmap's bits.
var scores = await workspace.Shape("shape:scores"u8.ToArray(), token.Token);
var depots = await workspace.Shape("shape:depots"u8.ToArray(), token.Token);
var visitors = await workspace.Shape("shape:visitors"u8.ToArray(), token.Token);
var active = await workspace.Shape("shape:active"u8.ToArray(), token.Token);
var hashShape = await workspace.Shape("shipment:2048"u8.ToArray(), token.Token);
var scoresReport = RedisTypes.Report(scores);
Require(scores is { Kind: "zset", Count: 40, Sampled: false } && scores.Scores.Count == 40 &&
    scoresReport.Sections[0].Table.Rows.Cast<System.Data.DataRow>().Sum(r => int.Parse((string)r[2])) == 40 && scoresReport.Figure!.Marks.Count(m => m.Kind == "Rect" && m.Role == "teal") == 20 &&
    depots is { Kind: "geo", Count: 3 } && depots.Places.Count == 3 && depots.Places.Any(p => p.Label == "Boise" && Math.Abs(p.Longitude + 116.2023) < 1e-3 && Math.Abs(p.Latitude - 43.615) < 1e-3) &&
    RedisTypes.Report(depots).Figure!.Marks.Count(m => m.Kind == "Dot") == 3 &&
    visitors is { Kind: "hyperloglog", Count: 4, Encoding: "sparse" } &&
    active is { Kind: "bitmap", Count: 4, FirstSet: 1, FirstClear: 0, Bytes: 2 } && active.SetBits.SequenceEqual([1L, 3, 4, 10]) &&
    RedisTypes.Report(active).Figure!.Marks.Count(m => m.Role == "accent") == 4 && hashShape.Kind == "other" && RedisTypes.Report(hashShape).FigureCaption.Contains("sorted sets"),
    $"Redis key shapes were read wrongly: {scores.Kind}/{depots.Kind}/{visitors.Kind}:{visitors.Count}/{active.Kind}:{string.Join(",", active.SetBits)}");
// Console: reads run, writes and admin commands are refused before they are sent, Search runs on database 0.
var names = await workspace.CommandNames(token.Token);
var got = await workspace.RunCommand("GET shipment:summary", token.Token);
var groupsRun = await workspace.RunCommand("XINFO GROUPS stream:orders", token.Token);
var missingRun = await workspace.RunCommand("HGET shipment:2048 nothing", token.Token);
var help = await workspace.CommandHelp("ZRANGE shape:scores 0", token.Token);
Require(names.Contains("get") && names.Contains("xinfo|groups") && got.Refused == "" && got.Reply.Value == "54 pending" && got.Database == 3 &&
    groupsRun.Refused == "" && groupsRun.Command?.Name == "xinfo|groups" && RedisConsole.Rows(groupsRun.Reply).Any(r => r.Value == "shippers") &&
    missingRun.Reply.IsNil && help.StartsWith("ZRANGE key start stop", StringComparison.Ordinal) && help.Contains("since") &&
    RedisConsole.Report(got).Sections[0].Table.Rows.Count == 1,
    $"The Redis console didn't run reads: {got.Refused} {got.Reply.Flat} / {help}");
foreach (var (line, reason) in new[] { ("SET shipment:summary changed", "writes"), ("FLUSHALL", "writes"), ("SLOWLOG GET 1", "administrative"), ("SELECT 0", "connection"),
    ("CONFIG GET maxmemory", "administrative"), ("SUBSCRIBE cowboy:news", "Pub/Sub"), ("EVAL \"return 1\" 0", "EVAL_RO"), ("NOSUCHCOMMAND", "doesn't know") })
{
    var refused = await workspace.RunCommand(line, token.Token);
    Require(refused.Refused.Contains(reason) && refused.Reply.IsNil && RedisConsole.Report(refused).Sections.Count == 0, $"The Redis console didn't refuse {line}: {refused.Refused}");
}
var stillThere = await workspace.Inspect("shipment:summary"u8.ToArray(), "*", "0", token.Token);
Require(stillThere.Entries is [{ Value: "54 pending" }], "A refused console write changed the key.");
if (hasSearch)
{
    var searched = await workspace.RunCommand("FT.SEARCH cargo_index cold NOCONTENT", token.Token);
    Require(searched.Database == 0 && searched.Reply.All is [{ Text: "2" }, ..] && RedisConsole.Report(searched).Facts.Any(f => f.Value.Contains("database 0")),
        $"The console's FT.SEARCH didn't run on database 0: {searched.Refused} {searched.Reply.Flat}");
}
// Cluster on a standalone server: not in cluster mode, but the key's slot is still worked out.
var standalone = await workspace.ClusterState("{cargo}:north", token.Token);
Require(!standalone.Enabled && standalone.Slot == RedisCluster.KeySlot("cargo") && RedisCluster.Report(standalone).Facts.Any(f => f.Value.StartsWith("Off")),
    "A standalone Redis server was described as a cluster.");
// Live server card: two samples drawn as five sparklines, with the server's name.
var liveFirst = await workspace.LiveSample(token.Token);
await Task.Delay(1100, token.Token);
var history = RedisLive.Add([liveFirst], await workspace.LiveSample(token.Token));
var liveReport = RedisLive.Report(history);
Require(liveReport.Facts.Any(f => f.Name == "Server" && f.Value.StartsWith("Redis ") || f.Value.StartsWith("Valkey ")) && liveReport.Facts.Any(f => f.Name == "Eviction policy") &&
    liveReport.Figure!.Marks.Count(m => m.Kind == "Dot") == 5 && liveReport.Sections[0].Table.Rows.Count == 2 && liveReport.Facts.Any(f => f.Name == "Persistence" && f.Value.Contains("Append-only file")) &&
    serverStatus.Facts.Any(f => f.Name == "Version" && f.Value.StartsWith("Redis ")),
    "The Redis live server card was wrong.");
// Pub/Sub: listen to a channel and a pattern, publish as the fixture's publisher, and see both messages arrive.
var overviewBefore = await workspace.PubSub(token.Token);
var listener = await workspace.Listen("cowboy:news cowboy:alerts:*", token.Token);
var publisherTarget = RedisWorkspace.Parse(fixture);
{
    // The publisher may only PUBLISH, too little for a full client to connect, so it speaks RESP over a plain socket.
    using var socket = new System.Net.Sockets.TcpClient();
    await socket.ConnectAsync(publisherTarget.Host, publisherTarget.Port, token.Token);
    var stream = socket.GetStream();
    async Task<string> Send(params byte[][] parts)
    {
        var frame = new List<byte>(Encoding.ASCII.GetBytes($"*{parts.Length}\r\n"));
        foreach (var part in parts) { frame.AddRange(Encoding.ASCII.GetBytes($"${part.Length}\r\n")); frame.AddRange(part); frame.AddRange("\r\n"u8.ToArray()); }
        await stream.WriteAsync(frame.ToArray(), token.Token);
        var buffer = new byte[256];
        var read = await stream.ReadAsync(buffer, token.Token);
        return Encoding.ASCII.GetString(buffer, 0, read);
    }
    Require((await Send("AUTH"u8.ToArray(), "cowboy_publisher"u8.ToArray(), "cowboy-redis-fixture-publisher"u8.ToArray())).StartsWith("+OK"), "The fixture's publisher couldn't sign in.");
    var during = await workspace.PubSub(token.Token);
    Require((await Send("PUBLISH"u8.ToArray(), "cowboy:news"u8.ToArray(), "fresh crates"u8.ToArray())).StartsWith(":1") &&
        (await Send("PUBLISH"u8.ToArray(), "cowboy:alerts:north"u8.ToArray(), "cold\0chain"u8.ToArray())).StartsWith(":1"), "The fixture's messages had no subscriber.");
    for (int wait = 0; wait < 50 && listener.Feed.Received < 2; wait++) await Task.Delay(100, token.Token);
    Require(during.Channels.Any(c => c is ("cowboy:news", >= 1)) && during.Patterns >= 1 && overviewBefore.Note.Length == 0, "PUBSUB CHANNELS, NUMSUB or NUMPAT were read wrongly.");
}
await listener.Stop();
var feedReport = RedisPubSub.Report(overviewBefore, listener.Feed);
var heard = listener.Feed.Newest();
Require(!listener.Feed.Listening && heard.Count == 2 && heard.Any(m => m is { Channel: "cowboy:news", Pattern: "", Payload: "fresh crates" }) &&
    heard.Any(m => m is { Channel: "cowboy:alerts:north", Pattern: "cowboy:alerts:*" } && m.Payload == "\"cold\\u0000chain\"") &&
    feedReport.Sections[0].Table.Rows.Count == 2 && feedReport.Facts.Any(f => f.Name == "Messages received" && f.Value == "2"),
    $"Redis Pub/Sub messages didn't arrive: {string.Join(", ", heard.Select(m => $"{m.Channel}={m.Payload}"))}");
// Reviewed edits (DBCOWBOY_TEST_EDITS=1): the writer derived from the reader, on database 3 and the cluster node.
var edits = Environment.GetEnvironmentVariable("DBCOWBOY_TEST_EDITS") == "1";
if (edits)
{
    using var editLimit = new CancellationTokenSource(TimeSpan.FromSeconds(60));
    await RedisEditChecks.Run(fixture, clusterFixture, editLimit.Token);
}
Console.WriteLine("Redis endpoint, bounded SCAN, field filtering, binary preview, TTL, data type, server status, memory, module, search, slow log, latency, stream, key shape, console, cluster, live server and Pub/Sub checks passed." +
    (edits ? " Reviewed edits passed." : ""));

static class CheckExtensions
{
    public static T Also<T>(this T value, Action<T> action) { action(value); return value; }
}
