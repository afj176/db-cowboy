import Foundation

/// One step of a query plan in the order the engine runs it, the same shape for every engine so one view can draw
/// them. Rows and cost are the engine's own estimates and may be missing.
struct PlanStep: Identifiable, Equatable, Sendable {
    var id = 0
    let depth: Int
    let label: String
    let detail: String
    var rows: Double? = nil
    var cost: Double? = nil
    var fullScan = false
    var note = ""
}

/// Turns each engine's own plan output into plan steps.
enum PlanSteps {
    /// MySQL and MariaDB `EXPLAIN FORMAT=JSON`. Tables are reported as scans or lookups by their access type, and
    /// sorts, grouping, unions and subqueries wrap the steps they contain.
    static func mySql(_ json: String) -> [PlanStep] {
        guard let root = try? JSONSerialization.jsonObject(with: Data(json.utf8)) else { return [] }
        var steps: [PlanStep] = []
        walk(root, depth: 0, into: &steps)
        return steps.enumerated().map { index, step in var copy = step; copy.id = index; return copy }
    }

    private static func text(_ object: [String: Any], _ key: String) -> String {
        switch object[key] {
        case let value as String: return value
        case let value as NSNumber: return String(cString: value.objCType) == "c" ? (value.boolValue ? "true" : "false") : value.stringValue
        default: return ""
        }
    }

    private static func number(_ object: [String: Any], _ key: String) -> Double? { Double(text(object, key)) }

    private static func walk(_ node: Any, depth: Int, into steps: inout [PlanStep]) {
        if let list = node as? [Any] {
            for item in list { walk(item, depth: depth, into: &steps) }
            return
        }
        guard let object = node as? [String: Any] else { return }
        for key in object.keys.sorted(by: { order($0) < order($1) }) {
            guard let value = object[key] else { continue }
            let inner = value as? [String: Any] ?? [:]
            switch key {
            case "query_block":
                let cost = (inner["cost_info"] as? [String: Any]).flatMap { number($0, "query_cost") } ?? number(inner, "cost")
                steps.append(PlanStep(depth: depth, label: "Query block \(text(inner, "select_id"))".trimmingCharacters(in: .whitespaces),
                                      detail: "", cost: cost))
                walk(value, depth: depth + 1, into: &steps)
            case "table":
                steps.append(table(inner, depth: depth))
                walk(value, depth: depth + 1, into: &steps)
            case "nested_loop":
                steps.append(PlanStep(depth: depth, label: "Nested loop join", detail: ""))
                walk(value, depth: depth + 1, into: &steps)
            case "ordering_operation", "filesort":
                let filesort = text(inner, "using_filesort") == "true" || key == "filesort"
                steps.append(PlanStep(depth: depth, label: "Sort",
                                      detail: filesort ? "Sorted in memory or on disk (filesort)" : "Read in index order"))
                walk(value, depth: depth + 1, into: &steps)
            case "grouping_operation":
                steps.append(PlanStep(depth: depth, label: "Group",
                                      detail: text(inner, "using_temporary_table") == "true" ? "Uses a temporary table" : ""))
                walk(value, depth: depth + 1, into: &steps)
            case "duplicates_removal":
                steps.append(PlanStep(depth: depth, label: "Remove duplicates", detail: ""))
                walk(value, depth: depth + 1, into: &steps)
            case "temporary_table":
                steps.append(PlanStep(depth: depth, label: "Temporary table", detail: ""))
                walk(value, depth: depth + 1, into: &steps)
            case "union_result":
                steps.append(PlanStep(depth: depth, label: "Union", detail: text(inner, "table_name")))
                walk(value, depth: depth + 1, into: &steps)
            case "materialized_from_subquery":
                steps.append(PlanStep(depth: depth, label: "Materialized subquery", detail: ""))
                walk(value, depth: depth + 1, into: &steps)
            case "attached_subqueries", "optimized_away_subqueries", "subqueries", "query_specifications", "read_sorted_file", "windowing":
                walk(value, depth: depth, into: &steps)
            default:
                break
            }
        }
    }

    /// JSON objects have no order once parsed; this keeps the server's usual nesting order (wrappers before tables).
    private static func order(_ key: String) -> Int {
        ["query_block", "union_result", "ordering_operation", "filesort", "grouping_operation", "duplicates_removal",
         "temporary_table", "read_sorted_file", "windowing", "nested_loop", "table", "materialized_from_subquery",
         "attached_subqueries", "optimized_away_subqueries", "subqueries", "query_specifications"].firstIndex(of: key) ?? 99
    }

