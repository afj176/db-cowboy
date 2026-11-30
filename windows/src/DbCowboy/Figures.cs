using System.Data;
using System.Globalization;

namespace DbCowboy;

/// <summary>
/// One mark of a drawn figure. Rect and Dot fill the box at (X, Y) of size W × H; Line runs from (X, Y) to
/// (X + W, Y + H); Text starts at (X, Y) with its top there, clipped to W when W is set; Label is Text centred in W.
/// Role names a theme colour rather than a fixed one, so
/// the same figure draws in light and dark: ink, muted, line, accent, teal, soft, warn, or series:N. A mark with a
/// Key can be clicked; the view reports the key.
/// </summary>
public sealed record FigureMark(string Kind, double X, double Y, double W, double H, string Role,
    string Text = "", string Key = "", string Tip = "", double Size = 12, bool Bold = false);

public sealed record Figure(double Width, double Height, IReadOnlyList<FigureMark> Marks);

/// <summary>A report the insight pane shows: facts, an optional figure, and tables in named sections.</summary>
public sealed record InsightReport(IReadOnlyList<ServerFact> Facts, Figure? Figure, string FigureCaption, IReadOnlyList<InsightSection> Sections);

public sealed record InsightSection(string Title, string Note, DataTable Table);

/// <summary>Pure layouts shared by the engine views: treemap, bar rows, timeline and graph.</summary>
public static class Figures
{
    public sealed record Tile(string Label, double Value, string Role, string Key = "", string Tip = "");

    public static string Series(int index) => "series:" + index.ToString(CultureInfo.InvariantCulture);

    static string Percent(double share) => (share * 100).ToString(share >= .1 ? "0" : "0.#", CultureInfo.InvariantCulture) + "%";

    /// <summary>
    /// A squarified treemap: each tile's area is its share of the total, tiles stay close to square, and the largest
    /// come first (top left). Tiles too small to label still get a tooltip.
    /// </summary>
    public static Figure Treemap(IReadOnlyList<Tile> tiles, double width, double height)
    {
        var marks = new List<FigureMark>();
        var items = tiles.Where(tile => tile.Value > 0).OrderByDescending(tile => tile.Value).ToList();
        double total = items.Sum(tile => tile.Value);
        if (total <= 0) return new(width, height, [new("Text", 12, 12, 0, 0, "muted", "Nothing to draw.")]);
        foreach (var (tile, x, y, w, h) in Squarify(items, total, 0, 0, width, height))
        {
            var share = tile.Value / total;
            var tip = (tile.Tip.Length > 0 ? tile.Tip : tile.Label) + " · " + Percent(share);
            marks.Add(new("Rect", x + 1, y + 1, Math.Max(0, w - 2), Math.Max(0, h - 2), tile.Role, Key: tile.Key, Tip: tip));
            if (w >= 64 && h >= 34)
            {
                marks.Add(new("Text", x + 8, y + 6, w - 16, 0, "on", tile.Label, tile.Key, tip, 12, true));
                marks.Add(new("Text", x + 8, y + 22, w - 16, 0, "on", Percent(share), tile.Key, tip, 11));
            }
            else if (w >= 40 && h >= 18) marks.Add(new("Text", x + 4, y + 3, w - 8, 0, "on", tile.Label, tile.Key, tip, 10));
        }
        return new(width, height, marks);
    }

    /// <summary>The tile rectangles of a squarified treemap, in the order of <paramref name="items"/>.</summary>
    public static List<(Tile Tile, double X, double Y, double W, double H)> Squarify(List<Tile> items, double total, double x, double y, double w, double h)
    {
        var placed = new List<(Tile, double, double, double, double)>();
        double scale = w * h / total;
        int start = 0;
        while (start < items.Count)
        {
            double side = Math.Min(w, h);
            int end = start + 1;
            double Worst(int from, int to)
            {
                double sum = 0, max = 0, min = double.MaxValue;
                for (int i = from; i < to; i++) { var area = items[i].Value * scale; sum += area; max = Math.Max(max, area); min = Math.Min(min, area); }
                return Math.Max(side * side * max / (sum * sum), sum * sum / (side * side * min));
            }
            while (end < items.Count && Worst(start, end + 1) <= Worst(start, end)) end++;
            double rowArea = 0;
            for (int i = start; i < end; i++) rowArea += items[i].Value * scale;
            if (w >= h)
            {
                double column = side > 0 ? rowArea / h : 0, top = y;
                for (int i = start; i < end; i++)
                {
                    double cell = column > 0 ? items[i].Value * scale / column : 0;
                    placed.Add((items[i], x, top, column, cell));
                    top += cell;
                }
                x += column; w -= column;
            }
            else
            {
                double band = side > 0 ? rowArea / w : 0, left = x;
                for (int i = start; i < end; i++)
                {
                    double cell = band > 0 ? items[i].Value * scale / band : 0;
                    placed.Add((items[i], left, y, cell, band));
                    left += cell;
                }
                y += band; h -= band;
            }
            start = end;
        }
        return placed;
    }

