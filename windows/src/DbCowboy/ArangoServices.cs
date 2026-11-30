using System.Globalization;
using System.Text.Json;

namespace DbCowboy;

/// <summary>
/// ArangoDB's extension points (README, ArangoDB services): the Foxx microservices mounted in the database, with their
/// version, development mode and manifest, and the user-defined AQL functions with their code. The lists only read.
/// </summary>
internal static class ArangoServices
{
    public sealed record Service(string Mount, string Name, string Version, bool Development, bool Legacy, string Description, string Author, string License);
    public sealed record Function(string Name, bool Deterministic, string Code);
    public sealed record Reading(IReadOnlyList<Service> Services, string ServiceNote, IReadOnlyList<Function> Functions, string FunctionNote);

    public static Service ReadService(JsonElement item, JsonElement? details)
    {
        static string Text(JsonElement value, string name) => value.ValueKind == JsonValueKind.Object && value.TryGetProperty(name, out var member)
            ? member.ValueKind == JsonValueKind.String ? member.GetString() ?? "" : member.ValueKind is JsonValueKind.Null or JsonValueKind.Undefined ? "" : member.GetRawText() : "";
        static bool Flag(JsonElement value, string name) => value.TryGetProperty(name, out var member) && member.ValueKind == JsonValueKind.True;
        var manifest = details is { ValueKind: JsonValueKind.Object } d && d.TryGetProperty("manifest", out var m) ? m : default;
        return new(Text(item, "mount"), Text(item, "name"), Text(item, "version"), Flag(item, "development"), Flag(item, "legacy"),
            Text(manifest, "description"), Text(manifest, "author"), Text(manifest, "license"));
    }

    public static Function ReadFunction(JsonElement item) => new(
        item.GetProperty("name").GetString() ?? "", item.TryGetProperty("isDeterministic", out var flag) && flag.ValueKind == JsonValueKind.True,
        item.TryGetProperty("code", out var code) ? code.GetString() ?? "" : "");

    public static InsightReport Report(Reading reading)
    {
        var namespaces = reading.Functions.Select(f => f.Name.Contains("::") ? f.Name[..f.Name.LastIndexOf("::", StringComparison.Ordinal)] : "")
            .Distinct().OrderBy(n => n, StringComparer.Ordinal).ToList();
        var facts = ServerFacts.Kept(
            ("Foxx services", reading.ServiceNote.Length > 0 ? "" : reading.Services.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("In development mode", reading.Services.Count(s => s.Development) is var dev and > 0 ? dev.ToString("N0", CultureInfo.InvariantCulture) : ""),
            ("AQL functions", reading.FunctionNote.Length > 0 ? "" : reading.Functions.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Function namespaces", string.Join(", ", namespaces.Where(n => n.Length > 0))));
        var services = ServerFacts.Table("Mount", "Service", "Version", "Mode", "Description", "Author", "Licence");
        foreach (var s in reading.Services.OrderBy(s => s.Mount, StringComparer.Ordinal))
            services.Rows.Add(s.Mount, s.Name, s.Version, s.Development ? "Development" : s.Legacy ? "Legacy" : "Production", s.Description, s.Author, s.License);
        var functions = ServerFacts.Table("Function", "Deterministic", "Code");
        foreach (var f in reading.Functions.OrderBy(f => f.Name, StringComparer.Ordinal))
        {
            var code = string.Join(' ', f.Code.Split((char[])['\n', '\r', '\t'], StringSplitOptions.RemoveEmptyEntries).Select(part => part.Trim()));
            functions.Rows.Add(f.Name, f.Deterministic ? "Yes" : "No", code.Length > 300 ? code[..300] + "…" : code);
        }
        var caption = reading.Services.Count == 0 && reading.Functions.Count == 0
            ? "This database has no Foxx services or user-defined AQL functions."
            : "Foxx services run JavaScript inside ArangoDB under their own URL; user-defined AQL functions extend AQL. Both are listed here and never changed.";
        return new InsightReport(facts, null, caption,
        [
            new("Foxx services", reading.ServiceNote.Length > 0 ? reading.ServiceNote : reading.Services.Count == 0 ? "No Foxx services are mounted in this database (system services aside)." : "Services mounted in this database, from /_api/foxx.", services),
            new("AQL functions", reading.FunctionNote.Length > 0 ? reading.FunctionNote : reading.Functions.Count == 0 ? "No user-defined AQL functions are registered." : "User-defined AQL functions, from /_api/aqlfunction.", functions)
        ]);
    }
}
