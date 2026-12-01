using MongoDB.Bson;
using MongoDB.Bson.IO;
using MongoDB.Driver;

namespace DbCowboy;

// Reviewed document edits for MongoDB (README, MongoDB). Documents are edited as relaxed Extended JSON; a field the
// user left as it was keeps its exact BSON type. An edit is replaceOne and a delete deleteOne, each filtered on the
// whole original document ({_id, $expr: {$eq: ["$$ROOT", {$literal: original}]}}), so any change made since staging
// matches nothing and is a conflict. A replica set or sharded cluster applies the batch in one transaction; a
// standalone server applies it one change at a time and stops at the first conflict.
internal sealed partial class MongoWorkspace : IDocumentEditor
{
    static readonly JsonWriterSettings Relaxed = new() { OutputMode = JsonOutputMode.RelaxedExtendedJson };
    static readonly JsonWriterSettings RelaxedIndented = new() { OutputMode = JsonOutputMode.RelaxedExtendedJson, Indent = true };
    static readonly JsonWriterSettings Canonical = new() { OutputMode = JsonOutputMode.CanonicalExtendedJson };

    public string EngineName => "MongoDB";
    public string Target => $"{string.Join(",", client.Settings.Servers.Select(s => $"{s.Host}:{s.Port}"))}/{DatabaseName}";
    public string DocumentFormat => "relaxed Extended JSON";

    public static string RelaxedJson(BsonValue value) => value.ToJson(Relaxed);
    static string CanonicalJson(BsonValue value) => value.ToJson(Canonical);

    /// <summary>A document's key as staged changes carry it: its _id as canonical Extended JSON, wrapped in a document.</summary>
    public static string DocumentKey(BsonValue id) => new BsonDocument("_id", id).ToJson(Canonical);

    /// <summary>How the review names a document: its _id as relaxed Extended JSON, shortened.</summary>
    static string Label(BsonValue id)
    {
        var text = id.BsonType switch { BsonType.ObjectId => id.AsObjectId.ToString(), BsonType.String => id.AsString, _ => RelaxedJson(id) };
        return text.Length > 60 ? text[..59] + "…" : text;
    }

    public async Task<DocumentCollectionEdits> InspectDocumentEdits(string name, CancellationToken token)
    {
        if (name.StartsWith("system.", StringComparison.Ordinal))
            return new(name, $"{name} is a system collection, so it is read-only here.");
        using var cursor = await database.ListCollectionsAsync(new ListCollectionsOptions { Filter = new BsonDocument("name", name) }, token).ConfigureAwait(false);
        var entry = (await cursor.ToListAsync(token).ConfigureAwait(false)).FirstOrDefault();
        if (entry is null) return new(name, $"{name} is no longer in this database. Refresh the collections.");
        var type = entry.GetValue("type", "collection").ToString();
        if (type == "view") return new(name, $"{name} is a view. Views are read-only here; edit the collection it reads from.");
        if (type == "timeseries") return new(name, $"{name} is a time series collection, so it is read-only here.");
        if (type != "collection") return new(name, $"{name} is a {type}, not a collection, so it is read-only here.");
        return new(name, "");
    }

    static BsonValue KeyValue(string key) => BsonDocument.Parse(key)["_id"];

    async Task<BsonDocument?> Current(string collection, BsonValue id, CancellationToken token)
    {
        using var cursor = await database.GetCollection<BsonDocument>(collection)
            .FindAsync(new BsonDocument("_id", id), new FindOptions<BsonDocument> { Limit = 2, MaxTime = Timeout }, token).ConfigureAwait(false);
        var found = await cursor.ToListAsync(token).ConfigureAwait(false);
        return found.Count == 1 ? found[0] : null;
    }

    public async Task<DocumentChange> SnapshotDocument(DocumentCollectionEdits collection, DocumentChangeKind kind, string key, CancellationToken token)
    {
        if (!collection.Editable) throw new ArgumentException(collection.ReadOnlyReason);
        var id = KeyValue(key);
        var document = await Current(collection.Collection, id, token).ConfigureAwait(false)
            ?? throw new ArgumentException($"The document {Label(id)} is no longer in {collection.Collection}. Read the collection again.");
        return new DocumentChange(kind, collection, DocumentKey(id), Label(id), CanonicalJson(document), RelaxedJson(document));
    }

    public string NewDocument(DocumentCollectionEdits collection) => "{\n  \n}";

