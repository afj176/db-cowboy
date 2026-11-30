import Foundation

enum SQLLanguage {
    static func decodeFile(_ data: Data) throws -> String {
        let signatures: [([UInt8], String.Encoding)] = [
            ([0xFF, 0xFE, 0, 0], .utf32LittleEndian), ([0, 0, 0xFE, 0xFF], .utf32BigEndian),
            ([0xFF, 0xFE], .utf16LittleEndian), ([0xFE, 0xFF], .utf16BigEndian),
            ([0xEF, 0xBB, 0xBF], .utf8)
        ]
        let signature = signatures.first { data.starts(with: $0.0) }
        let contents = data.dropFirst(signature?.0.count ?? 0)
        guard let sql = String(data: contents, encoding: signature?.1 ?? .utf8), !sql.utf8.contains(0) else {
            throw DatabaseError(message: "This file does not contain valid SQL text. Use UTF-8 or a Unicode file with a byte-order mark.")
        }
        return sql
    }

    struct Suggestion: Identifiable {
        var label: String
        var insertion: String
        var kind: String
        var id: String { insertion }
    }

    enum Syntax: Int, CaseIterable, Sendable { case keyword, string, comment, number, identifier }
    struct Highlight: Sendable {
        let range: NSRange
        let syntax: Syntax
    }

    private enum TokenKind { case word, other, opaque, comment, number, semicolon }
    private struct Token {
        var range: Range<Int>
        var kind: TokenKind
    }

    private static let keywords = Set(("""
        SELECT FROM WHERE JOIN LEFT RIGHT INNER OUTER FULL CROSS ON AS WITH RECURSIVE
        INSERT INTO VALUES UPDATE SET DELETE RETURNING CREATE ALTER DROP TABLE VIEW INDEX
        UNIQUE PRIMARY KEY FOREIGN REFERENCES NOT NULL DEFAULT AND OR IS DISTINCT BETWEEN IN
        EXISTS CASE WHEN THEN ELSE END GROUP BY ORDER ASC DESC LIMIT OFFSET HAVING UNION ALL
        EXCEPT INTERSECT OVER PARTITION FILTER EXPLAIN ANALYZE FORMAT JSON TRUE FALSE BEGIN
        COMMIT ROLLBACK TRANSACTION READ ONLY SHOW EXTENSION VECTOR HALFVEC LATERAL
        MATERIALIZED CONCURRENTLY COUNT SUM AVG MIN MAX COALESCE CAST TEXT INTEGER BOOLEAN
        TIMESTAMP NOW ILIKE LIKE ANY ARRAY
        """).split(whereSeparator: \.isWhitespace).map(String.init))
    private static let clauseBreaks: Set<String> = [
        "FROM", "WHERE", "GROUP", "ORDER", "HAVING", "LIMIT", "OFFSET", "RETURNING", "UNION"
    ]

    private static func wordStart(_ byte: UInt8) -> Bool {
        (65...90).contains(byte) || (97...122).contains(byte) || byte == 95 || byte >= 128
    }

    private static func wordPart(_ byte: UInt8) -> Bool {
        wordStart(byte) || (48...57).contains(byte) || byte == 36
    }

    private static func whitespace(_ byte: UInt8) -> Bool {
        byte == 32 || (9...13).contains(byte)
    }

    private static func digit(_ byte: UInt8) -> Bool { (48...57).contains(byte) }

    private static func numberEnd(_ bytes: [UInt8], from start: Int) -> Int {
        var cursor = start
        func consume(_ valid: (UInt8) -> Bool) {
            while cursor < bytes.count {
                if valid(bytes[cursor]) { cursor += 1 }
                else if bytes[cursor] == 95 && cursor + 1 < bytes.count && valid(bytes[cursor + 1]) { cursor += 2 }
                else { break }
            }
        }
        if bytes[start] == 48 && start + 2 < bytes.count {
            let prefix = bytes[start + 1] | 32
            if prefix == 120 || prefix == 111 || prefix == 98 {
                cursor += 2
                consume { byte in
                    switch prefix {
                    case 120: digit(byte) || (97...102).contains(byte | 32)
                    case 111: (48...55).contains(byte)
                    default: byte == 48 || byte == 49
                    }
                }
                if cursor > start + 2 { return cursor }
                cursor = start
            }
        }
        consume(digit)
        if cursor < bytes.count && bytes[cursor] == 46 &&
            (cursor + 1 == bytes.count || bytes[cursor + 1] != 46) {
            cursor += 1
            consume(digit)
        }
        if cursor < bytes.count && (bytes[cursor] | 32) == 101 {
            let exponent = cursor
            cursor += 1
            if cursor < bytes.count && (bytes[cursor] == 43 || bytes[cursor] == 45) { cursor += 1 }
            if cursor < bytes.count && digit(bytes[cursor]) { consume(digit) }
            else { cursor = exponent }
        }
        return cursor
    }

