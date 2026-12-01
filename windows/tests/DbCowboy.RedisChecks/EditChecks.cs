using System.Text;
using DbCowboy;

/// <summary>
/// Reviewed typed edits on Redis (README, Redis), against the fixture's edits:* keys in database 3 and, when given, the
/// one-node cluster. The writer (cowboy_writer, which may write only edits:*) is derived from the reader's address.
/// Every run first puts the edits:* keys back as the fixture made them, and does so again at the end.
/// </summary>
static class RedisEditChecks
{
    static void Require(bool condition, string detail)
    {
        if (!condition) throw new InvalidOperationException("Redis edits: " + detail);
    }

    static byte[] B(string text) => Encoding.UTF8.GetBytes(text);

    /// <summary>The writer's address: the reader's, with the writer's name and password.</summary>
    public static string Writer(string reader)
    {
        var text = new UriBuilder(reader) { UserName = "cowboy_writer", Password = "cowboy-redis-writer" }.Uri.ToString();
        return new Uri(reader).AbsolutePath.Length > 1 ? text : text.TrimEnd('/');
    }

    /// <summary>The pure parts: conflicts between staged changes, the summary, and the commands as the review shows them.</summary>
    public static void Model()
    {
        var batch = new RedisEditBatch();
        RedisChange C(RedisEditKind kind, string key, string part = "", long index = 0) => new(kind, B(key)) { Part = B(part), Index = index };
        Require(batch.Add(C(RedisEditKind.HashSet, "h", "a"), false) is null && batch.Add(C(RedisEditKind.HashDelete, "h", "b"), false) is null &&
            batch.Add(C(RedisEditKind.HashDelete, "h", "a"), false)!.Contains("This field of h already has a pending change") &&
            batch.Add(C(RedisEditKind.Expire, "h"), false) is null && batch.Add(C(RedisEditKind.Persist, "h"), false)!.Contains("pending TTL change") &&
            batch.Add(C(RedisEditKind.Delete, "h"), false)!.Contains("h already has a pending change") &&
            batch.Add(C(RedisEditKind.StringSet, "s"), false) is null && batch.Add(C(RedisEditKind.StringSet, "s"), false)!.StartsWith("The value of s") &&
            batch.Add(C(RedisEditKind.Rename, "r", "s"), false)!.Contains("s already has a pending change") &&
            batch.Add(C(RedisEditKind.Rename, "r", "r2"), false) is null && batch.Add(C(RedisEditKind.SetAdd, "r2", "m"), false)!.Contains("r2 already has a pending change") &&
            batch.Add(C(RedisEditKind.ListSet, "l", index: 2), false) is null && batch.Add(C(RedisEditKind.ListRemove, "l", index: 0), false) is null &&
            batch.Add(C(RedisEditKind.ListSet, "l", index: 1), false)!.Contains("Positions in l shift") &&
            batch.Add(C(RedisEditKind.ListPushLeft, "l"), false)!.Contains("Positions in l shift") && batch.Add(C(RedisEditKind.ListPushRight, "l"), false) is null &&
            batch.Add(C(RedisEditKind.JsonSet, "j", "$.route"), false) is null && batch.Add(C(RedisEditKind.JsonSet, "j", "$.route.to"), false)!.Contains("overlaps") &&
            batch.Add(C(RedisEditKind.JsonSet, "j", "$.router"), false) is null,
            "Staging rules were wrong.");
        Require(batch.Summary == "10 pending changes · 6 keys · nothing has been written yet", $"The summary was wrong: {batch.Summary}");
        var cluster = new RedisEditBatch();
        Require(cluster.Add(C(RedisEditKind.SetAdd, "edits:{t}:a", "m"), true) is null && cluster.Add(C(RedisEditKind.SetAdd, "edits:{t}:b", "m"), true) is null &&
            cluster.Add(C(RedisEditKind.SetAdd, "edits:other", "m"), true) == RedisEdits.SlotRule &&
            new RedisEditBatch().Add(C(RedisEditKind.Rename, "edits:a", "edits:b"), true) == RedisEdits.SlotRule, "The cluster slot rule was wrong.");
        var full = new RedisEditBatch();
        for (int i = 0; i < RedisEditBatch.Limit; i++) full.Add(C(RedisEditKind.ListPushRight, "l"), false);
        Require(full.Add(C(RedisEditKind.ListPushRight, "l"), false)!.Contains("at most 1,000"), "A batch took more than 1,000 changes.");
        var removal = new RedisChange(RedisEditKind.ListRemove, B("edits:list")) { Index = 0, Marker = B("dbcowboy:removing:x") };
        Require(RedisEdits.Commands(removal).Select(RedisEdits.Show).SequenceEqual(["LSET \"edits:list\" \"0\" \"dbcowboy:removing:x\"", "LREM \"edits:list\" \"1\" \"dbcowboy:removing:x\""]) &&
            RedisEdits.Show(RedisEdits.Commands(new RedisChange(RedisEditKind.StringSet, B("k")) { Value = [0xFF, 0x00, (byte)'"'] })[0]) == "SET \"k\" \"\\xFF\\x00\\\"\" \"KEEPTTL\"" &&
            RedisEdits.Show(RedisEdits.Commands(new RedisChange(RedisEditKind.StreamAdd, B("s")) { Fields = [(B("a"), B("1\n2"))] })[0]) == "XADD \"s\" \"*\" \"a\" \"1\\n2\"" &&
            RedisEdits.Quote(B(new string('x', 2000))).EndsWith("… (2,000 bytes)") &&
            RedisEdits.CheckScore("2.5") is null && RedisEdits.CheckScore("-inf") is null && RedisEdits.CheckScore("nan") is not null && RedisEdits.CheckScore("x") is not null &&
            RedisEdits.CheckJson("{\"a\":1}") is null && RedisEdits.CheckJson("{a:1}") is not null &&
            RedisEdits.JsonParent("$.route.to") == "$.route" && RedisEdits.JsonParent("$[0]") is null && RedisEdits.JsonParent("$.a b") is null &&
            RedisEdits.ParseFields("a=1\nb = two\n\n", out var none) is [var first, var second] && none is null && Encoding.UTF8.GetString(second.Value) == " two" &&
            RedisEdits.ParseFields("novalue", out var bad).Count == 0 && bad is not null &&
            RedisEdits.ParseTtl("1.5", out var ms) is null && ms == 1500 && RedisEdits.ParseTtl("0", out _) is not null,
            "Commands, quoting or input parsing were wrong.");
    }

