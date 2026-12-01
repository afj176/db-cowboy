using System.Globalization;
using System.Text;
using System.Text.Json;

namespace DbCowboy;

// Reviewed typed edits on Redis keys (README, Redis): the engine-neutral part. A change is staged with the state of
// its key when it was staged (TYPE and a SHA-256 digest of DUMP), shown in review as the exact commands it runs, and
// applied with the rest of the batch in one WATCH … MULTI … EXEC (RedisWorkspace.Edits.cs). Nothing here touches
// WinUI, so the checks project compiles it as it ships. The window side is MainWindow.RedisEdits.cs.

internal enum RedisEditKind
{
    StringSet, HashSet, HashDelete, ListPushLeft, ListPushRight, ListSet, ListRemove, SetAdd, SetRemove,
    ZsetAdd, ZsetRemove, StreamAdd, StreamDelete, JsonSet, Expire, Persist, Rename, Delete, Create
}

/// <summary>A key as a change found it when it was staged: its type ("none" when missing) and a digest of DUMP.</summary>
internal sealed record RedisKeyState(string Type, string Digest)
{
    public static readonly RedisKeyState Missing = new("none", "");
    public bool Exists => Type != "none";
    public string Review => Exists ? $"{RedisEdits.TypeLabel(Type)} · DUMP SHA-256 {Digest[..Math.Min(16, Digest.Length)]}…" : "No such key";
}

/// <summary>
/// One staged change to one key. <see cref="Part"/> is the hash field, set or sorted set member, stream entry ID,
/// JSON path or the new name; <see cref="Value"/> the string, field value, list element or JSON text. <see cref="Before"/>
/// is what the part held when the change was staged, as the review shows it.
/// </summary>
internal sealed record RedisChange(RedisEditKind Kind, byte[] Key)
{
    public byte[] Part { get; init; } = [];
    public byte[] Value { get; init; } = [];
    public string Score { get; init; } = "";
    public long Index { get; init; }
    public long Milliseconds { get; init; }
    /// <summary>The type a new key is created as: string, hash, list, set, zset, stream or ReJSON-RL.</summary>
    public string Type { get; init; } = "";
    public IReadOnlyList<(byte[] Field, byte[] Value)> Fields { get; init; } = [];
    /// <summary>The value a removed list element is first set to, so LREM removes that one element and no other.</summary>
    public byte[] Marker { get; init; } = [];
    public RedisKeyState Original { get; init; } = RedisKeyState.Missing;
    /// <summary>A rename's new name as it was when staged: always missing.</summary>
    public RedisKeyState? Destination { get; init; }
    public string Before { get; init; } = "";

    /// <summary>Every key the change touches: its key, and a rename's new name.</summary>
    public IEnumerable<byte[]> Keys => Kind == RedisEditKind.Rename ? [Key, Part] : [Key];

    public string Caption(int number) => $"{number}. {RedisEdits.KindName(Kind, Type)} · {RedisWorkspace.Display(Key)}";
    public string Title => $"{RedisEdits.KindName(Kind, Type)} · {RedisWorkspace.Display(Key)}";
}

/// <summary>The staged batch of the Redis workspace: at most 1,000 changes, each target at most once.</summary>
internal sealed class RedisEditBatch
{
    public const int Limit = 1000;
    readonly List<RedisChange> changes = [];
    public IReadOnlyList<RedisChange> Changes => changes;
    public int Count => changes.Count;

    /// <summary>Adds the change, or says why it can't be staged. On a cluster every key in a batch shares one slot.</summary>
    public string? Add(RedisChange change, bool cluster)
    {
        if (changes.Count >= Limit) return $"A batch holds at most {Limit:N0} changes. Review and apply or discard the staged changes first.";
        if (RedisEdits.Conflict(changes, change) is { } conflict) return conflict;
        if (cluster && changes.Count > 0)
        {
            var slot = RedisCluster.KeySlot(changes[0].Key);
            if (change.Keys.Any(key => RedisCluster.KeySlot(key) != slot))
                return RedisEdits.SlotRule;
        }
        else if (cluster && change.Kind == RedisEditKind.Rename && RedisCluster.KeySlot(change.Key) != RedisCluster.KeySlot(change.Part))
            return RedisEdits.SlotRule;
        changes.Add(change);
        return null;
    }

    public bool Remove(RedisChange change) => changes.Remove(change);
    public void Clear() => changes.Clear();
    public string Summary => RedisEdits.Summary(changes);
}

