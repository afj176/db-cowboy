using System.Globalization;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// Indexes and vectors in Cassandra (README, Cassandra search): the keyspace's secondary and storage-attached (SAI)
/// indexes with their options, vector&lt;float, n&gt; columns, and nearest neighbours with ORDER BY … ANN OF, which needs a
/// SAI index on the column (Cassandra 5.0+). Scores come from similarity_cosine, similarity_dot_product or
/// similarity_euclidean, as the index is set up; all three are higher-is-closer. ScyllaDB 6 has no vectors.
/// </summary>
internal static partial class CqlSearch
{
    public sealed record Index(string Table, string Name, string Kind, string Target, string Class, string Options);
    public sealed record VectorColumn(string Table, string Column, int Dimensions, string Index, string Similarity);

    public sealed class Reading
    {
        public string Keyspace { get; set; } = "";
        public List<Index> Indexes { get; } = [];
        public List<VectorColumn> Vectors { get; } = [];
        /// <summary>Each table's primary key columns in order, for labels.</summary>
        public Dictionary<string, IReadOnlyList<string>> Keys { get; } = new(StringComparer.Ordinal);
        /// <summary>Each table's other columns that aren't vectors, for the fields shown with a hit.</summary>
        public Dictionary<string, IReadOnlyList<string>> Others { get; } = new(StringComparer.Ordinal);
    }

    public static string TargetName(VectorColumn column) => $"{column.Table}.{column.Column} (vector)";

    public const string NoVectors = "This keyspace has no vector columns. Vector search needs Cassandra 5.0 or later; ScyllaDB 6 has no vectors.";

    /// <summary>The dimensions of a type such as vector&lt;float, 768&gt;, or 0 when it isn't a vector.</summary>
    public static int Dimensions(string type) =>
        VectorPattern().Match(type) is { Success: true } match ? int.Parse(match.Groups[1].Value, CultureInfo.InvariantCulture) : 0;

    [GeneratedRegex(@"^vector<\s*float\s*,\s*(\d+)\s*>$", RegexOptions.IgnoreCase)]
    private static partial Regex VectorPattern();

    /// <summary>Whether an index is storage-attached, by its class name ('sai' or StorageAttachedIndex).</summary>
    public static bool Sai(string className) =>
        className.Equals("sai", StringComparison.OrdinalIgnoreCase) || className.EndsWith("StorageAttachedIndex", StringComparison.Ordinal);

    /// <summary>The CQL function that scores a vector index's similarity: cosine unless the index says otherwise.</summary>
    public static string ScoreFunction(string similarity) => similarity.ToUpperInvariant() switch
    {
        "DOT_PRODUCT" => "similarity_dot_product",
        "EUCLIDEAN" => "similarity_euclidean",
        _ => "similarity_cosine"
    };

    /// <summary>A vector as a CQL literal; the numbers are parsed first, so nothing else can reach the statement.</summary>
    public static string Literal(IReadOnlyList<double> vector) =>
        "[" + string.Join(", ", vector.Select(v => ((float)v).ToString("R", CultureInfo.InvariantCulture))) + "]";

    public static InsightReport Report(Reading reading, SearchHits.Search? search, string note)
    {
        var sai = reading.Indexes.Count(i => Sai(i.Class));
        var facts = ServerFacts.Kept(
            ("Keyspace", reading.Keyspace),
            ("Indexes", reading.Indexes.Count.ToString("N0", CultureInfo.InvariantCulture) + (sai > 0 ? $" ({sai:N0} storage-attached)" : "")),
            ("Vector columns", reading.Vectors.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Searchable with ANN", reading.Vectors.Count(v => v.Index.Length > 0) is var ann and > 0 ? ann.ToString("N0", CultureInfo.InvariantCulture) : ""));
        var indexes = ServerFacts.Table("Table", "Index", "Kind", "Target", "Type", "Options");
        foreach (var i in reading.Indexes)
            indexes.Rows.Add(i.Table, i.Name, i.Kind, i.Target, Sai(i.Class) ? "Storage-attached (SAI)" : i.Class.Length > 0 ? i.Class : "Secondary", i.Options);
        var vectors = ServerFacts.Table("Table", "Column", "Dimensions", "SAI index", "Similarity");
        foreach (var v in reading.Vectors)
            vectors.Rows.Add(v.Table, v.Column, v.Dimensions.ToString("N0", CultureInfo.InvariantCulture), v.Index.Length > 0 ? v.Index : "None (ANN needs one)", v.Index.Length > 0 ? v.Similarity : "");
        var hint = reading.Vectors.Count == 0 ? NoVectors
            : "Choose a vector column with a SAI index and enter a vector like [0.1, 0.2, 0.3] for its nearest rows.";
        return SearchHits.Report(facts, search, search is null ? hint : note,
        [
            new("Vector columns", reading.Vectors.Count == 0 ? NoVectors : "vector<float, n> columns and the SAI index ANN uses on each.", vectors),
            new("Indexes", reading.Indexes.Count == 0 ? "This keyspace has no secondary or storage-attached indexes." : "Indexes from system_schema.indexes with their options.", indexes)
        ]);
    }
}
