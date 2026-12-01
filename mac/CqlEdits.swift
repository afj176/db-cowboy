import Foundation

/// Reviewed row edits for Cassandra and ScyllaDB (README, Cassandra and ScyllaDB row edits): the part that needs no
/// server, as the Windows edition's CqlEdits.cs. Values travel as exact CQL literals. The workspace reads them with
/// toJson(), which the server writes the same way for every edition, and `fromJson` turns that into a literal; what
/// someone types is read against the column's type by `normalize` and written back out in one canonical form, so
/// nothing typed reaches a statement except a value of that type. Text columns are edited as plain text, every other
/// column as a CQL literal. Each change runs as one lightweight transaction (`statement`).
enum CqlEdits {
    /// A value that doesn't fit its type, said in words for the row editor.
    struct Problem: LocalizedError {
        let errorDescription: String?
        init(_ message: String) { errorDescription = message }
        var message: String { errorDescription ?? "" }
    }

    static let natives: Set<String> = ["ascii", "bigint", "blob", "boolean", "counter", "date", "decimal", "double", "duration", "float", "inet", "int",
                                       "smallint", "text", "time", "timestamp", "timeuuid", "tinyint", "uuid", "varchar", "varint"]

    /// A column type as system_schema names it: a native type, a collection, a tuple, a vector or a user-defined type.
    struct CqlType: Sendable, Equatable {
        let name: String
        let arguments: [CqlType]
        var size = 0

        var isText: Bool { name == "text" || name == "varchar" || name == "ascii" }
        var isNative: Bool { CqlEdits.natives.contains(name) }
        var isUserType: Bool { !isNative && !["list", "set", "map", "tuple", "vector"].contains(name) }
        var text: String {
            if name == "vector" { return "vector<\(arguments[0].text), \(size)>" }
            if !arguments.isEmpty { return name + "<" + arguments.map(\.text).joined(separator: ", ") + ">" }
            return isUserType ? CqlEdits.identifier(name) : name
        }
    }

    struct Field: Sendable, Equatable {
        let name: String
        let type: CqlType
    }

    /// The keyspace's user-defined types by name, each with its fields in order.
    typealias UserTypes = [String: [Field]]

    /// One column of a table as edits see it. kind is system_schema's: partition_key, clustering, static or regular.
    struct Column: Sendable, Equatable {
        let name: String
        let kind: String
        let typeName: String
        let type: CqlType
        var isKey: Bool { kind == "partition_key" || kind == "clustering" }
    }

    /// A table's columns in the order SELECT * returns them (partition key, clustering, then the rest by name).
    struct Shape: Sendable {
        let table: String
        let columns: [Column]
        let types: UserTypes

        var partition: [Column] { columns.filter { $0.kind == "partition_key" } }
        var primaryKey: [Column] { columns.filter(\.isKey) }
        func find(_ name: String) -> Column? { columns.first { $0.name == name } }

        static func ordered(_ raw: [(name: String, kind: String, position: Int, type: String)]) throws -> [Column] {
            let partition = raw.filter { $0.kind == "partition_key" }.sorted { $0.position < $1.position }
            let clustering = raw.filter { $0.kind == "clustering" }.sorted { $0.position < $1.position }
            let rest = raw.filter { $0.kind != "partition_key" && $0.kind != "clustering" }
                .sorted { Array($0.name.utf8).lexicographicallyPrecedes(Array($1.name.utf8)) }
            return try (partition + clustering + rest).map { Column(name: $0.name, kind: $0.kind, typeName: $0.type, type: try CqlEdits.parseType($0.type)) }
        }
    }

    static func matches(_ pattern: String, _ text: String, caseless: Bool = false) -> Bool {
        guard let expression = try? NSRegularExpression(pattern: pattern, options: caseless ? [.caseInsensitive] : []) else { return false }
        let range = NSRange(text.startIndex..<text.endIndex, in: text)
        return expression.firstMatch(in: text, options: [], range: range) != nil
    }

    static func quote(_ text: String) -> String { "'" + text.replacingOccurrences(of: "'", with: "''") + "'" }

    static func identifier(_ name: String) -> String { "\"" + name.replacingOccurrences(of: "\"", with: "\"\"") + "\"" }

    /// A user-defined type's field name as a literal writes it: bare when it is a plain lowercase name, quoted otherwise.
    static func fieldName(_ name: String) -> String { matches("^[a-z][a-z0-9_]*$", name) ? name : identifier(name) }

    /// "an int", "a double".
    static func article(_ type: String) -> String { (type.first.map { "aeio".contains($0) } == true ? "an " : "a ") + type }

    /// 1234567 as "1,234,567", as the Windows edition's N0.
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

    // MARK: Types

