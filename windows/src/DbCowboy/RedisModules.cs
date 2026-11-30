using System.Globalization;
using System.Text.Json;

namespace DbCowboy;

/// <summary>
/// Redis modules, its equivalent of extensions (README, Redis modules): the modules the server has loaded (INFO
/// modules), Search indexes and their schemas (FT._LIST, FT.INFO), and the keys of module types in a sample of the
/// database (JSON, time series, Bloom and Cuckoo filters, Top-K, Count-Min sketch, t-digest, vector sets). Redis 8
/// ships JSON, Search, time series and the probabilistic types built in.
/// </summary>
internal static class RedisModules
{
    public sealed record Module(string Name, string Version, string UsedBy, string Using);
    public sealed record ModuleKey(string Key, string Type, string Summary);
    public sealed record SearchIndex(string Name, string On, string Prefixes, long Documents, string Fields);

    public sealed class Reading
    {
        public string Server { get; set; } = "";
        public List<Module> Modules { get; } = [];
        public List<SearchIndex>? Indexes { get; set; }
        public string IndexNote { get; set; } = "";
        public List<ModuleKey> Keys { get; } = [];
        public int Sampled { get; set; }
        public long DatabaseSize { get; set; }
    }

    /// <summary>What each module key type is, by the name TYPE reports.</summary>
    public static readonly IReadOnlyDictionary<string, string> KeyTypes = new Dictionary<string, string>(StringComparer.Ordinal)
    {
        ["ReJSON-RL"] = "JSON", ["TSDB-TYPE"] = "Time series", ["MBbloom--"] = "Bloom filter", ["MBbloomCF"] = "Cuckoo filter",
        ["TopK-TYPE"] = "Top-K", ["CMSk-TYPE"] = "Count-Min sketch", ["TDIS-TYPE"] = "t-digest", ["vectorset"] = "Vector set"
    };

    /// <summary>A friendly name for a key type: the module type's name, or the core type as Redis reports it.</summary>
    public static string TypeName(string type) => KeyTypes.TryGetValue(type, out var name) ? name : type;

    /// <summary>"8.0.1" from a module's numeric version 80001; other numbers as they are.</summary>
    public static string Version(string version) =>
        int.TryParse(version, NumberStyles.None, CultureInfo.InvariantCulture, out var number) && number >= 10000
            ? $"{number / 10000}.{number / 100 % 100}.{number % 100}" : version;

    /// <summary>The module lines of INFO modules: module:name=search,ver=80001,usedby=[],using=[ReJSON],…</summary>
    public static List<Module> ParseModules(string info)
    {
        var modules = new List<Module>();
        foreach (var raw in info.Split('\n'))
        {
            var line = raw.TrimEnd('\r');
            if (!line.StartsWith("module:", StringComparison.Ordinal)) continue;
            var fields = new Dictionary<string, string>(StringComparer.Ordinal);
            int at = 7;
            while (at < line.Length)
            {
                int equals = line.IndexOf('=', at);
                if (equals < 0) break;
                int end = equals + 1;
                if (end < line.Length && line[end] == '[') end = line.IndexOf(']', end) + 1;
                end = line.IndexOf(',', Math.Max(end, equals + 1));
                if (end < 0) end = line.Length;
                fields[line[at..equals]] = line[(equals + 1)..end];
                at = end + 1;
            }
            string Field(string name) => fields.TryGetValue(name, out var value) ? value.Trim('[', ']').Replace("|", ", ", StringComparison.Ordinal) : "";
            if (Field("name") is { Length: > 0 } name) modules.Add(new(name, Version(Field("ver")), Field("usedby"), Field("using")));
        }
        return modules;
    }

    /// <summary>
    /// A JSON document as one entry per leaf, keyed by its JSONPath ($.a.b[0]), up to <paramref name="limit"/> leaves; an
    /// empty object or array is a leaf of its own.
    /// </summary>
    public static (List<(string Path, string Value)> Leaves, bool Limited) FlattenJson(string json, int limit)
    {
        var leaves = new List<(string, string)>();
        bool limited = false;
        using var document = JsonDocument.Parse(json);
        void Walk(JsonElement value, string path)
        {
            if (leaves.Count >= limit) { limited = true; return; }
            switch (value.ValueKind)
            {
                case JsonValueKind.Object when value.EnumerateObject().Any():
                    foreach (var member in value.EnumerateObject())
                    {
                        var simple = member.Name.Length > 0 && member.Name.All(c => char.IsLetterOrDigit(c) || c == '_') && !char.IsDigit(member.Name[0]);
                        Walk(member.Value, simple ? $"{path}.{member.Name}" : $"{path}[{JsonSerializer.Serialize(member.Name)}]");
                    }
                    break;
                case JsonValueKind.Array when value.GetArrayLength() > 0:
                    int index = 0;
                    foreach (var item in value.EnumerateArray()) Walk(item, $"{path}[{index++}]");
                    break;
                case JsonValueKind.String:
                    leaves.Add((path, JsonSerializer.Serialize(value.GetString())));
                    break;
                default:
                    leaves.Add((path, value.GetRawText()));
                    break;
            }
        }
        // JSON.GET with the root path returns the matches as an array.
        var root = document.RootElement;
        Walk(root.ValueKind == JsonValueKind.Array && root.GetArrayLength() == 1 ? root[0] : root, "$");
        return (leaves, limited);
    }

