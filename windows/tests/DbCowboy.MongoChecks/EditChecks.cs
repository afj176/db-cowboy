using System.Text.Json.Nodes;
using DbCowboy;
using MongoDB.Bson;
using MongoDB.Driver;

/// <summary>
/// Reviewed document edits on cowboy_edits (.github/fixtures/mongo-edits.js), run when DBCOWBOY_TEST_EDITS=1. The
/// writer's address is the reader's with cowboy_writer / cowboy-mongo-writer and database cowboy_edits. On a replica
/// set (Atlas local) a batch is one transaction; on a standalone server it applies one by one and stops at a conflict.
/// </summary>
static class MongoEditChecks
{
    static void Require(bool condition, string detail)
    {
        if (!condition) throw new InvalidOperationException("Document edits: " + detail);
    }

    /// <summary>The reader's URI with another account and database, keeping its options.</summary>
    internal static string Derive(string readerUri, string user, string password, string database)
    {
        var uri = new UriBuilder(readerUri) { Path = "/" + database, UserName = Uri.EscapeDataString(user), Password = Uri.EscapeDataString(password) };
        return uri.Uri.AbsoluteUri;
    }

    const string Saddle = """{"_id":{"$oid":"650000000000000000000001"},"name":"Saddle","price":{"$numberDecimal":"19.99"},"count":{"$numberInt":"3"},"serial":{"$numberLong":"9007199254740993"},"weight":{"$numberDouble":"2.5"},"shipped":{"$date":{"$numberLong":"1709288130125"}},"tags":["leather","brown"],"dims":{"w":{"$numberDouble":"40"},"h":{"$numberDouble":"30"},"unit":"cm"},"tag":{"$binary":{"base64":"AP8Q","subType":"00"}},"active":true,"note":null}""";
    const string Lasso = """{"_id":{"$oid":"650000000000000000000002"},"name":"Lasso","price":{"$numberDecimal":"5.00"},"count":{"$numberInt":"1"},"serial":{"$numberLong":"12"},"weight":{"$numberDouble":"0.1"},"shipped":{"$date":{"$numberLong":"1709366400000"}},"tags":[],"dims":{"length":{"$numberDouble":"12"}},"active":false}""";

    /// <summary>The fixture's documents again, through the writer.</summary>
    static async Task Reset(IMongoDatabase writer, CancellationToken token)
    {
        var items = writer.GetCollection<BsonDocument>("items");
        var notes = writer.GetCollection<BsonDocument>("notes");
        await items.DeleteManyAsync(new BsonDocument(), token);
        await notes.DeleteManyAsync(new BsonDocument(), token);
        await items.InsertManyAsync([BsonDocument.Parse(Saddle), BsonDocument.Parse(Lasso),
            BsonDocument.Parse("""{"_id":"spurs","name":"Spurs","count":{"$numberInt":"2"}}"""),
            BsonDocument.Parse("""{"_id":{"$numberInt":"7"},"name":"Hat","sizes":[{"$numberInt":"6"},{"$numberInt":"7"}]}""")], cancellationToken: token);
        await notes.InsertOneAsync(BsonDocument.Parse("""{"_id":"welcome","body":"Howdy","at":{"$date":"2024-01-01T00:00:00Z"}}"""), cancellationToken: token);
    }

    static async Task<DocumentChange> Edit(MongoWorkspace session, DocumentCollectionEdits collection, BsonValue id, Action<JsonObject> change, CancellationToken token)
    {
        var snapshot = await session.SnapshotDocument(collection, DocumentChangeKind.Edit, MongoWorkspace.DocumentKey(id), token);
        var document = (JsonObject)JsonNode.Parse(snapshot.OriginalShown!)!;
        change(document);
        return session.CheckDocument(collection, snapshot, document.ToJsonString());
    }

    static void Refused(Action action, string expected, string what)
    {
        try { action(); }
        catch (ArgumentException error) when (error.Message.Contains(expected, StringComparison.Ordinal)) { return; }
        catch (ArgumentException error) { throw new InvalidOperationException($"Document edits: {what} was refused with the wrong message: {error.Message}"); }
        throw new InvalidOperationException($"Document edits: {what} was not refused.");
    }

    static async Task<DocumentApplyException> Fails(Func<Task> apply, string what)
    {
        try { await apply(); }
        catch (DocumentApplyException error) { return error; }
        throw new InvalidOperationException($"Document edits: {what} was applied.");
    }

    public static async Task<string> RunAll(string readerUri, bool refusalChecked)
    {
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(90));
        var token = deadline.Token;
        var writerUri = Derive(readerUri, "cowboy_writer", "cowboy-mongo-writer", "cowboy_edits");
        var raw = new MongoClient(writerUri).GetDatabase("cowboy_edits");
        await Reset(raw, token);
        using var session = new MongoWorkspace(writerUri, "cowboy_edits");
        var catalog = await session.RefreshCollections(token);
        Require(catalog.Select(c => c.Name).Order(StringComparer.Ordinal).Take(3).SequenceEqual(["item_names", "items", "notes"]), "cowboy_edits is not the fixture's database.");
        var nonAtomic = await session.NonAtomicReason(token);
        bool atomic = nonAtomic is null;

