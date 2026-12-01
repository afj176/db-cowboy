using System.Data;
using System.Globalization;
using System.Text.Json;

namespace DbCowboy;

/// <summary>
/// AQL queries in ArangoDB (README, ArangoDB queries): the queries running now and the recent slow ones from
/// /_api/query/current and /_api/query/slow with their bind variables, run time and state, the tracking settings from
/// /_api/query/properties, and a profiled run's plan with each step's own run time and row counts. Nothing here
/// kills a query or changes a setting.
/// </summary>
internal static class ArangoQueries
{
    public sealed record Query(string Id, bool Slow, string User, string Aql, string BindVars, double Seconds, string State, string Started,
        bool Stream, long PeakMemory);
    public sealed record Tracking(bool Enabled, bool TrackSlow, bool TrackBindVars, double SlowThreshold, double StreamingThreshold,
        long MaxSlow, long MaxLength);

    public sealed class Reading
    {
        public List<Query> Running { get; } = [];
        public List<Query> Slow { get; } = [];
        public Tracking? Tracking { get; set; }
        public List<string> Notes { get; } = [];
    }

    /// <summary>Who sees what: ArangoDB lists other accounts' queries only to a superuser.</summary>
    public const string RightsNote = "ArangoDB lists other accounts' queries only to a superuser (read-write on the _system database); other accounts see their own.";

    static string Text(JsonElement item, string name) =>
        item.ValueKind == JsonValueKind.Object && item.TryGetProperty(name, out var value)
            ? value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : value.ValueKind is JsonValueKind.Null or JsonValueKind.Undefined ? "" : value.GetRawText()
            : "";

    static double Number(JsonElement item, string name) =>
        item.ValueKind == JsonValueKind.Object && item.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.Number ? value.GetDouble() : 0;

    static bool Flag(JsonElement item, string name) => item.ValueKind == JsonValueKind.Object && item.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.True;

    public static Query ReadQuery(JsonElement item, bool slow)
    {
        var binds = item.TryGetProperty("bindVars", out var b) && b.ValueKind == JsonValueKind.Object && b.EnumerateObject().Any() ? b.GetRawText() : "";
        return new(Text(item, "id"), slow, Text(item, "user"), Text(item, "query"), binds, Number(item, "runTime"),
            Text(item, "state"), Text(item, "started"), Flag(item, "stream"), (long)Number(item, "peakMemoryUsage"));
    }

    public static Tracking ReadTracking(JsonElement item) => new(Flag(item, "enabled"), Flag(item, "trackSlowQueries"), Flag(item, "trackBindVars"),
        Number(item, "slowQueryThreshold"), Number(item, "slowStreamingQueryThreshold"), (long)Number(item, "maxSlowQueries"), (long)Number(item, "maxQueryStringLength"));

    static string Seconds(double value) => value.ToString(value >= 10 ? "0.#" : "0.##", CultureInfo.InvariantCulture) + " s";

    static string Clip(string text, int length)
    {
        var flat = string.Join(' ', text.Split((char[])['\n', '\r', '\t'], StringSplitOptions.RemoveEmptyEntries).Select(part => part.Trim()));
        return flat.Length > length ? flat[..length] + "…" : flat;
    }

