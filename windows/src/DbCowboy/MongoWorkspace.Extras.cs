using MongoDB.Bson;
using MongoDB.Driver;

namespace DbCowboy;

/// <summary>
/// The reads behind the change stream, time series, validation, GridFS and index health views. Each one only reads:
/// a change stream, listCollections, find, $collStats and $indexStats.
/// </summary>
internal sealed partial class MongoWorkspace
{
    MongoDB.Driver.IMongoCollection<BsonDocument> Collection(string name, string message)
    {
        if (!collections.TryGetValue(name, out var source) || source.IsView) throw new ArgumentException(message);
        return database.GetCollection<BsonDocument>(name);
    }

    async Task<BsonDocument?> CatalogEntry(string name, CancellationToken token)
    {
        using var cursor = await database.ListCollectionsAsync(new ListCollectionsOptions { Filter = new BsonDocument("name", name) }, token);
        return (await cursor.ToListAsync(token)).FirstOrDefault();
    }

    /// <summary>Empty when the server can open a change stream (a replica set member or mongos); otherwise why not.</summary>
    public async Task<string> ChangeStreamNote(CancellationToken token)
    {
        var hello = await client.GetDatabase("admin").RunCommandAsync<BsonDocument>(new BsonDocument("hello", 1), cancellationToken: token);
        return hello.Contains("setName") || hello.GetValue("msg", "").ToString() == "isdbgrid" ? "" : MongoChanges.NeedsReplicaSet;
    }

    /// <summary>An open change stream on one collection. Next waits up to a second for events; dispose to stop.</summary>
    public sealed class ChangeWatch(IChangeStreamCursor<BsonDocument> cursor) : IDisposable
    {
        public async Task<IReadOnlyList<MongoChanges.Event>> Next(CancellationToken token)
        {
            if (!await cursor.MoveNextAsync(token)) return [];
            return cursor.Current.Select(MongoChanges.Read).ToList();
        }

        public void Dispose() => cursor.Dispose();
    }

    /// <summary>Opens a change stream on a collection, from now on. A standalone server refuses with a plain message.</summary>
    public async Task<ChangeWatch> Watch(string name, CancellationToken token)
    {
        var collection = Collection(name, "Select a collection to watch.");
        try
        {
            var cursor = await collection.WatchAsync(PipelineDefinition<ChangeStreamDocument<BsonDocument>, BsonDocument>.Create(Array.Empty<BsonDocument>()),
                new ChangeStreamOptions { MaxAwaitTime = TimeSpan.FromSeconds(1), BatchSize = 100 }, token);
            return new ChangeWatch(cursor);
        }
        catch (MongoCommandException error) when (MongoChanges.Standalone(error.Code, error.ErrorMessage ?? error.Message))
        {
            throw new ArgumentException(MongoChanges.NeedsReplicaSet);
        }
    }

    /// <summary>
    /// A collection's time series settings and its newest measurements (at most <see cref="MongoTimeSeries.PointLimit"/>),
    /// with every time series collection in the database. measure picks the numeric field to draw.
    /// </summary>
    public async Task<MongoTimeSeries.Reading> TimeSeries(string name, string measure, CancellationToken token)
    {
        if (!collections.ContainsKey(name)) throw new ArgumentException("Select an available collection.");
        var reading = new MongoTimeSeries.Reading { Collection = name };
        using (var cursor = await database.ListCollectionsAsync(new ListCollectionsOptions { Filter = new BsonDocument("type", "timeseries") }, token))
            foreach (var entry in await cursor.ToListAsync(token))
                if (MongoTimeSeries.Read(entry) is { } settings) reading.All.Add(settings);
        reading.All.Sort((a, b) => string.CompareOrdinal(a.Name, b.Name));
        reading.Current = reading.All.FirstOrDefault(s => s.Name == name);
        if (reading.Current is not { } current) return reading;
        var pipeline = new[]
        {
            new BsonDocument("$sort", new BsonDocument(current.TimeField, -1)),
            new BsonDocument("$limit", MongoTimeSeries.PointLimit)
        };
        using (var cursor = await database.GetCollection<BsonDocument>(name).AggregateAsync(
                   PipelineDefinition<BsonDocument, BsonDocument>.Create(pipeline), new AggregateOptions { MaxTime = TimeSpan.FromSeconds(15), BatchSize = 500 }, token))
            foreach (var document in await cursor.ToListAsync(token))
                if (MongoTimeSeries.ReadPoint(document, current) is { } point) reading.Points.Add(point);
        reading.Points.Reverse();
        reading.Measures.AddRange(MongoTimeSeries.MeasuresOf(reading.Points));
        reading.Measure = reading.Measures.Contains(measure) ? measure : reading.Measures.FirstOrDefault() ?? "";
        return reading;
    }