        // What can be edited, and why not.
        var items = await session.InspectDocumentEdits("items", token);
        var notes = await session.InspectDocumentEdits("notes", token);
        var view = await session.InspectDocumentEdits("item_names", token);
        var system = await session.InspectDocumentEdits("system.views", token);
        Require(items.Editable && notes.Editable, "items or notes was not editable.");
        Require(!view.Editable && view.ReadOnlyReason.Contains("is a view"), $"The view was not refused: {view.ReadOnlyReason}");
        Require(!system.Editable && system.ReadOnlyReason.Contains("system collection"), $"A system collection was not refused: {system.ReadOnlyReason}");

        // An edit: the field diff, BSON types kept for untouched fields, and the exact operation.
        var saddleId = new BsonObjectId(new ObjectId("650000000000000000000001"));
        var edit = await Edit(session, items, saddleId, document =>
        {
            document["name"] = "Saddle II";
            document["count"] = 4;
            document.Remove("note");
            document["color"] = "brown";
            document["dims"]!["w"] = JsonNode.Parse("41.0");
            document["serial"] = 5;
        }, token);
        var diff = edit.Diff().Select(line => line.ToString()).ToList();
        Require(diff.SequenceEqual(["~ name: \"Saddle\" → \"Saddle II\"", "~ count: 3 → 4", "~ serial: 9007199254740993 → 5", "~ dims.w: 40.0 → 41.0",
            "− note: null", "+ color: \"brown\""]), $"The field diff was wrong: {string.Join(" / ", diff)}");
        var replacement = BsonDocument.Parse(edit.Edited!);
        Require(replacement["count"].BsonType == BsonType.Int32 && replacement["serial"].BsonType == BsonType.Int64 &&
            replacement["price"].BsonType == BsonType.Decimal128 && replacement["weight"].BsonType == BsonType.Double &&
            replacement["shipped"].BsonType == BsonType.DateTime && replacement["tag"].BsonType == BsonType.Binary &&
            replacement["dims"]["w"].BsonType == BsonType.Double && replacement["_id"].IsObjectId && replacement.Names.First() == "_id",
            $"The replacement lost a BSON type: {edit.Edited}");
        var plan = session.Plan(edit).Single();
        Require(plan.Contains("db.getCollection(\"items\").replaceOne(") && plan.Contains("\"$expr\" : { \"$eq\" : [\"$$ROOT\", { \"$literal\" : ") &&
            plan.Contains("\"Saddle II\""), $"The replaceOne was not shown exactly: {plan}");

        // Refusals before staging.
        Refused(() => session.CheckDocument(items, edit with { Kind = DocumentChangeKind.Edit }, edit.OriginalShown!.Replace("650000000000000000000001", "650000000000000000000009")),
            "_id can't change", "Changing the _id");
        Refused(() => session.CheckDocument(items, null, """{"$set":{"a":1}}"""), "can't start with $", "An update operator");
        Refused(() => session.CheckDocument(items, null, """{"a":"""), "relaxed Extended JSON", "Broken JSON");
        Refused(() => session.CheckDocument(items, null, "[1]"), "one JSON object", "An array");
        Refused(() => session.CheckDocument(items, edit, edit.OriginalShown!), "No changed values", "An unchanged document");
        Refused(() => session.CheckDocument(view, null, "{}"), "is a view", "Inserting into a view");

        // A batch of an edit, two inserts and a delete.
        var generated = session.CheckDocument(items, null, """{"name":"Boots","price":{"$numberDecimal":"42.50"},"when":{"$date":"2025-05-01T00:00:00Z"}}""");
        var named = session.CheckDocument(items, null, """{"_id":"poncho","name":"Poncho","sizes":[1,2]}""");
        var spurs = await session.SnapshotDocument(items, DocumentChangeKind.Delete, MongoWorkspace.DocumentKey("spurs"), token);
        Require(generated.Diff().Select(l => l.ToString()).SequenceEqual(["+ name: \"Boots\"", "+ price: {\"$numberDecimal\":\"42.50\"}", "+ when: {\"$date\":\"2025-05-01T00:00:00Z\"}"]) &&
            spurs.Diff().Count == 3 && spurs.Diff().All(l => l.Kind == DocumentDiffKind.Removed), "An insert or delete diff was wrong.");
        Require(session.Plan(generated).Single().Contains("The driver adds a new ObjectId as _id.") && session.Plan(spurs).Single().Contains(".deleteOne("),
            "The insert or delete operation was not shown.");
        var batch = new DocumentChangeBatch();
        foreach (var change in new[] { edit, generated, named, spurs }) Require(batch.Add(change) is null, "A change was not staged.");
        Require(batch.Add(await session.SnapshotDocument(items, DocumentChangeKind.Delete, MongoWorkspace.DocumentKey(saddleId), token)) is { } twice &&
            twice.Contains("already has a pending"), "A document was staged twice.");
        Require(batch.Summary == "4 pending changes · 2 inserts · 1 edit · 1 delete · nothing has been written yet", $"The summary was wrong: {batch.Summary}");
        await session.ApplyDocumentChanges(batch.Changes, token);
        var stored = await raw.GetCollection<BsonDocument>("items").Find(new BsonDocument("_id", saddleId)).SingleAsync(token);
        Require(stored["name"] == "Saddle II" && stored["count"].BsonType == BsonType.Int32 && stored["serial"] == new BsonInt64(5) &&
            !stored.Contains("note") && stored["color"] == "brown" && stored["price"].BsonType == BsonType.Decimal128 && stored["tag"].IsBsonBinaryData,
            $"The edit was written wrongly: {stored}");
        Require(await raw.GetCollection<BsonDocument>("items").CountDocumentsAsync(new BsonDocument("name", "Boots"), cancellationToken: token) == 1 &&
            (await raw.GetCollection<BsonDocument>("items").Find(new BsonDocument("name", "Boots")).SingleAsync(token))["_id"].IsObjectId &&
            await raw.GetCollection<BsonDocument>("items").CountDocumentsAsync(new BsonDocument("_id", "poncho"), cancellationToken: token) == 1 &&
            await raw.GetCollection<BsonDocument>("items").CountDocumentsAsync(new BsonDocument("_id", "spurs"), cancellationToken: token) == 0,
            "The inserts or the delete were not written.");

