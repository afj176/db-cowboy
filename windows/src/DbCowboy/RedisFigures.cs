using System.Globalization;

namespace DbCowboy;

/// <summary>
/// The figure layouts only the Redis views draw: sparklines for the live server card, a line chart for latency
/// history, a histogram of sorted set scores, a scatter of geo set coordinates (plain axes, no map tiles), a grid of
/// bitmap bits and the cluster's slot map. Pure layout, drawn by the shared figure view.
/// </summary>
internal static class RedisFigures
{
    static string Number(double value) =>
        double.IsNaN(value) ? "" : Math.Abs(value) >= 100 || value == Math.Floor(value)
            ? value.ToString("#,0.##", CultureInfo.InvariantCulture) : value.ToString("0.###", CultureInfo.InvariantCulture);

    public sealed record Spark(string Label, IReadOnlyList<double> Values, string Now, string Role, string Tip = "");

    /// <summary>
    /// One row per measure: its name, a line through its recent values scaled to the row's own range, and the latest
    /// value at the right. A row with one value draws a dot.
    /// </summary>
    public static Figure Sparklines(IReadOnlyList<Spark> rows, double width, double labelWidth = 170, double nowWidth = 150)
    {
        const double rowHeight = 40, top = 4;
        var marks = new List<FigureMark>();
        double left = labelWidth + 12, span = Math.Max(80, width - left - nowWidth - 12);
        for (int r = 0; r < rows.Count; r++)
        {
            var row = rows[r];
            double y = top + r * rowHeight, bottom = y + rowHeight - 10, height = rowHeight - 16;
            var tip = row.Tip.Length > 0 ? row.Tip : $"{row.Label}: {row.Now}";
            marks.Add(new("Text", 0, y + 10, labelWidth, 0, "ink", row.Label, Tip: tip, Size: 12));
            marks.Add(new("Line", left, bottom, span, 0, "line"));
            var values = row.Values.Where(double.IsFinite).ToList();
            if (values.Count > 0)
            {
                double low = values.Min(), high = values.Max();
                if (high - low < 1e-9) { low -= 1; high += 1; }
                double X(int i) => left + (values.Count == 1 ? span : span * i / (values.Count - 1));
                double Y(double v) => bottom - (v - low) / (high - low) * height;
                for (int i = 1; i < values.Count; i++)
                    marks.Add(new("Line", X(i - 1), Y(values[i - 1]), X(i) - X(i - 1), Y(values[i]) - Y(values[i - 1]), row.Role));
                marks.Add(new("Dot", X(values.Count - 1) - 3, Y(values[^1]) - 3, 6, 6, row.Role, Tip: tip));
            }
            marks.Add(new("Text", left + span + 12, y + 10, nowWidth, 0, "ink", row.Now, Tip: tip, Size: 12, Bold: true));
        }
        return new(width, top * 2 + rows.Count * rowHeight, marks);
    }

    public sealed record Series(string Name, IReadOnlyList<(double X, double Y)> Points, string Role);

    /// <summary>
    /// Lines against a shared time axis (X in Unix seconds) and value axis from zero, one per series, with a dot on
    /// each sample and a legend under the plot.
    /// </summary>
    public static Figure Lines(IReadOnlyList<Series> series, double width, double height, string unit)
    {
        var marks = new List<FigureMark>();
        const double left = 64, right = 16, top = 10, legend = 26;
        double bottom = height - legend - 22, plotWidth = Math.Max(60, width - left - right);
        var points = series.SelectMany(s => s.Points).ToList();
        if (points.Count == 0) return new(width, 40, [new("Text", 12, 12, 0, 0, "muted", "Nothing to draw.")]);
        double x0 = points.Min(p => p.X), x1 = points.Max(p => p.X), y1 = Math.Max(1, points.Max(p => p.Y));
        if (x1 - x0 < 1) { x0 -= 30; x1 += 30; }
        double X(double x) => left + (x - x0) / (x1 - x0) * plotWidth;
        double Y(double y) => bottom - y / y1 * (bottom - top);
        for (int tick = 0; tick <= 4; tick++)
        {
            double value = y1 * tick / 4, y = Y(value);
            marks.Add(new("Line", left, y, plotWidth, 0, tick == 0 ? "strong" : "line"));
            marks.Add(new("Text", 0, y - 8, left - 8, 0, "muted", Number(value) + " " + unit, Size: 11));
        }
        foreach (var (at, align) in new[] { (x0, 0.0), (x1, 1.0) })
            marks.Add(new("Text", Math.Max(0, X(at) - align * 110), bottom + 4, 110, 0, "muted",
                DateTimeOffset.FromUnixTimeSeconds((long)at).ToLocalTime().ToString("HH:mm:ss", CultureInfo.InvariantCulture), Size: 11));
        double legendX = left;
        foreach (var s in series)
        {
            var ordered = s.Points.OrderBy(p => p.X).ToList();
            for (int i = 1; i < ordered.Count; i++)
                marks.Add(new("Line", X(ordered[i - 1].X), Y(ordered[i - 1].Y), X(ordered[i].X) - X(ordered[i - 1].X), Y(ordered[i].Y) - Y(ordered[i - 1].Y), s.Role));
            foreach (var p in ordered)
                marks.Add(new("Dot", X(p.X) - 3.5, Y(p.Y) - 3.5, 7, 7, s.Role, Key: s.Name,
                    Tip: $"{s.Name} · {Number(p.Y)} {unit} at {DateTimeOffset.FromUnixTimeSeconds((long)p.X).ToLocalTime().ToString("HH:mm:ss", CultureInfo.InvariantCulture)}"));
            marks.Add(new("Rect", legendX, height - legend + 6, 10, 10, s.Role, Key: s.Name, Tip: s.Name));
            marks.Add(new("Text", legendX + 16, height - legend + 3, 150, 0, "ink", s.Name, Key: s.Name, Tip: s.Name, Size: 12));
            legendX += 170;
        }
        return new(width, height, marks);
    }