    /// <summary>Puts the edits:* keys of database 3 back as .github/fixtures/redis.sh made them.</summary>
    static async Task Reset(RedisWorkspace.Endpoint writer, bool json, CancellationToken token)
    {
        await using var wire = await RedisEditWire.Open(writer, false, token);
        var cursor = "0";
        var found = new List<byte[]>();
        do
        {
            var page = await wire.Call(token, B("SCAN"), B(cursor), B("MATCH"), B("edits:*"), B("COUNT"), B("1000"));
            cursor = page.Items![0].Text!;
            found.AddRange(page.Items[1].Items!.Select(i => i.Bytes!));
        } while (cursor != "0");
        var commands = found.Select(k => new[] { B("DEL"), k }).ToList();
        commands.AddRange([
            [B("SET"), B("edits:string"), B("first draft")],
            [B("HSET"), B("edits:hash"), B("state"), B("received"), B("destination"), B("Boise")],
            [B("RPUSH"), B("edits:list"), B("Portland"), B("Boise"), B("Ogden")],
            [B("SADD"), B("edits:set"), B("cold"), B("dry")],
            [B("ZADD"), B("edits:zset"), B("1"), B("normal"), B("2"), B("rush")],
            [B("XADD"), B("edits:stream"), B("1-1"), B("state"), B("received")],
            [B("SET"), B("edits:expiring"), B("soon"), B("EX"), B("86400")]]);
        if (json) commands.Add([B("JSON.SET"), B("edits:json"), B("$"), B("{\"name\":\"Durango\",\"route\":{\"from\":\"Boise\"},\"stops\":[1,2]}")]);
        var replies = await wire.Pipeline(commands, token);
        Require(replies.All(r => r.Error is null), "The edits:* keys couldn't be reset: " + string.Join(", ", replies.Where(r => r.Error is not null).Select(r => r.Error)));
    }

    static async Task<RedisEditWire.Reply> Raw(RedisWorkspace.Endpoint writer, bool cluster, CancellationToken token, params string[] command)
    {
        await using var wire = await RedisEditWire.Open(writer, cluster, token);
        return await wire.Call(token, command.Select(B).ToArray());
    }

