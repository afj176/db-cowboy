import Foundation

/// Triggers and views in a SQLite file (README, SQLite triggers and views): each trigger with its timing, event, table
/// and body, read from its CREATE TRIGGER statement; each view with its definition and the tables it reads, which
/// SQLite reports through the authorizer while it prepares a SELECT from the view (nothing is run).
enum SqliteTriggers {
    struct Trigger: Sendable, Equatable {
        var name: String, table: String, timing: String, event: String, columns: String
        var forEachRow: Bool, when: String, body: String, writes: [String], sql: String
    }

    /// A view, the tables it reads and the views it reads them through; problem when SQLite couldn't prepare it.
    struct View: Sendable, Equatable {
        var name: String, sql: String, select: String, reads: [String], through: [String], problem: String
    }

    struct Reading: Sendable {
        var triggers: [Trigger] = []
        var views: [View] = []
        var tables: [String] = []
    }

    private static let name = #"(?:"(?:[^"]|"")*"|\[[^\]]*\]|`[^`]*`|'(?:[^']|'')*'|[^\s.(;]+)"#
    private static let qualified = name + #"(?:\s*\.\s*"# + name + ")?"

    private static let triggerPattern = try! NSRegularExpression(
        pattern: #"^\s*CREATE\s+(?:TEMP(?:ORARY)?\s+)?TRIGGER\s+(?:IF\s+NOT\s+EXISTS\s+)?"# + qualified + #"\s+"# +
            #"(?:(BEFORE|AFTER|INSTEAD\s+OF)\s+)?(DELETE|INSERT|UPDATE)(?:\s+OF\s+(.*?))?\s+ON\s+("# + qualified + #")\s*"# +
            #"(FOR\s+EACH\s+ROW\s*)?(?:WHEN\s+(.*?)\s*)?\bBEGIN\b(.*)\bEND\s*;?\s*$"#,
        options: [.caseInsensitive, .dotMatchesLineSeparators])

    private static let writePattern = try! NSRegularExpression(
        pattern: #"\b(?:INSERT\s+(?:OR\s+\w+\s+)?INTO|REPLACE\s+INTO|UPDATE(?:\s+OR\s+\w+)?|DELETE\s+FROM)\s+("# + qualified + ")",
        options: .caseInsensitive)

    private static let namePattern = try! NSRegularExpression(pattern: name)

