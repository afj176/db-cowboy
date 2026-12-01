using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace DbCowboy;

// Reviewed document edits for the document engines (README, MongoDB and ArangoDB): the engine-neutral part. A
// workspace's engine says whether a collection may be edited and why not, re-reads a document when a change is staged,
// checks an edited document, states the exact operation each change runs, and applies a batch (in one transaction
// where the server can). Both engines edit documents as JSON text (MongoDB as relaxed Extended JSON), so the field
// diff the review shows is computed here, the same way for both. The window side is MainWindow.DocumentEdits.cs;
// nothing here touches WinUI, so the checks projects compile it as it ships.

internal enum DocumentChangeKind { Insert, Edit, Delete }

/// <summary>What document edits may do in one collection: <see cref="ReadOnlyReason"/> is empty when it is editable.</summary>
internal sealed record DocumentCollectionEdits(string Collection, string ReadOnlyReason, bool Edge = false)
{
    public bool Editable => ReadOnlyReason.Length == 0;
}

/// <summary>One path of a document that a change adds, removes or changes, with the values as JSON text.</summary>
internal sealed record DocumentDiffLine(string Path, DocumentDiffKind Kind, string? Before, string? After)
{
    public override string ToString() => Kind switch
    {
        DocumentDiffKind.Added => $"+ {Path}: {After}",
        DocumentDiffKind.Removed => $"− {Path}: {Before}",
        _ => $"~ {Path}: {Before} → {After}"
    };
}

internal enum DocumentDiffKind { Added, Removed, Changed }

/// <summary>
/// One staged change. <see cref="Original"/> and <see cref="Edited"/> are what the engine compares and writes, exactly
/// (MongoDB: canonical Extended JSON; ArangoDB: JSON); <see cref="OriginalShown"/> and <see cref="EditedShown"/> are
/// the same documents as they are edited and diffed (MongoDB: relaxed Extended JSON). <see cref="Key"/> finds the
/// document again (MongoDB: its _id as canonical Extended JSON; ArangoDB: its _key); <see cref="Label"/> names it.
/// </summary>
internal sealed record DocumentChange(DocumentChangeKind Kind, DocumentCollectionEdits Collection, string? Key, string Label,
    string? Original, string? OriginalShown, string? Edited = null, string? EditedShown = null, string? Revision = null)
{
    /// <summary>The document this change touches, by collection and key, so a document is staged at most once.</summary>
    public string? Identity => Kind == DocumentChangeKind.Insert || Key is null ? null : Collection.Collection + "\u0001" + Key;

    public string Title => $"{Kind} · {Collection.Collection}" + (Label.Length > 0 ? $" · {Label}" : "");
    public string Caption(int number) => $"{number}. {Title}";

    /// <summary>The field-level diff: every path added, removed or changed (an insert adds every field, a delete removes them).</summary>
    public IReadOnlyList<DocumentDiffLine> Diff() => DocumentDiff.Compare(
        Kind == DocumentChangeKind.Insert ? null : OriginalShown, Kind == DocumentChangeKind.Delete ? null : EditedShown);

    public string ReviewDiff(string engine)
    {
        if (Kind == DocumentChangeKind.Delete) return $"{engine} will delete the document shown below.";
        var lines = Diff();
        return lines.Count == 0 ? "No field changes." : string.Join('\n', lines.Select(line => line.ToString()));
    }
}

/// <summary>The staged batch of one workspace: at most 1,000 changes, each document at most once.</summary>
internal sealed class DocumentChangeBatch
{
    public const int Limit = 1000;
    readonly List<DocumentChange> changes = [];
    public IReadOnlyList<DocumentChange> Changes => changes;
    public int Count => changes.Count;

    public bool AlreadyStaged(string? identity) => identity is not null && changes.Any(c => c.Identity == identity);

    /// <summary>Adds the change, or says why it can't be staged.</summary>
    public string? Add(DocumentChange change)
    {
        if (changes.Count >= Limit) return $"A batch holds at most {Limit:N0} changes. Review and apply or discard the staged changes first.";
        if (AlreadyStaged(change.Identity)) return "This document already has a pending edit or deletion. Apply or discard that batch first.";
        changes.Add(change);
        return null;
    }

