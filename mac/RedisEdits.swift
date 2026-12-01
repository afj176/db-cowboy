import Foundation

// Reviewed typed edits on Redis keys (README, Redis), as the Windows edition makes them (RedisEdits.cs and
// RedisWorkspace.Edits.cs). A change is staged with the state of its key when it was staged (TYPE and a SHA-256 digest
// of DUMP), shown in review as the exact commands it runs, and applied with the rest of the batch in one
// WATCH … MULTI … EXEC on a connection of its own. Foundation only, so the Linux harness compiles it as it ships.

enum RedisEditKind: String, Sendable, CaseIterable {
    case stringSet, hashSet, hashDelete, listPushLeft, listPushRight, listSet, listRemove, setAdd, setRemove
    case zsetAdd, zsetRemove, streamAdd, streamDelete, jsonSet, expire, persist, rename, delete, create
}

/// A key as a change found it when it was staged: its type ("none" when missing) and a SHA-256 of DUMP in hex.
struct RedisKeyState: Sendable, Equatable {
    let type: String
    let digest: String
    static let missing = RedisKeyState(type: "none", digest: "")
    var exists: Bool { type != "none" }
    var review: String { exists ? "\(RedisEdits.typeLabel(type)) · DUMP SHA-256 \(digest.prefix(16))…" : "No such key" }
}

struct RedisField: Sendable, Equatable {
    let field: Data
    let value: Data
}

/// One staged change to one key. `part` is the hash field, member, stream entry ID, JSON path or new name; `value`
/// the string, field value, list element or JSON text; `before` what the part held when it was staged.
struct RedisChange: Sendable, Identifiable {
    let id = UUID()
    var kind: RedisEditKind
    var key: Data
    var part = Data()
    var value = Data()
    var score = ""
    var index: Int64 = 0
    var milliseconds: Int64 = 0
    /// The type a new key is created as: string, hash, list, set, zset, stream or ReJSON-RL.
    var type = ""
    var fields: [RedisField] = []
    /// The value a removed list element is first set to, so LREM removes that one element and no other.
    var marker = Data()
    var original = RedisKeyState.missing
    /// A rename's new name as it was when staged: always missing.
    var destination: RedisKeyState?
    var before = ""

    init(_ kind: RedisEditKind, _ key: Data) {
        self.kind = kind
        self.key = key
    }

    /// Every key the change touches: its key, and a rename's new name.
    var keys: [Data] { kind == .rename ? [key, part] : [key] }
    func caption(_ number: Int) -> String { "\(number). \(RedisEdits.kindName(kind, type: type)) · \(RedisWorkspace.display(key))" }
    var title: String { "\(RedisEdits.kindName(kind, type: type)) · \(RedisWorkspace.display(key))" }
}

/// The staged batch of the Redis workspace: at most 1,000 changes, each target at most once.
struct RedisEditBatch: Sendable {
    static let limit = 1000
    private(set) var changes: [RedisChange] = []
    var isEmpty: Bool { changes.isEmpty }

    /// Adds the change, or says why it can't be staged. On a cluster every key in a batch shares one slot.
    mutating func add(_ change: RedisChange, cluster: Bool) -> String? {
        if changes.count >= Self.limit {
            return "A batch holds at most 1,000 changes. Review and apply or discard the staged changes first."
        }
        if let conflict = RedisEdits.conflict(changes, change) { return conflict }
        if cluster, let first = changes.first {
            let slot = RedisCluster.keySlot(first.key)
            if change.keys.contains(where: { RedisCluster.keySlot($0) != slot }) { return RedisEdits.slotRule }
        } else if cluster && change.kind == .rename && RedisCluster.keySlot(change.key) != RedisCluster.keySlot(change.part) {
            return RedisEdits.slotRule
        }
        changes.append(change)
        return nil
    }

    mutating func remove(_ id: UUID) { changes.removeAll { $0.id == id } }
    mutating func remove(ids: [UUID]) { changes.removeAll { ids.contains($0.id) } }
    mutating func clear() { changes = [] }
    var summary: String { RedisEdits.summary(changes) }
}

/// An apply that stopped partway: Redis ran the transaction, but some commands failed inside it and Redis doesn't undo
/// the others. `written` are the changes whose commands all succeeded.
struct RedisPartialApply: LocalizedError {
    let errorDescription: String?
    let written: [UUID]
}

enum RedisEdits {
    static let slotRule = "On a Redis Cluster one batch can only change keys in one hash slot, so that it applies atomically on one node. " +
        "Keys that share a {hash tag} share a slot. Apply or discard the staged changes first."

    /// The types a new key can be created as, with their names.
    static let creatableTypes: [(type: String, name: String)] =
        [("string", "String"), ("hash", "Hash"), ("list", "List"), ("set", "Set"), ("zset", "Sorted set"), ("stream", "Stream"), ("ReJSON-RL", "JSON")]

    static func kindName(_ kind: RedisEditKind, type: String = "") -> String {
        switch kind {
        case .stringSet: return "Set value"
        case .hashSet: return "Set field"
        case .hashDelete: return "Delete field"
        case .listPushLeft: return "Push left"
        case .listPushRight: return "Push right"
        case .listSet: return "Set element"
        case .listRemove: return "Remove element"
        case .setAdd: return "Add member"
        case .setRemove: return "Remove member"
        case .zsetAdd: return "Set score"
        case .zsetRemove: return "Remove member"
        case .streamAdd: return "Add entry"
        case .streamDelete: return "Delete entry"
        case .jsonSet: return "Set JSON path"
        case .expire: return "Set TTL"
        case .persist: return "Remove TTL"
        case .rename: return "Rename"
        case .delete: return "Delete key"
        case .create:
            let name = creatableTypes.first { $0.type == type }?.name ?? "key"
            return "Create " + name.lowercased()
        }
    }

