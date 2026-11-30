using System.Globalization;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// Search and vectors in MySQL and MariaDB (README, MySQL search): FULLTEXT indexes searched with MATCH … AGAINST and
/// ranked by relevance, and VECTOR columns. MariaDB 11.7+ finds nearest neighbours with VEC_DISTANCE_COSINE or
/// VEC_DISTANCE_EUCLIDEAN, by the distance its vector index uses; MySQL 9 stores vectors but has no distance functions
/// outside HeatWave, so its vector columns are listed only.
/// </summary>
internal static partial class MySqlSearch
{
    public sealed record FullText(string Table, string Index, IReadOnlyList<string> Columns);
    public sealed record VectorColumn(string Table, string Column, int Dimensions, string Index, string Distance);

    public sealed class Reading
    {
        public string Version { get; set; } = "";
        public bool MariaDb { get; set; }
        public List<FullText> FullTexts { get; } = [];
        public List<VectorColumn> Vectors { get; } = [];
        public Dictionary<string, IReadOnlyList<string>> Keys { get; } = new(StringComparer.Ordinal);
        /// <summary>Why vectors can't be searched here, or empty when they can.</summary>
        public string VectorNote { get; set; } = "";
    }

    public static string TargetName(FullText target) => $"{target.Table} · {target.Index} (full text)";
    public static string TargetName(VectorColumn target) => $"{target.Table}.{target.Column} (vector)";

    public const string FullTextQuery =
        "SELECT TABLE_NAME, INDEX_NAME, GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR '\\n') FROM information_schema.STATISTICS " +
        "WHERE TABLE_SCHEMA = DATABASE() AND INDEX_TYPE = 'FULLTEXT' GROUP BY TABLE_NAME, INDEX_NAME ORDER BY TABLE_NAME, INDEX_NAME";
    public const string VectorQuery =
        "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.COLUMN_TYPE, COALESCE(MIN(s.INDEX_NAME), '') FROM information_schema.COLUMNS c " +
        "LEFT JOIN information_schema.STATISTICS s ON s.TABLE_SCHEMA = c.TABLE_SCHEMA AND s.TABLE_NAME = c.TABLE_NAME AND s.COLUMN_NAME = c.COLUMN_NAME AND s.INDEX_TYPE = 'VECTOR' " +
        "WHERE c.TABLE_SCHEMA = DATABASE() AND c.DATA_TYPE = 'vector' GROUP BY c.TABLE_NAME, c.COLUMN_NAME, c.COLUMN_TYPE ORDER BY c.TABLE_NAME, c.COLUMN_NAME";
    public const string KeyQuery =
        "SELECT TABLE_NAME, GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR '\\n') FROM information_schema.STATISTICS " +
        "WHERE TABLE_SCHEMA = DATABASE() AND INDEX_NAME = 'PRIMARY' GROUP BY TABLE_NAME";

    /// <summary>The number of dimensions in a column type such as vector(768).</summary>
    public static int Dimensions(string columnType) =>
        DimensionPattern().Match(columnType) is { Success: true } match && int.TryParse(match.Groups[1].Value, CultureInfo.InvariantCulture, out var n) ? n : 0;

    [GeneratedRegex(@"vector\s*\(\s*(\d+)\s*\)", RegexOptions.IgnoreCase)]
    private static partial Regex DimensionPattern();

    /// <summary>The distance a MariaDB vector index uses, from SHOW CREATE TABLE; euclidean unless it says cosine.</summary>
    public static string IndexDistance(string createTable, string index)
    {
        foreach (var line in createTable.Split('\n'))
            if (line.Contains("VECTOR KEY", StringComparison.OrdinalIgnoreCase) && line.Contains("`" + index.Replace("`", "``") + "`", StringComparison.Ordinal))
                return DistancePattern().Match(line) is { Success: true } match ? match.Groups[1].Value.ToLowerInvariant() : "euclidean";
        return "euclidean";
    }

