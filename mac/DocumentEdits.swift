import Foundation

/// Reviewed document edits for the document engines (README, MongoDB and ArangoDB): the engine-neutral part. A
/// workspace's engine says whether a collection may be edited and why not, re-reads a document when a change is
/// staged, checks an edited document, states the exact operation each change runs, and applies a batch (in one
/// transaction where the server can). Both engines edit documents as JSON text (MongoDB as relaxed Extended JSON), so
/// the field diff the review shows is computed here, the same way for both. The views are DocumentEditReview.swift;
/// nothing here needs SwiftUI, so the Foundation harnesses compile it as it ships.
enum DocumentEdits {
    struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ message: String) { errorDescription = message }
    }

    /// A batch that did not apply (whole or in part). `written` is how many changes, from the start of the batch, are
    /// in the database (0 when the batch was atomic); the rest stay staged.
    struct ApplyFailure: LocalizedError {
        let errorDescription: String?
        let written: Int
        init(_ message: String, written: Int = 0) {
            errorDescription = message
            self.written = written
        }
    }

    enum Kind: String, Sendable { case insert = "Insert", edit = "Edit", delete = "Delete" }

    /// What document edits may do in one collection: `readOnlyReason` is empty when it is editable. `collections` are
    /// the database's collections when they were read, so an edge's _from and _to can be checked against them.
    struct Collection: Sendable, Equatable {
        let name: String
        let readOnlyReason: String
        var edge = false
        var collections: [String] = []
        var editable: Bool { readOnlyReason.isEmpty }
    }

    /// One staged change. `original` and `edited` are what the engine compares and writes, exactly (MongoDB: canonical
    /// Extended JSON; ArangoDB: JSON); `originalShown` and `editedShown` are the same documents as they are edited and
    /// diffed (MongoDB: relaxed Extended JSON). `key` finds the document again (MongoDB: {"_id": …} as canonical
    /// Extended JSON; ArangoDB: its _key); `label` names it.
    struct Change: Identifiable, Sendable {
        let id = UUID()
        var kind: Kind
        let collection: Collection
        let key: String?
        let label: String
        let original: String?
        let originalShown: String?
        var edited: String? = nil
        var editedShown: String? = nil
        var revision: String? = nil

        /// The document this change touches, by collection and key, so a document is staged at most once.
        var identity: String? {
            guard kind != .insert, let key else { return nil }
            return collection.name + "\u{1}" + key
        }

        var title: String { "\(kind.rawValue) · \(collection.name)" + (label.isEmpty ? "" : " · \(label)") }
        func caption(_ number: Int) -> String { "\(number). \(title)" }

        /// The field-level diff: every path added, removed or changed (an insert adds every field, a delete removes them).
        func diff() -> [DiffLine] {
            (try? DocumentEdits.compare(kind == .insert ? nil : originalShown, kind == .delete ? nil : editedShown)) ?? []
        }

        func reviewDiff(_ engine: String) -> String {
            if kind == .delete { return "\(engine) will delete the document shown below." }
            let lines = diff()
            return lines.isEmpty ? "No field changes." : lines.map(\.text).joined(separator: "\n")
        }
    }

    /// The staged batch of one workspace: at most 1,000 changes, each document at most once.
    struct Batch: Sendable {
        static let limit = 1000
        private(set) var changes: [Change] = []
        var count: Int { changes.count }
        var isEmpty: Bool { changes.isEmpty }

        func alreadyStaged(_ identity: String?) -> Bool {
            guard let identity else { return false }
            return changes.contains { $0.identity == identity }
        }

        /// Adds the change, or says why it can't be staged.
        mutating func add(_ change: Change) -> String? {
            if changes.count >= Self.limit { return "A batch holds at most 1,000 changes. Review and apply or discard the staged changes first." }
            if alreadyStaged(change.identity) { return "This document already has a pending edit or deletion. Apply or discard that batch first." }
            changes.append(change)
            return nil
        }

        mutating func remove(_ id: UUID) { changes.removeAll { $0.id == id } }
        mutating func clear() { changes = [] }

        /// Drops the changes a batch that stopped part way wrote, keeping the rest staged.
        mutating func applied(_ written: [Change]) {
            let ids = Set(written.map(\.id))
            changes.removeAll { ids.contains($0.id) }
        }

        /// "3 pending changes · 1 insert · 1 edit · 1 delete · nothing has been written yet", naming only the kinds staged.
        var summary: String {
            guard !changes.isEmpty else { return "No pending changes" }
            func count(_ kind: Kind, _ noun: String) -> String {
                let n = changes.filter { $0.kind == kind }.count
                return n == 0 ? "" : " · \(DocumentEdits.grouped(n)) \(noun)\(n == 1 ? "" : "s")"
            }
            return "\(DocumentEdits.grouped(changes.count)) pending change\(changes.count == 1 ? "" : "s")" + count(.insert, "insert") +
                count(.edit, "edit") + count(.delete, "delete") + " · nothing has been written yet"
        }
    }

    /// A workspace's document edit state: the "Enable document edits" toggle, the batch, and the collection inspected
    /// for the open view. It survives view rebuilds in the workspace state.
    struct Session: Sendable {
        var enabled = false
        var batch = Batch()
        var collection: Collection?
    }

    /// 1,000 with a comma, as the Windows edition's counts read.
    static func grouped(_ number: Int) -> String {
        let digits = String(number.magnitude)
        var out = ""
        for (offset, digit) in digits.enumerated() {
            if offset > 0 && (digits.count - offset) % 3 == 0 { out += "," }
            out.append(digit)
        }
        return (number < 0 ? "-" : "") + out
    }

    static func applyTitle(_ count: Int) -> String { count == 1 ? "Apply 1 change" : "Apply \(grouped(count)) changes" }
    static func committed(_ count: Int) -> String { count == 1 ? "Committed 1 change" : "Committed \(grouped(count)) changes" }

    /// "Change 3 (Edit · items · Saddle)".
    static func name(_ change: Change, _ index: Int) -> String { "Change \(index + 1) (\(change.title))" }

    /// What a batch that stopped at change `index` (counting from 0) wrote and didn't, when it applies one by one.
    static func written(_ index: Int, of count: Int) -> String {
        let done = index == 0 ? "Nothing was written" : index == 1 ? "Change 1 was written" : "Changes 1–\(index) were written"
        return done + (index == count - 1 ? "; change \(index + 1) was not." : "; changes \(index + 1)–\(count) were not.")
    }

    // MARK: JSON that keeps its member order and number text

    /// A JSON value as written: members in order, numbers as their text, so a field the user left alone reads back the
    /// same and the diff shows values as the engine wrote them.
    indirect enum JSON: Sendable, Equatable {
        case object([Member])
        case array([JSON])
        case string(String)
        case number(String)
        case bool(Bool)
        case null

        struct Member: Sendable, Equatable {
            let name: String
            var value: JSON
        }

        var members: [Member]? { if case .object(let members) = self { return members } else { return nil } }

        func member(_ name: String) -> JSON? { members?.first { $0.name == name }?.value }

        var stringValue: String? { if case .string(let text) = self { return text } else { return nil } }

        /// An Extended JSON wrapper such as {"$oid": …} or {"$date": …}: the diff compares it as one value.
        var isWrapper: Bool {
            guard let members, !members.isEmpty else { return false }
            return members.allSatisfy { $0.name.hasPrefix("$") }
        }

        static func quote(_ text: String) -> String {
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
                    if scalar.value < 0x20 { out += String(format: "\\u%04X", scalar.value) } else { out.unicodeScalars.append(scalar) }
                }
            }
            return out + "\""
        }

        /// Compact text, as the diff shows values: {"a":1,"b":[true,null]}.
        var compact: String {
            switch self {
            case .object(let members): return "{" + members.map { Self.quote($0.name) + ":" + $0.value.compact }.joined(separator: ",") + "}"
            case .array(let items): return "[" + items.map(\.compact).joined(separator: ",") + "]"
            case .string(let text): return Self.quote(text)
            case .number(let text): return text
            case .bool(let value): return value ? "true" : "false"
            case .null: return "null"
            }
        }

        /// Text indented two spaces, as the editor shows documents.
        func indented(_ depth: Int = 0) -> String {
            let inner = String(repeating: "  ", count: depth + 1), outer = String(repeating: "  ", count: depth)
            switch self {
            case .object(let members):
                if members.isEmpty { return "{}" }
                return "{\n" + members.map { inner + Self.quote($0.name) + ": " + $0.value.indented(depth + 1) }.joined(separator: ",\n") + "\n" + outer + "}"
            case .array(let items):
                if items.isEmpty { return "[]" }
                return "[\n" + items.map { inner + $0.indented(depth + 1) }.joined(separator: ",\n") + "\n" + outer + "]"
            default: return compact
            }
        }

        static func parse(_ text: String) throws -> JSON {
            var parser = Parser(bytes: Array(text.utf8))
            parser.space()
            let value = try parser.value(depth: 0)
            parser.space()
            guard parser.index == parser.bytes.count else { throw parser.failure("Unexpected text after the JSON value") }
            return value
        }

        private struct Parser {
            let bytes: [UInt8]
            var index = 0

            func failure(_ what: String) -> Failure { Failure("\(what) at byte \(index + 1).") }

            mutating func space() {
                while index < bytes.count, [0x20, 0x09, 0x0A, 0x0D].contains(bytes[index]) { index += 1 }
            }

            mutating func expect(_ word: String) throws {
                let expected = Array(word.utf8)
                guard index + expected.count <= bytes.count, Array(bytes[index..<index + expected.count]) == expected else {
                    throw failure("Expected \(word)")
                }
                index += expected.count
            }

            mutating func value(depth: Int) throws -> JSON {
                guard depth < 200 else { throw failure("The JSON is nested too deeply") }
                guard index < bytes.count else { throw failure("The JSON ends too early") }
                switch bytes[index] {
                case UInt8(ascii: "{"):
                    index += 1
                    var members: [Member] = []
                    space()
                    if index < bytes.count, bytes[index] == UInt8(ascii: "}") { index += 1; return .object(members) }
                    while true {
                        space()
                        guard index < bytes.count, bytes[index] == UInt8(ascii: "\"") else { throw failure("Expected a quoted member name") }
                        let name = try string()
                        space()
                        try expect(":")
                        space()
                        if members.contains(where: { $0.name == name }) { throw failure("The member \(name) appears twice") }
                        members.append(Member(name: name, value: try value(depth: depth + 1)))
                        space()
                        guard index < bytes.count else { throw failure("The JSON ends too early") }
                        if bytes[index] == UInt8(ascii: ",") { index += 1; continue }
                        try expect("}")
                        return .object(members)
                    }
                case UInt8(ascii: "["):
                    index += 1
                    var items: [JSON] = []
                    space()
                    if index < bytes.count, bytes[index] == UInt8(ascii: "]") { index += 1; return .array(items) }
                    while true {
                        space()
                        items.append(try value(depth: depth + 1))
                        space()
                        guard index < bytes.count else { throw failure("The JSON ends too early") }
                        if bytes[index] == UInt8(ascii: ",") { index += 1; continue }
                        try expect("]")
                        return .array(items)
                    }
                case UInt8(ascii: "\""): return .string(try string())
                case UInt8(ascii: "t"): try expect("true"); return .bool(true)
                case UInt8(ascii: "f"): try expect("false"); return .bool(false)
                case UInt8(ascii: "n"): try expect("null"); return .null
                default: return .number(try number())
                }
            }

            mutating func number() throws -> String {
                let start = index
                func digits() -> Int {
                    let from = index
                    while index < bytes.count, (48...57).contains(bytes[index]) { index += 1 }
                    return index - from
                }
                if index < bytes.count, bytes[index] == UInt8(ascii: "-") { index += 1 }
                let whole = index
                guard digits() > 0 else { throw failure("Expected a JSON value") }
                if bytes[whole] == UInt8(ascii: "0"), index - whole > 1 { throw failure("A number can't start with 0") }
                if index < bytes.count, bytes[index] == UInt8(ascii: ".") {
                    index += 1
                    guard digits() > 0 else { throw failure("Expected digits after the decimal point") }
                }
                if index < bytes.count, bytes[index] == UInt8(ascii: "e") || bytes[index] == UInt8(ascii: "E") {
                    index += 1
                    if index < bytes.count, bytes[index] == UInt8(ascii: "+") || bytes[index] == UInt8(ascii: "-") { index += 1 }
                    guard digits() > 0 else { throw failure("Expected an exponent") }
                }
                return String(decoding: bytes[start..<index], as: UTF8.self)
            }

            mutating func hex4() throws -> UInt32 {
                guard index + 4 <= bytes.count, let value = UInt32(String(decoding: bytes[index..<index + 4], as: UTF8.self), radix: 16)
                else { throw failure("Expected four hexadecimal digits") }
                index += 4
                return value
            }

            mutating func string() throws -> String {
                index += 1
                var scalars = String.UnicodeScalarView()
                var run: [UInt8] = []
                func flush() {
                    if !run.isEmpty { scalars.append(contentsOf: String(decoding: run, as: UTF8.self).unicodeScalars); run = [] }
                }
                while true {
                    guard index < bytes.count else { throw failure("A string isn't closed") }
                    let byte = bytes[index]
                    index += 1
                    if byte == UInt8(ascii: "\"") { break }
                    if byte < 0x20 { throw failure("A string holds a control character") }
                    guard byte == UInt8(ascii: "\\") else { run.append(byte); continue }
                    flush()
                    guard index < bytes.count else { throw failure("A string isn't closed") }
                    let escape = bytes[index]
                    index += 1
                    switch escape {
                    case UInt8(ascii: "\""): scalars.append("\"")
                    case UInt8(ascii: "\\"): scalars.append("\\")
                    case UInt8(ascii: "/"): scalars.append("/")
                    case UInt8(ascii: "b"): scalars.append("\u{8}")
                    case UInt8(ascii: "f"): scalars.append("\u{C}")
                    case UInt8(ascii: "n"): scalars.append("\n")
                    case UInt8(ascii: "r"): scalars.append("\r")
                    case UInt8(ascii: "t"): scalars.append("\t")
                    case UInt8(ascii: "u"):
                        var code = try hex4()
                        if (0xD800...0xDBFF).contains(code), index + 1 < bytes.count, bytes[index] == UInt8(ascii: "\\"), bytes[index + 1] == UInt8(ascii: "u") {
                            index += 2
                            let low = try hex4()
                            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00)
                        }
                        scalars.append(Unicode.Scalar(code) ?? "\u{FFFD}")
                    default: throw failure("Unknown escape in a string")
                    }
                }
                flush()
                return String(scalars)
            }
        }
    }

    // MARK: The field diff and the field-by-field editor

    enum DiffKind: Sendable { case added, removed, changed }

    /// One path of a document that a change adds, removes or changes, with the values as compact JSON text.
    struct DiffLine: Sendable, Equatable {
        let path: String
        let kind: DiffKind
        let before: String?
        let after: String?

        var text: String {
            switch kind {
            case .added: return "+ \(path): \(after ?? "")"
            case .removed: return "− \(path): \(before ?? "")"
            case .changed: return "~ \(path): \(before ?? "") → \(after ?? "")"
            }
        }
    }

    static func compare(_ before: String?, _ after: String?) throws -> [DiffLine] {
        let old = try before.map(JSON.parse)
        let now = try after.map(JSON.parse)
        var lines: [DiffLine] = []
        if let members = old?.members, now == nil {
            lines = members.map { DiffLine(path: $0.name, kind: .removed, before: $0.value.compact, after: nil) }
        } else if old == nil, let members = now?.members {
            lines = members.map { DiffLine(path: $0.name, kind: .added, before: nil, after: $0.value.compact) }
        } else {
            walk("", old ?? .null, now ?? .null, &lines)
        }
        return lines
    }

    private static func join(_ path: String, _ member: String) -> String { path.isEmpty ? member : path + "." + member }

    private static func walk(_ path: String, _ old: JSON, _ now: JSON, _ lines: inout [DiffLine]) {
        if let a = old.members, let b = now.members, !old.isWrapper, !now.isWrapper {
            for member in a {
                if let next = b.first(where: { $0.name == member.name }) { walk(join(path, member.name), member.value, next.value, &lines) }
                else { lines.append(DiffLine(path: join(path, member.name), kind: .removed, before: member.value.compact, after: nil)) }
            }
            for member in b where !a.contains(where: { $0.name == member.name }) {
                lines.append(DiffLine(path: join(path, member.name), kind: .added, before: nil, after: member.value.compact))
            }
            return
        }
        if case .array(let x) = old, case .array(let y) = now {
            for index in 0..<max(x.count, y.count) {
                let item = "\(path)[\(index)]"
                if index >= y.count { lines.append(DiffLine(path: item, kind: .removed, before: x[index].compact, after: nil)) }
                else if index >= x.count { lines.append(DiffLine(path: item, kind: .added, before: nil, after: y[index].compact)) }
                else { walk(item, x[index], y[index], &lines) }
            }
            return
        }
        let before = old.compact, after = now.compact
        if before != after { lines.append(DiffLine(path: path.isEmpty ? "(document)" : path, kind: .changed, before: before, after: after)) }
    }

    /// A document's top-level fields with each value's JSON text, for the field-by-field editor.
    static func fields(_ document: String) throws -> [(name: String, value: String)] {
        guard let members = try JSON.parse(document).members else { throw Failure("A document must be a JSON object.") }
        return members.map { ($0.name, $0.value.indented()) }
    }

    /// A document from its fields; each value must be JSON (a string in quotes).
    static func compose(_ fields: [(name: String, value: String)]) throws -> String {
        var members: [JSON.Member] = []
        for field in fields {
            guard !field.name.isEmpty else { throw Failure("Every field needs a name.") }
            guard !members.contains(where: { $0.name == field.name }) else { throw Failure("The field \(field.name) appears twice.") }
            guard let value = try? JSON.parse(field.value) else {
                throw Failure("The value of \(field.name) isn't valid JSON. Put text in double quotes, like \"brown\".")
            }
            members.append(JSON.Member(name: field.name, value: value))
        }
        return JSON.object(members).indented()
    }

    /// JSON text indented two spaces, as the editor shows documents.
    static func indented(_ json: String) -> String { (try? JSON.parse(json).indented()) ?? json }
}

