using System.Globalization;
using System.Text.Json;

namespace DbCowboy;

/// <summary>
/// ArangoDB collections in detail (README, ArangoDB collections): every index of every collection with its fields,
/// uniqueness, sparseness, selectivity estimate, memory and the options its type takes (TTL expiry, GeoJSON, prefix
/// fields, vector parameters and so on), each collection's figures from /_api/collection/{name}/figures, and the JSON
/// Schema rule a collection checks documents against, written out readably. Everything here only reads.
/// </summary>
internal static class ArangoCollections
{
    public sealed record Index(string Collection, string Name, string Type, IReadOnlyList<string> Fields, bool Unique, bool Sparse,
        double? Selectivity, long? Memory, string Options);
    public sealed record Schema(string Level, string Message, string Rule, IReadOnlyList<string> Summary);
    public sealed record Detail(string Name, bool Edge, long Documents, long DocumentsSize, long Indexes, long IndexMemory,
        IReadOnlyList<(string Figure, string Value)> Figures, Schema? Schema);

    public sealed class Reading
    {
        public List<Detail> Collections { get; } = [];
        public List<Index> Indexes { get; } = [];
        public List<string> Notes { get; } = [];
    }

    static string Text(JsonElement item, string name) =>
        item.ValueKind == JsonValueKind.Object && item.TryGetProperty(name, out var value)
            ? value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : value.ValueKind is JsonValueKind.Null or JsonValueKind.Undefined ? "" : value.GetRawText()
            : "";

    static double? Number(JsonElement value) => value.ValueKind == JsonValueKind.Number && value.TryGetDouble(out var number) ? number : null;

    static long Whole(JsonElement item, string name) => (long)(Number(Member(item, name)) ?? 0);

    static IEnumerable<string> Names(JsonElement list) => list.ValueKind != JsonValueKind.Array ? [] : list.EnumerateArray()
        .Select(item => item.ValueKind == JsonValueKind.String ? item.GetString() ?? ""
            : item.ValueKind == JsonValueKind.Object && item.TryGetProperty("fields", out var nested) ? string.Join(" ", Names(nested))
            : Text(item, "name") is { Length: > 0 } name ? name : Text(item, "field")).Where(name => name.Length > 0);

    static JsonElement Member(JsonElement item, string name) =>
        item.ValueKind == JsonValueKind.Object && item.TryGetProperty(name, out var value) ? value : default;

