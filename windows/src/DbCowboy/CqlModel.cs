using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// A Cassandra or ScyllaDB table's data model (README, Cassandra data model): how rows are grouped into partitions by
/// the partition key and sorted inside them by the clustering columns, drawn as a card, with the queries the table can
/// answer. <see cref="Check"/> reads a SELECT's WHERE clause against the keys and explains what the server would refuse
/// before it does.
/// </summary>
internal static partial class CqlModel
{
    public sealed record Column(string Name, string Kind, int Position, string Type, string Order);

    public sealed record Model(string Table, IReadOnlyList<Column> Columns, IReadOnlyList<string> Indexed)
    {
        public IReadOnlyList<Column> Partition => [.. Columns.Where(c => c.Kind == "partition_key").OrderBy(c => c.Position)];
        public IReadOnlyList<Column> Clustering => [.. Columns.Where(c => c.Kind == "clustering").OrderBy(c => c.Position)];
        public IReadOnlyList<Column> Static => [.. Columns.Where(c => c.Kind == "static").OrderBy(c => c.Name, StringComparer.Ordinal)];
        public IReadOnlyList<Column> Regular => [.. Columns.Where(c => c.Kind == "regular").OrderBy(c => c.Name, StringComparer.Ordinal)];
    }

    /// <summary>The column an index covers, from its target option: values(tags), keys(m), full(f) or a plain name.</summary>
    public static string IndexTarget(string target)
    {
        var match = TargetPattern().Match(target.Trim());
        var name = match.Success ? match.Groups[1].Value : target.Trim();
        return name.Length > 1 && name[0] == '"' && name[^1] == '"' ? name[1..^1].Replace("\"\"", "\"", StringComparison.Ordinal) : name;
    }

    [GeneratedRegex(@"^(?:values|keys|entries|full)\((.+)\)$", RegexOptions.IgnoreCase)]
    private static partial Regex TargetPattern();

    static string Quote(string name) => QuotePattern().IsMatch(name) ? name : "\"" + name.Replace("\"", "\"\"", StringComparison.Ordinal) + "\"";

    [GeneratedRegex("^[a-z][a-z0-9_]*$")]
    private static partial Regex QuotePattern();

    static string Arrow(Column c) => c.Order.Equals("desc", StringComparison.OrdinalIgnoreCase) ? "↓" : "↑";

    static string Restrict(IEnumerable<Column> columns) => string.Join(" AND ", columns.Select(c => Quote(c.Name) + " = ?"));

    /// <summary>The query that reads one partition, for the editor.</summary>
    public static string PartitionQuery(Model model) =>
        $"SELECT * FROM {Quote(model.Table)} WHERE {Restrict(model.Partition)}";