    public DocumentChange CheckDocument(DocumentCollectionEdits collection, DocumentChange? original, string text)
    {
        if (!collection.Editable) throw new ArgumentException(collection.ReadOnlyReason);
        BsonDocument edited;
        try
        {
            using var json = System.Text.Json.JsonDocument.Parse(text);
            if (json.RootElement.ValueKind != System.Text.Json.JsonValueKind.Object) throw new ArgumentException("A document must be one JSON object, in braces.");
            edited = BsonDocument.Parse(text);
        }
        catch (Exception error) when (error is System.Text.Json.JsonException or FormatException or BsonSerializationException)
        {
            throw new ArgumentException($"Enter the document as relaxed Extended JSON: {error.Message}");
        }
        if (edited.Names.FirstOrDefault(name => name.StartsWith('$')) is { } operatorName)
            throw new ArgumentException($"A top-level field can't start with $ ({operatorName}). Write the whole document, not update operators.");
        CheckValues(edited);
        if (original is null)
            return new DocumentChange(DocumentChangeKind.Insert, collection, null,
                edited.TryGetValue("_id", out var newId) ? Label(newId) : "", null, null, CanonicalJson(edited), RelaxedJson(edited));
        var before = BsonDocument.Parse(original.Original!);
        if (!edited.TryGetValue("_id", out var id)) edited.InsertAt(0, before.GetElement("_id"));
        else if (RelaxedJson(id) != RelaxedJson(before["_id"]))
            throw new ArgumentException("The _id can't change. Insert a copy with the new _id and delete this document instead.");
        var kept = (BsonDocument)Preserve(before, edited);
        if (kept.Equals(before)) throw new ArgumentException("No changed values to stage.");
        return original with { Kind = DocumentChangeKind.Edit, Edited = CanonicalJson(kept), EditedShown = RelaxedJson(kept) };
    }

    /// <summary>Refuses server-side JavaScript in a document, as the rest of the workspace does.</summary>
    static void CheckValues(BsonValue value)
    {
        if (value.BsonType is BsonType.JavaScript or BsonType.JavaScriptWithScope)
            throw new ArgumentException("This workspace blocks server-side JavaScript, so a document can't hold code.");
        if (value is BsonDocument document) foreach (var element in document) CheckValues(element.Value);
        else if (value is BsonArray array) foreach (var item in array) CheckValues(item);
    }

    /// <summary>
    /// The edited value with every part the user left as it was (the same relaxed Extended JSON) taken from the original,
    /// so its exact BSON type is kept: relaxed JSON writes Int32, Int64 and whole doubles alike. A changed whole number
    /// keeps the original's numeric type when it fits.
    /// </summary>
    internal static BsonValue Preserve(BsonValue original, BsonValue edited)
    {
        if (RelaxedJson(original) == RelaxedJson(edited)) return original;
        if (original is BsonDocument a && edited is BsonDocument b)
        {
            var merged = new BsonDocument();
            foreach (var element in b) merged.Add(element.Name, a.TryGetValue(element.Name, out var before) ? Preserve(before, element.Value) : element.Value);
            return merged;
        }
        if (original is BsonArray x && edited is BsonArray y)
            return new BsonArray(y.Select((item, index) => index < x.Count ? Preserve(x[index], item) : item));
        if (edited.BsonType is BsonType.Int32 or BsonType.Int64)
        {
            var whole = edited.ToInt64();
            if (original.BsonType == BsonType.Int64) return new BsonInt64(whole);
            if (original.BsonType == BsonType.Double && Math.Abs(whole) < (1L << 53)) return new BsonDouble(whole);
        }
        return edited;
    }

    static BsonDocument Filter(DocumentChange change)
    {
        var original = BsonDocument.Parse(change.Original!);
        return new BsonDocument
        {
            { "_id", original["_id"] },
            { "$expr", new BsonDocument("$eq", new BsonArray { "$$ROOT", new BsonDocument("$literal", original) }) }
        };
    }

    public IReadOnlyList<string> Plan(DocumentChange change)
    {
        var collection = $"db.getCollection({System.Text.Json.JsonSerializer.Serialize(change.Collection.Collection)})";
        return change.Kind switch
        {
            DocumentChangeKind.Insert => [$"{collection}.insertOne(\n  {change.Edited}\n)" +
                (BsonDocument.Parse(change.Edited!).Contains("_id") ? "" : "\nThe driver adds a new ObjectId as _id.")],
            DocumentChangeKind.Edit => [$"{collection}.replaceOne(\n  {Filter(change).ToJson(Canonical)},\n  {change.Edited}\n)\nExpect 1 matched; 0 matched is a conflict."],
            _ => [$"{collection}.deleteOne(\n  {Filter(change).ToJson(Canonical)}\n)\nExpect 1 deleted; 0 deleted is a conflict."]
        };
    }

    public async Task<string?> NonAtomicReason(CancellationToken token)
    {
        var hello = await client.GetDatabase("admin").RunCommandAsync<BsonDocument>(new BsonDocument("hello", 1), cancellationToken: token).ConfigureAwait(false);
        return hello.Contains("setName") || hello.GetValue("msg", "").ToString() == "isdbgrid" ? null
            : "This is a standalone MongoDB server, which can't apply a batch atomically.";
    }

    /// <summary>"Change 3 (Edit · items · Saddle)".</summary>
    static string Name(DocumentChange change, int index) => $"Change {index + 1} ({change.Title})";