    public bool Remove(DocumentChange change) => changes.Remove(change);
    public void Clear() => changes.Clear();

    /// <summary>Drops the changes a batch that stopped part way wrote, keeping the rest staged.</summary>
    public void Applied(IEnumerable<DocumentChange> written)
    {
        foreach (var change in written.ToList()) changes.Remove(change);
    }

    /// <summary>"3 pending changes · 1 insert · 1 edit · 1 delete · nothing has been written yet", naming only the kinds staged.</summary>
    public string Summary
    {
        get
        {
            if (changes.Count == 0) return "No pending changes";
            static string Count(int n, string noun) => n == 0 ? "" : $" · {n:N0} {noun}{(n == 1 ? "" : "s")}";
            return $"{changes.Count:N0} pending change{(changes.Count == 1 ? "" : "s")}" +
                Count(changes.Count(c => c.Kind == DocumentChangeKind.Insert), "insert") +
                Count(changes.Count(c => c.Kind == DocumentChangeKind.Edit), "edit") +
                Count(changes.Count(c => c.Kind == DocumentChangeKind.Delete), "delete") + " · nothing has been written yet";
        }
    }
}

/// <summary>
/// A batch that did not apply (whole or in part). <see cref="Written"/> is how many changes, from the start of the
/// batch, are in the database (0 when the batch was atomic); the rest stay staged.
/// </summary>
internal sealed class DocumentApplyException(string message, int written = 0) : InvalidOperationException(message)
{
    public int Written { get; } = written;
}

/// <summary>What a workspace's engine does for document edits. Errors come back as messages the window shows as they are.</summary>
internal interface IDocumentEditor
{
    /// <summary>"MongoDB" or "ArangoDB".</summary>
    string EngineName { get; }
    /// <summary>host:port/database.</summary>
    string Target { get; }
    /// <summary>How documents are written in the editor, for the dialog: "relaxed Extended JSON" or "JSON".</summary>
    string DocumentFormat { get; }
    Task<DocumentCollectionEdits> InspectDocumentEdits(string collection, CancellationToken token);
    /// <summary>The document with this key as it is now, or an error when it is gone.</summary>
    Task<DocumentChange> SnapshotDocument(DocumentCollectionEdits collection, DocumentChangeKind kind, string key, CancellationToken token);
    /// <summary>The text a new document starts from in the editor.</summary>
    string NewDocument(DocumentCollectionEdits collection);
    /// <summary>
    /// Checks the document the user wrote and returns the change to stage (for an edit, <paramref name="original"/> with
    /// the edited document), or throws <see cref="ArgumentException"/> saying why it can't be staged.
    /// </summary>
    DocumentChange CheckDocument(DocumentCollectionEdits collection, DocumentChange? original, string text);
    /// <summary>The operations a change runs, exactly as apply runs them.</summary>
    IReadOnlyList<string> Plan(DocumentChange change);
    /// <summary>Null when a batch applies atomically; otherwise why it can't, for the review to say up front.</summary>
    Task<string?> NonAtomicReason(CancellationToken token);
    /// <summary>
    /// Applies the batch, atomically where the server can; on a conflict or error throws <see cref="DocumentApplyException"/>
    /// saying exactly what was and wasn't written.
    /// </summary>
    Task ApplyDocumentChanges(IReadOnlyList<DocumentChange> changes, CancellationToken token);
}

/// <summary>The field-level diff of two JSON documents and the editor's field-by-field form, shared by both engines.</summary>
internal static class DocumentDiff
{
    static readonly JsonSerializerOptions Compact = new() { Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping };

    /// <summary>Compact JSON text of a value, as the diff shows it.</summary>
    public static string Text(JsonNode? node) => node is null ? "null" : node.ToJsonString(Compact);

    /// <summary>
    /// An Extended JSON wrapper such as {"$oid": …} or {"$date": …}: an object whose keys all start with $. The diff
    /// compares it as one value rather than descending into it.
    /// </summary>
    static bool Wrapper(JsonObject value) => value.Count > 0 && value.All(member => member.Key.StartsWith('$'));

