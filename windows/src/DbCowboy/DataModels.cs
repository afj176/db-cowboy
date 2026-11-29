using System.Data;
using System.Globalization;
using System.Text;
using System.Text.Json;

namespace DbCowboy;

internal sealed record CellInspection(string? Raw, string? FormattedJson)
{
    const int JsonPreviewBytes = 1024 * 1024;
    static readonly JsonSerializerOptions PreviewOptions = new() { WriteIndented = true };

    public static CellInspection From(object value)
    {
        if (value == DBNull.Value) return new(null, null);
        string raw = Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
        if (raw.Length <= JsonPreviewBytes && Encoding.UTF8.GetByteCount(raw) <= JsonPreviewBytes)
        {
            try
            {
                using var document = JsonDocument.Parse(raw);
                return new(raw, JsonSerializer.Serialize(document.RootElement, PreviewOptions));
            }
            catch (JsonException) { }
        }
        return new(raw, null);
    }
}

public sealed record ColumnInfo(string Name, string Type, bool Nullable, bool Generated, string? Default,
    bool InsertAllowed, bool UpdateAllowed, bool Readable, bool VectorStorage)
{
    public bool CanAssign(ChangeKind kind, IReadOnlyCollection<string> keys) => !Generated && (kind switch
    {
        ChangeKind.Insert => InsertAllowed,
        ChangeKind.Update => UpdateAllowed && !keys.Contains(Name),
        _ => false
    });
}
public readonly record struct RowEditAccess(bool Insert, bool Update, bool Delete)
{
    public bool Allows(ChangeKind kind) => kind switch
    {
        ChangeKind.Insert => Insert,
        ChangeKind.Update => Update,
        ChangeKind.Delete => Delete,
        _ => false
    };
}
public sealed record ForeignKeyInfo(string Name, string SourceSchema, string SourceTable, string[] SourceColumns, string TargetSchema, string TargetTable, string[] TargetColumns);
public sealed record RelationshipLink(ForeignKeyInfo Key, Relation Source, Relation Target);
public sealed record RelationshipGraph(IReadOnlyList<RelationshipLink> Links, bool Limited);
public sealed record ReferenceDraft(string Constraint, string Target, string? Sql);
public sealed record ReferenceDraftPage(IReadOnlyList<ReferenceDraft> Choices, bool Limited);
public enum ChangeKind { Insert, Update, Delete }
public sealed record PendingChange(ChangeKind Kind, Relation Relation, Dictionary<string, string?> Values, Dictionary<string, string?> Original)
{
    static readonly JsonSerializerOptions ReviewJson = new() { Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping };

    static string ReviewValue(string? value) => value is null ? "SQL NULL" : JsonSerializer.Serialize(value, ReviewJson);

    public string ReviewValues() => Kind switch
    {
        ChangeKind.Delete => "PostgreSQL will delete the row shown below.",
        ChangeKind.Insert when Values.Count == 0 => "Use database defaults for every column.",
        ChangeKind.Insert => string.Join('\n', Values.Select(field => $"{field.Key} = {ReviewValue(field.Value)}")),
        _ => string.Join('\n', Values.Select(field =>
            $"{field.Key} = {(Original.TryGetValue(field.Key, out var prior) ? ReviewValue(prior) : "Unavailable")} → {ReviewValue(field.Value)}"))
    };

    public string ReviewOriginal() => string.Join('\n', Original.Select(field => $"{field.Key} = {ReviewValue(field.Value)}"));

    public static Dictionary<string, string?> Snapshot(DataRow row) => row.Table.Columns.Cast<DataColumn>().ToDictionary(c => c.ColumnName, c => row[c] == DBNull.Value ? null : Convert.ToString(row[c], CultureInfo.InvariantCulture));
}
public sealed record PlanNode(string Label, string? Relation, double? Cost, long? Rows, IReadOnlyList<PlanNode> Children, string Detail);
public sealed record PostgresPlan(string Raw, IReadOnlyList<PlanNode> Roots);

public static class QueryPlans
{
    const int MaxBytes = 8 * 1024 * 1024;
    const int MaxNodes = 5_000;
    const int MaxDepth = 128;
    static readonly JsonWriterOptions DetailOptions = new()
    {
        Indented = true,
        Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping
    };

    public static PostgresPlan Parse(string json)
    {
        var fallback = new PostgresPlan(json, []);
        if (json.Length == 0 || Encoding.UTF8.GetByteCount(json) > MaxBytes) return fallback;
        try
        {
            using var document = JsonDocument.Parse(json, new JsonDocumentOptions { MaxDepth = MaxDepth * 2 + 8 });
            if (document.RootElement.ValueKind != JsonValueKind.Array) return fallback;
            var remaining = MaxNodes;
            var roots = new List<PlanNode>();
            foreach (var entry in document.RootElement.EnumerateArray())
            {
                if (entry.ValueKind != JsonValueKind.Object || !entry.TryGetProperty("Plan", out var value) ||
                    Read(value, 0, ref remaining) is not { } root) return fallback;
                roots.Add(root);
            }
            return new PostgresPlan(json, roots);
        }
        catch (JsonException) { return fallback; }
    }

    static PlanNode? Read(JsonElement node, int depth, ref int remaining)
    {
        if (depth >= MaxDepth || remaining-- <= 0 || node.ValueKind != JsonValueKind.Object ||
            !node.TryGetProperty("Node Type", out var type) || type.ValueKind != JsonValueKind.String ||
            type.GetString() is not { Length: > 0 } label) return null;
        var children = new List<PlanNode>();
        if (node.TryGetProperty("Plans", out var plans))
        {
            if (plans.ValueKind != JsonValueKind.Array) return null;
            foreach (var plan in plans.EnumerateArray())
            {
                if (Read(plan, depth + 1, ref remaining) is not { } child) return null;
                children.Add(child);
            }
        }

        var relation = node.TryGetProperty("Relation Name", out var r) && r.ValueKind == JsonValueKind.String ? r.GetString() : null;
        double? cost = node.TryGetProperty("Total Cost", out var c) && c.ValueKind == JsonValueKind.Number &&
            c.TryGetDouble(out var total) && double.IsFinite(total) ? total : null;
        long? rows = node.TryGetProperty("Plan Rows", out var n) && n.ValueKind == JsonValueKind.Number &&
            n.TryGetInt64(out var count) ? count : null;
        using var buffer = new MemoryStream();
        using (var writer = new Utf8JsonWriter(buffer, DetailOptions))
        {
            writer.WriteStartObject();
            foreach (var property in node.EnumerateObject())
                if (!property.NameEquals("Plans")) property.WriteTo(writer);
            writer.WriteEndObject();
        }
        var detail = Encoding.UTF8.GetString(buffer.GetBuffer(), 0, (int)buffer.Length);
        return new PlanNode(label, relation, cost, rows, children, detail);
    }
}
