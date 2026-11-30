import Foundation

/// Completion for the engine editors (README, Query editors): the word at the caret completed from the workspace's
/// tables or collections and the language's keywords. Nothing is offered inside strings, comments or quoted names.
/// Positions are UTF-16 offsets, as the text view measures them.
enum EngineCompletion {
    struct Item: Identifiable, Sendable, Equatable {
        var label: String
        var insertion: String
        var kind: String
        var id: String { kind + "\u{1}" + label }
    }

    static func keywords(_ language: QueryLanguage) -> Set<String> {
        switch language {
        case .aql: AqlLanguage.keywords
        case .mysql: SqlDialect.mysql.keywords
        case .sqlite: SqlDialect.sqlite.keywords
        case .cql: SqlDialect.cql.keywords
        case .sql: SqlDialect.mysql.keywords
        }
    }

    /// Whether a highlighted span still runs on at its end: a line comment, or a string or quoted name without its
    /// closing quote.
    private static func unclosed(_ span: [UInt16], _ syntax: SQLLanguage.Syntax) -> Bool {
        if syntax == .comment { return !(span.count >= 2 && span[span.count - 2] == 0x2A && span[span.count - 1] == 0x2F) }
        guard span.count >= 2, let first = span.first, let last = span.last else { return true }
        return last != (first == 0x5B ? 0x5D : first)
    }

    /// Where the word at the caret starts, and what to offer there; nil inside a string, comment or quoted name.
    static func complete(_ text: String, caret: Int, language: QueryLanguage, catalog: [Item]) -> (start: Int, items: [Item])? {
        let units = Array(text.utf16)
        let caret = min(max(0, caret), units.count)
        for span in language.highlights(text) where span.syntax != .keyword && span.syntax != .number {
            let start = span.range.location, end = span.range.location + span.range.length
            guard start < caret else { continue }
            if caret < end || (caret == end && unclosed(Array(units[start..<end]), span.syntax)) { return nil }
        }
        func word(_ unit: UInt16) -> Bool {
            (unit >= 0x30 && unit <= 0x39) || (unit >= 0x41 && unit <= 0x5A) || (unit >= 0x61 && unit <= 0x7A) || unit == 0x5F || unit == 0x24 || unit >= 0x80
        }
        var start = caret
        while start > 0 && word(units[start - 1]) { start -= 1 }
        if start > 0 && units[start - 1] == 0x2E { return (start, []) }   // members of a table aren't in the catalog
        let prefix = String(decoding: units[start..<caret], as: UTF16.self).lowercased()
        func matches(_ label: String) -> Bool { label.lowercased().hasPrefix(prefix) }
        var items = catalog.filter { matches($0.label) }.sorted { $0.label.lowercased() < $1.label.lowercased() }
        items += keywords(language).filter(matches).sorted().map { Item(label: $0, insertion: $0, kind: "Keyword") }
        return (start, Array(items.prefix(30)))
    }

    static func check() throws {
        let names = [Item(label: "shipments", insertion: "shipments", kind: "Collection"), Item(label: "ships", insertion: "ships", kind: "Collection")]
        let offered = complete("FOR s IN sh", caret: 11, language: .aql, catalog: names)
        let keyword = complete("FOR s IN shipments RET", caret: 22, language: .aql, catalog: names)
        let mysql = complete("sel", caret: 3, language: .mysql, catalog: [])
        guard offered?.start == 9, offered?.items.map(\.label) == ["shipments", "ships", "SHORTEST_PATH"],
              keyword?.items.map(\.label) == ["RETURN"], mysql?.items.map(\.label) == ["SELECT"],
              complete("RETURN 'sh", caret: 10, language: .aql, catalog: names) == nil,
              complete("RETURN 1 // sh", caret: 14, language: .aql, catalog: names) == nil,
              complete("RETURN /* x */ sh", caret: 17, language: .aql, catalog: names)?.items.count == 3,
              complete("SELECT t.sh", caret: 11, language: .sqlite, catalog: names)?.items.isEmpty == true
        else { throw SqliteWorkspace.Failure("Engine editor completion offered the wrong words.") }
    }
}
