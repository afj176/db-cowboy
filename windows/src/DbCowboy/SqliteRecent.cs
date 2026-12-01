using System.Globalization;
using System.Text.Json.Serialization;

namespace DbCowboy;

/// <summary>A SQLite file opened recently: its path, its size when it was opened, and when.</summary>
public sealed record SqliteRecentFile
{
    [JsonPropertyName("path")] public string Path { get; init; } = "";
    [JsonPropertyName("bytes")] public long Bytes { get; init; }
    [JsonPropertyName("opened")] public DateTimeOffset Opened { get; init; }
}

/// <summary>
/// Recent SQLite files (README, SQLite recent files), kept in sqlite-recent.json in DB Cowboy's local settings and
/// nowhere else: the newest first, one entry per file, at most twelve. Saved connections stay separate; a recent file
/// that is also saved shows its saved name.
/// </summary>
public static class SqliteRecent
{
    public const string File = "sqlite-recent.json";
    public const int Kept = 12;

    /// <summary>The list with this file first; an earlier entry for the same path is replaced.</summary>
    public static List<SqliteRecentFile> Add(IEnumerable<SqliteRecentFile> list, string path, long bytes, DateTimeOffset opened) =>
        list.Where(f => !string.Equals(f.Path, path, StringComparison.OrdinalIgnoreCase))
            .Prepend(new SqliteRecentFile { Path = path, Bytes = bytes, Opened = opened })
            .OrderByDescending(f => f.Opened).Take(Kept).ToList();

    /// <summary>"orders.db · 1.2 MB · today 14:05", with the saved name in front of the file name when it has one.</summary>
    public static string Label(SqliteRecentFile file, DateTimeOffset now, string? savedName = null)
    {
        var name = System.IO.Path.GetFileName(file.Path);
        var local = file.Opened.ToLocalTime();
        var when = local.Date == now.ToLocalTime().Date ? "today " + local.ToString("HH:mm", CultureInfo.InvariantCulture)
            : local.Date == now.ToLocalTime().Date.AddDays(-1) ? "yesterday " + local.ToString("HH:mm", CultureInfo.InvariantCulture)
            : local.ToString(local.Year == now.ToLocalTime().Year ? "MMM d" : "MMM d, yyyy", CultureInfo.InvariantCulture);
        return $"{(string.IsNullOrEmpty(savedName) || savedName == name ? name : $"{savedName} ({name})")} · {ServerFacts.Bytes(file.Bytes)} · {when}";
    }

    /// <summary>The file to open from a drop: the first dropped path that is a file, or null when none is.</summary>
    public static string? Dropped(IEnumerable<string> paths) => paths.FirstOrDefault(p => !string.IsNullOrEmpty(p) && System.IO.File.Exists(p));
}