/// What a workspace's engine does for document edits. Errors come back as messages the views show as they are.
protocol DocumentEditor: Sendable {
    /// "MongoDB" or "ArangoDB".
    var engineName: String { get }
    /// host:port/database.
    var editTarget: String { get }
    func inspectDocumentEdits(_ collection: String) async throws -> DocumentEdits.Collection
    /// The document with this key as it is now, or an error when it is gone.
    func snapshotDocument(_ collection: DocumentEdits.Collection, kind: DocumentEdits.Kind, key: String) async throws -> DocumentEdits.Change
    /// The text a new document starts from in the editor.
    func newDocument(_ collection: DocumentEdits.Collection) -> String
    /// Checks the document the user wrote and returns the change to stage (for an edit, `original` with the edited
    /// document), or throws saying why it can't be staged.
    func checkDocument(_ collection: DocumentEdits.Collection, original: DocumentEdits.Change?, text: String) throws -> DocumentEdits.Change
    /// The operations a change runs, exactly as apply runs them.
    func plan(_ change: DocumentEdits.Change) -> [String]
    /// nil when a batch applies atomically; otherwise why it can't, for the review to say up front.
    func nonAtomicReason() async throws -> String?
    /// Applies the batch, atomically where the server can; on a conflict or error throws DocumentEdits.ApplyFailure
    /// saying exactly what was and wasn't written.
    func applyDocumentChanges(_ changes: [DocumentEdits.Change]) async throws
}
