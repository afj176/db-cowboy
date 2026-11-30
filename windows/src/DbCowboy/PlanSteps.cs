using System.Data;
using System.Globalization;
using System.Text.Json;

namespace DbCowboy;

/// <summary>
/// One step of a query plan in the order the engine runs it, the same shape for every engine so one view can draw
/// them. Rows and cost are the engine's own estimates and may be missing.
/// </summary>
public sealed record PlanStep(int Depth, string Label, string Detail, double? Rows, double? Cost, bool FullScan, string Note = "");

/// <summary>Turns each engine's own plan output into <see cref="PlanStep"/>s.</summary>
public static class PlanSteps
{
    /// <summary>
    /// MySQL and MariaDB <c>EXPLAIN FORMAT=JSON</c>. Tables are reported as scans or lookups by their access type, and
    /// sorts, grouping, unions and subqueries wrap the steps they contain.
    /// </summary>
    public static IReadOnlyList<PlanStep> MySql(string json)
    {
        using var document = JsonDocument.Parse(json);
        var steps = new List<PlanStep>();
        Walk(document.RootElement, 0, steps);
        return steps;
    }

    static string Text(JsonElement value, string name) =>
        value.TryGetProperty(name, out var member) ? member.ValueKind switch
        {
            JsonValueKind.String => member.GetString() ?? "",
            JsonValueKind.Number => member.GetRawText(),
            JsonValueKind.True => "true",
            _ => ""
        } : "";

    static double? Number(JsonElement value, string name) =>
        double.TryParse(Text(value, name), NumberStyles.Float, CultureInfo.InvariantCulture, out var number) ? number : null;

