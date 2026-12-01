using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using DbCowboy;

/// <summary>
/// Reviewed document edits on cowboy_edits (.github/fixtures/arango-edits.js), run when DBCOWBOY_TEST_EDITS=1. The
/// writer's address is the reader's with cowboy_writer / cowboy-arango-writer and database cowboy_edits. A batch is one
/// stream transaction, so a conflict anywhere writes nothing.
/// </summary>
static class ArangoEditChecks
{
    static void Require(bool condition, string detail)
    {
        if (!condition) throw new InvalidOperationException("Document edits: " + detail);
    }

    internal static string Derive(string readerUri, string? user, string? password, string database)
    {
        var uri = new UriBuilder(readerUri) { Path = "/" + database };
        if (user is not null) { uri.UserName = Uri.EscapeDataString(user); uri.Password = Uri.EscapeDataString(password ?? ""); }
        return uri.Uri.AbsoluteUri;
    }

    /// <summary>AQL through the writer, for the reset and for someone else's concurrent change.</summary>
    sealed class Writer(string uri) : IDisposable
    {
        readonly HttpClient http = new();
        readonly Uri root = new UriBuilder(uri) { UserName = "", Password = "", Path = "/_db/cowboy_edits/" }.Uri;
        readonly AuthenticationHeaderValue login = new("Basic", Convert.ToBase64String(Encoding.UTF8.GetBytes(
            Uri.UnescapeDataString(new Uri(uri).UserInfo))));

        public async Task<JsonElement> Aql(string query, CancellationToken token)
        {
            using var request = new HttpRequestMessage(HttpMethod.Post, new Uri(root, "_api/cursor"))
            {
                Content = new StringContent(JsonSerializer.Serialize(new { query }), Encoding.UTF8, "application/json")
            };
            request.Headers.Authorization = login;
            using var response = await http.SendAsync(request, token);
            var text = await response.Content.ReadAsStringAsync(token);
            if (!response.IsSuccessStatusCode) throw new InvalidOperationException($"Document edits: the writer's AQL failed: {text}");
            return JsonDocument.Parse(text).RootElement.GetProperty("result").Clone();
        }

        public void Dispose() => http.Dispose();
    }

    static async Task Reset(Writer writer, CancellationToken token)
    {
        foreach (var collection in new[] { "parcels", "depots", "routes" }) await writer.Aql($"FOR d IN {collection} REMOVE d IN {collection}", token);
        await writer.Aql("""
            FOR d IN [{"_key":"saddle","label":"Saddle","weight":2.5,"tags":["leather","brown"],"dims":{"w":40,"h":30},"active":true,"note":null},
                      {"_key":"lasso","label":"Lasso","weight":0.1,"tags":[],"dims":{"length":12}},{"_key":"spurs","label":"Spurs"}] INSERT d INTO parcels
            """, token);
        await writer.Aql("""FOR d IN [{"_key":"north","city":"Durango"},{"_key":"south","city":"Boise"}] INSERT d INTO depots""", token);
        await writer.Aql("""
            FOR d IN [{"_key":"saddle-north","_from":"parcels/saddle","_to":"depots/north","miles":12},
                      {"_key":"lasso-south","_from":"parcels/lasso","_to":"depots/south","miles":40}] INSERT d INTO routes
            """, token);
    }