    public sealed record Segment(double Share, string Role, string Tip);
    public sealed record BarRow(string Label, IReadOnlyList<Segment> Segments, string Right, string Key = "", string Tip = "");

    /// <summary>
    /// One row per item: its label, a bar split into segments (each a share of the full width), and a figure at the
    /// right. Used for the MongoDB schema map and for ranked lists such as the slowest statements.
    /// </summary>
    public static Figure Bars(IReadOnlyList<BarRow> rows, double width, double labelWidth = 200, double rightWidth = 110)
    {
        const double rowHeight = 26, top = 6;
        var marks = new List<FigureMark>();
        double barLeft = labelWidth + 12, barWidth = Math.Max(60, width - barLeft - rightWidth - 12);
        for (int i = 0; i < rows.Count; i++)
        {
            var row = rows[i];
            double y = top + i * rowHeight;
            var tip = row.Tip.Length > 0 ? row.Tip : row.Label;
            marks.Add(new("Text", 0, y + 4, labelWidth, 0, "ink", row.Label, row.Key, tip, 12));
            marks.Add(new("Rect", barLeft, y + 6, barWidth, 12, "track", Key: row.Key, Tip: tip));
            double x = barLeft;
            foreach (var segment in row.Segments)
            {
                double w = Math.Max(0, Math.Min(1, segment.Share)) * barWidth;
                if (w <= 0) continue;
                marks.Add(new("Rect", x, y + 6, w, 12, segment.Role, Key: row.Key, Tip: segment.Tip.Length > 0 ? segment.Tip : tip));
                x += w;
            }
            marks.Add(new("Text", barLeft + barWidth + 12, y + 4, rightWidth, 0, "muted", row.Right, row.Key, tip, 12));
        }
        return new(width, top * 2 + rows.Count * rowHeight, marks);
    }

    public sealed record TimelineEvent(string Lane, double Start, double End, string Label, string Role = "teal", string Key = "");

    /// <summary>
    /// Events on lanes against a shared time axis (microseconds), one lane per source. Each event is a bar from its
    /// start to its end, labelled in its tooltip.
    /// </summary>
    public static Figure Timeline(IReadOnlyList<TimelineEvent> events, double width, double labelWidth = 150)
    {
        const double laneHeight = 26, axis = 24;
        var marks = new List<FigureMark>();
        var lanes = events.Select(e => e.Lane).Distinct().ToList();
        double end = Math.Max(1, events.Count == 0 ? 1 : events.Max(e => Math.Max(e.Start, e.End)));
        double left = labelWidth + 12, span = Math.Max(60, width - left - 16);
        double X(double t) => left + t / end * span;
        for (int tick = 0; tick <= 4; tick++)
        {
            double t = end * tick / 4, x = X(t);
            marks.Add(new("Line", x, axis - 4, 0, lanes.Count * laneHeight + 6, "line"));
            marks.Add(new("Text", Math.Min(x, width - 60), 0, 60, 0, "muted", Micros(t), Size: 11));
        }
        for (int i = 0; i < lanes.Count; i++)
        {
            double y = axis + i * laneHeight;
            marks.Add(new("Text", 0, y + 5, labelWidth, 0, "ink", lanes[i], Size: 12));
            foreach (var e in events.Where(e => e.Lane == lanes[i]))
            {
                double x = X(e.Start), w = Math.Max(3, X(e.End) - x);
                marks.Add(new("Rect", x, y + 6, w, 14, e.Role, Key: e.Key, Tip: $"{e.Label} · at {Micros(e.Start)}" + (e.End > e.Start ? $", {Micros(e.End - e.Start)}" : "")));
            }
        }
        return new(width, axis + lanes.Count * laneHeight + 8, marks);
    }

    /// <summary>"850 µs", "12.4 ms" or "1.20 s".</summary>
    public static string Micros(double micros) =>
        micros >= 1_000_000 ? (micros / 1_000_000).ToString("0.00", CultureInfo.InvariantCulture) + " s"
        : micros >= 1000 ? (micros / 1000).ToString("0.#", CultureInfo.InvariantCulture) + " ms"
        : micros.ToString("0", CultureInfo.InvariantCulture) + " µs";

    public sealed record GraphNode(string Id, string Label, int Group, bool Center = false);
    public sealed record GraphEdge(string From, string To, string Label);

