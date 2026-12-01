using System.Globalization;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// Write time and TTL for the cells of one row (README, Cassandra cells): the row is read again by its primary key
/// with SELECT WRITETIME(c), TTL(c) for each regular and static column. Key columns, counters and non-frozen
/// collections or user-defined types have no single write time, so they are listed with the reason. Also the read
/// consistency levels the workspace offers, with what each one means.
/// </summary>
internal static partial class CqlCells
{
    public sealed record Cell(string Column, string Kind, string Type, string Value, long? WriteTime, int? Ttl, string Note);

    public sealed record Plan(string Statement, IReadOnlyList<CqlModel.Column> Read, IReadOnlyList<Cell> Others, string Key, string Problem);

    static readonly HashSet<string> Native = new(StringComparer.OrdinalIgnoreCase)
    {
        "ascii", "bigint", "blob", "boolean", "counter", "date", "decimal", "double", "duration", "float", "inet", "int", "smallint",
        "text", "time", "timestamp", "timeuuid", "tinyint", "uuid", "varchar", "varint"
    };

    /// <summary>Why a column has no single write time, or empty when WRITETIME and TTL can read it.</summary>
    public static string Unreadable(string type)
    {
        var t = type.Trim().ToLowerInvariant();
        if (t == "counter") return "Counters have no write time or TTL.";
        if (t.StartsWith("list<", StringComparison.Ordinal) || t.StartsWith("set<", StringComparison.Ordinal) || t.StartsWith("map<", StringComparison.Ordinal))
            return "A non-frozen collection keeps each element as its own cell, so it has no single write time or TTL.";
        if (!Native.Contains(t) && !t.StartsWith("frozen<", StringComparison.Ordinal) && !t.StartsWith("tuple<", StringComparison.Ordinal) &&
            !t.StartsWith("vector<", StringComparison.Ordinal) && !t.StartsWith('\''))
            return "A non-frozen user-defined type keeps each field as its own cell, so it has no single write time or TTL.";
        return "";
    }

    static string Quote(string name) => "\"" + name.Replace("\"", "\"\"", StringComparison.Ordinal) + "\"";

