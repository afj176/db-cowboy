using System.Globalization;
using System.Text.Json;

namespace DbCowboy;

/// <summary>
/// Search in ArangoDB (README, ArangoDB search): ArangoSearch and search-alias views with the fields and analyzers they
/// index, the database's analyzers with a box to see how one splits text (TOKENS), and vector indexes searched with
/// APPROX_NEAR_COSINE, APPROX_NEAR_L2 or APPROX_NEAR_INNER_PRODUCT. Every query is AQL that only reads, checked by the
/// same server-side parse as the AQL editor.
/// </summary>
internal static class ArangoSearch
{
    public sealed record Field(string Collection, string Path, string Analyzer);
    public sealed record View(string Name, string Type, IReadOnlyList<Field> Fields, IReadOnlyList<string> Collections);
    public sealed record Analyzer(string Name, string Type, string Properties, string Features);
    public sealed record VectorIndex(string Collection, string Name, string Field, string Metric, int Dimensions);

    public sealed class Reading
    {
        public List<View> Views { get; } = [];
        public List<Analyzer> Analyzers { get; } = [];
        public List<VectorIndex> Vectors { get; } = [];
        public string VectorNote { get; set; } = "";
    }

    public static string TargetName(View view) => $"View · {view.Name}";
    public static string TargetName(VectorIndex index) => $"Vectors · {index.Collection}.{index.Field}";
    public static string TargetName(Analyzer analyzer) => $"Analyzer · {analyzer.Name}";

    public const string VectorFlag = "Vector indexes need ArangoDB 3.12.4 or later started with --vector-index; this database has none.";

    static string Text(JsonElement item, string name) =>
        item.ValueKind == JsonValueKind.Object && item.TryGetProperty(name, out var value)
            ? value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : value.ValueKind is JsonValueKind.Null or JsonValueKind.Undefined ? "" : value.GetRawText()
            : "";

    /// <summary>
    /// The fields an ArangoSearch view's links index, each with the analyzer it uses: the field's own analyzers, else the
    /// link's, else identity. Nested fields are written as dotted paths.
    /// </summary>
    public static List<Field> LinkFields(string collection, JsonElement link)
    {
        var fields = new List<Field>();
        static string First(JsonElement holder, string fallback) =>
            holder.ValueKind == JsonValueKind.Object && holder.TryGetProperty("analyzers", out var list) && list.ValueKind == JsonValueKind.Array && list.GetArrayLength() > 0
                ? list.EnumerateArray().Select(a => a.GetString() ?? "").FirstOrDefault(a => a != "identity") ?? list[0].GetString() ?? fallback
                : fallback;
        void Walk(JsonElement holder, string prefix, string inherited)
        {
            var analyzer = First(holder, inherited);
            if (holder.ValueKind != JsonValueKind.Object || !holder.TryGetProperty("fields", out var children) || children.ValueKind != JsonValueKind.Object) return;
            foreach (var child in children.EnumerateObject())
            {
                var path = prefix.Length == 0 ? child.Name : prefix + "." + child.Name;
                var own = First(child.Value, analyzer);
                if (child.Value.ValueKind == JsonValueKind.Object && child.Value.TryGetProperty("fields", out var nested) && nested.ValueKind == JsonValueKind.Object && nested.EnumerateObject().Any())
                    Walk(child.Value, path, own);
                else fields.Add(new(collection, path, own));
            }
        }
        Walk(link, "", "identity");
        return fields;
    }

    /// <summary>The fields of an inverted index (behind a search-alias view), each with its analyzer.</summary>
    public static List<Field> InvertedFields(string collection, JsonElement index)
    {
        var fallback = Text(index, "analyzer") is { Length: > 0 } a ? a : "identity";
        var fields = new List<Field>();
        if (index.TryGetProperty("fields", out var list) && list.ValueKind == JsonValueKind.Array)
            foreach (var field in list.EnumerateArray())
                fields.Add(field.ValueKind == JsonValueKind.String
                    ? new(collection, field.GetString() ?? "", fallback)
                    : new(collection, Text(field, "name"), Text(field, "analyzer") is { Length: > 0 } own ? own : fallback));
        return fields;
    }