    public static InsightReport Report(Model model, int defaultTtl, int graceSeconds)
    {
        var partition = model.Partition;
        var clustering = model.Clustering;
        var statics = model.Static;
        var regular = model.Regular;
        var facts = ServerFacts.Kept(
            ("Table", model.Table),
            ("Partition key", string.Join(", ", partition.Select(c => $"{c.Name} {c.Type}"))),
            ("Clustering", clustering.Count == 0 ? "None: one row per partition" : string.Join(", ", clustering.Select(c => $"{c.Name} {Arrow(c)}"))),
            ("Static columns", statics.Count == 0 ? "" : string.Join(", ", statics.Select(c => c.Name))),
            ("Other columns", regular.Count.ToString(CultureInfo.InvariantCulture)),
            ("Indexed", model.Indexed.Count == 0 ? "" : string.Join(", ", model.Indexed)),
            ("Default TTL", defaultTtl > 0 ? ServerFacts.Uptime(defaultTtl) : ""),
            ("Tombstones kept for", graceSeconds > 0 ? ServerFacts.Uptime(graceSeconds) : ""));

        // The card: the partition key above a partition holding its rows, sorted by the clustering columns.
        var marks = new List<FigureMark>();
        const double width = 860;
        double x = 0;
        marks.Add(new("Text", 0, 0, 0, 0, "muted", "Partition key", Size: 11));
        x = 96;
        foreach (var c in partition)
        {
            var w = Math.Max(90, (c.Name.Length + c.Type.Length) * 7.0 + 24);
            marks.Add(new("Rect", x, -3, w, 22, "accent", Key: "query", Tip: $"Partition key column {c.Name} ({c.Type}). Click to put a one-partition query in the editor."));
            marks.Add(new("Text", x + 8, 0, w - 12, 0, "on", $"{c.Name} {c.Type}", "query", Size: 12, Bold: true));
            x += w + 8;
        }
        double top = 30, rowHeight = 30;
        int rows = clustering.Count == 0 ? 1 : 3;
        double boxHeight = 34 + (statics.Count > 0 ? 34 : 0) + rows * (rowHeight + 6) + 8;
        marks.Add(new("Rect", 0, top, width, boxHeight, "track", Key: "query", Tip: "One partition: every row with the same partition key, stored together on the same replicas."));
        marks.Add(new("Text", 12, top + 8, 600, 0, "ink", $"One partition per {(partition.Count == 1 ? partition[0].Name : "(" + string.Join(", ", partition.Select(c => c.Name)) + ")")}" +
            (clustering.Count > 0 ? $" · rows sorted by {string.Join(", ", clustering.Select(c => c.Name + " " + Arrow(c)))}" : " · one row each"), "query", Size: 12.5, Bold: true));
        double y = top + 34;
        if (statics.Count > 0)
        {
            marks.Add(new("Rect", 12, y, width - 24, 26, Figures.Series(3), Tip: "Static columns hold one value per partition, shared by all its rows."));
            marks.Add(new("Text", 22, y + 5, width - 44, 0, "on", "Static: " + string.Join(", ", statics.Select(c => c.Name)) + " · one value per partition", Size: 12));
            y += 34;
        }
        for (int row = 0; row < rows; row++)
        {
            marks.Add(new("Rect", 12, y, width - 24, rowHeight, "soft", Tip: rows > 1 ? $"Row {row + 1} in clustering order" : "The partition's only row"));
            double cx = 20;
            foreach (var c in clustering)
            {
                var label = $"{c.Name} {Arrow(c)}";
                var w = Math.Max(70, label.Length * 7.0 + 18);
                marks.Add(new("Rect", cx, y + 4, w, rowHeight - 8, Figures.Series(0), Tip: $"Clustering column {c.Name} ({c.Type}), {(Arrow(c) == "↓" ? "descending" : "ascending")}"));
                marks.Add(new("Text", cx + 8, y + 8, w - 12, 0, "on", label, Size: 11.5, Bold: true));
                cx += w + 6;
            }
            var rest = string.Join(", ", regular.Select(c => c.Name));
            marks.Add(new("Text", cx + 6, y + 8, width - cx - 40, 0, "muted", row == rows - 1 && rows > 1 ? "…" : rest.Length > 0 ? rest : "(no other columns)", Size: 11.5));
            y += rowHeight + 6;
        }
        if (model.Indexed.Count > 0)
            marks.Add(new("Text", 0, top + boxHeight + 8, width, 0, "muted", "Indexed: " + string.Join(", ", model.Indexed), Size: 11.5));
        var figure = new Figure(width, top + boxHeight + (model.Indexed.Count > 0 ? 30 : 8), marks);

        var queries = ServerFacts.Table("Query", "Works", "Why");
        var keyed = Restrict(partition);
        var from = $"SELECT * FROM {Quote(model.Table)}";
        var sorted = clustering.Count == 0 ? "" : $" Rows come back sorted by {string.Join(", ", clustering.Select(c => c.Name + " " + Arrow(c)))}.";
        queries.Rows.Add($"{from} WHERE {keyed}", "Yes", "Reads one partition from its replicas." + sorted);
        for (int i = 0; i < clustering.Count; i++)
        {
            var equal = clustering.Take(i).Select(c => " AND " + Quote(c.Name) + " = ?");
            queries.Rows.Add($"{from} WHERE {keyed}{string.Concat(equal)} AND {Quote(clustering[i].Name)} > ?", "Yes",
                i == 0 ? $"Reads a slice of one partition by {clustering[0].Name}." : $"Reads a slice: {string.Join(", ", clustering.Take(i).Select(c => c.Name))} fixed, then a range on {clustering[i].Name}.");
        }
        if (clustering.Count >= 2)
            queries.Rows.Add($"{from} WHERE {keyed} AND {Quote(clustering[1].Name)} = ?", "Needs ALLOW FILTERING",
                $"{clustering[1].Name} can only be restricted once {clustering[0].Name} is.");
        if (clustering.Count > 0)
            queries.Rows.Add($"{from} WHERE {keyed} ORDER BY {string.Join(", ", clustering.Select(c => Quote(c.Name) + (Arrow(c) == "↑" ? " DESC" : " ASC")))}", "Yes",
                "Clustering order can be reversed as a whole, within one partition.");
        if (partition.Count >= 2)
            queries.Rows.Add($"{from} WHERE {Quote(partition[0].Name)} = ?", "Needs ALLOW FILTERING",
                $"Every partition key column ({string.Join(", ", partition.Select(c => c.Name))}) is needed to find the partition.");
        if (clustering.Count > 0)
            queries.Rows.Add($"{from} WHERE {Quote(clustering[0].Name)} = ?", "Needs ALLOW FILTERING",
                "Without the partition key every partition on every node has to be read.");
        foreach (var name in model.Indexed)
            queries.Rows.Add($"{from} WHERE {Quote(name)} = ?", "Yes, through the index",
                "The index finds the rows, but without the partition key it asks every node.");
        if (regular.FirstOrDefault(c => !model.Indexed.Contains(c.Name)) is { } plain)
            queries.Rows.Add($"{from} WHERE {Quote(plain.Name)} = ?", "Needs an index or ALLOW FILTERING",
                $"{plain.Name} isn't part of the primary key and has no index.");
        var columns = ServerFacts.Table("Column", "Kind", "Position", "Type", "Order");
        foreach (var c in partition.Concat(clustering).Concat(statics).Concat(regular))
            columns.Rows.Add(c.Name, c.Kind.Replace('_', ' '), c.Kind is "partition_key" or "clustering" ? (c.Position + 1).ToString(CultureInfo.InvariantCulture) : "",
                c.Type, c.Kind == "clustering" ? c.Order.ToUpperInvariant() : "");
        return new InsightReport(facts, figure,
            "A partition holds every row with the same partition key and lives on the same replicas; inside it rows are kept in clustering order. Click the partition to put a one-partition query in the editor.",
            [new("Queries", "What this table can answer without scanning, and what the server would refuse.", queries), new("Columns", "", columns)]);
    }

