using System.Globalization;

namespace DbCowboy;

/// <summary>
/// Search and vectors in Redis (README, Redis search): Search indexes with their fields, queried with FT.SEARCH, KNN
/// over an index's VECTOR field, and Redis 8 vector sets queried with VSIM. All three only read.
/// </summary>
internal static class RedisSearch
{
    public sealed record VectorField(string Name, string DataType, int Dimensions, string Metric, string Algorithm);
    public sealed record Index(string Name, string On, string Prefixes, long Documents, string Fields, IReadOnlyList<VectorField> Vectors);
    public sealed record VectorSet(string Key, long Size, long Dimensions, string Quantization, byte[] Raw);

    public sealed class Reading
    {
        public string Server { get; set; } = "";
        public List<Index> Indexes { get; } = [];
        public string IndexNote { get; set; } = "";
        public List<VectorSet> Sets { get; } = [];
        public string SetNote { get; set; } = "";
        public int Sampled { get; set; }
    }

    /// <summary>What a search target is called in the picker: a Search index or a vector set.</summary>
    public static string TargetName(Index index) => "Index · " + index.Name;
    public static string TargetName(VectorSet set) => "Vector set · " + set.Key;

    /// <summary>
    /// A field of FT.INFO's attributes list. Flags such as SORTABLE stand alone, so this looks a name up and takes the
    /// value after it rather than reading the list in pairs.
    /// </summary>
    public static string Attribute(IReadOnlyList<string> parts, string name)
    {
        for (int i = 0; i + 1 < parts.Count; i++)
            if (string.Equals(parts[i], name, StringComparison.OrdinalIgnoreCase)) return parts[i + 1];
        return "";
    }

    /// <summary>The fields of an index from FT.INFO's attributes, and its VECTOR fields with their settings.</summary>
    public static (string Fields, List<VectorField> Vectors) ReadAttributes(IEnumerable<IReadOnlyList<string>> attributes)
    {
        var fields = new List<string>();
        var vectors = new List<VectorField>();
        foreach (var parts in attributes)
        {
            var name = Attribute(parts, "attribute");
            var type = Attribute(parts, "type");
            fields.Add($"{name} {type}".Trim());
            if (string.Equals(type, "VECTOR", StringComparison.OrdinalIgnoreCase))
            {
                int.TryParse(Attribute(parts, "dim"), NumberStyles.Integer, CultureInfo.InvariantCulture, out var dim);
                vectors.Add(new(name, Attribute(parts, "data_type").ToUpperInvariant(), dim, Attribute(parts, "distance_metric").ToUpperInvariant(), Attribute(parts, "algorithm").ToUpperInvariant()));
            }
        }
        return (string.Join(", ", fields), vectors);
    }

    /// <summary>How Redis reports a KNN distance for each metric; all three are lower-is-closer.</summary>
    public static string Measure(string metric) => metric switch
    {
        "COSINE" => "cosine distance",
        "IP" => "inner product distance",
        _ => "L2 distance"
    };

    /// <summary>A vector as the bytes a VECTOR field of this data type stores.</summary>
    public static byte[] Blob(VectorField field, IReadOnlyList<double> values)
    {
        if (field.Dimensions > 0 && values.Count != field.Dimensions)
            throw new ArgumentException($"{field.Name} holds vectors of {field.Dimensions:N0} numbers; this one has {values.Count:N0}.");
        switch (field.DataType)
        {
            case "FLOAT32" or "": return SearchHits.Float32(values);
            case "FLOAT64":
                var bytes = new byte[values.Count * 8];
                for (int i = 0; i < values.Count; i++) BitConverter.TryWriteBytes(bytes.AsSpan(i * 8), values[i]);
                if (!BitConverter.IsLittleEndian) for (int i = 0; i < bytes.Length; i += 8) Array.Reverse(bytes, i, 8);
                return bytes;
            default: throw new ArgumentException($"{field.Name} stores {field.DataType} vectors; DB Cowboy searches FLOAT32 and FLOAT64 fields.");
        }
    }

    /// <summary>The KNN query FT.SEARCH takes for a VECTOR field: the k nearest by the field's metric, as __distance.</summary>
    public static string Knn(VectorField field, int limit)
    {
        if (field.Name.Length == 0 || !field.Name.All(c => char.IsAsciiLetterOrDigit(c) || c == '_'))
            throw new ArgumentException($"DB Cowboy searches vector fields named with letters, digits and underscores; {field.Name} isn't.");
        return $"*=>[KNN {limit.ToString(CultureInfo.InvariantCulture)} @{field.Name} $vector AS __distance]";
    }

    public static InsightReport Report(Reading reading, SearchHits.Search? search, string note)
    {
        var facts = ServerFacts.Kept(
            ("Server", reading.Server),
            ("Search indexes", reading.IndexNote.Length > 0 ? "" : reading.Indexes.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("With vector fields", reading.Indexes.Count(i => i.Vectors.Count > 0) is var vectorIndexes and > 0 ? vectorIndexes.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Vector sets in the sample", reading.SetNote.Length > 0 ? "" : $"{reading.Sets.Count:N0} of {reading.Sampled:N0} keys"));
        var indexes = ServerFacts.Table("Index", "On", "Prefixes", "Documents", "Fields", "Vectors");
        foreach (var i in reading.Indexes)
            indexes.Rows.Add(i.Name, i.On, i.Prefixes, i.Documents.ToString("N0", CultureInfo.InvariantCulture), i.Fields,
                string.Join(", ", i.Vectors.Select(v => $"{v.Name}: {v.Dimensions} × {v.DataType}, {v.Metric}, {v.Algorithm}")));
        var sets = ServerFacts.Table("Key", "Elements", "Dimensions", "Quantization");
        foreach (var s in reading.Sets)
            sets.Rows.Add(s.Key, s.Size.ToString("N0", CultureInfo.InvariantCulture), s.Dimensions.ToString("N0", CultureInfo.InvariantCulture), s.Quantization);
        var hint = reading.Indexes.Count == 0 && reading.Sets.Count == 0
            ? "This server has no Search indexes and the sample found no vector sets."
            : "Choose an index or vector set. A Search index takes a query such as cold @kind:{fresh}, or a vector like [0.1, 0.2, 0.3] for its nearest neighbours; a vector set takes a vector or the name of one of its elements.";
        return SearchHits.Report(facts, search, search is null ? hint : note,
        [
            new("Search indexes", reading.IndexNote.Length > 0 ? reading.IndexNote : reading.Indexes.Count == 0 ? "This server has no Search indexes." : "Search indexes from FT._LIST and FT.INFO. Indexes cover database 0.", indexes),
            new("Vector sets", reading.SetNote.Length > 0 ? reading.SetNote : reading.Sets.Count == 0 ? $"No vector sets among the {reading.Sampled:N0} keys sampled." : "Vector sets in the sampled keys, from VCARD, VDIM and VINFO.", sets)
        ]);
    }
}