internal static class RedisEdits
{
    public const string SlotRule = "On a Redis Cluster one batch can only change keys in one hash slot, so that it applies atomically on one node. " +
        "Keys that share a {hash tag} share a slot. Apply or discard the staged changes first.";

    /// <summary>The types a new key can be created as, with their names.</summary>
    public static readonly IReadOnlyList<(string Type, string Name)> CreatableTypes =
        [("string", "String"), ("hash", "Hash"), ("list", "List"), ("set", "Set"), ("zset", "Sorted set"), ("stream", "Stream"), ("ReJSON-RL", "JSON")];

    public static string KindName(RedisEditKind kind, string type = "") => kind switch
    {
        RedisEditKind.StringSet => "Set value",
        RedisEditKind.HashSet => "Set field",
        RedisEditKind.HashDelete => "Delete field",
        RedisEditKind.ListPushLeft => "Push left",
        RedisEditKind.ListPushRight => "Push right",
        RedisEditKind.ListSet => "Set element",
        RedisEditKind.ListRemove => "Remove element",
        RedisEditKind.SetAdd => "Add member",
        RedisEditKind.SetRemove => "Remove member",
        RedisEditKind.ZsetAdd => "Set score",
        RedisEditKind.ZsetRemove => "Remove member",
        RedisEditKind.StreamAdd => "Add entry",
        RedisEditKind.StreamDelete => "Delete entry",
        RedisEditKind.JsonSet => "Set JSON path",
        RedisEditKind.Expire => "Set TTL",
        RedisEditKind.Persist => "Remove TTL",
        RedisEditKind.Rename => "Rename",
        RedisEditKind.Delete => "Delete key",
        _ => "Create " + (CreatableTypes.FirstOrDefault(t => t.Type == type).Name ?? "key").ToLowerInvariant()
    };

    /// <summary>A key type in words: "sorted set" for zset, "JSON" for ReJSON-RL.</summary>
    public static string TypeLabel(string type) => type == "zset" ? "sorted set" : RedisModules.TypeName(type);

    /// <summary>The type a change needs its key to have; "none" for a new key.</summary>
    public static string? RequiredType(RedisEditKind kind) => kind switch
    {
        RedisEditKind.StringSet => "string",
        RedisEditKind.HashSet or RedisEditKind.HashDelete => "hash",
        RedisEditKind.ListPushLeft or RedisEditKind.ListPushRight or RedisEditKind.ListSet or RedisEditKind.ListRemove => "list",
        RedisEditKind.SetAdd or RedisEditKind.SetRemove => "set",
        RedisEditKind.ZsetAdd or RedisEditKind.ZsetRemove => "zset",
        RedisEditKind.StreamAdd or RedisEditKind.StreamDelete => "stream",
        RedisEditKind.JsonSet => "ReJSON-RL",
        RedisEditKind.Create => "none",
        _ => null
    };

    static bool WholeKey(RedisEditKind kind) => kind is RedisEditKind.Rename or RedisEditKind.Delete or RedisEditKind.Create;
    static bool Ttl(RedisEditKind kind) => kind is RedisEditKind.Expire or RedisEditKind.Persist;
    /// <summary>Changes after which list positions no longer match what was read.</summary>
    static bool Shifts(RedisEditKind kind) => kind is RedisEditKind.ListPushLeft or RedisEditKind.ListRemove;
    static bool ByPosition(RedisEditKind kind) => kind is RedisEditKind.ListSet or RedisEditKind.ListRemove;

    /// <summary>The part of a key a change targets, or null when several changes may share it (pushes, stream adds).</summary>
    static string? Target(RedisChange change) => change.Kind switch
    {
        RedisEditKind.StringSet => "value",
        RedisEditKind.HashSet or RedisEditKind.HashDelete => "field:" + Convert.ToHexString(change.Part),
        RedisEditKind.SetAdd or RedisEditKind.SetRemove or RedisEditKind.ZsetAdd or RedisEditKind.ZsetRemove => "member:" + Convert.ToHexString(change.Part),
        RedisEditKind.StreamDelete => "entry:" + Convert.ToHexString(change.Part),
        RedisEditKind.ListSet or RedisEditKind.ListRemove => "index:" + change.Index.ToString(CultureInfo.InvariantCulture),
        _ => null
    };

    static bool Same(byte[] a, byte[] b) => a.AsSpan().SequenceEqual(b);

