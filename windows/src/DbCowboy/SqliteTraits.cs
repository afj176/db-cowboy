using System.Globalization;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// What kind of table each table is (README, SQLite table traits): STRICT, WITHOUT ROWID, generated columns (virtual or
/// stored) and AUTOINCREMENT, from PRAGMA table_list, table_xinfo and sqlite_sequence; and how selective each index is,
/// from the sqlite_stat1 statistics ANALYZE leaves behind.
/// </summary>
internal static partial class SqliteTraits
{
    public sealed record TableTraits(string Name, string Type, bool Strict, bool WithoutRowid, IReadOnlyList<string> VirtualColumns,
        IReadOnlyList<string> StoredColumns, bool Autoincrement, long? Sequence, long Columns);

    /// <summary>An index's sqlite_stat1 row: the rows it covers and, for each leading run of its columns, the average rows per distinct value.</summary>
    public sealed record IndexStat(string Table, string Index, string Columns, long Rows, IReadOnlyList<double> PerValue);

    public sealed class Reading
    {
        public List<TableTraits> Tables { get; } = [];
        public List<IndexStat> Indexes { get; } = [];
        /// <summary>Indexes with no sqlite_stat1 row, as table and index.</summary>
        public List<(string Table, string Index, string Columns)> Unanalyzed { get; } = [];
        /// <summary>Whether sqlite_stat1 exists, so ANALYZE has run at least once.</summary>
        public bool Analyzed { get; set; }
        /// <summary>Whether PRAGMA table_list answered (SQLite 3.37 and later); otherwise the traits come from the CREATE statements.</summary>
        public bool TableList { get; set; }
    }

    /// <summary>The badges for a table, in the order they're drawn.</summary>
    public static IReadOnlyList<(string Text, string Role)> Badges(TableTraits t)
    {
        var badges = new List<(string, string)>();
        if (t.Type == "virtual") badges.Add(("VIRTUAL TABLE", "muted"));
        if (t.Type == "shadow") badges.Add(("SHADOW", "muted"));
        if (t.Strict) badges.Add(("STRICT", Figures.Series(0)));
        if (t.WithoutRowid) badges.Add(("WITHOUT ROWID", Figures.Series(1)));
        if (t.Autoincrement) badges.Add(("AUTOINCREMENT", Figures.Series(2)));
        if (t.VirtualColumns.Count > 0) badges.Add(($"{t.VirtualColumns.Count} VIRTUAL GENERATED", Figures.Series(3)));
        if (t.StoredColumns.Count > 0) badges.Add(($"{t.StoredColumns.Count} STORED GENERATED", Figures.Series(5)));
        return badges;
    }

    /// <summary>STRICT and WITHOUT ROWID from the options after a CREATE TABLE's closing parenthesis, for builds before table_list.</summary>
    public static (bool Strict, bool WithoutRowid) Options(string sql)
    {
        var close = sql.LastIndexOf(')');
        var tail = close < 0 ? "" : sql[(close + 1)..];
        return (StrictPattern().IsMatch(tail), WithoutRowidPattern().IsMatch(tail));
    }

    /// <summary>Whether a CREATE TABLE statement declares AUTOINCREMENT (outside quoted names and strings).</summary>
    public static bool DeclaresAutoincrement(string sql) => AutoincrementPattern().IsMatch(QuotedPattern().Replace(sql, " "));

    [GeneratedRegex(@"\bSTRICT\b", RegexOptions.IgnoreCase)] private static partial Regex StrictPattern();
    [GeneratedRegex(@"\bWITHOUT\s+ROWID\b", RegexOptions.IgnoreCase)] private static partial Regex WithoutRowidPattern();
    [GeneratedRegex(@"\bAUTOINCREMENT\b", RegexOptions.IgnoreCase)] private static partial Regex AutoincrementPattern();
    [GeneratedRegex(@"""(?:[^""]|"""")*""|'(?:[^']|'')*'|`[^`]*`|\[[^\]]*\]")] private static partial Regex QuotedPattern();

    /// <summary>Reads a sqlite_stat1 stat value: the row count, then the average rows per value of each leading run of columns.</summary>
    public static (long Rows, List<double> PerValue) ParseStat(string stat)
    {
        var parts = stat.Split(' ', StringSplitOptions.RemoveEmptyEntries);
        long rows = parts.Length > 0 && long.TryParse(parts[0], NumberStyles.Integer, CultureInfo.InvariantCulture, out var r) ? r : 0;
        var per = new List<double>();
        foreach (var part in parts.Skip(1))
        {
            if (!double.TryParse(part, NumberStyles.Float, CultureInfo.InvariantCulture, out var value)) break;
            per.Add(value);
        }
        return (rows, per);
    }

    /// <summary>How selective an index is: the share of the table one value of its first column finds, and a word for it.</summary>
    public static (double Share, string Verdict) Selectivity(IndexStat stat)
    {
        if (stat.Rows <= 0 || stat.PerValue.Count == 0) return (double.NaN, "Unknown: the table was empty when ANALYZE ran");
        double share = stat.PerValue[0] / stat.Rows;
        if (stat.PerValue[0] <= 1) return (share, "Unique: each value finds one row");
        var verdict = share <= .01 ? "High" : share <= .1 ? "Medium" : "Low: a value finds a large share of the table";
        return (share, stat.PerValue.Count > 1 && stat.PerValue[^1] <= 1 ? verdict + "; the full key finds one row" : verdict);
    }

