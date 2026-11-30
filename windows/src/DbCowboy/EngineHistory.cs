namespace DbCowboy;

/// <summary>A query run against one of the non-PostgreSQL engines. The text and parameters never include a password.</summary>
public sealed record EngineQuery(string Engine, string Identity, string Text, string Parameters, DateTime At, int Rows, long Milliseconds)
{
    public override string ToString()
    {
        var line = string.Join(' ', Text.Split((char[])['\r', '\n', '\t'], StringSplitOptions.RemoveEmptyEntries).Select(part => part.Trim()));
        return $"{At.ToLocalTime():MMM d, HH:mm} · {(line.Length > 80 ? line[..80] + "…" : line)}";
    }
}

/// <summary>A query saved by name for one engine. Saved queries are shared by that engine's connections.</summary>
public sealed record EngineSavedQuery(string Engine, string Name, string Text, string Parameters, DateTime At)
{
    public override string ToString() => Name;
}

/// <summary>
/// Recent queries for the engine workspaces, kept per engine and connection in engine-history.json. The newest come
/// first; running the same text again moves it to the top instead of adding a copy.
/// </summary>
public static class EngineHistory
{
    public const string File = "engine-history.json";
    const int PerConnection = 50, Total = 500;
    static List<EngineQuery>? entries;

    static List<EngineQuery> Entries()
    {
        if (entries is not null) return entries;
        // An unreadable file is kept aside and left alone for this session (see Store.Load), so history starts empty
        // without replacing what the file held.
        entries = Store.Load<List<EngineQuery>>(File, []) ?? [];
        return entries;
    }

    public static IReadOnlyList<EngineQuery> For(string engine, string identity) =>
        Entries().Where(item => item.Engine == engine && item.Identity == identity).ToArray();

    public const string SavedFile = "engine-saved-queries.json";
    static List<EngineSavedQuery>? saved;

    static List<EngineSavedQuery> SavedEntries() => saved ??= Store.Load<List<EngineSavedQuery>>(SavedFile, []) ?? [];

    public static IReadOnlyList<EngineSavedQuery> Saved(string engine) =>
        SavedEntries().Where(item => item.Engine == engine).OrderBy(item => item.Name, StringComparer.CurrentCultureIgnoreCase).ToArray();

    /// <summary>Saves a query under a name, replacing one of the same name for that engine.</summary>
    public static void Save(EngineSavedQuery query)
    {
        var list = SavedEntries();
        list.RemoveAll(item => item.Engine == query.Engine && string.Equals(item.Name, query.Name, StringComparison.CurrentCultureIgnoreCase));
        list.Add(query);
        Store.Write(SavedFile, list);
    }

    public static void Delete(string engine, string name)
    {
        var list = SavedEntries();
        if (list.RemoveAll(item => item.Engine == engine && item.Name == name) > 0) Store.Write(SavedFile, list);
    }

    public static void Add(EngineQuery query)
    {
        var list = Entries();
        list.RemoveAll(item => item.Engine == query.Engine && item.Identity == query.Identity && item.Text == query.Text && item.Parameters == query.Parameters);
        list.Insert(0, query);
        var kept = new List<EngineQuery>();
        foreach (var group in list.GroupBy(item => (item.Engine, item.Identity)))
            kept.AddRange(group.Take(PerConnection));
        entries = kept.OrderByDescending(item => item.At).Take(Total).ToList();
        try { Store.Write(File, entries); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidOperationException) { }
    }
}