    private static func tokens(_ bytes: [UInt8]) -> [Token] {
        var result: [Token] = []
        var index = 0
        func pair(_ first: UInt8, _ second: UInt8, at i: Int) -> Bool {
            i + 1 < bytes.count && bytes[i] == first && bytes[i + 1] == second
        }
        while index < bytes.count {
            let start = index
            let first = bytes[index]
            if whitespace(first) { index += 1; continue }
            let kind: TokenKind
            if pair(45, 45, at: index) {
                index += 2
                while index < bytes.count && bytes[index] != 10 && bytes[index] != 13 { index += 1 }
                kind = .comment
            } else if pair(47, 42, at: index) {
                index += 2
                var depth = 1
                while index < bytes.count && depth > 0 {
                    if pair(47, 42, at: index) { index += 2; depth += 1 }
                    else if pair(42, 47, at: index) { index += 2; depth -= 1 }
                    else { index += 1 }
                }
                kind = .comment
            } else if first == 39 || first == 34 {
                let escape = first == 39 && start > 0 && (bytes[start - 1] == 69 || bytes[start - 1] == 101)
                    && (start == 1 || !wordPart(bytes[start - 2]))
                index += 1
                while index < bytes.count {
                    if escape && bytes[index] == 92 { index = min(index + 2, bytes.count); continue }
                    let closing = bytes[index] == first
                    index += 1
                    if closing {
                        if index < bytes.count && bytes[index] == first { index += 1 }
                        else { break }
                    }
                }
                kind = .opaque
            } else if first == 36 {
                var end = index + 1
                if end < bytes.count && wordStart(bytes[end]) {
                    while end < bytes.count && bytes[end] != 36 && wordPart(bytes[end]) { end += 1 }
                }
                if end < bytes.count && bytes[end] == 36 {
                    let mark = bytes[start...end]
                    index = end + 1
                    while index + mark.count <= bytes.count &&
                        !bytes[index..<(index + mark.count)].elementsEqual(mark) { index += 1 }
                    index = min(bytes.count, index + mark.count)
                    kind = .opaque
                } else {
                    index += 1
                    while index < bytes.count && (48...57).contains(bytes[index]) { index += 1 }
                    kind = .other
                }
            } else if wordStart(first) {
                index += 1
                while index < bytes.count && wordPart(bytes[index]) { index += 1 }
                kind = .word
            } else if digit(first) || (first == 46 && index + 1 < bytes.count && digit(bytes[index + 1])) {
                index = numberEnd(bytes, from: index)
                kind = .number
            } else {
                index += 1
                kind = first == 59 ? .semicolon : .other
            }
            result.append(Token(range: start..<index, kind: kind))
        }
        return result
    }

    static func highlights(_ sql: String) -> [Highlight] {
        let bytes = Array(sql.utf8)
        var byte = 0
        var utf16 = 0
        func offset(at target: Int) -> Int {
            while byte < target {
                let scalar = bytes[byte]
                byte += scalar < 128 ? 1 : scalar < 224 ? 2 : scalar < 240 ? 3 : 4
                utf16 += scalar < 240 ? 1 : 2
            }
            return utf16
        }
        return tokens(bytes).compactMap { token in
            let syntax: Syntax
            switch token.kind {
            case .comment: syntax = .comment
            case .opaque: syntax = bytes[token.range.lowerBound] == 34 ? .identifier : .string
            case .number: syntax = .number
            case .word where bytes[token.range].allSatisfy({ $0 < 128 }) &&
                    keywords.contains(String(decoding: bytes[token.range], as: UTF8.self).uppercased()): syntax = .keyword
            default: return nil
            }
            let start = offset(at: token.range.lowerBound)
            return Highlight(range: NSRange(location: start, length: offset(at: token.range.upperBound) - start), syntax: syntax)
        }
    }

    static func caretLocation(_ sql: String, utf16Offset: Int) -> (line: Int, column: Int) {
        let text = sql as NSString
        let position = min(max(0, utf16Offset), text.length)
        var line = 1
        var column = 1
        var previousWasReturn = false
        for scalar in text.substring(to: position).unicodeScalars {
            switch scalar {
            case "\r":
                line += 1
                column = 1
            case "\n":
                if !previousWasReturn { line += 1 }
                column = 1
            default:
                column += 1
            }
            previousWasReturn = scalar == "\r"
        }
        return (line, column)
    }