    /// Reads a type as system_schema writes it, like frozen<map<text, frozen<address>>>; frozen is dropped.
    static func parseType(_ text: String) throws -> CqlType {
        let characters = Array(text)
        var at = 0
        let type = try typeAt(characters, &at, text)
        skipSpace(characters, &at)
        guard at == characters.count else { throw Problem("The column type \(text) couldn't be read.") }
        return type
    }

    private static func skipSpace(_ text: [Character], _ at: inout Int) {
        while at < text.count && text[at].isWhitespace { at += 1 }
    }

    private static func typeAt(_ text: [Character], _ at: inout Int, _ source: String) throws -> CqlType {
        let bad = Problem("The column type \(source) couldn't be read.")
        skipSpace(text, &at)
        var name = ""
        if at < text.count && text[at] == "\"" {
            at += 1
            while true {
                guard at < text.count else { throw bad }
                if text[at] == "\"" {
                    if at + 1 < text.count && text[at + 1] == "\"" { name.append("\""); at += 2; continue }
                    at += 1
                    break
                }
                name.append(text[at])
                at += 1
            }
        } else {
            let start = at
            while at < text.count && (text[at].isLetter || text[at].isNumber || text[at] == "_" || text[at] == ".") { at += 1 }
            guard at > start else { throw bad }
            name = String(text[start..<at])
            let lower = name.lowercased()
            if natives.contains(lower) || ["list", "set", "map", "tuple", "vector", "frozen"].contains(lower) { name = lower }
        }
        skipSpace(text, &at)
        guard at < text.count && text[at] == "<" else { return CqlType(name: name, arguments: []) }
        at += 1
        var arguments: [CqlType] = []
        var size = 0
        while true {
            skipSpace(text, &at)
            if name == "vector" && arguments.count == 1 {
                let start = at
                while at < text.count && text[at].isASCII && text[at].isNumber { at += 1 }
                guard at > start, let number = Int(String(text[start..<at])), number > 0 else { throw bad }
                size = number
            } else {
                arguments.append(try typeAt(text, &at, source))
            }
            skipSpace(text, &at)
            if at < text.count && text[at] == "," { at += 1; continue }
            if at < text.count && text[at] == ">" { at += 1; break }
            throw bad
        }
        if name == "frozen" {
            guard arguments.count == 1 else { throw bad }
            return arguments[0]
        }
        let expected: Int
        switch name {
        case "list", "set", "vector": expected = 1
        case "map": expected = 2
        case "tuple": expected = -1
        default: expected = 0
        }
        guard expected != 0, expected < 0 || arguments.count == expected, !arguments.isEmpty else { throw bad }
        return CqlType(name: name, arguments: arguments, size: size)
    }

    /// Why a column's type can't be edited here, or empty.
    static func unsupported(_ type: CqlType, _ types: UserTypes) -> String {
        if type.name == "counter" { return "counter" }
        if type.isUserType {
            guard let fields = types[type.name] else { return "the type \(type.name), which this keyspace doesn't define" }
            for field in fields {
                let inner = unsupported(field.type, types)
                if !inner.isEmpty { return inner }
            }
        }
        for argument in type.arguments {
            let inner = unsupported(argument, types)
            if !inner.isEmpty { return inner }
        }
        return ""
    }

    // MARK: Literals

    /// An example literal for a type, for the message when a typed value doesn't fit.
    static func example(_ type: CqlType, _ types: UserTypes) -> String {
        let n = type.name
        if type.isText { return "'text'" }
        switch n {
        case "tinyint", "smallint", "int", "bigint", "varint", "counter": return "42"
        case "float", "double": return "2.5"
        case "decimal": return "19.99"
        case "boolean": return "true"
        case "uuid": return "5b6962dd-3f90-4c93-8f61-eabfb4a03e57"
        case "timeuuid": return "50554d6e-29bb-11e5-b345-feff819cdc9f"
        case "blob": return "0xcafe"
        case "timestamp": return "'2024-03-01 10:15:30.000+0000'"
        case "date": return "'2024-03-01'"
        case "time": return "'08:30:00'"
        case "inet": return "'10.0.0.1'"
        case "duration": return "1h30m"
        case "list", "vector": return "[" + example(type.arguments[0], types) + "]"
        case "set": return "{" + example(type.arguments[0], types) + "}"
        case "map": return "{" + example(type.arguments[0], types) + ": " + example(type.arguments[1], types) + "}"
        case "tuple": return "(" + type.arguments.map { example($0, types) }.joined(separator: ", ") + ")"
        default:
            guard let first = types[n]?.first else { return "{field: value}" }
            return "{" + fieldName(first.name) + ": " + example(first.type, types) + "}"
        }
    }

    private static let integerPattern = "^-?[0-9]+$"
    private static let decimalPattern = #"^-?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][-+]?[0-9]+)?$"#

    private static func textLiteral(_ text: String, _ type: CqlType) throws -> String {
        if type.name == "ascii" && text.unicodeScalars.contains(where: { $0.value > 127 }) {
            throw Problem("an ascii column takes only ASCII characters")
        }
        return quote(text)
    }