    /// A key type in words: "sorted set" for zset, "JSON" for ReJSON-RL.
    static func typeLabel(_ type: String) -> String { type == "zset" ? "sorted set" : RedisModules.typeName(type) }

    /// The type a change needs its key to have; "none" for a new key, nil for any type.
    static func requiredType(_ kind: RedisEditKind) -> String? {
        switch kind {
        case .stringSet: return "string"
        case .hashSet, .hashDelete: return "hash"
        case .listPushLeft, .listPushRight, .listSet, .listRemove: return "list"
        case .setAdd, .setRemove: return "set"
        case .zsetAdd, .zsetRemove: return "zset"
        case .streamAdd, .streamDelete: return "stream"
        case .jsonSet: return "ReJSON-RL"
        case .create: return "none"
        default: return nil
        }
    }

    /// One action the key view offers while edits are on.
    struct Action: Sendable, Identifiable {
        let title: String
        let kind: RedisEditKind
        /// It acts on the selected entry.
        let needsEntry: Bool
        /// It asks for values in a dialog; otherwise it stages straight away.
        let dialog: Bool
        var id: String { title }
    }

    /// The actions for a key of this type, in the order the view shows them, after "New key…".
    static func actions(for type: String) -> [Action] {
        var list: [Action] = []
        switch type {
        case "string": list = [Action(title: "Set value…", kind: .stringSet, needsEntry: false, dialog: true)]
        case "hash": list = [Action(title: "Set field…", kind: .hashSet, needsEntry: false, dialog: true),
                             Action(title: "Delete field", kind: .hashDelete, needsEntry: true, dialog: false)]
        case "list": list = [Action(title: "Push left…", kind: .listPushLeft, needsEntry: false, dialog: true),
                             Action(title: "Push right…", kind: .listPushRight, needsEntry: false, dialog: true),
                             Action(title: "Set element…", kind: .listSet, needsEntry: true, dialog: true),
                             Action(title: "Remove element", kind: .listRemove, needsEntry: true, dialog: false)]
        case "set": list = [Action(title: "Add member…", kind: .setAdd, needsEntry: false, dialog: true),
                            Action(title: "Remove member", kind: .setRemove, needsEntry: true, dialog: false)]
        case "zset": list = [Action(title: "Set score…", kind: .zsetAdd, needsEntry: false, dialog: true),
                             Action(title: "Remove member", kind: .zsetRemove, needsEntry: true, dialog: false)]
        case "stream": list = [Action(title: "Add entry…", kind: .streamAdd, needsEntry: false, dialog: true),
                               Action(title: "Delete entry", kind: .streamDelete, needsEntry: true, dialog: false)]
        case "ReJSON-RL": list = [Action(title: "Set JSON path…", kind: .jsonSet, needsEntry: false, dialog: true)]
        default: break
        }
        if type != "none" && !type.isEmpty {
            list += [Action(title: "Set TTL…", kind: .expire, needsEntry: false, dialog: true),
                     Action(title: "Remove TTL", kind: .persist, needsEntry: false, dialog: false),
                     Action(title: "Rename…", kind: .rename, needsEntry: false, dialog: true),
                     Action(title: "Delete key", kind: .delete, needsEntry: false, dialog: false)]
        }
        return list
    }

    private static func wholeKey(_ kind: RedisEditKind) -> Bool { kind == .rename || kind == .delete || kind == .create }
    private static func ttl(_ kind: RedisEditKind) -> Bool { kind == .expire || kind == .persist }
    /// Changes after which list positions no longer match what was read.
    private static func shifts(_ kind: RedisEditKind) -> Bool { kind == .listPushLeft || kind == .listRemove }
    private static func byPosition(_ kind: RedisEditKind) -> Bool { kind == .listSet || kind == .listRemove }

    static func hex(_ data: Data) -> String {
        let digits = Array("0123456789ABCDEF".utf8)
        var out: [UInt8] = []
        out.reserveCapacity(data.count * 2)
        for byte in data {
            out.append(digits[Int(byte >> 4)])
            out.append(digits[Int(byte & 15)])
        }
        return String(decoding: out, as: UTF8.self)
    }

    /// The part of a key a change targets, or nil when several changes may share it (pushes, stream adds).
    private static func target(_ change: RedisChange) -> String? {
        switch change.kind {
        case .stringSet: return "value"
        case .hashSet, .hashDelete: return "field:" + hex(change.part)
        case .setAdd, .setRemove, .zsetAdd, .zsetRemove: return "member:" + hex(change.part)
        case .streamDelete: return "entry:" + hex(change.part)
        case .listSet, .listRemove: return "index:" + String(change.index)
        default: return nil
        }
    }

    private static func noun(_ kind: RedisEditKind) -> String {
        switch kind {
        case .stringSet: return "The value"
        case .listSet, .listRemove: return "This element"
        case .hashSet, .hashDelete: return "This field"
        case .streamDelete: return "This entry"
        default: return "This member"
        }
    }