    public sealed record Bin(double Low, double High, long Count);

    /// <summary>Equal-width bins from the lowest to the highest value; one bin when every value is the same.</summary>
    public static List<Bin> Bins(IReadOnlyList<double> values, int count = 20)
    {
        var finite = values.Where(double.IsFinite).ToList();
        if (finite.Count == 0) return [];
        double low = finite.Min(), high = finite.Max();
        if (high - low < 1e-12) return [new(low, high, finite.Count)];
        var counts = new long[count];
        foreach (var v in finite) counts[Math.Min(count - 1, (int)((v - low) / (high - low) * count))]++;
        return [.. Enumerable.Range(0, count).Select(i => new Bin(low + (high - low) * i / count, low + (high - low) * (i + 1) / count, counts[i]))];
    }

    /// <summary>A histogram: one bar per bin, its height the bin's count, with the value range under it.</summary>
    public static Figure Histogram(IReadOnlyList<Bin> bins, double width, double height, string what)
    {
        var marks = new List<FigureMark>();
        if (bins.Count == 0) return new(width, 40, [new("Text", 12, 12, 0, 0, "muted", "Nothing to draw.")]);
        const double left = 52, top = 8;
        double bottom = height - 24, plotWidth = Math.Max(60, width - left - 12), most = Math.Max(1, bins.Max(b => b.Count));
        double barWidth = plotWidth / bins.Count;
        marks.Add(new("Line", left, bottom, plotWidth, 0, "strong"));
        marks.Add(new("Text", 0, top - 2, left - 8, 0, "muted", most.ToString("N0", CultureInfo.InvariantCulture), Size: 11));
        marks.Add(new("Text", 0, bottom - 14, left - 8, 0, "muted", "0", Size: 11));
        for (int i = 0; i < bins.Count; i++)
        {
            var bin = bins[i];
            double h = bin.Count / most * (bottom - top), x = left + i * barWidth;
            var tip = $"{Number(bin.Low)} to {Number(bin.High)}: {bin.Count:N0} {what}";
            marks.Add(new("Rect", x + 1, bottom - h, Math.Max(1, barWidth - 2), h, "teal", Key: i.ToString(CultureInfo.InvariantCulture), Tip: tip));
            if (h < 2) marks.Add(new("Rect", x + 1, bottom - 2, Math.Max(1, barWidth - 2), 2, "track", Tip: tip));
        }
        marks.Add(new("Text", left, bottom + 4, 120, 0, "muted", Number(bins[0].Low), Size: 11));
        marks.Add(new("Text", left + plotWidth - 120, bottom + 4, 120, 0, "muted", Number(bins[^1].High), Size: 11));
        return new(width, height, marks);
    }

    public sealed record Place(string Label, double Longitude, double Latitude);

