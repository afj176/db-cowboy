using System.Data;
using System.Globalization;

namespace DbCowboy;

/// <summary>
/// What a server says about itself and what is running on it, the same shape for every engine: a short list of
/// facts, and a table of current activity with a note on what it covers (or why it is unavailable).
/// </summary>
public sealed record ServerOverview(IReadOnlyList<ServerFact> Facts, DataTable Activity, string ActivityNote);

public sealed record ServerFact(string Name, string Value);

internal static class ServerFacts
{
    /// <summary>The text, or the fallback when the text is empty.</summary>
    public static string OrIfEmpty(this string text, string fallback) => text.Length > 0 ? text : fallback;

    /// <summary>"3 days 4 h", "5 h 12 min" or "42 s" from a count of seconds.</summary>
    public static string Uptime(double seconds)
    {
        if (!double.IsFinite(seconds) || seconds < 0) return "";
        var span = TimeSpan.FromSeconds(seconds);
        return span.TotalDays >= 1 ? $"{(int)span.TotalDays} days {span.Hours} h"
            : span.TotalHours >= 1 ? $"{span.Hours} h {span.Minutes} min"
            : span.TotalMinutes >= 1 ? $"{span.Minutes} min {span.Seconds} s" : $"{span.Seconds} s";
    }

    /// <summary>"1.4 GB" from a count of bytes.</summary>
    public static string Bytes(double bytes)
    {
        string[] units = ["bytes", "KB", "MB", "GB", "TB"];
        int unit = 0;
        while (bytes >= 1024 && unit < units.Length - 1) { bytes /= 1024; unit++; }
        return unit == 0 ? $"{bytes:N0} bytes" : $"{bytes:N1} {units[unit]}";
    }

    /// <summary>"97.4%" from hits and misses, or empty when nothing was counted.</summary>
    public static string HitRate(double hits, double misses) =>
        hits + misses <= 0 ? "" : (hits / (hits + misses)).ToString("P1", CultureInfo.InvariantCulture);

    public static double Number(string? value) =>
        double.TryParse(value, NumberStyles.Float, CultureInfo.InvariantCulture, out var number) ? number : double.NaN;

    public static DataTable Table(params string[] columns)
    {
        var table = new DataTable { Locale = CultureInfo.InvariantCulture };
        foreach (var column in columns) table.Columns.Add(column, typeof(string));
        return table;
    }

    /// <summary>Keeps facts that have a value, in order.</summary>
    public static IReadOnlyList<ServerFact> Kept(params (string Name, string? Value)[] facts) =>
        facts.Where(fact => !string.IsNullOrWhiteSpace(fact.Value)).Select(fact => new ServerFact(fact.Name, fact.Value!)).ToArray();
}
