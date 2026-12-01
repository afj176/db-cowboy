import Foundation

struct RedisFailure: LocalizedError {
    let errorDescription: String?
    init(_ description: String) { errorDescription = description }
}

private struct RedisWrongType: LocalizedError {
    let errorDescription: String? = "The key changed type. Refresh the selection."
}

protocol RedisTransport: Sendable {
    func open() async throws
    func send(_ data: Data) async throws
    func receive() async throws -> Data
    func cancel()
}

private actor RedisInspectionFixture: RedisTransport {
    let exchange: [([String], String)]
    private var index = 0

    init(_ exchange: [([String], String)]) { self.exchange = exchange }
    func open() async throws { }
    nonisolated func cancel() { }

    func send(_ data: Data) async throws {
        guard index < exchange.count else { throw RedisFailure("Unexpected command after the Redis inspection fixture ended.") }
        let arguments = exchange[index].0
        let expected = "*\(arguments.count)\r\n" + arguments.map { "$\($0.utf8.count)\r\n\($0)\r\n" }.joined()
        guard data == Data(expected.utf8) else {
            throw RedisFailure("The Redis inspection fixture received an unexpected command at position \(index + 1).")
        }
    }

    func receive() async throws -> Data {
        guard index < exchange.count else { throw RedisFailure("Redis inspection fixture exhausted.") }
        defer { index += 1 }
        return Data(exchange[index].1.utf8)
    }

    var finished: Bool { index == exchange.count }
}

enum RedisReply {
    case data(Data), number(Int64), array([RedisReply]), failure(String), missing

    func bytes() throws -> Data {
        guard case .data(let value) = self else { throw RedisFailure("Redis returned an unexpected byte sequence.") }
        return value
    }

    func count() throws -> Int64 {
        guard case .number(let value) = self else { throw RedisFailure("Redis returned an unexpected number.") }
        return value
    }

    func members() throws -> [RedisReply] {
        guard case .array(let value) = self else { throw RedisFailure("Redis returned an unexpected collection.") }
        return value
    }
}

final class RedisWire {
    private let transport: any RedisTransport
    private var buffer = Data()
    private var position = 0
    private var received = 0
    private var frameBudget = 0
    private static let byteLimit = 16 * 1024 * 1024

    init(_ transport: any RedisTransport) { self.transport = transport }

    func command(_ name: String, key: Data? = nil, allowUnavailable: Bool = false, _ arguments: String...) async throws -> RedisReply {
        var parts = [Data(name.utf8)]
        if let key { parts.append(key) }
        parts.append(contentsOf: arguments.map { Data($0.utf8) })
        var encoded = Data("*\(parts.count)\r\n".utf8)
        for part in parts {
            encoded.append(contentsOf: "$\(part.count)\r\n".utf8)
            encoded.append(part)
            encoded.append(contentsOf: [13, 10])
        }
        try Task.checkCancellation()
        try await transport.send(encoded)
        received = 0
        frameBudget = 12_000
        let reply = try await readFrame(depth: 0)
        if case .failure(let detail) = reply {
            if allowUnavailable && (detail.hasPrefix("NOPERM ") || detail.hasPrefix("ERR unknown command ")) { return .missing }
            if detail.hasPrefix("WRONGTYPE") { throw RedisWrongType() }
            if detail.hasPrefix("MOVED") || detail.hasPrefix("ASK") {
                throw RedisFailure("The key belongs to another Redis cluster node.")
            }
            if name == "AUTH" { throw RedisFailure("Redis rejected the credentials.") }
            throw RedisFailure("Redis declined the read. Check the account’s permissions and database number.")
        }
        return reply
    }

    /// Sends several commands at once and reads their replies in order. Error replies are returned as they are, for
    /// the caller to treat as unavailable; the frame budget covers the whole batch.
    func pipeline(_ commands: [[Data]]) async throws -> [RedisReply] {
        var encoded = Data()
        for parts in commands {
            encoded.append(contentsOf: "*\(parts.count)\r\n".utf8)
            for part in parts {
                encoded.append(contentsOf: "$\(part.count)\r\n".utf8)
                encoded.append(part)
                encoded.append(contentsOf: [13, 10])
            }
        }
        try Task.checkCancellation()
        try await transport.send(encoded)
        received = 0
        frameBudget = 12_000 + commands.count * 4
        var replies: [RedisReply] = []
        replies.reserveCapacity(commands.count)
        for _ in commands { replies.append(try await readFrame(depth: 0)) }
        return replies
    }

    /// Sends commands without reading their replies, for a subscription whose replies arrive as they come.
    func write(_ commands: [[Data]]) async throws {
        var encoded = Data()
        for parts in commands {
            encoded.append(contentsOf: "*\(parts.count)\r\n".utf8)
            for part in parts {
                encoded.append(contentsOf: "$\(part.count)\r\n".utf8)
                encoded.append(part)
                encoded.append(contentsOf: [13, 10])
            }
        }
        try Task.checkCancellation()
        try await transport.send(encoded)
    }

    /// Reads the next reply the server pushes (a subscription's confirmations and messages), each with a fresh budget.
    func next() async throws -> RedisReply {
        received = 0
        frameBudget = 12_000
        return try await readFrame(depth: 0)
    }

    private func readFrame(depth: Int) async throws -> RedisReply {
        guard depth < 8, frameBudget > 0 else { throw RedisFailure("The Redis response exceeded the preview limit.") }
        frameBudget -= 1
        if position > 65_536 {
            buffer = Data(buffer[position...])
            position = 0
        }
        let header = try await line()
        guard let kind = header.first else { throw RedisFailure("Redis returned an empty protocol frame.") }
        let payload = header.dropFirst()
        switch kind {
        case 43: return .data(Data(payload))    // +
        case 45: return .failure(String(decoding: payload, as: UTF8.self))    // -
        case 58:    // :
            guard let count = Int64(String(decoding: payload, as: UTF8.self)) else {
                throw RedisFailure("Redis returned an invalid integer.")
            }
            return .number(count)
        case 36, 42:    // $ and *
            guard let length = Int(String(decoding: payload, as: UTF8.self)), length >= -1 else {
                throw RedisFailure("Redis returned an invalid frame length.")
            }
            if length == -1 { return .missing }
            if kind == 36 {
                guard length <= Self.byteLimit else { throw RedisFailure("The Redis value exceeded the preview limit.") }
                try await ensure(length + 2)
                let end = position + length
                guard buffer[end] == 13, buffer[end + 1] == 10 else { throw RedisFailure("Redis returned an invalid byte sequence.") }
                let data = Data(buffer[position..<end])
                position = end + 2
                return .data(data)
            }
            guard length <= frameBudget else { throw RedisFailure("The Redis collection exceeded the preview limit.") }
            var replies: [RedisReply] = []
            replies.reserveCapacity(length)
            for _ in 0..<length { replies.append(try await readFrame(depth: depth + 1)) }
            return .array(replies)
        default: throw RedisFailure("Redis returned an unsupported protocol frame.")
        }
    }

    private func line() async throws -> Data {
        while true {
            if let end = buffer[position...].firstIndex(of: 13) {
                guard end - position <= 1024 else { throw RedisFailure("The Redis protocol line was too long.") }
                try await ensure(end - position + 2)
                guard buffer[end + 1] == 10 else { throw RedisFailure("Redis returned an invalid protocol line.") }
                let line = Data(buffer[position..<end])
                position = end + 2
                return line
            }
            guard buffer.count - position <= 1024 else { throw RedisFailure("The Redis protocol line was too long.") }
            try await refill()
        }
    }

    private func ensure(_ count: Int) async throws {
        while buffer.count - position < count { try await refill() }
    }

    private func refill() async throws {
        try Task.checkCancellation()
        let segment = try await transport.receive()
        guard !segment.isEmpty else { throw RedisFailure("Redis closed the connection.") }
        received += segment.count
        guard received <= Self.byteLimit else { throw RedisFailure("The Redis response exceeded the preview limit.") }
        buffer.append(segment)
    }
}

struct RedisWorkspace: Sendable {
    struct Endpoint: Sendable {
        let host: String
        let port: UInt16
        let database: Int
        let user: String?
        let password: String?
        let tls: Bool
        var identity: String {
            "\(host.contains(":") ? "[\(host)]" : host):\(port) · DB \(database)"
        }
    }

    struct Keys: Sendable {
        var values: [Data] = []
        var cursor = "0"
        var limited = false
    }

    struct KeyGroup: Identifiable {
        let id: Data
        var indexes: [Int]
        var label: String { id.isEmpty ? "Other keys" : RedisWorkspace.display(id) + ":*" }
    }

