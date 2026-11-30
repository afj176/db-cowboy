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

if (fixture is null)
{
    Require(args.Contains("--parser-only"), "Set DBCOWBOY_TEST_REDIS_URI or pass --parser-only.");
    Console.WriteLine("Redis endpoint and value preview checks passed.");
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
Console.WriteLine("Redis endpoint, bounded SCAN, field filtering, binary preview, TTL, data type, server status, memory, module and search checks passed.");
