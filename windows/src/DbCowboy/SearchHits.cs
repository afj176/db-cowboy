using System.Data;
using System.Globalization;

namespace DbCowboy;

/// <summary>
/// Search and nearest-neighbour results (README, search and vectors) in the same shape for every engine: a bar per hit
/// sized by how close it is, like Vector Lab's neighbour list, the hits as a table, and the engine's own search and
/// vector indexes in the sections after them. The engine runs the search; this only lays out what came back.
/// </summary>
internal static class SearchHits
{
    /// <summary>One hit: a label, its score, a snippet with the match marked, and the fields worth showing.</summary>
    public sealed record Hit(string Label, double Score, string Snippet, IReadOnlyList<(string Name, string Value)> Fields, string Key = "");

    /// <summary>
    /// A search that ran. <paramref name="LowerIsCloser"/> is true for distances (L2, cosine distance, bm25 in SQLite),
    /// false for similarities and relevance scores.
    /// </summary>
    public sealed record Search(string Kind, string Target, string Query, string Measure, bool LowerIsCloser, IReadOnlyList<Hit> Hits, double Milliseconds);

    public const int DefaultLimit = 20;
    public const int MaxDimensions = 4096;

    /// <summary>
    /// A vector pasted as JSON (<c>[0.1, 0.2]</c>), or numbers separated by commas or spaces. Throws with a plain
    /// message when it isn't one.
    /// </summary>
    public static double[] ParseVector(string text)
    {
        var trimmed = text.Trim();
        if (trimmed.StartsWith('[') && trimmed.EndsWith(']')) trimmed = trimmed[1..^1];
        var parts = trimmed.Split([',', ' ', '\t', '\r', '\n'], StringSplitOptions.RemoveEmptyEntries);
        if (parts.Length == 0) throw new ArgumentException("Paste a vector, such as [0.1, 0.2, 0.3].");
        if (parts.Length > MaxDimensions) throw new ArgumentException($"The vector has {parts.Length:N0} numbers; DB Cowboy searches with at most {MaxDimensions:N0}.");
        var values = new double[parts.Length];
        for (int i = 0; i < parts.Length; i++)
            if (!double.TryParse(parts[i], NumberStyles.Float, CultureInfo.InvariantCulture, out values[i]) || !double.IsFinite(values[i]))
                throw new ArgumentException($"“{parts[i]}” in the vector isn't a number.");
        return values;
    }

    /// <summary>A vector written back as JSON with invariant numbers, for the engines that take it as text.</summary>
    public static string VectorText(IEnumerable<double> values) =>
        "[" + string.Join(",", values.Select(v => v.ToString("R", CultureInfo.InvariantCulture))) + "]";

    /// <summary>A vector as little-endian float32 bytes, as Redis Search and vector sets take it.</summary>
    public static byte[] Float32(IReadOnlyList<double> values)
    {
        var bytes = new byte[values.Count * 4];
        for (int i = 0; i < values.Count; i++)
            BitConverter.TryWriteBytes(bytes.AsSpan(i * 4), (float)values[i]);
        if (!BitConverter.IsLittleEndian)
            for (int i = 0; i < bytes.Length; i += 4) Array.Reverse(bytes, i, 4);
        return bytes;
    }

    static string Number(double value) =>
        Math.Abs(value) >= 1000 || value == Math.Floor(value) && Math.Abs(value) < 1e15
            ? value.ToString("#,0.###", CultureInfo.InvariantCulture)
            : value.ToString("0.####", CultureInfo.InvariantCulture);

    /// <summary>
    /// Each hit's closeness as a share of the bar: the best hit fills it, the rest scale by score (or, for distances,
    /// by how far they are from the farthest), with a sliver left so every hit shows.
    /// </summary>
    public static double Share(Search search, double score)
    {
        if (search.Hits.Count == 0) return 0;
        double best = search.LowerIsCloser ? search.Hits.Min(h => h.Score) : search.Hits.Max(h => h.Score);
        double worst = search.LowerIsCloser ? search.Hits.Max(h => h.Score) : search.Hits.Min(h => h.Score);
        if (!search.LowerIsCloser && best > 0 && worst >= 0) return Math.Max(.04, score / best);
        if (best == worst) return 1;
        return Math.Max(.04, (score - worst) / (best - worst));
    }

    /// <summary>
    /// The report: <paramref name="facts"/> about the engine's indexes, the hits drawn and listed when a search ran,
    /// then the engine's index sections. <paramref name="note"/> explains an empty or unavailable search.
    /// </summary>
    public static InsightReport Report(IReadOnlyList<ServerFact> facts, Search? search, string note, IReadOnlyList<InsightSection> indexSections)
    {
        var sections = new List<InsightSection>();
        Figure? figure = null;
        string caption = note;
        if (search is not null)
        {
            var columns = search.Hits.SelectMany(h => h.Fields.Select(f => f.Name)).Distinct().Take(6).ToList();
            bool snippets = search.Hits.Any(h => h.Snippet.Length > 0);
            var table = ServerFacts.Table([.. new[] { "#", "Hit", search.Measure }, .. snippets ? new[] { "Match" } : [], .. columns]);
            for (int i = 0; i < search.Hits.Count; i++)
            {
                var hit = search.Hits[i];
                var row = new List<object> { (i + 1).ToString(CultureInfo.InvariantCulture), hit.Label, Number(hit.Score) };
                if (snippets) row.Add(hit.Snippet);
                foreach (var column in columns)
                    row.Add(hit.Fields.FirstOrDefault(f => f.Name == column).Value ?? "");
                table.Rows.Add([.. row]);
            }
            var rows = search.Hits.Select((hit, i) => new Figures.BarRow(hit.Label,
                [new(Share(search, hit.Score), i == 0 ? "accent" : "teal", $"{hit.Label} · {search.Measure} {Number(hit.Score)}")],
                Number(hit.Score), hit.Key.Length > 0 ? hit.Key : hit.Label)).ToList();
            figure = rows.Count == 0 ? null : Figures.Bars(rows, 860, 260, 120);
            var closer = search.LowerIsCloser ? "lower is closer" : "higher is closer";
            caption = search.Hits.Count == 0
                ? (note.Length > 0 ? note : $"Nothing in {search.Target} matched.")
                : $"The {search.Hits.Count:N0} best {(search.Kind == "Vector" ? "neighbours" : "matches")} in {search.Target} by {search.Measure} ({closer}), in {search.Milliseconds:N0} ms. The longest bar is the closest." +
                  (note.Length > 0 ? " " + note : "");
            sections.Add(new(search.Kind == "Vector" ? "Neighbours" : "Matches",
                search.Hits.Count == 0 ? "Nothing matched." : $"{search.Kind} search for {Shorten(search.Query)}.", table));
        }
        sections.AddRange(indexSections);
        return new InsightReport(facts, figure, caption, sections);
    }

    /// <summary>A query or vector shortened for a note.</summary>
    public static string Shorten(string text)
    {
        var flat = string.Join(' ', text.Split((char[])['\n', '\r', '\t'], StringSplitOptions.RemoveEmptyEntries)).Trim();
        return flat.Length > 120 ? flat[..120] + "…" : flat;
    }

    /// <summary>A table section, or a note when the engine has nothing of this kind.</summary>
    public static InsightSection Section(string title, string emptyNote, string note, DataTable table) =>
        new(title, table.Rows.Count == 0 ? emptyNote : note, table);
}