    static void Walk(JsonElement node, int depth, List<PlanStep> steps)
    {
        if (node.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in node.EnumerateArray()) Walk(item, depth, steps);
            return;
        }
        if (node.ValueKind != JsonValueKind.Object) return;
        foreach (var property in node.EnumerateObject())
        {
            var value = property.Value;
            switch (property.Name)
            {
                case "query_block":
                    var cost = value.TryGetProperty("cost_info", out var info) ? Number(info, "query_cost") : Number(value, "cost");
                    steps.Add(new PlanStep(depth, $"Query block {Text(value, "select_id")}".Trim(), "", null, cost, false));
                    Walk(value, depth + 1, steps);
                    break;
                case "table":
                    steps.Add(Table(value, depth));
                    Walk(value, depth + 1, steps);
                    break;
                case "nested_loop":
                    steps.Add(new PlanStep(depth, "Nested loop join", "", null, null, false));
                    Walk(value, depth + 1, steps);
                    break;
                case "ordering_operation" or "filesort":
                    var filesort = Text(value, "using_filesort") == "true" || property.Name == "filesort";
                    steps.Add(new PlanStep(depth, "Sort", filesort ? "Sorted in memory or on disk (filesort)" : "Read in index order", null, null, false));
                    Walk(value, depth + 1, steps);
                    break;
                case "grouping_operation":
                    steps.Add(new PlanStep(depth, "Group", Text(value, "using_temporary_table") == "true" ? "Uses a temporary table" : "", null, null, false));
                    Walk(value, depth + 1, steps);
                    break;
                case "duplicates_removal":
                    steps.Add(new PlanStep(depth, "Remove duplicates", "", null, null, false));
                    Walk(value, depth + 1, steps);
                    break;
                case "temporary_table":
                    steps.Add(new PlanStep(depth, "Temporary table", "", null, null, false));
                    Walk(value, depth + 1, steps);
                    break;
                case "union_result":
                    steps.Add(new PlanStep(depth, "Union", Text(value, "table_name"), null, null, false));
                    Walk(value, depth + 1, steps);
                    break;
                case "materialized_from_subquery":
                    steps.Add(new PlanStep(depth, "Materialized subquery", "", null, null, false));
                    Walk(value, depth + 1, steps);
                    break;
                case "attached_subqueries" or "optimized_away_subqueries" or "subqueries" or "query_specifications" or "read_sorted_file" or "windowing":
                    Walk(value, depth, steps);
                    break;
            }
        }
    }

    static PlanStep Table(JsonElement table, int depth)
    {
        var access = Text(table, "access_type");
        var label = access switch
        {
            "ALL" => "Full table scan",
            "index" => "Full index scan",
            "range" => "Index range scan",
            "ref" or "eq_ref" or "ref_or_null" or "const" or "system" or "unique_subquery" or "index_subquery" => "Index lookup",
            "fulltext" => "Full-text search",
            "index_merge" => "Index merge",
            "" => "Table",
            _ => access
        };
        var name = Text(table, "table_name");
        var key = Text(table, "key");
        var detail = string.Join(" · ", new[] { name, key.Length > 0 ? $"key {key}" : "" }.Where(part => part.Length > 0));
        var rows = Number(table, "rows_examined_per_scan") ?? Number(table, "rows");
        double? cost = table.TryGetProperty("cost_info", out var info) ? Number(info, "prefix_cost") : null;
        var condition = Text(table, "attached_condition");
        return new PlanStep(depth, label, detail, rows, cost, access == "ALL",
            condition.Length > 0 ? "Filter: " + (condition.Length > 160 ? condition[..160] + "…" : condition) : "");
    }

    /// <summary>Plain facts about a plan: which tables are read in full, and how many steps use an index.</summary>
    public static IEnumerable<string> Summary(IReadOnlyList<PlanStep> steps)
    {
        var scans = steps.Where(step => step.FullScan).Select(step => step.Detail.Split(" · ")[0]).Distinct().ToArray();
        yield return scans.Length == 0 ? "No full scans." : $"Full scans: {string.Join(", ", scans)}.";
        var lookups = steps.Count(step => step.Label is "Index lookup" or "Index range scan");
        if (lookups > 0) yield return $"{lookups:N0} {(lookups == 1 ? "step uses" : "steps use")} an index to find rows.";
    }

    /// <summary>
    /// SQLite <c>EXPLAIN QUERY PLAN</c> rows (id, parent, notused, detail). Parents give the depth; a SCAN without an
    /// index is a full table scan.
    /// </summary>
    public static IReadOnlyList<PlanStep> Sqlite(DataTable table)
    {
        var steps = new List<PlanStep>();
        var depth = new Dictionary<long, int>();
        if (!table.Columns.Contains("id") || !table.Columns.Contains("parent") || !table.Columns.Contains("detail")) return steps;
        foreach (DataRow row in table.Rows)
        {
            long id = Convert.ToInt64(row["id"], CultureInfo.InvariantCulture), parent = Convert.ToInt64(row["parent"], CultureInfo.InvariantCulture);
            var level = depth.TryGetValue(parent, out var above) ? above + 1 : 0;
            depth[id] = level;
            var detail = Convert.ToString(row["detail"], CultureInfo.InvariantCulture) ?? "";
            steps.Add(SqliteStep(level, detail));
        }
        return steps;
    }

    internal static PlanStep SqliteStep(int depth, string detail)
    {
        bool scan = detail.StartsWith("SCAN ", StringComparison.Ordinal);
        bool index = detail.Contains(" USING ", StringComparison.Ordinal) && detail.Contains("INDEX", StringComparison.Ordinal);
        var label = scan && !index ? "Full table scan"
            : scan ? "Full index scan"
            : detail.StartsWith("SEARCH ", StringComparison.Ordinal) ? "Index lookup"
            : detail.StartsWith("USE TEMP B-TREE", StringComparison.Ordinal) ? "Sort with a temporary b-tree"
            : detail.StartsWith("CO-ROUTINE", StringComparison.Ordinal) ? "Co-routine"
            : detail.StartsWith("MATERIALIZE", StringComparison.Ordinal) ? "Materialize"
            : detail.StartsWith("COMPOUND", StringComparison.Ordinal) || detail.Contains("UNION", StringComparison.Ordinal) ? "Compound query"
            : detail.Contains("SUBQUERY", StringComparison.Ordinal) ? "Subquery"
            : "Step";
        return new PlanStep(depth, label, detail, null, null, scan && !index && !detail.Contains("VIRTUAL TABLE", StringComparison.Ordinal));
    }
}