    static func groupKeys(_ keys: [Data]) -> [KeyGroup] {
        var groups: [KeyGroup] = []
        var positions: [Data: Int] = [:]
        for (index, key) in keys.enumerated() {
            let prefix = key.firstIndex(of: 0x3A).map { Data(key[..<$0]) } ?? Data()
            if let position = positions[prefix] {
                groups[position].indexes.append(index)
            } else {
                positions[prefix] = groups.count
                groups.append(KeyGroup(id: prefix, indexes: [index]))
            }
        }
        return groups
    }

    struct Entry: Identifiable, Sendable {
        let id: Int
        let name: String
        let value: String
    }

    struct Inspection: Sendable {
        let type: String
        var ttl: Int64 = -2
        var count: Int64?
        var cursor = "0"
        var entries: [Entry] = []
        var limited = false
    }

    typealias TransportFactory = @Sendable (Endpoint) throws -> any RedisTransport
    let settings: Endpoint
    let makeTransport: TransportFactory
    /// COMMAND LIST names and COMMAND DOCS help, read once per connection for the console.
    let commandCache = RedisCommandCache()
    private static let previewLimit = 2048
    private static let hashScan = "HSCAN"
    private static let scanCount = "100"

    static func scanPattern(_ pattern: String) -> String { pattern.isEmpty ? "*" : pattern }

    // Redis matches the bytes supplied on the wire. Swift String equality treats canonical variants as equal.
    static func matchesScanPattern(_ first: String, _ second: String) -> Bool {
        scanPattern(first).utf8.elementsEqual(scanPattern(second).utf8)
    }

    var identity: String { settings.identity }
    var databaseName: String { "db\(settings.database)" }

    static func describeExpiration(_ milliseconds: Int64) -> String {
        if milliseconds == -2 { return "Key unavailable" }
        if milliseconds == -1 { return "No expiration" }
        let seconds = milliseconds / 1_000
        if seconds >= 86_400 { return "\(seconds / 86_400) d \(seconds / 3_600 % 24) h" }
        if seconds >= 3_600 { return "\(seconds / 3_600) h \(seconds / 60 % 60) m" }
        if seconds >= 60 { return "\(seconds / 60) m \(seconds % 60) s" }
        if seconds > 0 { return "\(seconds) s" }
        return "Less than 1 s"
    }

    init(address: String, makeTransport: @escaping TransportFactory) throws {
        settings = try Self.parse(address)
        self.makeTransport = makeTransport
    }

    static func parse(_ address: String) throws -> Endpoint {
        guard let uri = URLComponents(string: address), let scheme = uri.scheme?.lowercased(),
              scheme == "redis" || scheme == "rediss", let hostname = uri.host, !hostname.isEmpty,
              uri.query == nil, uri.fragment == nil, let port = UInt16(exactly: uri.port ?? 6379), port > 0
        else { throw RedisFailure("Enter a redis:// or rediss:// URI with an optional database number.") }
        let path = uri.percentEncodedPath
        let database: Int
        if path.isEmpty || path == "/" {
            database = 0
        } else {
            let number = path.dropFirst()
            guard path.first == "/", !number.isEmpty, number.utf8.allSatisfy({ (48...57).contains($0) }),
                  let valid = Int32(number)
            else { throw RedisFailure("The Redis database must be a nonnegative number.") }
            database = Int(valid)
        }
        let user = uri.user.flatMap { $0.isEmpty ? nil : $0 }
        let host = hostname.hasPrefix("[") && hostname.hasSuffix("]") ? String(hostname.dropFirst().dropLast()) : hostname
        if user != nil && uri.password == nil { throw RedisFailure("Include a password after the colon in the Redis URI.") }
        // AUTH over plain TCP sends the password in clear text; only allow that on this machine.
        let loopback = host == "localhost" || host == "::1" || host.hasPrefix("127.")
        if uri.password != nil && scheme == "redis" && !loopback {
            throw RedisFailure("Use rediss:// to send a Redis password to a remote server.")
        }
        return Endpoint(host: host, port: port, database: database, user: user, password: uri.password, tls: scheme == "rediss")
    }

    /// Runs an action on a fresh connection to the workspace's database, or to `database` when one is given.
    func withConnection<T: Sendable>(verifyStandalone: Bool = false, database: Int? = nil,
        _ action: @escaping @Sendable (RedisWire) async throws -> T) async throws -> T {
        let transport = try makeTransport(settings)
        return try await withThrowingTaskGroup(of: T.self) { group in
            group.addTask {
                try await withTaskCancellationHandler {
                    defer { transport.cancel() }
                    try Task.checkCancellation()
                    try await transport.open()
                    let wire = RedisWire(transport)
                    if let password = settings.password {
                        if let user = settings.user { _ = try await wire.command("AUTH", user, password) }
                        else { _ = try await wire.command("AUTH", password) }
                    }
                    let selected = database ?? settings.database
                    if verifyStandalone {
                        let info = try await wire.command("INFO", allowUnavailable: true, "server")
                        if case .data(let text) = info {
                            let fields = String(decoding: text, as: UTF8.self).split(whereSeparator: \.isNewline)
                            if fields.contains("redis_mode:sentinel") {
                                throw RedisFailure("Choose a standalone Redis endpoint or a Redis Cluster node for key browsing.")
                            }
                            // A cluster node reads keys on its own slots (README, Redis cluster), and only database 0.
                            if fields.contains("redis_mode:cluster") && selected != 0 {
                                throw RedisFailure("A Redis Cluster has only database 0. Connect without a database number, or with /0.")
                            }
                        }
                    }
                    if selected != 0 { _ = try await wire.command("SELECT", String(selected)) }
                    return try await action(wire)
                } onCancel: {
                    transport.cancel()
                }
            }
            group.addTask {
                try await Task.sleep(nanoseconds: 12_000_000_000)
                throw RedisFailure("Redis timed out. Check the endpoint and network.")
            }
            defer { group.cancelAll() }
            guard let result = try await group.next() else { throw CancellationError() }
            return result
        }
    }

    /// Version, uptime, memory, throughput, cache hit rate and persistence from INFO, and the connected clients from
    /// CLIENT LIST when the account may run it.
    func serverStatus() async throws -> ServerOverview {
        try await withConnection(verifyStandalone: false) { wire in
            var text = ""
            if case .data(let bytes) = try await wire.command("INFO") { text = String(decoding: bytes, as: UTF8.self) }
            let info = ServerFacts.parseInfo(text)
            func get(_ name: String) -> String { info[name] ?? "" }
            var lastSave = ""
            if let seconds = Double(get("rdb_last_save_time")), seconds > 0 {
                lastSave = DateFormatter.localizedString(from: Date(timeIntervalSince1970: seconds), dateStyle: .short, timeStyle: .short)
            }
            var memory = ""
            if !get("used_memory_human").isEmpty {
                memory = "\(get("used_memory_human")) · peak \(get("used_memory_peak_human"))"
                if !get("maxmemory_human").isEmpty, get("maxmemory_human") != "0B" { memory += " · limit \(get("maxmemory_human"))" }
            }
            let facts = ServerFacts.kept([
                ("Version", RedisLive.product(info)),
                ("Mode", get("redis_mode") + (get("redis_mode") == "cluster" ? " · key browsing lists this node's keys" : "")), ("Role", get("role")),
                ("Up for", ServerFacts.uptime(Double(get("uptime_in_seconds")))),
                ("Clients", get("connected_clients")), ("Memory in use", memory),
                ("Fragmentation ratio", get("mem_fragmentation_ratio")),
                ("Eviction policy", get("maxmemory_policy")),
                ("Operations per second", get("instantaneous_ops_per_sec")),
                ("Cache hit rate", ServerFacts.hitRate(Double(get("keyspace_hits")), Double(get("keyspace_misses")))),
                ("Last snapshot", lastSave),
                ("Persistence", RedisLive.persistence(RedisLive.Sample(at: Date(), info: info)))
            ])
            let clients = try await wire.command("CLIENT", allowUnavailable: true, "LIST")
            if case .data(let list) = clients {
                return ServerOverview(facts: facts, activity: ServerFacts.parseClients(String(decoding: list, as: UTF8.self)),
                                      note: "Connected clients. The connection DB Cowboy is using is included.")
            }
            return ServerOverview(facts: facts, activity: ServerFacts.parseClients(""),
                                  note: "Listing clients needs the CLIENT LIST permission for this account.")
        }
    }