    /// <summary>A collection's validator, validation level and validation action from listCollections.</summary>
    public async Task<MongoValidation.Reading> ValidationRules(string name, CancellationToken token)
    {
        Collection(name, "Select a collection to see its validation rules.");
        var entry = await CatalogEntry(name, token) ?? throw new ArgumentException("The collection is no longer available. Refresh the collection list.");
        var options = entry.TryGetValue("options", out var o) && o is BsonDocument d ? d : new BsonDocument();
        string Text(string key) => options.TryGetValue(key, out var value) && value.IsString ? value.AsString : "";
        return new(name, options.TryGetValue("validator", out var v) && v is BsonDocument validator ? validator : null, Text("validationLevel"), Text("validationAction"));
    }

    /// <summary>The GridFS buckets among the collections this account can list.</summary>
    public IReadOnlyList<string> GridFsBuckets() => MongoGridFs.Buckets(collections.Keys);

    /// <summary>A bucket's files, newest first, at most <see cref="MongoGridFs.FileLimit"/>.</summary>
    public async Task<IReadOnlyList<MongoGridFs.FileEntry>> GridFsFiles(string bucket, CancellationToken token)
    {
        if (!GridFsBuckets().Contains(bucket)) throw new ArgumentException("Choose a GridFS bucket.");
        using var cursor = await database.GetCollection<BsonDocument>(bucket + ".files").FindAsync(FilterDefinition<BsonDocument>.Empty,
            new FindOptions<BsonDocument> { Sort = new BsonDocument { { "uploadDate", -1 }, { "_id", -1 } }, Limit = MongoGridFs.FileLimit, MaxTime = Timeout }, token);
        return (await cursor.ToListAsync(token)).Select(MongoGridFs.ReadFile).ToList();
    }

    /// <summary>
    /// Reads a file's chunks in order: up to 64 KB for text, the whole file for an image up to 16 MB, 512 bytes of
    /// anything else. A missing chunk ends the preview with a note.
    /// </summary>
    public async Task<MongoGridFs.Preview> GridFsPreview(string bucket, MongoGridFs.FileEntry file, CancellationToken token)
    {
        if (!GridFsBuckets().Contains(bucket)) throw new ArgumentException("Choose a GridFS bucket.");
        using var cursor = await database.GetCollection<BsonDocument>(bucket + ".chunks").FindAsync(new BsonDocument("files_id", file.Id),
            new FindOptions<BsonDocument> { Sort = new BsonDocument("n", 1), MaxTime = TimeSpan.FromSeconds(30), BatchSize = 4 }, token);
        var bytes = new MemoryStream();
        string kind = "", note = "";
        int limit = MongoGridFs.TextBytes, expected = 0;
        bool done = false;
        while (!done && await cursor.MoveNextAsync(token))
            foreach (var chunk in cursor.Current)
            {
                int n = chunk.TryGetValue("n", out var number) && number.IsNumeric ? number.ToInt32() : -1;
                if (n != expected) { note = $"Chunk {expected} is missing, so the preview stops there."; done = true; break; }
                expected++;
                var data = chunk.TryGetValue("data", out var value) && value.IsBsonBinaryData ? value.AsBsonBinaryData.Bytes : [];
                bytes.Write(data, 0, data.Length);
                if (kind.Length == 0)
                {
                    kind = MongoGridFs.Kind(bytes.ToArray(), bytes.Length < file.Length);
                    if (kind is "png" or "jpeg" or "gif" or "webp")
                    {
                        if (file.Length > MongoGridFs.ImageBytes)
                            return new(kind, [], true, $"This image is {ServerFacts.Bytes(file.Length)}; DB Cowboy previews images up to 16 MB.");
                        limit = MongoGridFs.ImageBytes;
                    }
                    else if (kind == "binary") limit = 512;
                }
                if (bytes.Length >= limit) { done = true; break; }
            }
        var read = bytes.ToArray();
        if (kind.Length == 0) kind = "binary";
        bool truncated = read.Length < file.Length;
        if (read.Length > limit) read = read[..limit];
        if (kind == "text" && truncated && MongoGridFs.Utf8(read, true) is null) kind = "binary";
        if (read.Length == 0 && note.Length == 0) note = file.Length == 0 ? "The file is empty." : "The file has no chunks.";
        return new(kind, read, truncated, note);
    }