    static string Share(double share) => double.IsNaN(share) ? "" : share.ToString(share < .01 ? "P2" : "P1", CultureInfo.InvariantCulture);

    /// <summary>One row per table: its name and its badges, or "rowid table" when it has none. A table's row can be clicked.</summary>
    public static Figure Chart(IReadOnlyList<TableTraits> tables, double width)
    {
        const double rowHeight = 28, nameWidth = 220;
        var marks = new List<FigureMark>();
        if (tables.Count == 0) return new(width, 30, [new("Text", 12, 8, 0, 0, "muted", "This file has no tables.")]);
        for (int i = 0; i < tables.Count; i++)
        {
            var t = tables[i];
            double y = i * rowHeight, x = nameWidth + 12;
            var badges = Badges(t);
            var tip = badges.Count == 0 ? $"{t.Name}: an ordinary rowid table" : $"{t.Name}: {string.Join(", ", badges.Select(b => b.Text.ToLowerInvariant()))}";
            marks.Add(new("Text", 0, y + 6, nameWidth, 0, "ink", t.Name, t.Name, tip, 12.5, true));
            if (badges.Count == 0) marks.Add(new("Text", x, y + 6, 200, 0, "muted", "rowid table", t.Name, tip, 12));
            foreach (var (text, role) in badges)
            {
                double w = 18 + text.Length * 6.8;
                marks.Add(new("Rect", x, y + 3, w, 20, role, Key: t.Name, Tip: tip));
                marks.Add(new("Label", x, y + 6, w, 0, "on", text, t.Name, tip, 10.5, true));
                x += w + 8;
            }
        }
        return new(width, tables.Count * rowHeight + 4, marks);
    }

    public static InsightReport Report(Reading reading)
    {
        var ordinary = reading.Tables.Where(t => t.Type == "table").ToList();
        var facts = ServerFacts.Kept(
            ("Tables", ordinary.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("STRICT", ordinary.Count(t => t.Strict).ToString("N0", CultureInfo.InvariantCulture)),
            ("WITHOUT ROWID", ordinary.Count(t => t.WithoutRowid).ToString("N0", CultureInfo.InvariantCulture)),
            ("AUTOINCREMENT", ordinary.Count(t => t.Autoincrement).ToString("N0", CultureInfo.InvariantCulture)),
            ("Generated columns", $"{ordinary.Sum(t => t.VirtualColumns.Count):N0} virtual, {ordinary.Sum(t => t.StoredColumns.Count):N0} stored"),
            ("Index statistics", reading.Analyzed ? $"{reading.Indexes.Count:N0} indexes analysed" + (reading.Unanalyzed.Count > 0 ? $", {reading.Unanalyzed.Count:N0} not" : "") : "ANALYZE hasn't run on this file"),
            ("Read from", reading.TableList ? "PRAGMA table_list and table_xinfo" : "The CREATE statements (this SQLite is older than 3.37)"));
        var tables = ServerFacts.Table("Table", "Type", "Columns", "STRICT", "WITHOUT ROWID", "AUTOINCREMENT", "Sequence", "Virtual generated", "Stored generated");
        foreach (var t in reading.Tables)
            tables.Rows.Add(t.Name, t.Type, t.Columns.ToString(CultureInfo.InvariantCulture), t.Strict ? "Yes" : "No", t.WithoutRowid ? "Yes" : "No",
                t.Autoincrement ? "Yes" : "No", t.Sequence?.ToString(CultureInfo.InvariantCulture) ?? "", string.Join(", ", t.VirtualColumns), string.Join(", ", t.StoredColumns));
        var indexes = ServerFacts.Table("Table", "Index", "Columns", "Rows", "Rows per value", "Share one value finds", "Selectivity");
        foreach (var s in reading.Indexes.OrderBy(s => s.Table, StringComparer.OrdinalIgnoreCase).ThenBy(s => s.Index, StringComparer.OrdinalIgnoreCase))
        {
            var (share, verdict) = Selectivity(s);
            indexes.Rows.Add(s.Table, s.Index, s.Columns, s.Rows.ToString("N0", CultureInfo.InvariantCulture),
                string.Join(" · ", s.PerValue.Select(v => v.ToString("0.##", CultureInfo.InvariantCulture))), Share(share), verdict);
        }
        foreach (var (table, index, columns) in reading.Unanalyzed)
            indexes.Rows.Add(table, index, columns, "", "", "", reading.Analyzed ? "Not analysed: made after the last ANALYZE" : "Unknown: ANALYZE hasn't run");
        string note = reading.Analyzed
            ? "From sqlite_stat1, written by the last ANALYZE. Rows per value is the average number of rows one value of the first column finds, then of the first two columns, and so on; the fewer, the more selective the index. The figures are as of that ANALYZE."
            : "This file has no sqlite_stat1 table, so ANALYZE hasn't run and SQLite has no statistics on how selective each index is. Running ANALYZE writes to the file, so do it from a tool that writes; DB Cowboy opens files read-only.";
        return new InsightReport(facts, Chart(reading.Tables, 860),
            "Each table with what sets it apart: STRICT type checking, WITHOUT ROWID storage, AUTOINCREMENT keys and generated columns. Click a table to open it.",
        [
            new("Indexes", note, indexes),
            new("Tables", "Each table's traits. Sequence is the largest key AUTOINCREMENT has handed out, from sqlite_sequence.", tables)
        ]);
    }
}