    /// A sample of up to RedisMemory.sampleSize keys from SCAN, each measured with MEMORY USAGE and described by TYPE,
    /// OBJECT ENCODING, OBJECT IDLETIME (OBJECT FREQ under an LFU policy) and PTTL, sent in batches so the sample costs
    /// few round trips. Keys that vanish while being read are left out (README, Redis memory).
    func memory() async throws -> RedisMemory.Sample {
        try await withConnection { wire in
            var text = ""
            if case .data(let bytes) = try await wire.command("INFO") { text = String(decoding: bytes, as: UTF8.self) }
            let info = ServerFacts.parseInfo(text)
            let lfu = info["maxmemory_policy"]?.contains("lfu") == true
            let size = try await wire.command("DBSIZE").count()
            var seen = Set<Data>()
            var keys: [Data] = []
            var cursor = "0"
            var rounds = 0
            repeat {
                let (next, members) = try Self.scanParts(try await wire.command("SCAN", cursor, "COUNT", "1000"))
                for member in members {
                    let key = try member.bytes()
                    if keys.count < RedisMemory.sampleSize, seen.insert(key).inserted { keys.append(key) }
                }
                cursor = next
                rounds += 1
            } while cursor != "0" && keys.count < RedisMemory.sampleSize && rounds < 200
            let scanned = cursor == "0"
            var measured: [RedisMemory.Key] = []
            func number(_ reply: RedisReply) -> Int64 { if case .number(let value) = reply { return value }; return -1 }
            func string(_ reply: RedisReply) -> String { if case .data(let value) = reply { return String(decoding: value, as: UTF8.self) }; return "" }
            for start in stride(from: 0, to: keys.count, by: 200) {
                try Task.checkCancellation()
                let batch = Array(keys[start..<min(keys.count, start + 200)])
                var commands: [[Data]] = []
                for key in batch {
                    commands.append([Data("MEMORY".utf8), Data("USAGE".utf8), key, Data("SAMPLES".utf8), Data("5".utf8)])
                    commands.append([Data("TYPE".utf8), key])
                    commands.append([Data("OBJECT".utf8), Data("ENCODING".utf8), key])
                    commands.append([Data("OBJECT".utf8), Data((lfu ? "FREQ" : "IDLETIME").utf8), key])
                    commands.append([Data("PTTL".utf8), key])
                }
                let replies = try await wire.pipeline(commands)
                for (offset, key) in batch.enumerated() {
                    let at = offset * 5
                    let usage = number(replies[at])
                    guard usage >= 0 else { continue }
                    let shown = Self.display(key)
                    let age = number(replies[at + 3])
                    let type = string(replies[at + 1])
                    measured.append(RedisMemory.Key(display: shown, prefix: RedisMemory.prefixOf(shown), type: type.isEmpty ? "none" : type,
                                                    encoding: string(replies[at + 2]), bytes: usage, idle: lfu ? -1 : age,
                                                    frequency: lfu ? age : -1, ttlMilliseconds: number(replies[at + 4])))
                }
            }
            return RedisMemory.Sample(databaseSize: size, keys: measured, complete: scanned && measured.count == keys.count, lfu: lfu, info: info)
        }
    }

    func scan(_ pattern: String, cursor: String, verifyStandalone: Bool = false) async throws -> Keys {
        try Self.checkCursor(cursor)
        return try await withConnection(verifyStandalone: verifyStandalone) { wire in
            let reply = try await wire.command("SCAN", cursor, "MATCH", Self.scanPattern(pattern), "COUNT", "100")
            let (next, members) = try Self.scanParts(reply)
            let values = try members.prefix(Self.previewLimit).map { try $0.bytes() }
            return Keys(values: values, cursor: next, limited: members.count > values.count)
        }
    }

    func inspect(_ key: Data, filter: String, cursor: String) async throws -> Inspection {
        return try await withConnection { wire in
            let missing = Inspection(type: "none")
            for attempt in 0..<2 {
                let type = try String(decoding: await wire.command("TYPE", key: key).bytes(), as: UTF8.self)
                if type == "none" { return missing }
                var preview: Inspection
                do { preview = try await readEntries(wire, key: key, type: type, filter: filter, cursor: attempt == 0 ? cursor : "0") }
                catch is RedisWrongType { continue }
                let observedType = try String(decoding: await wire.command("TYPE", key: key).bytes(), as: UTF8.self)
                if observedType == "none" { return missing }
                if observedType != type { continue }
                preview.ttl = try await wire.command("PTTL", key: key).count()
                return preview.ttl == -2 ? missing : preview
            }
            throw RedisFailure("The Redis key changed while it was being read. Refresh the key.")
        }
    }

    private func readEntries(_ wire: RedisWire, key: Data, type: String, filter: String, cursor: String) async throws -> Inspection {
        let continuation = try Self.entryContinuation(type: type, cursor: cursor)
        var result = Inspection(type: type)
        switch type {
        case "hash", "set":
            let isHash = type == "hash"
            result.count = try await wire.command(isHash ? "HLEN" : "SCARD", key: key).count()
            let response = isHash
                ? try await wire.command(Self.hashScan, key: key, continuation, "MATCH", Self.scanPattern(filter), "COUNT", Self.scanCount)
                : try await wire.command("SSCAN", key: key, continuation, "COUNT", "100")
            let (next, members) = try Self.scanParts(response)
            result.cursor = next == "0" ? next : "\(type):\(next)"
            result.entries = try Self.entries(members, pairs: isHash)
            result.limited = members.count / (isHash ? 2 : 1) > result.entries.count
        case "string":
            result.count = try await wire.command("STRLEN", key: key).count()
            let data = try await wire.command("GETRANGE", key: key, "0", "4095").bytes()
            result.entries = [Entry(id: 0, name: "Value", value: Self.display(data))]
            result.limited = (result.count ?? 0) > data.count
        case "list", "zset":
            guard let offset = Int64(continuation), offset >= 0, offset <= Int64.max - 100 else {
                throw RedisFailure("The Redis entry offset is invalid.")
            }
            let sorted = type == "zset"
            result.count = try await wire.command(sorted ? "ZCARD" : "LLEN", key: key).count()
            let first = String(offset), last = String(offset + 99)
            let response = sorted
                ? try await wire.command("ZRANGE", key: key, first, last, "WITHSCORES")
                : try await wire.command("LRANGE", key: key, first, last)
            result.entries = try Self.entries(response.members(), pairs: sorted, offset: offset)
            if !result.entries.isEmpty, (result.count ?? 0) - offset > result.entries.count {
                result.cursor = "\(type):\(offset + Int64(result.entries.count))"
            }
        case "stream":
            result.count = try await wire.command("XLEN", key: key).count()
            let start = continuation == "0" ? "-" : continuation
            let messages = try await wire.command("XRANGE", key: key, start, "+", "COUNT", "101").members()
            for message in messages.prefix(100) {
                let pair = try message.members()
                guard pair.count == 2 else { throw RedisFailure("Redis returned an incomplete stream entry.") }
                let fields = try pair[1].members()
                guard fields.count.isMultiple(of: 2) else { throw RedisFailure("Redis returned an incomplete stream field.") }
                let summary = try Self.entries(Array(fields.prefix(16)), pairs: true)
                    .map { "\($0.name) = \($0.value)" }.joined(separator: " · ")
                result.entries.append(Entry(id: result.entries.count, name: try Self.display(pair[0].bytes()), value: summary))
                result.limited = result.limited || fields.count > 16
            }
            if messages.count > 100 {
                let unread = try messages[100].members()
                guard unread.count == 2 else { throw RedisFailure("Redis returned an incomplete stream entry.") }
                result.cursor = "stream:\(Self.display(try unread[0].bytes()))"
            }
        case "ReJSON-RL":
            // A JSON document, one entry per leaf by its path.
            let document = Self.text(try await wire.command("JSON.GET", key: key, "$"), raw: true)
            let flat = try RedisModules.flattenJson(document.isEmpty ? "null" : document, limit: Self.previewLimit)
            result.count = Int64(flat.leaves.count)
            result.entries = flat.leaves.enumerated().map { Entry(id: $0.offset, name: $0.element.path, value: $0.element.value) }
            result.limited = flat.limited
        case "TSDB-TYPE":
            // A time series: its newest samples, newest first.
            let details = Self.pairs(try await wire.command("TS.INFO", key: key))
            result.count = details.first { $0.0 == "totalSamples" }.flatMap { Int64($0.1) }
            let points = (try? await wire.command("TS.REVRANGE", key: key, "-", "+", "COUNT", "100").members()) ?? []
            let formatter = DateFormatter()
            formatter.locale = Locale(identifier: "en_US_POSIX")
            formatter.timeZone = TimeZone(identifier: "UTC")
            formatter.dateFormat = "yyyy-MM-dd HH:mm:ss.SSS'Z'"
            for point in points {
                let pair = (try? point.members()) ?? []
                let stamp = pair.first.flatMap { Int64(Self.text($0)) }.map { formatter.string(from: Date(timeIntervalSince1970: Double($0) / 1000)) } ?? ""
                result.entries.append(Entry(id: result.entries.count, name: stamp, value: pair.count > 1 ? Self.text(pair[1]) : ""))
            }
            result.limited = (result.count ?? 0) > Int64(result.entries.count)
        case "TopK-TYPE":
            result.entries = Self.pairs(try await wire.command("TOPK.LIST", key: key, "WITHCOUNT")).enumerated()
                .map { Entry(id: $0.offset, name: $0.element.0, value: $0.element.1) }
            result.count = Int64(result.entries.count)
        default:
            // Other module types show their INFO reply.
            if let summary = RedisModules.summaryCommand(type), !summary.fields.isEmpty {
                result.entries = Self.pairs(try await wire.command(summary.command, key: key)).enumerated()
                    .map { Entry(id: $0.offset, name: $0.element.0, value: $0.element.1) }
            }
        }
        return result
    }