    private static func isAddress(_ text: String) -> Bool {
        guard matches("^[0-9a-fA-F:.]+$", text) else { return false }
        if text.contains(":") {
            // IPv6: hex groups with at most one ::, optionally ending in an IPv4 address.
            var address = in6_addr()
            return inet_pton(AF_INET6, text, &address) == 1
        }
        var address = in_addr()
        return inet_pton(AF_INET, text, &address) == 1
    }

    /// A scalar's text as its canonical literal; quoted says it came from inside quotes.
    static func scalar(_ type: CqlType, _ text: String, quoted: Bool) throws -> String {
        let n = type.name
        if type.isText {
            guard quoted else { throw Problem("text goes in single quotes, like 'text'") }
            return try textLiteral(text, type)
        }
        switch n {
        case "timestamp":
            if !quoted {
                guard matches(integerPattern, text) else { throw Problem("a timestamp goes in quotes, like '2024-03-01 10:15:30.000+0000'") }
                return text
            }
            let pattern = #"^[0-9]{4}-[0-9]{2}-[0-9]{2}([ T][0-9]{2}:[0-9]{2}(:[0-9]{2}(\.[0-9]{1,9})?)?)? ?(Z|[+-][0-9]{2}:?[0-9]{2})?$"#
            guard matches(pattern, text) else { throw Problem("a timestamp reads like 2024-03-01 10:15:30.000+0000") }
            if text.hasSuffix("Z") {
                var body = String(text.dropLast())
                while body.hasSuffix(" ") { body.removeLast() }
                return quote(body + "+0000")
            }
            return quote(text)
        case "date":
            guard quoted, matches("^[0-9]{4}-[0-9]{2}-[0-9]{2}$", text) else { throw Problem("a date reads like '2024-03-01'") }
            return quote(text)
        case "time":
            if !quoted {
                guard matches("^[0-9]+$", text) else { throw Problem("a time reads like '08:30:00' or '08:30:00.250'") }
                return text
            }
            guard matches(#"^[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,9})?$"#, text) else { throw Problem("a time reads like '08:30:00' or '08:30:00.250'") }
            return quote(text)
        case "inet":
            guard quoted, isAddress(text) else { throw Problem("an inet is an IP address like '10.0.0.1' or '::1'") }
            return quote(text)
        default:
            break
        }
        if quoted { throw Problem(article(type.text) + " isn't quoted, like " + example(type, [:])) }
        switch n {
        case "tinyint", "smallint", "int", "bigint":
            let low: Int64 = n == "tinyint" ? Int64(Int8.min) : n == "smallint" ? Int64(Int16.min) : n == "int" ? Int64(Int32.min) : Int64.min
            let high: Int64 = n == "tinyint" ? Int64(Int8.max) : n == "smallint" ? Int64(Int16.max) : n == "int" ? Int64(Int32.max) : Int64.max
            guard matches(integerPattern, text), let number = Int64(text), number >= low, number <= high else {
                throw Problem(article(n) + " is a whole number from " + grouped(low) + " to " + grouped(high))
            }
            return text
        case "varint":
            guard matches(integerPattern, text) else { throw Problem("a varint is a whole number") }
            return text
        case "decimal":
            guard matches(decimalPattern, text) else { throw Problem("a decimal is a number like 19.99") }
            return text
        case "float", "double":
            guard matches(decimalPattern, text) || ["NaN", "Infinity", "-Infinity"].contains(text) else {
                throw Problem(article(n) + " is a number like 2.5, NaN or Infinity")
            }
            return text
        case "boolean":
            if text.lowercased() == "true" { return "true" }
            if text.lowercased() == "false" { return "false" }
            throw Problem("a boolean is true or false")
        case "uuid", "timeuuid":
            guard matches("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$", text) else {
                throw Problem(article(n) + " reads like " + example(type, [:]))
            }
            if n == "timeuuid" && Array(text)[14] != "1" { throw Problem("a timeuuid is a version 1 UUID (its 13th digit is 1)") }
            return text.lowercased()
        case "blob":
            guard matches("^0[xX]([0-9a-fA-F]{2})*$", text) else { throw Problem("a blob is 0x and two hex digits for each byte, like 0xcafe") }
            return "0x" + String(text.dropFirst(2)).lowercased()
        case "duration":
            let units = matches("^-?([0-9]+(mo|ms|us|µs|ns|y|w|d|h|m|s))+$", text, caseless: true)
            let iso = matches("^-?P(?=[0-9T])([0-9]+Y)?([0-9]+M)?([0-9]+W)?([0-9]+D)?(T(?=[0-9])([0-9]+H)?([0-9]+M)?([0-9]+S)?)?$", text)
            guard units || iso else { throw Problem("a duration reads like 1h30m or 2d") }
            return text
        case "counter":
            throw Problem("a counter can't be set; it only changes by increments")
        default:
            throw Problem(article(type.text) + " isn't a single value")
        }
    }

    /// Reads one literal against a type, and writes it back out canonically.
    private struct LiteralReader {
        let text: [Character]
        let types: UserTypes
        var at = 0

        init(_ source: String, _ known: UserTypes) {
            text = Array(source)
            types = known
        }

        func problem(_ why: String) -> Problem { Problem("\(why) (at character \(min(at, text.count) + 1))") }

        mutating func skip() { while at < text.count && text[at].isWhitespace { at += 1 } }

        mutating func take(_ c: Character) -> Bool {
            skip()
            if at < text.count && text[at] == c { at += 1; return true }
            return false
        }

        mutating func expect(_ c: Character, _ what: String) throws {
            if !take(c) { throw problem("expected " + what) }
        }

        mutating func end() throws {
            skip()
            if at != text.count { throw problem("unexpected text after the value") }
        }

        mutating func quoted(_ mark: Character) throws -> String {
            var out = ""
            at += 1
            while true {
                guard at < text.count else { throw problem(mark == "'" ? "a quoted value isn't closed" : "a quoted field name isn't closed") }
                if text[at] == mark {
                    if at + 1 < text.count && text[at + 1] == mark { out.append(mark); at += 2; continue }
                    at += 1
                    return out
                }
                out.append(text[at])
                at += 1
            }
        }

        mutating func token() -> String {
            skip()
            let start = at
            let stops: Set<Character> = [",", ";", ":", "[", "]", "{", "}", "(", ")", "'", "\""]
            while at < text.count && !text[at].isWhitespace && !stops.contains(text[at]) { at += 1 }
            return String(text[start..<at])
        }

        mutating func items(_ close: Character, _ item: (inout LiteralReader) throws -> String) throws -> [String] {
            var out: [String] = []
            if take(close) { return out }
            while true {
                out.append(try item(&self))
                if take(",") { continue }
                try expect(close, "\(close) or a comma")
                return out
            }
        }

        mutating func value(_ type: CqlType, nullable: Bool) throws -> String {
            skip()
            guard at < text.count else { throw problem("expected " + CqlEdits.article(type.text) + " value") }
            let start = at
            if nullable && (text[at] == "n" || text[at] == "N") && token().lowercased() == "null" { return "null" }
            at = start
            let n = type.name
            if n == "list" || n == "vector" {
                try expect("[", "[ to start a list")
                let list = try items("]") { reader in try reader.value(type.arguments[0], nullable: false) }
                if n == "vector" && list.count != type.size {
                    throw problem(CqlEdits.article(type.text) + " holds exactly \(CqlEdits.grouped(type.size)) numbers, not \(CqlEdits.grouped(list.count))")
                }
                return "[" + list.joined(separator: ", ") + "]"
            }
            if n == "set" {
                try expect("{", "{ to start a set")
                return "{" + (try items("}") { reader in try reader.value(type.arguments[0], nullable: false) }).joined(separator: ", ") + "}"
            }
            if n == "map" {
                try expect("{", "{ to start a map")
                let list = try items("}") { reader in
                    let key = try reader.value(type.arguments[0], nullable: false)
                    try reader.expect(":", ": between a key and its value")
                    return key + ": " + (try reader.value(type.arguments[1], nullable: false))
                }
                return "{" + list.joined(separator: ", ") + "}"
            }
            if n == "tuple" {
                try expect("(", "( to start a tuple")
                var index = 0
                let count = CqlEdits.grouped(type.arguments.count)
                let list = try items(")") { reader in
                    guard index < type.arguments.count else { throw reader.problem("this tuple has \(count) values") }
                    index += 1
                    return try reader.value(type.arguments[index - 1], nullable: true)
                }
                if list.count != type.arguments.count { throw problem("this tuple has \(count) values, not \(CqlEdits.grouped(list.count))") }
                return "(" + list.joined(separator: ", ") + ")"
            }
            if type.isUserType {
                guard let fields = types[n] else { throw problem("the type \(n) isn't defined in this keyspace") }
                try expect("{", "{ to start a \(n)")
                var set: [String: String] = [:]
                _ = try items("}") { reader in
                    reader.skip()
                    var name: String
                    if reader.at < reader.text.count && reader.text[reader.at] == "\"" { name = try reader.quoted("\"") }
                    else { name = reader.token().lowercased() }
                    guard let field = fields.first(where: { $0.name == name }) else { throw reader.problem("\(n) has no field \(name)") }
                    if set[name] != nil { throw reader.problem("\(name) is given twice") }
                    try reader.expect(":", ": after the field name")
                    set[name] = try reader.value(field.type, nullable: true)
                    return ""
                }
                let written: [String] = fields.compactMap { field in set[field.name].map { CqlEdits.fieldName(field.name) + ": " + $0 } }
                return "{" + written.joined(separator: ", ") + "}"
            }
            skip()
            if at < text.count && text[at] == "'" { return try CqlEdits.scalar(type, try quoted("'"), quoted: true) }
            let word = token()
            if word.isEmpty { throw problem("expected " + CqlEdits.article(type.text) + " value") }
            do { return try CqlEdits.scalar(type, word, quoted: false) } catch let error as Problem {
                at = start
                throw problem(error.message)
            }
        }
    }

    /// A typed value as the exact literal of its type, or a Problem saying why it doesn't fit. At the top of a column's
    /// value a timestamp, date, time or inet may be typed without its quotes.
    static func normalize(_ input: String, _ type: CqlType, _ types: UserTypes) throws -> String {
        let trimmed = input.trimmingCharacters(in: .whitespacesAndNewlines)
        let n = type.name
        if ["timestamp", "date", "time", "inet"].contains(n), let first = trimmed.first, first != "'",
           !((n == "timestamp" || n == "time") && matches(integerPattern, trimmed)) {
            return try scalar(type, trimmed, quoted: true)
        }
        if trimmed.lowercased() == "null" { throw Problem("to remove the value, choose SQL NULL instead of typing null") }
        var reader = LiteralReader(trimmed, types)
        let value = try reader.value(type, nullable: false)
        try reader.end()
        return value
    }

    /// A column's value in the form the row editor edits it: text columns as their text, others as their literal.
    static func editForm(_ literal: String, _ type: CqlType) -> String? {
        if literal == "null" { return nil }
        guard type.isText, literal.count >= 2, literal.hasPrefix("'"), literal.hasSuffix("'") else { return literal }
        return String(literal.dropFirst().dropLast()).replacingOccurrences(of: "''", with: "'")
    }

    /// The literal a column's edited value stands for (nil is CQL null).
    static func literal(_ edited: String?, _ type: CqlType, _ types: UserTypes) throws -> String {
        guard let edited else { return "null" }
        if type.isText { return try textLiteral(edited, type) }
        return try normalize(edited, type, types)
    }

    // MARK: Values read with toJson()

    /// JSON as toJson() writes it, with numbers kept as their text (a varint or a decimal can't round-trip a double).
    indirect enum Json {
        case null
        case boolean(String)
        case number(String)
        case string(String)
        case array([Json])
        case object([(String, Json)])

        static func parse(_ source: String) throws -> Json {
            let scalars = Array(source.unicodeScalars)
            var at = 0
            let value = try read(scalars, &at)
            while at < scalars.count && CharacterSet.whitespacesAndNewlines.contains(scalars[at]) { at += 1 }
            guard at == scalars.count else { throw bad }
            return value
        }

        private static var bad: Problem { Problem("the server's JSON couldn't be read") }

        private static func space(_ s: [Unicode.Scalar], _ at: inout Int) {
            while at < s.count && CharacterSet.whitespacesAndNewlines.contains(s[at]) { at += 1 }
        }

        private static func hex4(_ s: [Unicode.Scalar], _ at: inout Int) throws -> UInt32 {
            guard at + 4 <= s.count else { throw bad }
            var code: UInt32 = 0
            for _ in 0..<4 {
                guard let digit = Int(String(s[at]), radix: 16) else { throw bad }
                code = code * 16 + UInt32(digit)
                at += 1
            }
            return code
        }

        private static func string(_ s: [Unicode.Scalar], _ at: inout Int) throws -> String {
            var out = String.UnicodeScalarView()
            at += 1
            while true {
                guard at < s.count else { throw bad }
                let c = s[at]
                at += 1
                if c == "\"" { return String(out) }
                if c != "\\" { out.append(c); continue }
                guard at < s.count else { throw bad }
                let escape = s[at]
                at += 1
                switch escape {
                case "\"", "\\", "/": out.append(escape)
                case "b": out.append("\u{8}")
                case "f": out.append("\u{c}")
                case "n": out.append("\n")
                case "r": out.append("\r")
                case "t": out.append("\t")
                case "u":
                    var code = try hex4(s, &at)
                    if code >= 0xD800 && code <= 0xDBFF && at + 1 < s.count && s[at] == "\\" && s[at + 1] == "u" {
                        at += 2
                        let low = try hex4(s, &at)
                        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00)
                    }
                    guard let scalar = Unicode.Scalar(code) else { throw bad }
                    out.append(scalar)
                default: throw bad
                }
            }
        }

        private static func read(_ s: [Unicode.Scalar], _ at: inout Int) throws -> Json {
            space(s, &at)
            guard at < s.count else { throw bad }
            let c = s[at]
            if c == "{" {
                at += 1
                var fields: [(String, Json)] = []
                space(s, &at)
                if at < s.count && s[at] == "}" { at += 1; return .object(fields) }
                while true {
                    space(s, &at)
                    guard at < s.count, s[at] == "\"" else { throw bad }
                    let name = try string(s, &at)
                    space(s, &at)
                    guard at < s.count, s[at] == ":" else { throw bad }
                    at += 1
                    fields.append((name, try read(s, &at)))
                    space(s, &at)
                    if at < s.count && s[at] == "," { at += 1; continue }
                    if at < s.count && s[at] == "}" { at += 1; return .object(fields) }
                    throw bad
                }
            }
            if c == "[" {
                at += 1
                var items: [Json] = []
                space(s, &at)
                if at < s.count && s[at] == "]" { at += 1; return .array(items) }
                while true {
                    items.append(try read(s, &at))
                    space(s, &at)
                    if at < s.count && s[at] == "," { at += 1; continue }
                    if at < s.count && s[at] == "]" { at += 1; return .array(items) }
                    throw bad
                }
            }
            if c == "\"" { return .string(try string(s, &at)) }
            let start = at
            let stops: Set<Unicode.Scalar> = [",", "]", "}", " ", "\t", "\r", "\n"]
            while at < s.count && !stops.contains(s[at]) { at += 1 }
            var word = String.UnicodeScalarView()
            word.append(contentsOf: s[start..<at])
            let text = String(word)
            if text == "null" { return .null }
            if text == "true" || text == "false" { return .boolean(text) }
            // Java writes NaN and the infinities of float and double bare, outside JSON.
            if matches(CqlEdits.decimalPattern, text) || ["NaN", "Infinity", "-Infinity"].contains(text) { return .number(text) }
            throw bad
        }
    }

