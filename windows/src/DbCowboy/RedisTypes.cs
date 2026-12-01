using System.Globalization;

namespace DbCowboy;

/// <summary>
/// The shape of a key (README, Redis key shape): a sorted set's score distribution as a histogram, a geo set's
/// coordinates from GEOPOS as a scatter on plain axes (no map tiles; nothing leaves the app), a HyperLogLog's
/// cardinality from PFCOUNT, and a bitmap's set bits from BITCOUNT and its first bytes. Only read commands are used.
/// </summary>
internal static class RedisTypes
{
    /// <summary>Members read for a histogram; a bigger set is sampled with ZRANDMEMBER.</summary>
    public const int ScoreSample = 2000;
    public const int GeoLimit = 500;
    /// <summary>Bytes of a bitmap read to list its set bits (8,192 bits).</summary>
    public const int BitmapBytes = 1024;

    public sealed class Shape
    {
        public string Key { get; set; } = "";
        public string Type { get; set; } = "";
        /// <summary>zset, geo, hyperloglog, bitmap, or other.</summary>
        public string Kind { get; set; } = "";
        public long Count { get; set; } = -1;
        public List<(string Member, double Score)> Scores { get; } = [];
        public bool Sampled { get; set; }
        public List<RedisFigures.Place> Places { get; } = [];
        public string Encoding { get; set; } = "";
        public long Bytes { get; set; } = -1;
        public long FirstSet { get; set; } = -1;
        public long FirstClear { get; set; } = -1;
        public List<long> SetBits { get; } = [];
        public long BitsRead { get; set; }
        public string Note { get; set; } = "";
    }

    /// <summary>
    /// A sorted set looks like a geo set when every score is a whole number of 33 to 52 bits: GEOADD stores a 52-bit
    /// geohash as each member's score, and ordinary scores are rarely that large and whole.
    /// </summary>
    public static bool LooksGeo(IReadOnlyCollection<double> scores) =>
        scores.Count > 0 && scores.All(s => s == Math.Floor(s) && s >= 4294967296.0 && s < 4503599627370496.0);

    /// <summary>A HyperLogLog is a string that starts with the bytes HYLL; byte 4 says dense (0) or sparse (1).</summary>
    public static (bool Hll, string Encoding) Hyperloglog(ReadOnlySpan<byte> head) =>
        head.Length >= 5 && head[..4].SequenceEqual("HYLL"u8) ? (true, head[4] switch { 0 => "dense", 1 => "sparse", _ => "" }) : (false, "");

    /// <summary>The offsets of the set bits in these bytes, most significant bit first as SETBIT counts them.</summary>
    public static List<long> Positions(ReadOnlySpan<byte> bytes, int limit = int.MaxValue)
    {
        var set = new List<long>();
        for (int i = 0; i < bytes.Length && set.Count < limit; i++)
            for (int bit = 0; bit < 8 && set.Count < limit; bit++)
                if ((bytes[i] & (0x80 >> bit)) != 0) set.Add(i * 8L + bit);
        return set;
    }

    static string Number(double v) => v.ToString(Math.Abs(v) >= 1000 || v == Math.Floor(v) ? "#,0.##" : "0.####", CultureInfo.InvariantCulture);