    /// A reply as text: strings shown safely (or as they are, for JSON), numbers, and nested replies as their parts joined.
    static func text(_ reply: RedisReply, raw: Bool = false) -> String {
        switch reply {
        case .data(let bytes): raw ? String(decoding: bytes, as: UTF8.self) : display(bytes)
        case .number(let value): String(value)
        case .array(let items): "[" + items.map { text($0) }.joined(separator: ", ") + "]"
        case .failure, .missing: ""
        }
    }

    /// The name and value pairs of a flat INFO-style reply (BF.INFO, TS.INFO, FT.INFO and the like).
    static func pairs(_ reply: RedisReply) -> [(String, String)] {
        guard case .array(let items) = reply else { return [] }
        return stride(from: 0, to: items.count - 1, by: 2).map { (text(items[$0], raw: true), text(items[$0 + 1], raw: true)) }
    }

    /// The loaded modules, Search indexes and the module keys in a sample of up to 2,000 keys (README, Redis modules).
    /// FT._LIST and FT.INFO need their own permissions; without them the indexes say so.
    func modules() async throws -> RedisModules.Reading {
        try await withConnection { wire in
            var reading = RedisModules.Reading()
            let info = ServerFacts.parseInfo(Self.text(try await wire.command("INFO", "server"), raw: true))
            reading.server = RedisLive.product(info)
            reading.modules = RedisModules.parseModules(Self.text(try await wire.command("INFO", "modules"), raw: true))
            if reading.modules.contains(where: { $0.name == "search" }) {
                if case .array(let list) = try await wire.command("FT._LIST", allowUnavailable: true) {
                    var indexes: [RedisModules.SearchIndex]? = []
                    for name in list.map({ Self.text($0, raw: true) }).sorted().prefix(100) {
                        guard case .array(let details) = try await wire.command("FT.INFO", allowUnavailable: true, name) else { indexes = nil; break }
                        var index = RedisModules.SearchIndex(name: name, on: "", prefixes: "", documents: 0, fields: "")
                        for i in stride(from: 0, to: details.count - 1, by: 2) {
                            switch Self.text(details[i], raw: true) {
                            case "index_definition":
                                for (key, value) in Self.pairs(details[i + 1]) {
                                    if key == "key_type" { index.on = value } else if key == "prefixes" { index.prefixes = value.trimmingCharacters(in: CharacterSet(charactersIn: "[]")) }
                                }
                            case "attributes":
                                if case .array(let attributes) = details[i + 1] {
                                    index.fields = attributes.map { attribute in
                                        let parts = Self.pairs(attribute)
                                        let name = parts.first { $0.0 == "attribute" }?.1 ?? "", kind = parts.first { $0.0 == "type" }?.1 ?? ""
                                        return "\(name) \(kind)".trimmingCharacters(in: .whitespaces)
                                    }.joined(separator: ", ")
                                }
                            case "num_docs":
                                index.documents = Int64(Double(Self.text(details[i + 1], raw: true)) ?? 0)
                            default: break
                            }
                        }
                        indexes?.append(index)
                    }
                    reading.indexes = indexes
                }
                if reading.indexes == nil { reading.indexNote = "Listing Search indexes needs the FT._LIST and FT.INFO permissions for this account." }
            } else {
                reading.indexNote = "The Search module isn't loaded."
            }
            reading.databaseSize = try await wire.command("DBSIZE").count()
            var seen = Set<Data>()
            var keys: [Data] = []
            var cursor = "0"
            var rounds = 0
            repeat {
                let (next, members) = try Self.scanParts(try await wire.command("SCAN", cursor, "COUNT", "1000"))
                for member in members {
                    let key = try member.bytes()
                    if keys.count < RedisMemory.sampleSize, seen.insert(key).inserted { keys.append(key) }
                }
                cursor = next
                rounds += 1
            } while cursor != "0" && keys.count < RedisMemory.sampleSize && rounds < 200
            reading.sampled = keys.count
            let types = keys.isEmpty ? [] : try await wire.pipeline(keys.map { [Data("TYPE".utf8), $0] })
            for (key, reply) in zip(keys, types) where reading.keys.count < 200 {
                let type = Self.text(reply, raw: true)
                guard RedisModules.keyTypes[type] != nil else { continue }
                var summary = ""
                if let command = RedisModules.summaryCommand(type) {
                    let answer = try await wire.pipeline([[Data(command.command.utf8), key]])[0]
                    if case .failure = answer { summary = "Summarising needs \(command.command)." }
                    else if command.fields.isEmpty { summary = "Root " + Self.text(answer, raw: true).trimmingCharacters(in: CharacterSet(charactersIn: "[]")) }
                    else { summary = RedisModules.summarize(Self.pairs(answer), command.fields) }
                }
                reading.keys.append(RedisModules.ModuleKey(key: Self.display(key), type: type, summary: summary))
            }
            return reading
        }
    }

    static func denied(_ detail: String) -> Bool { detail.hasPrefix("NOPERM") || detail.lowercased().contains("permission") }

    static func milliseconds(since start: ContinuousClock.Instant) -> Double {
        let elapsed = start.duration(to: .now)
        return Double(elapsed.components.seconds) * 1000 + Double(elapsed.components.attoseconds) / 1e15
    }

    /// Search indexes with their fields and vector fields, and the vector sets among a sample of up to 2,000 keys
    /// (README, Redis search). Vector set commands need their own permissions; without them the sets say so.
    func searchTargets() async throws -> RedisSearch.Reading {
        try await withConnection { wire in
            var reading = RedisSearch.Reading()
            let info = ServerFacts.parseInfo(Self.text(try await wire.command("INFO", "server"), raw: true))
            reading.server = RedisLive.product(info)
            let modules = RedisModules.parseModules(Self.text(try await wire.command("INFO", "modules"), raw: true))
            if modules.contains(where: { $0.name == "search" }) {
                var listed = false
                if case .array(let list) = try await wire.command("FT._LIST", allowUnavailable: true) {
                    listed = true
                    for name in list.map({ Self.text($0, raw: true) }).sorted().prefix(100) {
                        guard case .array(let details) = try await wire.command("FT.INFO", allowUnavailable: true, name) else { listed = false; break }
                        var index = RedisSearch.Index(name: name, on: "", prefixes: "", documents: 0, fields: "", vectors: [])
                        for i in stride(from: 0, to: details.count - 1, by: 2) {
                            switch Self.text(details[i], raw: true) {
                            case "index_definition":
                                for (key, value) in Self.pairs(details[i + 1]) {
                                    if key == "key_type" { index.on = value } else if key == "prefixes" { index.prefixes = value.trimmingCharacters(in: CharacterSet(charactersIn: "[]")) }
                                }
                            case "attributes":
                                if case .array(let attributes) = details[i + 1] {
                                    (index.fields, index.vectors) = RedisSearch.readAttributes(attributes.map { attribute in
                                        if case .array(let parts) = attribute { return parts.map { Self.text($0, raw: true) } }
                                        return []
                                    })
                                }
                            case "num_docs":
                                index.documents = Int64(Double(Self.text(details[i + 1], raw: true)) ?? 0)
                            default: break
                            }
                        }
                        reading.indexes.append(index)
                    }
                }
                if !listed {
                    reading.indexes = []
                    reading.indexNote = "Listing Search indexes needs the FT._LIST and FT.INFO permissions for this account."
                }
            } else {
                reading.indexNote = "The Search module isn't loaded, so this server has no Search indexes."
            }
            var seen = Set<Data>()
            var keys: [Data] = []
            var cursor = "0"
            var rounds = 0
            repeat {
                let (next, members) = try Self.scanParts(try await wire.command("SCAN", cursor, "COUNT", "1000"))
                for member in members {
                    let key = try member.bytes()
                    if keys.count < RedisMemory.sampleSize, seen.insert(key).inserted { keys.append(key) }
                }
                cursor = next
                rounds += 1
            } while cursor != "0" && keys.count < RedisMemory.sampleSize && rounds < 200
            reading.sampled = keys.count
            let types = keys.isEmpty ? [] : try await wire.pipeline(keys.map { [Data("TYPE".utf8), $0] })
            for (key, type) in zip(keys, types) where Self.text(type, raw: true) == "vectorset" && reading.sets.count < 100 {
                let replies = try await wire.pipeline([[Data("VCARD".utf8), key], [Data("VDIM".utf8), key], [Data("VINFO".utf8), key]])
                if replies.contains(where: { if case .failure(let detail) = $0 { return Self.denied(detail) }; return false }) {
                    reading.sets = []
                    reading.setNote = "Reading vector sets needs the VCARD, VDIM, VINFO and VSIM permissions for this account."
                    break
                }
                func number(_ reply: RedisReply) -> Int64 { if case .number(let value) = reply { return value }; return 0 }
                reading.sets.append(RedisSearch.VectorSet(key: Self.display(key), size: number(replies[0]), dimensions: number(replies[1]),
                                                          quantization: Self.pairs(replies[2]).first { $0.0 == "quant-type" }?.1 ?? "", raw: key))
            }
            reading.sets.sort { $0.key.utf8.lexicographicallyPrecedes($1.key.utf8) }
            return reading
        }
    }