    /// <summary>Why a change can't join the staged ones, or null.</summary>
    public static string? Conflict(IReadOnlyList<RedisChange> staged, RedisChange change)
    {
        var name = RedisWorkspace.Display(change.Key);
        foreach (var key in change.Keys)
        {
            var shown = RedisWorkspace.Display(key);
            var touching = staged.Where(c => c.Keys.Any(k => Same(k, key))).ToList();
            if (touching.Count == 0) continue;
            if (touching.Any(c => WholeKey(c.Kind)) || WholeKey(change.Kind))
                return $"{shown} already has a pending change. Apply or discard that batch first.";
        }
        var same = staged.Where(c => Same(c.Key, change.Key)).ToList();
        if (Ttl(change.Kind) && same.Any(c => Ttl(c.Kind)))
            return $"{name} already has a pending TTL change. Apply or discard that batch first.";
        if (Target(change) is { } target && same.Any(c => Target(c) == target))
            return $"{Noun(change.Kind)} of {name} already has a pending change. Apply or discard that batch first.";
        if (ByPosition(change.Kind) && same.Any(c => Shifts(c.Kind)) || Shifts(change.Kind) && same.Any(c => ByPosition(c.Kind) && c.Kind == RedisEditKind.ListRemove))
            return $"Positions in {name} shift after its pending removal or left push. Apply or discard that batch first.";
        if (change.Kind == RedisEditKind.JsonSet)
        {
            var path = Encoding.UTF8.GetString(change.Part);
            foreach (var other in same.Where(c => c.Kind == RedisEditKind.JsonSet).Select(c => Encoding.UTF8.GetString(c.Part)))
                if (path == other || Nested(path, other) || Nested(other, path))
                    return $"{name} already has a pending change at {other}, which overlaps {path}. Apply or discard that batch first.";
        }
        return null;
    }

    static string Noun(RedisEditKind kind) => kind switch
    {
        RedisEditKind.StringSet => "The value",
        RedisEditKind.ListSet or RedisEditKind.ListRemove => "This element",
        RedisEditKind.HashSet or RedisEditKind.HashDelete => "This field",
        RedisEditKind.StreamDelete => "This entry",
        _ => "This member"
    };

    /// <summary>Whether a JSON path lies inside another: $.a.b inside $.a, $.a[0] inside $.a.</summary>
    static bool Nested(string inner, string outer) =>
        outer == "$" || inner.Length > outer.Length && inner.StartsWith(outer, StringComparison.Ordinal) && inner[outer.Length] is '.' or '[';

    /// <summary>"3 pending changes · 2 keys · nothing has been written yet".</summary>
    public static string Summary(IReadOnlyList<RedisChange> changes)
    {
        if (changes.Count == 0) return "No pending changes";
        var keys = changes.SelectMany(c => c.Keys).Select(Convert.ToHexString).Distinct().Count();
        return $"{changes.Count:N0} pending change{(changes.Count == 1 ? "" : "s")} · {keys:N0} key{(keys == 1 ? "" : "s")} · nothing has been written yet";
    }

    static byte[] Bytes(string text) => Encoding.UTF8.GetBytes(text);

