using System.Globalization;
using System.Text.RegularExpressions;

namespace DbCowboy;

/// <summary>
/// What a SQLite build and file can do (README, SQLite capabilities): the version and features compiled in (FTS5, JSON,
/// R*Tree, math functions, dbstat and others), the file's settings, its virtual tables and whether this build can read
/// them, and the quick and foreign-key checks. Loading extensions stays blocked, so this is what's available.
/// </summary>
internal static partial class SqliteCapabilities
{
    public sealed record Feature(string Name, string Option, string Purpose);
    public sealed record VirtualTable(string Name, string Module);

    public sealed class Reading
    {
        public string Version { get; set; } = "";
        public List<string> Options { get; } = [];
        public Dictionary<string, string> Settings { get; } = new(StringComparer.Ordinal);
        public List<VirtualTable> VirtualTables { get; } = [];
        public List<string> QuickCheck { get; } = [];
        public List<(string Table, string Row, string Parent, string Key)> ForeignKeyProblems { get; } = [];
    }

    /// <summary>The features worth knowing about, by the compile option that turns them on.</summary>
    public static readonly IReadOnlyList<Feature> Features =
    [
        new("FTS5", "ENABLE_FTS5", "Full-text search with ranking"),
        new("FTS3 and FTS4", "ENABLE_FTS4", "Older full-text search"),
        new("JSON", "", "json_extract, ->> and json_tree"),
        new("R*Tree", "ENABLE_RTREE", "Spatial and range indexes"),
        new("Geopoly", "ENABLE_GEOPOLY", "Polygons on R*Tree"),
        new("Math functions", "ENABLE_MATH_FUNCTIONS", "sqrt, pow, log and the like"),
        new("dbstat", "ENABLE_DBSTAT_VTAB", "Pages per table and index"),
        new("Column metadata", "ENABLE_COLUMN_METADATA", "Where each result column comes from"),
        new("Sessions", "ENABLE_SESSION", "Changesets and patchsets"),
        new("Loading extensions", "", "Native extension libraries (DB Cowboy keeps them blocked)")
    ];

    /// <summary>Whether a feature is in this build: its compile option, JSON since 3.38 unless left out.</summary>
    public static bool Has(Reading reading, Feature feature) => feature.Name switch
    {
        "JSON" => !reading.Options.Contains("OMIT_JSON") &&
            ((Version.TryParse(reading.Version, out var v) && v >= new Version(3, 38)) || reading.Options.Contains("ENABLE_JSON1")),
        "FTS3 and FTS4" => reading.Options.Contains("ENABLE_FTS4") || reading.Options.Contains("ENABLE_FTS3"),
        "Loading extensions" => !reading.Options.Contains("OMIT_LOAD_EXTENSION"),
        _ => reading.Options.Contains(feature.Option)
    };

    /// <summary>The module a virtual table uses, from its CREATE VIRTUAL TABLE statement.</summary>
    public static string ModuleOf(string sql) => UsingPattern().Match(sql) is { Success: true } match ? match.Groups[1].Value.ToLowerInvariant() : "";

    [GeneratedRegex(@"\bUSING\s+([A-Za-z_][A-Za-z0-9_]*)", RegexOptions.IgnoreCase)]
    private static partial Regex UsingPattern();

    /// <summary>Whether this build can read a virtual table of a module; empty when it can't tell.</summary>
    public static string Readable(Reading reading, string module) => module switch
    {
        "fts5" => Has(reading, Features[0]) ? "Yes" : "No: FTS5 isn't compiled in",
        "fts3" or "fts4" => Has(reading, Features[1]) ? "Yes" : "No: FTS3 and FTS4 aren't compiled in",
        "rtree" or "rtree_i32" => Has(reading, Features[3]) ? "Yes" : "No: R*Tree isn't compiled in",
        "geopoly" => Has(reading, Features[4]) ? "Yes" : "No: Geopoly isn't compiled in",
        _ => "Needs an extension this build doesn't load"
    };