    public static InsightReport Report(Shape shape)
    {
        var kind = shape.Kind switch
        {
            "zset" => "Sorted set", "geo" => "Geo set (a sorted set of geohashes)", "hyperloglog" => "HyperLogLog (a string)",
            "bitmap" => "Bitmap (a string read bit by bit)", _ => RedisModules.TypeName(shape.Type)
        };
        var scores = shape.Scores.Select(s => s.Score).OrderBy(s => s).ToList();
        string Median() => scores.Count == 0 ? "" : Number(scores.Count % 2 == 1 ? scores[scores.Count / 2] : (scores[scores.Count / 2 - 1] + scores[scores.Count / 2]) / 2);
        var facts = ServerFacts.Kept(
            ("Key", shape.Key),
            ("Type", kind),
            (shape.Kind switch { "hyperloglog" => "Estimated distinct items", "bitmap" => "Bits set", _ => "Members" },
                shape.Count < 0 ? "" : shape.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Read", shape.Kind is "zset" or "geo" && scores.Count > 0 ? (shape.Sampled ? $"{scores.Count:N0} random members" : $"All {scores.Count:N0} members") : ""),
            ("Score range", shape.Kind == "zset" && scores.Count > 0 ? $"{Number(scores[0])} to {Number(scores[^1])} · median {Median()}" : ""),
            ("Encoding", shape.Encoding),
            ("Length", shape.Bytes < 0 ? "" : $"{shape.Bytes:N0} bytes · {shape.Bytes * 8:N0} bits"),
            ("First set bit", shape.Kind == "bitmap" ? (shape.FirstSet < 0 ? "None" : shape.FirstSet.ToString("N0", CultureInfo.InvariantCulture)) : ""),
            ("First clear bit", shape.Kind == "bitmap" && shape.FirstClear >= 0 ? shape.FirstClear.ToString("N0", CultureInfo.InvariantCulture) : ""));
        Figure? figure = null;
        string caption;
        var sections = new List<InsightSection>();
        switch (shape.Kind)
        {
            case "zset":
            {
                var bins = RedisFigures.Bins(scores);
                figure = RedisFigures.Histogram(bins, 860, 220, "members");
                caption = "How the scores spread: each bar counts the members whose score falls in its range, from the lowest score to the highest." +
                    (shape.Sampled ? $" Drawn from {scores.Count:N0} members chosen at random with ZRANDMEMBER." : "");
                var table = ServerFacts.Table("From", "To", "Members");
                foreach (var bin in bins) table.Rows.Add(Number(bin.Low), Number(bin.High), bin.Count.ToString("N0", CultureInfo.InvariantCulture));
                var members = ServerFacts.Table("Member", "Score");
                foreach (var (member, score) in shape.Scores.OrderByDescending(s => s.Score).Take(200)) members.Rows.Add(member, Number(score));
                sections.Add(new("Score ranges", "The histogram's bins.", table));
                sections.Add(new("Highest scores", "The members with the highest scores read, up to 200.", members));
                break;
            }
            case "geo":
            {
                figure = shape.Places.Count == 0 ? null : RedisFigures.Scatter(shape.Places, 860, 300);
                caption = "Each point is a member at its GEOPOS longitude and latitude, on plain axes with a degree the same length both ways. No map is drawn and nothing is fetched." +
                    (shape.Count > shape.Places.Count ? $" {shape.Places.Count:N0} of {shape.Count:N0} members are shown." : "");
                var table = ServerFacts.Table("Member", "Longitude", "Latitude");
                foreach (var p in shape.Places) table.Rows.Add(p.Label, p.Longitude.ToString("0.######", CultureInfo.InvariantCulture), p.Latitude.ToString("0.######", CultureInfo.InvariantCulture));
                sections.Add(new("Positions", "From GEOPOS. Redis stores positions as 52-bit geohashes, so they come back within about half a metre of what was added.", table));
                break;
            }
            case "hyperloglog":
                caption = "PFCOUNT estimates how many distinct items were added, with a standard error of 0.81%. A HyperLogLog keeps no items, so there is nothing to list." +
                    (shape.Encoding == "sparse" ? " The sparse encoding is used while the count is small; Redis switches to the 12 KB dense one as it grows." : "");
                break;
            case "bitmap":
            {
                figure = shape.BitsRead == 0 ? null : RedisFigures.Bits(shape.SetBits.ToHashSet(), Math.Min(shape.BitsRead, Math.Max(64, ((shape.SetBits.LastOrDefault() + 64) / 64) * 64)), 860);
                caption = "The first bits of the string, 64 to a row; filled cells are set. BITCOUNT counts the set bits in the whole string." +
                    (shape.Bytes > BitmapBytes ? $" Only the first {BitmapBytes:N0} bytes are read for the positions." : "");
                var table = ServerFacts.Table("Bit offset");
                foreach (var bit in shape.SetBits.Take(2000)) table.Rows.Add(bit.ToString("N0", CultureInfo.InvariantCulture));
                sections.Add(new("Set bits", $"Offsets of the set bits in the first {Math.Min(shape.Bytes, BitmapBytes):N0} bytes, as SETBIT and GETBIT number them.", table));
                break;
            }
            default:
                caption = shape.Note.Length > 0 ? shape.Note : $"Shape covers sorted sets, geo sets, HyperLogLogs and bitmaps; {shape.Key} is a {RedisModules.TypeName(shape.Type).ToLowerInvariant()}.";
                break;
        }
        return new(facts, figure, caption, sections);
    }
}
