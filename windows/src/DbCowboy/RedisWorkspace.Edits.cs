using System.Globalization;
using System.Net.Security;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using StackExchange.Redis;

namespace DbCowboy;

/// <summary>
/// An apply that stopped partway: Redis ran the transaction, but some commands failed inside it, and Redis doesn't
/// undo the others. <see cref="Written"/> are the changes whose commands all succeeded.
/// </summary>
internal sealed class RedisPartialApplyException(string message, IReadOnlyList<RedisChange> written) : InvalidOperationException(message)
{
    public IReadOnlyList<RedisChange> Written { get; } = written;
}

// Reviewed typed edits (README, Redis). Staging reads the key with this workspace's connection: its TYPE, a SHA-256 of
// its DUMP, and the part the change touches. Applying opens a connection of its own (WATCH and MULTI hold a connection,
// which the shared multiplexer can't), WATCHes every key, reads TYPE and DUMP again and compares them with what was
// staged, and only then sends the batch in MULTI … EXEC. A mismatch, or a nil EXEC, writes nothing.
internal sealed partial class RedisWorkspace
{
    /// <summary>A key's type and DUMP digest, as conflict checks compare them.</summary>
    async Task<RedisKeyState> KeyState(RedisKey key, CancellationToken token)
    {
        var type = (string?)await Execute("TYPE", token, key).ConfigureAwait(false) ?? "none";
        if (type == "none") return RedisKeyState.Missing;
        var dump = await Execute("DUMP", token, key).ConfigureAwait(false);
        return dump.IsNull ? RedisKeyState.Missing : new RedisKeyState(type, Convert.ToHexString(SHA256.HashData((byte[])dump!)));
    }

    static RedisKeyState StateOf(string type, byte[]? dump) =>
        type == "none" || dump is null ? RedisKeyState.Missing : new RedisKeyState(type, Convert.ToHexString(SHA256.HashData(dump)));

    /// <summary>
    /// The current value a change edits, as text for its dialog to start from: a string's value, a field's value, a list
    /// element, a member's score or a JSON value. Null when there is none, or it isn't UTF-8 text under 1 MB.
    /// </summary>
    public async Task<string?> EditText(RedisEditKind kind, byte[] key, byte[] part, long index, CancellationToken token)
    {
        RedisKey k = key;
        RedisValue p = part;
        RedisResult reply;
        if (kind == RedisEditKind.StringSet)
            reply = (long)await Execute("STRLEN", token, k).ConfigureAwait(false) <= 1 << 20 ? await Execute("GET", token, k).ConfigureAwait(false) : RedisResult.Create(RedisValue.Null);
        else if (kind == RedisEditKind.HashSet) reply = await Execute("HGET", token, k, p).ConfigureAwait(false);
        else if (kind == RedisEditKind.ListSet) reply = await Execute("LINDEX", token, k, index).ConfigureAwait(false);
        else if (kind == RedisEditKind.ZsetAdd) reply = await Execute("ZSCORE", token, k, p).ConfigureAwait(false);
        else if (kind == RedisEditKind.JsonSet) reply = await Execute("JSON.GET", token, k, p).ConfigureAwait(false);
        else return null;
        if (reply.IsNull) return null;
        try
        {
            var text = new UTF8Encoding(false, true).GetString((byte[]?)reply ?? []);
            // JSON.GET with a $ path answers with an array of the matches.
            if (kind == RedisEditKind.JsonSet && part.Length > 0 && part[0] == (byte)'$')
            {
                using var matches = System.Text.Json.JsonDocument.Parse(text);
                return matches.RootElement.ValueKind == System.Text.Json.JsonValueKind.Array && matches.RootElement.GetArrayLength() == 1
                    ? matches.RootElement[0].GetRawText() : null;
            }
            return text;
        }
        catch (Exception error) when (error is DecoderFallbackException or System.Text.Json.JsonException) { return null; }
    }

    /// <summary>A value for the review: quoted, cut at 512 bytes with the full size.</summary>
    static string Shown(RedisResult reply) => reply.IsNull ? "(none)" : RedisEdits.Quote((byte[]?)reply ?? [], 512);

