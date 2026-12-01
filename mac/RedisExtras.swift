import Foundation

/// COMMAND LIST names and COMMAND DOCS help for the console, read once per workspace.
final class RedisCommandCache: @unchecked Sendable {
    private let lock = NSLock()
    private var namesNow: Set<String>?
    private var helpNow: [String: String] = [:]

    var names: Set<String>? {
        get { lock.lock(); defer { lock.unlock() }; return namesNow }
        set { lock.lock(); namesNow = newValue; lock.unlock() }
    }

    func help(_ name: String) -> String? { lock.lock(); defer { lock.unlock() }; return helpNow[name] }
    func remember(_ name: String, _ help: String) { lock.lock(); helpNow[name] = help; lock.unlock() }
}

/// A live subscription (README, Redis Pub/Sub): its feed of messages, and stop to close its connection.
final class RedisListener: @unchecked Sendable {
    let feed: RedisPubSub.Feed
    private let lock = NSLock()
    private var task: Task<Void, Never>?

    init(feed: RedisPubSub.Feed) { self.feed = feed }

    func attach(_ task: Task<Void, Never>) { lock.lock(); self.task = task; lock.unlock() }

    func stop() {
        feed.listening = false
        lock.lock()
        let running = task
        lock.unlock()
        running?.cancel()
    }
}

/// The reads behind the Redis slow log and latency, streams, Pub/Sub, key shape, console, cluster and live server
/// views. Every command here only reads; the console sends only what COMMAND INFO says reads.
extension RedisWorkspace {
    /// A reply as plain data: bulk strings as UTF-8 text, numbers as text, arrays as items.
    static func node(_ reply: RedisReply) -> RedisNode {
        switch reply {
        case .data(let bytes): return .of(String(decoding: bytes, as: UTF8.self))
        case .number(let value): return .of(value)
        case .array(let items): return .list(items.map { node($0) })
        case .failure(let detail): return .failure(detail)
        case .missing: return .nilReply
        }
    }

    /// Runs a read and returns an error reply as a failed node rather than throwing.
    static func attempt(_ wire: RedisWire, _ parts: [String]) async throws -> RedisNode {
        node(try await wire.pipeline([parts.map { Data($0.utf8) }])[0])
    }

    static func attempt(_ wire: RedisWire, raw parts: [Data]) async throws -> RedisNode {
        node(try await wire.pipeline([parts])[0])
    }

    private static func information(_ wire: RedisWire, _ section: String?) async throws -> [String: String] {
        let reply = section == nil ? try await wire.command("INFO") : try await wire.command("INFO", section!)
        return ServerFacts.parseInfo(Self.text(reply, raw: true))
    }

    /// Up to RedisMemory.sampleSize keys from SCAN with their types.
    private static func sampleTypes(_ wire: RedisWire) async throws -> [(key: Data, type: String)] {
        var seen = Set<Data>()
        var keys: [Data] = []
        var cursor = "0"
        var rounds = 0
        repeat {
            let (next, members) = try scanParts(try await wire.command("SCAN", cursor, "COUNT", "1000"))
            for member in members {
                let key = try member.bytes()
                if keys.count < RedisMemory.sampleSize, seen.insert(key).inserted { keys.append(key) }
            }
            cursor = next
            rounds += 1
        } while cursor != "0" && keys.count < RedisMemory.sampleSize && rounds < 200
        let types = keys.isEmpty ? [] : try await wire.pipeline(keys.map { [Data("TYPE".utf8), $0] })
        return zip(keys, types).map { (key: $0.0, type: text($0.1, raw: true)) }
    }

