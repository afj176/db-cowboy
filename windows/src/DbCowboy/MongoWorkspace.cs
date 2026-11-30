using System.Text.Json;
using MongoDB.Bson;
using MongoDB.Bson.IO;
using MongoDB.Driver;

namespace DbCowboy;

internal sealed class MongoWorkspace : IDisposable
{
    const int DocumentLimit = 50;
    const int PreviewBytes = 12 * 1024 * 1024;
    static readonly TimeSpan Timeout = TimeSpan.FromSeconds(10);
    static readonly HashSet<string> DisabledOperators = new(StringComparer.Ordinal)
        { "$out", "$merge", "$where", "$function", "$accumulator", "$eval", "$mapReduce" };
    static readonly HashSet<string> ReadStages = new(StringComparer.Ordinal)
        { "$match", "$project", "$set", "$addFields", "$unset", "$sort", "$skip", "$limit", "$group",
          "$count", "$unwind", "$replaceRoot", "$replaceWith", "$sample", "$facet", "$lookup",
          "$unionWith", "$graphLookup", "$bucket", "$bucketAuto", "$sortByCount", "$setWindowFields",
          "$densify", "$fill", "$redact" };

    readonly MongoClient client;
    readonly IMongoDatabase database;
    readonly Dictionary<string, Source> collections = new(StringComparer.Ordinal);
    public sealed record Source(string Name, bool IsView);
    public string DatabaseName => database.DatabaseNamespace.DatabaseName;

    static MongoUrl Parse(string uri)
    {
        if (!uri.StartsWith("mongodb://", StringComparison.OrdinalIgnoreCase) &&
            !uri.StartsWith("mongodb+srv://", StringComparison.OrdinalIgnoreCase))
            throw new ArgumentException("Enter a mongodb:// or mongodb+srv:// connection URI.");
        try { return new MongoUrl(uri); }
        catch (Exception error) when (error is ArgumentException or FormatException or MongoConfigurationException)
        {
            throw new ArgumentException("Check the MongoDB URI and connection options.");
        }
    }

    /// <summary>The address to save, checked by the driver's URI parser, and the password it carried.</summary>
    internal static (string Address, string Password) SplitPassword(string uri)
    {
        uri = uri.Trim();
        return (EngineAddress.WithoutPassword(uri), Parse(uri).Password ?? "");
    }

    public MongoWorkspace(string uri, string databaseName)
    {
        var url = Parse(uri);
        databaseName = databaseName.Trim();
        if (databaseName.Length == 0) databaseName = url.DatabaseName ?? "";
        if (databaseName.Length == 0) throw new ArgumentException("Choose a database or include one in the URI.");
        if (databaseName.Any(c => c is '/' or '\\' or '.' or '"' or ' ' or '\0' or '$'))
            throw new ArgumentException("Enter a valid MongoDB database name.");
        var settings = MongoClientSettings.FromUrl(url);
        settings.ApplicationName = "DB Cowboy";
        settings.ConnectTimeout = Timeout;
        settings.ServerSelectionTimeout = Timeout;
        settings.SocketTimeout = Timeout;
        settings.RetryWrites = false;
        client = new MongoClient(settings);
        database = client.GetDatabase(databaseName);
    }

    public async Task<IReadOnlyList<Source>> RefreshCollections(CancellationToken token)
    {
        using var cursor = await database.ListCollectionNamesAsync(
            new ListCollectionNamesOptions { AuthorizedCollections = true }, token);
        var names = (await cursor.ToListAsync(token)).Distinct(StringComparer.Ordinal).Order(StringComparer.Ordinal).ToArray();
        using var views = await database.ListCollectionNamesAsync(
            new ListCollectionNamesOptions { AuthorizedCollections = true, Filter = new BsonDocument("type", "view") }, token);
        var viewNames = (await views.ToListAsync(token)).ToHashSet(StringComparer.Ordinal);
        var sources = names.Select(name => new Source(name, viewNames.Contains(name))).ToArray();
        collections.Clear();
        foreach (var source in sources) collections.Add(source.Name, source);
        return sources;
    }

    public readonly record struct StagePreview(int Number, bool Output);
    public enum DocumentOrder { Server = 0, Ascending = 1, Descending = -1 }

    public async Task<(IReadOnlyList<BsonDocument> Documents, bool Limited)> Read(
        string name, string query, bool aggregate, CancellationToken token, StagePreview? preview = null,
        DocumentOrder order = DocumentOrder.Server, int offset = 0)
    {
        if (!collections.ContainsKey(name)) throw new ArgumentException("Select an available collection or view.");
        if (offset < 0 || offset > 0 && (aggregate || order == DocumentOrder.Server))
            throw new ArgumentException("Paging requires documents sorted by _id.");
        var collection = database.GetCollection<BsonDocument>(name);
        using var cursor = aggregate
            ? await collection.AggregateAsync(
                PipelineDefinition<BsonDocument, BsonDocument>.Create(ParsePipeline(query, preview).Append(new BsonDocument("$limit", DocumentLimit + 1))),
                new AggregateOptions { MaxTime = Timeout, BatchSize = 16 }, token)
            : await collection.FindAsync(ParseFilter(query),
                new FindOptions<BsonDocument>
                {
                    Limit = DocumentLimit + 1, MaxTime = Timeout, BatchSize = 16, Skip = offset > 0 ? offset : null,
                    Sort = order == DocumentOrder.Server ? null : new BsonDocument("_id", (int)order)
                }, token);
        return await Preview(cursor, DocumentLimit, token);
    }

