import Foundation

/// Checks for the Redis slow log and latency, streams, Pub/Sub, key shape, console, cluster and live server views,
/// run by `--check-redis` from RedisWorkspace.check.
extension RedisWorkspace {
    private static func require(_ condition: Bool, _ detail: @autoclosure () -> String) throws {
        if !condition { throw RedisFailure(detail()) }
    }

    private static func doc(_ fields: [(String, RedisNode)]) -> RedisNode {
        .list(fields.flatMap { [RedisNode.of($0.0), $0.1] })
    }

    private static func described(_ name: String, _ flags: String, _ categories: String) -> RedisConsole.Info {
        RedisConsole.Info(name: name, flags: flags.split(separator: " ").map(String.init), categories: categories.split(separator: " ").map(String.init),
                          firstKey: 1, lastKey: 1, step: 1)
    }

    /// The pure parts: tokenizing, refusal, completion, syntax, reply rows, key slots, CLUSTER NODES, consumer states,
    /// shape detection, server names, hit rates, the latency report and Pub/Sub targets.
    static func checkExtrasOffline() throws {
        try require(try RedisConsole.tokenize(#"GET "a b" 'c d' "x\"y" "\x41\n" plain"#) == ["GET", "a b", "c d", "x\"y", "A\n", "plain"] &&
                    (try RedisConsole.tokenize("   ")).isEmpty, "The Redis console split a command line wrongly.")
        try require((try? RedisConsole.tokenize("GET \"open")) == nil, "An unclosed quote was accepted.")
        let refusals: [(String, RedisConsole.Info?, String)] = [
            ("set", described("set", "write denyoom", "@write @string"), "writes data"),
            ("flushall", described("flushall", "write", "@keyspace @write @slow @dangerous"), "writes data"),
            ("slowlog|get", described("slowlog|get", "admin loading stale", "@admin @slow @dangerous"), "administrative"),
            ("keys", described("keys", "readonly", "@keyspace @read @slow @dangerous"), "dangerous"),
            ("eval", described("eval", "noscript stale may_replicate", "@slow @scripting"), "may_replicate"),
            ("subscribe", described("subscribe", "pubsub noscript", "@pubsub @slow"), "Pub/Sub view"),
            ("xread", described("xread", "readonly blocking", "@read @stream @blocking"), "block"),
            ("select", described("select", "loading stale fast", "@keyspace @fast"), "connection"),
            ("nope", nil, "doesn't know")
        ]
        try require(RedisConsole.refusal("get", described("get", "readonly fast", "@read @string @fast")).isEmpty &&
                    refusals.allSatisfy { RedisConsole.refusal($0.0, $0.1).contains($0.2) }, "The Redis console refused the wrong commands.")
        try require(RedisConsole.complete("xin", ["xinfo", "xinfo|groups", "xadd", "get"]) == ["XINFO"] &&
                    RedisConsole.complete("XINFO GR", ["xinfo", "xinfo|groups", "xinfo|stream", "xinfo|help"]) == ["XINFO GROUPS"] &&
                    RedisConsole.lookupName(["XINFO", "groups", "k"], ["xinfo", "xinfo|groups"]) == "xinfo|groups" &&
                    RedisConsole.lookupName(["GET", "k"], ["get"]) == "get", "Redis console completion was wrong.")
        let token = doc([("name", .of("byscore")), ("type", .of("pure-token")), ("token", .of("BYSCORE"))])
        let lex = doc([("name", .of("bylex")), ("type", .of("pure-token")), ("token", .of("BYLEX"))])
        let sortby = doc([("name", .of("sortby")), ("type", .of("oneof")), ("flags", .list([.of("optional")])), ("arguments", .list([token, lex]))])
        let offset = doc([("name", .of("offset")), ("type", .of("integer")), ("display_text", .of("offset"))])
        let count = doc([("name", .of("count")), ("type", .of("integer")), ("display_text", .of("count"))])
        let limit = doc([("name", .of("limit")), ("type", .of("block")), ("token", .of("LIMIT")), ("flags", .list([.of("optional")])), ("arguments", .list([offset, count]))])
        let arguments: [RedisNode] = [
            doc([("name", .of("key")), ("type", .of("key")), ("display_text", .of("key"))]),
            doc([("name", .of("start")), ("type", .of("string")), ("display_text", .of("start"))]),
            sortby, limit,
            doc([("name", .of("member")), ("type", .of("string")), ("display_text", .of("member")), ("flags", .list([.of("multiple")]))])
        ]
        let zrange = RedisNode.list([.of("zrange"), doc([("summary", .of("Returns members in a sorted set within a range of indexes.")), ("since", .of("1.2.0")),
                                                         ("arguments", .list(arguments))])])
        let syntax = RedisConsole.syntax(zrange)
        try require(syntax == "ZRANGE key start [BYSCORE | BYLEX] [LIMIT offset count] member [member ...] — Returns members in a sorted set within a range of indexes. (since 1.2.0)",
                    "Redis syntax help was wrong: \(syntax)")
        let rows = RedisConsole.rows(.list([.of("a"), .list([.of(5), .nilReply]), .list([])]))
        try require(rows == [RedisConsole.Row(path: "1", kind: "text", value: "a"), RedisConsole.Row(path: "2.1", kind: "integer", value: "5"),
                             RedisConsole.Row(path: "2.2", kind: "nil", value: "(nil)"), RedisConsole.Row(path: "3", kind: "array", value: "(empty)")],
                    "Redis console replies were numbered wrongly.")
        try require(RedisCluster.keySlot("123456789") == 12739 && RedisCluster.keySlot("foo") == 12182 &&
                    RedisCluster.keySlot("{user1000}.following") == RedisCluster.keySlot("user1000") &&
                    RedisCluster.keySlot("foo{}{bar}") != RedisCluster.keySlot("bar") &&
                    RedisCluster.hashTag("{cargo}:north") == "cargo" && RedisCluster.hashTag("a{}b").isEmpty, "Redis Cluster key slots were wrong.")
        let parsed = RedisCluster.parseNodes(
            "07c3 10.0.0.1:7000@17000 myself,master - 0 0 1 connected 0-5460 7000\n" +
            "a1b2 10.0.0.2:7001@17001 master - 0 0 2 connected 5461-16383\n" +
            "ffee 10.0.0.3:7002@17002 slave a1b2 0 0 2 connected\n" +
            "dead 10.0.0.4:7003@17003 master,fail - 0 0 3 disconnected\n")
        let shards = parsed.shards
        try require(parsed.myself == "07c3" && shards.count == 3 &&
                    shards[0].ranges == [RedisCluster.Range(start: 0, end: 5460), RedisCluster.Range(start: 7000, end: 7000)] && shards[0].slotCount == 5462 &&
                    shards[1].nodes.count == 2 && shards[1].nodes[1].role == "replica" && shards[1].nodes[1].endpoint == "10.0.0.3:7002" &&
                    shards[1].nodes[1].health == "online" && shards[2].nodes[0].health == "failed" &&
                    RedisCluster.owner(shards, 7000)?.primary?.id == "07c3" && RedisCluster.owner(shards, 6000)?.primary?.id == "a1b2",
                    "CLUSTER NODES was read wrongly.")
        var nodeReading = RedisCluster.Reading()
        nodeReading.enabled = true
        nodeReading.source = "CLUSTER NODES"
        nodeReading.myself = "07c3"
        nodeReading.lookupKey = "foo"
        nodeReading.slot = 12182
        nodeReading.shards = shards
        let nodeReport = RedisCluster.report(nodeReading)
        try require((nodeReport.figure?.marks.filter { $0.kind == "Rect" && $0.role.hasPrefix("series:") }.count ?? 0) >= 4 &&
                    nodeReport.facts.contains { $0.name == "Key foo" && $0.value.contains("10.0.0.2:7001") } &&
                    nodeReport.sections[0].table.rows.count == 3, "The Redis Cluster report was wrong.")
        try require(RedisStreams.state(2, 10 * 60_000).state == "Stuck" && RedisStreams.state(2, 1000).state == "Active" &&
                    RedisStreams.state(0, 2 * 3_600_000).state == "Idle" && RedisStreams.state(0, 1000).state == "Active",
                    "Redis stream consumer states were wrong.")
        try require(RedisTypes.looksGeo([3471579339700058, 3471579339700001]) && !RedisTypes.looksGeo([1, 2, 3]) &&
                    !RedisTypes.looksGeo([3471579339700058.5]) && !RedisTypes.looksGeo([]) &&
                    RedisTypes.hyperloglog(Data("HYLL\u{01}rest".utf8)) == (true, "sparse") && RedisTypes.hyperloglog(Data("HYLL\0".utf8)) == (true, "dense") &&
                    !RedisTypes.hyperloglog(Data("plain".utf8)).hll && RedisTypes.positions(Data([0b0101_1000, 0, 0b0010_0000])) == [1, 3, 4, 18],
                    "Redis key shape detection was wrong.")
        try require(RedisLive.product(["redis_version": "7.2.4", "server_name": "valkey", "valkey_version": "8.1.0"]) == "Valkey 8.1.0" &&
                    RedisLive.product(["redis_version": "8.0.2"]) == "Redis 8.0.2" &&
                    RedisLive.product(["redis_version": "8.0.2", "server_name": "redis"]) == "Redis 8.0.2", "The Redis server name was wrong.")
        let liveA = RedisLive.Sample(at: Date(), info: ["keyspace_hits": "10", "keyspace_misses": "10", "used_memory": "1000"])
        let liveB = RedisLive.Sample(at: Date().addingTimeInterval(2), info: ["keyspace_hits": "40", "keyspace_misses": "20", "used_memory": "1500"])
        let kept = RedisLive.add(Array(repeating: liveA, count: RedisLive.kept), liveB)
        try require(abs(RedisLive.hitRate(nil, liveA) - 0.5) < 1e-9 && abs(RedisLive.hitRate(liveA, liveB) - 0.75) < 1e-9 &&
                    RedisLive.hitRate(liveA, liveA).isNaN && kept.count == RedisLive.kept && kept.last?.info == liveB.info,
                    "Redis live hit rates or history were wrong.")
        var off = RedisLatency.Reading()
        off.threshold = RedisLatency.thresholdFromDoctor("I'm sorry, Dave, I can't do that. Latency monitoring is disabled in this Redis instance.")
        off.slowNote = RedisLatency.slowLogDenied
        let offReport = RedisLatency.report(off)
        try require(offReport.facts.contains { $0.name == "Latency monitor" && $0.value.hasPrefix("Off") } && offReport.sections[1].note == RedisLatency.monitorOff &&
                    offReport.sections[0].note == RedisLatency.slowLogDenied && offReport.figure == nil &&
                    RedisLatency.thresholdFromDoctor("Dave, no latency spike was observed").isEmpty,
                    "The Redis latency report didn't say monitoring is off or the slow log is denied.")
        let targets = try RedisPubSub.targets("news  alerts:* news room[12]")
        try require(targets.channels == ["news"] && targets.patterns == ["alerts:*", "room[12]"], "Redis Pub/Sub targets were split wrongly.")
        try require((try? RedisPubSub.targets("  ")) == nil, "An empty Pub/Sub target was accepted.")
        try require(RedisFigures.bins([1, 2, 3, 4], count: 2).map(\.count) == [2, 2] && RedisFigures.bins([5, 5], count: 4).map(\.count) == [2] &&
                    RedisFigures.sparklines([RedisFigures.Spark(label: "Memory", values: [1, 2, 3], now: "3", role: "teal")], width: 600).marks.filter { $0.kind == "Line" }.count == 3,
                    "Redis figure layouts were wrong.")
    }

    /// A one-node Redis Cluster holding all 16,384 slots (.github/fixtures/redis-cluster.sh).
    static func checkCluster(_ node: RedisWorkspace, address: String, makeTransport: @escaping TransportFactory) async throws {
        let state = try await node.clusterState(key: "{cargo}:north")
        let report = RedisCluster.report(state)
        let shard = state.shards.first
        try require(state.enabled && state.info["cluster_state"] == "ok" && state.source == "CLUSTER SHARDS" && state.shards.count == 1 &&
                    shard?.ranges == [RedisCluster.Range(start: 0, end: 16383)] && shard?.primary?.endpoint.hasSuffix(":\(node.settings.port)") == true &&
                    shard?.primary?.health == "online" && state.slot == RedisCluster.keySlot("cargo") && state.keysInSlot == 2 &&
                    state.myself == shard?.primary?.id && report.facts.contains { $0.name == "Slots assigned" && $0.value.hasPrefix("16,384") } && report.figure != nil,
                    "The Redis Cluster view was wrong: \(state.note) \(state.info)")
        var listed = Set<String>()
        var cursor = "0"
        var first = true
        repeat {
            let page = try await node.scan("*", cursor: cursor, verifyStandalone: first)
            first = false
            for key in page.values { listed.insert(String(decoding: key, as: UTF8.self)) }
            cursor = page.cursor
        } while cursor != "0"
        let inspected = try await node.inspect(Data("{cargo}:north".utf8), filter: "*", cursor: "0")
        let get = try await node.runCommand("GET {cargo}:east")
        let status = try await node.serverStatus()
        try require(listed == ["{cargo}:north", "{cargo}:east", "depot"] && inspected.type == "string" && inspected.entries.map(\.value) == ["crate north"] &&
                    get.reply.value == "crate east" && status.facts.contains { $0.name == "Mode" && $0.value.contains("this node's keys") },
                    "Keys on the Redis Cluster node weren't read: \(listed)")
        let numbered = try RedisWorkspace(address: (address.hasSuffix("/") ? String(address.dropLast()) : address) + "/3", makeTransport: makeTransport)
        do {
            _ = try await numbered.scan("*", cursor: "0", verifyStandalone: true)
            throw RedisFailure("A cluster connection to database 3 was accepted.")
        } catch let error as RedisFailure where error.errorDescription?.contains("only database 0") == true {}
    }

    /// The fixture's slow log, latency events, streams, key shapes, console, cluster state, live samples and Pub/Sub.
    static func checkExtras(_ session: RedisWorkspace, hasSearch: Bool, status: ServerOverview, makeTransport: @escaping TransportFactory) async throws {
        // Slow log and latency: the fixture's two busy scripts are in the slow log and the latency monitor's "command" event.
        let latency = try await session.latency()
        let latencyReport = RedisLatency.report(latency)
        try require(latency.slowNote.isEmpty && latency.latencyNote.isEmpty &&
                    latency.slow.filter({ $0.arguments.first == "EVAL" && $0.micros >= 20_000 }).count >= 2 &&
                    latency.slow.allSatisfy { !$0.client.isEmpty } && latency.slowLength >= Int64(latency.slow.count) &&
                    latency.events.contains { $0.name == "command" && $0.max >= 20 } && (latency.history["command"]?.count ?? 0) >= 2 && latency.threshold != "0" &&
                    latencyReport.figure?.marks.contains { $0.kind == "Dot" && $0.key == "command" } == true &&
                    latencyReport.facts.contains { $0.name == "Latency monitor" && $0.value.hasPrefix("On") } &&
                    latencyReport.sections[0].table.rows.count == latency.slow.count,
                    "The Redis slow log or latency monitor was read wrongly: \(latency.slowNote) \(latency.latencyNote) \(latency.events.map(\.name))")
        // Streams: stream:orders has groups shippers (lag 2, alice holding two entries, bob none) and audit (lag 5).
        let streams = try await session.streams(chosen: "stream:orders")
        let streamsReport = RedisStreams.report(streams)
        let shippers = RedisStreams.Group(name: "shippers", consumers: 2, pending: 2, lastDelivered: "1-3", entriesRead: 3, lag: 2)
        let summary = streams.summaries.first { $0.group == "shippers" }
        try require(streams.key == "stream:orders" && streams.streams.contains { $0.key == "stream:orders" && $0.length == 5 } &&
                    streams.streams.contains { $0.key == "page:stream" } &&
                    streams.info["length"] == "5" && streams.info["first-entry"] == "1-1" && streams.info["last-entry"] == "1-5" &&
                    streams.groups.contains(shippers) && streams.groups.contains { $0.name == "audit" && $0.pending == 0 && $0.lag == 5 } &&
                    streams.consumers.contains { $0.group == "shippers" && $0.name == "alice" && $0.pending == 2 } &&
                    streams.consumers.contains { $0.name == "bob" && $0.pending == 0 } &&
                    summary?.count == 2 && summary?.lowest == "1-1" && summary?.highest == "1-2" &&
                    summary?.consumers.map({ "\($0.consumer)=\($0.count)" }) == ["alice=2"] &&
                    streams.pending.map(\.id) == ["1-1", "1-2"] && streams.pending.allSatisfy { $0.consumer == "alice" && $0.deliveries == 1 } &&
                    streamsReport.figure?.marks.contains { $0.key == "audit" } == true && streamsReport.sections[1].table.rows.count == 2,
                    "Redis streams were read wrongly: \(streams.groups) / \(streams.fullNote)")
        let firstStream = try await session.streams(chosen: "")
        try require(firstStream.key == firstStream.streams.first?.key, "The Redis streams view didn't open the first stream.")
        // Key shape: a sorted set's histogram, a geo set's positions, a HyperLogLog's estimate and a bitmap's bits.
        let scores = try await session.shape(Data("shape:scores".utf8))
        let depots = try await session.shape(Data("shape:depots".utf8))
        let visitors = try await session.shape(Data("shape:visitors".utf8))
        let active = try await session.shape(Data("shape:active".utf8))
        let hashShape = try await session.shape(Data("shipment:2048".utf8))
        let scoresReport = RedisTypes.report(scores)
        let binned = scoresReport.sections[0].table.rows.reduce(0) { $0 + (Int($1[2]) ?? 0) }
        try require(scores.kind == "zset" && scores.count == 40 && !scores.sampled && scores.scores.count == 40 && binned == 40 &&
                    scoresReport.figure?.marks.filter({ $0.kind == "Rect" && $0.role == "teal" }).count == 20 &&
                    depots.kind == "geo" && depots.count == 3 && depots.places.count == 3 &&
                    depots.places.contains { $0.label == "Boise" && abs($0.longitude + 116.2023) < 1e-3 && abs($0.latitude - 43.615) < 1e-3 } &&
                    RedisTypes.report(depots).figure?.marks.filter({ $0.kind == "Dot" }).count == 3 &&
                    visitors.kind == "hyperloglog" && visitors.count == 4 && visitors.encoding == "sparse" &&
                    active.kind == "bitmap" && active.count == 4 && active.firstSet == 1 && active.firstClear == 0 && active.bytes == 2 && active.setBits == [1, 3, 4, 10] &&
                    RedisTypes.report(active).figure?.marks.filter({ $0.role == "accent" }).count == 4 &&
                    hashShape.kind == "other" && RedisTypes.report(hashShape).caption.contains("sorted sets"),
                    "Redis key shapes were read wrongly: \(scores.kind)/\(depots.kind)/\(visitors.kind):\(visitors.count)/\(active.kind):\(active.setBits)")
        // Console: reads run, writes and admin commands are refused before they are sent, Search runs on database 0.
        let names = try await session.commandNames()
        let got = try await session.runCommand("GET shipment:summary")
        let groupsRun = try await session.runCommand("XINFO GROUPS stream:orders")
        let missingRun = try await session.runCommand("HGET shipment:2048 nothing")
        let help = try await session.commandHelp("ZRANGE shape:scores 0")
        try require(names.contains("get") && names.contains("xinfo|groups") && got.refused.isEmpty && got.reply.value == "54 pending" && got.database == 3 &&
                    groupsRun.refused.isEmpty && groupsRun.command?.name == "xinfo|groups" && RedisConsole.rows(groupsRun.reply).contains { $0.value == "shippers" } &&
                    missingRun.reply.isNil && help.hasPrefix("ZRANGE key start stop") && help.contains("since") &&
                    RedisConsole.report(got).sections[0].table.rows.count == 1,
                    "The Redis console didn't run reads: \(got.refused) \(got.reply.flat) / \(help)")
        for (line, reason) in [("SET shipment:summary changed", "writes"), ("FLUSHALL", "writes"), ("SLOWLOG GET 1", "administrative"), ("SELECT 0", "connection"),
                               ("CONFIG GET maxmemory", "administrative"), ("SUBSCRIBE cowboy:news", "Pub/Sub"), ("EVAL \"return 1\" 0", "EVAL_RO"),
                               ("NOSUCHCOMMAND", "doesn't know")] {
            let refused = try await session.runCommand(line)
            try require(refused.refused.contains(reason) && refused.reply.isNil && RedisConsole.report(refused).sections.isEmpty,
                        "The Redis console didn't refuse \(line): \(refused.refused)")
        }
        let stillThere = try await session.inspect(Data("shipment:summary".utf8), filter: "*", cursor: "0")
        try require(stillThere.entries.map(\.value) == ["54 pending"], "A refused console write changed the key.")
        if hasSearch {
            let searched = try await session.runCommand("FT.SEARCH cargo_index cold NOCONTENT")
            try require(searched.database == 0 && searched.reply.all.first?.text == "2" && RedisConsole.report(searched).facts.contains { $0.value.contains("database 0") },
                        "The console's FT.SEARCH didn't run on database 0: \(searched.refused) \(searched.reply.flat)")
        }
        // Cluster on a standalone server: not in cluster mode, but the key's slot is still worked out.
        let standalone = try await session.clusterState(key: "{cargo}:north")
        try require(!standalone.enabled && standalone.slot == RedisCluster.keySlot("cargo") && RedisCluster.report(standalone).facts.contains { $0.value.hasPrefix("Off") },
                    "A standalone Redis server was described as a cluster.")
        // Live server card: two samples drawn as five sparklines, with the server's name.
        let liveFirst = try await session.liveSample()
        try await Task.sleep(nanoseconds: 1_100_000_000)
        let history = RedisLive.add([liveFirst], try await session.liveSample())
        let liveReport = RedisLive.report(history)
        try require(liveReport.facts.contains { $0.name == "Server" && ($0.value.hasPrefix("Redis ") || $0.value.hasPrefix("Valkey ")) } &&
                    liveReport.facts.contains { $0.name == "Eviction policy" } && liveReport.figure?.marks.filter({ $0.kind == "Dot" }).count == 5 &&
                    liveReport.sections[0].table.rows.count == 2 && liveReport.facts.contains { $0.name == "Persistence" && $0.value.contains("Append-only file") } &&
                    status.facts.contains { $0.name == "Version" && $0.value.hasPrefix("Redis ") },
                    "The Redis live server card was wrong.")
        // Pub/Sub: listen to a channel and a pattern, publish as the fixture's publisher, and see both messages arrive.
        let overviewBefore = try await session.pubSub()
        let listener = try await session.listen("cowboy:news cowboy:alerts:*")
        let host = session.settings.host.contains(":") ? "[\(session.settings.host)]" : session.settings.host
        let publisherEndpoint = try parse("redis://cowboy_publisher:cowboy-redis-fixture-publisher@\(host):\(session.settings.port)")
        let transport = try makeTransport(publisherEndpoint)
        try await transport.open()
        let wire = RedisWire(transport)
        _ = try await wire.command("AUTH", "cowboy_publisher", "cowboy-redis-fixture-publisher")
        let during = try await session.pubSub()
        let sent = try await wire.pipeline([[Data("PUBLISH".utf8), Data("cowboy:news".utf8), Data("fresh crates".utf8)],
                                            [Data("PUBLISH".utf8), Data("cowboy:alerts:north".utf8), Data("cold\0chain".utf8)]])
        transport.cancel()
        try require(sent.allSatisfy { if case .number(1) = $0 { return true }; return false }, "The fixture's messages had no subscriber.")
        var waited = 0
        while waited < 50 && listener.feed.received < 2 { try await Task.sleep(nanoseconds: 100_000_000); waited += 1 }
        try require(during.channels.contains { $0.channel == "cowboy:news" && $0.subscribers >= 1 } && during.patterns >= 1 && overviewBefore.note.isEmpty,
                    "PUBSUB CHANNELS, NUMSUB or NUMPAT were read wrongly.")
        listener.stop()
        let feedReport = RedisPubSub.report(overviewBefore, listener.feed)
        let heard = listener.feed.newest()
        try require(!listener.feed.listening && heard.count == 2 &&
                    heard.contains { $0.channel == "cowboy:news" && $0.pattern.isEmpty && $0.payload == "fresh crates" } &&
                    heard.contains { $0.channel == "cowboy:alerts:north" && $0.pattern == "cowboy:alerts:*" && $0.payload == display(Data("cold\0chain".utf8)) } &&
                    feedReport.sections[0].table.rows.count == 2 && feedReport.facts.contains { $0.name == "Messages received" && $0.value == "2" },
                    "Redis Pub/Sub messages didn't arrive: \(heard.map { "\($0.channel)=\($0.payload)" })")
    }
}