    async Task Apply(IClientSessionHandle? session, DocumentChange change, int index, CancellationToken token)
    {
        var collection = database.GetCollection<BsonDocument>(change.Collection.Collection);
        switch (change.Kind)
        {
            case DocumentChangeKind.Insert:
                var document = BsonDocument.Parse(change.Edited!);
                try
                {
                    if (session is null) await collection.InsertOneAsync(document, cancellationToken: token).ConfigureAwait(false);
                    else await collection.InsertOneAsync(session, document, cancellationToken: token).ConfigureAwait(false);
                }
                catch (MongoWriteException error) when (error.WriteError?.Category == ServerErrorCategory.DuplicateKey)
                {
                    throw new Conflict($"{Name(change, index)} conflicted: a document with this _id is already in {change.Collection.Collection}.");
                }
                break;
            case DocumentChangeKind.Edit:
                var replacement = BsonDocument.Parse(change.Edited!);
                var replaced = session is null
                    ? await collection.ReplaceOneAsync(Filter(change), replacement, cancellationToken: token).ConfigureAwait(false)
                    : await collection.ReplaceOneAsync(session, Filter(change), replacement, cancellationToken: token).ConfigureAwait(false);
                if (replaced.MatchedCount != 1)
                    throw new Conflict($"{Name(change, index)} conflicted: the document changed or was deleted since it was staged.");
                break;
            default:
                var deleted = session is null
                    ? await collection.DeleteOneAsync(Filter(change), cancellationToken: token).ConfigureAwait(false)
                    : await collection.DeleteOneAsync(session, Filter(change), cancellationToken: token).ConfigureAwait(false);
                if (deleted.DeletedCount != 1)
                    throw new Conflict($"{Name(change, index)} conflicted: the document changed or was already deleted since it was staged.");
                break;
        }
    }

    sealed class Conflict(string message) : Exception(message);

    /// <summary>The message for an error the server returned while writing, with "This account can't write …" for permissions.</summary>
    string Failure(Exception error, DocumentChange change, int index) => error switch
    {
        Conflict conflict => conflict.Message,
        MongoCommandException { Code: 13 } or MongoWriteException { WriteError.Code: 13 } or MongoBulkWriteException { WriteErrors: [{ Code: 13 }, ..] } =>
            $"This account can't write to {DatabaseName}.{change.Collection.Collection}. {Name(change, index)} was refused.",
        MongoWriteException write => $"{Name(change, index)} failed: {write.WriteError?.Message ?? write.Message}",
        MongoCommandException command => $"{Name(change, index)} failed: {command.ErrorMessage ?? command.Message}",
        _ => $"{Name(change, index)} failed: {error.Message}"
    };

    static bool Retryable(Exception error) => error is MongoException mongo && mongo.HasErrorLabel("TransientTransactionError");

    public async Task ApplyDocumentChanges(IReadOnlyList<DocumentChange> changes, CancellationToken token)
    {
        if (changes.Count == 0) return;
        if (await NonAtomicReason(token).ConfigureAwait(false) is null)
        {
            using var session = await client.StartSessionAsync(cancellationToken: token).ConfigureAwait(false);
            session.StartTransaction();
            int index = 0;
            try
            {
                for (; index < changes.Count; index++) await Apply(session, changes[index], index, token).ConfigureAwait(false);
                await session.CommitTransactionAsync(token).ConfigureAwait(false);
            }
            catch (Exception error) when (error is Conflict or MongoException)
            {
                try { if (session.IsInTransaction) await session.AbortTransactionAsync(CancellationToken.None).ConfigureAwait(false); }
                catch (MongoException) { }
                var what = index < changes.Count ? Failure(error, changes[index], index)
                    : Retryable(error) ? "The commit conflicted with another write." : $"The commit failed: {error.Message}";
                if (index < changes.Count && Retryable(error)) what = $"{Name(changes[index], index)} conflicted with another write in progress.";
                throw new DocumentApplyException($"{what} The transaction was rolled back; nothing was written.");
            }
            catch (OperationCanceledException)
            {
                try { if (session.IsInTransaction) await session.AbortTransactionAsync(CancellationToken.None).ConfigureAwait(false); }
                catch (MongoException) { }
                throw new DocumentApplyException("Apply cancelled; the transaction was rolled back and nothing was written.");
            }
            return;
        }
        for (int index = 0; index < changes.Count; index++)
        {
            try { await Apply(null, changes[index], index, token).ConfigureAwait(false); }
            catch (Exception error) when (error is Conflict or MongoException or OperationCanceledException)
            {
                var what = error is OperationCanceledException ? $"Apply cancelled before {Name(changes[index], index).Replace("Change", "change")} was written." : Failure(error, changes[index], index);
                throw new DocumentApplyException($"{what} {Written(index, changes.Count)}", index);
            }
        }
    }

    /// <summary>What a standalone batch that stopped at change <paramref name="index"/> wrote and didn't.</summary>
    internal static string Written(int index, int count) =>
        (index == 0 ? "Nothing was written" : index == 1 ? "Change 1 was written" : $"Changes 1–{index} were written") +
        (index == count - 1 ? $"; change {index + 1} was not." : $"; changes {index + 1}–{count} were not.");
}