    /// <summary>
    /// Each index's size ($collStats storageStats) and use since the counters started ($indexStats). Each half that
    /// the account may not read becomes a note saying which privilege it needs.
    /// </summary>
    public async Task<MongoIndexHealth.Reading> IndexHealth(string name, CancellationToken token)
    {
        var collection = Collection(name, "Select a collection to see its index health.");
        var reading = new MongoIndexHealth.Reading { Collection = name };
        using (var cursor = await collection.Indexes.ListAsync(token))
            foreach (var index in await cursor.ToListAsync(token))
                reading.Indexes.Add(new(index.GetValue("name", "").ToString() ?? "", index.TryGetValue("key", out var key) ? MongoText.Json(key) : "", null, null, null));
        var options = new AggregateOptions { MaxTime = Timeout };
        try
        {
            using var cursor = await collection.AggregateAsync(PipelineDefinition<BsonDocument, BsonDocument>.Create(
                [new BsonDocument("$collStats", new BsonDocument("storageStats", new BsonDocument()))]), options, token);
            long total = 0;
            var sizes = new Dictionary<string, long>(StringComparer.Ordinal);
            foreach (var stats in await cursor.ToListAsync(token))
                if (stats.TryGetValue("storageStats", out var storage) && storage is BsonDocument s)
                {
                    if (s.TryGetValue("totalIndexSize", out var t) && t.IsNumeric) total += t.ToInt64();
                    if (s.TryGetValue("indexSizes", out var each) && each is BsonDocument indexSizes)
                        foreach (var element in indexSizes.Where(e => e.Value.IsNumeric)) sizes[element.Name] = sizes.GetValueOrDefault(element.Name) + element.Value.ToInt64();
                }
            reading.TotalSize = total;
            for (int i = 0; i < reading.Indexes.Count; i++)
                if (sizes.TryGetValue(reading.Indexes[i].Name, out var size)) reading.Indexes[i] = reading.Indexes[i] with { Size = size };
        }
        catch (MongoCommandException error) when (error.Code == 13) { reading.SizeNote = MongoIndexHealth.SizeNeedsPrivilege; }
        try
        {
            using var cursor = await collection.AggregateAsync(PipelineDefinition<BsonDocument, BsonDocument>.Create([new BsonDocument("$indexStats", new BsonDocument())]), options, token);
            var uses = new Dictionary<string, (long Ops, DateTime? Since)>(StringComparer.Ordinal);
            foreach (var stats in await cursor.ToListAsync(token))
            {
                var indexName = stats.GetValue("name", "").ToString() ?? "";
                var accesses = stats.TryGetValue("accesses", out var a) && a is BsonDocument d ? d : new BsonDocument();
                long ops = accesses.TryGetValue("ops", out var o) && o.IsNumeric ? o.ToInt64() : 0;
                DateTime? since = accesses.TryGetValue("since", out var at) && at.IsValidDateTime ? at.ToUniversalTime() : null;
                // A sharded collection reports each shard; add the uses and keep the earliest start.
                uses[indexName] = uses.TryGetValue(indexName, out var seen)
                    ? (seen.Ops + ops, seen.Since is { } earlier && (since is null || earlier < since) ? earlier : since) : (ops, since);
            }
            for (int i = 0; i < reading.Indexes.Count; i++)
                reading.Indexes[i] = uses.TryGetValue(reading.Indexes[i].Name, out var use) ? reading.Indexes[i] with { Uses = use.Ops, Since = use.Since } : reading.Indexes[i] with { Uses = 0 };
        }
        catch (MongoCommandException error) when (error.Code == 13) { reading.UsageNote = MongoIndexHealth.UsageNeedsPrivilege; }
        return reading;
    }
}