    private static func table(_ table: [String: Any], depth: Int) -> PlanStep {
        let access = text(table, "access_type")
        let label: String
        switch access {
        case "ALL": label = "Full table scan"
        case "index": label = "Full index scan"
        case "range": label = "Index range scan"
        case "ref", "eq_ref", "ref_or_null", "const", "system", "unique_subquery", "index_subquery": label = "Index lookup"
        case "fulltext": label = "Full-text search"
        case "index_merge": label = "Index merge"
        case "": label = "Table"
        default: label = access
        }
        let key = text(table, "key")
        let detail = [text(table, "table_name"), key.isEmpty ? "" : "key \(key)"].filter { !$0.isEmpty }.joined(separator: " · ")
        let condition = text(table, "attached_condition")
        return PlanStep(depth: depth, label: label, detail: detail,
                        rows: number(table, "rows_examined_per_scan") ?? number(table, "rows"),
                        cost: (table["cost_info"] as? [String: Any]).flatMap { number($0, "prefix_cost") },
                        fullScan: access == "ALL",
                        note: condition.isEmpty ? "" : "Filter: " + (condition.count > 160 ? String(condition.prefix(160)) + "…" : condition))
    }

    /// SQLite `EXPLAIN QUERY PLAN` rows (id, parent, notused, detail). Parents give the depth; a SCAN without an index
    /// is a full table scan.
    static func sqlite(_ result: QueryResult) -> [PlanStep] {
        guard let id = result.columns.firstIndex(of: "id"), let parent = result.columns.firstIndex(of: "parent"),
              let detail = result.columns.firstIndex(of: "detail") else { return [] }
        var depths: [Int: Int] = [:]
        return result.rows.enumerated().compactMap { index, row in
            guard row.count > max(id, parent, detail), let node = Int(row[id]), let above = Int(row[parent]) else { return nil }
            let level = depths[above].map { $0 + 1 } ?? 0
            depths[node] = level
            var step = sqliteStep(depth: level, detail: row[detail])
            step.id = index
            return step
        }
    }

    static func sqliteStep(depth: Int, detail: String) -> PlanStep {
        let scan = detail.hasPrefix("SCAN ")
        let index = detail.contains(" USING ") && detail.contains("INDEX")
        let label = scan && !index ? "Full table scan"
            : scan ? "Full index scan"
            : detail.hasPrefix("SEARCH ") ? "Index lookup"
            : detail.hasPrefix("USE TEMP B-TREE") ? "Sort with a temporary b-tree"
            : detail.hasPrefix("CO-ROUTINE") ? "Co-routine"
            : detail.hasPrefix("MATERIALIZE") ? "Materialize"
            : detail.hasPrefix("COMPOUND") || detail.contains("UNION") ? "Compound query"
            : detail.contains("SUBQUERY") ? "Subquery"
            : "Step"
        return PlanStep(depth: depth, label: label, detail: detail, fullScan: scan && !index && !detail.contains("VIRTUAL TABLE"))
    }

    /// Plain facts about a plan: which tables are read in full, and how many steps use an index.
    static func summary(_ steps: [PlanStep]) -> [String] {
        var seen = Set<String>()
        let scans = steps.filter(\.fullScan).map { $0.detail.components(separatedBy: " · ")[0] }.filter { seen.insert($0).inserted }
        var lines = [scans.isEmpty ? "No full scans." : "Full scans: \(scans.joined(separator: ", "))."]
        let lookups = steps.filter { $0.label == "Index lookup" || $0.label == "Index range scan" }.count
        if lookups > 0 { lines.append("\(lookups) \(lookups == 1 ? "step uses" : "steps use") an index to find rows.") }
        return lines
    }

    static func check() throws {
        struct Failure: LocalizedError { let errorDescription: String? }
        let sorted = mySql(#"{"query_block":{"select_id":1,"cost_info":{"query_cost":"5.55"},"ordering_operation":{"using_filesort":true,"table":{"table_name":"shipments","access_type":"ALL","rows_examined_per_scan":53,"cost_info":{"prefix_cost":"5.55"},"attached_condition":"(x = 1)"}}}}"#)
        let joined = mySql(#"{"query_block":{"select_id":1,"nested_loop":[{"table":{"table_name":"a","access_type":"ALL","rows":12}},{"table":{"table_name":"b","access_type":"eq_ref","key":"PRIMARY","rows":1}}]}}"#)
        guard sorted.map(\.label) == ["Query block 1", "Sort", "Full table scan"], sorted.map(\.depth) == [0, 1, 2],
              sorted[0].cost == 5.55, sorted[2].rows == 53, sorted[2].fullScan, sorted[2].note.hasPrefix("Filter:"),
              joined.map(\.label) == ["Query block 1", "Nested loop join", "Full table scan", "Index lookup"],
              joined[3].detail == "b · key PRIMARY", joined[3].depth == 2, summary(joined).first == "Full scans: a."
        else { throw Failure(errorDescription: "MySQL and MariaDB plans were not read as steps.") }
        let sqlite = sqlite(QueryResult(columns: ["id", "parent", "notused", "detail"], rows: [
            ["2", "0", "0", "SCAN shipments"], ["5", "2", "0", "SEARCH warehouses USING INTEGER PRIMARY KEY (rowid=?)"],
            ["9", "0", "0", "USE TEMP B-TREE FOR ORDER BY"]]))
        guard sqlite.map(\.label) == ["Full table scan", "Index lookup", "Sort with a temporary b-tree"], sqlite.map(\.depth) == [0, 1, 0],
              sqlite[0].fullScan, !sqlite[1].fullScan
        else { throw Failure(errorDescription: "SQLite plans were not read as steps.") }
    }
}