    /// <summary>
    /// Checks a change against the key as it is now and returns it with the key's state and what the part held, or
    /// says (ArgumentException) why it can't be staged.
    /// </summary>
    public async Task<RedisChange> StageEdit(RedisChange draft, CancellationToken token)
    {
        RedisKey key = draft.Key;
        var name = Display(draft.Key);
        if (draft.Key.Length == 0) throw new ArgumentException("Enter a key name.");
        var state = await KeyState(key, token).ConfigureAwait(false);
        var required = RedisEdits.RequiredType(draft.Kind);
        if (required == "none")
        {
            if (state.Exists) throw new ArgumentException($"{name} already exists. Choose another name, or edit that key.");
        }
        else if (!state.Exists) throw new ArgumentException($"{name} doesn't exist any more. Refresh the keys.");
        else if (required is not null && state.Type != required)
            throw new ArgumentException($"{name} is now a {RedisEdits.TypeLabel(state.Type)}, not a {RedisEdits.TypeLabel(required)}. Refresh the key.");
        var change = draft with { Original = state };
        string Part() => RedisEdits.Quote(draft.Part, 200);
        switch (draft.Kind)
        {
            case RedisEditKind.StringSet:
                {
                    var length = (long)await Execute("STRLEN", token, key).ConfigureAwait(false);
                    var head = (byte[]?)await Execute("GETRANGE", token, key, 0, 511).ConfigureAwait(false) ?? [];
                    return change with { Before = RedisEdits.Quote(head, 512) + (length > head.Length ? $"… ({length:N0} bytes)" : "") };
                }
            case RedisEditKind.HashSet:
            case RedisEditKind.HashDelete:
                {
                    var now = await Execute("HGET", token, key, (RedisValue)draft.Part).ConfigureAwait(false);
                    if (draft.Kind == RedisEditKind.HashDelete && now.IsNull) throw new ArgumentException($"{name} has no field {Part()}.");
                    return change with { Before = now.IsNull ? "(new field)" : Shown(now) };
                }
            case RedisEditKind.ListSet:
            case RedisEditKind.ListRemove:
                {
                    var length = (long)await Execute("LLEN", token, key).ConfigureAwait(false);
                    if (draft.Index < 0 || draft.Index >= length) throw new ArgumentException($"{name} has no element {draft.Index + 1:N0}; it holds {length:N0}. Refresh the key.");
                    var now = await Execute("LINDEX", token, key, draft.Index).ConfigureAwait(false);
                    return change with
                    {
                        Before = Shown(now),
                        Marker = draft.Kind == RedisEditKind.ListRemove ? Encoding.UTF8.GetBytes("dbcowboy:removing:" + Guid.NewGuid().ToString("N")) : []
                    };
                }
            case RedisEditKind.SetAdd:
            case RedisEditKind.SetRemove:
                {
                    var member = (long)await Execute("SISMEMBER", token, key, (RedisValue)draft.Part).ConfigureAwait(false) == 1;
                    if (draft.Kind == RedisEditKind.SetAdd && member) throw new ArgumentException($"{Part()} is already a member of {name}.");
                    if (draft.Kind == RedisEditKind.SetRemove && !member) throw new ArgumentException($"{name} has no member {Part()}.");
                    return change;
                }
            case RedisEditKind.ZsetAdd:
            case RedisEditKind.ZsetRemove:
                {
                    if (draft.Kind == RedisEditKind.ZsetAdd && RedisEdits.CheckScore(draft.Score) is { } bad) throw new ArgumentException(bad);
                    var score = await Execute("ZSCORE", token, key, (RedisValue)draft.Part).ConfigureAwait(false);
                    if (draft.Kind == RedisEditKind.ZsetRemove && score.IsNull) throw new ArgumentException($"{name} has no member {Part()}.");
                    return change with { Score = draft.Score.Trim(), Before = score.IsNull ? "(new member)" : score.ToString() ?? "" };
                }
            case RedisEditKind.ListPushLeft:
            case RedisEditKind.ListPushRight:
                return change;
            case RedisEditKind.StreamAdd:
                if (draft.Fields.Count == 0) throw new ArgumentException("Add at least one field, as name=value.");
                return change;
            case RedisEditKind.StreamDelete:
                {
                    var id = Encoding.UTF8.GetString(draft.Part);
                    var found = (RedisResult[]?)await Execute("XRANGE", token, key, id, id, "COUNT", 1).ConfigureAwait(false) ?? [];
                    if (found.Length == 0) throw new ArgumentException($"{name} has no entry {id}.");
                    var fields = (RedisResult[]?)((RedisResult[]?)found[0] ?? [])[1] ?? [];
                    return change with { Before = string.Join(", ", PairEntries(fields, 8).Select(f => $"{f.Name} = {f.Value}")) };
                }
            case RedisEditKind.JsonSet:
                {
                    var path = Encoding.UTF8.GetString(draft.Part).Trim();
                    if (path.Length == 0 || path[0] != '$') throw new ArgumentException("Enter a JSON path that starts with $, such as $.name.");
                    if (RedisEdits.CheckJson(Encoding.UTF8.GetString(draft.Value)) is { } bad) throw new ArgumentException(bad);
                    var now = await Execute("JSON.GET", token, key, path).ConfigureAwait(false);
                    var text = now.IsNull ? "[]" : Encoding.UTF8.GetString((byte[]?)now ?? []);
                    using var matches = System.Text.Json.JsonDocument.Parse(text);
                    var count = matches.RootElement.ValueKind == System.Text.Json.JsonValueKind.Array ? matches.RootElement.GetArrayLength() : 1;
                    if (count > 1) throw new ArgumentException($"{path} matches {count:N0} values in {name}. Enter a path to one value.");
                    if (count == 1) return change with { Part = Encoding.UTF8.GetBytes(path), Before = matches.RootElement[0].GetRawText() };
                    // A new member of an existing object.
                    if (RedisEdits.JsonParent(path) is not { } parent)
                        throw new ArgumentException($"{path} isn't in {name}, and Redis can only add a new name to an object. Enter an existing path, or a path such as $.route.to.");
                    var parentType = await Execute("JSON.TYPE", token, key, parent).ConfigureAwait(false);
                    var kinds = parentType.Resp2Type == ResultType.Array ? ((RedisResult[]?)parentType ?? []).Select(t => t.ToString()).ToList() : [parentType.ToString()];
                    if (kinds is not ["object"]) throw new ArgumentException($"{path} isn't in {name}, and {parent} isn't an object to add it to.");
                    return change with { Part = Encoding.UTF8.GetBytes(path), Before = "(new)" };
                }
            case RedisEditKind.Expire:
            case RedisEditKind.Persist:
                {
                    var ttl = (long)await Execute("PTTL", token, key).ConfigureAwait(false);
                    if (draft.Kind == RedisEditKind.Persist && ttl < 0) throw new ArgumentException($"{name} has no expiration to remove.");
                    if (draft.Kind == RedisEditKind.Expire && draft.Milliseconds <= 0) throw new ArgumentException("Enter the time to live in seconds, more than 0.");
                    return change with { Before = ttl >= 0 ? $"expires in {DescribeExpiration(ttl)}" : "no expiration" };
                }
            case RedisEditKind.Rename:
                {
                    if (draft.Part.Length == 0) throw new ArgumentException("Enter the new name.");
                    if (draft.Part.AsSpan().SequenceEqual(draft.Key)) throw new ArgumentException("The new name is the key's name.");
                    if (Cluster && RedisCluster.KeySlot(draft.Part) != RedisCluster.KeySlot(draft.Key))
                        throw new ArgumentException("On a Redis Cluster a key can only be renamed to a name in the same hash slot. Keep its {hash tag}.");
                    var destination = await KeyState(draft.Part, token).ConfigureAwait(false);
                    if (destination.Exists) throw new ArgumentException($"{Display(draft.Part)} already exists. Renaming would replace it; choose another name.");
                    return change with { Destination = destination };
                }
            case RedisEditKind.Delete:
                return change with { Before = RedisEdits.TypeLabel(state.Type) };
            default:
                {
                    if (!RedisEdits.CreatableTypes.Any(t => t.Type == draft.Type)) throw new ArgumentException("Choose the new key's type.");
                    if (draft.Type == "zset" && RedisEdits.CheckScore(draft.Score) is { } bad) throw new ArgumentException(bad);
                    if (draft.Type == "stream" && draft.Fields.Count == 0) throw new ArgumentException("Add at least one field, as name=value.");
                    if (draft.Type == "ReJSON-RL" && RedisEdits.CheckJson(Encoding.UTF8.GetString(draft.Value)) is { } json) throw new ArgumentException(json);
                    return change with { Score = draft.Score.Trim() };
                }
        }
    }