    private static func jsonString(_ type: CqlType) -> Bool {
        type.isText || ["uuid", "timeuuid", "timestamp", "date", "time", "inet", "blob", "duration"].contains(type.name)
    }

    /// A string toJson() wrote for a scalar, as its literal.
    private static func jsonScalar(_ text: String, _ type: CqlType) throws -> String {
        if type.isText { return try textLiteral(text, type) }
        return try scalar(type, text, quoted: ["timestamp", "date", "time", "inet"].contains(type.name))
    }

    /// A map key from toJson(): JSON object keys are strings, so a non-string key is its JSON text inside one.
    private static func mapKey(_ key: String, _ type: CqlType, _ types: UserTypes) throws -> String {
        if jsonString(type) { return try jsonScalar(key, type) }
        return try fromJson(try Json.parse(key), type, types)
    }

    private static func fromJson(_ value: Json, _ type: CqlType, _ types: UserTypes) throws -> String {
        if case .null = value { return "null" }
        let n = type.name
        let wrong = Problem("the server's JSON for " + article(type.text) + " couldn't be read")
        if n == "list" || n == "vector" || n == "set" {
            guard case .array(let items) = value else { throw wrong }
            let written = try items.map { try fromJson($0, type.arguments[0], types) }.joined(separator: ", ")
            return n == "set" ? "{" + written + "}" : "[" + written + "]"
        }
        if n == "map" {
            guard case .object(let fields) = value else { throw wrong }
            let written = try fields.map { pair -> String in
                try mapKey(pair.0, type.arguments[0], types) + ": " + (try fromJson(pair.1, type.arguments[1], types))
            }
            return "{" + written.joined(separator: ", ") + "}"
        }
        if n == "tuple" {
            guard case .array(let items) = value, items.count == type.arguments.count else { throw wrong }
            var written: [String] = []
            for (index, item) in items.enumerated() { written.append(try fromJson(item, type.arguments[index], types)) }
            return "(" + written.joined(separator: ", ") + ")"
        }
        if type.isUserType {
            guard let known = types[n] else { throw Problem("the type \(n) isn't defined in this keyspace") }
            guard case .object(let fields) = value else { throw wrong }
            var written: [String] = []
            for (name, item) in fields {
                guard let field = known.first(where: { $0.name == name }) else { throw Problem("\(n) has no field \(name)") }
                written.append(fieldName(field.name) + ": " + (try fromJson(item, field.type, types)))
            }
            return "{" + written.joined(separator: ", ") + "}"
        }
        switch value {
        case .string(let text): return try jsonScalar(text, type)
        case .number(let text), .boolean(let text): return try scalar(type, text, quoted: false)
        default: throw wrong
        }
    }