    public static async Task Run(string reader, string? clusterReader, CancellationToken token)
    {
        var writerAddress = Writer(reader);
        var writer = RedisWorkspace.Parse(writerAddress);
        Require(writer.User == "cowboy_writer" && writer.Database == 3, $"The writer's address was derived wrongly: {writerAddress}");
        using var session = await RedisWorkspace.Connect(writerAddress, token);
        bool json;
        using (var browsing = await RedisWorkspace.Connect(reader, token)) json = (await browsing.Modules(token)).Modules.Any(m => m.Name == "ReJSON");
        await Reset(writer, json, token);
        async Task<RedisChange> Stage(RedisChange draft) => await session.StageEdit(draft, token);
        async Task Refused(RedisChange draft, string expected)
        {
            try { await Stage(draft); throw new InvalidOperationException($"Redis edits: staging {draft.Kind} was accepted."); }
            catch (ArgumentException error) { Require(error.Message.Contains(expected), $"Staging {draft.Kind} was refused with: {error.Message}"); }
        }

        // Batch 1: an edit of every kind that keeps the key.
        var batch = new RedisEditBatch();
        async Task Add(RedisChange draft)
        {
            var staged = await Stage(draft);
            Require(batch.Add(staged, false) is null, $"{draft.Kind} wasn't staged.");
        }
        Require(await session.EditText(RedisEditKind.StringSet, B("edits:string"), [], 0, token) == "first draft" &&
            await session.EditText(RedisEditKind.HashSet, B("edits:hash"), B("state"), 0, token) == "received" &&
            await session.EditText(RedisEditKind.ListSet, B("edits:list"), [], 1, token) == "Boise" &&
            await session.EditText(RedisEditKind.ZsetAdd, B("edits:zset"), B("rush"), 0, token) == "2", "The values the edit dialogs start from were wrong.");
        await Add(new(RedisEditKind.StringSet, B("edits:string")) { Value = B("second draft") });
        await Add(new(RedisEditKind.Expire, B("edits:string")) { Milliseconds = 600_000 });
        await Add(new(RedisEditKind.HashSet, B("edits:hash")) { Part = B("state"), Value = B("shipped") });
        await Add(new(RedisEditKind.HashSet, B("edits:hash")) { Part = B("carrier"), Value = B("Union Pacific") });
        await Add(new(RedisEditKind.HashDelete, B("edits:hash")) { Part = B("destination") });
        await Add(new(RedisEditKind.ListSet, B("edits:list")) { Index = 1, Value = B("Twin Falls") });
        await Add(new(RedisEditKind.ListPushRight, B("edits:list")) { Value = B("Reno") });
        await Add(new(RedisEditKind.ListPushLeft, B("edits:list")) { Value = B("Seattle") });
        await Add(new(RedisEditKind.SetAdd, B("edits:set")) { Part = B("frozen") });
        await Add(new(RedisEditKind.SetRemove, B("edits:set")) { Part = B("dry") });
        await Add(new(RedisEditKind.ZsetAdd, B("edits:zset")) { Part = B("rush"), Score = "5" });
        await Add(new(RedisEditKind.ZsetAdd, B("edits:zset")) { Part = B("express"), Score = "-inf" });
        await Add(new(RedisEditKind.ZsetRemove, B("edits:zset")) { Part = B("normal") });
        await Add(new(RedisEditKind.StreamAdd, B("edits:stream")) { Fields = [(B("state"), B("shipped")), (B("by"), B("rail"))] });
        await Add(new(RedisEditKind.StreamDelete, B("edits:stream")) { Part = B("1-1") });
        await Add(new(RedisEditKind.Persist, B("edits:expiring")));
        if (json)
        {
            Require(await session.EditText(RedisEditKind.JsonSet, B("edits:json"), B("$.name"), 0, token) == "\"Durango\"", "The JSON value to edit was read wrongly.");
            await Add(new(RedisEditKind.JsonSet, B("edits:json")) { Part = B("$.name"), Value = B("\"Ouray\"") });
            await Add(new(RedisEditKind.JsonSet, B("edits:json")) { Part = B("$.route.to"), Value = B("{\"city\":\"Reno\"}") });
            await Refused(new(RedisEditKind.JsonSet, B("edits:json")) { Part = B("$.nowhere.deeper"), Value = B("1") }, "isn't an object");
            await Refused(new(RedisEditKind.JsonSet, B("edits:json")) { Part = B("$.name"), Value = B("{bad") }, "isn't valid JSON");
        }
        var string1 = batch.Changes[0];
        Require(string1.Before == "\"first draft\"" && RedisEdits.Describe(string1) == "Value: \"first draft\" → \"second draft\"" &&
            batch.Changes[2].Before == "\"received\"" && batch.Changes[3].Before == "(new field)" &&
            batch.Changes[5].Before == "\"Boise\"" && batch.Changes[10].Before == "2" && batch.Changes[11].Before == "(new member)" &&
            batch.Changes[14].Before.Contains("state = received") && batch.Changes[15].Before.StartsWith("expires in") &&
            RedisEdits.Commands(batch.Changes[2]).Select(RedisEdits.Show).Single() == "HSET \"edits:hash\" \"state\" \"shipped\"" &&
            string1.Original is { Type: "string", Digest.Length: 64 } && string1.Caption(1) == "1. Set value · edits:string",
            $"Staged changes were described wrongly: {string.Join(" / ", batch.Changes.Select(c => c.Before))}");
        // What can't be staged: a missing field or member, a list position past the end, a wrong type, a rename onto a key.
        await Refused(new(RedisEditKind.HashDelete, B("edits:hash")) { Part = B("nothing") }, "has no field");
        await Refused(new(RedisEditKind.SetAdd, B("edits:set")) { Part = B("cold") }, "already a member");
        await Refused(new(RedisEditKind.ListSet, B("edits:list")) { Index = 3, Value = B("x") }, "has no element 4");
        await Refused(new(RedisEditKind.HashSet, B("edits:string")) { Part = B("x"), Value = B("y") }, "not a hash");
        await Refused(new(RedisEditKind.ZsetAdd, B("edits:zset")) { Part = B("x"), Score = "lots" }, "isn't a score");
        await Refused(new(RedisEditKind.Rename, B("edits:set")) { Part = B("edits:hash") }, "already exists");
        await Refused(new(RedisEditKind.Create, B("edits:hash")) { Type = "string", Value = B("x") }, "already exists");
        await Refused(new(RedisEditKind.Persist, B("edits:hash")), "no expiration");
        await Refused(new(RedisEditKind.StringSet, B("edits:missing")) { Value = B("x") }, "doesn't exist");

        // The reader may stage but not apply: its apply is refused and writes nothing.
        using (var readOnly = await RedisWorkspace.Connect(reader, token))
        {
            var attempt = await readOnly.StageEdit(new(RedisEditKind.StringSet, B("edits:string")) { Value = B("reader") }, token);
            try { await readOnly.ApplyEdits([attempt], token); throw new InvalidOperationException("Redis edits: the reader applied a change."); }
            catch (InvalidOperationException error) when (!error.Message.StartsWith("Redis edits:"))
            {
                Require(error.Message.StartsWith("This account can't write edits:string") && error.Message.Contains("Nothing was written"), $"The reader's refusal was: {error.Message}");
            }
        }
        await session.ApplyEdits(batch.Changes, token);
        async Task<List<string>> Entries(string key) => [.. (await session.Inspect(B(key), "*", "0", token)).Entries.Select(e => $"{e.Name}={e.Value}")];
        var stringRead = await session.Inspect(B("edits:string"), "*", "0", token);
        var expiring = await session.Inspect(B("edits:expiring"), "*", "0", token);
        Require(stringRead.Entries[0].Value == "second draft" && stringRead.TtlMilliseconds is > 590_000 and <= 600_000 && expiring.TtlMilliseconds == -1,
            "The string or TTL edits weren't written.");
        Require((await Entries("edits:hash")).Order().SequenceEqual(["carrier=Union Pacific", "state=shipped"]) &&
            (await Entries("edits:list")).SequenceEqual(["1=Seattle", "2=Portland", "3=Twin Falls", "4=Ogden", "5=Reno"]) &&
            (await Entries("edits:set")).Select(e => e[(e.IndexOf('=') + 1)..]).Order().SequenceEqual(["cold", "frozen"]) &&
            (await Entries("edits:zset")).SequenceEqual(["express=-inf", "rush=5"]),
            $"Hash, list, set or sorted set edits weren't written: {string.Join(", ", await Entries("edits:list"))}");
        var stream = await session.Inspect(B("edits:stream"), "*", "0", token);
        Require(stream.Count == 1 && stream.Entries[0].Value == "state = shipped · by = rail", "The stream edits weren't written.");
        if (json)
        {
            var document = await Entries("edits:json");
            Require(document.Contains("$.name=\"Ouray\"") && document.Contains("$.route.to.city=\"Reno\"") && document.Contains("$.route.from=\"Boise\""),
                $"The JSON edits weren't written: {string.Join(", ", document)}");
        }

        // A conflict: someone else changes a staged key before apply. Nothing is written, and the other write stays.
        var conflicting = new List<RedisChange>
        {
            await Stage(new(RedisEditKind.HashSet, B("edits:hash")) { Part = B("state"), Value = B("lost") }),
            await Stage(new(RedisEditKind.StringSet, B("edits:string")) { Value = B("ours") })
        };
        Require((await Raw(writer, false, token, "SET", "edits:string", "theirs", "KEEPTTL")).Error is null, "The concurrent write failed.");
        try { await session.ApplyEdits(conflicting, token); throw new InvalidOperationException("Redis edits: a conflicting batch was applied."); }
        catch (InvalidOperationException error) when (!error.Message.StartsWith("Redis edits:"))
        {
            Require(error.Message.StartsWith("edits:string changed after the change was staged") && error.Message.Contains("Nothing was written"), $"The conflict said: {error.Message}");
        }
        Require((await Raw(writer, false, token, "GET", "edits:string")).Text == "theirs" &&
            (await Raw(writer, false, token, "HGET", "edits:hash", "state")).Text == "shipped", "A conflicting batch wrote something.");
        // A key that is deleted and recreated as another type is a conflict too.
        var retyped = await Stage(new(RedisEditKind.SetAdd, B("edits:set")) { Part = B("late") });
        await Raw(writer, false, token, "DEL", "edits:set");
        await Raw(writer, false, token, "RPUSH", "edits:set", "now a list");
        try { await session.ApplyEdits([retyped], token); throw new InvalidOperationException("Redis edits: a change to a retyped key was applied."); }
        catch (InvalidOperationException error) when (!error.Message.StartsWith("Redis edits:"))
        {
            Require(error.Message.Contains("it was a set when staged and is a list now"), $"The retyped conflict said: {error.Message}");
        }

        // Batch 2: remove a list element by position, rename, delete, and create a key of each type.
        var second = new RedisEditBatch();
        async Task Add2(RedisChange draft) => Require(second.Add(await Stage(draft), false) is null, $"{draft.Kind} wasn't staged in the second batch.");
        await Add2(new(RedisEditKind.ListRemove, B("edits:list")) { Index = 2 });
        await Add2(new(RedisEditKind.Rename, B("edits:hash")) { Part = B("edits:renamed") });
        await Add2(new(RedisEditKind.Delete, B("edits:zset")));
        await Add2(new(RedisEditKind.Create, B("edits:new:string")) { Type = "string", Value = B("hello") });
        await Add2(new(RedisEditKind.Create, B("edits:new:hash")) { Type = "hash", Part = B("a"), Value = B("1") });
        await Add2(new(RedisEditKind.Create, B("edits:new:list")) { Type = "list", Value = B("first") });
        await Add2(new(RedisEditKind.Create, B("edits:new:set")) { Type = "set", Part = B("one") });
        await Add2(new(RedisEditKind.Create, B("edits:new:zset")) { Type = "zset", Part = B("one"), Score = "1.5" });
        await Add2(new(RedisEditKind.Create, B("edits:new:stream")) { Type = "stream", Fields = [(B("state"), B("new"))] });
        if (json) await Add2(new(RedisEditKind.Create, B("edits:new:json")) { Type = "ReJSON-RL", Value = B("{\"fresh\":true}") });
        Require(second.Changes[0].Before == "\"Twin Falls\"" && second.Changes[1].Destination == RedisKeyState.Missing &&
            RedisEdits.Commands(second.Changes[1]).Select(RedisEdits.Show).Single() == "RENAME \"edits:hash\" \"edits:renamed\"",
            "The second batch was staged wrongly.");
        await session.ApplyEdits(second.Changes, token);
        Require((await Entries("edits:list")).SequenceEqual(["1=Seattle", "2=Portland", "3=Ogden", "4=Reno"]) &&
            (await session.Inspect(B("edits:hash"), "*", "0", token)).Type == "none" &&
            (await Entries("edits:renamed")).Order().SequenceEqual(["carrier=Union Pacific", "state=shipped"]) &&
            (await session.Inspect(B("edits:zset"), "*", "0", token)).Type == "none" &&
            (await Entries("edits:new:string")).SequenceEqual(["Value=hello"]) && (await Entries("edits:new:hash")).SequenceEqual(["a=1"]) &&
            (await Entries("edits:new:list")).SequenceEqual(["1=first"]) && (await Entries("edits:new:zset")).SequenceEqual(["one=1.5"]) &&
            (await session.Inspect(B("edits:new:set"), "*", "0", token)).Type == "set" &&
            (await session.Inspect(B("edits:new:stream"), "*", "0", token)).Count == 1 &&
            (!json || (await session.Inspect(B("edits:new:json"), "*", "0", token)).Type == "ReJSON-RL"),
            $"The second batch wasn't written: {string.Join(", ", await Entries("edits:list"))}");
        // Outside edits:* the writer can't write (a change the reader staged there is refused).
        RedisChange outside;
        using (var browsing = await RedisWorkspace.Connect(reader, token))
            outside = await browsing.StageEdit(new(RedisEditKind.StringSet, B("shipment:summary")) { Value = B("changed") }, token);
        try { await session.ApplyEdits([outside], token); throw new InvalidOperationException("Redis edits: the writer wrote outside edits:*."); }
        catch (InvalidOperationException error) when (error.Message.StartsWith("This account can't write shipment:summary")) { }
        await Reset(writer, json, token);

        if (clusterReader is not null) await Cluster(clusterReader, token);
    }

