using System.Globalization;

namespace DbCowboy;

/// <summary>
/// JSON columns in a SQLite file (README, SQLite JSON): columns whose text values are JSON, found with json_valid over a
/// sample of rows, and one value at a time drawn as a tree from json_tree. Each node carries its path, ready to use
/// with the ->> operator.
/// </summary>
internal static class SqliteJson
{
    /// <summary>A column and what its sample held: text values, how many were valid JSON, and how many were objects or arrays.</summary>
    public sealed record Column(string Table, string Name, string DeclaredType, long Sampled, long Valid, long Structured)
    {
        public string Label => $"{Table}.{Name}";
    }

    /// <summary>One node of json_tree: its id and parent's id, key, JSON type, the value of a scalar, and its full path.</summary>
    public sealed record Node(long Id, long Parent, string Key, string Type, string Atom, string Path);

    public sealed class Reading
    {
        public bool Available { get; set; } = true;
        public string Version { get; set; } = "";
        public List<Column> Columns { get; } = [];
        public Column? Chosen { get; set; }
        /// <summary>Which JSON value of the chosen column is shown, counting from 0, and whether there is another after it.</summary>
        public long Position { get; set; }
        public bool MoreValues { get; set; }
        public List<Node> Nodes { get; } = [];
        public bool Truncated { get; set; }
        public long ValueBytes { get; set; }
    }

    /// <summary>Rows read from the top of each table, of which at most <see cref="Sample"/> text values are tested.</summary>
    public const int Scan = 1000, Sample = 200, NodeLimit = 400;

    /// <summary>The sampling query for one column; the names are already quoted.</summary>
    public static string SampleQuery(string table, string column) =>
        $"SELECT count(*), coalesce(sum(json_valid(v)), 0), coalesce(sum(CASE WHEN json_valid(v) THEN json_type(v) IN ('object', 'array') ELSE 0 END), 0) " +
        $"FROM (SELECT v FROM (SELECT {column} AS v FROM main.{table} LIMIT {Scan}) WHERE typeof(v) = 'text' LIMIT {Sample})";

    /// <summary>A column holds JSON when nine in ten sampled text values are valid JSON and at least one is an object or array.</summary>
    public static bool IsJson(Column column) => column.Sampled > 0 && column.Valid * 10 >= column.Sampled * 9 && column.Structured > 0;