    public static InsightReport Report(Reading reading)
    {
        var facts = ServerFacts.Kept(
            ("Server", reading.Server),
            ("Modules", reading.Modules.Count == 0 ? "None loaded" : string.Join(", ", reading.Modules.Select(m => $"{m.Name} {m.Version}"))),
            ("Search indexes", reading.Indexes?.Count.ToString("N0", CultureInfo.InvariantCulture) ?? ""),
            ("Keys sampled", reading.Sampled == 0 ? "" : $"{reading.Sampled:N0} of {reading.DatabaseSize:N0}"),
            ("Module keys in the sample", reading.Keys.Count.ToString("N0", CultureInfo.InvariantCulture)));
        var groups = reading.Keys.GroupBy(k => TypeName(k.Type)).OrderByDescending(g => g.Count()).ThenBy(g => g.Key, StringComparer.Ordinal).ToList();
        var most = Math.Max(1, groups.Count == 0 ? 1 : groups.Max(g => g.Count()));
        var rows = groups.Select((g, i) => new Figures.BarRow(g.Key, [new((double)g.Count() / most, Figures.Series(i), $"{g.Count():N0} {g.Key} keys")],
            $"{g.Count():N0} keys", g.Key)).ToList();
        var caption = reading.Modules.Count == 0
            ? "This server has no modules loaded. Redis 8 includes JSON, Search, time series and the probabilistic types; earlier versions load them as modules."
            : rows.Count == 0 ? "No keys of a module type turned up in the sample."
            : "Keys of each module type in a sample of this database. Open one from the key list to see its contents.";
        var modules = ServerFacts.Table("Module", "Version", "Used by", "Uses");
        foreach (var m in reading.Modules) modules.Rows.Add(m.Name, m.Version, m.UsedBy, m.Using);
        var indexes = ServerFacts.Table("Index", "On", "Prefixes", "Documents", "Fields");
        foreach (var x in reading.Indexes ?? []) indexes.Rows.Add(x.Name, x.On, x.Prefixes, x.Documents.ToString("N0", CultureInfo.InvariantCulture), x.Fields);
        var keys = ServerFacts.Table("Key", "Type", "Summary");
        foreach (var k in reading.Keys.OrderBy(k => TypeName(k.Type), StringComparer.Ordinal).ThenBy(k => k.Key, StringComparer.Ordinal))
            keys.Rows.Add(k.Key, TypeName(k.Type), k.Summary);
        return new InsightReport(facts, rows.Count == 0 ? null : Figures.Bars(rows, 860, 200, 120), caption,
        [
            new("Modules", reading.Modules.Count == 0 ? "No modules are loaded." : "From INFO modules.", modules),
            new("Search indexes", reading.IndexNote.Length > 0 ? reading.IndexNote : "Search indexes with what they index and their fields, from FT._LIST and FT.INFO.", indexes),
            new("Module keys", "Keys of module types in the sample, with a short summary of each.", keys)
        ]);
    }

    /// <summary>The command that summarises a module key, and the INFO fields worth showing from its reply.</summary>
    public static (string Command, string[] Fields)? SummaryCommand(string type) => type switch
    {
        "ReJSON-RL" => ("JSON.TYPE", []),
        "TSDB-TYPE" => ("TS.INFO", ["totalSamples", "retentionTime", "firstTimestamp", "lastTimestamp"]),
        "MBbloom--" => ("BF.INFO", ["Capacity", "Number of items inserted", "Size"]),
        "MBbloomCF" => ("CF.INFO", ["Number of items inserted", "Number of buckets", "Size"]),
        "TopK-TYPE" => ("TOPK.INFO", ["k", "width", "depth"]),
        "CMSk-TYPE" => ("CMS.INFO", ["width", "depth", "count"]),
        "TDIS-TYPE" => ("TDIGEST.INFO", ["Compression", "Observations"]),
        "vectorset" => ("VINFO", ["vector-dim", "size", "quant-type"]),
        _ => null
    };

    /// <summary>"Capacity 100 · Size 296" from a flat INFO reply's name and value pairs.</summary>
    public static string Summarize(IReadOnlyList<(string Name, string Value)> pairs, string[] fields) =>
        string.Join(" · ", fields.Select(f => pairs.FirstOrDefault(p => p.Name == f)).Where(p => p.Name is not null).Select(p => $"{p.Name} {p.Value}"));
}