    /// Why a change can't join the staged ones, or nil.
    static func conflict(_ staged: [RedisChange], _ change: RedisChange) -> String? {
        let name = RedisWorkspace.display(change.key)
        for key in change.keys {
            let touching = staged.filter { $0.keys.contains(key) }
            if touching.isEmpty { continue }
            if touching.contains(where: { wholeKey($0.kind) }) || wholeKey(change.kind) {
                return "\(RedisWorkspace.display(key)) already has a pending change. Apply or discard that batch first."
            }
        }
        let same = staged.filter { $0.key == change.key }
        if ttl(change.kind) && same.contains(where: { ttl($0.kind) }) {
            return "\(name) already has a pending TTL change. Apply or discard that batch first."
        }
        if let aim = target(change), same.contains(where: { target($0) == aim }) {
            return "\(noun(change.kind)) of \(name) already has a pending change. Apply or discard that batch first."
        }
        let positioned = byPosition(change.kind) && same.contains(where: { shifts($0.kind) })
        let shifting = shifts(change.kind) && same.contains(where: { $0.kind == .listRemove })
        if positioned || shifting {
            return "Positions in \(name) shift after its pending removal or left push. Apply or discard that batch first."
        }
        if change.kind == .jsonSet {
            let path = String(decoding: change.part, as: UTF8.self)
            for other in same where other.kind == .jsonSet {
                let otherPath = String(decoding: other.part, as: UTF8.self)
                if path == otherPath || nested(path, inside: otherPath) || nested(otherPath, inside: path) {
                    return "\(name) already has a pending change at \(otherPath), which overlaps \(path). Apply or discard that batch first."
                }
            }
        }
        return nil
    }

    /// Whether a JSON path lies inside another: $.a.b inside $.a, $.a[0] inside $.a.
    private static func nested(_ inner: String, inside outer: String) -> Bool {
        if outer == "$" { return true }
        let a = Array(inner.utf8), b = Array(outer.utf8)
        guard a.count > b.count, Array(a[0..<b.count]) == b else { return false }
        return a[b.count] == 46 || a[b.count] == 91
    }

    /// 1,234 as Windows writes N0.
    static func grouped(_ number: Int64) -> String {
        let digits = Array(String(number.magnitude))
        var out = ""
        for (index, digit) in digits.enumerated() {
            if index > 0 && (digits.count - index) % 3 == 0 { out.append(",") }
            out.append(digit)
        }
        return (number < 0 ? "-" : "") + out
    }

    static func grouped(_ number: Int) -> String { grouped(Int64(number)) }

    /// "3 pending changes · 2 keys · nothing has been written yet".
    static func summary(_ changes: [RedisChange]) -> String {
        if changes.isEmpty { return "No pending changes" }
        var seen = Set<Data>()
        for change in changes { for key in change.keys { seen.insert(key) } }
        let count = changes.count, keys = seen.count
        return "\(grouped(count)) pending change\(count == 1 ? "" : "s") · \(grouped(keys)) key\(keys == 1 ? "" : "s") · nothing has been written yet"
    }

    private static func bytes(_ text: String) -> Data { Data(text.utf8) }

    /// The commands a change runs inside MULTI, exactly as apply sends them.
    static func commands(_ change: RedisChange) throws -> [[Data]] {
        let k = change.key
        let flat = change.fields.flatMap { [$0.field, $0.value] }
        switch change.kind {
        // KEEPTTL: a new value keeps the key's expiry, as every other edit does.
        case .stringSet: return [[bytes("SET"), k, change.value, bytes("KEEPTTL")]]
        case .hashSet: return [[bytes("HSET"), k, change.part, change.value]]
        case .hashDelete: return [[bytes("HDEL"), k, change.part]]
        case .listPushLeft: return [[bytes("LPUSH"), k, change.value]]
        case .listPushRight: return [[bytes("RPUSH"), k, change.value]]
        case .listSet: return [[bytes("LSET"), k, bytes(String(change.index)), change.value]]
        // A list element is removed by position: marked with a value nothing else holds, then that value removed.
        case .listRemove: return [[bytes("LSET"), k, bytes(String(change.index)), change.marker], [bytes("LREM"), k, bytes("1"), change.marker]]
        case .setAdd: return [[bytes("SADD"), k, change.part]]
        case .setRemove: return [[bytes("SREM"), k, change.part]]
        case .zsetAdd: return [[bytes("ZADD"), k, bytes(change.score), change.part]]
        case .zsetRemove: return [[bytes("ZREM"), k, change.part]]
        case .streamAdd: return [[bytes("XADD"), k, bytes("*")] + flat]
        case .streamDelete: return [[bytes("XDEL"), k, change.part]]
        case .jsonSet: return [[bytes("JSON.SET"), k, change.part, change.value]]
        case .expire: return [[bytes("PEXPIRE"), k, bytes(String(change.milliseconds))]]
        case .persist: return [[bytes("PERSIST"), k]]
        case .rename: return [[bytes("RENAME"), k, change.part]]
        case .delete: return [[bytes("DEL"), k]]
        case .create:
            switch change.type {
            case "string": return [[bytes("SET"), k, change.value]]
            case "hash": return [[bytes("HSET"), k, change.part, change.value]]
            case "list": return [[bytes("RPUSH"), k, change.value]]
            case "set": return [[bytes("SADD"), k, change.part]]
            case "zset": return [[bytes("ZADD"), k, bytes(change.score), change.part]]
            case "stream": return [[bytes("XADD"), k, bytes("*")] + flat]
            case "ReJSON-RL": return [[bytes("JSON.SET"), k, bytes("$"), change.value]]
            default: throw RedisFailure("Redis keys can't be created as \(change.type).")
            }
        }
    }