    /// <summary>
    /// Applies the batch atomically: WATCH every key, compare each key's TYPE and DUMP digest with the state each change
    /// was staged against, then MULTI, the commands, EXEC. Throws InvalidOperationException saying what was and wasn't
    /// written; a <see cref="RedisPartialApplyException"/> when Redis ran the transaction but a command in it failed.
    /// </summary>
    public async Task ApplyEdits(IReadOnlyList<RedisChange> changes, CancellationToken token)
    {
        if (changes.Count == 0) return;
        var keys = changes.SelectMany(c => c.Keys).DistinctBy(Convert.ToHexString).ToList();
        if (Cluster && keys.Select(k => RedisCluster.KeySlot(k)).Distinct().Count() > 1)
            throw new InvalidOperationException(RedisEdits.SlotRule.Replace(" Apply or discard the staged changes first.", "") + " Nothing was written.");
        await using var wire = await RedisEditWire.Open(signIn, Cluster, token).ConfigureAwait(false);
        var watched = await wire.Call(token, [Encoding.ASCII.GetBytes("WATCH"), .. keys]).ConfigureAwait(false);
        if (watched.Error is { } watchError) throw Failure(watchError, keys[0]);
        var reads = await wire.Pipeline(keys.SelectMany(k => new[] { new[] { "TYPE"u8.ToArray(), k }, new[] { "DUMP"u8.ToArray(), k } }).ToList(), token).ConfigureAwait(false);
        var states = new Dictionary<string, RedisKeyState>(StringComparer.Ordinal);
        for (int i = 0; i < keys.Count; i++)
        {
            if ((reads[i * 2].Error ?? reads[i * 2 + 1].Error) is { } readError) { await wire.Call(token, "UNWATCH"u8.ToArray()).ConfigureAwait(false); throw Failure(readError, keys[i]); }
            states[Convert.ToHexString(keys[i])] = StateOf(reads[i * 2].Text ?? "none", reads[i * 2 + 1].Bytes);
        }
        foreach (var change in changes)
        {
            var conflict = Compare(change.Key, change.Original) ?? (change.Destination is { } destination ? Compare(change.Part, destination) : null);
            if (conflict is null) continue;
            await wire.Call(token, "UNWATCH"u8.ToArray()).ConfigureAwait(false);
            throw new InvalidOperationException(conflict);
        }
        var commands = changes.SelectMany(RedisEdits.Commands).ToList();
        var queued = await wire.Pipeline([["MULTI"u8.ToArray()], .. commands], token).ConfigureAwait(false);
        if (queued[0].Error is { } multiError) throw Failure(multiError, keys[0]);
        for (int i = 1; i < queued.Count; i++)
        {
            if (queued[i].Error is not { } refused) continue;
            await wire.Call(token, "DISCARD"u8.ToArray()).ConfigureAwait(false);
            throw Failure(refused, Display(commands[i - 1][1]), RedisEdits.Show(commands[i - 1]));
        }
        var exec = await wire.Call(token, "EXEC"u8.ToArray()).ConfigureAwait(false);
        if (exec.Nil)
            throw new InvalidOperationException("A key in the batch changed while the batch was being applied, so Redis wrote nothing (EXEC returned nil). Refresh the keys and stage the changes again.");
        if (exec.Error is { } aborted) throw Failure(aborted, keys[0]);
        var results = exec.Items ?? [];
        var written = new List<RedisChange>();
        var failures = new List<string>();
        int at = 0;
        foreach (var change in changes)
        {
            bool ok = true;
            foreach (var command in RedisEdits.Commands(change))
            {
                var result = at < results.Length ? results[at] : RedisEditWire.Reply.Missing;
                at++;
                // JSON.SET answers nil when it didn't set the path.
                bool nilJson = result.Nil && command[0].AsSpan().SequenceEqual("JSON.SET"u8);
                if (result.Error is null && !nilJson) continue;
                ok = false;
                failures.Add($"{RedisEdits.Show(command)}: {result.Error ?? "the path wasn't set"}");
            }
            if (ok) written.Add(change);
        }
        if (failures.Count > 0)
            throw new RedisPartialApplyException($"Redis ran the batch, but {failures.Count:N0} of its commands failed, and Redis doesn't undo the others of a transaction: " +
                $"{string.Join("; ", failures)}. {written.Count:N0} of {changes.Count:N0} changes were written and leave the batch; the rest stay staged. Refresh the keys before applying again.", written);

        string? Compare(byte[] key, RedisKeyState staged)
        {
            var now = states[Convert.ToHexString(key)];
            if (now == staged) return null;
            string Describe(RedisKeyState s) => s.Exists ? $"a {RedisEdits.TypeLabel(s.Type)}" : "missing";
            var how = now.Type != staged.Type ? $"it was {Describe(staged)} when staged and is {Describe(now)} now" : "its value is different from when it was staged";
            return $"{Display(key)} changed after the change was staged: {how}. Nothing was written; the staged changes are kept. Refresh the key, then discard and stage the change again.";
        }
    }

    /// <summary>What an error reply during apply means, in words; nothing was written when this is thrown.</summary>
    static InvalidOperationException Failure(string detail, byte[] key, string command = "") => Failure(detail, Display(key), command);

    static InvalidOperationException Failure(string detail, string key, string command = "")
    {
        if (detail.StartsWith("NOPERM", StringComparison.Ordinal) || detail.Contains("permission", StringComparison.OrdinalIgnoreCase))
            return new InvalidOperationException(RedisEdits.Denied(detail, key));
        if (detail.StartsWith("MOVED", StringComparison.Ordinal) || detail.StartsWith("ASK", StringComparison.Ordinal))
            return new InvalidOperationException($"{key} belongs to another Redis Cluster node ({detail}). Connect to that node to edit it. Nothing was written.");
        return new InvalidOperationException($"Redis refused {(command.Length > 0 ? command : "the batch")}: {detail}. Nothing was written.");
    }
}

/// <summary>
/// A plain RESP2 connection for applying edits: WATCH and MULTI need a connection of their own, and the
/// multiplexer that browses is shared. It signs in and selects the workspace's database like the browsing connection.
/// </summary>
internal sealed class RedisEditWire : IAsyncDisposable
{
    internal sealed record Reply(string? Text, byte[]? Bytes, string? Error, Reply[]? Items, bool Nil)
    {
        public static readonly Reply Missing = new(null, null, null, null, true);
    }

