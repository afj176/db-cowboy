using System.Globalization;
using System.Text;
using System.Text.Json;

namespace DbCowboy;

// Reviewed row edits for the engine workspaces (README, MySQL and MariaDB, SQLite): the engine-neutral part. A
// workspace's engine inspects a table (what may be edited and why not), snapshots a row by its key at staging time,
// plans the exact statements for a staged change, and applies a whole batch in one transaction. The window side is
// MainWindow.EngineChanges.cs. Nothing here touches WinUI, so the checks projects compile it as it ships.

internal enum EngineChangeKind { Insert, Update, Delete }

/// <summary>One column as row edits see it: its type, whether it may be NULL, and whether it can be assigned.</summary>
internal sealed record EngineColumn(string Name, string Type, bool Nullable, bool Generated, bool HasDefault, bool AutoIncrement,
    bool Hex = false)
{
    /// <summary>Whether an insert may leave the column out: the database fills it.</summary>
    public bool Optional => Nullable || HasDefault || AutoIncrement || Generated;
}

/// <summary>
/// What row edits may do to one table. <see cref="ReadOnlyReason"/> is empty for an editable base table;
/// <see cref="KeyReason"/> is empty when it has a key that edits and deletes can use.
/// </summary>
internal sealed record EngineTableEdits(string Table, IReadOnlyList<EngineColumn> Columns, IReadOnlyList<string> Key,
    string ReadOnlyReason, string KeyReason)
{
    public bool Editable => ReadOnlyReason.Length == 0;
    public bool CanInsert => Editable && Columns.Any(c => !c.Generated);
    public bool CanChangeRows => Editable && Key.Count > 0;
    public IEnumerable<EngineColumn> Assignable => Columns.Where(c => !c.Generated);
    public IEnumerable<EngineColumn> GeneratedColumns => Columns.Where(c => c.Generated);
    /// <summary>Why the Insert button is disabled, or "".</summary>
    public string InsertReason => !Editable ? ReadOnlyReason : CanInsert ? "" : $"Every column of {Table} is generated, so there is nothing to insert.";
    /// <summary>Why Edit and Delete are disabled, or "".</summary>
    public string ChangeReason => !Editable ? ReadOnlyReason : KeyReason;
    public EngineColumn? Column(string name) => Columns.FirstOrDefault(c => c.Name == name);
    /// <summary>Whether a table read again at apply time still allows what was staged against this one.</summary>
    public bool SameShape(EngineTableEdits now) => now.Editable && now.Key.SequenceEqual(Key) &&
        Columns.All(c => now.Column(c.Name) is { } same && same.Generated == c.Generated && same.Hex == c.Hex);
}

/// <summary>A statement as it will run, with each parameter's value.</summary>
internal sealed record EngineStatement(string Sql, IReadOnlyList<KeyValuePair<string, object?>> Parameters)
{
    public string Review() => Parameters.Count == 0 ? Sql
        : Sql + "\n" + string.Join('\n', Parameters.Select(p => $"  {p.Key} = {EngineChange.ReviewValue(p.Value)}"));
}

/// <summary>
/// One staged change. <see cref="Values"/> are the strings the user typed (null is SQL NULL); <see cref="Original"/> is
/// the row re-read by its key when the change was staged, in the form the engine compares it in at apply time
/// (MySQL: server text, or bytes for binary columns; SQLite: the typed value). Key columns come first.
/// </summary>
internal sealed record EngineChange(EngineChangeKind Kind, EngineTableEdits Table, IReadOnlyDictionary<string, string?> Values,
    IReadOnlyList<KeyValuePair<string, object?>> Original)
{
    static readonly JsonSerializerOptions ReviewJson = new() { Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping };

    public static string ReviewValue(object? value) => value switch
    {
        null or DBNull => "SQL NULL",
        string text => JsonSerializer.Serialize(text, ReviewJson),
        byte[] bytes => $"X'{Convert.ToHexString(bytes)}'",
        IFormattable number => number.ToString(null, CultureInfo.InvariantCulture),
        _ => value.ToString() ?? ""
    };

    /// <summary>The original value as the edit dialog shows it: text as is, bytes as hexadecimal, NULL as null.</summary>
    public static string? FieldText(object? value) => value switch
    {
        null or DBNull => null,
        string text => text,
        byte[] bytes => Convert.ToHexString(bytes),
        IFormattable number => number.ToString(value is double or float ? "R" : null, CultureInfo.InvariantCulture),
        _ => value.ToString()
    };

    public object? OriginalValue(string column) => Original.FirstOrDefault(p => p.Key == column).Value;

    /// <summary>The row this change touches, by table and key, so a row is staged at most once.</summary>
    public string? Identity => Kind == EngineChangeKind.Insert ? null
        : Table.Table + "\u0001" + string.Join("\u0001", Table.Key.Select(k => ReviewValue(OriginalValue(k))));

    public string Caption(int number) => $"{number}. {Kind} · {Table.Table}";

    public string ReviewValues(string engine) => Kind switch
    {
        EngineChangeKind.Delete => $"{engine} will delete the row shown below.",
        EngineChangeKind.Insert when Values.Count == 0 => "Use database defaults for every column.",
        EngineChangeKind.Insert => string.Join('\n', Values.Select(field => $"{field.Key} = {ReviewValue(field.Value)}")),
        _ => string.Join('\n', Values.Select(field =>
            $"{field.Key} = {ReviewValue(Table.Column(field.Key)?.Hex == true ? OriginalHex(field.Key) : OriginalValue(field.Key))} → {ReviewValue(field.Value)}"))
    };

    string? OriginalHex(string column) => OriginalValue(column) is byte[] bytes ? Convert.ToHexString(bytes) : FieldText(OriginalValue(column));

    public string ReviewOriginal() => string.Join('\n', Original.Select(field => $"{field.Key} = {ReviewValue(field.Value)}"));
}