    /// A command as the review shows it: each argument quoted, binary bytes escaped, long values cut with their size.
    static func show(_ command: [Data]) -> String {
        guard let name = command.first else { return "" }
        return String(decoding: name, as: UTF8.self) + command.dropFirst().map { " " + quote($0) }.joined()
    }

    /// A string as JSON writes it, with only quotes, backslashes and control characters escaped.
    static func jsonString(_ text: String) -> String {
        var out = "\""
        for scalar in text.unicodeScalars {
            switch scalar {
            case "\"": out += "\\\""
            case "\\": out += "\\\\"
            case "\n": out += "\\n"
            case "\r": out += "\\r"
            case "\t": out += "\\t"
            case "\u{8}": out += "\\b"
            case "\u{C}": out += "\\f"
            default:
                if scalar.value < 0x20 {
                    let digits = Array("0123456789ABCDEF")
                    out += "\\u00" + String(digits[Int(scalar.value >> 4)]) + String(digits[Int(scalar.value & 15)])
                } else {
                    out.unicodeScalars.append(scalar)
                }
            }
        }
        return out + "\""
    }

    /// An argument as the review shows it: UTF-8 text as a JSON string, other bytes as redis-cli escapes them, cut at
    /// `limit` bytes with the full size after it.
    static func quote(_ data: Data, limit: Int = 1024) -> String {
        let all = [UInt8](data)
        var length = min(limit, all.count)
        // A cut never splits a UTF-8 sequence.
        if length < all.count { while length > 0 && all[length] & 0xc0 == 0x80 { length -= 1 } }
        let tail = length < all.count ? "… (\(grouped(all.count)) bytes)" : ""
        let shown = Array(all[0..<length])
        if let text = String(bytes: shown, encoding: .utf8) { return jsonString(text) + tail }
        let digits = Array("0123456789ABCDEF")
        var out = "\""
        for byte in shown {
            if byte == 34 || byte == 92 { out += "\\" + String(UnicodeScalar(byte)) }
            else if byte >= 32 && byte < 127 { out += String(UnicodeScalar(byte)) }
            else { out += "\\x" + String(digits[Int(byte >> 4)]) + String(digits[Int(byte & 15)]) }
        }
        return out + "\"" + tail
    }

    /// The review's before → after line for a change.
    static func describe(_ change: RedisChange) -> String {
        func v(_ value: Data) -> String { quote(value, limit: 512) }
        let part = v(change.part)
        let fieldList = change.fields.map { "\(v($0.field)) = \(v($0.value))" }.joined(separator: ", ")
        let element = grouped(change.index + 1)
        switch change.kind {
        case .stringSet: return "Value: \(change.before) → \(v(change.value))"
        case .hashSet: return "Field \(part): \(change.before) → \(v(change.value))"
        case .hashDelete: return "Field \(part): \(change.before) → removed"
        case .listPushLeft: return "New first element: \(v(change.value))"
        case .listPushRight: return "New last element: \(v(change.value))"
        case .listSet: return "Element \(element): \(change.before) → \(v(change.value))"
        case .listRemove: return "Element \(element): \(change.before) → removed"
        case .setAdd: return "Member \(part): added"
        case .setRemove: return "Member \(part): removed"
        case .zsetAdd: return "Member \(part): score \(change.before) → \(change.score)"
        case .zsetRemove: return "Member \(part) (score \(change.before)): removed"
        case .streamAdd: return "New entry: " + fieldList
        case .streamDelete: return "Entry \(String(decoding: change.part, as: UTF8.self)): \(change.before) → removed"
        case .jsonSet: return "\(String(decoding: change.part, as: UTF8.self)): \(change.before) → \(String(decoding: change.value, as: UTF8.self))"
        case .expire:
            return "TTL: \(change.before) → expires in \(RedisWorkspace.describeExpiration(change.milliseconds)) (\(grouped(change.milliseconds)) ms)"
        case .persist: return "TTL: \(change.before) → no expiration"
        case .rename: return "Name: \(RedisWorkspace.display(change.key)) → \(RedisWorkspace.display(change.part))"
        case .delete: return "\(typeLabel(change.original.type)) key: \(change.before) → deleted"
        case .create:
            let name = String(kindName(.create, type: change.type).dropFirst(7))
            let head = "New \(name) key"
            switch change.type {
            case "string": return head + ": " + v(change.value)
            case "hash": return head + " with field \(part) = \(v(change.value))"
            case "list": return head + " with element " + v(change.value)
            case "set": return head + " with member " + part
            case "zset": return head + " with member \(part) at score \(change.score)"
            case "stream": return head + " with entry " + fieldList
            default: return head + ": " + String(decoding: change.value, as: UTF8.self)
            }
        }
    }

    /// A score as Redis reads one: a finite or infinite number. Returns why not, or nil.
    static func checkScore(_ text: String) -> String? {
        let trimmed = text.trimmingCharacters(in: .whitespaces)
        if let score = Double(trimmed), !score.isNaN { return nil }
        return "\"\(text)\" isn't a score. Enter a number such as 2.5, or inf."
    }

    /// Whether text is one JSON value. Returns why not, or nil.
    static func checkJson(_ text: String) -> String? {
        do {
            _ = try JSONSerialization.jsonObject(with: Data(text.utf8), options: [.fragmentsAllowed])
            return nil
        } catch {
            return "That isn't valid JSON: " + error.localizedDescription
        }
    }

