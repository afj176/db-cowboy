using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace DbCowboy;

// Reviewed document edits for ArangoDB (README, ArangoDB). Every change goes through the document API with the
// staged _rev as a precondition: PUT /_api/document/{collection}/{key} with If-Match (replace), POST to insert,
// DELETE with If-Match. A batch runs in one stream transaction (x-arango-trx-id on each request), so a 412 or any
// other error aborts it and nothing is written. System collections stay read-only; an edge's _from and _to stay
// editable, checked as collection/key handles of this database's collections.
internal sealed partial class ArangoWorkspace : IDocumentEditor
{
    static readonly JsonSerializerOptions DocumentJson = new() { Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping };
    HashSet<string> knownCollections = new(StringComparer.Ordinal);

    public string EngineName => "ArangoDB";
    public string Target => Identity;
    public string DocumentFormat => "JSON";

    public async Task<DocumentCollectionEdits> InspectDocumentEdits(string collection, CancellationToken token)
    {
        if (collection.StartsWith('_')) return new(collection, $"{collection} is a system collection, so it is read-only here.");
        knownCollections = (await Collections(token).ConfigureAwait(false)).Select(c => c.Name).ToHashSet(StringComparer.Ordinal);
        var (status, body) = await DocumentRequest(HttpMethod.Get, $"_api/collection/{Uri.EscapeDataString(collection)}", null, null, null, token).ConfigureAwait(false);
        if (status == HttpStatusCode.NotFound) return new(collection, $"{collection} is no longer in this database. Refresh the collections.");
        if (!Success(status)) throw new HttpRequestException(Message(body) ?? DisplayError(status), null, status);
        if (body is { } info && info.TryGetProperty("isSystem", out var system) && system.ValueKind == JsonValueKind.True)
            return new(collection, $"{collection} is a system collection, so it is read-only here.");
        var edge = body is { } found && found.TryGetProperty("type", out var type) && type.TryGetInt32(out var kind) && kind == 3;
        return new(collection, "", edge);
    }

    static bool Success(HttpStatusCode status) => (int)status is >= 200 and < 300;

    static string? Message(JsonElement? body) =>
        body is { ValueKind: JsonValueKind.Object } error && error.TryGetProperty("errorMessage", out var message) && message.GetString() is { Length: > 0 } text ? text : null;

    static int ErrorNumber(JsonElement? body) =>
        body is { ValueKind: JsonValueKind.Object } error && error.TryGetProperty("errorNum", out var number) && number.TryGetInt32(out var value) ? value : 0;

    static string DocumentPath(string collection, string? key = null) =>
        $"_api/document/{Uri.EscapeDataString(collection)}" + (key is null ? "" : "/" + Uri.EscapeDataString(key));

    /// <summary>A document as the editor shows it: the stored document without _rev (the precondition carries it).</summary>
    static string Shown(JsonObject document)
    {
        var copy = (JsonObject)document.DeepClone();
        copy.Remove("_rev");
        return copy.ToJsonString(DocumentJson);
    }

    public async Task<DocumentChange> SnapshotDocument(DocumentCollectionEdits collection, DocumentChangeKind kind, string key, CancellationToken token)
    {
        if (!collection.Editable) throw new ArgumentException(collection.ReadOnlyReason);
        var (status, body) = await DocumentRequest(HttpMethod.Get, DocumentPath(collection.Collection, key), null, null, null, token).ConfigureAwait(false);
        if (status == HttpStatusCode.NotFound) throw new ArgumentException($"The document {collection.Collection}/{key} is gone. Read the collection again.");
        if (!Success(status) || body is not { ValueKind: JsonValueKind.Object } found) throw new HttpRequestException(Message(body) ?? DisplayError(status), null, status);
        var document = (JsonObject)JsonNode.Parse(found.GetRawText())!;
        var revision = document["_rev"]?.GetValue<string>() ?? throw new InvalidDataException("ArangoDB returned a document without a _rev.");
        return new DocumentChange(kind, collection, key, key, document.ToJsonString(DocumentJson), Shown(document), Revision: revision);
    }

    public string NewDocument(DocumentCollectionEdits collection) => collection.Edge
        ? "{\n  \"_from\": \"collection/key\",\n  \"_to\": \"collection/key\"\n}" : "{\n  \n}";

    /// <summary>Whether a _key is one ArangoDB accepts: 1 to 254 bytes of letters, digits and _-:.@()+,=;$!*'%~.</summary>
    internal static bool ValidKey(string key) => key.Length > 0 && Encoding.UTF8.GetByteCount(key) <= 254 &&
        key.All(c => char.IsAsciiLetterOrDigit(c) || "_-:.@()+,=;$!*'%~".Contains(c));