    /// FT.SEARCH on a Search index (README, Redis search). Text is a Search query ranked by relevance; a vector in
    /// brackets finds the nearest documents by the index's first VECTOR field, closest first.
    func searchIndex(_ index: RedisSearch.Index, _ text: String, limit: Int) async throws -> SearchHits.Search {
        let query = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !query.isEmpty else { throw RedisFailure("Enter a Search query, or a vector like [0.1, 0.2].") }
        let limit = min(max(limit, 1), 100)
        let vector = query.hasPrefix("[")
        var field: RedisSearch.VectorField?
        var parts: [Data]
        if vector {
            guard let first = index.vectors.first else { throw RedisFailure("\(index.name) has no vector field; search it with words instead.") }
            field = first
            let blob = try RedisSearch.blob(first, try SearchHits.parseVector(query))
            parts = ["FT.SEARCH", index.name, try RedisSearch.knn(first, limit: limit), "PARAMS", "2", "vector"].map { Data($0.utf8) } + [blob]
                + ["SORTBY", "__distance", "ASC", "LIMIT", "0", String(limit), "DIALECT", "2"].map { Data($0.utf8) }
        } else {
            parts = ["FT.SEARCH", index.name, query, "WITHSCORES", "LIMIT", "0", String(limit), "DIALECT", "2"].map { Data($0.utf8) }
        }
        let hidden = Set(index.vectors.map(\.name))
        let started = ContinuousClock.now
        let command = parts
        // Search indexes cover database 0, and FT.SEARCH run from another database looks its documents up there, misses
        // them and leaves the index returning them without fields afterwards. So it always runs on database 0.
        let hits: [SearchHits.Hit] = try await withConnection(database: 0) { wire in
            let reply = try await wire.pipeline([command])[0]
            if case .failure(let detail) = reply {
                if Self.denied(detail) { throw RedisFailure("Searching needs the FT.SEARCH permission for this account.") }
                throw RedisFailure("Redis couldn't run that search: \(detail)")
            }
            guard case .array(let items) = reply else { throw RedisFailure("Redis returned an unexpected search reply.") }
            var hits: [SearchHits.Hit] = []
            var i = 1
            while i < items.count {
                let key = Self.text(items[i])
                i += 1
                var score = 0.0
                if !vector && i < items.count { score = Double(Self.text(items[i], raw: true)) ?? 0; i += 1 }
                var fields: [(name: String, value: String)] = []
                if i < items.count, case .array(let values) = items[i] {
                    i += 1
                    for j in stride(from: 0, to: values.count - 1, by: 2) {
                        let name = Self.text(values[j], raw: true)
                        if name == "__distance" { score = Double(Self.text(values[j + 1], raw: true)) ?? 0 }
                        else if !hidden.contains(name) { fields.append((name, SearchHits.clipped(Self.text(values[j + 1])))) }
                    }
                }
                hits.append(SearchHits.Hit(label: key, score: score, fields: fields, key: key))
            }
            return hits
        }
        return SearchHits.Search(kind: vector ? "Vector" : "Text", target: index.name, query: query,
                                 measure: field.map { RedisSearch.measure($0.metric) } ?? "relevance", lowerIsCloser: vector,
                                 hits: hits, milliseconds: Self.milliseconds(since: started))
    }

    /// VSIM on a vector set (README, Redis search): the elements most similar to a vector in brackets, or to one of the
    /// set's own elements by name, with their attributes when they have any.
    func searchVectorSet(_ set: RedisSearch.VectorSet, _ text: String, limit: Int) async throws -> SearchHits.Search {
        let query = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !query.isEmpty else { throw RedisFailure("Enter a vector like [0.1, 0.2], or the name of an element in the set.") }
        let limit = min(max(limit, 1), 100)
        var parts = [Data("VSIM".utf8), set.raw]
        if query.hasPrefix("[") {
            let values = try SearchHits.parseVector(query)
            if set.dimensions > 0 && Int64(values.count) != set.dimensions {
                throw RedisFailure("\(set.key) holds vectors of \(SearchHits.grouped(Int(set.dimensions))) numbers; this one has \(SearchHits.grouped(values.count)).")
            }
            parts += (["VALUES", String(values.count)] + values.map { "\($0)" }).map { Data($0.utf8) }
        } else {
            parts += [Data("ELE".utf8), Data(query.utf8)]
        }
        parts += ["WITHSCORES", "COUNT", String(limit)].map { Data($0.utf8) }
        let started = ContinuousClock.now
        let command = parts, key = set.raw
        let hits: [SearchHits.Hit] = try await withConnection { wire in
            let reply = try await wire.pipeline([command])[0]
            if case .failure(let detail) = reply {
                if Self.denied(detail) { throw RedisFailure("Searching vector sets needs the VSIM permission for this account.") }
                throw RedisFailure("Redis couldn't run that search: \(detail)")
            }
            let found = Self.pairs(reply)
            let attributes = found.isEmpty ? [] : try await wire.pipeline(found.map { [Data("VGETATTR".utf8), key, Data($0.0.utf8)] })
            return zip(found, attributes).map { pair, attribute in
                var fields: [(name: String, value: String)] = []
                if case .data = attribute { fields.append(("attributes", Self.text(attribute))) }
                return SearchHits.Hit(label: pair.0, score: Double(pair.1) ?? 0, fields: fields, key: pair.0)
            }
        }
        return SearchHits.Search(kind: "Vector", target: set.key, query: query, measure: "similarity", lowerIsCloser: false,
                                 hits: hits, milliseconds: Self.milliseconds(since: started))
    }

    /// The Search sheet's read: indexes and vector sets, and a search of the chosen one when there's text.
    func search(target: String, text: String) async throws -> SearchRead {
        let reading = try await searchTargets()
        let names = reading.indexes.map(RedisSearch.targetName) + reading.sets.map(RedisSearch.targetName)
        let chosen = SearchHits.chosen(names, target)
        var found: SearchHits.Search?
        if let chosen, !text.isEmpty {
            if let index = reading.indexes.first(where: { RedisSearch.targetName($0) == chosen }) {
                found = try await searchIndex(index, text, limit: SearchHits.defaultLimit)
            } else if let set = reading.sets.first(where: { RedisSearch.targetName($0) == chosen }) {
                found = try await searchVectorSet(set, text, limit: SearchHits.defaultLimit)
            }
        }
        return SearchRead(targets: names, target: chosen ?? "", report: RedisSearch.report(reading, search: found, note: ""))
    }

    private static func entryContinuation(type: String, cursor: String) throws -> String {
        if cursor == "0" { return cursor }
        guard let separator = cursor.firstIndex(of: ":") else {
            try checkCursor(cursor)
            return type == "hash" || type == "set" ? cursor : "0"
        }
        guard cursor[..<separator] == type else { return "0" }
        let value = String(cursor[cursor.index(after: separator)...])
        if type == "stream" {
            let parts = value.split(separator: "-", maxSplits: 1, omittingEmptySubsequences: false)
            guard parts.count == 2, parts.allSatisfy({ (try? checkCursor(String($0))) != nil }) else {
                throw RedisFailure("The Redis stream entry ID is invalid.")
            }
        } else {
            try checkCursor(value)
        }
        return value
    }