    /// SLOWLOG GET 128, LATENCY LATEST and each event's LATENCY HISTORY (README, Redis slow log and latency).
    func latency() async throws -> RedisLatency.Reading {
        try await withConnection { wire in
            var reading = RedisLatency.Reading()
            reading.server = RedisLive.product(try await Self.information(wire, "server"))
            let slow = try await Self.attempt(wire, ["SLOWLOG", "GET", String(RedisLatency.slowLogCount)])
            if slow.error {
                reading.slowNote = slow.denied ? RedisLatency.slowLogDenied : "Redis couldn't read the slow log: \(slow.text ?? "")"
            } else {
                reading.slow = slow.all.compactMap { RedisLatency.parseSlow($0) }
                let length = try await Self.attempt(wire, ["SLOWLOG", "LEN"])
                if !length.error { reading.slowLength = length.number }
            }
            // The settings need CONFIG GET, which a read-only account usually lacks; LATENCY DOCTOR says when monitoring is off.
            let slower = try await Self.attempt(wire, ["CONFIG", "GET", "slowlog-log-slower-than"])
            if !slower.error { reading.slowerThan = slower.get("slowlog-log-slower-than").value }
            let threshold = try await Self.attempt(wire, ["CONFIG", "GET", "latency-monitor-threshold"])
            if !threshold.error { reading.threshold = threshold.get("latency-monitor-threshold").value }
            let latest = try await Self.attempt(wire, ["LATENCY", "LATEST"])
            if latest.error {
                reading.latencyNote = latest.denied ? RedisLatency.latencyDenied : "Redis couldn't read latency events: \(latest.text ?? "")"
            } else {
                reading.events = latest.all.compactMap { RedisLatency.parseEvent($0) }.sorted { $0.name.utf8.lexicographicallyPrecedes($1.name.utf8) }
                for event in reading.events.prefix(12) {
                    let history = try await Self.attempt(wire, ["LATENCY", "HISTORY", event.name])
                    if history.error { continue }
                    reading.history[event.name] = history.all.filter { $0.all.count >= 2 }.map { (time: $0.all[0].number, milliseconds: $0.all[1].number) }
                }
                if reading.threshold.isEmpty {
                    let doctor = try await Self.attempt(wire, ["LATENCY", "DOCTOR"])
                    if !doctor.error { reading.threshold = RedisLatency.thresholdFromDoctor(doctor.value) }
                }
            }
            return reading
        }
    }

    /// The streams in a sample of keys and, for the chosen one (or the first), XINFO STREAM, its groups, their
    /// consumers, the XPENDING summary and XINFO STREAM FULL's pending entries (README, Redis streams).
    func streams(chosen: String) async throws -> RedisStreams.Reading {
        try await withConnection { wire in
            let info = try await Self.information(wire, "server")
            var reading = RedisStreams.Reading()
            reading.server = RedisLive.product(info)
            reading.major = Int((info["redis_version"] ?? "").split(separator: ".").first.map(String.init) ?? "") ?? 0
            let sample = try await Self.sampleTypes(wire)
            reading.sampled = sample.count
            let streams = Array(sample.filter { $0.type == "stream" }.prefix(RedisStreams.streamLimit).map(\.key))
            let lengths = streams.isEmpty ? [] : try await wire.pipeline(streams.map { [Data("XLEN".utf8), $0] })
            var named: [(raw: Data, key: String, length: Int64)] = []
            for (raw, length) in zip(streams, lengths) {
                var count: Int64 = 0
                if case .number(let value) = length { count = value }
                named.append((raw, Self.display(raw), count))
            }
            named.sort { $0.key.utf8.lexicographicallyPrecedes($1.key.utf8) }
            reading.streams = named.map { (key: $0.key, length: $0.length) }
            guard let pick = named.first(where: { $0.key == chosen }) ?? named.first else { return reading }
            reading.key = pick.key
            let key = pick.raw
            func part(_ text: String) -> Data { Data(text.utf8) }
            let stream = try await Self.attempt(wire, raw: [part("XINFO"), part("STREAM"), key])
            if stream.error {
                reading.note = stream.denied ? "Reading streams needs the XINFO permission for this account." : "Redis couldn't describe \(reading.key): \(stream.text ?? "")"
                return reading
            }
            RedisStreams.readInfo(&reading, stream)
            for group in try await Self.attempt(wire, raw: [part("XINFO"), part("GROUPS"), key]).all.map({ RedisStreams.parseGroup($0) }) {
                reading.groups.append(group)
                for consumer in try await Self.attempt(wire, raw: [part("XINFO"), part("CONSUMERS"), key, part(group.name)]).all {
                    reading.consumers.append(RedisStreams.parseConsumer(group.name, consumer))
                }
                let summary = try await Self.attempt(wire, raw: [part("XPENDING"), key, part(group.name)])
                if !summary.error { reading.summaries.append(RedisStreams.parseSummary(group.name, summary)) }
            }
            let full = try await Self.attempt(wire, raw: [part("XINFO"), part("STREAM"), key, part("FULL"), part("COUNT"), part("10")])
            if full.error {
                reading.fullNote = "XINFO STREAM FULL isn't available here (\(full.text ?? "")); the pending entries aren't listed."
            } else {
                RedisStreams.readFull(&reading, full)
            }
            return reading
        }
    }

