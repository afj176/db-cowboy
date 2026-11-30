using System.Globalization;
using System.Text.Json;

namespace DbCowboy;

/// <summary>
/// The shape a MongoDB collection's documents actually have (README, MongoDB schema): every field path in a random
/// sample with how often it appears, its mix of BSON types, distinct values in the sample, and examples. Documents
/// arrive as canonical Extended JSON, which keeps every BSON type, so the analysis is the same in each edition.
/// </summary>
internal static class MongoSchema
{
    public const int SampleSize = 1000;
    const int MaxPaths = 400, MaxDepth = 6, DistinctCap = 1000;

    public sealed class Field(string path)
    {
        public string Path { get; } = path;
        public int Present { get; set; }
        public Dictionary<string, int> Types { get; } = new(StringComparer.Ordinal);
        public HashSet<string> Distinct { get; } = new(StringComparer.Ordinal);
        public List<string> Examples { get; } = [];
        public bool DistinctCapped { get; set; }
        internal int SeenIn = -1;
        internal readonly HashSet<string> TypesInDocument = new(StringComparer.Ordinal);
    }

    public sealed record Analysis(int Sampled, IReadOnlyList<Field> Fields, bool PathsCapped);

    /// <summary>The fixed colour of each BSON type in the figure, so a type keeps its colour across collections.</summary>
    public static string TypeRole(string type) => type switch
    {
        "string" => Figures.Series(0), "int" or "long" or "double" or "decimal" => Figures.Series(1), "objectId" => Figures.Series(2),
        "date" or "timestamp" => Figures.Series(3), "bool" => Figures.Series(4), "object" => Figures.Series(5), "array" => Figures.Series(6),
        "null" => "muted", _ => Figures.Series(7)
    };

    /// <summary>The BSON type of a canonical Extended JSON value.</summary>
    public static string TypeOf(JsonElement value) => value.ValueKind switch
    {
        JsonValueKind.String => "string",
        JsonValueKind.True or JsonValueKind.False => "bool",
        JsonValueKind.Null => "null",
        JsonValueKind.Array => "array",
        JsonValueKind.Number => "double",
        JsonValueKind.Object => Wrapper(value) switch
        {
            "$oid" => "objectId", "$date" => "date", "$numberInt" => "int", "$numberLong" => "long", "$numberDouble" => "double",
            "$numberDecimal" => "decimal", "$binary" => "binData", "$regularExpression" => "regex", "$timestamp" => "timestamp",
            "$minKey" => "minKey", "$maxKey" => "maxKey", "$code" => "javascript", "$symbol" => "symbol", "$undefined" => "undefined",
            "$dbPointer" => "dbPointer", _ => "object"
        },
        _ => "unknown"
    };

    /// <summary>The single $-key of an Extended JSON type wrapper ($code may carry $scope), or empty.</summary>
    static string Wrapper(JsonElement value)
    {
        using var members = value.EnumerateObject();
        if (!members.MoveNext()) return "";
        var first = members.Current.Name;
        if (!first.StartsWith('$')) return "";
        if (!members.MoveNext()) return first;
        return first == "$code" && members.Current.Name == "$scope" ? "$code" : "";
    }

    /// <summary>A short display of a value for the examples column.</summary>
    public static string Display(JsonElement value, string type)
    {
        string text = type switch
        {
            "string" => value.GetString() ?? "",
            "int" or "long" or "double" or "decimal" when value.ValueKind == JsonValueKind.Object => value.EnumerateObject().First().Value.ToString(),
            "objectId" => value.GetProperty("$oid").GetString() ?? "",
            "date" => DateDisplay(value.GetProperty("$date")),
            "bool" => value.ValueKind == JsonValueKind.True ? "true" : "false",
            "null" => "null",
            "object" => "{…}",
            "array" => $"[{value.GetArrayLength()} items]",
            _ => value.GetRawText()
        };
        return text.Length > 60 ? text[..60] + "…" : text;
    }