    static async Task<DocumentChange> Edit(ArangoWorkspace session, DocumentCollectionEdits collection, string key, Action<JsonObject> change, CancellationToken token)
    {
        var snapshot = await session.SnapshotDocument(collection, DocumentChangeKind.Edit, key, token);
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

    public static async Task<string> RunAll(string readerUri)
    {
        using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(90));
        var token = deadline.Token;
        var writerUri = Derive(readerUri, "cowboy_writer", "cowboy-arango-writer", "cowboy_edits");
        using var writer = new Writer(writerUri);
        await Reset(writer, token);
        var session = new ArangoWorkspace(writerUri);
        Require((await session.Collections(token)).Select(c => c.Name).SequenceEqual(["depots", "parcels", "routes"]), "cowboy_edits is not the fixture's database.");
        Require(await session.NonAtomicReason(token) is null, "ArangoDB batches must be atomic.");

        var parcels = await session.InspectDocumentEdits("parcels", token);
        var routes = await session.InspectDocumentEdits("routes", token);
        var system = await session.InspectDocumentEdits("_graphs", token);
        Require(parcels is { Editable: true, Edge: false } && routes is { Editable: true, Edge: true }, "parcels or routes was read wrongly.");
        Require(!system.Editable && system.ReadOnlyReason.Contains("system collection"), $"A system collection was not refused: {system.ReadOnlyReason}");

        // An edit: the diff (without _rev), the request with its If-Match.
        var edit = await Edit(session, parcels, "saddle", document =>
        {
            document["label"] = "Saddle II";
            document["dims"]!["w"] = 41;
            document.Remove("note");
            document["color"] = "brown";
            document["tags"]!.AsArray().Add("worn");
        }, token);
        var diff = edit.Diff().Select(line => line.ToString()).ToList();
        Require(diff.SequenceEqual(["~ label: \"Saddle\" → \"Saddle II\"", "+ tags[2]: \"worn\"", "~ dims.w: 40 → 41", "− note: null", "+ color: \"brown\""]),
            $"The field diff was wrong: {string.Join(" / ", diff)}");
        var plan = session.Plan(edit).Single();
        Require(plan.StartsWith("PUT /_db/cowboy_edits/_api/document/parcels/saddle\nIf-Match: \"" + edit.Revision + "\"\n") && !plan.Contains("\"_rev\"") &&
            plan.Contains("\"label\":\"Saddle II\""), $"The request was not shown exactly: {plan}");

        // Refusals before staging, edges' _from and _to among them.
        Refused(() => session.CheckDocument(parcels, edit, edit.OriginalShown!.Replace("\"saddle\"", "\"saddle2\"")), "_key can't change", "Changing the _key");
        Refused(() => session.CheckDocument(parcels, null, """{"_id":"parcels/x"}"""), "Leave out _id and _rev", "Inserting with an _id");
        Refused(() => session.CheckDocument(parcels, null, """{"_key":"no spaces"}"""), "_key must be", "An invalid _key");
        Refused(() => session.CheckDocument(parcels, null, """{"_from":"parcels/saddle"}"""), "only edges have _from and _to", "_from on a document");
        Refused(() => session.CheckDocument(routes, null, """{"_to":"depots/north"}"""), "An edge needs _from", "An edge without _from");
        Refused(() => session.CheckDocument(routes, null, """{"_from":"saddle","_to":"depots/north"}"""), "must be a document _id", "A _from without a collection");
        Refused(() => session.CheckDocument(routes, null, """{"_from":"barns/one","_to":"depots/north"}"""), "isn't a collection of cowboy_edits", "A _from into a missing collection");
        Refused(() => session.CheckDocument(parcels, edit, edit.OriginalShown!), "No changed values", "An unchanged document");

        // A batch: an edit, inserts of a document and an edge, an edge's new _to and a delete, in one transaction.
        var boots = session.CheckDocument(parcels, null, """{"_key":"boots","label":"Boots","weight":1.2}""");
        var anonymous = session.CheckDocument(parcels, null, """{"label":"Unnamed"}""");
        var edge = session.CheckDocument(routes, null, """{"_key":"boots-north","_from":"parcels/boots","_to":"depots/north","miles":3}""");
        var moved = await Edit(session, routes, "lasso-south", document => document["_to"] = "depots/north", token);
        var spurs = await session.SnapshotDocument(parcels, DocumentChangeKind.Delete, "spurs", token);
        Require(session.Plan(boots).Single().StartsWith("POST /_db/cowboy_edits/_api/document/parcels\n") &&
            session.Plan(spurs).Single().StartsWith("DELETE /_db/cowboy_edits/_api/document/parcels/spurs\nIf-Match: \"" + spurs.Revision + "\""),
            "The insert or delete request was not shown.");
        Require(moved.Diff().Select(l => l.ToString()).SequenceEqual(["~ _to: \"depots/south\" → \"depots/north\""]), "The edge diff was wrong.");
        await session.ApplyDocumentChanges([edit, boots, anonymous, edge, moved, spurs], token);
        var stored = (await writer.Aql("RETURN [DOCUMENT('parcels/saddle'), DOCUMENT('parcels/boots'), DOCUMENT('routes/lasso-south')._to, DOCUMENT('parcels/spurs'), LENGTH(FOR p IN parcels FILTER p.label == 'Unnamed' RETURN 1), DOCUMENT('routes/boots-north')._from]", token))[0];
        Require(stored[0].GetProperty("label").GetString() == "Saddle II" && !stored[0].TryGetProperty("note", out _) && stored[0].GetProperty("dims").GetProperty("w").GetInt32() == 41 &&
            stored[1].GetProperty("weight").GetDouble() == 1.2 && stored[2].GetString() == "depots/north" && stored[3].ValueKind == JsonValueKind.Null &&
            stored[4].GetInt32() == 1 && stored[5].GetString() == "parcels/boots", $"The batch was written wrongly: {stored}");

        // A conflict: someone else changes a staged document; the stream transaction aborts and writes nothing.
        await Reset(writer, token);
        var first = session.CheckDocument(parcels, null, """{"_key":"first","label":"First"}""");
        var lasso = await Edit(session, parcels, "lasso", document => document["label"] = "Riata", token);
        await writer.Aql("UPDATE 'lasso' WITH {label: 'Rope'} IN parcels", token);
        var conflict = await Fails(() => session.ApplyDocumentChanges([first, lasso], token), "A batch with a conflict");
        Require(conflict.Written == 0 && conflict.Message.StartsWith("Change 2 (Edit · parcels · lasso) conflicted: the document's _rev changed") &&
            conflict.Message.EndsWith("The transaction was aborted; nothing was written."), $"The conflict was unclear: {conflict.Message}");
        Require((await writer.Aql("RETURN DOCUMENT('parcels/first')", token))[0].ValueKind == JsonValueKind.Null, "The aborted transaction wrote its first change.");
        var deleted = await session.SnapshotDocument(parcels, DocumentChangeKind.Delete, "spurs", token);
        await writer.Aql("REMOVE 'spurs' IN parcels", token);
        var gone = await Fails(() => session.ApplyDocumentChanges([deleted], token), "A delete of a deleted document");
        Require(gone.Message.Contains("conflicted: the document was deleted since it was staged"), $"The deleted document was unclear: {gone.Message}");
        var taken = await Fails(() => session.ApplyDocumentChanges([session.CheckDocument(parcels, null, """{"_key":"saddle"}""")], token), "A duplicate _key");
        Require(taken.Message.Contains("a document with this _key is already in parcels"), $"The duplicate _key was unclear: {taken.Message}");

        // The read-only reader is refused.
        await Reset(writer, token);
        var reader = new ArangoWorkspace(Derive(readerUri, null, null, "cowboy_edits"));
        var readerEdit = await Edit(reader, await reader.InspectDocumentEdits("parcels", token), "spurs", document => document["label"] = "Nope", token);
        var refused = await Fails(() => reader.ApplyDocumentChanges([readerEdit], token), "The reader's edit");
        Require(refused.Message.StartsWith("This account can't write to cowboy_edits.") && refused.Written == 0, $"The reader's refusal was unclear: {refused.Message}");
        Require((await writer.Aql("RETURN DOCUMENT('parcels/spurs').label", token))[0].GetString() == "Spurs", "The reader wrote.");
        await Reset(writer, token);
        return "ArangoDB document edits (one stream transaction, reader refused) passed.";
    }
}
