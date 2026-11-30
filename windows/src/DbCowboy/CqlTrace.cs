using System.Globalization;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// A traced CQL query (README, Cassandra tracing): the server records each step of the request in system_traces, by
/// node and thread, with the microseconds since the request started on that node. This draws them on a timeline and
/// reads the tombstones and SSTables the steps report.
/// </summary>
internal static partial class CqlTrace
{
    public sealed record Event(string Source, string Thread, long Elapsed, string Activity);

    public sealed record Trace(string Coordinator, long DurationMicros, string Request, string Started, IReadOnlyList<Event> Events);

    /// <summary>Tombstone cells and live rows the replicas reported reading, when the server describes them.</summary>
    public static (long Live, long Tombstones) Reads(IEnumerable<Event> events)
    {
        long live = 0, tombstones = 0;
        foreach (var e in events)
        {
            var match = ReadPattern().Match(e.Activity);
            if (!match.Success) continue;
            live += long.Parse(match.Groups[1].Value, CultureInfo.InvariantCulture);
            tombstones += long.Parse(match.Groups[2].Value, CultureInfo.InvariantCulture);
        }
        return (live, tombstones);
    }

    /// <summary>SSTables merged for the read, when the server reports them ("Merged data from memtables and 2 sstables").</summary>
    public static long SsTables(IEnumerable<Event> events) =>
        events.Select(e => SsTablePattern().Match(e.Activity)).Where(m => m.Success).Sum(m => long.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture));

    [GeneratedRegex(@"Read (\d+) live rows? and (\d+) tombstone", RegexOptions.IgnoreCase)]
    private static partial Regex ReadPattern();

    [GeneratedRegex(@"Merged data from memtables and (\d+) sstables", RegexOptions.IgnoreCase)]
    private static partial Regex SsTablePattern();

    public static InsightReport Report(Trace trace)
    {
        var events = trace.Events.OrderBy(e => e.Source, StringComparer.Ordinal).ThenBy(e => e.Elapsed).ToList();
        var sources = events.Select(e => e.Source).Distinct().ToList();
        var (live, tombstones) = Reads(events);
        var ssTables = SsTables(events);
        var facts = ServerFacts.Kept(
            ("Request", trace.Request),
            ("Coordinator", trace.Coordinator),
            ("Duration", trace.DurationMicros > 0 ? Figures.Micros(trace.DurationMicros) : ""),
            ("Started", trace.Started),
            ("Nodes involved", sources.Count.ToString(CultureInfo.InvariantCulture)),
            ("Steps", events.Count.ToString(CultureInfo.InvariantCulture)),
            ("Rows read", events.Any(e => ReadPattern().IsMatch(e.Activity)) ? live.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Tombstones read", events.Any(e => ReadPattern().IsMatch(e.Activity)) ? tombstones.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("SSTables merged", events.Any(e => SsTablePattern().IsMatch(e.Activity)) ? ssTables.ToString("N0", CultureInfo.InvariantCulture) : ""));
        // Each step lasts until the next step on the same node; the coordinator's lane comes first.
        var timeline = new List<Figures.TimelineEvent>();
        var lanes = sources.OrderBy(s => s == trace.Coordinator ? 0 : 1).ThenBy(s => s, StringComparer.Ordinal).ToList();
        foreach (var source in lanes)
        {
            var steps = events.Where(e => e.Source == source).ToList();
            for (int i = 0; i < steps.Count; i++)
            {
                var end = i + 1 < steps.Count ? steps[i + 1].Elapsed : steps[i].Elapsed;
                var heavy = ReadPattern().Match(steps[i].Activity) is { Success: true } m && long.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture) > 0;
                timeline.Add(new(source == trace.Coordinator ? $"{source} (coordinator)" : source, steps[i].Elapsed, end, steps[i].Activity,
                    heavy ? "accent" : Figures.Series(i % 2 == 0 ? 0 : 1), i.ToString(CultureInfo.InvariantCulture)));
            }
        }
        var table = ServerFacts.Table("Elapsed", "Node", "Thread", "Step");
        foreach (var e in events.OrderBy(e => e.Elapsed).ThenBy(e => e.Source, StringComparer.Ordinal))
            table.Rows.Add(Figures.Micros(e.Elapsed), e.Source, e.Thread, e.Activity);
        var caption = events.Count == 0 ? "The server recorded no trace events for this request."
            : "Each lane is a node; each bar is a step of the request, lasting until that node's next step. Times count from when the request reached each node." +
              (tombstones > 0 ? " Copper steps read tombstones, which slow reads down until compaction removes them." : "");
        return new InsightReport(facts, events.Count == 0 ? null : Figures.Timeline(timeline, 860, 190), caption,
            [new("Steps", "From system_traces.events, in the order they happened.", table)]);
    }
}