    /// <summary>
    /// The options an index type takes, in words: TTL expiry, GeoJSON, minimum word length, value types and prefix
    /// fields of multi-dimensional indexes, stored values, caching, estimates, an inverted index's analyzer and sort,
    /// and a vector index's metric, dimensions and lists.
    /// </summary>
    public static string Options(JsonElement index)
    {
        var parts = new List<string>();
        if (Number(Member(index, "expireAfter")) is { } expire) parts.Add($"expires after {expire.ToString("0.###", CultureInfo.InvariantCulture)} s");
        if (Member(index, "geoJson").ValueKind is JsonValueKind.True or JsonValueKind.False) parts.Add(Member(index, "geoJson").ValueKind == JsonValueKind.True ? "GeoJSON" : "coordinate pairs");
        if (Member(index, "legacyPolygons").ValueKind == JsonValueKind.True) parts.Add("legacy polygons");
        if (Number(Member(index, "minLength")) is { } shortest) parts.Add($"min length {shortest.ToString("0", CultureInfo.InvariantCulture)}");
        if (Text(index, "fieldValueTypes") is { Length: > 0 } types) parts.Add($"{types} values");
        if (Names(Member(index, "prefixFields")).ToList() is { Count: > 0 } prefix) parts.Add("prefix fields " + string.Join(", ", prefix));
        if (Names(Member(index, "storedValues")).ToList() is { Count: > 0 } stored) parts.Add("stores " + string.Join(", ", stored));
        if (Member(index, "cacheEnabled").ValueKind == JsonValueKind.True) parts.Add("cached");
        if (Text(index, "type") == "persistent" && Member(index, "estimates").ValueKind == JsonValueKind.False) parts.Add("no estimates");
        if (Text(index, "type") == "persistent" && Member(index, "deduplicate").ValueKind == JsonValueKind.False) parts.Add("no array deduplication");
        if (Text(index, "analyzer") is { Length: > 0 } analyzer) parts.Add("analyzer " + analyzer);
        if (Member(index, "includeAllFields").ValueKind == JsonValueKind.True) parts.Add("all fields");
        if (Names(Member(Member(index, "primarySort"), "fields")).ToList() is { Count: > 0 } sort) parts.Add("sorted by " + string.Join(", ", sort));
        var parameters = Member(index, "params");
        if (parameters.ValueKind == JsonValueKind.Object)
        {
            if (Text(parameters, "metric") is { Length: > 0 } metric) parts.Add("metric " + metric);
            if (Text(parameters, "dimension") is { Length: > 0 } dimension) parts.Add(dimension + " dimensions");
            if (Text(parameters, "nLists") is { Length: > 0 } lists) parts.Add(lists + " lists");
            if (Text(parameters, "factory") is { Length: > 0 } factory) parts.Add("factory " + factory);
        }
        if (Text(index, "trainingState") is { Length: > 0 } training) parts.Add("training " + training);
        return string.Join(", ", parts);
    }

    public static Index ReadIndex(string collection, JsonElement index)
    {
        var figures = Member(index, "figures");
        long? memory = (long?)(Number(Member(figures, "memory")) ?? Number(Member(figures, "indexSize")));
        double? selectivity = Number(Member(index, "selectivityEstimate"));
        return new(collection, Text(index, "name"), Text(index, "type"), Names(Member(index, "fields")).ToList(),
            Member(index, "unique").ValueKind == JsonValueKind.True, Member(index, "sparse").ValueKind == JsonValueKind.True, selectivity, memory, Options(index));
    }

    /// <summary>A figure's path in plain words, for the ones ArangoDB documents; others keep their dotted path.</summary>
    static string FigureName(string path) => path switch
    {
        "indexes.count" => "Indexes",
        "indexes.size" => "Index memory",
        "documentsSize" => "Documents size",
        "cacheInUse" => "Cache in use",
        "cacheSize" => "Cache size",
        "cacheUsage" => "Cache usage",
        "engine.documents" => "Documents (storage engine)",
        _ => path
    };

    /// <summary>Every figure ArangoDB reports for a collection, flattened to name and value.</summary>
    public static List<(string Figure, string Value)> Flatten(JsonElement figures)
    {
        var flat = new List<(string, string)>();
        void Walk(JsonElement value, string path)
        {
            switch (value.ValueKind)
            {
                case JsonValueKind.Object:
                    foreach (var member in value.EnumerateObject()) Walk(member.Value, path.Length == 0 ? member.Name : path + "." + member.Name);
                    break;
                case JsonValueKind.Array when path == "engine.indexes":
                    foreach (var index in value.EnumerateArray())
                        flat.Add(($"Index entries · {Text(index, "type")} {Text(index, "id")}", Whole(index, "count").ToString("N0", CultureInfo.InvariantCulture)));
                    break;
                case JsonValueKind.Number:
                    var number = value.GetDouble();
                    flat.Add((FigureName(path), path.EndsWith("ize", StringComparison.OrdinalIgnoreCase) || path.EndsWith("Usage", StringComparison.Ordinal)
                        ? ServerFacts.Bytes(number) : number.ToString("#,##0.###", CultureInfo.InvariantCulture)));
                    break;
                case JsonValueKind.True or JsonValueKind.False:
                    flat.Add((FigureName(path), value.ValueKind == JsonValueKind.True ? "Yes" : "No"));
                    break;
                default:
                    flat.Add((FigureName(path), value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : value.GetRawText()));
                    break;
            }
        }
        Walk(figures, "");
        return flat;
    }

    /// <summary>
    /// A JSON Schema rule in words, one line per top-level property in name order: its type, whether it is required,
    /// and the pattern, bounds or allowed values it carries; then whether other attributes are allowed.
    /// </summary>
    public static List<string> Describe(JsonElement rule)
    {
        var lines = new List<string>();
        if (rule.ValueKind != JsonValueKind.Object) return lines;
        var required = Names(Member(rule, "required")).ToHashSet(StringComparer.Ordinal);
        static string Kind(JsonElement property)
        {
            var type = Member(property, "type");
            var kind = type.ValueKind == JsonValueKind.String ? type.GetString() ?? ""
                : type.ValueKind == JsonValueKind.Array ? string.Join(" or ", type.EnumerateArray().Select(t => t.GetString())) : "any value";
            if (kind == "array" && Member(Member(property, "items"), "type") is { ValueKind: JsonValueKind.String } items) kind += " of " + items.GetString();
            if (Text(property, "pattern") is { Length: > 0 } pattern) kind += " matching " + pattern;
            if (Member(property, "minimum").ValueKind == JsonValueKind.Number) kind += ", at least " + Member(property, "minimum").GetRawText();
            if (Member(property, "maximum").ValueKind == JsonValueKind.Number) kind += ", at most " + Member(property, "maximum").GetRawText();
            if (Member(property, "minLength").ValueKind == JsonValueKind.Number) kind += ", at least " + Member(property, "minLength").GetRawText() + " characters";
            if (Member(property, "maxLength").ValueKind == JsonValueKind.Number) kind += ", at most " + Member(property, "maxLength").GetRawText() + " characters";
            if (Member(property, "enum") is { ValueKind: JsonValueKind.Array } allowed) kind += ", one of " + string.Join(", ", allowed.EnumerateArray().Select(v => v.GetRawText()));
            return kind;
        }
        var properties = Member(rule, "properties");
        if (properties.ValueKind == JsonValueKind.Object)
            foreach (var property in properties.EnumerateObject().OrderBy(p => p.Name, StringComparer.Ordinal))
                lines.Add($"{property.Name}{(required.Contains(property.Name) ? " (required)" : "")}: {Kind(property.Value)}");
        foreach (var name in required.Where(name => properties.ValueKind != JsonValueKind.Object || !properties.TryGetProperty(name, out _)).Order(StringComparer.Ordinal))
            lines.Add($"{name} (required): any value");
        if (Member(rule, "additionalProperties").ValueKind == JsonValueKind.False) lines.Add("No other attributes allowed");
        return lines;
    }

    public static Schema? ReadSchema(JsonElement schema)
    {
        if (schema.ValueKind != JsonValueKind.Object) return null;
        var rule = Member(schema, "rule");
        return new(Text(schema, "level"), Text(schema, "message"), rule.ValueKind == JsonValueKind.Undefined ? "" : rule.GetRawText(), Describe(rule));
    }

    /// <summary>A collection from its figures response (details=true), which also carries its count and schema.</summary>
    public static Detail ReadDetail(string name, bool edge, JsonElement response)
    {
        var figures = Member(response, "figures");
        var indexes = Member(figures, "indexes");
        return new(name, edge, Whole(response, "count"), Whole(figures, "documentsSize"), Whole(indexes, "count"), Whole(indexes, "size"),
            figures.ValueKind == JsonValueKind.Object ? Flatten(figures) : [], ReadSchema(Member(response, "schema")));
    }

    static string Percent(double? share) => share is { } value ? (value * 100).ToString("0.#", CultureInfo.InvariantCulture) + "%" : "";

    public static InsightReport Report(Reading reading)
    {
        var types = reading.Indexes.GroupBy(i => i.Type).OrderByDescending(g => g.Count()).ThenBy(g => g.Key, StringComparer.Ordinal)
            .Select(g => $"{g.Key} {g.Count():N0}");
        var schemas = reading.Collections.Count(c => c.Schema is not null);
        var facts = ServerFacts.Kept(
            ("Collections", reading.Collections.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Documents", reading.Collections.Sum(c => c.Documents).ToString("N0", CultureInfo.InvariantCulture)),
            ("Documents size", ServerFacts.Bytes(reading.Collections.Sum(c => c.DocumentsSize))),
            ("Index memory", ServerFacts.Bytes(reading.Collections.Sum(c => c.IndexMemory))),
            ("Indexes", reading.Indexes.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Index types", string.Join(", ", types)),
            ("Schema rules", schemas > 0 ? schemas.ToString("N0", CultureInfo.InvariantCulture) : "None"));
        // One bar per collection: its documents and its index memory, as shares of the largest collection.
        var largest = Math.Max(1, reading.Collections.Select(c => c.DocumentsSize + c.IndexMemory).DefaultIfEmpty(0).Max());
        var bars = reading.Collections.OrderByDescending(c => c.DocumentsSize + c.IndexMemory).ThenBy(c => c.Name, StringComparer.Ordinal).Take(24)
            .Select(c => new Figures.BarRow(c.Name,
            [
                new((double)c.DocumentsSize / largest, "teal", $"Documents {ServerFacts.Bytes(c.DocumentsSize)}"),
                new((double)c.IndexMemory / largest, "accent", $"Indexes {ServerFacts.Bytes(c.IndexMemory)}")
            ], ServerFacts.Bytes(c.DocumentsSize + c.IndexMemory), c.Name, $"{c.Name} · {c.Documents:N0} documents · {c.Indexes:N0} indexes")).ToList();
        var indexes = ServerFacts.Table("Collection", "Index", "Type", "Fields", "Unique", "Sparse", "Selectivity", "Memory", "Options");
        foreach (var i in reading.Indexes)
            indexes.Rows.Add(i.Collection, i.Name, i.Type, string.Join(", ", i.Fields), i.Unique ? "Yes" : "No", i.Sparse ? "Yes" : "No",
                Percent(i.Selectivity), i.Memory is { } bytes ? ServerFacts.Bytes(bytes) : "", i.Options);
        var collections = ServerFacts.Table("Collection", "Type", "Documents", "Documents size", "Indexes", "Index memory", "Schema");
        foreach (var c in reading.Collections)
            collections.Rows.Add(c.Name, c.Edge ? "Edges" : "Documents", c.Documents.ToString("N0", CultureInfo.InvariantCulture), ServerFacts.Bytes(c.DocumentsSize),
                c.Indexes.ToString("N0", CultureInfo.InvariantCulture), ServerFacts.Bytes(c.IndexMemory), c.Schema is { } s ? $"Level {s.Level}" : "None");
        var figures = ServerFacts.Table("Collection", "Figure", "Value");
        foreach (var c in reading.Collections)
            foreach (var (figure, value) in c.Figures) figures.Rows.Add(c.Name, figure, value);
        var rules = ServerFacts.Table("Collection", "Level", "Message", "Rule in words", "Rule");
        foreach (var c in reading.Collections.Where(c => c.Schema is not null))
            rules.Rows.Add(c.Name, c.Schema!.Level, c.Schema.Message, string.Join("; ", c.Schema.Summary), c.Schema.Rule.Length > 2000 ? c.Schema.Rule[..2000] + "…" : c.Schema.Rule);
        var caption = reading.Collections.Count == 0 ? "This database has no collections."
            : "Each bar is a collection: documents in teal and index memory in copper, as shares of the largest. Figures come from the storage engine and can lag recent writes.";
        var notes = string.Join(" ", reading.Notes);
        return new InsightReport(facts, bars.Count == 0 ? null : Figures.Bars(bars, 860, 200, 110), caption,
        [
            new("Indexes", (notes.Length > 0 ? notes + " " : "") + "Every index with its fields and options. Selectivity is ArangoDB's estimate of distinct values per entry; 100% means every entry is unique.", indexes),
            new("Collections", "Document counts, sizes and index memory per collection.", collections),
            new("Figures", "Everything /_api/collection/{name}/figures reports, with details.", figures),
            new("Schema rules", schemas == 0 ? "No collection here has a JSON Schema rule."
                : "Levels: none ignores the rule, new checks inserted documents, moderate also checks changes to documents that already pass, strict checks every insert and change. ArangoDB rejects failing writes with the message shown.", rules)
        ]);
    }
}