    /// The exact literal of a value the server wrote with toJson() (nil is null), checked against the column's type.
    static func fromJson(_ json: String?, _ type: CqlType, _ types: UserTypes) throws -> String {
        guard let json else { return "null" }
        return try fromJson(try Json.parse(json), type, types)
    }

    // MARK: Statements

    private static func assigned(_ change: EngineChanges.Change, _ column: String) -> EngineChanges.Value? {
        change.values.first { $0.name == column }
    }

    /// A staged cell's edited form: the row editor keeps every column's value as text, nil for null.
    static func edited(_ cell: EngineChanges.Cell?) -> String? {
        guard let cell, case .text(let text) = cell else { return nil }
        return text
    }

    private static func valueLiteral(_ column: Column, _ value: String?, _ types: UserTypes) throws -> String {
        do { return try literal(value, column.type, types) } catch let error as Problem {
            throw Problem("\(column.name) is \(column.typeName): \(error.message).")
        }
    }

    private static func condition(_ shape: Shape, _ change: EngineChanges.Change, _ column: Column) throws -> String {
        identifier(column.name) + " = " + (try valueLiteral(column, edited(change.originalValue(column.name)), shape.types))
    }

    private static func keyWhere(_ shape: Shape, _ change: EngineChanges.Change, _ key: [Column]) throws -> String {
        try key.map { try condition(shape, change, $0) }.joined(separator: " AND ")
    }