    /// The Streams sheet's read: the streams as picker targets, and the chosen one's groups.
    func streamsRead(target: String) async throws -> SearchRead {
        let prefix = RedisStreams.targetName("")
        let reading = try await streams(chosen: target.hasPrefix(prefix) ? String(target.dropFirst(prefix.count)) : target)
        return SearchRead(targets: reading.streams.map { RedisStreams.targetName($0.key) },
                          target: reading.key.isEmpty ? "" : RedisStreams.targetName(reading.key), report: RedisStreams.report(reading))
    }

    /// PUBSUB CHANNELS with NUMSUB, NUMPAT and SHARDCHANNELS (README, Redis Pub/Sub).
    func pubSub() async throws -> RedisPubSub.Overview {
        try await withConnection { wire in
            var overview = RedisPubSub.Overview()
            overview.server = RedisLive.product(try await Self.information(wire, "server"))
            let channels = try await Self.attempt(wire, ["PUBSUB", "CHANNELS"])
            if channels.error {
                overview.note = channels.denied ? RedisPubSub.listDenied : "Redis couldn't list channels: \(channels.text ?? "")"
                return overview
            }
            let names = Array(channels.all.map(\.value).sorted { $0.utf8.lexicographicallyPrecedes($1.utf8) }.prefix(RedisPubSub.channelLimit))
            for start in stride(from: 0, to: names.count, by: 100) {
                let counts = try await Self.attempt(wire, ["PUBSUB", "NUMSUB"] + names[start..<min(names.count, start + 100)]).all
                var i = 0
                while i + 1 < counts.count { overview.channels.append((channel: counts[i].value, subscribers: counts[i + 1].number)); i += 2 }
            }
            let patterns = try await Self.attempt(wire, ["PUBSUB", "NUMPAT"])
            if !patterns.error { overview.patterns = patterns.number }
            let shards = try await Self.attempt(wire, ["PUBSUB", "SHARDCHANNELS"])
            if !shards.error { overview.shardChannels = Array(shards.all.map(\.value).sorted { $0.utf8.lexicographicallyPrecedes($1.utf8) }.prefix(RedisPubSub.channelLimit)) }
            return overview
        }
    }

    /// Subscribes to channels (SUBSCRIBE) and patterns (PSUBSCRIBE) on a connection of its own, outside the time
    /// limit the reads have, and collects what arrives until stop. Returns once the server confirmed every
    /// subscription.
    func listen(_ text: String) async throws -> RedisListener {
        let (channels, patterns) = try RedisPubSub.targets(text)
        let listener = RedisListener(feed: RedisPubSub.Feed(target: (channels + patterns).joined(separator: " ")))
        let transport = try makeTransport(settings)
        let wire = RedisWire(transport)
        do {
            try await transport.open()
            if let password = settings.password {
                if let user = settings.user { _ = try await wire.command("AUTH", user, password) }
                else { _ = try await wire.command("AUTH", password) }
            }
            var commands: [[Data]] = []
            if !channels.isEmpty { commands.append([Data("SUBSCRIBE".utf8)] + channels.map { Data($0.utf8) }) }
            if !patterns.isEmpty { commands.append([Data("PSUBSCRIBE".utf8)] + patterns.map { Data($0.utf8) }) }
            try await wire.write(commands)
            var confirmed = 0
            while confirmed < channels.count + patterns.count {
                switch try await wire.next() {
                case .failure(let detail):
                    throw RedisFailure(Self.denied(detail) ? RedisPubSub.listenDenied : "Redis couldn't subscribe: \(detail)")
                case .array(let items) where !items.isEmpty:
                    let kind = Self.text(items[0], raw: true).lowercased()
                    if kind == "subscribe" || kind == "psubscribe" { confirmed += 1 }
                default: break
                }
            }
        } catch {
            transport.cancel()
            throw error
        }
        let feed = listener.feed
        listener.attach(Task.detached {
            await withTaskCancellationHandler {
                defer { transport.cancel(); feed.listening = false }
                do {
                    while !Task.isCancelled {
                        guard case .array(let items) = try await wire.next(), !items.isEmpty else { continue }
                        let kind = Self.text(items[0], raw: true).lowercased()
                        if kind == "message", items.count >= 3 {
                            feed.add(RedisPubSub.Message(at: Date(), channel: Self.text(items[1], raw: true), pattern: "", payload: Self.text(items[2])))
                        } else if kind == "pmessage", items.count >= 4 {
                            feed.add(RedisPubSub.Message(at: Date(), channel: Self.text(items[2], raw: true), pattern: Self.text(items[1], raw: true), payload: Self.text(items[3])))
                        }
                    }
                } catch {
                    if !Task.isCancelled && feed.listening { feed.problem = "Listening stopped: \(error.localizedDescription)" }
                }
            } onCancel: {
                transport.cancel()
            }
        })
        return listener
    }