    /// <summary>
    /// A key value as a CQL literal, from the text the workspace shows for it, or null when that text can't stand for
    /// the value exactly (a shortened blob, a duration, a collection).
    /// </summary>
    public static string? Literal(string type, string text)
    {
        var t = type.Trim().ToLowerInvariant();
        switch (t)
        {
            case "text" or "varchar" or "ascii":
                return "'" + text.Replace("'", "''", StringComparison.Ordinal) + "'";
            case "int" or "bigint" or "smallint" or "tinyint" or "varint":
                return IntegerPattern().IsMatch(text) ? text : null;
            case "float" or "double" or "decimal":
                return NumberPattern().IsMatch(text) ? text : text is "NaN" or "Infinity" or "-Infinity" ? text : null;
            case "boolean":
                return text.Equals("true", StringComparison.OrdinalIgnoreCase) ? "true" : text.Equals("false", StringComparison.OrdinalIgnoreCase) ? "false" : null;
            case "uuid" or "timeuuid":
                return UuidPattern().IsMatch(text) ? text.ToLowerInvariant() : null;
            case "inet":
                return InetPattern().IsMatch(text) ? "'" + text + "'" : null;
            case "timestamp":
                if (IntegerPattern().IsMatch(text)) return text;
                return DateTimeOffset.TryParse(text, CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal, out var at)
                    ? at.ToUnixTimeMilliseconds().ToString(CultureInfo.InvariantCulture) : null;
            case "date":
                if (IntegerPattern().IsMatch(text) && long.TryParse(text, NumberStyles.Integer, CultureInfo.InvariantCulture, out var seconds) &&
                    seconds is > -62135596800 and < 253402300800)
                    return "'" + DateTimeOffset.FromUnixTimeSeconds(seconds).UtcDateTime.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture) + "'";
                return DatePattern().IsMatch(text) ? "'" + text + "'" : null;
            case "time":
                return IntegerPattern().IsMatch(text) ? text : TimePattern().IsMatch(text) ? "'" + text + "'" : null;
            case "blob":
                var blob = BlobPattern().Match(text);
                return blob.Success ? "0x" + blob.Groups[1].Value : null;
            default:
                return null;
        }
    }

    [GeneratedRegex(@"^-?\d+$")] private static partial Regex IntegerPattern();
    [GeneratedRegex(@"^-?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?$")] private static partial Regex NumberPattern();
    [GeneratedRegex(@"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$")] private static partial Regex UuidPattern();
    [GeneratedRegex(@"^[0-9a-fA-F:.]+$")] private static partial Regex InetPattern();
    [GeneratedRegex(@"^-?\d{1,9}-\d{2}-\d{2}$")] private static partial Regex DatePattern();
    [GeneratedRegex(@"^\d{2}:\d{2}:\d{2}(\.\d{1,9})?$")] private static partial Regex TimePattern();
    [GeneratedRegex(@"^0x([0-9A-Fa-f]*) · \d+ bytes?$")] private static partial Regex BlobPattern();

    /// <summary>
    /// The statement that reads one row's write times and TTLs by its primary key, from the values the result shows.
    /// <paramref name="value"/> gives a column's shown text, or null when the result has no such column.
    /// </summary>
    public static Plan Lookup(string keyspace, CqlModel.Model model, Func<string, string?> value)
    {
        var key = model.Partition.Concat(model.Clustering).ToList();
        var others = new List<Cell>();
        var conditions = new List<string>();
        var shown = new List<string>();
        foreach (var c in key)
        {
            var text = value(c.Name);
            if (text is null) return new("", [], [], "", $"This result doesn't include {c.Name}, part of {model.Table}'s primary key, so the row can't be found again. Browse the table or select every key column.");
            if (text == "NULL") return new("", [], [], "", $"{c.Name} is empty in this result, so the row can't be found by its key.");
            var literal = Literal(c.Type, text);
            if (literal is null) return new("", [], [], "", $"{c.Name} is a {c.Type}, and its value as shown can't be used to find the row again.");
            conditions.Add($"{Quote(c.Name)} = {literal}");
            shown.Add($"{c.Name} = {text}");
            others.Add(new(c.Name, c.Kind == "partition_key" ? "Partition key" : "Clustering", c.Type, text, null, null, "Part of the primary key; key columns carry no write time of their own."));
        }
        var read = new List<CqlModel.Column>();
        foreach (var c in model.Static.Concat(model.Regular))
        {
            var why = Unreadable(c.Type);
            if (why.Length > 0) others.Add(new(c.Name, c.Kind == "static" ? "Static" : "Regular", c.Type, value(c.Name) ?? "", null, null, why));
            else read.Add(c);
        }
        if (read.Count == 0) return new("", [], others, string.Join(", ", shown), $"{model.Table} has no columns with a write time of their own.");
        var statement = $"SELECT {string.Join(", ", read.Select(c => $"WRITETIME({Quote(c.Name)}), TTL({Quote(c.Name)}), {Quote(c.Name)}"))} " +
                        $"FROM {Quote(keyspace)}.{Quote(model.Table)} WHERE {string.Join(" AND ", conditions)}";
        return new(statement, read, others, string.Join(", ", shown), "");
    }

    /// <summary>"2023-11-14 22:13:20 UTC" from microseconds since 1970, or the raw number when it isn't a plausible time.</summary>
    public static string Written(long micros) =>
        micros is > 0 and < 253402300800000000
            ? DateTimeOffset.FromUnixTimeMilliseconds(micros / 1000).UtcDateTime.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture) + " UTC"
            : micros.ToString(CultureInfo.InvariantCulture) + " (not microseconds since 1970)";

    public static string Age(long micros, long nowMicros) =>
        micros > 0 && nowMicros >= micros ? ServerFacts.Uptime((nowMicros - micros) / 1e6) + " ago" : "";

    public static string Left(int? ttl) => ttl is { } seconds ? ServerFacts.Uptime(seconds) + " left" : "No TTL";

    /// <summary>One line for a cell: when it was written and how long it has left, or why it has neither.</summary>
    public static string Describe(Cell cell, long nowMicros) =>
        cell.Note.Length > 0 ? cell.Note
        : cell.WriteTime is not { } written ? "No value, so no write time."
        : $"Written {Written(written)} ({Age(written, nowMicros)}) · {Left(cell.Ttl)}";

    public static long Now() => DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() * 1000;

    public static InsightReport Report(string table, string key, IReadOnlyList<Cell> cells, long nowMicros)
    {
        var written = cells.Where(c => c.WriteTime is not null).ToList();
        var newest = written.OrderByDescending(c => c.WriteTime).FirstOrDefault();
        var oldest = written.OrderBy(c => c.WriteTime).FirstOrDefault();
        var expiring = cells.Count(c => c.Ttl is not null);
        var facts = ServerFacts.Kept(
            ("Table", table), ("Row", key),
            ("Newest write", newest is null ? "" : $"{newest.Column}: {Written(newest.WriteTime!.Value)}"),
            ("Oldest write", oldest is null || ReferenceEquals(oldest, newest) ? "" : $"{oldest.Column}: {Written(oldest.WriteTime!.Value)}"),
            ("Cells with a TTL", expiring > 0 ? expiring.ToString("N0", CultureInfo.InvariantCulture) : "None"));
        var rows = ServerFacts.Table("Column", "Kind", "Type", "Value", "Written", "Age", "TTL", "Note");
        foreach (var c in cells)
            rows.Rows.Add(c.Column, c.Kind, c.Type, c.Value, c.WriteTime is { } w ? Written(w) : "", c.WriteTime is { } a ? Age(a, nowMicros) : "",
                c.Note.Length > 0 ? "" : c.WriteTime is null ? "" : Left(c.Ttl), c.Note.Length > 0 ? c.Note : c.WriteTime is null ? "No value, so no write time." : "");
        return new InsightReport(facts, null,
            "Each cell's write time is the timestamp stored with it (microseconds since 1970, set by the client or the coordinator); the newest write wins when replicas disagree. TTL is the seconds left before the cell expires and becomes a tombstone.",
            [new("Cells", "Read again by the row's primary key with WRITETIME() and TTL().", rows)]);
    }

    // ---- Read consistency ----

    public sealed record Level(string Name, string Explanation);

    public static readonly IReadOnlyList<Level> Levels =
    [
        new("LOCAL_ONE", "One replica in this data center answers. The fastest read; it can miss a write that hasn't reached that replica yet."),
        new("ONE", "The first replica to answer, in any data center. Fast, and like LOCAL_ONE it can return older data."),
        new("TWO", "Two replicas must answer; the newest value of the two wins."),
        new("THREE", "Three replicas must answer; the newest value of the three wins."),
        new("LOCAL_QUORUM", "A majority of the replicas in this data center. With writes at LOCAL_QUORUM too, reads see the latest write."),
        new("QUORUM", "A majority of all replicas across data centers. Consistent with QUORUM writes, at the cost of cross-data-center latency."),
        new("ALL", "Every replica must answer. The read fails if any replica is down.")
    ];

    public const string VectorNote = "Vector searches (ANN OF) always read at LOCAL_ONE; Cassandra refuses them at higher levels.";

    public static string Explain(string level) => Levels.FirstOrDefault(l => l.Name == level)?.Explanation ?? "";
}