    public static InsightReport Report(Reading reading, string file)
    {
        string Setting(string name) => reading.Settings.TryGetValue(name, out var value) ? value : "";
        var unreadable = reading.VirtualTables.Count(t => !Readable(reading, t.Module).StartsWith("Yes", StringComparison.Ordinal));
        var facts = ServerFacts.Kept(
            ("File", file),
            ("SQLite", reading.Version),
            ("Journal mode", Setting("journal_mode").ToUpperInvariant()),
            ("Encoding", Setting("encoding")),
            ("Page size", Setting("page_size").Length > 0 ? ServerFacts.Bytes(ServerFacts.Number(Setting("page_size"))) : ""),
            ("Auto-vacuum", SqliteSpace.AutoVacuumName(long.TryParse(Setting("auto_vacuum"), out var vacuum) ? vacuum : 0)),
            ("Application ID", Setting("application_id") is "0" or "" ? "" : Setting("application_id")),
            ("User version", Setting("user_version")),
            ("Virtual tables", reading.VirtualTables.Count == 0 ? "" : $"{reading.VirtualTables.Count:N0}" + (unreadable > 0 ? $" ({unreadable:N0} this build can't read)" : "")),
            ("Quick check", reading.QuickCheck is ["ok"] ? "No problems" : $"{reading.QuickCheck.Count:N0} problems"),
            ("Foreign keys", reading.ForeignKeyProblems.Count == 0 ? "Every reference has its parent row" : $"{reading.ForeignKeyProblems.Count:N0} rows without a parent"));

        // One chip per feature: green when compiled in, grey when not.
        var marks = new List<FigureMark>();
        const double chipWidth = 205, chipHeight = 46;
        for (int i = 0; i < Features.Count; i++)
        {
            var feature = Features[i];
            bool on = Has(reading, feature) && feature.Name != "Loading extensions";
            double x = i % 4 * (chipWidth + 10), y = i / 4 * (chipHeight + 10);
            var state = feature.Name == "Loading extensions" ? "blocked in DB Cowboy" : on ? "compiled in" : "not in this build";
            var tip = $"{feature.Name}: {state}. {feature.Purpose}.";
            marks.Add(new("Rect", x, y, chipWidth, chipHeight, on ? Figures.Series(0) : "track", Tip: tip));
            marks.Add(new("Text", x + 10, y + 7, chipWidth - 20, 0, on ? "on" : "ink", feature.Name, Tip: tip, Size: 12.5, Bold: true));
            marks.Add(new("Text", x + 10, y + 25, chipWidth - 20, 0, on ? "on" : "muted", state, Tip: tip, Size: 11));
        }
        var figure = new Figure(4 * (chipWidth + 10), (Features.Count + 3) / 4 * (chipHeight + 10), marks);

        var options = ServerFacts.Table("Compile option");
        foreach (var option in reading.Options) options.Rows.Add(option);
        var settings = ServerFacts.Table("Setting", "Value");
        foreach (var (name, value) in reading.Settings.OrderBy(s => s.Key, StringComparer.Ordinal)) settings.Rows.Add(name, value);
        var tables = ServerFacts.Table("Table", "Module", "Readable here");
        foreach (var t in reading.VirtualTables) tables.Rows.Add(t.Name, t.Module, Readable(reading, t.Module));
        var problems = ServerFacts.Table("Table", "Row", "Parent table", "Constraint");
        foreach (var p in reading.ForeignKeyProblems) problems.Rows.Add(p.Table, p.Row, p.Parent, p.Key);
        var quick = ServerFacts.Table("Quick check");
        foreach (var line in reading.QuickCheck) quick.Rows.Add(line);
        return new InsightReport(facts, figure,
            "What this SQLite build can do. Loading extensions stays blocked in DB Cowboy, because an extension runs native code from a file; the features compiled in are what's available.",
        [
            new("Settings", "The file's settings, read with PRAGMA.", settings),
            new("Virtual tables", reading.VirtualTables.Count == 0 ? "This file has no virtual tables." : "Virtual tables and whether this build has the module to read them.", tables),
            new("Foreign keys", reading.ForeignKeyProblems.Count == 0 ? "PRAGMA foreign_key_check found every referenced parent row." : "Rows whose parent row is missing, from PRAGMA foreign_key_check.", problems),
            new("Quick check", "PRAGMA quick_check: the structure of every page, without the slower index cross-checks of the full integrity check.", quick),
            new("Compile options", "Every option this SQLite build was compiled with.", options)
        ]);
    }

    /// <summary>The settings read for the file, as PRAGMA names.</summary>
    public static readonly string[] SettingNames =
        ["journal_mode", "page_size", "page_count", "freelist_count", "encoding", "auto_vacuum", "application_id", "user_version", "schema_version", "wal_autocheckpoint", "cache_size", "synchronous"];
}