    readonly TcpClient client;
    readonly Stream stream;
    readonly byte[] buffer = new byte[64 * 1024];
    int start, end;
    long budget;
    const long ReplyLimit = 64L * 1024 * 1024;

    RedisEditWire(TcpClient client, Stream stream) { this.client = client; this.stream = stream; }

    public static async Task<RedisEditWire> Open(RedisWorkspace.Endpoint target, bool cluster, CancellationToken token)
    {
        var client = new TcpClient { NoDelay = true };
        try
        {
            await client.ConnectAsync(target.Host, target.Port, token).ConfigureAwait(false);
            Stream stream = client.GetStream();
            if (target.Tls)
            {
                var secure = new SslStream(stream, false);
                await secure.AuthenticateAsClientAsync(new SslClientAuthenticationOptions { TargetHost = target.Host }, token).ConfigureAwait(false);
                stream = secure;
            }
            var wire = new RedisEditWire(client, stream);
            if (target.Password is { } password)
            {
                var auth = target.User is { } user ? await wire.Call(token, "AUTH"u8.ToArray(), Encoding.UTF8.GetBytes(user), Encoding.UTF8.GetBytes(password)).ConfigureAwait(false)
                    : await wire.Call(token, "AUTH"u8.ToArray(), Encoding.UTF8.GetBytes(password)).ConfigureAwait(false);
                if (auth.Error is not null) throw new InvalidOperationException("Redis rejected the credentials. Nothing was written.");
            }
            if (!cluster && target.Database != 0)
            {
                var selected = await wire.Call(token, "SELECT"u8.ToArray(), Encoding.ASCII.GetBytes(target.Database.ToString(CultureInfo.InvariantCulture))).ConfigureAwait(false);
                if (selected.Error is { } error) throw new InvalidOperationException($"Redis couldn't select database {target.Database}: {error}. Nothing was written.");
            }
            return wire;
        }
        catch (Exception error) when (error is SocketException or IOException or System.Security.Authentication.AuthenticationException)
        {
            client.Dispose();
            throw new InvalidOperationException("Could not connect to Redis to apply the changes. Check the endpoint, TLS and network. Nothing was written.");
        }
        catch { client.Dispose(); throw; }
    }