    /// Why an insert with these columns can't be staged (a primary key column left out), or nil.
    static func checkInsert(_ shape: Shape, _ change: EngineChanges.Change) -> String? {
        let missing = shape.primaryKey.filter { assigned(change, $0.name) == nil }.map(\.name)
        guard !missing.isEmpty else { return nil }
        return "An insert needs every primary key column; set \(missing.joined(separator: ", ")). \(missing.count == 1 ? "It finds" : "They find") the row, and Cassandra and ScyllaDB have no defaults for them."
    }

    /// The one statement a change runs, a lightweight transaction: an insert IF NOT EXISTS; an edit IF each changed
    /// column still holds its original value (and, when those were all empty, a column that wasn't, so a deleted row
    /// isn't written again); a delete IF every regular column still holds its original value, or IF EXISTS.
    static func statement(_ keyspace: String, _ shape: Shape, _ change: EngineChanges.Change) throws -> String {
        let table = identifier(keyspace) + "." + identifier(shape.table)
        for value in change.values where shape.find(value.name) == nil {
            throw Problem("\(value.name) is no longer a column of \(shape.table).")
        }
        let changed = shape.columns.filter { assigned(change, $0.name) != nil }
        switch change.kind {
        case .insert:
            if let missing = checkInsert(shape, change) { throw Problem(missing) }
            let names = changed.map { identifier($0.name) }.joined(separator: ", ")
            let values = try changed.map { try valueLiteral($0, assigned(change, $0.name)?.text, shape.types) }.joined(separator: ", ")
            return "INSERT INTO \(table) (\(names)) VALUES (\(values)) IF NOT EXISTS"
        case .update:
            guard !changed.isEmpty else { throw Problem("An edit needs at least one changed value.") }
            if let key = changed.first(where: \.isKey) { throw Problem("\(key.name) is part of the primary key, so an edit can't change it.") }
            // Static columns belong to the partition: an edit of only those names the partition, not the row.
            let partitionOnly = changed.allSatisfy { $0.kind == "static" }
            let sets = try changed.map { identifier($0.name) + " = " + (try valueLiteral($0, assigned(change, $0.name)?.text, shape.types)) }
            var conditions = try changed.map { try condition(shape, change, $0) }
            if changed.allSatisfy({ edited(change.originalValue($0.name)) == nil }) {
                let scope = partitionOnly ? "static" : "regular"
                if let present = shape.columns.first(where: { $0.kind == scope && assigned(change, $0.name) == nil && edited(change.originalValue($0.name)) != nil }) {
                    conditions.append(try condition(shape, change, present))
                }
            }
            let key = try keyWhere(shape, change, partitionOnly ? shape.partition : shape.primaryKey)
            return "UPDATE \(table) SET \(sets.joined(separator: ", ")) WHERE \(key) IF \(conditions.joined(separator: " AND "))"
        case .delete:
            let regular = shape.columns.filter { $0.kind == "regular" }
            let guarded = regular.contains { edited(change.originalValue($0.name)) != nil }
            var guardText = "EXISTS"
            if guarded { guardText = try regular.map { try condition(shape, change, $0) }.joined(separator: " AND ") }
            let key = try keyWhere(shape, change, shape.primaryKey)
            return "DELETE FROM \(table) WHERE \(key) IF \(guardText)"
        }
    }