    static string DateDisplay(JsonElement date)
    {
        var millis = date.ValueKind == JsonValueKind.Object && date.TryGetProperty("$numberLong", out var number) ? number.GetString() : date.ToString();
        return long.TryParse(millis, NumberStyles.Integer, CultureInfo.InvariantCulture, out var ms) && ms is > -62135596800000 and < 253402300800000
            ? DateTimeOffset.FromUnixTimeMilliseconds(ms).ToString("yyyy-MM-dd HH:mm:ss'Z'", CultureInfo.InvariantCulture) : millis ?? "";
    }

    public static Analysis Analyze(IEnumerable<string> documents)
    {
        var fields = new Dictionary<string, Field>(StringComparer.Ordinal);
        int sampled = 0;
        bool capped = false;
        void Visit(string path, JsonElement value, int document, int depth)
        {
            if (!fields.TryGetValue(path, out var field))
            {
                if (fields.Count >= MaxPaths) { capped = true; return; }
                fields[path] = field = new Field(path);
            }
            var type = TypeOf(value);
            if (field.SeenIn != document) { field.SeenIn = document; field.Present++; field.TypesInDocument.Clear(); }
            if (field.TypesInDocument.Add(type)) field.Types[type] = field.Types.GetValueOrDefault(type) + 1;
            if (type is not ("object" or "array"))
            {
                var shown = Display(value, type);
                if (field.Distinct.Count < DistinctCap) { if (field.Distinct.Add(shown) && field.Examples.Count < 3) field.Examples.Add(shown); }
                else if (!field.Distinct.Contains(shown)) field.DistinctCapped = true;
            }
            if (depth >= MaxDepth) return;
            if (type == "object")
                foreach (var member in value.EnumerateObject()) Visit(path + "." + member.Name, member.Value, document, depth + 1);
            else if (type == "array")
                foreach (var item in value.EnumerateArray())
                    if (TypeOf(item) == "object")
                        foreach (var member in item.EnumerateObject()) Visit(path + "." + member.Name, member.Value, document, depth + 1);
        }
        foreach (var text in documents)
        {
            using var json = JsonDocument.Parse(text, new JsonDocumentOptions { MaxDepth = 256 });
            if (json.RootElement.ValueKind != JsonValueKind.Object) continue;
            foreach (var member in json.RootElement.EnumerateObject()) Visit(member.Name, member.Value, sampled, 1);
            sampled++;
        }
        var ordered = fields.Values.OrderBy(f => f.Path == "_id" ? 0 : 1).ThenBy(f => f.Path, StringComparer.Ordinal).ToList();
        return new Analysis(sampled, ordered, capped);
    }

    static string Share(double share) => share.ToString(share is > 0 and < .01 ? "P1" : "P0", CultureInfo.InvariantCulture);

    /// <summary>The types of a field, most common first, as "string 97% · double 3%".</summary>
    public static string TypeMix(Field field, int sampled) =>
        string.Join(" · ", field.Types.OrderByDescending(t => t.Value).ThenBy(t => t.Key, StringComparer.Ordinal).Select(t => $"{t.Key} {Share((double)t.Value / sampled)}"));

    /// <summary>The filter a click on a field opens: its rarest type when it has several, else that it exists.</summary>
    public static string FilterFor(Field field)
    {
        var name = JsonSerializer.Serialize(field.Path);
        if (field.Types.Count > 1)
        {
            // The rarest type, ignoring null when at least two other types compete.
            var candidates = field.Types.Count(t => t.Key != "null") > 1 ? field.Types.Where(t => t.Key != "null") : field.Types;
            var rare = candidates.OrderBy(t => t.Value).ThenBy(t => t.Key, StringComparer.Ordinal).First().Key;
            return $"{{ {name}: {{ \"$type\": {JsonSerializer.Serialize(rare)} }} }}";
        }
        return $"{{ {name}: {{ \"$exists\": true }} }}";
    }