    /// <summary>A one-node cluster: a batch in one slot applies; a key in another slot can't join it.</summary>
    static async Task Cluster(string reader, CancellationToken token)
    {
        var address = Writer(reader);
        var writer = RedisWorkspace.Parse(address);
        string[] keys = ["edits:{crate}:a", "edits:{crate}:b", "edits:other"];
        // One DEL per key: the keys are in different slots, and a DEL across slots is refused (CROSSSLOT).
        async Task Clean() { foreach (var key in keys) Require((await Raw(writer, true, token, "DEL", key)).Error is null, $"{key} couldn't be removed."); }
        await Clean();
        try
        {
            using var node = await RedisWorkspace.Connect(address, token);
            Require(node.Cluster, "The cluster writer didn't connect to a cluster node.");
            await Raw(writer, true, token, "SADD", "edits:{crate}:a", "one");
            await Raw(writer, true, token, "SET", "edits:other", "x");
            var batch = new RedisEditBatch();
            Require(batch.Add(await node.StageEdit(new(RedisEditKind.SetAdd, B("edits:{crate}:a")) { Part = B("two") }, token), true) is null &&
                batch.Add(await node.StageEdit(new(RedisEditKind.Create, B("edits:{crate}:b")) { Type = "string", Value = B("b") }, token), true) is null &&
                batch.Add(await node.StageEdit(new(RedisEditKind.StringSet, B("edits:other")) { Value = B("y") }, token), true) == RedisEdits.SlotRule,
                "The cluster batch didn't keep to one slot.");
            try
            {
                await node.ApplyEdits([.. batch.Changes, await node.StageEdit(new(RedisEditKind.StringSet, B("edits:other")) { Value = B("y") }, token)], token);
                throw new InvalidOperationException("Redis edits: a batch across slots was applied.");
            }
            catch (InvalidOperationException error) when (error.Message.Contains("one hash slot") && error.Message.Contains("Nothing was written")) { }
            await node.ApplyEdits(batch.Changes, token);
            Require((await Raw(writer, true, token, "SCARD", "edits:{crate}:a")).Text == "2" && (await Raw(writer, true, token, "GET", "edits:{crate}:b")).Text == "b" &&
                (await Raw(writer, true, token, "GET", "edits:other")).Text == "x", "The cluster batch wasn't written as staged.");
            try { await node.StageEdit(new(RedisEditKind.Rename, B("edits:{crate}:a")) { Part = B("edits:elsewhere") }, token); throw new InvalidOperationException("Redis edits: a cross-slot rename was staged."); }
            catch (ArgumentException error) when (error.Message.Contains("same hash slot")) { }
        }
        finally { await Clean(); }
    }
}