    /// The object a missing JSON path would be added to ("$.route" for "$.route.to"), or nil when Redis can't add it.
    static func jsonParent(_ path: String) -> String? {
        guard !path.hasSuffix("]"), let dot = path.lastIndex(of: "."), dot > path.startIndex else { return nil }
        let name = path[path.index(after: dot)...]
        let allowed = name.unicodeScalars.allSatisfy { ($0.value < 128 && CharacterSet.alphanumerics.contains($0)) || $0 == "_" }
        return !name.isEmpty && allowed ? String(path[..<dot]) : nil
    }

    /// Stream fields typed one per line as name=value.
    static func parseFields(_ text: String) -> (fields: [RedisField], problem: String?) {
        var fields: [RedisField] = []
        for line in text.replacingOccurrences(of: "\r\n", with: "\n").components(separatedBy: "\n") {
            if line.trimmingCharacters(in: .whitespaces).isEmpty { continue }
            guard let equals = line.firstIndex(of: "="), equals > line.startIndex else {
                return ([], "Write each field as name=value: \"\(line)\" has no name.")
            }
            let name = line[..<equals].trimmingCharacters(in: .whitespaces)
            fields.append(RedisField(field: Data(name.utf8), value: Data(line[line.index(after: equals)...].utf8)))
        }
        return (fields, fields.isEmpty ? "Add at least one field, as name=value." : nil)
    }

    /// A TTL typed in seconds (fractions allowed): the milliseconds, or why not.
    static func parseTtl(_ text: String) -> (milliseconds: Int64, problem: String?) {
        guard let seconds = Double(text.trimmingCharacters(in: .whitespaces)), !seconds.isNaN, seconds > 0, seconds <= 9e12 else {
            return (0, "Enter the time to live in seconds, more than 0.")
        }
        return (max(1, Int64((seconds * 1000).rounded())), nil)
    }

    /// The message for a permission error, which names what the account can't do.
    static func denied(_ detail: String, key: String) -> String {
        "This account can't write \(key): \(detail). Nothing was written."
    }

    // MARK: SHA-256 (the Linux harness has no CryptoKit)

    private static let roundConstants: [UInt32] = [
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2]

    private static func rotate(_ value: UInt32, _ count: UInt32) -> UInt32 { (value >> count) | (value << (32 - count)) }

    /// SHA-256 of the bytes, in upper-case hex as the Windows edition writes digests.
    static func sha256(_ data: Data) -> String {
        var message = [UInt8](data)
        let bits = UInt64(message.count) * 8
        message.append(0x80)
        while message.count % 64 != 56 { message.append(0) }
        for shift in stride(from: 56, through: 0, by: -8) { message.append(UInt8(truncatingIfNeeded: bits >> UInt64(shift))) }
        var hash: [UInt32] = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19]
        var words = [UInt32](repeating: 0, count: 64)
        for block in stride(from: 0, to: message.count, by: 64) {
            for i in 0..<16 {
                let at = block + i * 4
                var word = UInt32(message[at]) << 24
                word |= UInt32(message[at + 1]) << 16
                word |= UInt32(message[at + 2]) << 8
                word |= UInt32(message[at + 3])
                words[i] = word
            }
            for i in 16..<64 {
                let s0 = rotate(words[i - 15], 7) ^ rotate(words[i - 15], 18) ^ (words[i - 15] >> 3)
                let s1 = rotate(words[i - 2], 17) ^ rotate(words[i - 2], 19) ^ (words[i - 2] >> 10)
                words[i] = words[i - 16] &+ s0 &+ words[i - 7] &+ s1
            }
            var a = hash[0], b = hash[1], c = hash[2], d = hash[3], e = hash[4], f = hash[5], g = hash[6], h = hash[7]
            for i in 0..<64 {
                let s1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25)
                let choice = (e & f) ^ (~e & g)
                let t1 = h &+ s1 &+ choice &+ roundConstants[i] &+ words[i]
                let s0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22)
                let majority = (a & b) ^ (a & c) ^ (b & c)
                let t2 = s0 &+ majority
                h = g; g = f; f = e; e = d &+ t1
                d = c; c = b; b = a; a = t1 &+ t2
            }
            hash[0] = hash[0] &+ a; hash[1] = hash[1] &+ b; hash[2] = hash[2] &+ c; hash[3] = hash[3] &+ d
            hash[4] = hash[4] &+ e; hash[5] = hash[5] &+ f; hash[6] = hash[6] &+ g; hash[7] = hash[7] &+ h
        }
        var digest = Data()
        for word in hash { for shift in [24, 16, 8, 0] { digest.append(UInt8(truncatingIfNeeded: word >> UInt32(shift))) } }
        return hex(digest)
    }
}

// MARK: Staging and applying

extension RedisWorkspace {
    /// One command and its reply; an error reply comes back as `.failure`.
    fileprivate static func call(_ wire: RedisWire, _ parts: [Data]) async throws -> RedisReply {
        try await wire.pipeline([parts])[0]
    }

    /// A read while staging: error replies become the browsing views' messages.
    fileprivate static func read(_ wire: RedisWire, _ parts: [Data]) async throws -> RedisReply {
        let reply = try await call(wire, parts)
        if case .failure(let detail) = reply {
            if detail.hasPrefix("WRONGTYPE") { throw RedisFailure("The key changed type. Refresh the selection.") }
            if detail.hasPrefix("MOVED") || detail.hasPrefix("ASK") { throw RedisFailure("The key belongs to another Redis cluster node.") }
            throw RedisFailure("Redis declined the read. Check the account’s permissions and database number.")
        }
        return reply
    }

    fileprivate static func words(_ parts: String...) -> [Data] { parts.map { Data($0.utf8) } }

