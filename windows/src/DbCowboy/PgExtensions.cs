using System.Text.Json;

namespace DbCowboy;

/// <summary>What DB Cowboy knows about a Postgres extension before asking any server.</summary>
/// <param name="Insight">Key of the dedicated visual, or "" when only the shared footprint view applies.</param>
/// <param name="Preload">True when the library must be listed in shared_preload_libraries before CREATE EXTENSION is useful.</param>
public sealed record ExtensionGuide(string Name, string Title, string Category, string Summary, string Docs, string Insight = "", bool Preload = false);

/// <summary>One extension as the connected server reports it, joined with the local guide when one exists.</summary>
public sealed record ExtensionState(string Name, string? DefaultVersion, string? InstalledVersion, string? Schema, string Comment, ExtensionGuide? Guide)
{
    /// <summary>Extensions the server says must be installed first, for the default version.</summary>
    public string[] Requires { get; init; } = [];
    public bool Installed => InstalledVersion != null;
    public bool Available => DefaultVersion != null;
    public bool Outdated => Installed && Available && InstalledVersion != DefaultVersion;
    public string Title => Guide?.Title ?? Name;
    public string Category => Guide?.Category ?? "Other";
    public string Summary => Guide?.Summary ?? (Comment.Length > 0 ? Comment : "No description is published for this extension.");
}

/// <summary>A page that appears in the navigation while an extension behind it is installed in the connected database.</summary>
public sealed record ExtensionPageInfo(string Key, string Label, string Description);

public sealed record ExtensionSetting(string Name, string Value, string Unit, string Description, string Context);
public sealed record ExtensionFootprint(int Functions, int Types, int Operators, int AccessMethods, int Tables, IReadOnlyList<ExtensionUse> Columns, IReadOnlyList<ExtensionIndexUse> Indexes);
/// <summary>A user object that depends on an extension: a column of one of its types, or an index using its operator classes.</summary>
public sealed record ExtensionUse(string Relation, string Object, string Detail);
public sealed record ExtensionIndexUse(string Relation, string Name, string Method, string Size, long SizeBytes,
    string OperatorClasses, string Parameters, bool Valid, long Scans);

public static class PgExtensions
{
    public const string Vectors = "Vectors & search", Geo = "Geospatial", Time = "Time series & scale", Monitor = "Monitoring", Text = "Text & matching",
        Types = "Data types", Indexes = "Indexes", Foreign = "Foreign data", Security = "Security", Admin = "Maintenance", Jobs = "Jobs & queues", Languages = "Languages", Analytics = "Analytics & graph";

    public static readonly string[] Categories = [Vectors, Geo, Time, Monitor, Text, Types, Indexes, Foreign, Security, Admin, Jobs, Languages, Analytics];

    /// <summary>Widely used extensions. Servers may report others with their own description.</summary>
    public static readonly ExtensionGuide[] Guides = ReadGuide();

    static ExtensionGuide[] ReadGuide()
    {
        using var source = typeof(PgExtensions).Assembly.GetManifestResourceStream("DbCowboy.PostgreSqlExtensions")
            ?? throw new InvalidOperationException("The PostgreSQL extension guide resource is missing.");
        return JsonSerializer.Deserialize<ExtensionGuide[]>(source, JsonSerializerOptions.Web)
            ?? throw new InvalidOperationException("The PostgreSQL extension guide contains no entries.");
    }

    /// <summary>
    /// The dedicated pages an installed extension adds to the navigation, in the order they are listed there.
    /// The key is the guide's <see cref="ExtensionGuide.Insight"/>; several extensions may share one page
    /// (every foreign data wrapper opens "Foreign data").
    /// </summary>
    public static readonly ExtensionPageInfo[] Pages =
    [
        new("vector", "Vector lab", "Map a stored vector column, find a row's nearest neighbours and check coverage."),
        new("statements", "Query stats", "The statements that cost the most execution time, with calls, mean time and cache hits."),
        new("postgis", "PostGIS", "Geometry and geography columns with their type and SRID, and a plotted sample."),
        new("timescaledb", "Hypertables", "Hypertables by chunk count, with compression and background jobs."),
        new("cron", "Scheduled jobs", "Each pg_cron job with its most recent runs, so failures stand out."),
        new("trgm", "Text similarity", "Compare two strings and see their shared trigrams and similarity scores."),
        new("buffercache", "Buffer cache", "Which relations occupy the shared buffer cache right now."),
        new("fdw", "Foreign data", "Foreign servers and foreign tables defined through the installed wrappers."),
        new("partman", "Partitions", "The partition sets pg_partman creates and retires."),
        new("pgmq", "Queues", "Queue depth and message age for every PGMQ queue."),
        new("citus", "Citus", "Cluster nodes and the distributed and reference tables Citus manages."),
        new("age", "Graphs", "Apache AGE graphs with their vertex and edge labels.")
    ];

    /// <summary>Key of the page an extension opens, or null when it has none. pgvectorscale builds on pgvector, so it opens the same lab.</summary>
    public static string? PageKey(ExtensionState state) =>
        state.Name == "vectorscale" ? "vector" : state.Guide?.Insight is { Length: > 0 } key ? key : null;

    /// <summary>The pages that apply to a database, each with the installed extensions behind it.</summary>
    public static List<(ExtensionPageInfo Page, List<ExtensionState> Extensions)> PagesFor(IEnumerable<ExtensionState> states)
    {
        var installed = states.Where(s => s.Installed).ToList();
        return Pages.Select(page => (Page: page, Extensions: installed.Where(s => PageKey(s) == page.Key).ToList()))
            .Where(entry => entry.Extensions.Count > 0).ToList();
    }

    static readonly Dictionary<string, ExtensionGuide> ByName = Guides.ToDictionary(g => g.Name, StringComparer.Ordinal);
    public static ExtensionGuide? Guide(string name) => ByName.GetValueOrDefault(name);

    /// <summary>Prefixes of the configuration parameters an extension registers. Most use their own name.</summary>
    public static string[] SettingPrefixes(string name) => name switch
    {
        "vector" => ["hnsw", "ivfflat"],
        "pg_cron" => ["cron"],
        "postgis" => ["postgis"],
        "pg_partman" => ["pg_partman_bgw"],
        _ => [name]
    };

    /// <summary>Merges the server's list with the guide so well-known extensions the server lacks are still explained.</summary>
    public static List<ExtensionState> Merge(IEnumerable<ExtensionState> server)
    {
        var merged = server.ToDictionary(e => e.Name, StringComparer.Ordinal);
        foreach (var guide in Guides)
            if (!merged.ContainsKey(guide.Name)) merged[guide.Name] = new(guide.Name, null, null, null, "", guide);
        // Installed first, then installable, then the rest. Within each group the guide's own order leads
        // (pgvector, PostGIS, …) so the most widely used extensions are not buried alphabetically.
        int Rank(ExtensionState e) => e.Guide == null ? int.MaxValue : Array.IndexOf(Guides, e.Guide);
        return merged.Values
            .OrderByDescending(e => e.Installed).ThenByDescending(e => e.Available)
            .ThenBy(Rank).ThenBy(e => e.Name, StringComparer.OrdinalIgnoreCase).ToList();
    }
}