    private static func checkCursor(_ cursor: String) throws {
        guard !cursor.isEmpty, cursor.utf8.allSatisfy({ (48...57).contains($0) }), UInt64(cursor) != nil else {
            throw RedisFailure("Redis returned an invalid scan cursor.")
        }
    }

    static func scanParts(_ response: RedisReply) throws -> (String, [RedisReply]) {
        let values = try response.members()
        guard values.count == 2 else { throw RedisFailure("Redis returned an incomplete scan response.") }
        let cursor = try String(decoding: values[0].bytes(), as: UTF8.self)
        try checkCursor(cursor)
        return (cursor, try values[1].members())
    }

    private static func entries(_ values: [RedisReply], pairs: Bool, offset: Int64 = 0) throws -> [Entry] {
        if pairs && values.count % 2 != 0 { throw RedisFailure("Redis returned an incomplete field or score.") }
        let stride = pairs ? 2 : 1
        return try (0..<min(previewLimit, values.count / stride)).map { index in
            let name = pairs ? try display(values[index * stride].bytes()) : String(offset + Int64(index) + 1)
            let value = try display(values[index * stride + stride - 1].bytes())
            return Entry(id: index, name: name, value: value)
        }
    }

    static func hashCommandPreview(_ key: Data, filter: String, cursor: String) -> String {
        let position = cursor.hasPrefix("hash:") ? String(cursor.dropFirst(5)) : cursor
        return "\(hashScan) \(commandArgument(key)) \(position) MATCH \(commandArgument(Data(scanPattern(filter).utf8))) COUNT \(scanCount)"
    }

    private static let hexDigits = Array("0123456789ABCDEF".utf8)

    private static func commandArgument(_ data: Data, limit: Int = 128) -> String {
        var output: [UInt8] = [34]
        output.reserveCapacity(min(data.count, limit) + 2)
        for byte in data.prefix(limit) {
            switch byte {
            case 34, 92: output.append(92); output.append(byte)
            case 32..<127: output.append(byte)
            default:
                output.append(92)
                output.append(120)
                output.append(hexDigits[Int(byte >> 4)])
                output.append(hexDigits[Int(byte & 15)])
            }
        }
        output.append(34)
        return String(decoding: output, as: UTF8.self) + (data.count > limit ? "…" : "")
    }

    static func clipboardKey(_ data: Data) -> (text: String, escaped: Bool) {
        if let text = String(data: data, encoding: .utf8), !text.isEmpty,
           !text.unicodeScalars.contains(where: { $0.value < 32 || (127...159).contains($0.value) }) {
            return (text, false)
        }
        return (commandArgument(data, limit: data.count), true)
    }

    static func display(_ data: Data) -> String {
        if data.isEmpty { return "\"\"" }
        var length = min(data.count, 240)
        while length < data.count && length > 0 && data[length] & 0xc0 == 0x80 { length -= 1 }
        if let text = String(data: data.prefix(length), encoding: .utf8), !text.unicodeScalars.contains(where: {
            CharacterSet.controlCharacters.contains($0)
        }) {
            return text + (length < data.count ? "…" : "")
        }
        return "0x" + data.prefix(120).map { String(format: "%02X", $0) }.joined() + (data.count > 120 ? "…" : "")
    }

    /// Search: the fixture's cargo_index (text, tag and a 3-dimensional cosine vector field) and vectors:cargo.
    private static func checkSearch(_ session: RedisWorkspace, hasSearch: Bool, moduleVectorSets: Bool) async throws {
        let targets = try await session.searchTargets()
        if let set = targets.sets.first {
            guard targets.sets.count == 1, set.key == "vectors:cargo", set.size == 3, set.dimensions == 3, !set.quantization.isEmpty, targets.setNote.isEmpty else {
                throw RedisFailure("Redis vector sets were read wrongly: \(targets.sets.map { "\($0.key):\($0.size):\($0.dimensions)" }) \(targets.setNote)")
            }
            let near = try await session.searchVectorSet(set, "[1, 0.1, 0]", limit: 5)
            let byName = try await session.searchVectorSet(set, "north", limit: 2)
            guard near.kind == "Vector", near.measure == "similarity", !near.lowerIsCloser, near.hits.map(\.label) == ["north", "northeast", "east"],
                  near.hits[0].fields.contains(where: { $0.name == "attributes" && $0.value.contains("cold") }),
                  zip(near.hits, near.hits.dropFirst()).allSatisfy({ $0.score >= $1.score }), byName.hits.map(\.label) == ["north", "northeast"] else {
                throw RedisFailure("Redis vector set search was wrong: \(near.hits.map { "\($0.label)=\($0.score)" })")
            }
            do {
                _ = try await session.searchVectorSet(set, "[1, 0]", limit: 5)
                throw RedisFailure("A 2-number vector searched a 3-dimensional set.")
            } catch let error as RedisFailure where error.errorDescription?.contains("3 numbers") == true {}
        } else if !targets.setNote.isEmpty || moduleVectorSets {
            throw RedisFailure("Redis vector sets were missed: \(targets.setNote)")
        }
        if hasSearch {
            guard let cargo = targets.indexes.first(where: { $0.name == "cargo_index" }), cargo.on == "HASH", cargo.documents == 3,
                  cargo.vectors == [RedisSearch.VectorField(name: "embedding", dataType: "FLOAT32", dimensions: 3, metric: "COSINE", algorithm: "FLAT")],
                  cargo.fields.contains("title TEXT"), cargo.fields.contains("kind TAG"),
                  targets.indexes.contains(where: { $0.name == "module_index" && $0.vectors.isEmpty }) else {
                throw RedisFailure("Redis Search indexes were read wrongly: \(targets.indexes.map { "\($0.name):\($0.on):\($0.documents):\($0.fields)" })")
            }
            let words = try await session.searchIndex(cargo, "cold", limit: 10)
            let tagged = try await session.searchIndex(cargo, "@kind:{dry}", limit: 10)
            let knn = try await session.searchIndex(cargo, "[0, 1, 0]", limit: 3)
            let report = RedisSearch.report(targets, search: knn, note: "")
            guard words.kind == "Text", words.measure == "relevance", words.hits.count == 2,
                  words.hits.allSatisfy({ $0.score > 0 && $0.label.hasPrefix("cargo:") && $0.fields.contains { $0.name == "title" } && !$0.fields.contains { $0.name == "embedding" } }),
                  tagged.hits.map(\.label) == ["cargo:east"],
                  knn.kind == "Vector", knn.measure == "cosine distance", knn.lowerIsCloser, knn.hits.map(\.label) == ["cargo:east", "cargo:northeast", "cargo:north"],
                  abs(knn.hits[0].score) < 1e-6, abs(knn.hits[2].score - 1) < 1e-6,
                  report.sections[0].title == "Neighbours", report.sections[0].table.rows.count == 3, report.sections[1].table.rows.count == targets.indexes.count,
                  report.figure?.marks.filter({ $0.kind == "Rect" && $0.role == "accent" }).count == 1 else {
                throw RedisFailure("Redis Search was wrong: \(knn.hits.map { "\($0.label)=\($0.score)" }) / \(words.hits.map(\.label))")
            }
            for bad in ["[1, 2]", "@kind:{"] {
                if (try? await session.searchIndex(cargo, bad, limit: 3)) != nil { throw RedisFailure("Redis accepted a bad search: \(bad)") }
            }
            if let plain = targets.indexes.first(where: { $0.name == "module_index" }) {
                do {
                    _ = try await session.searchIndex(plain, "[1, 2, 3]", limit: 3)
                    throw RedisFailure("A vector searched an index without vectors.")
                } catch let error as RedisFailure where error.errorDescription?.contains("no vector field") == true {}
            }
            // The fields still come back after searching, so the index wasn't touched from another database.
            guard try await session.searchIndex(cargo, "cold", limit: 10).hits.allSatisfy({ $0.fields.contains { $0.name == "title" } }) else {
                throw RedisFailure("Searching left the Redis index without its fields.")
            }
        } else if !targets.indexNote.contains("isn't loaded") || !targets.indexes.isEmpty {
            throw RedisFailure("A server without Search listed Search indexes.")
        }
        let read = RedisSearch.readAttributes([["identifier", "t", "attribute", "t", "type", "TEXT", "WEIGHT", "1", "SORTABLE"],
                                               ["identifier", "v", "attribute", "v", "type", "VECTOR", "algorithm", "HNSW", "data_type", "FLOAT64", "dim", "4", "distance_metric", "L2"]])
        guard read.fields == "t TEXT, v VECTOR", read.vectors == [RedisSearch.VectorField(name: "v", dataType: "FLOAT64", dimensions: 4, metric: "L2", algorithm: "HNSW")],
              try RedisSearch.blob(read.vectors[0], [1, 2, 3, 4]).count == 32, RedisSearch.measure("IP") == "inner product distance" else {
            throw RedisFailure("Redis Search attributes were read wrongly.")
        }
    }

