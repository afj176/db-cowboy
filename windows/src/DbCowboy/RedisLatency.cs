using System.Globalization;

namespace DbCowboy;

/// <summary>
/// The slow log and latency monitor (README, Redis slow log and latency): SLOWLOG GET 128 with each command's
/// duration, arguments and client, and LATENCY LATEST with each event's LATENCY HISTORY drawn as a chart. Both are
/// admin commands the account needs permission for; the view says so when it hasn't, and says when latency
/// monitoring is off (latency-monitor-threshold 0).
/// </summary>
internal static class RedisLatency
{
    public const int SlowLogCount = 128;
    public const string SlowLogDenied = "Reading the slow log needs the SLOWLOG GET permission (+slowlog|get) for this account.";
    public const string LatencyDenied = "Reading latency events needs the LATENCY LATEST and LATENCY HISTORY permissions (+latency|latest, +latency|history) for this account.";
    public const string MonitorOff = "Latency monitoring is off: latency-monitor-threshold is 0, so Redis records no latency events. An administrator can turn it on with CONFIG SET latency-monitor-threshold <milliseconds>.";

    public sealed record SlowEntry(long Id, long Time, long Micros, IReadOnlyList<string> Arguments, string Client, string Name);
    public sealed record Event(string Name, long Time, long Latest, long Max);

    public sealed class Reading
    {
        public string Server { get; set; } = "";
        public List<SlowEntry> Slow { get; } = [];
        public long SlowLength { get; set; } = -1;
        public string SlowNote { get; set; } = "";
        /// <summary>slowlog-log-slower-than in microseconds when the account may read it, else empty.</summary>
        public string SlowerThan { get; set; } = "";
        public List<Event> Events { get; } = [];
        public Dictionary<string, List<(long Time, long Milliseconds)>> History { get; } = new(StringComparer.Ordinal);
        public string LatencyNote { get; set; } = "";
        /// <summary>latency-monitor-threshold in milliseconds when known (CONFIG GET or LATENCY DOCTOR), else empty.</summary>
        public string Threshold { get; set; } = "";
    }

    /// <summary>A SLOWLOG GET entry: id, Unix time, microseconds, arguments, and (Redis 4+) client address and name.</summary>
    public static SlowEntry? ParseSlow(RedisNode entry)
    {
        var parts = entry.All;
        if (parts.Count < 4) return null;
        return new(parts[0].Number, parts[1].Number, parts[2].Number, parts[3].All.Select(a => a.Value).ToList(),
            parts.Count > 4 ? parts[4].Value : "", parts.Count > 5 ? parts[5].Value : "");
    }

    /// <summary>A LATENCY LATEST row: event name, Unix time of the latest spike, its milliseconds, the most ever.</summary>
    public static Event? ParseEvent(RedisNode row)
    {
        var parts = row.All;
        return parts.Count < 4 ? null : new(parts[0].Value, parts[1].Number, parts[2].Number, parts[3].Number);
    }

    /// <summary>Monitoring is off when the threshold reads 0, or when LATENCY DOCTOR says it's disabled.</summary>
    public static string ThresholdFromDoctor(string doctor) =>
        doctor.Contains("Latency monitoring is disabled", StringComparison.OrdinalIgnoreCase) ? "0" : "";

    /// <summary>A command line as the slow log keeps it: arguments quoted when they hold spaces, clipped.</summary>
    public static string Command(IReadOnlyList<string> arguments)
    {
        var text = string.Join(" ", arguments.Select(a => a.Length == 0 || a.Any(char.IsWhiteSpace) ? "\"" + a.Replace("\"", "\\\"", StringComparison.Ordinal) + "\"" : a));
        return text.Length > 200 ? text[..200] + "…" : text;
    }