    /// <summary>
    /// Places a graph with a fixed number of force-directed steps from a deterministic start (rings by distance from
    /// the centre node), so the same graph always draws the same way. Returns positions in a unit square.
    /// </summary>
    public static Dictionary<string, (double X, double Y)> GraphLayout(IReadOnlyList<GraphNode> nodes, IReadOnlyList<GraphEdge> edges)
    {
        var position = new Dictionary<string, (double X, double Y)>();
        if (nodes.Count == 0) return position;
        var ids = nodes.Select(n => n.Id).ToHashSet();
        var links = edges.Where(e => ids.Contains(e.From) && ids.Contains(e.To) && e.From != e.To).ToList();
        var neighbors = nodes.ToDictionary(n => n.Id, _ => new List<string>());
        foreach (var e in links) { neighbors[e.From].Add(e.To); neighbors[e.To].Add(e.From); }
        var center = nodes.FirstOrDefault(n => n.Center)?.Id ?? nodes[0].Id;
        // Rings by breadth-first distance from the centre; unreachable nodes go on the outer ring.
        var depth = new Dictionary<string, int> { [center] = 0 };
        var queue = new Queue<string>([center]);
        while (queue.Count > 0)
        {
            var id = queue.Dequeue();
            foreach (var next in neighbors[id]) if (depth.TryAdd(next, depth[id] + 1)) queue.Enqueue(next);
        }
        int outer = depth.Values.Max() + 1;
        foreach (var n in nodes) depth.TryAdd(n.Id, outer);
        foreach (var ring in nodes.GroupBy(n => depth[n.Id]))
        {
            var members = ring.ToList();
            for (int i = 0; i < members.Count; i++)
            {
                double angle = 2 * Math.PI * i / members.Count + ring.Key * .5, radius = ring.Key * .18;
                position[members[i].Id] = (.5 + radius * Math.Cos(angle), .5 + radius * Math.Sin(angle));
            }
        }
        double k = Math.Sqrt(1.0 / nodes.Count) * .6;
        for (int step = 0; step < 220; step++)
        {
            double temperature = .08 * (1 - step / 220.0) + .002;
            var move = nodes.ToDictionary(n => n.Id, _ => (X: 0.0, Y: 0.0));
            for (int i = 0; i < nodes.Count; i++)
                for (int j = i + 1; j < nodes.Count; j++)
                {
                    var a = position[nodes[i].Id]; var b = position[nodes[j].Id];
                    double dx = a.X - b.X, dy = a.Y - b.Y, d = Math.Max(.01, Math.Sqrt(dx * dx + dy * dy)), f = k * k / d;
                    var ma = move[nodes[i].Id]; var mb = move[nodes[j].Id];
                    move[nodes[i].Id] = (ma.X + dx / d * f, ma.Y + dy / d * f);
                    move[nodes[j].Id] = (mb.X - dx / d * f, mb.Y - dy / d * f);
                }
            foreach (var e in links)
            {
                var a = position[e.From]; var b = position[e.To];
                double dx = a.X - b.X, dy = a.Y - b.Y, d = Math.Max(.01, Math.Sqrt(dx * dx + dy * dy)), f = d * d / k;
                var ma = move[e.From]; var mb = move[e.To];
                move[e.From] = (ma.X - dx / d * f, ma.Y - dy / d * f);
                move[e.To] = (mb.X + dx / d * f, mb.Y + dy / d * f);
            }
            foreach (var n in nodes)
            {
                if (n.Id == center) continue;
                var (mx, my) = move[n.Id];
                double length = Math.Max(1e-9, Math.Sqrt(mx * mx + my * my)), limit = Math.Min(length, temperature);
                var p = position[n.Id];
                position[n.Id] = (Math.Clamp(p.X + mx / length * limit, 0, 1), Math.Clamp(p.Y + my / length * limit, 0, 1));
            }
            position[center] = (.5, .5);
        }
        return position;
    }

    /// <summary>A graph drawn from <see cref="GraphLayout"/>: edges as lines, nodes as dots coloured by group.</summary>
    public static Figure Graph(IReadOnlyList<GraphNode> nodes, IReadOnlyList<GraphEdge> edges, double width, double height, string? selected = null)
    {
        var marks = new List<FigureMark>();
        var at = GraphLayout(nodes, edges);
        const double pad = 60;
        (double X, double Y) P(string id) => (pad + at[id].X * (width - 2 * pad), pad / 2 + at[id].Y * (height - pad * 1.5));
        foreach (var e in edges)
        {
            if (!at.ContainsKey(e.From) || !at.ContainsKey(e.To) || e.From == e.To) continue;
            var (x1, y1) = P(e.From); var (x2, y2) = P(e.To);
            marks.Add(new("Line", x1, y1, x2 - x1, y2 - y1, "strong", Tip: e.Label));
        }
        foreach (var n in nodes)
        {
            var (x, y) = P(n.Id);
            double r = n.Center ? 11 : 8;
            if (n.Id == selected) marks.Add(new("Dot", x - r - 4, y - r - 4, 2 * r + 8, 2 * r + 8, "ring", Key: n.Id, Tip: n.Id));
            marks.Add(new("Dot", x - r, y - r, 2 * r, 2 * r, n.Center ? "accent" : Series(n.Group), Key: n.Id, Tip: n.Id));
            marks.Add(new("Label", x - 60, y + r + 3, 120, 0, "ink", n.Label, n.Id, n.Id, 11, n.Center));
        }
        return new(width, height, marks);
    }
}