    /// <summary>
    /// Reads a SELECT's WHERE clause against the table's keys and explains what Cassandra would refuse, or returns empty
    /// when the query reads the table the way it is laid out (or says ALLOW FILTERING, or uses token()).
    /// </summary>
    public static string Check(Model model, string query)
    {
        var text = StripComments(query);
        var from = FromPattern().Match(text);
        if (!from.Success || !SameName(from.Groups[1].Value, model.Table)) return "";
        if (AllowFilteringPattern().IsMatch(text)) return "";
        var where = WherePattern().Match(text);
        if (!where.Success) return "";
        var conditions = SplitAnd(where.Groups[1].Value);
        var restricted = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var condition in conditions)
        {
            var c = ConditionPattern().Match(condition.Trim());
            if (!c.Success) return "";   // token(), tuples and other forms: leave them to the server
            restricted[Normalize(c.Groups[1].Value)] = c.Groups[2].Value.ToUpperInvariant().Replace(" ", "", StringComparison.Ordinal);
        }
        bool Equality(string op) => op is "=" or "IN";
        var partition = model.Partition;
        var missing = partition.Where(c => !restricted.TryGetValue(c.Name, out var op) || !Equality(op)).Select(c => c.Name).ToList();
        var others = restricted.Keys.Where(name => model.Columns.Any(c => c.Name == name && c.Kind is "regular" or "static")).ToList();
        var unindexed = others.Where(name => !model.Indexed.Contains(name)).ToList();
        if (unindexed.Count > 0)
            return $"{string.Join(", ", unindexed)} {(unindexed.Count == 1 ? "isn't" : "aren't")} part of the primary key and {(unindexed.Count == 1 ? "has" : "have")} no index, so the server would have to read every row to filter on {(unindexed.Count == 1 ? "it" : "them")}. Restrict the partition key ({string.Join(", ", partition.Select(c => c.Name))}) and clustering columns instead, add an index, or add ALLOW FILTERING if a full scan is acceptable.";
        if (restricted.Keys.Any(model.Indexed.Contains)) return "";   // an indexed column: the index serves the query
        if (missing.Count > 0 && missing.Count < partition.Count)
            return $"The partition key needs every column: {string.Join(", ", missing)} {(missing.Count == 1 ? "is" : "are")} missing, so the server can't tell which partition to read. Restrict {string.Join(" and ", missing)} with = or IN too.";
        var clustering = model.Clustering;
        if (missing.Count == partition.Count && clustering.Any(c => restricted.ContainsKey(c.Name)))
            return $"Without the partition key ({string.Join(", ", partition.Select(c => c.Name))}) the server would read every partition on every node to filter on {string.Join(", ", clustering.Where(c => restricted.ContainsKey(c.Name)).Select(c => c.Name))}. Restrict the partition key first.";
        string? gap = null, range = null;
        foreach (var c in clustering)
        {
            if (!restricted.TryGetValue(c.Name, out var op)) { gap ??= c.Name; continue; }
            if (gap is not null) return $"{c.Name} comes after {gap} in the clustering order, so {gap} has to be restricted before {c.Name} can be.";
            if (range is not null) return $"After a range on {range}, later clustering columns like {c.Name} can't be restricted. Use = on {range}, or drop the condition on {c.Name}.";
            if (!Equality(op)) range = c.Name;
        }
        return "";
    }

    static bool SameName(string written, string table) => Split(written).Table == table;

    /// <summary>The keyspace (empty when not written) and table a query reads, as Cassandra stores their names.</summary>
    public static (string Keyspace, string Table) Target(string query)
    {
        var from = FromPattern().Match(StripComments(query));
        return from.Success ? Split(from.Groups[1].Value) : ("", "");
    }

    static (string Keyspace, string Table) Split(string written)
    {
        // A dot outside double quotes separates the keyspace from the table.
        bool quoted = false;
        for (int i = 0; i < written.Length; i++)
        {
            if (written[i] == '"') quoted = !quoted;
            else if (written[i] == '.' && !quoted) return (Normalize(written[..i]), Normalize(written[(i + 1)..]));
        }
        return ("", Normalize(written));
    }

    /// <summary>An identifier as Cassandra stores it: unquoted names fold to lower case.</summary>
    static string Normalize(string name)
    {
        name = name.Trim();
        return name.Length > 1 && name[0] == '"' && name[^1] == '"' ? name[1..^1].Replace("\"\"", "\"", StringComparison.Ordinal) : name.ToLowerInvariant();
    }

    static string StripComments(string text)
    {
        var output = new StringBuilder();
        for (int i = 0; i < text.Length; i++)
        {
            if (text[i] == '\'')
            {
                int end = i + 1;
                while (end < text.Length && !(text[end] == '\'' && (end + 1 >= text.Length || text[end + 1] != '\''))) end += text[end] == '\'' ? 2 : 1;
                output.Append('\'').Append(' ', Math.Max(0, Math.Min(end, text.Length) - i - 1)).Append('\'');
                i = end;
                continue;
            }
            if (text[i] == '-' && i + 1 < text.Length && text[i + 1] == '-' || text[i] == '/' && i + 1 < text.Length && text[i + 1] == '/')
            {
                while (i < text.Length && text[i] != '\n') i++;
                output.Append(' ');
                continue;
            }
            if (text[i] == '/' && i + 1 < text.Length && text[i + 1] == '*')
            {
                var end = text.IndexOf("*/", i + 2, StringComparison.Ordinal);
                i = end < 0 ? text.Length : end + 1;
                output.Append(' ');
                continue;
            }
            output.Append(text[i]);
        }
        return output.ToString();
    }

    static List<string> SplitAnd(string clause)
    {
        var parts = new List<string>();
        int depth = 0, start = 0;
        for (int i = 0; i < clause.Length; i++)
        {
            if (clause[i] == '(') depth++;
            else if (clause[i] == ')') depth--;
            else if (depth == 0 && i + 5 <= clause.Length && clause.AsSpan(i, 5).Equals(" AND ", StringComparison.OrdinalIgnoreCase))
            {
                parts.Add(clause[start..i]);
                start = i + 5;
                i += 4;
            }
        }
        parts.Add(clause[start..]);
        return parts;
    }

    [GeneratedRegex(@"\bFROM\s+((?:""(?:[^""]|"""")+""|[A-Za-z_][A-Za-z0-9_]*)(?:\.(?:""(?:[^""]|"""")+""|[A-Za-z_][A-Za-z0-9_]*))?)", RegexOptions.IgnoreCase)]
    private static partial Regex FromPattern();

    [GeneratedRegex(@"\bALLOW\s+FILTERING\b", RegexOptions.IgnoreCase)]
    private static partial Regex AllowFilteringPattern();

    [GeneratedRegex(@"\bWHERE\s+(.+?)(?=\s+(?:GROUP\s+BY|ORDER\s+BY|PER\s+PARTITION\s+LIMIT|LIMIT|ALLOW\s+FILTERING)\b|\s*;|\s*$)", RegexOptions.IgnoreCase | RegexOptions.Singleline)]
    private static partial Regex WherePattern();

    [GeneratedRegex(@"^(""(?:[^""]|"""")+""|[A-Za-z_][A-Za-z0-9_]*)\s*(=|<=|>=|<|>|\bIN\b|\bCONTAINS\s+KEY\b|\bCONTAINS\b|\bLIKE\b)", RegexOptions.IgnoreCase)]
    private static partial Regex ConditionPattern();
}
