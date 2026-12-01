using System.Globalization;

namespace DbCowboy;

/// <summary>
/// The live server card (README, Redis live server): INFO read every two seconds, the recent samples drawn as
/// sparklines (memory, fragmentation, operations per second, cache hit rate, clients) beside what the server says now
/// about eviction, snapshots and the append-only file. INFO only reads.
/// </summary>
internal static class RedisLive
{
    /// <summary>Samples kept: three minutes at one every two seconds.</summary>
    public const int Kept = 90;
    public const int IntervalSeconds = 2;

    public sealed record Sample(DateTimeOffset At, IReadOnlyDictionary<string, string> Info)
    {
        public string Get(string name) => Info.TryGetValue(name, out var value) ? value : "";
        public double Number(string name) => ServerFacts.Number(Get(name));
    }

    /// <summary>"Redis 8.0.2" or "Valkey 8.1.0": the server_name INFO reports (Valkey and Redis 7.2+), else Redis.</summary>
    public static string Product(IReadOnlyDictionary<string, string> info)
    {
        string Get(string name) => info.TryGetValue(name, out var value) ? value : "";
        var name = Get("server_name").Length > 0 ? char.ToUpperInvariant(Get("server_name")[0]) + Get("server_name")[1..]
            : Get("redis_version").Length > 0 ? "Redis" : "";
        var version = Get("valkey_version").OrIfEmpty(Get("redis_version"));
        return $"{name} {version}".Trim();
    }

    /// <summary>Keeps the newest samples, at most <see cref="Kept"/>.</summary>
    public static List<Sample> Add(IReadOnlyList<Sample> history, Sample next) => [.. history.Append(next).TakeLast(Kept)];

    /// <summary>
    /// The cache hit rate between two samples (keyspace hits over hits and misses in that interval), or over the
    /// server's lifetime for the first sample. NaN when nothing was looked up.
    /// </summary>
    public static double HitRate(Sample? before, Sample now)
    {
        double hits = now.Number("keyspace_hits"), misses = now.Number("keyspace_misses");
        if (before is not null)
        {
            hits -= before.Number("keyspace_hits");
            misses -= before.Number("keyspace_misses");
        }
        return hits + misses > 0 && hits >= 0 && misses >= 0 ? hits / (hits + misses) : double.NaN;
    }

    static string Clock(DateTimeOffset at) => at.ToLocalTime().ToString("HH:mm:ss", CultureInfo.InvariantCulture);

    public static string Persistence(Sample now)
    {
        var parts = new List<string>();
        if (now.Get("rdb_bgsave_in_progress") == "1") parts.Add("snapshot in progress");
        if (now.Get("rdb_last_bgsave_status") is { Length: > 0 } status && status != "ok") parts.Add("last snapshot " + status);
        if (now.Get("aof_enabled") == "1")
        {
            parts.Insert(0, "Append-only file on" + (now.Get("aof_rewrite_in_progress") == "1" ? ", rewrite in progress" : ""));
            if (now.Get("aof_last_write_status") is { Length: > 0 } write && write != "ok") parts.Add("last write " + write);
        }
        else if (now.Get("aof_enabled") == "0") parts.Insert(0, "Append-only file off");
        return string.Join(" · ", parts);
    }