    static string Clock(long unix) => unix <= 0 ? "" : DateTimeOffset.FromUnixTimeSeconds(unix).ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture);

    public static InsightReport Report(Reading reading)
    {
        var slowest = reading.Slow.OrderByDescending(e => e.Micros).FirstOrDefault();
        var monitor = reading.Threshold == "0" ? "Off (latency-monitor-threshold is 0)"
            : reading.Threshold.Length > 0 ? $"On · events over {reading.Threshold} ms"
            : reading.Events.Count > 0 ? "On" : "";
        var facts = ServerFacts.Kept(
            ("Server", reading.Server),
            ("Slow log entries", reading.SlowNote.Length > 0 ? "" : reading.SlowLength >= 0 && reading.SlowLength > reading.Slow.Count
                ? $"{reading.Slow.Count:N0} newest of {reading.SlowLength:N0}" : reading.Slow.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Logged when slower than", reading.SlowerThan.Length == 0 ? "" : reading.SlowerThan == "-1" ? "Never (slow log off)" : Figures.Micros(ServerFacts.Number(reading.SlowerThan))),
            ("Slowest logged", slowest is null ? "" : $"{Figures.Micros(slowest.Micros)} · {Command(slowest.Arguments.Take(3).ToList())}"),
            ("Latency monitor", monitor),
            ("Latency events", reading.LatencyNote.Length > 0 ? "" : reading.Events.Count.ToString("N0", CultureInfo.InvariantCulture)));
        Figure? figure = null;
        string caption;
        if (reading.History.Values.Any(h => h.Count > 0))
        {
            var series = reading.History.OrderBy(h => h.Key, StringComparer.Ordinal)
                .Select((h, i) => new RedisFigures.Series(h.Key, h.Value.Select(p => ((double)p.Time, (double)p.Milliseconds)).ToList(), Figures.Series(i))).ToList();
            figure = RedisFigures.Lines(series, 860, 260, "ms");
            caption = "Each line is a latency event from LATENCY HISTORY: the spikes over latency-monitor-threshold Redis recorded for it, in milliseconds, at most one a second and the last 160 kept.";
        }
        else if (reading.Slow.Count > 0)
        {
            var top = reading.Slow.OrderByDescending(e => e.Micros).Take(12).ToList();
            double most = Math.Max(1, top[0].Micros);
            figure = Figures.Bars(top.Select(e => new Figures.BarRow(Command(e.Arguments.Take(2).ToList()),
                [new Figures.Segment(e.Micros / most, "accent", "")], Figures.Micros(e.Micros), "", $"{Command(e.Arguments)} · {Figures.Micros(e.Micros)} at {Clock(e.Time)}")).ToList(), 860, 260);
            caption = (reading.Threshold == "0" ? MonitorOff + " " : reading.LatencyNote.Length > 0 ? reading.LatencyNote + " " : "No latency events are recorded. ") +
                "The bars are the slowest commands in the slow log; durations are the command's own execution time, not counting network or queueing.";
        }
        else caption = reading.SlowNote.Length > 0 && reading.LatencyNote.Length > 0 ? reading.SlowNote + " " + reading.LatencyNote
            : reading.Threshold == "0" ? MonitorOff + " The slow log is empty." : "The slow log is empty and no latency events are recorded.";
        var slow = ServerFacts.Table("ID", "Time", "Duration", "Command", "Client", "Client name");
        foreach (var e in reading.Slow)
            slow.Rows.Add(e.Id.ToString(CultureInfo.InvariantCulture), Clock(e.Time), Figures.Micros(e.Micros), Command(e.Arguments), e.Client, e.Name);
        var events = ServerFacts.Table("Event", "Latest at", "Latest", "Most ever", "Samples kept");
        foreach (var e in reading.Events)
            events.Rows.Add(e.Name, Clock(e.Time), $"{e.Latest:N0} ms", $"{e.Max:N0} ms",
                reading.History.TryGetValue(e.Name, out var points) ? points.Count.ToString("N0", CultureInfo.InvariantCulture) : "");
        return new(facts, figure, caption,
        [
            new("Slow log", reading.SlowNote.Length > 0 ? reading.SlowNote : reading.Slow.Count == 0 ? "The slow log is empty."
                : "Commands slower than slowlog-log-slower-than, newest first, from SLOWLOG GET 128. Redis keeps at most 32 arguments of each, and 128 characters of each argument.", slow),
            new("Latency events", reading.LatencyNote.Length > 0 ? reading.LatencyNote : reading.Threshold == "0" ? MonitorOff
                : reading.Events.Count == 0 ? "No event has crossed latency-monitor-threshold since the server started or the monitor was reset."
                : "Latency events from LATENCY LATEST: the newest spike and the worst one for each.", events)
        ]);
    }
}