    private static func spaces(_ text: String) -> String {
        text.replacingOccurrences(of: #"\s+"#, with: " ", options: .regularExpression)
    }

    private static func group(_ match: NSTextCheckingResult, _ index: Int, in text: String) -> String? {
        guard let range = Range(match.range(at: index), in: text) else { return nil }
        return String(text[range])
    }

    /// A name without its quotes; a schema-qualified name keeps only the last part.
    static func unquote(_ raw: String) -> String {
        let text = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        let parts = namePattern.matches(in: text, range: NSRange(text.startIndex..., in: text)).compactMap { group($0, 0, in: text) }
        let last = parts.last ?? text
        if last.count >= 2, let first = last.first, first == "\"" || first == "`" || first == "'", last.last == first {
            return String(last.dropFirst().dropLast()).replacingOccurrences(of: String(repeating: first, count: 2), with: String(first))
        }
        if last.count >= 2, last.first == "[" { return String(last.dropFirst().dropLast()) }
        return last
    }

    /// Reads a CREATE TRIGGER statement. When it can't be read, the body is the whole statement.
    static func parseTrigger(name: String, table: String, sql: String) -> Trigger {
        guard let match = triggerPattern.firstMatch(in: sql, range: NSRange(sql.startIndex..., in: sql)) else {
            return Trigger(name: name, table: table, timing: "", event: "", columns: "", forEachRow: false, when: "",
                           body: sql.trimmingCharacters(in: .whitespacesAndNewlines), writes: [], sql: sql)
        }
        let timing = group(match, 1, in: sql).map { spaces($0.uppercased()) } ?? "BEFORE"
        let body = (group(match, 7, in: sql) ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        var writes: [String] = []
        for found in writePattern.matches(in: body, range: NSRange(body.startIndex..., in: body)) {
            guard let target = group(found, 1, in: body) else { continue }
            let plain = unquote(target)
            if !writes.contains(where: { $0.lowercased() == plain.lowercased() }) { writes.append(plain) }
        }
        return Trigger(name: name, table: table, timing: timing, event: (group(match, 2, in: sql) ?? "").uppercased(),
                       columns: group(match, 3, in: sql).map { spaces($0.trimmingCharacters(in: .whitespacesAndNewlines)) } ?? "",
                       forEachRow: group(match, 5, in: sql) != nil,
                       when: group(match, 6, in: sql)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? "", body: body, writes: writes, sql: sql)
    }

    /// The SELECT a view stands for: everything after the first AS in its CREATE VIEW statement.
    static func viewSelect(_ sql: String) -> String {
        guard let range = sql.range(of: #"\bAS\b"#, options: [.regularExpression, .caseInsensitive]) else { return sql }
        return sql[range.upperBound...].trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// Tables, views and triggers as a graph: a view points at what it reads, a trigger at its table and the tables its body writes.
    static func graph(_ reading: Reading, width: Double, height: Double) -> Figure {
        var nodes: [Figures.GraphNode] = []
        var edges: [Figures.GraphEdge] = []
        var names = Set<String>()
        func node(_ id: String, _ label: String, _ group: Int) {
            if names.insert(id).inserted { nodes.append(Figures.GraphNode(id: id, label: label, group: group)) }
        }
        for v in reading.views {
            node(v.name, v.name, 1)
            for t in v.through { node(t, t, 1); edges.append(Figures.GraphEdge(from: v.name, to: t, label: "\(v.name) reads \(t)")) }
            for t in v.reads { node(t, t, 0); edges.append(Figures.GraphEdge(from: v.name, to: t, label: "\(v.name) reads \(t)")) }
        }
        for t in reading.triggers {
            node("trigger:" + t.name, t.name, 2)
            node(t.table, t.table, reading.views.contains { $0.name == t.table } ? 1 : 0)
            edges.append(Figures.GraphEdge(from: "trigger:" + t.name, to: t.table,
                                           label: "\(t.name): \(t.timing) \(t.event) on \(t.table)".trimmingCharacters(in: .whitespaces)))
            for w in t.writes { node(w, w, 0); edges.append(Figures.GraphEdge(from: "trigger:" + t.name, to: w, label: "\(t.name) writes \(w)")) }
        }
        guard !nodes.isEmpty else {
            return Figure(width: width, height: 40, marks: [FigureMark(kind: "Text", x: 12, y: 12, w: 0, h: 0, role: "muted", text: "This file has no triggers or views.")])
        }
        return Figures.graph(nodes, edges, width: width, height: height)
    }

    static func report(_ reading: Reading) -> InsightReport {
        let count = { (timing: String) in reading.triggers.filter { $0.timing == timing }.count }
        let broken = reading.views.filter { !$0.problem.isEmpty }.count
        let facts = ServerFacts.kept([
            ("Triggers", "\(reading.triggers.count)"),
            ("Views", "\(reading.views.count)"),
            ("BEFORE / AFTER / INSTEAD OF", reading.triggers.isEmpty ? "" : "\(count("BEFORE")) / \(count("AFTER")) / \(count("INSTEAD OF"))"),
            ("Views SQLite couldn't prepare", broken > 0 ? "\(broken)" : "")
        ])
        let triggers = SearchHits.table(["Trigger", "Timing", "Event", "Table", "For each row", "When", "Writes", "Body"], reading.triggers.map { t in
            [t.name, t.timing, t.event + (t.columns.isEmpty ? "" : " OF " + t.columns), t.table, t.forEachRow ? "Yes" : "Implied",
             t.when, t.writes.joined(separator: ", "), spaces(t.body)]
        })
        let views = SearchHits.table(["View", "Reads tables", "Through views", "Definition", "Problem"], reading.views.map { v in
            [v.name, v.reads.joined(separator: ", "), v.through.joined(separator: ", "), spaces(v.select), v.problem]
        })
        return InsightReport(facts: facts, figure: graph(reading, width: 860, height: 300),
                             caption: reading.triggers.isEmpty && reading.views.isEmpty ? ""
                                : "Tables are green, views blue and triggers orange. A view points at the tables it reads; a trigger at the table it fires on and any tables its body writes.",
                             sections: [
            InsightSection(title: "Triggers", note: reading.triggers.isEmpty ? "This file has no triggers."
                           : "Each trigger's timing (BEFORE unless it says otherwise), the event and table that fire it, its WHEN condition and its body. SQLite triggers always run for each row.", table: triggers),
            InsightSection(title: "Views", note: reading.views.isEmpty ? "This file has no views."
                           : "Each view's SELECT and the tables it reads, as SQLite reported them while preparing a read of the view.", table: views)
        ])
    }
}