    public static Analyzer ReadAnalyzer(JsonElement item) => new(Text(item, "name"), Text(item, "type"), Text(item, "properties"),
        item.TryGetProperty("features", out var features) && features.ValueKind == JsonValueKind.Array ? string.Join(", ", features.EnumerateArray().Select(f => f.GetString())) : "");

    public static VectorIndex? ReadVector(string collection, JsonElement index)
    {
        if (Text(index, "type") != "vector") return null;
        var field = index.TryGetProperty("fields", out var fields) && fields.ValueKind == JsonValueKind.Array && fields.GetArrayLength() > 0 ? fields[0].GetString() ?? "" : "";
        var parameters = index.TryGetProperty("params", out var p) ? p : default;
        return new(collection, Text(index, "name"), field, Text(parameters, "metric"),
            parameters.ValueKind == JsonValueKind.Object && parameters.TryGetProperty("dimension", out var d) && d.TryGetInt32(out var n) ? n : 0);
    }

    /// <summary>An attribute path as AQL: each part in backticks, refused when a part holds a backtick.</summary>
    public static string Access(string variable, string path)
    {
        var parts = path.Split('.');
        if (parts.Any(p => p.Length == 0 || p.Contains('`') || p.Contains('\0'))) throw new ArgumentException($"DB Cowboy can't search the field {path}.");
        return variable + string.Concat(parts.Select(p => ".`" + p + "`"));
    }

    /// <summary>
    /// A view search: every indexed field matched against the words through its analyzer, best BM25 score first. An
    /// ArangoSearch view names the analyzer with ANALYZER(); a search-alias view takes it from its inverted indexes.
    /// </summary>
    public static (string Query, string Parameters) TextQuery(View view, string words, int limit)
    {
        var fields = view.Fields.DistinctBy(f => (f.Path, f.Analyzer)).Take(20).ToList();
        if (fields.Count == 0) throw new ArgumentException($"{view.Name} indexes no fields DB Cowboy can name; search it from the AQL editor.");
        var analyzers = fields.Select(f => f.Analyzer).Distinct().ToList();
        var conditions = fields.Select(f =>
        {
            var a = "@a" + analyzers.IndexOf(f.Analyzer).ToString(CultureInfo.InvariantCulture);
            return view.Type == "arangosearch" ? $"ANALYZER({Access("d", f.Path)} IN TOKENS(@words, {a}), {a})" : $"{Access("d", f.Path)} IN TOKENS(@words, {a})";
        });
        var query = $"FOR d IN @@view SEARCH {string.Join(" OR ", conditions)} LET __score = BM25(d) SORT __score DESC LIMIT @limit RETURN MERGE(d, {{ __score }})";
        var parameters = new Dictionary<string, object> { ["@view"] = view.Name, ["words"] = words, ["limit"] = limit };
        for (int i = 0; i < analyzers.Count; i++) parameters["a" + i.ToString(CultureInfo.InvariantCulture)] = analyzers[i];
        return (query, JsonSerializer.Serialize(parameters));
    }

    /// <summary>The AQL function and order for a vector index's metric; cosine and inner product rank highest first.</summary>
    public static (string Function, bool LowerIsCloser, string Measure) Metric(string metric) => metric switch
    {
        "l2" => ("APPROX_NEAR_L2", true, "L2 distance"),
        "innerProduct" => ("APPROX_NEAR_INNER_PRODUCT", false, "inner product"),
        _ => ("APPROX_NEAR_COSINE", false, "cosine similarity")
    };

    /// <summary>The nearest documents by a vector index, the vector field left out of what comes back.</summary>
    public static (string Query, string Parameters) VectorQuery(VectorIndex index, IReadOnlyList<double> vector, int limit)
    {
        if (index.Dimensions > 0 && vector.Count != index.Dimensions)
            throw new ArgumentException($"{index.Field} holds vectors of {index.Dimensions:N0} numbers; this one has {vector.Count:N0}.");
        var (function, lower, _) = Metric(index.Metric);
        var query = $"FOR d IN @@collection LET __score = {function}({Access("d", index.Field)}, @vector) SORT __score {(lower ? "ASC" : "DESC")} LIMIT @limit " +
            $"RETURN MERGE(UNSET(d, @hidden), {{ __score }})";
        var parameters = new Dictionary<string, object> { ["@collection"] = index.Collection, ["vector"] = vector, ["limit"] = limit, ["hidden"] = index.Field.Split('.')[0] };
        return (query, JsonSerializer.Serialize(parameters));
    }