        // A conflict: someone else changes a staged document. Atomic: nothing is written; standalone: the changes
        // before it are written, it and the rest are not.
        await Reset(raw, token);
        var first = session.CheckDocument(items, null, """{"_id":"first","name":"First"}""");
        var hat = await Edit(session, items, 7, document => document["name"] = "Stetson", token);
        var welcome = await session.SnapshotDocument(notes, DocumentChangeKind.Delete, MongoWorkspace.DocumentKey("welcome"), token);
        await raw.GetCollection<BsonDocument>("items").UpdateOneAsync(new BsonDocument("_id", 7), new BsonDocument("$set", new BsonDocument("name", "Bowler")), cancellationToken: token);
        var conflict = await Fails(() => session.ApplyDocumentChanges([first, hat, welcome], token), "A batch with a conflict");
        long firstCount = await raw.GetCollection<BsonDocument>("items").CountDocumentsAsync(new BsonDocument("_id", "first"), cancellationToken: token);
        long welcomeCount = await raw.GetCollection<BsonDocument>("notes").CountDocumentsAsync(new BsonDocument("_id", "welcome"), cancellationToken: token);
        if (atomic)
            Require(conflict.Written == 0 && conflict.Message.StartsWith("Change 2 (Edit · items · 7) conflicted") && conflict.Message.Contains("rolled back; nothing was written") &&
                firstCount == 0 && welcomeCount == 1, $"The transaction did not roll back: {conflict.Message}");
        else
            Require(conflict.Written == 1 && conflict.Message.StartsWith("Change 2 (Edit · items · 7) conflicted") &&
                conflict.Message.EndsWith("Change 1 was written; changes 2–3 were not.") && firstCount == 1 && welcomeCount == 1,
                $"The standalone batch did not stop at the conflict: {conflict.Message}");

        // A delete conflicts when the document gained a field; an insert when its _id is taken.
        await Reset(raw, token);
        welcome = await session.SnapshotDocument(notes, DocumentChangeKind.Delete, MongoWorkspace.DocumentKey("welcome"), token);
        await raw.GetCollection<BsonDocument>("notes").UpdateOneAsync(new BsonDocument("_id", "welcome"), new BsonDocument("$set", new BsonDocument("seen", true)), cancellationToken: token);
        var gone = await Fails(() => session.ApplyDocumentChanges([welcome], token), "A delete of a changed document");
        Require(gone.Message.Contains("changed or was already deleted"), $"The delete conflict was unclear: {gone.Message}");
        var taken = await Fails(() => session.ApplyDocumentChanges([session.CheckDocument(items, null, """{"_id":"spurs","name":"Again"}""")], token), "A duplicate _id");
        Require(taken.Message.Contains("a document with this _id is already in items"), $"The duplicate _id was unclear: {taken.Message}");

        // The read-only reader is refused (Atlas local runs without access control, so only the standalone server checks it).
        if (refusalChecked)
        {
            await Reset(raw, token);
            using var reader = new MongoWorkspace(readerUri, "cowboy_edits");
            await reader.RefreshCollections(token);
            var readerEdit = await Edit(reader, await reader.InspectDocumentEdits("items", token), 7, document => document["name"] = "Nope", token);
            var refused = await Fails(() => reader.ApplyDocumentChanges([readerEdit], token), "The reader's edit");
            Require(refused.Message.StartsWith("This account can't write to cowboy_edits.items.") && refused.Written == 0, $"The reader's refusal was unclear: {refused.Message}");
            Require((await raw.GetCollection<BsonDocument>("items").Find(new BsonDocument("_id", 7)).SingleAsync(token))["name"] == "Hat", "The reader wrote.");
        }
        await Reset(raw, token);
        return $"MongoDB document edits ({(atomic ? "one transaction" : "standalone, one by one")}{(refusalChecked ? ", reader refused" : "")}) passed.";
    }
}