/// <summary>The staged batch of one workspace: at most 1,000 changes, each row at most once.</summary>
internal sealed class EngineChangeBatch
{
    public const int Limit = 1000;
    readonly List<EngineChange> changes = [];
    public IReadOnlyList<EngineChange> Changes => changes;
    public int Count => changes.Count;

    public bool AlreadyStaged(string? identity) => identity is not null && changes.Any(c => c.Identity == identity);

    /// <summary>Adds the change, or says why it can't be staged.</summary>
    public string? Add(EngineChange change)
    {
        if (changes.Count >= Limit) return $"A batch holds at most {Limit:N0} changes. Review and apply or discard the staged changes first.";
        if (AlreadyStaged(change.Identity)) return "This row already has a pending edit or deletion. Apply or discard that batch first.";
        changes.Add(change);
        return null;
    }

    public bool Remove(EngineChange change) => changes.Remove(change);
    public void Clear() => changes.Clear();

    /// <summary>"3 pending changes · 2 inserts · 1 delete · nothing has been written yet", naming only the kinds staged.</summary>
    public string Summary
    {
        get
        {
            if (changes.Count == 0) return "No pending changes";
            static string Count(int n, string noun) => n == 0 ? "" : $" · {n:N0} {noun}{(n == 1 ? "" : "s")}";
            return $"{changes.Count:N0} pending change{(changes.Count == 1 ? "" : "s")}" +
                Count(changes.Count(c => c.Kind == EngineChangeKind.Insert), "insert") +
                Count(changes.Count(c => c.Kind == EngineChangeKind.Update), "edit") +
                Count(changes.Count(c => c.Kind == EngineChangeKind.Delete), "delete") + " · nothing has been written yet";
        }
    }
}

/// <summary>What a workspace's engine does for row edits. Errors come back as messages the window shows as they are.</summary>
internal interface IEngineEditor
{
    /// <summary>"MySQL", "MariaDB" or "SQLite", for "… will delete the row shown below".</summary>
    string EngineName { get; }
    /// <summary>host:port/database, or the file's path.</summary>
    string Target { get; }
    Task<EngineTableEdits> InspectEdits(string table, CancellationToken token);
    /// <summary>The row with this key as it is now, or an error when no row (or more than one) has it.</summary>
    Task<EngineChange> SnapshotRow(EngineTableEdits table, EngineChangeKind kind, IReadOnlyList<object?> key, CancellationToken token);
    /// <summary>The statements a change runs, exactly as apply runs them.</summary>
    IReadOnlyList<EngineStatement> Plan(EngineChange change);
    /// <summary>Checks a value the user typed before it is staged; returns why it can't be, or null.</summary>
    string? CheckValue(EngineColumn column, string? value);
    /// <summary>Applies the batch in one transaction; on any error nothing is written and the message says what happened.</summary>
    Task ApplyChanges(IReadOnlyList<EngineChange> changes, CancellationToken token);
}

internal static class EngineEdits
{
    /// <summary>Hexadecimal digits, as binary columns are edited (spaces ignored, an optional 0x or X'…').</summary>
    public static bool TryHex(string text, out string hex)
    {
        var s = text.Trim();
        if (s.StartsWith("0x", StringComparison.OrdinalIgnoreCase)) s = s[2..];
        else if (s.Length >= 3 && (s[0] is 'x' or 'X') && s[1] == '\'' && s[^1] == '\'') s = s[2..^1];
        var builder = new StringBuilder();
        foreach (var c in s)
        {
            if (char.IsWhiteSpace(c)) continue;
            if (!char.IsAsciiHexDigit(c)) { hex = ""; return false; }
            builder.Append(char.ToUpperInvariant(c));
        }
        hex = builder.ToString();
        return hex.Length % 2 == 0;
    }

    /// <summary>The message for a statement that changed some other number of rows than one.</summary>
    public static string Mismatch(EngineChange change, long rows) =>
        $"{change.Kind} on {change.Table.Table} {(change.Kind == EngineChangeKind.Insert ? "added" : "matched")} {rows:N0} rows: a row may have changed; the entire batch was rolled back.";
}
