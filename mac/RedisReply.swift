import Foundation

/// A Redis reply as plain data, so the Redis views read SLOWLOG, XINFO, CLUSTER SHARDS, COMMAND DOCS and the like the
/// same way whichever client fetched them. text holds strings, numbers and status replies; items holds arrays; error
/// marks an error reply; neither set is a nil reply.
struct RedisNode: Sendable, Equatable {
    var text: String?
    var items: [RedisNode]?
    var error = false

    static let nilReply = RedisNode(text: nil, items: nil)
    static func of(_ text: String) -> RedisNode { RedisNode(text: text, items: nil) }
    static func of(_ number: Int64) -> RedisNode { RedisNode(text: String(number), items: nil) }
    static func list(_ items: [RedisNode]) -> RedisNode { RedisNode(text: nil, items: items) }
    static func failure(_ detail: String) -> RedisNode { RedisNode(text: detail, items: nil, error: true) }

    var isNil: Bool { text == nil && items == nil }
    var all: [RedisNode] { items ?? [] }
    var value: String { error ? "" : text ?? "" }
    var number: Int64 { Int64(text ?? "") ?? 0 }
    var maybeNumber: Int64? { error ? nil : Int64(text ?? "") }
    var real: Double { Double(text ?? "") ?? .nan }

    /// The value after a name in a flat name, value reply (XINFO, CLUSTER SHARDS, COMMAND DOCS), or nil.
    func get(_ name: String) -> RedisNode {
        let items = all
        var i = 0
        while i + 1 < items.count {
            if let key = items[i].text, key.caseInsensitiveCompare(name) == .orderedSame { return items[i + 1] }
            i += 2
        }
        return .nilReply
    }

    var denied: Bool {
        guard error, let detail = text else { return false }
        return detail.hasPrefix("NOPERM") || detail.lowercased().contains("permission")
    }

    var unknown: Bool { error && (text ?? "").lowercased().hasPrefix("err unknown") }

    /// The reply as one line: strings as they are, arrays as their parts in brackets.
    var flat: String {
        if let items { return "[" + items.map(\.flat).joined(separator: ", ") + "]" }
        return text ?? "(nil)"
    }
}