    void CheckEdgeEnd(JsonObject document, string member)
    {
        if (document[member] is not JsonValue value || !value.TryGetValue<string>(out var handle))
            throw new ArgumentException($"An edge needs {member} as a string: the _id of a document, like \"parcels/saddle\".");
        var parts = handle.Split('/');
        if (parts.Length != 2 || parts[0].Length == 0 || !ValidKey(parts[1]))
            throw new ArgumentException($"{member} must be a document _id, collection/key, like \"parcels/saddle\". \"{handle}\" isn't one.");
        if (knownCollections.Count > 0 && !knownCollections.Contains(parts[0]))
            throw new ArgumentException($"{member} points into {parts[0]}, which isn't a collection of {database}.");
    }

    public DocumentChange CheckDocument(DocumentCollectionEdits collection, DocumentChange? original, string text)
    {
        if (!collection.Editable) throw new ArgumentException(collection.ReadOnlyReason);
        JsonObject edited;
        try
        {
            edited = JsonNode.Parse(text, documentOptions: new JsonDocumentOptions { AllowTrailingCommas = false }) as JsonObject
                ?? throw new ArgumentException("A document must be one JSON object, in braces.");
        }
        catch (Exception error) when (error is JsonException or InvalidOperationException)
        {
            throw new ArgumentException($"Enter the document as JSON: {error.Message}");
        }
        if (collection.Edge) { CheckEdgeEnd(edited, "_from"); CheckEdgeEnd(edited, "_to"); }
        else if (edited.ContainsKey("_from") || edited.ContainsKey("_to"))
            throw new ArgumentException($"{collection.Collection} is a document collection; only edges have _from and _to.");
        if (original is null)
        {
            if (edited.ContainsKey("_id") || edited.ContainsKey("_rev"))
                throw new ArgumentException("Leave out _id and _rev: ArangoDB sets them. Give a _key to choose the key, or leave it out for a generated one.");
            string label = "";
            if (edited["_key"] is { } given)
            {
                if (given is not JsonValue keyValue || !keyValue.TryGetValue<string>(out var key) || !ValidKey(key))
                    throw new ArgumentException("_key must be a string of letters, digits and _-:.@()+,=;$!*'%~, at most 254 bytes.");
                label = key;
            }
            var body = edited.ToJsonString(DocumentJson);
            return new DocumentChange(DocumentChangeKind.Insert, collection, null, label, null, null, body, body);
        }
        var before = (JsonObject)JsonNode.Parse(original.Original!)!;
        foreach (var member in new[] { "_key", "_id" })
        {
            if (edited[member] is null && !edited.ContainsKey(member)) continue;
            if (edited[member]?.ToJsonString() != before[member]?.ToJsonString())
                throw new ArgumentException($"{member} can't change. Insert a copy with the new key and delete this document instead.");
        }
        edited.Remove("_rev");
        edited.Remove("_id");
        edited.Remove("_key");
        var shown = new JsonObject { ["_key"] = before["_key"]!.DeepClone(), ["_id"] = before["_id"]!.DeepClone() };
        foreach (var member in edited.ToList()) { edited.Remove(member.Key); shown[member.Key] = member.Value; }
        var editedShown = shown.ToJsonString(DocumentJson);
        if (editedShown == original.OriginalShown) throw new ArgumentException("No changed values to stage.");
        var replacement = (JsonObject)shown.DeepClone();
        replacement.Remove("_id");
        return original with { Kind = DocumentChangeKind.Edit, Edited = replacement.ToJsonString(DocumentJson), EditedShown = editedShown };
    }

    string Url(string path) => new Uri(root, path).PathAndQuery;

    public IReadOnlyList<string> Plan(DocumentChange change) => change.Kind switch
    {
        DocumentChangeKind.Insert => [$"POST {Url(DocumentPath(change.Collection.Collection))}\nx-arango-trx-id: (this batch's stream transaction)\n\n{change.Edited}"],
        DocumentChangeKind.Edit => [$"PUT {Url(DocumentPath(change.Collection.Collection, change.Key))}\nIf-Match: \"{change.Revision}\"\nx-arango-trx-id: (this batch's stream transaction)\n\n{change.Edited}\n\nA different _rev now (HTTP 412) is a conflict."],
        _ => [$"DELETE {Url(DocumentPath(change.Collection.Collection, change.Key))}\nIf-Match: \"{change.Revision}\"\nx-arango-trx-id: (this batch's stream transaction)\n\nA different _rev now (HTTP 412) is a conflict."]
    };

    public Task<string?> NonAtomicReason(CancellationToken token) => Task.FromResult<string?>(null);

    static string Name(DocumentChange change, int index) => $"Change {index + 1} ({change.Title})";

    string Refusal(HttpStatusCode status, JsonElement? body, DocumentChange change, int index)
    {
        var number = ErrorNumber(body);
        return status switch
        {
            HttpStatusCode.PreconditionFailed => $"{Name(change, index)} conflicted: the document's _rev changed since it was staged (HTTP 412).",
            HttpStatusCode.NotFound when number == 1202 => $"{Name(change, index)} conflicted: the document was deleted since it was staged.",
            HttpStatusCode.Conflict when number == 1210 => $"{Name(change, index)} conflicted: a document with this _key is already in {change.Collection.Collection}.",
            HttpStatusCode.Conflict => $"{Name(change, index)} conflicted with another write in progress: {Message(body) ?? "write-write conflict"}.",
            HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden => $"This account can't write to {database}. {Name(change, index)} was refused.",
            _ => $"{Name(change, index)} failed: {Message(body) ?? DisplayError(status)}"
        };
    }

