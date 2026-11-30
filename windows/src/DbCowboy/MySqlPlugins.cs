using System.Data;
using System.Globalization;

namespace DbCowboy;

/// <summary>
/// MySQL and MariaDB plugins and components, their equivalent of PostgreSQL extensions (README, MySQL plugins):
/// every plugin with its type, status and licence from information_schema; on MariaDB also the plugins that are
/// available but not installed (ALL_PLUGINS); storage engines; and MySQL components when the account may read them.
/// </summary>
internal static class MySqlPlugins
{
    public sealed record Plugin(string Name, string Version, string Status, string Type, string Library, string Author,
        string Description, string License, string Load, string Maturity);

    public sealed class Reading
    {
        public bool MariaDb { get; set; }
        public string Version { get; set; } = "";
        public List<Plugin> Plugins { get; } = [];
        public bool ListsAvailable { get; set; }
        public DataTable? Engines { get; set; }
        public string EngineNote { get; set; } = "";
        public DataTable? Components { get; set; }
        public string ComponentNote { get; set; } = "";
    }

    /// <summary>MariaDB's ALL_PLUGINS adds the plugins a server could load; MySQL has only the installed ones.</summary>
    public static string PluginQuery(bool allPlugins) => $"""
        SELECT PLUGIN_NAME, COALESCE(PLUGIN_VERSION, ''), COALESCE(PLUGIN_STATUS, ''), COALESCE(PLUGIN_TYPE, ''), COALESCE(PLUGIN_LIBRARY, ''),
               COALESCE(PLUGIN_AUTHOR, ''), COALESCE(PLUGIN_DESCRIPTION, ''), COALESCE(PLUGIN_LICENSE, ''), COALESCE(LOAD_OPTION, ''),
               {(allPlugins ? "COALESCE(PLUGIN_MATURITY, '')" : "''")}
        FROM information_schema.{(allPlugins ? "ALL_PLUGINS" : "PLUGINS")}
        ORDER BY PLUGIN_TYPE, PLUGIN_NAME
        """;

    public const string EngineQuery = """
        SELECT ENGINE AS `Engine`, SUPPORT AS `Support`, COALESCE(TRANSACTIONS, '') AS `Transactions`, COALESCE(COMMENT, '') AS `Description`
        FROM information_schema.ENGINES ORDER BY SUPPORT = 'DEFAULT' DESC, SUPPORT = 'YES' DESC, ENGINE
        """;

    public const string ComponentQuery = "SELECT component_id AS `Id`, component_urn AS `Component` FROM mysql.component ORDER BY component_id";

    static bool Installed(Plugin p) => !p.Status.Equals("NOT INSTALLED", StringComparison.OrdinalIgnoreCase);

    public static InsightReport Report(Reading reading)
    {
        var installed = reading.Plugins.Where(Installed).ToList();
        var available = reading.Plugins.Where(p => !Installed(p)).ToList();
        var active = installed.Count(p => p.Status.Equals("ACTIVE", StringComparison.OrdinalIgnoreCase));
        var defaultEngine = reading.Engines?.Rows.Cast<DataRow>().FirstOrDefault(r => (string)r["Support"] == "DEFAULT")?["Engine"] as string ?? "";
        var facts = ServerFacts.Kept(
            ("Server", reading.Version),
            ("Installed plugins", $"{installed.Count:N0} ({active:N0} active)"),
            ("Available to install", reading.ListsAvailable ? available.Count.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("Default storage engine", defaultEngine),
            ("Authentication", string.Join(", ", installed.Where(p => p.Type == "AUTHENTICATION" && p.Status == "ACTIVE").Select(p => p.Name))),
            ("Components", reading.Components?.Rows.Count.ToString("N0", CultureInfo.InvariantCulture) ?? ""));

        // Plugins by type: active, inactive or disabled, and (MariaDB) available to install.
        var types = reading.Plugins.Select(p => p.Type).Where(t => t.Length > 0).Distinct().OrderBy(t => t, StringComparer.Ordinal).ToList();
        var most = Math.Max(1, types.Max(t => reading.Plugins.Count(p => p.Type == t)));
        var rows = types.Select(type =>
        {
            int on = installed.Count(p => p.Type == type && p.Status == "ACTIVE"), off = installed.Count(p => p.Type == type && p.Status != "ACTIVE"),
                more = available.Count(p => p.Type == type);
            return new Figures.BarRow(type.ToLowerInvariant(),
            [
                new((double)on / most, Figures.Series(0), $"{type}: {on:N0} active"),
                new((double)off / most, "muted", $"{type}: {off:N0} installed but not active"),
                new((double)more / most, "soft", $"{type}: {more:N0} available to install")
            ], $"{on:N0} active" + (more > 0 ? $" · {more:N0} more" : ""));
        }).ToList();
        var caption = types.Count == 0 ? "The server listed no plugins."
            : "Plugins by type: green are active, grey are installed but not active" + (reading.ListsAvailable ? ", light green are available to install." : ".") +
              (reading.ListsAvailable && available.Count > 0
                  ? " Installing one uses INSTALL SONAME and needs INSERT on mysql.plugin; DB Cowboy is read-only, so run it from a client that writes."
                  : "");

        var installedTable = ServerFacts.Table("Plugin", "Type", "Status", "Version", "Library", "Licence", "Load", "Description");
        foreach (var p in installed)
            installedTable.Rows.Add(p.Name, p.Type, p.Status, p.Version, p.Library.Length == 0 ? "Built in" : p.Library, p.License, p.Load, p.Description);
        var availableTable = ServerFacts.Table("Plugin", "Type", "Library", "Maturity", "Version", "Description");
        foreach (var p in available) availableTable.Rows.Add(p.Name, p.Type, p.Library, p.Maturity, p.Version, p.Description);
        var sections = new List<InsightSection>
        {
            new("Installed", "Every plugin the server has loaded or registered, by type.", installedTable)
        };
        if (reading.ListsAvailable)
            sections.Add(new("Available", available.Count == 0 ? "Every plugin this server ships is already installed." :
                "Plugins in the server's plugin directory that aren't installed (MariaDB lists them in ALL_PLUGINS).", availableTable));
        sections.Add(new("Storage engines", reading.EngineNote.Length > 0 ? reading.EngineNote : "Table storage engines and whether this server supports them.",
            reading.Engines ?? ServerFacts.Table("Engine", "Support", "Transactions", "Description")));
        if (!reading.MariaDb)
            sections.Add(new("Components", reading.ComponentNote.Length > 0 ? reading.ComponentNote : "Components installed with INSTALL COMPONENT, from mysql.component.",
                reading.Components ?? ServerFacts.Table("Id", "Component")));
        return new InsightReport(facts, rows.Count == 0 ? null : Figures.Bars(rows, 860, 200, 150), caption, sections);
    }
}