    /// A key's shape (README, Redis key shape): a sorted set's scores (a geo set's positions), a HyperLogLog's
    /// estimate, or a bitmap's set bits.
    func shape(_ key: Data) async throws -> RedisTypes.Shape {
        try await withConnection { wire in
            var shape = RedisTypes.Shape()
            shape.key = Self.display(key)
            shape.type = Self.text(try await wire.command("TYPE", key: key), raw: true)
            func number(_ reply: RedisReply) throws -> Int64 { try reply.count() }
            switch shape.type {
            case "zset":
                shape.kind = "zset"
                shape.count = try await wire.command("ZCARD", key: key).count()
                shape.sampled = shape.count > Int64(RedisTypes.scoreSample)
                let reply = shape.sampled
                    ? try await wire.command("ZRANDMEMBER", key: key, String(RedisTypes.scoreSample), "WITHSCORES")
                    : try await wire.command("ZRANGE", key: key, "0", "-1", "WITHSCORES")
                let items = try reply.members()
                var raws: [Data] = []
                var i = 0
                while i + 1 < items.count {
                    let member = try items[i].bytes()
                    raws.append(member)
                    shape.scores.append((member: Self.display(member), score: Double(Self.text(items[i + 1], raw: true)) ?? .nan))
                    i += 2
                }
                if RedisTypes.looksGeo(shape.scores.map(\.score)) {
                    shape.kind = "geo"
                    let members = Array(raws.prefix(RedisTypes.geoLimit))
                    let reply = try await wire.pipeline([[Data("GEOPOS".utf8), key] + members])[0]
                    if case .failure = reply { throw RedisFailure("Redis declined the read. Check the account’s permissions and database number.") }
                    for (member, position) in zip(members, (try? reply.members()) ?? []) {
                        guard case .array(let pair) = position, pair.count == 2 else { continue }
                        shape.places.append(RedisFigures.Place(label: Self.display(member), longitude: Double(Self.text(pair[0], raw: true)) ?? 0,
                                                               latitude: Double(Self.text(pair[1], raw: true)) ?? 0))
                    }
                }
            case "string":
                shape.bytes = try await wire.command("STRLEN", key: key).count()
                let head = try await wire.command("GETRANGE", key: key, "0", "4").bytes()
                let (hll, encoding) = RedisTypes.hyperloglog(head)
                if hll {
                    shape.kind = "hyperloglog"
                    shape.encoding = encoding
                    shape.count = try await wire.command("PFCOUNT", key: key).count()
                    break
                }
                shape.kind = "bitmap"
                shape.count = try await wire.command("BITCOUNT", key: key).count()
                shape.firstSet = try await wire.command("BITPOS", key: key, "1").count()
                shape.firstClear = try await wire.command("BITPOS", key: key, "0").count()
                let bytes = try await wire.command("GETRANGE", key: key, "0", String(RedisTypes.bitmapBytes - 1)).bytes()
                shape.bitsRead = Int64(bytes.count) * 8
                shape.setBits = RedisTypes.positions(bytes)
            case "none":
                shape.kind = "other"
                shape.note = "The key has expired or been removed."
            default:
                shape.kind = "other"
            }
            return shape
        }
    }

    /// COMMAND LIST's names in lower case, for completion; empty when the server or account can't list them.
    func commandNames() async throws -> Set<String> {
        if let names = commandCache.names { return names }
        let list = try await withConnection { wire in try await Self.attempt(wire, ["COMMAND", "LIST"]) }
        if list.error { return [] }
        let names = Set(list.all.map { $0.value.lowercased() })
        commandCache.names = names
        return names
    }