    public static InsightReport Report(Reading reading)
    {
        var t = reading.Tracking;
        var facts = ServerFacts.Kept(
            ("Tracking", t is null ? "" : t.Enabled ? "On" : "Off"),
            ("Slow query threshold", t is null ? "" : Seconds(t.SlowThreshold) + (t.TrackSlow ? "" : " (slow queries not kept)")),
            ("Streaming threshold", t is null ? "" : Seconds(t.StreamingThreshold)),
            ("Slow queries kept", t is null ? "" : t.MaxSlow.ToString("N0", CultureInfo.InvariantCulture)),
            ("Bind variables", t is null ? "" : t.TrackBindVars ? "Recorded" : "Not recorded"),
            ("Query text kept", t is null ? "" : $"{t.MaxLength:N0} characters"),
            ("Running now", reading.Running.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Recent slow", reading.Slow.Count.ToString("N0", CultureInfo.InvariantCulture)));
        // The longest queries first, running ones in copper and finished slow ones in teal.
        var all = reading.Running.Concat(reading.Slow).ToList();
        var longest = Math.Max(1e-6, all.Select(q => q.Seconds).DefaultIfEmpty(0).Max());
        var bars = all.OrderByDescending(q => q.Seconds).Take(16).Select(q => new Figures.BarRow(Clip(q.Aql, 48),
            [new(q.Seconds / longest, q.Slow ? "teal" : "accent", (q.Slow ? "Slow, finished" : "Running") + " · " + Seconds(q.Seconds))],
            Seconds(q.Seconds), q.Id, $"{q.User} · {Clip(q.Aql, 300)}")).ToList();
        DataTable Table(IEnumerable<Query> queries)
        {
            var table = ServerFacts.Table("Query", "User", "State", "Run time", "Started", "Bind variables", "AQL");
            foreach (var q in queries)
                table.Rows.Add(q.Id, q.User, q.State.Length > 0 ? q.State : q.Slow ? "finished" : "running", Seconds(q.Seconds), q.Started,
                    q.BindVars.Length > 500 ? q.BindVars[..500] + "…" : q.BindVars, Clip(q.Aql, 1000) + (q.Stream ? " (streaming)" : ""));
            return table;
        }
        var notes = string.Join(" ", reading.Notes.Prepend(RightsNote));
        var caption = all.Count == 0 ? "No queries are running and none were slow recently. " + RightsNote
            : "Each bar is a query's run time: running in copper, finished slow queries in teal. DB Cowboy only reads these lists; it never kills a query.";
        return new InsightReport(facts, bars.Count == 0 ? null : Figures.Bars(bars, 860, 320, 90), caption,
        [
            new("Running", reading.Running.Count == 0 ? "No AQL queries are running in this database. " + notes : "AQL queries running now, from /_api/query/current. " + notes, Table(reading.Running)),
            new("Slow", reading.Slow.Count == 0 ? $"No slow queries are recorded{(t is null ? "" : $" (threshold {Seconds(t.SlowThreshold)})")}. " + notes
                : "Finished queries that ran longer than the threshold, from /_api/query/slow. " + notes, Table(reading.Slow))
        ]);
    }

    // ---- Profile ----

    /// <summary>A step of a profiled run: the plan step, what it produced, how often it was called, and its own time.</summary>
    public sealed record ProfiledStep(ArangoWorkspace.AqlStep Step, long Items, long Calls, long Filtered, double Seconds, double Share);
    public sealed record Profile(IReadOnlyList<ProfiledStep> Steps, IReadOnlyList<(string Phase, double Seconds)> Phases, double Seconds,
        int Rows, bool More, long ScannedFull, long ScannedIndex, long Filtered, long PeakMemory, IReadOnlyList<string> Rules,
        IReadOnlyList<string> Indexes, IReadOnlyList<string> Warnings);

    /// <summary>
    /// The plan's steps with the profile's numbers. ArangoDB reports each node's run time including the nodes it reads
    /// from, so a step's own time is its run time less its dependencies'.
    /// </summary>
    public static List<ProfiledStep> Profiled(JsonElement planNodes, JsonElement statsNodes)
    {
        var stats = new Dictionary<int, (long Items, long Calls, long Filtered, double Runtime)>();
        if (statsNodes.ValueKind == JsonValueKind.Array)
            foreach (var node in statsNodes.EnumerateArray())
                stats[(int)Number(node, "id")] = ((long)Number(node, "items"), (long)Number(node, "calls"), (long)Number(node, "filtered"), Number(node, "runtime"));
        var own = new Dictionary<int, double>();
        foreach (var node in planNodes.EnumerateArray())
        {
            var id = (int)Number(node, "id");
            if (!stats.TryGetValue(id, out var mine)) continue;
            var before = node.TryGetProperty("dependencies", out var dependencies) && dependencies.ValueKind == JsonValueKind.Array
                ? dependencies.EnumerateArray().Where(d => d.ValueKind == JsonValueKind.Number).Sum(d => stats.TryGetValue(d.GetInt32(), out var s) ? s.Runtime : 0) : 0;
            own[id] = Math.Max(0, mine.Runtime - before);
        }
        var total = Math.Max(1e-9, own.Values.Sum());
        var (steps, _) = ArangoWorkspace.PlanSteps(planNodes);
        return steps.Select(step => stats.TryGetValue(step.Node, out var s)
            ? new ProfiledStep(step, s.Items, s.Calls, s.Filtered, own.GetValueOrDefault(step.Node), own.GetValueOrDefault(step.Node) / total)
            : new ProfiledStep(step, 0, 0, 0, 0, 0)).ToList();
    }

    /// <summary>What the plan view shows under a profiled step.</summary>
    public static string StepNote(ProfiledStep step) => step.Calls == 0 ? "Not run."
        : $"{(step.Seconds * 1000).ToString("0.00", CultureInfo.InvariantCulture)} ms here ({(step.Share * 100).ToString("0", CultureInfo.InvariantCulture)}% of the run) · " +
          $"{step.Items.ToString("N0", CultureInfo.InvariantCulture)} out, estimated {step.Step.Items.ToString("N0", CultureInfo.InvariantCulture)} · " +
          $"{step.Calls.ToString("N0", CultureInfo.InvariantCulture)} {(step.Calls == 1 ? "call" : "calls")}" +
          (step.Filtered > 0 ? $" · {step.Filtered.ToString("N0", CultureInfo.InvariantCulture)} filtered" : "");

    /// <summary>The phases of a profiled run from extra.profile, in the order ArangoDB reports them.</summary>
    public static List<(string Phase, double Seconds)> Phases(JsonElement profile) => profile.ValueKind != JsonValueKind.Object ? []
        : profile.EnumerateObject().Where(p => p.Value.ValueKind == JsonValueKind.Number).Select(p => (p.Name, p.Value.GetDouble())).ToList();

    /// <summary>The plan view's summary lines for a profile.</summary>
    public static List<string> Summary(Profile profile)
    {
        static string Ms(double seconds) => (seconds * 1000).ToString("0.00", CultureInfo.InvariantCulture) + " ms";
        var lines = new List<string>
        {
            $"Ran in {Ms(profile.Seconds)} · {profile.Rows:N0} rows{(profile.More ? " and more" : "")} · {profile.ScannedFull + profile.ScannedIndex:N0} documents scanned" +
                (profile.ScannedFull > 0 ? $" ({profile.ScannedFull:N0} by full scan)" : "") + (profile.Filtered > 0 ? $" · {profile.Filtered:N0} filtered" : "") +
                (profile.PeakMemory > 0 ? $" · peak memory {ServerFacts.Bytes(profile.PeakMemory)}" : ""),
            profile.Phases.Count == 0 ? "" : "Phases: " + string.Join(", ", profile.Phases.Select(p => $"{p.Phase} {Ms(p.Seconds)}")),
            profile.Indexes.Count == 0 ? "No index is used." : "Indexes used: " + string.Join(", ", profile.Indexes),
            profile.Rules.Count == 0 ? "No optimizer rules applied." : "Optimizer rules: " + string.Join(", ", profile.Rules)
        };
        lines.AddRange(profile.Warnings.Select(warning => "Warning: " + warning));
        return lines;
    }
}
