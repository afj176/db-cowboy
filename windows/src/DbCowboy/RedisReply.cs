using System.Globalization;

namespace DbCowboy;

/// <summary>
/// A Redis reply as plain data, so the Redis views read SLOWLOG, XINFO, CLUSTER SHARDS, COMMAND DOCS and the like the
/// same way whichever client fetched them. Text holds strings, numbers and status replies; Items holds arrays (and
/// RESP3 maps flattened to name, value pairs); Error is an error reply; neither set is a nil reply.
/// </summary>
internal sealed record RedisNode(string? Text, IReadOnlyList<RedisNode>? Items, bool Error = false)
{
    public static readonly RedisNode Nil = new(null, null);
    public static RedisNode Of(string text) => new(text, null);
    public static RedisNode Of(long number) => new(number.ToString(CultureInfo.InvariantCulture), null);
    public static RedisNode List(params RedisNode[] items) => new(null, items);
    public static RedisNode Failure(string detail) => new(detail, null, true);

    public bool IsNil => Text is null && Items is null;
    public IReadOnlyList<RedisNode> All => Items ?? [];
    public string Value => Error ? "" : Text ?? "";
    public long Number => long.TryParse(Text, NumberStyles.Integer, CultureInfo.InvariantCulture, out var n) ? n : 0;
    public long? MaybeNumber => !Error && long.TryParse(Text, NumberStyles.Integer, CultureInfo.InvariantCulture, out var n) ? n : null;
    public double Real => double.TryParse(Text, NumberStyles.Float, CultureInfo.InvariantCulture, out var n) ? n : double.NaN;

    /// <summary>The value after a name in a flat name, value reply (XINFO, CLUSTER SHARDS, COMMAND DOCS), or nil.</summary>
    public RedisNode Get(string name)
    {
        var items = All;
        for (int i = 0; i + 1 < items.Count; i += 2)
            if (string.Equals(items[i].Text, name, StringComparison.OrdinalIgnoreCase)) return items[i + 1];
        return Nil;
    }

    public bool Denied => Error && Text is { } detail &&
        (detail.StartsWith("NOPERM", StringComparison.Ordinal) || detail.Contains("permission", StringComparison.OrdinalIgnoreCase));

    public bool Unknown => Error && (Text ?? "").StartsWith("ERR unknown", StringComparison.OrdinalIgnoreCase);

    /// <summary>The reply as one line: strings as they are, arrays as their parts in brackets.</summary>
    public string Flat => Items is { } items ? "[" + string.Join(", ", items.Select(i => i.Flat)) + "]" : Text ?? "(nil)";
}
