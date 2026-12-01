using System.Globalization;
using MongoDB.Bson;

namespace DbCowboy;

/// <summary>
/// Atlas Search and Vector Search in MongoDB (README, MongoDB search): a collection's search and vector indexes from
/// $listSearchIndexes, a $search text query ranked by searchScore, and $vectorSearch from a pasted vector. They need
/// MongoDB Atlas, or MongoDB Community 8.2+ with mongot; without them the view says so.
/// </summary>
internal static class MongoSearch
{
    public sealed record VectorPath(string Path, int Dimensions, string Similarity);
    public sealed record Index(string Name, string Type, string Status, bool Queryable, string Definition, IReadOnlyList<VectorPath> Vectors);

    public sealed class Reading
    {
        public string Collection { get; set; } = "";
        public List<Index> Indexes { get; } = [];
        public string Note { get; set; } = "";
    }

    public const string Unavailable = "Search and vector indexes need MongoDB Atlas, or MongoDB Community 8.2 or later with mongot running beside mongod. This server has neither.";

    /// <summary>Whether an error is the server saying it has no search (no mongot), rather than a failed query.</summary>
    public static bool NotEnabled(string message, int code) =>
        code is 31082 or 6047401 || message.Contains("requires additional configuration", StringComparison.OrdinalIgnoreCase) ||
        message.Contains("SearchNotEnabled", StringComparison.Ordinal) || message.Contains("mongot", StringComparison.OrdinalIgnoreCase);

    /// <summary>One index from a $listSearchIndexes document, with its vector fields when it's a vector index.</summary>
    public static Index Read(BsonDocument item)
    {
        string Text(string name) => item.TryGetValue(name, out var value) && value.IsString ? value.AsString : "";
        var definition = item.TryGetValue("latestDefinition", out var latest) && latest.IsBsonDocument ? latest.AsBsonDocument : new BsonDocument();
        var vectors = new List<VectorPath>();
        if (definition.TryGetValue("fields", out var fields) && fields.IsBsonArray)
            foreach (var field in fields.AsBsonArray.OfType<BsonDocument>())
                if (field.TryGetValue("type", out var type) && type == "vector")
                    vectors.Add(new(field.GetValue("path", "").ToString() ?? "", field.TryGetValue("numDimensions", out var n) && n.IsNumeric ? n.ToInt32() : 0,
                        field.GetValue("similarity", "").ToString() ?? ""));
        var shown = definition.ToJson(new MongoDB.Bson.IO.JsonWriterSettings { OutputMode = MongoDB.Bson.IO.JsonOutputMode.RelaxedExtendedJson });
        return new(Text("name"), Text("type").Length > 0 ? Text("type") : "search", Text("status"),
            item.TryGetValue("queryable", out var queryable) && queryable.IsBoolean && queryable.AsBoolean, shown.Length > 400 ? shown[..400] + "…" : shown, vectors);
    }

    /// <summary>The $search stage for words: every indexed text field, through the index's dynamic or static mapping.</summary>
    public static BsonDocument TextStage(string index, string query) =>
        new("$search", new BsonDocument { { "index", index }, { "text", new BsonDocument { { "query", query }, { "path", new BsonDocument("wildcard", "*") } } } });

    /// <summary>The $vectorSearch stage: the nearest documents by the index's first vector path, ten candidates per result.</summary>
    public static BsonDocument VectorStage(Index index, IReadOnlyList<double> vector, int limit)
    {
        var path = index.Vectors.FirstOrDefault() ?? throw new ArgumentException($"{index.Name} has no vector field; search it with words instead.");
        if (path.Dimensions > 0 && vector.Count != path.Dimensions)
            throw new ArgumentException($"{path.Path} holds vectors of {path.Dimensions:N0} numbers; this one has {vector.Count:N0}.");
        return new("$vectorSearch", new BsonDocument
        {
            { "index", index.Name }, { "path", path.Path }, { "queryVector", new BsonArray(vector) },
            { "numCandidates", Math.Min(10_000, limit * 10) }, { "limit", limit }
        });
    }

    /// <summary>A hit's label: its _id as text.</summary>
    public static string Label(BsonDocument document) => document.TryGetValue("_id", out var id)
        ? id.IsString ? id.AsString : id.ToJson(new MongoDB.Bson.IO.JsonWriterSettings { OutputMode = MongoDB.Bson.IO.JsonOutputMode.RelaxedExtendedJson })
        : "(no _id)";

    public static InsightReport Report(Reading reading, SearchHits.Search? search, string note)
    {
        var facts = ServerFacts.Kept(
            ("Collection", reading.Collection),
            ("Search indexes", reading.Note.Length > 0 ? "" : reading.Indexes.Count(i => i.Type != "vectorSearch").ToString("N0", CultureInfo.InvariantCulture)),
            ("Vector indexes", reading.Note.Length > 0 ? "" : reading.Indexes.Count(i => i.Type == "vectorSearch").ToString("N0", CultureInfo.InvariantCulture)),
            ("Not yet queryable", reading.Indexes.Count(i => !i.Queryable) is var building and > 0 ? building.ToString("N0", CultureInfo.InvariantCulture) : ""));
        var indexes = ServerFacts.Table("Index", "Type", "Status", "Queryable", "Vectors", "Definition");
        foreach (var i in reading.Indexes)
            indexes.Rows.Add(i.Name, i.Type == "vectorSearch" ? "Vector Search" : "Atlas Search", i.Status, i.Queryable ? "Yes" : "No",
                string.Join(", ", i.Vectors.Select(v => $"{v.Path}: {v.Dimensions} dimensions, {v.Similarity}")), i.Definition);
        var hint = reading.Note.Length > 0 ? reading.Note
            : reading.Indexes.Count == 0 ? $"{reading.Collection} has no search or vector indexes."
            : "Choose an index. An Atlas Search index takes words; a Vector Search index takes a vector like [0.1, 0.2, 0.3].";
        return SearchHits.Report(facts, search, search is null ? hint : note,
            [new("Search indexes", reading.Note.Length > 0 ? reading.Note : reading.Indexes.Count == 0 ? $"{reading.Collection} has no search or vector indexes." : "Search and vector indexes from $listSearchIndexes.", indexes)]);
    }
}