    public static InsightReport Report(IReadOnlyList<Sample> history)
    {
        if (history.Count == 0) return new([], null, "Reading INFO…", []);
        var now = history[^1];
        var before = history.Count > 1 ? history[^2] : null;
        var rates = history.Select((s, i) => HitRate(i == 0 ? null : history[i - 1], s)).ToList();
        string Hit(double rate) => double.IsNaN(rate) ? "no lookups" : rate.ToString("P1", CultureInfo.InvariantCulture);
        var lastSave = now.Number("rdb_last_save_time") is var seconds && seconds > 0
            ? DateTimeOffset.FromUnixTimeSeconds((long)seconds).ToLocalTime().ToString("g", CultureInfo.CurrentCulture) +
              (now.Get("rdb_changes_since_last_save") is { Length: > 0 } changes ? $" · {ServerFacts.Number(changes):N0} changes since" : "")
            : "";
        var evicted = now.Number("evicted_keys");
        var facts = ServerFacts.Kept(
            ("Server", Product(now.Info)),
            ("Mode and role", string.Join(" · ", new[] { now.Get("redis_mode"), now.Get("role") }.Where(t => t.Length > 0))),
            ("Memory used", now.Get("used_memory_human").Length == 0 ? "" : $"{now.Get("used_memory_human")} · peak {now.Get("used_memory_peak_human")}" +
                (now.Get("maxmemory_human") is { Length: > 0 } cap && cap != "0B" ? $" · limit {cap}" : "")),
            ("Fragmentation ratio", now.Get("mem_fragmentation_ratio")),
            ("Operations per second", now.Get("instantaneous_ops_per_sec")),
            ("Cache hit rate", $"{Hit(rates[^1])} {(before is null ? "since the server started" : "in the last interval")}"),
            ("Clients", now.Get("connected_clients").Length == 0 ? "" : $"{now.Get("connected_clients")} connected" +
                (now.Number("blocked_clients") > 0 ? $" · {now.Get("blocked_clients")} blocked" : "")),
            ("Eviction policy", now.Get("maxmemory_policy").Length == 0 ? "" : now.Get("maxmemory_policy") +
                (double.IsFinite(evicted) ? $" · {evicted:N0} keys evicted" : "")),
            ("Last RDB save", lastSave),
            ("Persistence", Persistence(now)),
            ("Up for", ServerFacts.Uptime(now.Number("uptime_in_seconds"))));
        static string Format(double v, string format) => double.IsFinite(v) ? v.ToString(format, CultureInfo.InvariantCulture) : "";
        var memory = history.Select(s => s.Number("used_memory")).ToList();
        var rows = new List<RedisFigures.Spark>
        {
            new("Memory used", memory, ServerFacts.Bytes(memory[^1]), "teal"),
            new("Fragmentation ratio", history.Select(s => s.Number("mem_fragmentation_ratio")).ToList(), now.Get("mem_fragmentation_ratio"), "warn"),
            new("Operations per second", history.Select(s => s.Number("instantaneous_ops_per_sec")).ToList(), now.Get("instantaneous_ops_per_sec"), "accent"),
            new("Cache hit rate", rates.Select(r => double.IsNaN(r) ? double.NaN : r * 100).ToList(), Hit(rates[^1]), "series:1"),
            new("Connected clients", history.Select(s => s.Number("connected_clients")).ToList(), now.Get("connected_clients"), "series:4")
        };
        var span = (now.At - history[0].At).TotalSeconds;
        var caption = $"INFO is read every {IntervalSeconds} seconds while this view is open; each line covers the last {history.Count:N0} " +
            (history.Count == 1 ? "sample." : $"samples ({ServerFacts.Uptime(span)}), scaled to its own range.");
        var samples = ServerFacts.Table("Read at", "Memory used", "Fragmentation", "Operations per second", "Hit rate", "Clients");
        for (int i = history.Count - 1; i >= 0; i--)
        {
            var s = history[i];
            samples.Rows.Add(Clock(s.At), ServerFacts.Bytes(s.Number("used_memory")), s.Get("mem_fragmentation_ratio"),
                s.Get("instantaneous_ops_per_sec"), double.IsNaN(rates[i]) ? "" : Format(rates[i] * 100, "0.0") + "%", s.Get("connected_clients"));
        }
        var keyspace = ServerFacts.Table("Database", "Keys", "Expiring", "Average TTL");
        foreach (var (name, value) in now.Info.Where(p => p.Key.StartsWith("db", StringComparison.Ordinal) && p.Key[2..].All(char.IsAsciiDigit)).OrderBy(p => int.Parse(p.Key[2..], CultureInfo.InvariantCulture)))
        {
            var parts = value.Split(',').Select(p => p.Split('=', 2)).Where(p => p.Length == 2).ToDictionary(p => p[0], p => p[1]);
            keyspace.Rows.Add(name, ServerFacts.Number(parts.GetValueOrDefault("keys")).ToString("N0", CultureInfo.InvariantCulture),
                ServerFacts.Number(parts.GetValueOrDefault("expires")).ToString("N0", CultureInfo.InvariantCulture),
                parts.GetValueOrDefault("avg_ttl") is { } ttl && ServerFacts.Number(ttl) > 0 ? ServerFacts.Uptime(ServerFacts.Number(ttl) / 1000) : "");
        }
        return new(facts, RedisFigures.Sparklines(rows, 860), caption,
        [
            new("Samples", "The samples behind the lines, newest first.", samples),
            new("Keyspace", "Keys per database from INFO keyspace.", keyspace)
        ]);
    }
}