    public static InsightReport Report(string collection, Analysis analysis, long estimated)
    {
        int n = Math.Max(1, analysis.Sampled);
        var mixed = analysis.Fields.Where(f => f.Types.Keys.Count(t => t != "null") > 1).ToList();
        var facts = ServerFacts.Kept(
            ("Collection", collection),
            ("Documents sampled", estimated > analysis.Sampled ? $"{analysis.Sampled:N0} of about {estimated:N0}" : $"{analysis.Sampled:N0}"),
            ("Field paths", $"{analysis.Fields.Count:N0}" + (analysis.PathsCapped ? " (stopped at the limit)" : "")),
            ("In every document", $"{analysis.Fields.Count(f => f.Present == analysis.Sampled):N0}"),
            ("Mixed types", mixed.Count == 0 ? "None" : string.Join(", ", mixed.Take(4).Select(f => f.Path)) + (mixed.Count > 4 ? $" and {mixed.Count - 4} more" : "")),
            ("Sampled with", "$sample, read only"));
        var rows = analysis.Fields.Take(80).Select(f => new Figures.BarRow(
            new string(' ', 2 * f.Path.Count(c => c == '.')) + f.Path[(f.Path.LastIndexOf('.') + 1)..],
            f.Types.OrderByDescending(t => t.Value).ThenBy(t => t.Key, StringComparer.Ordinal)
                .Select(t => new Figures.Segment((double)t.Value / n, TypeRole(t.Key), $"{f.Path}: {t.Key} in {Share((double)t.Value / n)} of sampled documents")).ToList(),
            Share((double)f.Present / n) + (f.Types.Count > 1 ? $" · {f.Types.Count} types" : ""), f.Path,
            $"{f.Path} · in {Share((double)f.Present / n)} · {TypeMix(f, n)}")).ToList();
        var used = analysis.Fields.SelectMany(f => f.Types.Keys).Distinct().OrderBy(TypeRole, StringComparer.Ordinal).ToList();
        var caption = analysis.Sampled == 0 ? "The collection is empty, so there is nothing to sample."
            : "Bar length is the share of sampled documents that have the field; colours are BSON types. Click a field to filter on it" +
              (mixed.Count > 0 ? " (fields with mixed types filter on their rarest type)." : ".") +
              (analysis.Fields.Count > 80 ? $" The first 80 of {analysis.Fields.Count:N0} paths are drawn; the table lists all." : "");
        var table = ServerFacts.Table("Field", "Present", "Types", "Distinct in sample", "Examples");
        foreach (var f in analysis.Fields)
            table.Rows.Add(f.Path, Share((double)f.Present / n), TypeMix(f, n),
                f.Distinct.Count == 0 ? "" : f.Distinct.Count.ToString("N0", CultureInfo.InvariantCulture) + (f.DistinctCapped ? "+" : ""),
                string.Join(", ", f.Examples));
        var mixedTable = ServerFacts.Table("Field", "Types", "Present");
        foreach (var f in mixed) mixedTable.Rows.Add(f.Path, TypeMix(f, n), Share((double)f.Present / n));
        // A legend of the types present, above the bars.
        var bars = Figures.Bars(rows, 860, 220, 120);
        var marks = bars.Marks.Select(m => m with { Y = m.Y + 24 }).ToList();
        double x = 0;
        foreach (var type in used)
        {
            marks.Add(new("Rect", x, 5, 10, 10, TypeRole(type), Tip: type));
            marks.Add(new("Text", x + 14, 2, 0, 0, "muted", type, Size: 11));
            x += 14 + type.Length * 6.5 + 14;
        }
        return new InsightReport(facts, new Figure(bars.Width, bars.Height + 24, marks), caption,
        [
            new InsightSection("Fields", "Distinct counts and examples come from the sample, not the whole collection.", table),
            new InsightSection("Mixed types", mixed.Count == 0 ? "Every field has one type in the sample (null aside)." : "Fields whose values have more than one type, besides null.", mixedTable)
        ]);
    }
}
