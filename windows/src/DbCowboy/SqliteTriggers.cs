using System.Globalization;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// Triggers and views in a SQLite file (README, SQLite triggers and views): each trigger with its timing, event, table
/// and body, read from its CREATE TRIGGER statement; each view with its definition and the tables it reads, which
/// SQLite reports through the authorizer while it prepares a SELECT from the view (nothing is run).
/// </summary>
internal static partial class SqliteTriggers
{
    public sealed record Trigger(string Name, string Table, string Timing, string Event, string Columns, bool ForEachRow,
        string When, string Body, IReadOnlyList<string> Writes, string Sql);

    /// <summary>A view, the tables it reads and the views it reads them through; Problem when SQLite couldn't prepare it.</summary>
    public sealed record View(string Name, string Sql, string Select, IReadOnlyList<string> Reads, IReadOnlyList<string> Through, string Problem);

    public sealed class Reading
    {
        public List<Trigger> Triggers { get; } = [];
        public List<View> Views { get; } = [];
        public List<string> Tables { get; } = [];
    }

    const string Name = @"(?:""(?:[^""]|"""")*""|\[[^\]]*\]|`[^`]*`|'(?:[^']|'')*'|[^\s.(;]+)";

    [GeneratedRegex(@"^\s*CREATE\s+(?:TEMP(?:ORARY)?\s+)?TRIGGER\s+(?:IF\s+NOT\s+EXISTS\s+)?" + Name + @"(?:\s*\.\s*" + Name + @")?\s+" +
        @"(?:(BEFORE|AFTER|INSTEAD\s+OF)\s+)?(DELETE|INSERT|UPDATE)(?:\s+OF\s+(.*?))?\s+ON\s+(" + Name + @"(?:\s*\.\s*" + Name + @")?)\s*" +
        @"(FOR\s+EACH\s+ROW\s*)?(?:WHEN\s+(.*?)\s*)?\bBEGIN\b(.*)\bEND\s*;?\s*$", RegexOptions.IgnoreCase | RegexOptions.Singleline)]
    private static partial Regex TriggerPattern();

    [GeneratedRegex(@"\b(?:INSERT\s+(?:OR\s+\w+\s+)?INTO|REPLACE\s+INTO|UPDATE(?:\s+OR\s+\w+)?|DELETE\s+FROM)\s+(" + Name + @"(?:\s*\.\s*" + Name + @")?)", RegexOptions.IgnoreCase)]
    private static partial Regex WritePattern();

    [GeneratedRegex(@"\bAS\b(.*)$", RegexOptions.IgnoreCase | RegexOptions.Singleline)]
    private static partial Regex ViewBodyPattern();

    [GeneratedRegex(@"\s+")]
    private static partial Regex Spaces();

    /// <summary>A name without its quotes; a schema-qualified name keeps only the last part.</summary>
    public static string Unquote(string name)
    {
        name = name.Trim();
        var parts = new List<string>();
        foreach (Match part in Regex.Matches(name, Name)) parts.Add(part.Value);
        var last = parts.Count > 0 ? parts[^1] : name;
        if (last.Length >= 2 && last[0] is '"' or '`' or '\'' && last[^1] == last[0]) return last[1..^1].Replace(new string(last[0], 2), last[0].ToString());
        if (last.Length >= 2 && last[0] == '[') return last[1..^1];
        return last;
    }

    /// <summary>Reads a CREATE TRIGGER statement. When it can't be read, the body is the whole statement.</summary>
    public static Trigger ParseTrigger(string name, string table, string sql)
    {
        var match = TriggerPattern().Match(sql);
        if (!match.Success) return new(name, table, "", "", "", false, "", sql.Trim(), [], sql);
        var timing = match.Groups[1].Success ? Spaces().Replace(match.Groups[1].Value.ToUpperInvariant(), " ") : "BEFORE";
        var body = match.Groups[7].Value.Trim();
        var writes = WritePattern().Matches(body).Select(m => Unquote(m.Groups[1].Value)).Distinct(StringComparer.OrdinalIgnoreCase).ToList();
        return new(name, table, timing, match.Groups[2].Value.ToUpperInvariant(), match.Groups[3].Success ? Spaces().Replace(match.Groups[3].Value.Trim(), " ") : "",
            match.Groups[5].Success, match.Groups[6].Success ? match.Groups[6].Value.Trim() : "", body, writes, sql);
    }

    /// <summary>The SELECT a view stands for: everything after the first AS in its CREATE VIEW statement.</summary>
    public static string ViewSelect(string sql) => ViewBodyPattern().Match(sql) is { Success: true } m ? m.Groups[1].Value.Trim() : sql;

    /// <summary>Tables, views and triggers as a graph: a view points at what it reads, a trigger at its table and the tables its body writes.</summary>
    public static Figure Graph(Reading reading, double width, double height)
    {
        var nodes = new List<Figures.GraphNode>();
        var edges = new List<Figures.GraphEdge>();
        var names = new HashSet<string>(StringComparer.Ordinal);
        void Node(string id, string label, int group) { if (names.Add(id)) nodes.Add(new(id, label, group)); }
        foreach (var v in reading.Views)
        {
            Node(v.Name, v.Name, 1);
            foreach (var t in v.Through) { Node(t, t, 1); edges.Add(new(v.Name, t, $"{v.Name} reads {t}")); }
            foreach (var t in v.Reads) { Node(t, t, 0); edges.Add(new(v.Name, t, $"{v.Name} reads {t}")); }
        }
        foreach (var t in reading.Triggers)
        {
            Node("trigger:" + t.Name, t.Name, 2);
            Node(t.Table, t.Table, reading.Views.Any(v => v.Name == t.Table) ? 1 : 0);
            edges.Add(new("trigger:" + t.Name, t.Table, $"{t.Name}: {t.Timing} {t.Event} on {t.Table}".Trim()));
            foreach (var w in t.Writes) { Node(w, w, 0); edges.Add(new("trigger:" + t.Name, w, $"{t.Name} writes {w}")); }
        }
        if (nodes.Count == 0) return new(width, 40, [new("Text", 12, 12, 0, 0, "muted", "This file has no triggers or views.")]);
        return Figures.Graph(nodes, edges, width, height);
    }

    public static InsightReport Report(Reading reading)
    {
        var facts = ServerFacts.Kept(
            ("Triggers", reading.Triggers.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Views", reading.Views.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("BEFORE / AFTER / INSTEAD OF", reading.Triggers.Count == 0 ? "" :
                $"{reading.Triggers.Count(t => t.Timing == "BEFORE"):N0} / {reading.Triggers.Count(t => t.Timing == "AFTER"):N0} / {reading.Triggers.Count(t => t.Timing == "INSTEAD OF"):N0}"),
            ("Views SQLite couldn't prepare", reading.Views.Count(v => v.Problem.Length > 0) is var broken and > 0 ? broken.ToString("N0", CultureInfo.InvariantCulture) : ""));
        var triggers = ServerFacts.Table("Trigger", "Timing", "Event", "Table", "For each row", "When", "Writes", "Body");
        foreach (var t in reading.Triggers)
            triggers.Rows.Add(t.Name, t.Timing, t.Event + (t.Columns.Length > 0 ? " OF " + t.Columns : ""), t.Table, t.ForEachRow ? "Yes" : "Implied",
                t.When, string.Join(", ", t.Writes), Spaces().Replace(t.Body, " "));
        var views = ServerFacts.Table("View", "Reads tables", "Through views", "Definition", "Problem");
        foreach (var v in reading.Views)
            views.Rows.Add(v.Name, string.Join(", ", v.Reads), string.Join(", ", v.Through), Spaces().Replace(v.Select, " "), v.Problem);
        return new InsightReport(facts, Graph(reading, 860, 300),
            reading.Triggers.Count + reading.Views.Count == 0 ? "" :
                "Tables are green, views blue and triggers orange. A view points at the tables it reads; a trigger at the table it fires on and any tables its body writes.",
        [
            new("Triggers", reading.Triggers.Count == 0 ? "This file has no triggers." :
                "Each trigger's timing (BEFORE unless it says otherwise), the event and table that fire it, its WHEN condition and its body. SQLite triggers always run for each row.", triggers),
            new("Views", reading.Views.Count == 0 ? "This file has no views." :
                "Each view's SELECT and the tables it reads, as SQLite reported them while preparing a read of the view.", views)
        ]);
    }
}
