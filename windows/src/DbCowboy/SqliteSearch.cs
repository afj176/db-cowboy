using System.Globalization;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// Full-text search in a SQLite file (README, SQLite search): the file's FTS5 tables with their columns, tokenizer and
/// content table, and a MATCH query ranked by bm25 with the matches marked by snippet(). FTS3 and FTS4 tables are
/// listed; they have no bm25, so only FTS5 tables are searched.
/// </summary>
internal static partial class SqliteSearch
{
    public sealed record Table(string Name, string Module, IReadOnlyList<string> Columns, string Tokenizer, string? Content, long Rows);

    public sealed class Reading
    {
        public List<Table> Tables { get; } = [];
        public bool Fts5 { get; set; }
    }

    /// <summary>An option inside a virtual table's USING clause (tokenize, content, prefix), or null when it isn't given.</summary>
    public static string? Option(string sql, string name)
    {
        foreach (Match match in OptionPattern().Matches(sql))
            if (string.Equals(match.Groups[1].Value, name, StringComparison.OrdinalIgnoreCase))
            {
                var value = match.Groups[2].Value.Trim();
                if (value.Length >= 2 && (value[0] == '\'' || value[0] == '"') && value[^1] == value[0])
                    value = value[1..^1].Replace(new string(value[0], 2), value[0].ToString());
                return value;
            }
        return null;
    }

    [GeneratedRegex(@"(?:\(|,)\s*([A-Za-z_]+)\s*=\s*('(?:[^']|'')*'|""(?:[^""]|"""")*""|[^,)]*)")]
    private static partial Regex OptionPattern();

    /// <summary>The searched match marked with brackets, as snippet() returns it, made readable.</summary>
    public static string Marked(string snippet) => string.Join(' ', snippet.Split((char[])['\n', '\r', '\t'], StringSplitOptions.RemoveEmptyEntries));

    public static InsightReport Report(Reading reading, SearchHits.Search? search, string note)
    {
        var fts5 = reading.Tables.Count(t => t.Module == "fts5");
        var facts = ServerFacts.Kept(
            ("FTS5 tables", fts5.ToString("N0", CultureInfo.InvariantCulture)),
            ("FTS3 and FTS4 tables", reading.Tables.Count(t => t.Module != "fts5") is var old and > 0 ? old.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("FTS5 in this build", reading.Fts5 ? "Yes" : "No"),
            ("Ranking", fts5 > 0 ? "bm25, best match first" : ""));
        var tables = ServerFacts.Table("Table", "Module", "Columns", "Tokenizer", "Content", "Rows");
        foreach (var t in reading.Tables)
            tables.Rows.Add(t.Name, t.Module, string.Join(", ", t.Columns), t.Tokenizer, t.Content is null ? "Stored in the table" : t.Content.Length == 0 ? "None (contentless)" : "External: " + t.Content,
                t.Rows < 0 ? "" : t.Rows.ToString("N0", CultureInfo.InvariantCulture));
        var empty = reading.Tables.Count == 0
            ? "This file has no full-text tables. FTS5 tables are made with CREATE VIRTUAL TABLE … USING fts5(…)."
            : !reading.Fts5 ? "This SQLite build has no FTS5, so the FTS5 tables can't be searched here." : "";
        return SearchHits.Report(facts, search, search is null ? (empty.Length > 0 ? empty : "Choose a full-text table and enter a search, such as shipment OR parcel, \"exact phrase\" or ship*.") : note,
            [SearchHits.Section("Full-text tables", "This file has no full-text tables.", "Full-text tables, their tokenizer and where their text is stored.", tables)]);
    }
}