    /// <summary>The expression that reads a node's value, such as "payload" ->> '$.items[0].sku'.</summary>
    public static string Extract(string column, string path) =>
        $"\"{column.Replace("\"", "\"\"")}\" ->> '{path.Replace("'", "''")}'";

    /// <summary>The label of a node in the tree: $ for the root, [n] for an array element, the key for a member.</summary>
    public static string NodeLabel(Node node, IReadOnlyDictionary<long, Node> byId) =>
        node.Parent < 0 || !byId.ContainsKey(node.Parent) ? "$" : byId[node.Parent].Type == "array" ? $"[{node.Key}]" : node.Key;

    static string Summary(Node node, int children) => node.Type switch
    {
        "object" => children == 1 ? "{1 member}" : $"{{{children:N0} members}}",
        "array" => children == 1 ? "[1 element]" : $"[{children:N0} elements]",
        "text" => "\"" + (node.Atom.Length > 60 ? node.Atom[..60] + "…" : node.Atom) + "\"",
        "true" or "false" or "null" => node.Type,
        _ => node.Atom
    };

    static string Role(string type) => type switch
    {
        "object" => Figures.Series(0), "array" => Figures.Series(1), "text" => Figures.Series(2),
        "integer" or "real" => Figures.Series(3), _ => "muted"
    };

    /// <summary>
    /// The value as an indented tree in the order json_tree returns it (depth first): one row per node with an elbow
    /// line from its parent, a dot coloured by type, the key and a short value. Each row's key is the node's path.
    /// </summary>
    public static Figure Tree(IReadOnlyList<Node> nodes, double width)
    {
        const double rowHeight = 22, indent = 20, left = 6;
        var marks = new List<FigureMark>();
        if (nodes.Count == 0) return new(width, 30, [new("Text", 12, 8, 0, 0, "muted", "Choose a JSON column to draw one of its values.")]);
        var byId = nodes.ToDictionary(n => n.Id);
        var depth = new Dictionary<long, int>();
        var row = new Dictionary<long, int>();
        var children = nodes.GroupBy(n => n.Parent).ToDictionary(g => g.Key, g => g.Count());
        for (int i = 0; i < nodes.Count; i++)
        {
            var node = nodes[i];
            depth[node.Id] = byId.ContainsKey(node.Parent) && depth.TryGetValue(node.Parent, out var d) ? d + 1 : 0;
            row[node.Id] = i;
        }
        double widest = 0;
        for (int i = 0; i < nodes.Count; i++)
        {
            var node = nodes[i];
            double x = left + depth[node.Id] * indent, y = i * rowHeight;
            if (row.TryGetValue(node.Parent, out var parentRow))
            {
                double px = left + depth[node.Parent] * indent + 5;
                marks.Add(new("Line", px, parentRow * rowHeight + 16, 0, y + 11 - (parentRow * rowHeight + 16), "line"));
                marks.Add(new("Line", px, y + 11, x - px, 0, "line"));
            }
            var label = NodeLabel(node, byId);
            var value = Summary(node, children.TryGetValue(node.Id, out var count) ? count : 0);
            var tip = $"{node.Path} · {node.Type} · click to copy the ->> expression";
            marks.Add(new("Dot", x, y + 6, 10, 10, Role(node.Type), Key: node.Path, Tip: tip));
            double labelWidth = Math.Min(220, 8 + label.Length * 7.2);
            marks.Add(new("Text", x + 16, y + 3, labelWidth, 0, "ink", label, node.Path, tip, 12, true));
            marks.Add(new("Text", x + 22 + labelWidth, y + 3, 360, 0, "muted", value, node.Path, tip, 12));
            widest = Math.Max(widest, x + 22 + labelWidth + 360);
        }
        return new(Math.Max(width, widest), nodes.Count * rowHeight + 4, marks);
    }

    public static InsightReport Report(Reading reading)
    {
        var json = reading.Columns.Where(IsJson).ToList();
        var facts = ServerFacts.Kept(
            ("JSON in this build", reading.Available ? "Yes" : "No"),
            ("Columns sampled", reading.Available ? reading.Columns.Count.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("JSON columns", reading.Available ? json.Count.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Shown", reading.Chosen is { } shown ? $"{shown.Label} · value {reading.Position + 1:N0}" + (reading.MoreValues ? "" : " (the last)") : ""),
            ("Value size", reading.Chosen is null ? "" : ServerFacts.Bytes(reading.ValueBytes)),
            ("Nodes", reading.Chosen is null ? "" : reading.Nodes.Count.ToString("N0", CultureInfo.InvariantCulture) + (reading.Truncated ? $" (the first {NodeLimit:N0})" : "")));
        var columns = ServerFacts.Table("Table", "Column", "Declared type", "Text values sampled", "Valid JSON", "Objects or arrays", "JSON column");
        foreach (var c in reading.Columns.Where(c => c.Sampled > 0 && c.Valid > 0).OrderByDescending(IsJson).ThenBy(c => c.Label, StringComparer.OrdinalIgnoreCase))
            columns.Rows.Add(c.Table, c.Name, c.DeclaredType, c.Sampled.ToString("N0", CultureInfo.InvariantCulture),
                c.Valid.ToString("N0", CultureInfo.InvariantCulture), c.Structured.ToString("N0", CultureInfo.InvariantCulture), IsJson(c) ? "Yes" : "No");
        var nodes = ServerFacts.Table("Path", "Key", "Type", "Value", "Expression");
        if (reading.Chosen is { } chosen)
            foreach (var n in reading.Nodes)
                nodes.Rows.Add(n.Path, n.Key, n.Type, n.Atom, Extract(chosen.Name, n.Path));
        string caption = !reading.Available
            ? "This SQLite build has no JSON functions. They are built in from SQLite 3.38; earlier builds have them only when JSON1 was compiled in."
            : json.Count == 0 ? $"No column held JSON objects or arrays in the first {Scan:N0} rows of each table."
            : reading.Chosen is null ? "Choose a JSON column to draw one of its values as a tree."
            : "Each node is a key or element of the value: objects are green, arrays blue, text orange, numbers pink. Click a node to copy its ->> expression.";
        return new InsightReport(facts, reading.Chosen is null ? null : Tree(reading.Nodes, 860), caption,
        [
            new("Nodes", reading.Chosen is null ? "Choose a JSON column to list the nodes of one value." : "Every node of the value from json_tree, with the expression that reads it (->> returns SQL text, numbers and NULL; -> returns JSON).", nodes),
            new("JSON columns", !reading.Available ? "This SQLite build has no JSON functions." :
                $"Columns whose text values are valid JSON in a sample of up to {Sample:N0} text values from the first {Scan:N0} rows of each table. A column counts as JSON when nine in ten sampled values are valid and some are objects or arrays.", columns)
        ]);
    }
}