    static func current(_ sql: String, caret: Int) -> String {
        guard let bounds = currentRange(sql, caret: caret) else { return "" }
        return String(decoding: Array(sql.utf8)[bounds], as: UTF8.self)
            .trimmingCharacters(in: .whitespacesAndNewlines)
    }

    static func currentRange(_ sql: String, caret: Int) -> Range<Int>? {
        let ranges = statementRanges(sql)
        return ranges.first { caret <= $0.upperBound } ?? ranges.last
    }

    static func statements(_ sql: String) -> [String] {
        let bytes = Array(sql.utf8)
        return statementRanges(sql).map { String(decoding: bytes[$0], as: UTF8.self) }
    }

    static func statementRanges(_ sql: String) -> [Range<Int>] {
        let bytes = Array(sql.utf8)
        var result: [Range<Int>] = []
        var start = 0
        var depth = 0
        var populated = false
        for token in tokens(bytes) {
            if token.kind == .other {
                if bytes[token.range.lowerBound] == 40 { depth += 1 }
                if bytes[token.range.lowerBound] == 41 && depth > 0 { depth -= 1 }
            }
            if token.kind == .semicolon && depth == 0 {
                if populated { result.append(start..<token.range.upperBound) }
                start = token.range.upperBound
                populated = false
            } else if token.kind != .comment {
                populated = true
            }
        }
        if populated { result.append(start..<bytes.count) }
        return result
    }

    static func errorSelection(in source: String, range: Range<Int>, position: Int) -> NSRange? {
        guard position > 0 else { return nil }
        let bytes = Array(source.utf8)
        guard range.lowerBound >= 0, range.upperBound <= bytes.count else { return nil }
        let prefix = String(decoding: bytes[..<range.lowerBound], as: UTF8.self)
        let statement = String(decoding: bytes[range], as: UTF8.self)
        let scalars = statement.unicodeScalars
        guard let mark = scalars.index(scalars.startIndex, offsetBy: position - 1, limitedBy: scalars.endIndex) else { return nil }
        let offset = prefix.utf16.count + String(scalars[..<mark]).utf16.count
        let length = mark == scalars.endIndex ? 0 : String(scalars[mark]).utf16.count
        return NSRange(location: offset, length: length)
    }
    static func closesTransaction(_ sql: String) -> Bool {
        let bytes = Array(sql.utf8)
        let words = tokens(bytes).filter { $0.kind != .comment }.prefix(2)
            .map { String(decoding: bytes[$0.range], as: UTF8.self).uppercased() }
        guard let first = words.first else { return false }
        return ["BEGIN", "START", "COMMIT", "END", "ROLLBACK", "ABORT"].contains(first)
            || words == ["PREPARE", "TRANSACTION"]
    }

    static func format(_ sql: String) -> String {
        let bytes = Array(sql.utf8)
        var output = ""
        var end = 0
        var depth = 0
        for token in tokens(bytes) {
            let gap = bytes[end..<token.range.lowerBound]
            let original = String(decoding: bytes[token.range], as: UTF8.self)
            let upper = original.uppercased()
            let keyword = token.kind == .word && bytes[token.range].allSatisfy({ $0 < 128 }) && keywords.contains(upper)
            // PostgreSQL joins adjacent quoted strings only across a newline. Keep every
            // original separator except horizontal whitespace before known top-level clauses.
            if keyword && depth == 0 && clauseBreaks.contains(upper) &&
                !output.isEmpty && !gap.isEmpty && gap.allSatisfy({ $0 == 32 || $0 == 9 }) {
                output += "\n"
            } else {
                output += String(decoding: gap, as: UTF8.self)
            }
            output += keyword ? upper : original
            if token.kind == .other && original == "(" { depth += 1 }
            if token.kind == .other && original == ")" { depth = max(depth - 1, 0) }
            end = token.range.upperBound
        }
        return output + String(decoding: bytes[end...], as: UTF8.self)
    }

