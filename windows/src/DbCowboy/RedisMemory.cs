using System.Globalization;
using System.Text;

namespace DbCowboy;

/// <summary>
/// Where a Redis database's memory goes (README, Redis memory): a sample of keys from SCAN, each measured with MEMORY
/// USAGE and described by TYPE, OBJECT ENCODING, OBJECT IDLETIME (or OBJECT FREQ under an LFU policy) and PTTL, grouped
/// by key prefix. Only read commands are used.
/// </summary>
internal static class RedisMemory
{
    public const int SampleSize = 2000;

    public sealed record Key(string Display, string Prefix, string Type, string Encoding, long Bytes, long Idle, long Frequency, long TtlMilliseconds);

    public sealed record Sample(long DatabaseSize, IReadOnlyList<Key> Keys, bool Complete, bool Lfu, IReadOnlyDictionary<string, string> Info);

    /// <summary>The part of a key before its first colon, the usual Redis namespace convention, or empty.</summary>
    public static string PrefixOf(string display)
    {
        var colon = display.IndexOf(':');
        return colon > 0 ? display[..colon] : "";
    }

    /// <summary>A SCAN MATCH pattern for every key under a prefix, with the prefix's glob characters escaped.</summary>
    public static string Pattern(string prefix)
    {
        var text = new StringBuilder();
        foreach (var ch in prefix)
        {
            if (ch is '*' or '?' or '[' or ']' or '\\') text.Append('\\');
            text.Append(ch);
        }
        return text.Append(":*").ToString();
    }

    /// <summary>The fixed colour of each Redis type in the figure.</summary>
    public static string TypeRole(string type) => type switch
    {
        "string" => Figures.Series(0), "hash" => Figures.Series(1), "list" => Figures.Series(2), "set" => Figures.Series(3),
        "zset" => Figures.Series(4), "stream" => Figures.Series(5), _ => Figures.Series(6)
    };

    static string Duration(long milliseconds) => milliseconds < 0 ? "" : ServerFacts.Uptime(milliseconds / 1000.0);

    public static InsightReport Report(Sample sample)
    {
        string Get(string name) => sample.Info.TryGetValue(name, out var value) ? value : "";
        long sampled = sample.Keys.Sum(k => k.Bytes);
        int n = sample.Keys.Count;
        var expiring = sample.Keys.Count(k => k.TtlMilliseconds >= 0);
        var estimate = n > 0 && !sample.Complete ? ServerFacts.Bytes((double)sampled / n * sample.DatabaseSize) : "";
        var facts = ServerFacts.Kept(
            ("Keys in this database", sample.DatabaseSize.ToString("N0", CultureInfo.InvariantCulture)),
            ("Keys sampled", sample.Complete ? $"All {n:N0}" : $"{n:N0} of {sample.DatabaseSize:N0}"),
            ("Memory of sampled keys", ServerFacts.Bytes(sampled)),
            ("Estimated for this database", estimate.Length > 0 ? "about " + estimate : ""),
            ("Server memory in use", Get("used_memory_human").Length == 0 ? "" : $"{Get("used_memory_human")} · peak {Get("used_memory_peak_human")}"),
            ("Fragmentation ratio", Get("mem_fragmentation_ratio")),
            ("Eviction policy", Get("maxmemory_policy")),
            ("Keys with an expiry", n == 0 ? "" : $"{expiring:N0} ({(double)expiring / n:P0})"));

        var groups = sample.Keys.GroupBy(k => k.Prefix).Select(g => (Prefix: g.Key, Keys: g.ToList(), Bytes: g.Sum(k => k.Bytes)))
            .OrderByDescending(g => g.Bytes).ThenBy(g => g.Prefix, StringComparer.Ordinal).ToList();
        string Label(string prefix) => prefix.Length == 0 ? "(no prefix)" : prefix + ":*";
        string Main(List<Key> keys) => keys.GroupBy(k => k.Type).OrderByDescending(g => g.Count()).ThenBy(g => g.Key, StringComparer.Ordinal).First().Key;
        string Types(List<Key> keys) => string.Join(", ", keys.GroupBy(k => k.Type).OrderByDescending(g => g.Count()).ThenBy(g => g.Key, StringComparer.Ordinal)
            .Select(g => $"{g.Key} {g.Count():N0}"));
        var tiles = groups.Select(g => new Figures.Tile(Label(g.Prefix), g.Bytes, TypeRole(Main(g.Keys)), g.Prefix.Length == 0 ? "" : g.Prefix,
            $"{Label(g.Prefix)} · {g.Keys.Count:N0} keys · {ServerFacts.Bytes(g.Bytes)} · {Types(g.Keys)}")).ToList();
        var caption = n == 0 ? "This database has no keys."
            : "Each tile is a key prefix (the part before the first colon), sized by the memory its sampled keys use and coloured by its most common type. Click a prefix to list its keys." +
              (sample.Complete ? "" : $" Sizes come from {n:N0} sampled keys; the estimate scales them to the {sample.DatabaseSize:N0} keys in this database.");

        var prefixes = ServerFacts.Table("Prefix", "Keys sampled", "Memory", "Share", "Average per key", "Types");
        foreach (var g in groups)
            prefixes.Rows.Add(Label(g.Prefix), g.Keys.Count.ToString("N0", CultureInfo.InvariantCulture), ServerFacts.Bytes(g.Bytes),
                (sampled > 0 ? (double)g.Bytes / sampled : 0).ToString("P1", CultureInfo.InvariantCulture), ServerFacts.Bytes((double)g.Bytes / g.Keys.Count), Types(g.Keys));
        var biggest = ServerFacts.Table("Key", "Type", "Encoding", "Memory", sample.Lfu ? "Access frequency" : "Idle for", "Expires in");
        foreach (var k in sample.Keys.OrderByDescending(k => k.Bytes).ThenBy(k => k.Display, StringComparer.Ordinal).Take(100))
            biggest.Rows.Add(k.Display, k.Type, k.Encoding, ServerFacts.Bytes(k.Bytes),
                sample.Lfu ? (k.Frequency < 0 ? "" : k.Frequency.ToString(CultureInfo.InvariantCulture)) : k.Idle < 0 ? "" : ServerFacts.Uptime(k.Idle),
                k.TtlMilliseconds < 0 ? "No expiry" : Duration(k.TtlMilliseconds));
        var encodings = ServerFacts.Table("Type", "Encoding", "Keys", "Memory", "Average per key");
        foreach (var g in sample.Keys.GroupBy(k => (k.Type, k.Encoding)).OrderBy(g => g.Key.Type, StringComparer.Ordinal).ThenByDescending(g => g.Count()))
            encodings.Rows.Add(g.Key.Type, g.Key.Encoding, g.Count().ToString("N0", CultureInfo.InvariantCulture), ServerFacts.Bytes(g.Sum(k => k.Bytes)),
                ServerFacts.Bytes((double)g.Sum(k => k.Bytes) / g.Count()));
        return new InsightReport(facts, n == 0 ? null : Figures.Treemap(tiles, 860, 260), caption,
        [
            new("Prefixes", "Memory per prefix in the sample, largest first.", prefixes),
            new("Biggest keys", sample.Lfu ? "The largest sampled keys. Under an LFU eviction policy Redis reports access frequency instead of idle time." : "The largest sampled keys, with how long since each was last read or written.", biggest),
            new("Encodings", "listpack, intset and embstr are the compact encodings Redis uses for small values; past the *-max-listpack-entries and *-max-listpack-value settings it switches to hashtable, quicklist or skiplist, which take more memory per item.", encodings)
        ]);
    }
}