    private static func checkInspectionChanges() async throws {
        let key = Data("shipment".utf8)
        let type = ["TYPE", "shipment"]
        let count = ["HLEN", "shipment"]
        let ttl = ["PTTL", "shipment"]
        let first = ["HSCAN", "shipment", "0", "MATCH", "*", "COUNT", "100"]
        let next = ["HSCAN", "shipment", "42", "MATCH", "*", "COUNT", "100"]
        let emptyScan = "*2\r\n$1\r\n0\r\n*0\r\n"
        let expired = RedisInspectionFixture([(type, "+hash\r\n"), (count, ":0\r\n"), (first, emptyScan),
                                              (type, "+hash\r\n"), (ttl, ":-2\r\n")])
        let expiredSession = try RedisWorkspace(address: "redis://127.0.0.1", makeTransport: { _ in expired })
        let missing = try await expiredSession.inspect(key, filter: "*", cursor: "0")
        guard await expired.finished, missing.type == "none", missing.ttl == -2, missing.count == nil,
              missing.entries.isEmpty, missing.cursor == "0" else { throw RedisFailure("An expired key kept its stale type or entries.") }

        let newScan = "*2\r\n$1\r\n0\r\n*2\r\n$5\r\nstate\r\n$5\r\nready\r\n"
        let replaced = RedisInspectionFixture([(type, "+hash\r\n"), (count, ":101\r\n"), (next, "-WRONGTYPE Key changed\r\n"),
            (type, "+hash\r\n"), (count, ":1\r\n"), (first, newScan), (type, "+hash\r\n"), (ttl, ":-1\r\n")])
        let replacedSession = try RedisWorkspace(address: "redis://127.0.0.1", makeTransport: { _ in replaced })
        let restarted = try await replacedSession.inspect(key, filter: "*", cursor: "hash:42")
        guard await replaced.finished, restarted.type == "hash", restarted.count == 1, restarted.cursor == "0",
              restarted.entries.map(\.value) == ["ready"] else { throw RedisFailure("A replacement key used the previous key’s cursor.") }
    }

    static func checkTopology() async throws {
        let auth = (["AUTH", "reader", "fixture"], "+OK\r\n")
        func info(_ mode: String) -> String {
            let text = "# Server\r\nredis_mode:\(mode)\r\n"
            return "$\(text.utf8.count)\r\n\(text)\r\n"
        }
        let scan = (["SCAN", "0", "MATCH", "*", "COUNT", "100"], "*2\r\n$1\r\n0\r\n*0\r\n")
        for reply in [info("standalone"), "-NOPERM this user has no permissions to run the 'info' command\r\n",
                      "-ERR unknown command 'info'\r\n"] {
            let fixture = RedisInspectionFixture([auth, (["INFO", "server"], reply), (["SELECT", "3"], "+OK\r\n"), scan])
            let session = try RedisWorkspace(address: "redis://reader:fixture@127.0.0.1/3", makeTransport: { _ in fixture })
            let keys = try await session.scan("*", cursor: "0", verifyStandalone: true)
            guard await fixture.finished, keys.cursor == "0", keys.values.isEmpty else {
                throw RedisFailure("A standalone Redis scan did not start after checking server mode.")
            }
        }
        let clusterFixture = RedisInspectionFixture([auth, (["INFO", "server"], info("cluster")), scan])
        let clusterSession = try RedisWorkspace(address: "redis://reader:fixture@127.0.0.1", makeTransport: { _ in clusterFixture })
        let clusterKeys = try await clusterSession.scan("*", cursor: "0", verifyStandalone: true)
        guard await clusterFixture.finished, clusterKeys.cursor == "0" else { throw RedisFailure("A Redis Cluster node on database 0 was refused.") }
        for (mode, message) in [("cluster", "A Redis Cluster has only database 0. Connect without a database number, or with /0."),
                                ("sentinel", "Choose a standalone Redis endpoint or a Redis Cluster node for key browsing.")] {
            let fixture = RedisInspectionFixture([auth, (["INFO", "server"], info(mode))])
            let session = try RedisWorkspace(address: "redis://reader:fixture@127.0.0.1/3", makeTransport: { _ in fixture })
            do {
                _ = try await session.scan("*", cursor: "0", verifyStandalone: true)
                throw RedisFailure("A Redis \(mode) endpoint was accepted on database 3.")
            } catch let error as RedisFailure where error.errorDescription == message {
                guard await fixture.finished else { throw RedisFailure("Redis topology validation stopped before reading server mode.") }
            }
        }
    }

