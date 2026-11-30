using System.Globalization;

namespace DbCowboy;

internal static class CommandSearch
{
    internal const int Limit = 40;

    internal static IReadOnlyList<string> Matches(string query, IEnumerable<string> commands)
    {
        var terms = query.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
        var comparer = CultureInfo.CurrentCulture.CompareInfo;
        return commands.Where(command => terms.All(term => comparer.IndexOf(command, term, CompareOptions.IgnoreCase) >= 0))
            .Take(Limit).ToArray();
    }

    internal static string? Resolve(string? chosen, string query, IReadOnlyDictionary<string, Action> commands)
    {
        if (chosen is not null) return commands.ContainsKey(chosen) ? chosen : null;
        if (string.IsNullOrWhiteSpace(query)) return null;
        return Matches(query, commands.Keys).FirstOrDefault();
    }
}