    /// <summary>
    /// Coordinates on plain longitude and latitude axes, one degree the same length both ways, with each point named
    /// when there are few. No map is drawn and nothing is fetched.
    /// </summary>
    public static Figure Scatter(IReadOnlyList<Place> places, double width, double height)
    {
        var marks = new List<FigureMark>();
        if (places.Count == 0) return new(width, 40, [new("Text", 12, 12, 0, 0, "muted", "Nothing to draw.")]);
        const double left = 60, top = 10, right = 16;
        double bottom = height - 26, plotWidth = width - left - right, plotHeight = bottom - top;
        double lon0 = places.Min(p => p.Longitude), lon1 = places.Max(p => p.Longitude);
        double lat0 = places.Min(p => p.Latitude), lat1 = places.Max(p => p.Latitude);
        double spanLon = Math.Max(0.01, lon1 - lon0) * 1.15, spanLat = Math.Max(0.01, lat1 - lat0) * 1.15;
        double scale = Math.Min(plotWidth / spanLon, plotHeight / spanLat);
        double midLon = (lon0 + lon1) / 2, midLat = (lat0 + lat1) / 2;
        double X(double lon) => left + plotWidth / 2 + (lon - midLon) * scale;
        double Y(double lat) => top + plotHeight / 2 - (lat - midLat) * scale;
        marks.Add(new("Line", left, bottom, plotWidth, 0, "strong"));
        marks.Add(new("Line", left, top, 0, plotHeight, "strong"));
        double viewLon0 = midLon - plotWidth / 2 / scale, viewLon1 = midLon + plotWidth / 2 / scale;
        double viewLat0 = midLat - plotHeight / 2 / scale, viewLat1 = midLat + plotHeight / 2 / scale;
        static string Degrees(double value, string positive, string negative) =>
            Math.Abs(value).ToString("0.##", CultureInfo.InvariantCulture) + "° " + (value >= 0 ? positive : negative);
        marks.Add(new("Text", left, bottom + 4, 110, 0, "muted", Degrees(viewLon0, "E", "W"), Size: 11));
        marks.Add(new("Text", left + plotWidth - 110, bottom + 4, 110, 0, "muted", Degrees(viewLon1, "E", "W"), Size: 11));
        marks.Add(new("Text", 0, bottom - 14, left - 6, 0, "muted", Degrees(viewLat0, "N", "S"), Size: 11));
        marks.Add(new("Text", 0, top, left - 6, 0, "muted", Degrees(viewLat1, "N", "S"), Size: 11));
        bool named = places.Count <= 30;
        foreach (var place in places)
        {
            double x = X(place.Longitude), y = Y(place.Latitude);
            var tip = $"{place.Label} · {place.Longitude.ToString("0.#####", CultureInfo.InvariantCulture)}, {place.Latitude.ToString("0.#####", CultureInfo.InvariantCulture)}";
            marks.Add(new("Dot", x - 4.5, y - 4.5, 9, 9, "accent", Key: place.Label, Tip: tip));
            if (named) marks.Add(new("Text", x + 8, y - 8, 160, 0, "ink", place.Label, place.Label, tip, 11));
        }
        return new(width, height, marks);
    }

    /// <summary>The first bits of a bitmap as a grid of cells, 64 to a row; set bits are filled.</summary>
    public static Figure Bits(IReadOnlyCollection<long> set, long shown, double width)
    {
        const int perRow = 64;
        var marks = new List<FigureMark>();
        double cell = Math.Max(6, Math.Floor((width - 60) / perRow));
        long rows = Math.Max(1, (shown + perRow - 1) / perRow);
        var lookup = set as HashSet<long> ?? [.. set];
        for (long row = 0; row < rows; row++)
        {
            marks.Add(new("Text", 0, row * cell + 2, 52, 0, "muted", (row * perRow).ToString("N0", CultureInfo.InvariantCulture), Size: 10));
            for (int column = 0; column < perRow && row * perRow + column < shown; column++)
            {
                long bit = row * perRow + column;
                bool on = lookup.Contains(bit);
                marks.Add(new("Rect", 56 + column * cell, row * cell, cell - 1, cell - 1, on ? "accent" : "track",
                    Tip: $"Bit {bit.ToString("N0", CultureInfo.InvariantCulture)} is {(on ? "1" : "0")}"));
            }
        }
        return new(width, rows * cell + 4, marks);
    }

    public sealed record SlotRange(int Start, int End, string Role, string Label, string Key = "");

    /// <summary>
    /// The 16,384 hash slots as one band, each assigned range filled in its shard's colour and unassigned slots left
    /// as track, with a legend row per shard.
    /// </summary>
    public static Figure SlotMap(IReadOnlyList<SlotRange> ranges, double width)
    {
        const double band = 26, left = 0;
        var marks = new List<FigureMark>();
        double span = width - left;
        double X(int slot) => left + slot / 16384.0 * span;
        marks.Add(new("Rect", left, 0, span, band, "track", Tip: "Unassigned slots"));
        foreach (var range in ranges)
            marks.Add(new("Rect", X(range.Start), 0, Math.Max(1.5, X(range.End + 1) - X(range.Start)), band, range.Role, Key: range.Key,
                Tip: $"Slots {range.Start:N0}–{range.End:N0} · {range.Label}"));
        foreach (var slot in new[] { 0, 4096, 8192, 12288, 16383 })
            marks.Add(new("Text", Math.Min(X(slot), width - 50), band + 4, 50, 0, "muted", slot.ToString("N0", CultureInfo.InvariantCulture), Size: 11));
        var legend = ranges.GroupBy(r => (r.Label, r.Role)).Select(g => (g.Key.Label, g.Key.Role, Key: g.First().Key, Slots: g.Sum(r => r.End - r.Start + 1))).ToList();
        for (int i = 0; i < legend.Count; i++)
        {
            double y = band + 26 + i * 22;
            marks.Add(new("Rect", left, y + 3, 12, 12, legend[i].Role, Key: legend[i].Key, Tip: legend[i].Label));
            marks.Add(new("Text", left + 20, y, width - 20, 0, "ink", $"{legend[i].Label} · {legend[i].Slots:N0} slots", legend[i].Key, legend[i].Label, 12));
        }
        return new(width, band + 30 + legend.Count * 22, marks);
    }
}