    static func completionContext(_ sql: String, caret: Int) -> (range: Range<Int>, qualifier: String?)? {
        let bytes = Array(sql.utf8)
        let caret = min(max(caret, 0), bytes.count)
        let lexed = tokens(bytes)
        let active = lexed.first { $0.range.lowerBound < caret && caret <= $0.range.upperBound }
        if active?.kind == .comment || active?.kind == .opaque { return nil }
        let start = active?.kind == .word ? active?.range.lowerBound ?? caret : caret
        let range = start..<caret
        let before = lexed.filter { $0.range.upperBound <= start && $0.kind != .comment }
        guard before.count >= 2, bytes[before[before.count - 1].range].elementsEqual([46]) else {
            return (range, nil)
        }
        let token = before[before.count - 2]
        let value = bytes[token.range]
        if token.kind == .word {
            return (range, String(decoding: value.map { (65...90).contains($0) ? $0 + 32 : $0 }, as: UTF8.self))
        }
        if token.kind == .opaque, value.count >= 2, value.first == 34, value.last == 34 {
            return (range, String(decoding: value.dropFirst().dropLast(), as: UTF8.self)
                .replacingOccurrences(of: "\"\"", with: "\""))
        }
        return (range, nil)
    }

    static func complete(_ prefix: String, catalog: [Suggestion]) -> [Suggestion] {
        let match = prefix.lowercased()
        var seen = Set<String>()
        let candidates = catalog + keywords.sorted().map { Suggestion(label: $0, insertion: $0, kind: "SQL") }
        var result: [Suggestion] = []
        for candidate in candidates {
            let name = candidate.label.lowercased()
            if (name.hasPrefix(match) || name.split(separator: ".").last?.hasPrefix(match) == true),
               seen.insert(candidate.insertion).inserted {
                result.append(candidate)
                if result.count == 30 { break }
            }
        }
        return result
    }

    static func check() throws {
        let position = caretLocation("SELECT 1;\r\n雪🙂", utf16Offset: 14)
        guard position.line == 2, position.column == 3 else {
            throw DatabaseError(message: "SQL caret diagnostics split a line ending or supplementary character.")
        }
        let fileText = "SELECT '雪🙂';\r\n"
        let unicodeFile = Data([0xFF, 0xFE]) + (fileText.data(using: .utf16LittleEndian) ?? Data())
        guard try decodeFile(Data(fileText.utf8)) == fileText,
              try decodeFile(Data([0xEF, 0xBB, 0xBF]) + Data(fileText.utf8)) == fileText,
              try decodeFile(unicodeFile) == fileText,
              (try? decodeFile(Data([0xC0, 0x80]))) == nil,
              (try? decodeFile(Data([0x41, 0x00, 0x42]))) == nil else {
            throw DatabaseError(message: "SQL files did not preserve Unicode and line endings or accepted invalid text.")
        }
        let example = "select \"雪🙂\", /* outer /* inner */ end */ $tag$';$tag$, 12.3e-4, .5, 0xFF, '🙂'"
        let spans = highlights(example)
        let pieces = spans.map { (example as NSString).substring(with: $0.range) }
        guard pieces == ["select", "\"雪🙂\"", "/* outer /* inner */ end */", "$tag$';$tag$", "12.3e-4", ".5", "0xFF", "'🙂'"],
              spans.map(\.syntax) == [.keyword, .identifier, .comment, .string, .number, .number, .number, .string] else {
            throw DatabaseError(message: "SQL highlighting spans did not match their UTF-16 ranges.")
        }
        let sql = "select 1; /* outer /* ; */ inner */ select $雪$select;from$雪$; select E'a\\';b';  "
        let rule = "CREATE RULE r AS ON INSERT TO t DO ALSO (SELECT 1; SELECT 2);"
        let rules = rule + " SELECT 3;"
        let inside = sql.utf8.firstIndex(of: 36).map { sql.utf8.distance(from: sql.utf8.startIndex, to: $0) + 4 } ?? 0
        let formatted = format("select 'a'\n'b' from \"Mixed Case\" where true -- keep\n")
        guard statements(sql).count == 3, current(sql, caret: inside).contains("$雪$select;from$雪$"),
              current(sql, caret: sql.utf8.count) == "select E'a\\';b';",
              statements(rules).count == 2, current(rules, caret: rule.utf8.count - 6) == rule,
              formatted == "SELECT 'a'\n'b'\nFROM \"Mixed Case\"\nWHERE TRUE -- keep\n",
              completionContext("select 'from here'", caret: 9) == nil,
              completionContext("select \"Mixed Case\" /* note */ .na", caret: 34)?.qualifier == "Mixed Case",
              complete("sh", catalog: [.init(label: "public.shipments", insertion: "\"public\".\"shipments\"", kind: "Table")])
                .first?.label == "public.shipments" else {
            throw DatabaseError(message: "SQL editor lexical checks failed.")
        }
    }
}