    public async Task ApplyDocumentChanges(IReadOnlyList<DocumentChange> changes, CancellationToken token)
    {
        if (changes.Count == 0) return;
        var write = changes.Select(c => c.Collection.Collection).Distinct(StringComparer.Ordinal).ToArray();
        var (status, begun) = await DocumentRequest(HttpMethod.Post, "_api/transaction/begin",
            JsonSerializer.Serialize(new { collections = new { write } }), null, null, token).ConfigureAwait(false);
        if (!Success(status) || begun is not { } started || !started.TryGetProperty("result", out var result) ||
            !result.TryGetProperty("id", out var identifier) || identifier.GetString() is not { } transaction)
        {
            throw new DocumentApplyException(status is HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden
                ? $"This account can't write to {database}. ArangoDB refused to start the batch's transaction; nothing was written."
                : $"ArangoDB didn't start the batch's transaction: {Message(begun) ?? DisplayError(status)} Nothing was written.");
        }
        async Task Abort()
        {
            using var cleanup = new CancellationTokenSource(TimeSpan.FromSeconds(5));
            try { await DocumentRequest(HttpMethod.Delete, $"_api/transaction/{Uri.EscapeDataString(transaction)}", null, null, null, cleanup.Token).ConfigureAwait(false); }
            catch (Exception error) when (error is HttpRequestException or OperationCanceledException or JsonException or InvalidDataException) { }
        }
        for (int index = 0; index < changes.Count; index++)
        {
            var change = changes[index];
            var (method, path) = change.Kind switch
            {
                DocumentChangeKind.Insert => (HttpMethod.Post, DocumentPath(change.Collection.Collection)),
                DocumentChangeKind.Edit => (HttpMethod.Put, DocumentPath(change.Collection.Collection, change.Key)),
                _ => (HttpMethod.Delete, DocumentPath(change.Collection.Collection, change.Key))
            };
            HttpStatusCode answer;
            JsonElement? body;
            try
            {
                (answer, body) = await DocumentRequest(method, path, change.Kind == DocumentChangeKind.Delete ? null : change.Edited,
                    change.Kind == DocumentChangeKind.Insert ? null : change.Revision, transaction, token).ConfigureAwait(false);
            }
            catch (Exception error) when (error is HttpRequestException or OperationCanceledException or JsonException or InvalidDataException)
            {
                await Abort().ConfigureAwait(false);
                throw new DocumentApplyException((error is OperationCanceledException ? "Apply cancelled" : $"{Name(change, index)} failed: {error.Message}") +
                    "; the transaction was aborted and nothing was written.");
            }
            if (!Success(answer))
            {
                await Abort().ConfigureAwait(false);
                throw new DocumentApplyException($"{Refusal(answer, body, change, index)} The transaction was aborted; nothing was written.");
            }
        }
        var (committed, reply) = await DocumentRequest(HttpMethod.Put, $"_api/transaction/{Uri.EscapeDataString(transaction)}", null, null, null, token).ConfigureAwait(false);
        if (!Success(committed))
        {
            await Abort().ConfigureAwait(false);
            throw new DocumentApplyException($"ArangoDB didn't commit the batch: {Message(reply) ?? DisplayError(committed)} Nothing was written.");
        }
    }

    /// <summary>A document API request: the status and the JSON body, without throwing for an error status.</summary>
    async Task<(HttpStatusCode Status, JsonElement? Body)> DocumentRequest(HttpMethod method, string path, string? body, string? revision,
        string? transaction, CancellationToken token)
    {
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
        timeout.CancelAfter(TimeSpan.FromSeconds(14));
        using var request = new HttpRequestMessage(method, new Uri(root, path));
        request.Headers.Authorization = authorization;
        request.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("application/json"));
        if (revision is not null) request.Headers.TryAddWithoutValidation("If-Match", $"\"{revision}\"");
        if (transaction is not null) request.Headers.TryAddWithoutValidation("x-arango-trx-id", transaction);
        if (body is not null)
        {
            request.Content = new ByteArrayContent(Encoding.UTF8.GetBytes(body));
            request.Content.Headers.ContentType = new MediaTypeHeaderValue("application/json");
        }
        using var response = await client.SendAsync(request, HttpCompletionOption.ResponseContentRead, timeout.Token).ConfigureAwait(false);
        var bytes = await response.Content.ReadAsByteArrayAsync(timeout.Token).ConfigureAwait(false);
        if (bytes.Length > responseLimit) throw new InvalidDataException("The ArangoDB response exceeded the preview limit.");
        JsonElement? parsed = null;
        if (bytes.Length > 0)
            try { using var json = JsonDocument.Parse(bytes); parsed = json.RootElement.Clone(); }
            catch (JsonException) { }
        return (response.StatusCode, parsed);
    }
}