    /// <summary>A hit from a returned document: its _id, its __score, and its other top-level attributes.</summary>
    public static SearchHits.Hit Hit(JsonElement document)
    {
        var id = Text(document, "_id");
        var score = document.TryGetProperty("__score", out var s) && s.TryGetDouble(out var value) ? value : 0;
        var fields = document.EnumerateObject().Where(p => p.Name is not ("_id" or "_key" or "_rev" or "__score")).Take(6)
            .Select(p => (p.Name, p.Value.ValueKind == JsonValueKind.String ? p.Value.GetString() ?? "" : p.Value.GetRawText()))
            .Select(f => (f.Name, f.Item2.Length > 160 ? f.Item2[..160] + "…" : f.Item2)).ToList();
        return new(id, score, "", fields, id);
    }

    public static InsightReport Report(Reading reading, SearchHits.Search? search, string note, Analyzer? tried = null, IReadOnlyList<string>? tokens = null)
    {
        var custom = reading.Analyzers.Count(a => a.Name.Contains("::", StringComparison.Ordinal));
        var facts = ServerFacts.Kept(
            ("Views", reading.Views.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Analyzers", $"{reading.Analyzers.Count:N0}" + (custom > 0 ? $" ({custom:N0} defined in this database)" : "")),
            ("Vector indexes", reading.VectorNote.Length > 0 && reading.Vectors.Count == 0 ? "" : reading.Vectors.Count.ToString("N0", CultureInfo.InvariantCulture)));
        var views = ServerFacts.Table("View", "Type", "Collections", "Fields and analyzers");
        foreach (var v in reading.Views)
            views.Rows.Add(v.Name, v.Type == "arangosearch" ? "ArangoSearch" : "search-alias", string.Join(", ", v.Collections),
                string.Join(", ", v.Fields.Select(f => $"{f.Collection}.{f.Path} ({f.Analyzer})")));
        var analyzers = ServerFacts.Table("Analyzer", "Type", "Features", "Properties");
        foreach (var a in reading.Analyzers.OrderBy(a => !a.Name.Contains("::", StringComparison.Ordinal)).ThenBy(a => a.Name, StringComparer.Ordinal))
            analyzers.Rows.Add(a.Name, a.Type, a.Features, a.Properties.Length > 200 ? a.Properties[..200] + "…" : a.Properties);
        var vectors = ServerFacts.Table("Collection", "Index", "Field", "Metric", "Dimensions");
        foreach (var v in reading.Vectors) vectors.Rows.Add(v.Collection, v.Name, v.Field, v.Metric, v.Dimensions.ToString("N0", CultureInfo.InvariantCulture));
        var sections = new List<InsightSection>();
        if (tried is not null && tokens is not null)
        {
            var table = ServerFacts.Table("#", "Token");
            for (int i = 0; i < tokens.Count; i++) table.Rows.Add((i + 1).ToString(CultureInfo.InvariantCulture), tokens[i]);
            sections.Add(new("Tokens", $"How {tried.Name} ({tried.Type}) splits the text, from TOKENS(). A search matches documents whose indexed tokens include these.", table));
        }
        sections.Add(new("Views", reading.Views.Count == 0 ? "This database has no ArangoSearch or search-alias views." : "Views with the collections and fields they index.", views));
        sections.Add(new("Vector indexes", reading.Vectors.Count == 0 ? (reading.VectorNote.Length > 0 ? reading.VectorNote : "This database has no vector indexes.") : "Vector indexes with their metric and dimension.", vectors));
        sections.Add(new("Analyzers", "Analyzers available here; those named database::name are this database's own.", analyzers));
        var hint = tokens is not null ? $"{tokens.Count:N0} tokens from {tried!.Name}."
            : reading.Views.Count == 0 && reading.Vectors.Count == 0 ? "This database has no search views or vector indexes. Choose an analyzer to see how it splits text."
            : "Choose a view and enter words, a vector index and a vector like [0.1, 0.2, 0.3], or an analyzer and some text to see its tokens.";
        return SearchHits.Report(facts, search, search is null ? hint : note, sections);
    }
}