    // SHOW CREATE TABLE writes it as `DISTANCE`='cosine'.
    [GeneratedRegex(@"\bDISTANCE`?\s*=\s*'?(\w+)'?", RegexOptions.IgnoreCase)]
    private static partial Regex DistancePattern();

    /// <summary>Boolean mode when the search uses its operators (+word -word "phrase" prefix* and the like), else natural language.</summary>
    public static string Mode(string query) => query.IndexOfAny(['+', '-', '"', '*', '(', ')', '<', '>', '~', '@']) >= 0 ? "IN BOOLEAN MODE" : "IN NATURAL LANGUAGE MODE";

    /// <summary>The MariaDB function for a distance: VEC_DISTANCE_COSINE or VEC_DISTANCE_EUCLIDEAN.</summary>
    public static string DistanceFunction(string distance) => distance == "cosine" ? "VEC_DISTANCE_COSINE" : "VEC_DISTANCE_EUCLIDEAN";

    /// <summary>
    /// Whether this server can search vectors: MariaDB from 11.7. MySQL 9 has the type but no distance functions outside
    /// HeatWave; older servers have no vectors at all.
    /// </summary>
    public static string VectorSupport(string version, bool mariaDb)
    {
        var numbers = VersionPattern().Match(version);
        var parsed = numbers.Success ? new Version(int.Parse(numbers.Groups[1].Value, CultureInfo.InvariantCulture), int.Parse(numbers.Groups[2].Value, CultureInfo.InvariantCulture)) : new Version(0, 0);
        if (mariaDb) return parsed >= new Version(11, 7) ? "" : $"Vectors need MariaDB 11.7 or later; this server is MariaDB {parsed}.";
        return parsed >= new Version(9, 0)
            ? "MySQL stores VECTOR columns but has no distance functions outside HeatWave, so they're listed here and not searched."
            : $"Vectors need MariaDB 11.7 or later, or MySQL 9.0 or later; this server is MySQL {parsed}.";
    }

    [GeneratedRegex(@"(\d+)\.(\d+)")]
    private static partial Regex VersionPattern();

    public static InsightReport Report(Reading reading, SearchHits.Search? search, string note)
    {
        var facts = ServerFacts.Kept(
            ("Server", reading.Version),
            ("Full-text indexes", reading.FullTexts.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Vector columns", reading.Vectors.Count > 0 || reading.VectorNote.Length == 0 ? reading.Vectors.Count.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Vector search", reading.VectorNote.Length == 0 ? "Yes, with VEC_DISTANCE" : "Not on this server"));
        var fullTexts = ServerFacts.Table("Table", "Index", "Columns");
        foreach (var f in reading.FullTexts) fullTexts.Rows.Add(f.Table, f.Index, string.Join(", ", f.Columns));
        var vectors = ServerFacts.Table("Table", "Column", "Dimensions", "Vector index", "Distance");
        foreach (var v in reading.Vectors) vectors.Rows.Add(v.Table, v.Column, v.Dimensions.ToString("N0", CultureInfo.InvariantCulture), v.Index, v.Index.Length > 0 ? v.Distance : "");
        var hint = reading.FullTexts.Count == 0 && reading.Vectors.Count == 0
            ? "This database has no FULLTEXT indexes or VECTOR columns."
            : "Choose a full-text index and enter words (natural language, or +must -not \"a phrase\" prefix* for boolean mode), or a vector column and a vector like [0.1, 0.2, 0.3].";
        if (reading.VectorNote.Length > 0 && search is null) hint += " " + reading.VectorNote;
        return SearchHits.Report(facts, search, search is null ? hint : note,
        [
            new("Full-text indexes", reading.FullTexts.Count == 0 ? "This database has no FULLTEXT indexes." : "FULLTEXT indexes from information_schema.STATISTICS.", fullTexts),
            new("Vector columns", reading.Vectors.Count == 0 ? (reading.VectorNote.Length > 0 ? reading.VectorNote : "This database has no VECTOR columns.") :
                reading.VectorNote.Length > 0 ? reading.VectorNote : "VECTOR columns, with the vector index and distance each one uses.", vectors)
        ]);
    }
}