    public async Task<Reply> Call(CancellationToken token, params byte[][] command) => (await Pipeline([command], token).ConfigureAwait(false))[0];

    /// <summary>Sends the commands together and reads their replies in order; error replies come back as replies.</summary>
    public async Task<List<Reply>> Pipeline(IReadOnlyList<byte[][]> commands, CancellationToken token)
    {
        using var frame = new MemoryStream();
        foreach (var command in commands)
        {
            frame.Write(Encoding.ASCII.GetBytes($"*{command.Length}\r\n"));
            foreach (var part in command)
            {
                frame.Write(Encoding.ASCII.GetBytes($"${part.Length}\r\n"));
                frame.Write(part);
                frame.Write("\r\n"u8);
            }
        }
        try
        {
            await stream.WriteAsync(frame.GetBuffer().AsMemory(0, (int)frame.Length), token).ConfigureAwait(false);
            await stream.FlushAsync(token).ConfigureAwait(false);
            budget = ReplyLimit;
            var replies = new List<Reply>(commands.Count);
            for (int i = 0; i < commands.Count; i++) replies.Add(await Read(0, token).ConfigureAwait(false));
            return replies;
        }
        catch (Exception error) when (error is IOException or SocketException)
        {
            throw new InvalidOperationException("The connection to Redis closed while the changes were being applied. Refresh the keys to see what was written.");
        }
    }