    /// Syntax help for the command a line starts with, from COMMAND DOCS (cached per command).
    func commandHelp(_ line: String) async throws -> String {
        guard let words = try? RedisConsole.tokenize(line), !words.isEmpty else { return "" }
        let name = RedisConsole.lookupName(words, try await commandNames())
        if let cached = commandCache.help(name) { return cached }
        let docs = try await withConnection { wire in try await Self.attempt(wire, ["COMMAND", "DOCS", name]) }
        let help = docs.error ? "" : RedisConsole.syntax(docs)
        commandCache.remember(name, help)
        return help
    }

    /// Runs a console line (README, Redis console) when COMMAND INFO says the command only reads; refuses it
    /// otherwise. Search commands run on database 0.
    func runCommand(_ line: String) async throws -> RedisConsole.Run {
        let words = try RedisConsole.tokenize(line)
        guard !words.isEmpty else { throw RedisFailure("Enter a command, such as GET shipment:summary.") }
        let names = try await commandNames()
        let lookup = RedisConsole.lookupName(words, names)
        let described = try await withConnection { wire in try await Self.attempt(wire, ["COMMAND", "INFO", lookup]) }
        let info = described.error || described.all.isEmpty ? nil : RedisConsole.parseInfo(described.all[0])
        var run = RedisConsole.Run(line: line, arguments: words, command: info, refused: RedisConsole.refusal(lookup, info))
        run.help = try await commandHelp(line)
        if !run.refused.isEmpty { return run }
        let search = RedisConsole.searchCommand(words[0])
        run.database = search ? 0 : settings.database
        let started = ContinuousClock.now
        run.reply = try await withConnection(database: search ? 0 : nil) { wire in
            Self.node(try await wire.pipeline([words.map { Data($0.utf8) }])[0])
        }
        run.milliseconds = Self.milliseconds(since: started)
        return run
    }

    /// CLUSTER INFO, the shards (CLUSTER SHARDS, or CLUSTER NODES before Redis 7) and a key's slot and owner
    /// (README, Redis cluster). A standalone server says it isn't in cluster mode.
    func clusterState(key: String) async throws -> RedisCluster.Reading {
        try await withConnection { wire in
            var reading = RedisCluster.Reading()
            reading.server = RedisLive.product(try await Self.information(wire, "server"))
            reading.lookupKey = key.trimmingCharacters(in: .whitespaces)
            reading.enabled = try await Self.information(wire, "cluster")["cluster_enabled"] == "1"
            if !reading.lookupKey.isEmpty { reading.slot = RedisCluster.keySlot(reading.lookupKey) }
            if !reading.enabled { return reading }
            let state = try await Self.attempt(wire, ["CLUSTER", "INFO"])
            if state.error {
                reading.note = state.denied ? RedisCluster.denied : "Redis couldn't describe the cluster: \(state.text ?? "")"
                return reading
            }
            reading.info = ServerFacts.parseInfo(state.value)
            let shards = try await Self.attempt(wire, ["CLUSTER", "SHARDS"])
            let myself = try await Self.attempt(wire, ["CLUSTER", "MYID"])
            if !myself.error { reading.myself = myself.value }
            if !shards.error {
                reading.source = "CLUSTER SHARDS"
                reading.shards = RedisCluster.parseShards(shards)
            } else {
                let nodes = try await Self.attempt(wire, ["CLUSTER", "NODES"])
                if nodes.error {
                    reading.note = nodes.denied ? RedisCluster.denied : "Redis couldn't list the cluster's nodes: \(nodes.text ?? "")"
                } else {
                    reading.source = "CLUSTER NODES"
                    let parsed = RedisCluster.parseNodes(nodes.value)
                    reading.shards = parsed.shards
                    if reading.myself.isEmpty { reading.myself = parsed.myself }
                }
            }
            if !reading.lookupKey.isEmpty {
                let slot = try await Self.attempt(wire, ["CLUSTER", "KEYSLOT", reading.lookupKey])
                if !slot.error { reading.slot = Int(slot.number) }
                let count = try await Self.attempt(wire, ["CLUSTER", "COUNTKEYSINSLOT", String(reading.slot)])
                let me = reading.myself
                if !count.error, RedisCluster.owner(reading.shards, reading.slot)?.nodes.contains(where: { $0.id == me }) == true {
                    reading.keysInSlot = count.number
                }
            }
            return reading
        }
    }

    /// One sample for the live server card: INFO's default sections, timed.
    func liveSample() async throws -> RedisLive.Sample {
        try await withConnection { wire in RedisLive.Sample(at: Date(), info: try await Self.information(wire, nil)) }
    }
}