    public async Task<(IReadOnlyList<BsonDocument> Documents, bool Limited)> Indexes(string name, CancellationToken token)
    {
        if (!collections.TryGetValue(name, out var source) || source.IsView) throw new ArgumentException("Select an available collection to inspect its indexes.");
        using var cursor = await database.GetCollection<BsonDocument>(name).Indexes.ListAsync(token);
        return await Preview(cursor, 64, token);
    }

    public async Task<(IReadOnlyList<BsonDocument> Documents, bool Limited)> Validation(string name, CancellationToken token)
    {
        if (!collections.TryGetValue(name, out var source) || source.IsView) throw new ArgumentException("Select an available collection to inspect its validation.");
        using var cursor = await database.ListCollectionsAsync(new ListCollectionsOptions { Filter = new BsonDocument("name", name) }, token);
        var collection = await cursor.MoveNextAsync(token) ? cursor.Current.SingleOrDefault() : null;
        if (collection is null) throw new ArgumentException("The collection is no longer available. Refresh the collection list.");
        var settings = new BsonDocument();
        if (collection.TryGetValue("options", out var options) && options.IsBsonDocument)
        {
            foreach (var element in options.AsBsonDocument)
            {
                if (element.Name is "validationLevel" or "validationAction" ||
                    (element.Name == "validator" && element.Value.IsBsonDocument && element.Value.AsBsonDocument.ElementCount > 0))
                    settings.Add(element);
            }
        }
        return (settings.ElementCount == 0 ? [] : [settings], false);
    }

    static async Task<(IReadOnlyList<BsonDocument> Documents, bool Limited)> Preview(
        IAsyncCursor<BsonDocument> cursor, int limit, CancellationToken token)
    {
        var documents = new List<BsonDocument>();
        var bytes = 0;
        while (await cursor.MoveNextAsync(token))
        {
            foreach (var document in cursor.Current)
            {
                bytes += document.ToBson().Length;
                if (documents.Count >= limit || (documents.Count > 0 && bytes > PreviewBytes)) return (documents, true);
                documents.Add(document);
            }
        }
        return (documents, false);
    }

    internal static BsonDocument ParseFilter(string text)
    {
        if (string.IsNullOrWhiteSpace(text)) return new();
        using var input = JsonDocument.Parse(text);
        if (input.RootElement.ValueKind != JsonValueKind.Object) throw new ArgumentException("A find filter must be a JSON object.");
        var filter = BsonDocument.Parse(text);
        ValidateOperators(filter);
        return filter;
    }

    internal static IReadOnlyList<BsonDocument> ParsePipeline(string text, StagePreview? preview = null)
    {
        using var input = JsonDocument.Parse(text);
        if (input.RootElement.ValueKind != JsonValueKind.Array) throw new ArgumentException("An aggregation pipeline must be a JSON array.");
        var stages = BsonDocument.Parse("{\"pipeline\":" + text + "}")["pipeline"].AsBsonArray;
        foreach (var stage in stages)
        {
            if (!stage.IsBsonDocument || stage.AsBsonDocument.ElementCount != 1 ||
                !ReadStages.Contains(stage.AsBsonDocument.GetElement(0).Name))
                throw new ArgumentException("Use one supported read-only aggregation stage per pipeline entry. Write stages are disabled.");
            ValidateOperators(stage);
        }
        var count = stages.Count;
        if (preview is { } stagePreview)
        {
            if (stagePreview.Number < 1 || stagePreview.Number > count)
                throw new ArgumentException("Choose a stage number in the current pipeline.");
            count = stagePreview.Output ? stagePreview.Number : stagePreview.Number - 1;
        }
        return stages.Take(count).Select(stage => stage.AsBsonDocument).ToArray();
    }

    static void ValidateOperators(BsonValue value)
    {
        if (value.BsonType is BsonType.JavaScript or BsonType.JavaScriptWithScope)
            throw new ArgumentException("This workspace blocks server-side JavaScript.");
        if (value is BsonDocument document)
        {
            foreach (var element in document)
            {
                if (DisabledOperators.Contains(element.Name))
                    throw new ArgumentException("This workspace blocks write stages and server-side JavaScript.");
                ValidateOperators(element.Value);
            }
        }
        else if (value is BsonArray array)
        {
            foreach (var item in array) ValidateOperators(item);
        }
    }

    public static string ExtendedJson(BsonValue value, bool indent = false) =>
        value.ToJson(new JsonWriterSettings { OutputMode = JsonOutputMode.CanonicalExtendedJson, Indent = indent });

    public void Dispose() => client.Dispose();
}
