using System.Text.Json;
using MongoDB.Bson;
using MongoDB.Bson.IO;
using MongoDB.Driver;

namespace DbCowboy;

internal sealed partial class MongoWorkspace : IDisposable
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

    /// <summary>
    /// Version, role and replica set from hello and buildInfo; uptime, connections and operation counts from
    /// serverStatus when the account may read it; and this account's running operations from $currentOp.
    /// </summary>
    public async Task<ServerOverview> ServerStatus(CancellationToken token)
    {
        var admin = client.GetDatabase("admin");
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(token);
        limit.CancelAfter(Timeout);
        var hello = await admin.RunCommandAsync<BsonDocument>(new BsonDocument("hello", 1), cancellationToken: limit.Token).ConfigureAwait(false);
        var build = await admin.RunCommandAsync<BsonDocument>(new BsonDocument("buildInfo", 1), cancellationToken: limit.Token).ConfigureAwait(false);
        BsonDocument? status = null;
        try { status = await admin.RunCommandAsync<BsonDocument>(new BsonDocument("serverStatus", 1), cancellationToken: limit.Token).ConfigureAwait(false); }
        catch (MongoCommandException error) when (error.Code == 13) { }
        string Text(BsonDocument? document, params string[] path)
        {
            BsonValue? value = document;
            foreach (var part in path) value = value is BsonDocument inner && inner.TryGetValue(part, out var next) ? next : null;
            return value is null || value.IsBsonNull ? "" : value.IsNumeric ? value.ToDouble().ToString("N0", System.Globalization.CultureInfo.InvariantCulture) : value.ToString() ?? "";
        }
        var role = hello.GetValue("isWritablePrimary", hello.GetValue("ismaster", false)).ToBoolean()
            ? hello.Contains("setName") ? "Primary" : "Standalone"
            : hello.GetValue("secondary", false).ToBoolean() ? "Secondary" : "Other member";
        var opcounters = status?.GetValue("opcounters", null) as BsonDocument;
        var facts = ServerFacts.Kept(
            ("Version", Text(build, "version")),
            ("Role", role),
            ("Replica set", Text(hello, "setName")),
            ("Up for", status is null ? "" : ServerFacts.Uptime(status.GetValue("uptime", 0).ToDouble())),
            ("Connections", status is null ? "" : $"{Text(status, "connections", "current")} open · {Text(status, "connections", "available")} available"),
            ("Operations since start", opcounters is null ? "" : string.Join(" · ",
                new[] { "query", "insert", "update", "delete", "getmore", "command" }.Select(name => $"{name} {Text(opcounters, name)}"))),
            ("Memory in use", status is null ? "" : $"{Text(status, "mem", "resident")} MB"),
            ("Server status", status is null ? "Uptime, connections and counters need the clusterMonitor role." : ""));
        var activity = ServerFacts.Table("Operation", "Type", "Namespace", "Seconds", "Client", "Description");
        string note;
        try
        {
            var pipeline = new[] { new BsonDocument("$currentOp", new BsonDocument { { "allUsers", false }, { "idleConnections", false } }), new BsonDocument("$limit", 100) };
            using var cursor = await admin.AggregateAsync<BsonDocument>(pipeline, cancellationToken: limit.Token).ConfigureAwait(false);
            foreach (var op in await cursor.ToListAsync(limit.Token).ConfigureAwait(false))
                activity.Rows.Add(Text(op, "opid"), Text(op, "op"), Text(op, "ns"), Text(op, "secs_running"), Text(op, "client"),
                    op.TryGetValue("command", out var command) && command is BsonDocument body ? Shorten(body.ToJson()) : Text(op, "desc"));
            note = "Operations this account is running now. Other users' operations need the inprog privilege.";
        }
        catch (MongoCommandException error) { note = $"Running operations are unavailable: {error.ErrorMessage}"; }
        return new ServerOverview(facts, activity, note);
    }

    static string Shorten(string text) => text.Length > 300 ? text[..300] + "…" : text;

    /// <summary>
    /// A random sample of a collection's documents as canonical Extended JSON, for the schema map, and the estimated
    /// document count. $sample reads only; a view is sampled through its own pipeline.
    /// </summary>
    public async Task<(IReadOnlyList<string> Documents, long Estimated)> Sample(string name, int size, CancellationToken token)
    {
        if (!collections.TryGetValue(name, out var source)) throw new ArgumentException("Select an available collection or view.");
        var collection = database.GetCollection<BsonDocument>(name);
        long estimated = 0;
        if (!source.IsView)
            try { estimated = await collection.EstimatedDocumentCountAsync(new EstimatedDocumentCountOptions { MaxTime = Timeout }, token); }
            catch (MongoCommandException) { }
        var pipeline = PipelineDefinition<BsonDocument, BsonDocument>.Create(new BsonDocument("$sample", new BsonDocument("size", size)));
        using var cursor = await collection.AggregateAsync(pipeline, new AggregateOptions { MaxTime = TimeSpan.FromSeconds(30), BatchSize = 200 }, token);
        var settings = new MongoDB.Bson.IO.JsonWriterSettings { OutputMode = MongoDB.Bson.IO.JsonOutputMode.CanonicalExtendedJson };
        var documents = new List<string>();
        long bytes = 0;
        while (await cursor.MoveNextAsync(token))
            foreach (var document in cursor.Current)
            {
                var text = document.ToJson(settings);
                bytes += text.Length;
                documents.Add(text);
                if (bytes > 64L * 1024 * 1024) return (documents, Math.Max(estimated, documents.Count));
            }
        return (documents, Math.Max(estimated, documents.Count));
    }

    /// <summary>
    /// A collection's Atlas Search and Vector Search indexes (README, MongoDB search). A server without search (no
    /// mongot) answers with an error, which becomes the note.
    /// </summary>
    public async Task<MongoSearch.Reading> SearchIndexes(string name, CancellationToken token)
    {
        if (!collections.TryGetValue(name, out var source) || source.IsView) throw new ArgumentException("Select a collection to see its search indexes.");
        var reading = new MongoSearch.Reading { Collection = name };
        try
        {
            var pipeline = PipelineDefinition<BsonDocument, BsonDocument>.Create(new BsonDocument("$listSearchIndexes", new BsonDocument()));
            using var cursor = await database.GetCollection<BsonDocument>(name).AggregateAsync(pipeline, new AggregateOptions { MaxTime = Timeout }, token);
            foreach (var item in (await cursor.ToListAsync(token)).Take(100)) reading.Indexes.Add(MongoSearch.Read(item));
        }
        catch (MongoCommandException error) when (MongoSearch.NotEnabled(error.ErrorMessage ?? error.Message, error.Code))
        {
            reading.Note = MongoSearch.Unavailable;
        }
        reading.Indexes.Sort((a, b) => string.CompareOrdinal(a.Name, b.Name));
        return reading;
    }

    /// <summary>
    /// $search with words, or $vectorSearch with a vector in brackets, on one search index, best first, with each hit's
    /// score from $meta (README, MongoDB search). Only reads.
    /// </summary>
    public async Task<SearchHits.Search> Search(string name, MongoSearch.Index index, string text, int limit, CancellationToken token)
    {
        if (!collections.TryGetValue(name, out var source) || source.IsView) throw new ArgumentException("Select a collection to search.");
        var query = text.Trim();
        if (query.Length == 0) throw new ArgumentException("Enter words to search for, or a vector like [0.1, 0.2].");
        limit = Math.Clamp(limit, 1, 100);
        bool vector = query.StartsWith('[');
        if (vector != (index.Type == "vectorSearch"))
            throw new ArgumentException(vector ? $"{index.Name} is an Atlas Search index; search it with words." : $"{index.Name} is a Vector Search index; search it with a vector like [0.1, 0.2].");
        var stages = new List<BsonDocument> { vector ? MongoSearch.VectorStage(index, SearchHits.ParseVector(query), limit) : MongoSearch.TextStage(index.Name, query) };
        if (!vector) stages.Add(new("$limit", limit));
        stages.Add(new("$addFields", new BsonDocument("__score", new BsonDocument("$meta", vector ? "vectorSearchScore" : "searchScore"))));
        foreach (var path in index.Vectors) stages.Add(new("$unset", path.Path));
        var watch = System.Diagnostics.Stopwatch.StartNew();
        List<BsonDocument> found;
        try
        {
            using var cursor = await database.GetCollection<BsonDocument>(name).AggregateAsync(
                PipelineDefinition<BsonDocument, BsonDocument>.Create(stages), new AggregateOptions { MaxTime = TimeSpan.FromSeconds(15), BatchSize = limit }, token);
            found = await cursor.ToListAsync(token);
        }
        catch (MongoCommandException error) when (MongoSearch.NotEnabled(error.ErrorMessage ?? error.Message, error.Code))
        {
            throw new ArgumentException(MongoSearch.Unavailable);
        }
        catch (MongoCommandException error)
        {
            throw new ArgumentException($"MongoDB couldn't run that search: {error.ErrorMessage ?? error.Message}");
        }
        var relaxed = new JsonWriterSettings { OutputMode = JsonOutputMode.RelaxedExtendedJson };
        var hits = found.Select(document =>
        {
            var score = document.TryGetValue("__score", out var value) && value.IsNumeric ? value.ToDouble() : 0;
            var fields = document.Elements.Where(e => e.Name is not ("_id" or "__score")).Take(6)
                .Select(e => (e.Name, e.Value.IsString ? e.Value.AsString : e.Value.ToJson(relaxed)))
                .Select(f => (f.Name, f.Item2.Length > 160 ? f.Item2[..160] + "…" : f.Item2)).ToList();
            var label = MongoSearch.Label(document);
            return new SearchHits.Hit(label.Length > 60 ? label[..60] + "…" : label, score, "", fields, label);
        }).ToList();
        return new SearchHits.Search(vector ? "Vector" : "Text", $"{name} ({index.Name})", query, vector ? "vectorSearchScore" : "searchScore", false, hits, watch.Elapsed.TotalMilliseconds);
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