    fileprivate static func state(type: RedisReply, dump: RedisReply) -> RedisKeyState {
        let name = text(type, raw: true)
        guard name != "none", !name.isEmpty, case .data(let bytes) = dump else { return .missing }
        return RedisKeyState(type: name, digest: RedisEdits.sha256(bytes))
    }

    /// A key's type and DUMP digest, as conflict checks compare them.
    fileprivate static func keyState(_ wire: RedisWire, _ key: Data) async throws -> RedisKeyState {
        let type = try await read(wire, [Data("TYPE".utf8), key])
        if text(type, raw: true) == "none" { return .missing }
        let dump = try await read(wire, [Data("DUMP".utf8), key])
        return state(type: type, dump: dump)
    }

    fileprivate static func clusterMode(_ wire: RedisWire) async throws -> Bool {
        let info = try await wire.command("INFO", allowUnavailable: true, "server")
        guard case .data(let bytes) = info else { return false }
        return String(decoding: bytes, as: UTF8.self).split(whereSeparator: \.isNewline).contains("redis_mode:cluster")
    }

    /// Whether this connection is to a Redis Cluster node, whose batches keep to one hash slot.
    func clusterMode() async throws -> Bool {
        try await withConnection { wire in try await Self.clusterMode(wire) }
    }

    /// A value for the review: quoted, cut at 512 bytes with the full size.
    fileprivate static func shown(_ reply: RedisReply) -> String {
        if case .data(let bytes) = reply { return RedisEdits.quote(bytes, limit: 512) }
        if case .number(let number) = reply { return RedisEdits.quote(Data(String(number).utf8), limit: 512) }
        return "(none)"
    }

    /// The one value a $ path's JSON.GET answer holds, as its text; nil unless it holds exactly one.
    fileprivate static func single(_ json: String) -> (count: Int, value: String?) {
        guard let parsed = try? JSONSerialization.jsonObject(with: Data(json.utf8), options: [.fragmentsAllowed]) else { return (0, nil) }
        guard let list = parsed as? [Any] else { return (1, json) }
        guard list.count == 1 else { return (list.count, nil) }
        let trimmed = json.trimmingCharacters(in: .whitespacesAndNewlines)
        return (1, String(trimmed.dropFirst().dropLast()))
    }

    /// The current value a change edits, as text for its dialog to start from: a string's value, a field's value, a list
    /// element, a member's score or a JSON value. Nil when there is none, or it isn't UTF-8 text under 1 MB.
    func editText(_ kind: RedisEditKind, key: Data, part: Data, index: Int64) async throws -> String? {
        try await withConnection { wire in
            var reply = RedisReply.missing
            switch kind {
            case .stringSet:
                let length = try await Self.read(wire, [Data("STRLEN".utf8), key]).count()
                if length <= 1 << 20 { reply = try await Self.read(wire, [Data("GET".utf8), key]) }
            case .hashSet: reply = try await Self.read(wire, [Data("HGET".utf8), key, part])
            case .listSet: reply = try await Self.read(wire, [Data("LINDEX".utf8), key, Data(String(index).utf8)])
            case .zsetAdd: reply = try await Self.read(wire, [Data("ZSCORE".utf8), key, part])
            case .jsonSet: reply = try await Self.read(wire, [Data("JSON.GET".utf8), key, part])
            default: return nil
            }
            guard case .data(let bytes) = reply, let text = String(data: bytes, encoding: .utf8) else { return nil }
            if kind == .jsonSet && part.first == 36 { return Self.single(text).value }
            return text
        }
    }

    /// Checks a change against the key as it is now and returns it with the key's state and what the part held, or
    /// says (RedisFailure) why it can't be staged.
    func stageEdit(_ draft: RedisChange) async throws -> RedisChange {
        if draft.key.isEmpty { throw RedisFailure("Enter a key name.") }
        return try await withConnection { wire in try await Self.stage(wire, draft) }
    }