    static func check(makeTransport: @escaping TransportFactory) async throws {
        let expirations: [(Int64, String)] = [
            (-2, "Key unavailable"), (-1, "No expiration"), (0, "Less than 1 s"), (999, "Less than 1 s"),
            (1_000, "1 s"), (61_999, "1 m 1 s"), (8_040_123, "2 h 14 m"), (93_600_000, "1 d 2 h")
        ]
        guard expirations.allSatisfy({ describeExpiration($0.0) == $0.1 })
        else { throw RedisFailure("Redis expiration formatting failed.") }
        let grouped = groupKeys([Data("shipment:101".utf8), Data([255, 58, 49]), Data("0xFF:1".utf8),
            Data("shipment:west:102".utf8), Data("standalone".utf8), Data(":leading".utf8), Data()])
        guard grouped.map(\.label) == ["shipment:*", "0xFF:*", "0xFF:*", "Other keys"],
              grouped.map(\.indexes) == [[0, 3], [1], [2], [4, 5, 6]]
        else { throw RedisFailure("Redis key grouping changed key identity or namespace order.") }
        let endpoint = try parse("rediss://cowboy:p%40ss@[::1]:6380/3")
        guard endpoint.host == "::1", endpoint.port == 6380, endpoint.database == 3,
              endpoint.tls, endpoint.user == "cowboy", endpoint.password == "p@ss",
              !endpoint.identity.contains("p@ss"), display(Data([255, 0, 9])) == "0xFF0009"
        else { throw RedisFailure("Redis URI or binary preview checks failed.") }
        guard hashCommandPreview(Data([34, 92, 0, 255]), filter: "", cursor: "42") == #"HSCAN "\"\\\x00\xFF" 42 MATCH "*" COUNT 100"#,
              hashCommandPreview(Data(repeating: 0, count: 129), filter: "state:*", cursor: "0").contains("\"… 0 MATCH \"state:*\"")
        else { throw RedisFailure("Hash command preview lost binary identity, cursor, filter, or truncation.") }
        guard matchesScanPattern("", "*"), !matchesScanPattern("é", "e\u{301}"), !matchesScanPattern(" ", "*")
        else { throw RedisFailure("Redis scan pattern comparison did not preserve the bytes sent to the server.") }
        let longKey = String(repeating: "x", count: 300)
        let textKey = clipboardKey(Data((longKey + "é").utf8))
        let binaryKey = clipboardKey(Data(Array(longKey.utf8) + [0, 255]))
        let emptyKey = clipboardKey(Data())
        let controlKey = clipboardKey(Data("a\nb".utf8))
        guard textKey.text == longKey + "é", !textKey.escaped, binaryKey.text == "\"" + longKey + "\\x00\\xFF\"",
              binaryKey.escaped, emptyKey.text == "\"\"", emptyKey.escaped, controlKey.text == #""a\x0Ab""#, controlKey.escaped
        else { throw RedisFailure("Redis clipboard formatting did not preserve the complete key.") }
        for invalid in ["http://localhost", "redis://localhost/-1", "redis://localhost//", "redis://localhost?db=3",
                        "redis://localhost:0", "redis://cowboy@localhost"] {
            guard (try? parse(invalid)) == nil else { throw RedisFailure("An invalid Redis URI was accepted.") }
        }
        guard RedisMemory.pattern("a*b?[c]") == #"a\*b\?\[c\]:*"#, RedisMemory.prefixOf("user:1:name") == "user",
              RedisMemory.prefixOf(":lead").isEmpty, RedisMemory.prefixOf("plain").isEmpty else {
            throw RedisFailure("Redis prefix patterns were not escaped.")
        }
        try await checkInspectionChanges()
        try await checkTopology()
        try checkExtrasOffline()
        // Reviewed edits: the staging rules, summary, commands and digest, without a server (RedisEditsChecks.swift).
        try checkEditsOffline()
        if let cluster = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_REDIS_CLUSTER_URI"] {
            try await checkCluster(RedisWorkspace(address: cluster, makeTransport: makeTransport), address: cluster, makeTransport: makeTransport)
        }
        guard let uri = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_REDIS_URI"] else { return }
        let session = try RedisWorkspace(address: uri, makeTransport: makeTransport)
        var cursor = "0"
        var keys = Set<Data>()
        var pages = 0
        repeat {
            let page = try await session.scan("scan:*", cursor: cursor, verifyStandalone: pages == 0)
            keys.formUnion(page.values)
            cursor = page.cursor
            pages += 1
        } while cursor != "0" && pages < 100
        guard session.identity.hasSuffix(" · DB 3"), session.databaseName == "db3",
              cursor == "0", pages > 1, keys.count == 280 else {
            throw RedisFailure("Redis key scan, cursor handling or database selection failed.")
        }
        let hashKey = Data("shipment:2048".utf8)
        let hash = try await session.inspect(hashKey, filter: "*", cursor: "0")
        let filtered = try await session.inspect(hashKey, filter: "dest*", cursor: "0")
        guard hash.type == "hash", hash.count == 4, hash.ttl > 0,
              hash.entries.contains(where: { $0.name == "binary" && $0.value == "0xFF0009" }),
              hash.entries.contains(where: { $0.name == "empty" && $0.value == "\"\"" }),
              filtered.entries.count == 1, filtered.entries.first?.value == "Salt Lake City"
        else { throw RedisFailure("Redis hash field filtering, TTL or binary preview failed.") }
        let binary = try await session.inspect(Data("shipment:bin\0key".utf8), filter: "*", cursor: "0")
        guard binary.entries.count == 1, binary.entries.first?.value == "54 pending" else {
            throw RedisFailure("Redis could not inspect a binary key.")
        }
        for (key, type, value) in [("summary", "string", "54 pending"), ("stops", "list", "Boise"), ("tags", "set", "cold"),
                                   ("priority", "zset", "2"), ("events", "stream", "state = received")] {
            let item = try await session.inspect(Data("shipment:\(key)".utf8), filter: "*", cursor: "0")
            guard item.type == type, item.ttl == -1, item.entries.contains(where: { $0.value == value }) else {
                throw RedisFailure("Redis \(type) preview failed.")
            }
        }
        let missing = try await session.inspect(Data("unrelated".utf8), filter: "*", cursor: "0")
        guard missing.type == "none", missing.ttl == -2 else { throw RedisFailure("Redis read from the wrong database.") }
        for (type, middle, end) in [("list", "101", "205"), ("zset", "cargo-101", "cargo-205"), ("stream", "1-101", "1-205")] {
            let key = Data("page:\(type)".utf8)
            let first = try await session.inspect(key, filter: "*", cursor: "0")
            guard first.type == type, first.count == 205, first.entries.count == 100, first.cursor.hasPrefix("\(type):"),
                  first.limited == (type == "stream"), !first.entries[0].value.contains("omitted") else {
                throw RedisFailure("Redis \(type) first page failed.")
            }
            let next = try await session.inspect(key, filter: "*", cursor: first.cursor)
            guard next.entries.count == 100, next.entries.first?.name == middle, !next.limited else {
                throw RedisFailure("Redis \(type) second page failed.")
            }
            let last = try await session.inspect(key, filter: "*", cursor: next.cursor)
            guard last.entries.count == 5, last.entries.last?.name == end, last.cursor == "0" else {
                throw RedisFailure("Redis \(type) last page failed.")
            }
            let reset = try await session.inspect(key, filter: "*", cursor: type == "list" ? "zset:100" : "list:100")
            guard reset.entries.first?.name == first.entries.first?.name else {
                throw RedisFailure("A Redis continuation for a different data type must restart at the first page.")
            }
        }
        // Modules: Redis 8 ships JSON, Search, time series and Bloom; the fixture adds a key of each and a Search index.
        let modules = try await session.modules()
        let modulesReport = RedisModules.report(modules)
        if modules.modules.contains(where: { $0.name == "ReJSON" }) {
            guard modules.modules.contains(where: { $0.name == "search" && $0.uses.contains("ReJSON") }),
                  let index = modules.indexes?.first(where: { $0.name == "module_index" }), index.on == "JSON", index.documents == 1,
                  index.fields.contains("name"), modules.keys.contains(where: { $0.key == "module:json" && $0.summary == "Root object" }),
                  modules.keys.contains(where: { $0.key == "module:temps" && $0.summary.contains("totalSamples 2") }),
                  modules.keys.contains(where: { $0.key == "module:seen" && $0.summary.contains("Number of items inserted 1") }),
                  modulesReport.figure != nil, modulesReport.sections[2].table.rows.count == modules.keys.count else {
                throw RedisFailure("Redis modules were read wrongly.")
            }
            let json = try await session.inspect(Data("module:json".utf8), filter: "*", cursor: "0")
            let temps = try await session.inspect(Data("module:temps".utf8), filter: "*", cursor: "0")
            let seen = try await session.inspect(Data("module:seen".utf8), filter: "*", cursor: "0")
            guard json.entries.map({ "\($0.name)=\($0.value)" }) == [#"$.name="Durango""#, "$.stops[0]=1", "$.stops[1]=2", "$.cold=true", #"$.route.from="Boise""#],
                  temps.count == 2, temps.entries.first?.name == "2023-11-14 22:14:20.000Z", temps.entries.first?.value == "4.25",
                  seen.entries.contains(where: { $0.name == "Capacity" }) else {
                throw RedisFailure("Redis module keys did not open in the inspector.")
            }
        } else {
            // Without JSON (Homebrew Redis loads only vector sets, Redis 7 loads nothing) the fixture adds no module keys but a vector set.
            guard modules.keys.allSatisfy({ $0.type == "vectorset" }), (modules.indexes ?? []).isEmpty, !modules.modules.isEmpty || modulesReport.caption.contains("no modules") else {
                throw RedisFailure("A server without JSON reported module keys.")
            }
        }
        guard RedisModules.parseModules("# Modules\r\nmodule:name=search,ver=80001,api=1,filters=0,usedby=[],using=[ReJSON|x],options=[handle-io-errors]\r\n")
                == [RedisModules.Module(name: "search", version: "8.0.1", usedBy: "", uses: "ReJSON, x")],
              try RedisModules.flattenJson(#"[{"a b":[],"c":{}}]"#, limit: 10).leaves.map({ "\($0.path)=\($0.value)" }) == [#"$["a b"]=[]"#, "$.c={}"] else {
            throw RedisFailure("Redis module lines or JSON paths were read wrongly.")
        }
        try await checkSearch(session, hasSearch: modules.modules.contains(where: { $0.name == "search" }),
                              moduleVectorSets: modules.keys.contains(where: { $0.type == "vectorset" }))
        // Memory: every key in the fixture database is measured, grouped by prefix, with its type, encoding and expiry.
        let memory = try await session.memory()
        let memoryReport = RedisMemory.report(memory)
        let prefixes = Dictionary(grouping: memory.keys, by: \.prefix)
        guard memory.complete, Int64(memory.keys.count) == memory.databaseSize, memory.databaseSize > 280, !memory.lfu,
              prefixes["scan"]?.count == 280,
              prefixes["scan"]?.allSatisfy({ $0.type == "string" && $0.encoding == "embstr" && $0.bytes > 0 && $0.ttlMilliseconds == -1 && $0.idle >= 0 }) == true,
              prefixes["shipment"]?.contains(where: { $0.display == "shipment:2048" && $0.type == "hash" && $0.ttlMilliseconds > 0 }) == true,
              prefixes["page"]?.contains(where: { $0.display == "page:stream" && $0.type == "stream" }) == true,
              !memory.keys.contains(where: { $0.display == "unrelated" }),
              memoryReport.figure?.marks.contains(where: { $0.kind == "Rect" && $0.key == "scan" }) == true,
              memoryReport.sections.first?.table.rows.count == prefixes.count else {
            throw RedisFailure("The Redis memory sample was wrong.")
        }
        let status = try await session.serverStatus()
        try await checkExtras(session, hasSearch: modules.modules.contains(where: { $0.name == "search" }), status: status, makeTransport: makeTransport)
        // Reviewed edits (DBCOWBOY_TEST_EDITS=1): the writer derived from the reader, on database 3 and the cluster node.
        if ProcessInfo.processInfo.environment["DBCOWBOY_TEST_EDITS"] == "1" {
            try await checkEdits(reader: uri, cluster: ProcessInfo.processInfo.environment["DBCOWBOY_TEST_REDIS_CLUSTER_URI"], makeTransport: makeTransport)
        }
    }
}
