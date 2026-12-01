using System.Globalization;

namespace DbCowboy;

/// <summary>
/// R*Tree tables in a SQLite file (README, SQLite R*Tree): virtual tables made with USING rtree or rtree_i32, their
/// dimensions read from the CREATE statement, and their entries drawn as boxes on two of the dimensions so coverage and
/// overlap show. Reading the entries needs R*Tree compiled into this SQLite build; the definitions don't.
/// </summary>
internal static class SqliteRtree
{
    /// <summary>A table: its id column, one min and max column per dimension, and auxiliary (+) columns.</summary>
    public sealed record Table(string Name, string Module, string Id, IReadOnlyList<(string Min, string Max)> Dimensions,
        IReadOnlyList<string> Auxiliary, long Rows, string Problem);

    public sealed record Entry(long Id, double[] Min, double[] Max);

    public sealed class Reading
    {
        public bool Compiled { get; set; }
        public List<Table> Tables { get; } = [];
        public Table? Chosen { get; set; }
        public int X { get; set; }
        public int Y { get; set; } = 1;
        public List<Entry> Entries { get; } = [];
        public bool Truncated { get; set; }
    }

    public const int EntryLimit = 500;

    /// <summary>The arguments inside USING rtree(…), split at the top-level commas.</summary>
    public static List<string> Arguments(string sql)
    {
        var result = new List<string>();
        int start = sql.IndexOf('(', Math.Max(0, sql.IndexOf("USING", StringComparison.OrdinalIgnoreCase)));
        if (start < 0) return result;
        int depth = 0, from = start + 1;
        char quote = '\0';
        for (int i = start + 1; i < sql.Length; i++)
        {
            char c = sql[i];
            if (quote != '\0') { if (c == quote) quote = '\0'; continue; }
            if (c is '"' or '\'' or '`') quote = c;
            else if (c == '[') quote = ']';
            else if (c == '(') depth++;
            else if (c == ')' && depth-- == 0) { result.Add(sql[from..i].Trim()); return result; }
            else if (c == ',' && depth == 0) { result.Add(sql[from..i].Trim()); from = i + 1; }
        }
        return result;
    }