    async Task<Reply> Read(int depth, CancellationToken token)
    {
        if (depth > 8) throw new InvalidOperationException("Redis answered with a reply nested too deeply.");
        var line = await Line(token).ConfigureAwait(false);
        if (line.Length == 0) throw new InvalidOperationException("Redis answered with an empty reply.");
        var rest = line[1..];
        switch (line[0])
        {
            case '+': return new Reply(rest, null, null, null, false);
            case '-': return new Reply(null, null, rest, null, false);
            case ':': return new Reply(rest, null, null, null, false);
            case '$':
                {
                    var length = long.Parse(rest, CultureInfo.InvariantCulture);
                    if (length < 0) return Reply.Missing;
                    if ((budget -= length) < 0) throw new InvalidOperationException("A Redis reply was too large to check (over 64 MB). Nothing was written.");
                    var data = await Take((int)length + 2, token).ConfigureAwait(false);
                    var bytes = data[..^2];
                    return new Reply(Encoding.UTF8.GetString(bytes), bytes, null, null, false);
                }
            case '*':
                {
                    var count = long.Parse(rest, CultureInfo.InvariantCulture);
                    if (count < 0) return Reply.Missing;
                    var items = new Reply[count];
                    for (long i = 0; i < count; i++) items[i] = await Read(depth + 1, token).ConfigureAwait(false);
                    return new Reply(null, null, null, items, false);
                }
            default: throw new InvalidOperationException("Redis answered with a reply this client doesn't read.");
        }
    }

    async Task<string> Line(CancellationToken token)
    {
        while (true)
        {
            var at = Array.IndexOf(buffer, (byte)'\n', start, end - start);
            if (at > start && buffer[at - 1] == '\r')
            {
                var text = Encoding.UTF8.GetString(buffer, start, at - 1 - start);
                start = at + 1;
                return text;
            }
            await Fill(token).ConfigureAwait(false);
        }
    }

    async Task<byte[]> Take(int count, CancellationToken token)
    {
        var data = new byte[count];
        int copied = 0;
        while (copied < count)
        {
            if (start == end) await Fill(token).ConfigureAwait(false);
            var chunk = Math.Min(count - copied, end - start);
            Buffer.BlockCopy(buffer, start, data, copied, chunk);
            start += chunk;
            copied += chunk;
        }
        return data;
    }

    async Task Fill(CancellationToken token)
    {
        if (start > 0)
        {
            Buffer.BlockCopy(buffer, start, buffer, 0, end - start);
            end -= start;
            start = 0;
        }
        if (end == buffer.Length) throw new InvalidOperationException("Redis answered with a line too long to read.");
        var read = await stream.ReadAsync(buffer.AsMemory(end), token).ConfigureAwait(false);
        if (read <= 0) throw new IOException("Redis closed the connection.");
        end += read;
    }

    public async ValueTask DisposeAsync()
    {
        await stream.DisposeAsync().ConfigureAwait(false);
        client.Dispose();
    }
}
