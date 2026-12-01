using System.Globalization;

namespace DbCowboy;

/// <summary>
/// Streams and their consumer groups (README, Redis streams): XINFO STREAM (FULL when the server allows it), XINFO
/// GROUPS with each group's lag, pending count, last delivered ID and entries read, XINFO CONSUMERS with each
/// consumer's idle time and pending count, and the XPENDING summary. Consumers holding entries while idle are flagged
/// as stuck. Lag and entries read need Redis 7 or later. All of it only reads.
/// </summary>
internal static class RedisStreams
{
    /// <summary>A consumer with pending entries that hasn't read for this long is stuck.</summary>
    public const long StuckAfterMilliseconds = 5 * 60_000;
    /// <summary>A consumer with nothing pending that hasn't read for this long is idle.</summary>
    public const long IdleAfterMilliseconds = 60 * 60_000;
    public const int StreamLimit = 200;

    public sealed record Group(string Name, long Consumers, long Pending, string LastDelivered, long? EntriesRead, long? Lag);
    public sealed record Consumer(string Group, string Name, long Pending, long IdleMilliseconds, long InactiveMilliseconds);
    public sealed record PendingEntry(string Group, string Id, string Consumer, long DeliveredAt, long Deliveries);
    public sealed record Summary(string Group, long Count, string Lowest, string Highest, IReadOnlyList<(string Consumer, long Count)> Consumers);

    public sealed class Reading
    {
        public string Server { get; set; } = "";
        public int Major { get; set; }
        public List<(string Key, long Length)> Streams { get; } = [];
        public int Sampled { get; set; }
        public string Key { get; set; } = "";
        public Dictionary<string, string> Info { get; } = new(StringComparer.Ordinal);
        public List<Group> Groups { get; } = [];
        public List<Consumer> Consumers { get; } = [];
        public List<Summary> Summaries { get; } = [];
        public List<PendingEntry> Pending { get; } = [];
        public string FullNote { get; set; } = "";
        public string Note { get; set; } = "";
    }

    public static string TargetName(string key) => "Stream · " + key;

    /// <summary>"Stuck", "Idle" or "Active", with the reason.</summary>
    public static (string State, string Reason) State(long pending, long idleMilliseconds) =>
        pending > 0 && idleMilliseconds >= StuckAfterMilliseconds ? ("Stuck", $"holds {pending:N0} pending and hasn't read for {Duration(idleMilliseconds)}")
        : pending == 0 && idleMilliseconds >= IdleAfterMilliseconds ? ("Idle", $"hasn't read for {Duration(idleMilliseconds)}")
        : ("Active", "");

    static string Duration(long milliseconds) => milliseconds < 1000 ? $"{milliseconds:N0} ms" : ServerFacts.Uptime(milliseconds / 1000.0);

    /// <summary>XINFO STREAM's fields as text: numbers and IDs as they are, an entry as its ID.</summary>
    public static void ReadInfo(Reading reading, RedisNode info)
    {
        var items = info.All;
        for (int i = 0; i + 1 < items.Count; i += 2)
        {
            var value = items[i + 1];
            reading.Info[items[i].Value] = value.Items is { Count: > 0 } entry && entry[0].Items is null ? entry[0].Value : value.Items is null ? value.Value : "";
        }
    }

    public static Group ParseGroup(RedisNode group) =>
        new(group.Get("name").Value, group.Get("consumers").Number, group.Get("pending").Number, group.Get("last-delivered-id").Value,
            group.Get("entries-read").MaybeNumber, group.Get("lag").MaybeNumber);

    public static Consumer ParseConsumer(string group, RedisNode consumer) =>
        new(group, consumer.Get("name").Value, consumer.Get("pending").Number, consumer.Get("idle").Number,
            consumer.Get("inactive").MaybeNumber ?? -1);

    /// <summary>The XPENDING summary form: count, lowest and highest pending ID, and the count per consumer.</summary>
    public static Summary ParseSummary(string group, RedisNode reply)
    {
        var parts = reply.All;
        if (parts.Count < 4) return new(group, 0, "", "", []);
        return new(group, parts[0].Number, parts[1].Value, parts[2].Value,
            parts[3].All.Select(c => (c.All.Count > 0 ? c.All[0].Value : "", c.All.Count > 1 ? c.All[1].Number : 0)).ToList());
    }

    /// <summary>The pending entries of each group in XINFO STREAM FULL: ID, consumer, delivery time and count.</summary>
    public static void ReadFull(Reading reading, RedisNode full)
    {
        foreach (var group in full.Get("groups").All)
        {
            var name = group.Get("name").Value;
            foreach (var pending in group.Get("pending").All)
            {
                var p = pending.All;
                if (p.Count >= 4) reading.Pending.Add(new(name, p[0].Value, p[1].Value, p[2].Number, p[3].Number));
            }
        }
    }