    // MARK: What the review and the messages say

    static func guidance(_ engine: String) -> String {
        "\(engine) applies the changes one at a time, in this order, each as a lightweight transaction (IF …) that is refused if the row changed since it was staged. " +
            "Lightweight transactions across partitions can't be atomic, so the first conflict or error stops the batch and the changes before it stay written. " +
            "A write is an upsert, and a delete writes a tombstone."
    }

    static let valueNote = "Text columns take the text as typed. Every other column takes a CQL literal, such as 42, 2.5, true, 0xcafe, 2024-03-01 10:15:30.000+0000 " +
        "(dates, times and addresses may leave out their quotes), ['a', 'b'], {'a', 'b'}, {'key': 1}, (1, 'one') or {field: 'value'} for a user-defined type. " +
        "An insert needs every primary key column; a column left out stays unset. SQL NULL removes the value with a tombstone."

    /// What the pill says while row edits are on.
    static let editingNote = "Inserts, edits and deletes for this table are staged locally and written only after you review and apply them, one at a time, " +
        "each a lightweight transaction that is refused if its row changed. The query editor stays read-only."

    private static func shown(_ value: String?, _ column: Column, _ types: UserTypes) -> String {
        (try? literal(value, column.type, types)) ?? value ?? "null"
    }

    /// The key of the row a change touches, as "depot = 'western', sequence = 2".
    static func keyText(_ shape: Shape, _ change: EngineChanges.Change) -> String {
        shape.primaryKey.map { column -> String in
            let value = change.kind == .insert ? assigned(change, column.name)?.text : edited(change.originalValue(column.name))
            return column.name + " = " + shown(value, column, shape.types)
        }.joined(separator: ", ")
    }