    fileprivate static func stage(_ wire: RedisWire, _ draft: RedisChange) async throws -> RedisChange {
        let key = draft.key
        let name = display(key)
        let state = try await keyState(wire, key)
        let required = RedisEdits.requiredType(draft.kind)
        if required == "none" {
            if state.exists { throw RedisFailure("\(name) already exists. Choose another name, or edit that key.") }
        } else if !state.exists {
            throw RedisFailure("\(name) doesn't exist any more. Refresh the keys.")
        } else if let required, state.type != required {
            throw RedisFailure("\(name) is now a \(RedisEdits.typeLabel(state.type)), not a \(RedisEdits.typeLabel(required)). Refresh the key.")
        }
        var change = draft
        change.original = state
        let part = RedisEdits.quote(draft.part, limit: 200)
        func command(_ name: String, _ rest: Data...) -> [Data] { [Data(name.utf8), key] + rest }
        switch draft.kind {
        case .stringSet:
            let length = try await read(wire, command("STRLEN")).count()
            let head = try await read(wire, command("GETRANGE", Data("0".utf8), Data("511".utf8))).bytes()
            change.before = RedisEdits.quote(head, limit: 512) + (length > Int64(head.count) ? "… (\(RedisEdits.grouped(length)) bytes)" : "")
        case .hashSet, .hashDelete:
            let now = try await read(wire, command("HGET", draft.part))
            if case .missing = now, draft.kind == .hashDelete { throw RedisFailure("\(name) has no field \(part).") }
            if case .missing = now { change.before = "(new field)" } else { change.before = shown(now) }
        case .listSet, .listRemove:
            let length = try await read(wire, command("LLEN")).count()
            if draft.index < 0 || draft.index >= length {
                throw RedisFailure("\(name) has no element \(RedisEdits.grouped(draft.index + 1)); it holds \(RedisEdits.grouped(length)). Refresh the key.")
            }
            change.before = shown(try await read(wire, command("LINDEX", Data(String(draft.index).utf8))))
            if draft.kind == .listRemove {
                let token = UUID().uuidString.replacingOccurrences(of: "-", with: "").lowercased()
                change.marker = Data("dbcowboy:removing:\(token)".utf8)
            }
        case .setAdd, .setRemove:
            let member = try await read(wire, command("SISMEMBER", draft.part)).count() == 1
            if draft.kind == .setAdd && member { throw RedisFailure("\(part) is already a member of \(name).") }
            if draft.kind == .setRemove && !member { throw RedisFailure("\(name) has no member \(part).") }
        case .zsetAdd, .zsetRemove:
            if draft.kind == .zsetAdd, let bad = RedisEdits.checkScore(draft.score) { throw RedisFailure(bad) }
            let score = try await read(wire, command("ZSCORE", draft.part))
            let missing: Bool
            if case .missing = score { missing = true } else { missing = false }
            if draft.kind == .zsetRemove && missing { throw RedisFailure("\(name) has no member \(part).") }
            change.score = draft.score.trimmingCharacters(in: .whitespaces)
            change.before = missing ? "(new member)" : text(score, raw: true)
        case .listPushLeft, .listPushRight:
            break
        case .streamAdd:
            if draft.fields.isEmpty { throw RedisFailure("Add at least one field, as name=value.") }
        case .streamDelete:
            let id = String(decoding: draft.part, as: UTF8.self)
            let found = try await read(wire, command("XRANGE", draft.part, draft.part, Data("COUNT".utf8), Data("1".utf8))).members()
            guard let entry = found.first else { throw RedisFailure("\(name) has no entry \(id).") }
            let pair = try entry.members()
            let fields = pair.count > 1 ? try pair[1].members() : []
            var shownFields: [String] = []
            var at = 0
            while at + 1 < fields.count && shownFields.count < 8 {
                shownFields.append("\(display(try fields[at].bytes())) = \(display(try fields[at + 1].bytes()))")
                at += 2
            }
            change.before = shownFields.joined(separator: ", ")
        case .jsonSet:
            let path = String(decoding: draft.part, as: UTF8.self).trimmingCharacters(in: .whitespaces)
            if !path.hasPrefix("$") { throw RedisFailure("Enter a JSON path that starts with $, such as $.name.") }
            if let bad = RedisEdits.checkJson(String(decoding: draft.value, as: UTF8.self)) { throw RedisFailure(bad) }
            let now = try await read(wire, command("JSON.GET", Data(path.utf8)))
            var json = "[]"
            if case .data(let bytes) = now { json = String(decoding: bytes, as: UTF8.self) }
            let found = single(json)
            if found.count > 1 { throw RedisFailure("\(path) matches \(RedisEdits.grouped(found.count)) values in \(name). Enter a path to one value.") }
            change.part = Data(path.utf8)
            if found.count == 1, let value = found.value {
                change.before = value
            } else {
                // A new member of an existing object.
                guard let parent = RedisEdits.jsonParent(path) else {
                    throw RedisFailure("\(path) isn't in \(name), and Redis can only add a new name to an object. Enter an existing path, or a path such as $.route.to.")
                }
                let parentType = try await read(wire, command("JSON.TYPE", Data(parent.utf8)))
                var kinds: [String] = []
                if case .array(let items) = parentType { kinds = items.map { text($0, raw: true) } } else { kinds = [text(parentType, raw: true)] }
                if kinds != ["object"] { throw RedisFailure("\(path) isn't in \(name), and \(parent) isn't an object to add it to.") }
                change.before = "(new)"
            }
        case .expire, .persist:
            let ttl = try await read(wire, command("PTTL")).count()
            if draft.kind == .persist && ttl < 0 { throw RedisFailure("\(name) has no expiration to remove.") }
            if draft.kind == .expire && draft.milliseconds <= 0 { throw RedisFailure("Enter the time to live in seconds, more than 0.") }
            change.before = ttl >= 0 ? "expires in \(describeExpiration(ttl))" : "no expiration"
        case .rename:
            if draft.part.isEmpty { throw RedisFailure("Enter the new name.") }
            if draft.part == draft.key { throw RedisFailure("The new name is the key's name.") }
            if try await clusterMode(wire), RedisCluster.keySlot(draft.part) != RedisCluster.keySlot(draft.key) {
                throw RedisFailure("On a Redis Cluster a key can only be renamed to a name in the same hash slot. Keep its {hash tag}.")
            }
            let destination = try await keyState(wire, draft.part)
            if destination.exists { throw RedisFailure("\(display(draft.part)) already exists. Renaming would replace it; choose another name.") }
            change.destination = destination
        case .delete:
            change.before = RedisEdits.typeLabel(state.type)
        case .create:
            if !RedisEdits.creatableTypes.contains(where: { $0.type == draft.type }) { throw RedisFailure("Choose the new key's type.") }
            if draft.type == "zset", let bad = RedisEdits.checkScore(draft.score) { throw RedisFailure(bad) }
            if draft.type == "stream" && draft.fields.isEmpty { throw RedisFailure("Add at least one field, as name=value.") }
            if draft.type == "ReJSON-RL", let bad = RedisEdits.checkJson(String(decoding: draft.value, as: UTF8.self)) { throw RedisFailure(bad) }
            change.score = draft.score.trimmingCharacters(in: .whitespaces)
        }
        return change
    }