    public static InsightReport Report(Reading reading)
    {
        string Info(string name) => reading.Info.TryGetValue(name, out var value) ? value : "";
        var flagged = reading.Consumers.Select(c => (Consumer: c, State: State(c.Pending, c.IdleMilliseconds))).ToList();
        int stuck = flagged.Count(f => f.State.State == "Stuck");
        bool lagKnown = reading.Groups.Any(g => g.Lag is not null);
        var facts = ServerFacts.Kept(
            ("Server", reading.Server),
            ("Streams in the sample", $"{reading.Streams.Count:N0} of {reading.Sampled:N0} keys"),
            ("Stream", reading.Key),
            ("Entries", Info("length").Length == 0 ? "" : ServerFacts.Number(Info("length")).ToString("N0", CultureInfo.InvariantCulture)),
            ("First and last entry", Info("first-entry").Length == 0 ? "" : $"{Info("first-entry")} … {Info("last-entry")}"),
            ("Last generated ID", Info("last-generated-id")),
            ("Entries ever added", Info("entries-added").Length == 0 ? "" : ServerFacts.Number(Info("entries-added")).ToString("N0", CultureInfo.InvariantCulture)),
            ("Consumer groups", reading.Key.Length == 0 ? "" : reading.Groups.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Consumers", reading.Key.Length == 0 ? "" : $"{reading.Consumers.Count:N0}" + (stuck > 0 ? $" · {stuck:N0} stuck" : "")),
            ("Lag", reading.Groups.Count == 0 || lagKnown ? "" : reading.Major is > 0 and < 7 ? "Needs Redis 7 or later" : "Not known for these groups"));
        Figure? figure = null;
        string caption;
        if (reading.Key.Length == 0)
            caption = reading.Note.Length > 0 ? reading.Note : reading.Streams.Count == 0 ? $"No streams among the {reading.Sampled:N0} keys sampled." : "Choose a stream to read its consumer groups.";
        else if (reading.Groups.Count == 0) caption = $"{reading.Key} has no consumer groups.";
        else
        {
            double most = Math.Max(1, reading.Groups.Max(g => g.Pending + (g.Lag ?? 0)));
            figure = Figures.Bars(reading.Groups.Select(g => new Figures.BarRow(g.Name,
            [
                new Figures.Segment(g.Pending / most, "warn", $"{g.Name} · {g.Pending:N0} delivered but not acknowledged"),
                new Figures.Segment((g.Lag ?? 0) / most, "accent", g.Lag is null ? $"{g.Name} · lag not known" : $"{g.Name} · {g.Lag:N0} entries not yet delivered")
            ], $"{(g.Lag is null ? "lag ?" : $"lag {g.Lag:N0}")} · {g.Pending:N0} pending", g.Name)).ToList(), 860, 220, 150);
            caption = "Each bar is a consumer group: the pending entries (delivered, not yet acknowledged) and then its lag (entries added since the group last read)." +
                (lagKnown ? "" : reading.Major is > 0 and < 7 ? " Lag needs Redis 7 or later." : "") +
                (stuck > 0 ? $" {stuck:N0} consumer{(stuck == 1 ? " holds" : "s hold")} pending entries without reading for over {Duration(StuckAfterMilliseconds)}." : "");
        }
        var groups = ServerFacts.Table("Group", "Consumers", "Pending", "Last delivered ID", "Entries read", "Lag", "Pending IDs");
        foreach (var g in reading.Groups)
        {
            var summary = reading.Summaries.FirstOrDefault(s => s.Group == g.Name);
            groups.Rows.Add(g.Name, g.Consumers.ToString("N0", CultureInfo.InvariantCulture), g.Pending.ToString("N0", CultureInfo.InvariantCulture), g.LastDelivered,
                g.EntriesRead?.ToString("N0", CultureInfo.InvariantCulture) ?? "", g.Lag?.ToString("N0", CultureInfo.InvariantCulture) ?? (reading.Major is > 0 and < 7 ? "Redis 7+" : ""),
                summary is { Count: > 0 } ? $"{summary.Lowest} … {summary.Highest}" : "");
        }
        var consumers = ServerFacts.Table("Group", "Consumer", "Pending", "Idle", "Inactive", "State");
        foreach (var (c, state) in flagged.OrderBy(f => f.State.State switch { "Stuck" => 0, "Idle" => 1, _ => 2 }).ThenBy(f => f.Consumer.Group, StringComparer.Ordinal))
            consumers.Rows.Add(c.Group, c.Name, c.Pending.ToString("N0", CultureInfo.InvariantCulture), Duration(c.IdleMilliseconds),
                c.InactiveMilliseconds < 0 ? "" : Duration(c.InactiveMilliseconds), state.Reason.Length > 0 ? $"{state.State}: {state.Reason}" : state.State);
        var pending = ServerFacts.Table("Group", "Entry ID", "Consumer", "Last delivered", "Deliveries");
        foreach (var p in reading.Pending)
            pending.Rows.Add(p.Group, p.Id, p.Consumer, p.DeliveredAt <= 0 ? "" : DateTimeOffset.FromUnixTimeMilliseconds(p.DeliveredAt).ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture),
                p.Deliveries.ToString("N0", CultureInfo.InvariantCulture));
        var streams = ServerFacts.Table("Stream", "Entries");
        foreach (var (key, length) in reading.Streams) streams.Rows.Add(key, length.ToString("N0", CultureInfo.InvariantCulture));
        return new(facts, figure, caption,
        [
            new("Groups", reading.Key.Length == 0 ? "Choose a stream." : "From XINFO GROUPS and the XPENDING summary.", groups),
            new("Consumers", $"From XINFO CONSUMERS. A consumer is stuck when it holds pending entries and hasn't read for {Duration(StuckAfterMilliseconds)}, idle when it holds none and hasn't read for {Duration(IdleAfterMilliseconds)}.", consumers),
            new("Pending entries", reading.FullNote.Length > 0 ? reading.FullNote : "The oldest pending entries of each group (up to 10) from XINFO STREAM FULL, with how often each was delivered.", pending),
            new("Streams", reading.Note.Length > 0 ? reading.Note : $"Streams among the {reading.Sampled:N0} keys sampled with SCAN TYPE stream.", streams)
        ]);
    }
}