    /// Before → after for an edit, the values of an insert, and what a delete does.
    static func reviewValues(_ engine: String, _ shape: Shape, _ change: EngineChanges.Change) -> String {
        let key = "Row: " + keyText(shape, change)
        if change.kind == .delete { return key + "\n\(engine) will delete the row shown below by writing a tombstone." }
        let changed = shape.columns.filter { assigned(change, $0.name) != nil }
        let lines: [String] = changed.map { column in
            let value = shown(assigned(change, column.name)?.text, column, shape.types)
            if change.kind == .insert { return column.name + " = " + value }
            return column.name + " = " + shown(edited(change.originalValue(column.name)), column, shape.types) + " → " + value
        }
        if change.kind == .insert { return lines.joined(separator: "\n") + "\nThis is an upsert, written only if no row has this key (IF NOT EXISTS)." }
        let staticOnly = changed.allSatisfy { $0.kind == "static" }
        return key + "\n" + lines.joined(separator: "\n") + (staticOnly ? "\nStatic columns belong to the partition, so this changes them for every row of the partition." : "")
    }

    /// The original row, every column as its literal.
    static func reviewOriginal(_ shape: Shape, _ change: EngineChanges.Change) -> String {
        change.original.map { field -> String in
            guard let column = shape.find(field.name) else { return field.name + " = " + (edited(field.value) ?? "null") }
            return field.name + " = " + shown(edited(field.value), column, shape.types)
        }.joined(separator: "\n")
    }

    static func written(_ applied: Int) -> String {
        switch applied {
        case 0: return "Nothing was written."
        case 1: return "The change before it was written and stays written."
        default: return "The \(grouped(applied)) changes before it were written and stay written."
        }
    }

    static func kept(_ applied: Int, _ total: Int) -> String {
        total - applied == 1 ? "1 unapplied change stays staged." : "\(grouped(total - applied)) unapplied changes stay staged."
    }

    static func which(_ shape: Shape, _ change: EngineChanges.Change, _ index: Int, _ total: Int) -> String {
        let kind = change.kind == .insert ? "Insert" : change.kind == .update ? "Update" : "Delete"
        return "Change \(grouped(index + 1)) of \(grouped(total)) (\(kind) on \(shape.table), \(keyText(shape, change)))"
    }

    /// A change whose condition didn't hold; now is what the server says the checked columns hold now.
    static func conflict(_ shape: Shape, _ change: EngineChanges.Change, _ index: Int, _ total: Int, now: String) -> String {
        let why = change.kind == .insert ? "a row with this key already exists" : "the row changed or was deleted since it was staged"
        return which(shape, change, index, total) + " was not applied: " + why + (now.isEmpty ? "" : " (now \(now))") + ". " + written(index) + " " + kept(index, total)
    }

    static func failed(_ shape: Shape, _ change: EngineChanges.Change, _ index: Int, _ total: Int, _ why: String) -> String {
        which(shape, change, index, total) + " " + why + ". " + written(index) + " " + kept(index, total)
    }

    static func denied(_ shape: Shape, _ change: EngineChanges.Change, _ index: Int, _ total: Int, _ detail: String) -> String {
        var trimmed = detail
        while trimmed.hasSuffix(".") { trimmed.removeLast() }
        return "This account can't write to the table \(shape.table) (\(trimmed)). " + which(shape, change, index, total) + " was not applied. " +
            written(index) + " " + kept(index, total)
    }

    static func stopped(_ applied: Int, _ total: Int) -> String {
        let done = applied == 0 ? "Nothing was written." : applied == 1 ? "The change applied was written and stays written." : "The changes applied were written and stay written."
        return "Apply cancelled after \(grouped(applied)) of \(grouped(total)) changes. " + done + " " + kept(applied, total)
    }

    /// What an apply did: how many changes it wrote, from the start of the batch, and why it stopped (nil when it wrote them all).
    struct Outcome: Sendable {
        let applied: Int
        let failure: String?
    }
}