    /// What an error reply during apply means, in words; nothing was written when this is thrown.
    fileprivate static func failure(_ detail: String, key: String, command: String = "") -> RedisFailure {
        if detail.hasPrefix("NOPERM") || detail.lowercased().contains("permission") {
            return RedisFailure(RedisEdits.denied(detail, key: key))
        }
        if detail.hasPrefix("MOVED") || detail.hasPrefix("ASK") {
            return RedisFailure("\(key) belongs to another Redis Cluster node (\(detail)). Connect to that node to edit it. Nothing was written.")
        }
        return RedisFailure("Redis refused \(command.isEmpty ? "the batch" : command): \(detail). Nothing was written.")
    }

    fileprivate static func failed(_ reply: RedisReply) -> String? {
        if case .failure(let detail) = reply { return detail }
        return nil
    }

    /// Applies the batch atomically: WATCH every key, compare each key's TYPE and DUMP digest with the state each change
    /// was staged against, then MULTI, the commands, EXEC. Throws RedisFailure saying what was and wasn't written;
    /// RedisPartialApply when Redis ran the transaction but a command in it failed.
    func applyEdits(_ changes: [RedisChange]) async throws {
        if changes.isEmpty { return }
        try await withConnection { wire in try await Self.apply(wire, changes) }
    }

    fileprivate static func apply(_ wire: RedisWire, _ changes: [RedisChange]) async throws {
        var keys: [Data] = []
        for change in changes { for key in change.keys where !keys.contains(key) { keys.append(key) } }
        if try await clusterMode(wire), Set(keys.map { RedisCluster.keySlot($0) }).count > 1 {
            let rule = RedisEdits.slotRule.replacingOccurrences(of: " Apply or discard the staged changes first.", with: "")
            throw RedisFailure(rule + " Nothing was written.")
        }
        let unwatch = words("UNWATCH")
        let watched = try await call(wire, words("WATCH") + keys)
        if let detail = failed(watched) { throw failure(detail, key: display(keys[0])) }
        var reads: [[Data]] = []
        for key in keys {
            reads.append([Data("TYPE".utf8), key])
            reads.append([Data("DUMP".utf8), key])
        }
        let replies = try await wire.pipeline(reads)
        var states: [Data: RedisKeyState] = [:]
        for (index, key) in keys.enumerated() {
            if let detail = failed(replies[index * 2]) ?? failed(replies[index * 2 + 1]) {
                _ = try await call(wire, unwatch)
                throw failure(detail, key: display(key))
            }
            states[key] = state(type: replies[index * 2], dump: replies[index * 2 + 1])
        }
        func compare(_ key: Data, _ staged: RedisKeyState) -> String? {
            let now = states[key] ?? .missing
            if now == staged { return nil }
            func describe(_ state: RedisKeyState) -> String { state.exists ? "a \(RedisEdits.typeLabel(state.type))" : "missing" }
            let how = now.type != staged.type ? "it was \(describe(staged)) when staged and is \(describe(now)) now" : "its value is different from when it was staged"
            return "\(display(key)) changed after the change was staged: \(how). Nothing was written; the staged changes are kept. Refresh the key, then discard and stage the change again."
        }
        for change in changes {
            var conflict = compare(change.key, change.original)
            if conflict == nil, let destination = change.destination { conflict = compare(change.part, destination) }
            if let conflict {
                _ = try await call(wire, unwatch)
                throw RedisFailure(conflict)
            }
        }
        var commands: [[Data]] = []
        for change in changes { commands += try RedisEdits.commands(change) }
        let queued = try await wire.pipeline([words("MULTI")] + commands)
        if let detail = failed(queued[0]) { throw failure(detail, key: display(keys[0])) }
        for index in 1..<queued.count {
            guard let refused = failed(queued[index]) else { continue }
            _ = try await call(wire, words("DISCARD"))
            let command = commands[index - 1]
            throw failure(refused, key: display(command[1]), command: RedisEdits.show(command))
        }
        let exec = try await call(wire, words("EXEC"))
        if case .missing = exec {
            throw RedisFailure("A key in the batch changed while the batch was being applied, so Redis wrote nothing (EXEC returned nil). Refresh the keys and stage the changes again.")
        }
        if let aborted = failed(exec) { throw failure(aborted, key: display(keys[0])) }
        var results: [RedisReply] = []
        if case .array(let items) = exec { results = items }
        var written: [UUID] = []
        var failures: [String] = []
        var at = 0
        for change in changes {
            var ok = true
            for command in try RedisEdits.commands(change) {
                let result = at < results.count ? results[at] : .missing
                at += 1
                // JSON.SET answers nil when it didn't set the path.
                var nilJson = false
                if case .missing = result, command[0] == Data("JSON.SET".utf8) { nilJson = true }
                let error = failed(result)
                if error == nil && !nilJson { continue }
                ok = false
                failures.append("\(RedisEdits.show(command)): \(error ?? "the path wasn't set")")
            }
            if ok { written.append(change.id) }
        }
        if !failures.isEmpty {
            let message = "Redis ran the batch, but \(RedisEdits.grouped(failures.count)) of its commands failed, and Redis doesn't undo the others of a transaction: " +
                "\(failures.joined(separator: "; ")). \(RedisEdits.grouped(written.count)) of \(RedisEdits.grouped(changes.count)) changes were written and leave the batch; the rest stay staged. Refresh the keys before applying again."
            throw RedisPartialApply(errorDescription: message, written: written)
        }
    }
}
