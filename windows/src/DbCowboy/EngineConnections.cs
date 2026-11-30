using System.Text;
using System.Text.Json.Serialization;

namespace DbCowboy;

/// <summary>
/// A saved connection for one of the other engines (MongoDB, Redis, SQLite, MySQL/MariaDB, ArangoDB, CQL). The address
/// never carries the password; see the README, Saved connections.
/// </summary>
public sealed record EngineConnection
{
    [JsonPropertyName("id")] public Guid Id { get; init; } = Guid.NewGuid();
    /// <summary>mongodb, redis, sqlite, mysql, arango or cql.</summary>
    [JsonPropertyName("engine")] public string Engine { get; set; } = "";
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    /// <summary>The connection URI with the password removed; for SQLite, the file path.</summary>
    [JsonPropertyName("address")] public string Address { get; set; } = "";
    /// <summary>ask, session or system, as for PostgreSQL profiles.</summary>
    [JsonPropertyName("passwordPolicy")] public string PasswordPolicy { get; set; } = "system";
    [JsonPropertyName("favorite")] public bool Favorite { get; set; }
    [JsonPropertyName("production")] public bool Production { get; set; }
    [JsonPropertyName("lastConnected")] public DateTimeOffset? LastConnected { get; set; }
    public override string ToString() => (Favorite ? "★ " : "") + Name;
}

public static class EngineConnections
{
    public const string ConnectionsFile = "engine-connections.json", SecretsFile = "engine-secrets.json";
    public static readonly string[] Engines = ["mongodb", "redis", "sqlite", "mysql", "arango", "cql"];
    public static readonly string[] Policies = ["system", "session", "ask"];
    public static readonly string[] PolicyLabels = ["Save for this account", "This session only", "Ask every time"];
    // Engine secrets are protected for this purpose only, so they cannot be opened as a PostgreSQL profile secret.
    static readonly byte[] Entropy = Encoding.UTF8.GetBytes("DB Cowboy engine connection secret v1");

    public static string Label(string engine) => engine switch
    {
        "mongodb" => "MongoDB", "redis" => "Redis", "sqlite" => "SQLite", "mysql" => "MySQL / MariaDB",
        "arango" => "ArangoDB", "cql" => "Cassandra / ScyllaDB", _ => engine
    };

    /// <summary>One engine's saved connections: favorites first, then the most recent, then by name.</summary>
    public static IEnumerable<EngineConnection> Ordered(IEnumerable<EngineConnection> all, string engine) =>
        all.Where(c => c.Engine == engine).OrderByDescending(c => c.Favorite).ThenByDescending(c => c.LastConnected)
            .ThenBy(c => c.Name, StringComparer.OrdinalIgnoreCase);

    /// <summary>Every engine's connections that have been opened, most recent first.</summary>
    public static IEnumerable<EngineConnection> Recent(IEnumerable<EngineConnection> all) =>
        all.Where(c => c.LastConnected != null).OrderByDescending(c => c.LastConnected);

    public static List<EngineConnection> Upsert(IEnumerable<EngineConnection> all, EngineConnection value) =>
        all.Any(c => c.Id == value.Id) ? all.Select(c => c.Id == value.Id ? value : c).ToList() : all.Append(value).ToList();

    static Dictionary<string, string> Secrets() => Store.Read<Dictionary<string, string>>(SecretsFile) ?? [];

    /// <summary>The password kept for this account, or null when none is kept.</summary>
    [System.Runtime.Versioning.SupportedOSPlatform("windows")]
    public static string? Secret(Guid id) => Secrets().TryGetValue(id.ToString(), out var value) ? Store.Unprotect(value, Entropy) : null;

    /// <summary>Keeps <paramref name="secret"/> for this account under the connection's id; null or empty removes it.</summary>
    [System.Runtime.Versioning.SupportedOSPlatform("windows")]
    public static void SetSecret(Guid id, string? secret)
    {
        var secrets = Secrets();
        bool changed = string.IsNullOrEmpty(secret) ? secrets.Remove(id.ToString()) : true;
        if (!string.IsNullOrEmpty(secret)) secrets[id.ToString()] = Store.Protect(secret, Entropy);
        if (changed) Store.Write(SecretsFile, secrets);
    }
}