    /// <summary>A column name without its quotes.</summary>
    public static string Unquote(string name)
    {
        name = name.Trim();
        if (name.Length >= 2 && name[0] is '"' or '`' or '\'' && name[^1] == name[0]) return name[1..^1].Replace(new string(name[0], 2), name[0].ToString());
        if (name.Length >= 2 && name[0] == '[' && name[^1] == ']') return name[1..^1];
        return name.Split((char[])[' ', '\t', '\n', '\r'], StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? name;
    }

    /// <summary>Reads a table's columns from its CREATE VIRTUAL TABLE statement.</summary>
    public static Table Parse(string name, string module, string sql)
    {
        var arguments = Arguments(sql);
        var plain = arguments.Where(a => !a.StartsWith('+')).Select(Unquote).ToList();
        var auxiliary = arguments.Where(a => a.StartsWith('+')).Select(a => Unquote(a[1..])).ToList();
        var dimensions = new List<(string, string)>();
        for (int i = 1; i + 1 < plain.Count; i += 2) dimensions.Add((plain[i], plain[i + 1]));
        var problem = plain.Count < 3 || plain.Count % 2 == 0 ? "The definition doesn't have an id and min and max pairs." : "";
        return new Table(name, module, plain.FirstOrDefault() ?? "id", dimensions, auxiliary, -1, problem);
    }

    /// <summary>The span of each axis over all entries, widened a little when every entry has the same value.</summary>
    static (double Low, double High) Span(IEnumerable<Entry> entries, Func<Entry, double> low, Func<Entry, double> high)
    {
        double a = entries.Min(low), b = entries.Max(high);
        if (b - a <= 0) { var pad = Math.Abs(a) > 0 ? Math.Abs(a) * .05 : 1; a -= pad; b += pad; }
        return (a, b);
    }

    /// <summary>
    /// On the two drawn dimensions: pairs of entries whose boxes overlap, the share of the bounding box the boxes
    /// cover, and the share of that covered area where two or more boxes overlap (counted on a 200 × 200 grid).
    /// </summary>
    public static (long Pairs, double Coverage, double Overlapped) Overlap(IReadOnlyList<Entry> entries, int x, int y)
    {
        if (entries.Count == 0) return (0, 0, 0);
        long pairs = 0;
        for (int i = 0; i < entries.Count; i++)
            for (int j = i + 1; j < entries.Count; j++)
            {
                var a = entries[i]; var b = entries[j];
                if (a.Min[x] < b.Max[x] && b.Min[x] < a.Max[x] && a.Min[y] < b.Max[y] && b.Min[y] < a.Max[y]) pairs++;
            }
        const int cells = 200;
        var (x0, x1) = Span(entries, e => e.Min[x], e => e.Max[x]);
        var (y0, y1) = Span(entries, e => e.Min[y], e => e.Max[y]);
        var count = new byte[cells, cells];
        int Cell(double value, double low, double high) => Math.Clamp((int)Math.Floor((value - low) / (high - low) * cells), 0, cells - 1);
        foreach (var e in entries)
        {
            // A cell counts when its centre lies inside the box.
            int ax = Cell(e.Min[x], x0, x1), bx = Cell(e.Max[x], x0, x1), ay = Cell(e.Min[y], y0, y1), by = Cell(e.Max[y], y0, y1);
            for (int i = ax; i <= bx; i++)
            {
                double cx = x0 + (i + .5) / cells * (x1 - x0);
                if (cx < e.Min[x] || cx > e.Max[x]) continue;
                for (int j = ay; j <= by; j++)
                {
                    double cy = y0 + (j + .5) / cells * (y1 - y0);
                    if (cy >= e.Min[y] && cy <= e.Max[y] && count[i, j] < 2) count[i, j]++;
                }
            }
        }
        long covered = 0, overlapped = 0;
        foreach (var c in count) { if (c > 0) covered++; if (c > 1) overlapped++; }
        return (pairs, (double)covered / (cells * cells), covered > 0 ? (double)overlapped / covered : 0);
    }

    /// <summary>
    /// The entries as boxes on dimensions x and y (an entry of a one-dimensional table gets its own row): each box
    /// filled lightly, the parts where boxes overlap filled copper, and every box outlined, so coverage and overlap show.
    /// </summary>
    public static Figure Boxes(IReadOnlyList<Entry> entries, Table table, int x, int y, double width, double height)
    {
        var marks = new List<FigureMark>();
        if (entries.Count == 0) return new(width, 40, [new("Text", 12, 12, 0, 0, "muted", "This R*Tree table has no entries.")]);
        bool single = table.Dimensions.Count == 1;
        double Low(Entry e, int axis, int index) => single && axis == 1 ? index : e.Min[axis];
        double High(Entry e, int axis, int index) => single && axis == 1 ? index + .7 : e.Max[axis];
        int yAxis = single ? 1 : y;
        var indexed = entries.Select((e, i) => (e, i)).ToList();
        double x0 = indexed.Min(p => Low(p.e, x, p.i)), x1 = indexed.Max(p => High(p.e, x, p.i));
        double y0 = indexed.Min(p => Low(p.e, yAxis, p.i)), y1 = indexed.Max(p => High(p.e, yAxis, p.i));
        if (x1 - x0 <= 0) { x0 -= 1; x1 += 1; }
        if (y1 - y0 <= 0) { y0 -= 1; y1 += 1; }
        const double left = 70, top = 8, bottom = 26, right = 12;
        double plotWidth = width - left - right, plotHeight = height - top - bottom;
        double Px(double v) => left + (v - x0) / (x1 - x0) * plotWidth;
        double Py(double v) => top + plotHeight - (v - y0) / (y1 - y0) * plotHeight;
        (double X, double Y, double W, double H) Box(Entry e, int i)
        {
            double ax = Px(Low(e, x, i)), bx = Px(High(e, x, i)), ay = Py(High(e, yAxis, i)), by = Py(Low(e, yAxis, i));
            double w = Math.Max(3, bx - ax), h = Math.Max(3, by - ay);
            return (Math.Min(ax, left + plotWidth - w), Math.Min(ay, top + plotHeight - h), w, h);
        }
        marks.Add(new("Rect", left, top, plotWidth, plotHeight, "track"));
        var (xMin, xMax) = table.Dimensions[x];
        string Tip(Entry e) => $"id {e.Id} · " + string.Join(" · ", table.Dimensions.Select((d, k) => $"{d.Min}–{d.Max} {Number(e.Min[k])} to {Number(e.Max[k])}"));
        foreach (var (e, i) in indexed)
        {
            var b = Box(e, i);
            marks.Add(new("Rect", b.X, b.Y, b.W, b.H, "soft", Key: e.Id.ToString(CultureInfo.InvariantCulture), Tip: Tip(e)));
        }
        // Overlaps, at most 400 of them, drawn over the fills.
        int drawn = 0;
        for (int i = 0; i < indexed.Count && drawn < 400; i++)
            for (int j = i + 1; j < indexed.Count && drawn < 400; j++)
            {
                var a = Box(indexed[i].e, i); var c = Box(indexed[j].e, j);
                var tip = $"ids {indexed[i].e.Id} and {indexed[j].e.Id} overlap";
                double ox = Math.Max(a.X, c.X), ow = Math.Min(a.X + a.W, c.X + c.W) - ox;
                if (single)
                {
                    // Ranges on their own rows: mark the shared stretch on both rows.
                    if (indexed[i].e.Min[x] >= indexed[j].e.Max[x] || indexed[j].e.Min[x] >= indexed[i].e.Max[x] || ow <= 0) continue;
                    marks.Add(new("Rect", ox, a.Y, ow, a.H, "accent", Tip: tip));
                    marks.Add(new("Rect", ox, c.Y, ow, c.H, "accent", Tip: tip));
                    drawn++;
                    continue;
                }
                double oy = Math.Max(a.Y, c.Y), oh = Math.Min(a.Y + a.H, c.Y + c.H) - oy;
                if (ow <= 0 || oh <= 0) continue;
                marks.Add(new("Rect", ox, oy, ow, oh, "accent", Tip: tip));
                drawn++;
            }
        foreach (var (e, i) in indexed)
        {
            var b = Box(e, i);
            var role = Figures.Series((int)(Math.Abs(e.Id) % 6));
            marks.Add(new("Line", b.X, b.Y, b.W, 0, role));
            marks.Add(new("Line", b.X, b.Y + b.H, b.W, 0, role));
            marks.Add(new("Line", b.X, b.Y, 0, b.H, role));
            marks.Add(new("Line", b.X + b.W, b.Y, 0, b.H, role));
        }
        marks.Add(new("Text", left, top + plotHeight + 6, 120, 0, "muted", Number(x0), Size: 11));
        marks.Add(new("Text", left + plotWidth - 120, top + plotHeight + 6, 120, 0, "muted", Number(x1), Size: 11));
        marks.Add(new("Label", left + plotWidth / 2 - 150, top + plotHeight + 6, 300, 0, "ink", $"{xMin} – {xMax}", Size: 11));
        marks.Add(new("Text", 0, top, left - 6, 0, "muted", single ? "" : Number(y1), Size: 11));
        marks.Add(new("Text", 0, top + plotHeight - 14, left - 6, 0, "muted", single ? "" : Number(y0), Size: 11));
        marks.Add(new("Text", 0, top + plotHeight / 2 - 7, left - 6, 0, "ink", single ? "entries" : $"{table.Dimensions[y].Min}–{table.Dimensions[y].Max}", Size: 11));
        return new(width, height, marks);
    }

    static string Number(double value) => value.ToString(Math.Abs(value) >= 1000 || value == Math.Floor(value) ? "0.##" : "0.####", CultureInfo.InvariantCulture);

    public static InsightReport Report(Reading reading)
    {
        var chosen = reading.Chosen;
        var overlap = chosen is not null && reading.Entries.Count > 0 && chosen.Dimensions.Count >= 2
            ? Overlap(reading.Entries, reading.X, reading.Y) : ((long, double, double)?)null;
        var facts = ServerFacts.Kept(
            ("R*Tree tables", reading.Tables.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("R*Tree in this build", reading.Compiled ? "Yes" : "No"),
            ("Shown", chosen?.Name),
            ("Dimensions", chosen is null ? "" : chosen.Dimensions.Count.ToString(CultureInfo.InvariantCulture) + (chosen.Module == "rtree_i32" ? " (32-bit integers)" : " (32-bit floats)")),
            ("Drawn on", chosen is { Dimensions.Count: >= 2 } ? $"{chosen.Dimensions[reading.X].Min}–{chosen.Dimensions[reading.X].Max} across, {chosen.Dimensions[reading.Y].Min}–{chosen.Dimensions[reading.Y].Max} up" : ""),
            ("Entries", chosen is null || chosen.Rows < 0 ? "" : chosen.Rows.ToString("N0", CultureInfo.InvariantCulture) + (reading.Truncated ? $" (the first {EntryLimit:N0} drawn)" : "")),
            ("Overlapping pairs", overlap is { } o ? o.Item1.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Coverage", overlap is { } p ? $"{p.Item2:P0} of the bounding box" + (p.Item2 > 0 ? $", {p.Item3:P0} of that overlapped" : "") : ""));
        var tables = ServerFacts.Table("Table", "Module", "Dimensions", "Columns", "Auxiliary columns", "Entries", "Note");
        foreach (var t in reading.Tables)
            tables.Rows.Add(t.Name, t.Module, t.Dimensions.Count.ToString(CultureInfo.InvariantCulture),
                string.Join(", ", new[] { t.Id }.Concat(t.Dimensions.SelectMany(d => new[] { d.Min, d.Max }))), string.Join(", ", t.Auxiliary),
                t.Rows < 0 ? "" : t.Rows.ToString("N0", CultureInfo.InvariantCulture), t.Problem);
        var entries = ServerFacts.Table(["Id", .. chosen?.Dimensions.SelectMany(d => new[] { d.Min, d.Max }) ?? []]);
        foreach (var e in reading.Entries)
            entries.Rows.Add([e.Id.ToString(CultureInfo.InvariantCulture), .. e.Min.Zip(e.Max).SelectMany(p => new[] { Number(p.First), Number(p.Second) })]);
        string caption = reading.Tables.Count == 0 ? "This file has no R*Tree tables. They are made with CREATE VIRTUAL TABLE … USING rtree(id, minX, maxX, minY, maxY)."
            : !reading.Compiled ? "This SQLite build has no R*Tree module, so the entries can't be read here. The definitions are listed."
            : chosen is null ? "Choose an R*Tree table."
            : chosen.Problem.Length > 0 ? chosen.Problem
            : chosen.Dimensions.Count == 1 ? "Each entry is a range on its own row. Where ranges overlap the boxes are copper."
            : "Each entry is a box on the two dimensions drawn. Light fill shows what the boxes cover; copper shows where two or more overlap." +
              (chosen.Dimensions.Count > 2 ? " Choose other dimensions to see the rest." : "");
        return new InsightReport(facts, chosen is null || !reading.Compiled || chosen.Problem.Length > 0 ? null : Boxes(reading.Entries, chosen, reading.X, reading.Y, 860, 320), caption,
        [
            new("Entries", chosen is null ? "Choose an R*Tree table." : $"Entries in id order, the first {EntryLimit:N0} at most. R*Tree keeps 32-bit values, so stored bounds can be slightly wider than what was inserted.", entries),
            new("R*Tree tables", "R*Tree tables and their columns, from their CREATE VIRTUAL TABLE statements.", tables)
        ]);
    }
}