    public static IReadOnlyList<DocumentDiffLine> Compare(string? before, string? after)
    {
        var lines = new List<DocumentDiffLine>();
        var old = before is null ? null : JsonNode.Parse(before);
        var now = after is null ? null : JsonNode.Parse(after);
        if (old is JsonObject oldObject && now is null) foreach (var member in oldObject) lines.Add(new(member.Key, DocumentDiffKind.Removed, Text(member.Value), null));
        else if (old is null && now is JsonObject newObject) foreach (var member in newObject) lines.Add(new(member.Key, DocumentDiffKind.Added, null, Text(member.Value)));
        else Walk("", old, now, lines);
        return lines;
    }

    static string Join(string path, string member) => path.Length == 0 ? member : path + "." + member;

    static void Walk(string path, JsonNode? old, JsonNode? now, List<DocumentDiffLine> lines)
    {
        if (old is JsonObject a && now is JsonObject b && !Wrapper(a) && !Wrapper(b))
        {
            foreach (var member in a)
            {
                if (!b.ContainsKey(member.Key)) lines.Add(new(Join(path, member.Key), DocumentDiffKind.Removed, Text(member.Value), null));
                else Walk(Join(path, member.Key), member.Value, b[member.Key], lines);
            }
            foreach (var member in b.Where(member => !a.ContainsKey(member.Key)))
                lines.Add(new(Join(path, member.Key), DocumentDiffKind.Added, null, Text(member.Value)));
            return;
        }
        if (old is JsonArray x && now is JsonArray y)
        {
            for (int i = 0; i < Math.Max(x.Count, y.Count); i++)
            {
                var item = $"{path}[{i}]";
                if (i >= y.Count) lines.Add(new(item, DocumentDiffKind.Removed, Text(x[i]), null));
                else if (i >= x.Count) lines.Add(new(item, DocumentDiffKind.Added, null, Text(y[i])));
                else Walk(item, x[i], y[i], lines);
            }
            return;
        }
        var before = Text(old);
        var after = Text(now);
        if (before != after) lines.Add(new(path.Length == 0 ? "(document)" : path, DocumentDiffKind.Changed, before, after));
    }

    /// <summary>A document's top-level fields with each value's JSON text, for the field-by-field editor.</summary>
    public static IReadOnlyList<KeyValuePair<string, string>> Fields(string document)
    {
        using var parsed = JsonDocument.Parse(document);
        if (parsed.RootElement.ValueKind != JsonValueKind.Object) throw new ArgumentException("A document must be a JSON object.");
        return parsed.RootElement.EnumerateObject().Select(member => new KeyValuePair<string, string>(member.Name, member.Value.GetRawText())).ToList();
    }

    /// <summary>A document from its fields; each value must be JSON (a string in quotes).</summary>
    public static string Compose(IEnumerable<KeyValuePair<string, string>> fields)
    {
        var text = new StringBuilder("{");
        var names = new HashSet<string>(StringComparer.Ordinal);
        bool first = true;
        foreach (var (name, value) in fields)
        {
            if (name.Length == 0) throw new ArgumentException("Every field needs a name.");
            if (!names.Add(name)) throw new ArgumentException($"The field {name} appears twice.");
            try { using var _ = JsonDocument.Parse(value); }
            catch (JsonException) { throw new ArgumentException($"The value of {name} isn't valid JSON. Put text in double quotes, like \"brown\"."); }
            text.Append(first ? "\n  " : ",\n  ").Append(JsonSerializer.Serialize(name, Compact)).Append(": ").Append(value.Trim());
            first = false;
        }
        return text.Append(first ? "}" : "\n}").ToString();
    }

    /// <summary>JSON text indented two spaces, as the editor shows documents.</summary>
    public static string Indented(string json)
    {
        var node = JsonNode.Parse(json);
        return node is null ? "null" : node.ToJsonString(new JsonSerializerOptions { WriteIndented = true, Encoder = Compact.Encoder });
    }
}