    /// <summary>The commands a change runs inside MULTI, exactly as apply sends them.</summary>
    public static IReadOnlyList<byte[][]> Commands(RedisChange change)
    {
        var k = change.Key;
        byte[] Number(long n) => Bytes(n.ToString(CultureInfo.InvariantCulture));
        return change.Kind switch
        {
            // KEEPTTL: a new value keeps the key's expiry, as every other edit does.
            RedisEditKind.StringSet => [[Bytes("SET"), k, change.Value, Bytes("KEEPTTL")]],
            RedisEditKind.HashSet => [[Bytes("HSET"), k, change.Part, change.Value]],
            RedisEditKind.HashDelete => [[Bytes("HDEL"), k, change.Part]],
            RedisEditKind.ListPushLeft => [[Bytes("LPUSH"), k, change.Value]],
            RedisEditKind.ListPushRight => [[Bytes("RPUSH"), k, change.Value]],
            RedisEditKind.ListSet => [[Bytes("LSET"), k, Number(change.Index), change.Value]],
            // A list element is removed by position: marked with a value nothing else holds, then that value removed.
            RedisEditKind.ListRemove => [[Bytes("LSET"), k, Number(change.Index), change.Marker], [Bytes("LREM"), k, Bytes("1"), change.Marker]],
            RedisEditKind.SetAdd => [[Bytes("SADD"), k, change.Part]],
            RedisEditKind.SetRemove => [[Bytes("SREM"), k, change.Part]],
            RedisEditKind.ZsetAdd => [[Bytes("ZADD"), k, Bytes(change.Score), change.Part]],
            RedisEditKind.ZsetRemove => [[Bytes("ZREM"), k, change.Part]],
            RedisEditKind.StreamAdd => [[Bytes("XADD"), k, Bytes("*"), .. change.Fields.SelectMany(f => new[] { f.Field, f.Value })]],
            RedisEditKind.StreamDelete => [[Bytes("XDEL"), k, change.Part]],
            RedisEditKind.JsonSet => [[Bytes("JSON.SET"), k, change.Part, change.Value]],
            RedisEditKind.Expire => [[Bytes("PEXPIRE"), k, Number(change.Milliseconds)]],
            RedisEditKind.Persist => [[Bytes("PERSIST"), k]],
            RedisEditKind.Rename => [[Bytes("RENAME"), k, change.Part]],
            RedisEditKind.Delete => [[Bytes("DEL"), k]],
            _ => change.Type switch
            {
                "string" => [[Bytes("SET"), k, change.Value]],
                "hash" => [[Bytes("HSET"), k, change.Part, change.Value]],
                "list" => [[Bytes("RPUSH"), k, change.Value]],
                "set" => [[Bytes("SADD"), k, change.Part]],
                "zset" => [[Bytes("ZADD"), k, Bytes(change.Score), change.Part]],
                "stream" => [[Bytes("XADD"), k, Bytes("*"), .. change.Fields.SelectMany(f => new[] { f.Field, f.Value })]],
                "ReJSON-RL" => [[Bytes("JSON.SET"), k, Bytes("$"), change.Value]],
                _ => throw new InvalidOperationException($"Redis keys can't be created as {change.Type}.")
            }
        };
    }

    /// <summary>A command as the review shows it: each argument quoted, binary bytes escaped, long values cut with their size.</summary>
    public static string Show(byte[][] command) =>
        Encoding.UTF8.GetString(command[0]) + string.Concat(command.Skip(1).Select(argument => " " + Quote(argument)));

    /// <summary>
    /// An argument as the review shows it: UTF-8 text as a JSON string, other bytes as redis-cli escapes them, cut at
    /// <paramref name="limit"/> bytes with the full size after it.
    /// </summary>
    public static string Quote(byte[] bytes, int limit = 1024)
    {
        int length = Math.Min(limit, bytes.Length);
        // A cut never splits a UTF-8 sequence.
        if (length < bytes.Length) while (length > 0 && (bytes[length] & 0xc0) == 0x80) length--;
        var tail = length < bytes.Length ? $"… ({bytes.Length:N0} bytes)" : "";
        try { return JsonSerializer.Serialize(Strict.GetString(bytes, 0, length), ReviewJson) + tail; }
        catch (DecoderFallbackException) { }
        const string hex = "0123456789ABCDEF";
        var output = new StringBuilder().Append('"');
        foreach (byte value in bytes.AsSpan(0, length))
        {
            if (value is (byte)'"' or (byte)'\\') output.Append('\\').Append((char)value);
            else if (value is >= 32 and < 127) output.Append((char)value);
            else output.Append("\\x").Append(hex[value >> 4]).Append(hex[value & 15]);
        }
        return output.Append('"') + tail;
    }

    static readonly UTF8Encoding Strict = new(false, true);

    static readonly JsonSerializerOptions ReviewJson = new() { Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping };

    /// <summary>The review's before → after line for a change.</summary>
    public static string Describe(RedisChange change)
    {
        string V(byte[] value) => Quote(value, 512);
        var part = V(change.Part);
        return change.Kind switch
        {
            RedisEditKind.StringSet => $"Value: {change.Before} → {V(change.Value)}",
            RedisEditKind.HashSet => $"Field {part}: {change.Before} → {V(change.Value)}",
            RedisEditKind.HashDelete => $"Field {part}: {change.Before} → removed",
            RedisEditKind.ListPushLeft => $"New first element: {V(change.Value)}",
            RedisEditKind.ListPushRight => $"New last element: {V(change.Value)}",
            RedisEditKind.ListSet => $"Element {change.Index + 1:N0}: {change.Before} → {V(change.Value)}",
            RedisEditKind.ListRemove => $"Element {change.Index + 1:N0}: {change.Before} → removed",
            RedisEditKind.SetAdd => $"Member {part}: added",
            RedisEditKind.SetRemove => $"Member {part}: removed",
            RedisEditKind.ZsetAdd => $"Member {part}: score {change.Before} → {change.Score}",
            RedisEditKind.ZsetRemove => $"Member {part} (score {change.Before}): removed",
            RedisEditKind.StreamAdd => "New entry: " + string.Join(", ", change.Fields.Select(f => $"{V(f.Field)} = {V(f.Value)}")),
            RedisEditKind.StreamDelete => $"Entry {Encoding.UTF8.GetString(change.Part)}: {change.Before} → removed",
            RedisEditKind.JsonSet => $"{Encoding.UTF8.GetString(change.Part)}: {change.Before} → {Encoding.UTF8.GetString(change.Value)}",
            RedisEditKind.Expire => $"TTL: {change.Before} → expires in {RedisWorkspace.DescribeExpiration(change.Milliseconds)} ({change.Milliseconds:N0} ms)",
            RedisEditKind.Persist => $"TTL: {change.Before} → no expiration",
            RedisEditKind.Rename => $"Name: {RedisWorkspace.Display(change.Key)} → {RedisWorkspace.Display(change.Part)}",
            RedisEditKind.Delete => $"{RedisEdits.TypeLabel(change.Original.Type)} key: {change.Before} → deleted",
            _ => $"New {KindName(change.Kind, change.Type)[7..]} key" + change.Type switch
            {
                "string" => ": " + V(change.Value),
                "hash" => $" with field {part} = {V(change.Value)}",
                "list" => " with element " + V(change.Value),
                "set" => " with member " + part,
                "zset" => $" with member {part} at score {change.Score}",
                "stream" => " with entry " + string.Join(", ", change.Fields.Select(f => $"{V(f.Field)} = {V(f.Value)}")),
                _ => ": " + Encoding.UTF8.GetString(change.Value)
            }
        };
    }

    /// <summary>A score as Redis reads one: a finite or infinite number. Returns why not, or null.</summary>
    public static string? CheckScore(string text) =>
        double.TryParse(text.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out var score) && !double.IsNaN(score) ||
        text.Trim() is "inf" or "+inf" or "-inf" ? null : $"\"{text}\" isn't a score. Enter a number such as 2.5, or inf.";

    /// <summary>Whether text is one JSON value. Returns why not, or null.</summary>
    public static string? CheckJson(string text)
    {
        try { using var _ = JsonDocument.Parse(text); return null; }
        catch (JsonException error) { return "That isn't valid JSON: " + error.Message; }
    }

    /// <summary>The object a missing JSON path would be added to ("$.route" for "$.route.to"), or null when Redis can't add it.</summary>
    public static string? JsonParent(string path)
    {
        var dot = path.LastIndexOf('.');
        if (dot <= 0 || path.EndsWith(']')) return null;
        var name = path[(dot + 1)..];
        return name.Length > 0 && name.All(c => char.IsAsciiLetterOrDigit(c) || c == '_') ? path[..dot] : null;
    }

    /// <summary>Stream fields typed one per line as name=value.</summary>
    public static List<(byte[] Field, byte[] Value)> ParseFields(string text, out string? problem)
    {
        problem = null;
        var fields = new List<(byte[], byte[])>();
        foreach (var line in text.Replace("\r\n", "\n").Split('\n'))
        {
            if (line.Trim().Length == 0) continue;
            var equals = line.IndexOf('=');
            if (equals <= 0) { problem = $"Write each field as name=value: \"{line}\" has no name."; return []; }
            fields.Add((Bytes(line[..equals].Trim()), Bytes(line[(equals + 1)..])));
        }
        if (fields.Count == 0) problem = "Add at least one field, as name=value.";
        return fields;
    }

    /// <summary>A TTL typed in seconds (fractions allowed). Returns why not, or null.</summary>
    public static string? ParseTtl(string text, out long milliseconds)
    {
        milliseconds = 0;
        if (!double.TryParse(text.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out var seconds) || double.IsNaN(seconds) || seconds <= 0 || seconds > 9e12)
            return "Enter the time to live in seconds, more than 0.";
        milliseconds = Math.Max(1, (long)Math.Round(seconds * 1000));
        return null;
    }

    /// <summary>The message for a permission error, which names what the account can't do.</summary>
    public static string Denied(string detail, string key) =>
        $"This account can't write {key}: {detail}. Nothing was written.";
}
