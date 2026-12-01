import Foundation

/// JSON columns in a SQLite file (README, SQLite JSON): columns whose text values are JSON, found with json_valid over a
/// sample of rows, and one value at a time drawn as a tree from json_tree. Each node carries its path, ready to use
/// with the ->> operator.
enum SqliteJson {
    /// A column and what its sample held: text values, how many were valid JSON, and how many were objects or arrays.
    struct Column: Sendable, Equatable {
        var table: String, name: String, declaredType: String
        var sampled: Int64, valid: Int64, structured: Int64
        var label: String { "\(table).\(name)" }
    }

    /// One node of json_tree: its id and parent's id, key, JSON type, the value of a scalar, and its full path.
    struct Node: Sendable, Equatable {
        var id: Int64, parent: Int64, key: String, type: String, atom: String, path: String
    }

    struct Reading: Sendable {
        var available = true
        var version = ""
        var columns: [Column] = []
        var chosen: Column?
        /// Which JSON value of the chosen column is shown, counting from 0, and whether there is another after it.
        var position: Int64 = 0
        var moreValues = false
        var nodes: [Node] = []
        var truncated = false
        var valueBytes = 0
    }

    /// Rows read from the top of each table, of which at most `sample` text values are tested.
    static let scan = 1000, sample = 200, nodeLimit = 400

    /// The sampling query for one column; the names are already quoted.
    static func sampleQuery(table: String, column: String) -> String {
        "SELECT count(*), coalesce(sum(json_valid(v)), 0), coalesce(sum(CASE WHEN json_valid(v) THEN json_type(v) IN ('object', 'array') ELSE 0 END), 0) " +
            "FROM (SELECT v FROM (SELECT \(column) AS v FROM main.\(table) LIMIT \(scan)) WHERE typeof(v) = 'text' LIMIT \(sample))"
    }

    /// A column holds JSON when nine in ten sampled text values are valid JSON and at least one is an object or array.
    static func isJson(_ column: Column) -> Bool {
        column.sampled > 0 && column.valid * 10 >= column.sampled * 9 && column.structured > 0
    }

    /// The expression that reads a node's value, such as "payload" ->> '$.items[0].sku'.
    static func extract(_ column: String, _ path: String) -> String {
        "\"" + column.replacingOccurrences(of: "\"", with: "\"\"") + "\" ->> '" + path.replacingOccurrences(of: "'", with: "''") + "'"
    }

    /// The label of a node in the tree: $ for the root, [n] for an array element, the key for a member.
    static func nodeLabel(_ node: Node, _ byId: [Int64: Node]) -> String {
        guard node.parent >= 0, let parent = byId[node.parent] else { return "$" }
        return parent.type == "array" ? "[\(node.key)]" : node.key
    }

    private static func summary(_ node: Node, _ children: Int) -> String {
        switch node.type {
        case "object": return children == 1 ? "{1 member}" : "{\(children) members}"
        case "array": return children == 1 ? "[1 element]" : "[\(children) elements]"
        case "text": return "\"" + (node.atom.count > 60 ? String(node.atom.prefix(60)) + "…" : node.atom) + "\""
        case "true", "false", "null": return node.type
        default: return node.atom
        }
    }

    private static func role(_ type: String) -> String {
        switch type {
        case "object": return Figures.series(0)
        case "array": return Figures.series(1)
        case "text": return Figures.series(2)
        case "integer", "real": return Figures.series(3)
        default: return "muted"
        }
    }

    /// The value as an indented tree in the order json_tree returns it (depth first): one row per node with an elbow
    /// line from its parent, a dot coloured by type, the key and a short value. Each row's key is the node's path.
    static func tree(_ nodes: [Node], width: Double) -> Figure {
        let rowHeight = 22.0, indent = 20.0, left = 6.0
        guard !nodes.isEmpty else {
            return Figure(width: width, height: 30, marks: [FigureMark(kind: "Text", x: 12, y: 8, w: 0, h: 0, role: "muted", text: "Choose a JSON column to draw one of its values.")])
        }
        var byId: [Int64: Node] = [:]
        for node in nodes { byId[node.id] = node }
        var depth: [Int64: Int] = [:], row: [Int64: Int] = [:], children: [Int64: Int] = [:]
        for (i, node) in nodes.enumerated() {
            depth[node.id] = byId[node.parent] != nil ? (depth[node.parent] ?? -1) + 1 : 0
            row[node.id] = i
            children[node.parent, default: 0] += 1
        }
        var marks: [FigureMark] = []
        var widest = 0.0
        for (i, node) in nodes.enumerated() {
            let x = left + Double(depth[node.id] ?? 0) * indent, y = Double(i) * rowHeight
            if let parentRow = row[node.parent] {
                let px = left + Double(depth[node.parent] ?? 0) * indent + 5
                let top = Double(parentRow) * rowHeight + 16
                marks.append(FigureMark(kind: "Line", x: px, y: top, w: 0, h: y + 11 - top, role: "line"))
                marks.append(FigureMark(kind: "Line", x: px, y: y + 11, w: x - px, h: 0, role: "line"))
            }
            let label = nodeLabel(node, byId)
            let value = summary(node, children[node.id] ?? 0)
            let tip = "\(node.path) · \(node.type) · click to copy the ->> expression"
            marks.append(FigureMark(kind: "Dot", x: x, y: y + 6, w: 10, h: 10, role: role(node.type), key: node.path, tip: tip))
            let labelWidth = min(220, 8 + Double(label.count) * 7.2)
            marks.append(FigureMark(kind: "Text", x: x + 16, y: y + 3, w: labelWidth, h: 0, role: "ink", text: label, key: node.path, tip: tip, size: 12, bold: true))
            marks.append(FigureMark(kind: "Text", x: x + 22 + labelWidth, y: y + 3, w: 360, h: 0, role: "muted", text: value, key: node.path, tip: tip, size: 12))
            widest = max(widest, x + 22 + labelWidth + 360)
        }
        return Figure(width: max(width, widest), height: Double(nodes.count) * rowHeight + 4, marks: marks)
    }

    static func report(_ reading: Reading) -> InsightReport {
        let json = reading.columns.filter(isJson)
        var shown = ""
        if let chosen = reading.chosen { shown = "\(chosen.label) · value \(reading.position + 1)" + (reading.moreValues ? "" : " (the last)") }
        let facts = ServerFacts.kept([
            ("JSON in this build", reading.available ? "Yes" : "No"),
            ("Columns sampled", reading.available ? "\(reading.columns.count)" : ""),
            ("JSON columns", reading.available ? "\(json.count)" : ""),
            ("Shown", shown),
            ("Value size", reading.chosen == nil ? "" : Figures.bytes(Double(reading.valueBytes))),
            ("Nodes", reading.chosen == nil ? "" : "\(reading.nodes.count)" + (reading.truncated ? " (the first \(nodeLimit))" : ""))
        ])
        let listed = reading.columns.filter { $0.sampled > 0 && $0.valid > 0 }.sorted {
            isJson($0) != isJson($1) ? isJson($0) : $0.label.localizedCaseInsensitiveCompare($1.label) == .orderedAscending
        }
        let columns = SearchHits.table(["Table", "Column", "Declared type", "Text values sampled", "Valid JSON", "Objects or arrays", "JSON column"], listed.map {
            [$0.table, $0.name, $0.declaredType, "\($0.sampled)", "\($0.valid)", "\($0.structured)", isJson($0) ? "Yes" : "No"]
        })
        let nodes = SearchHits.table(["Path", "Key", "Type", "Value", "Expression"], reading.chosen.map { chosen in
            reading.nodes.map { [$0.path, $0.key, $0.type, $0.atom, extract(chosen.name, $0.path)] }
        } ?? [])
        let caption = !reading.available
            ? "This SQLite build has no JSON functions. They are built in from SQLite 3.38; earlier builds have them only when JSON1 was compiled in."
            : json.isEmpty ? "No column held JSON objects or arrays in the first \(scan) rows of each table."
            : reading.chosen == nil ? "Choose a JSON column to draw one of its values as a tree."
            : "Each node is a key or element of the value: objects are green, arrays blue, text orange, numbers pink. Click a node to copy its ->> expression."
        return InsightReport(facts: facts, figure: reading.chosen == nil ? nil : tree(reading.nodes, width: 860), caption: caption, sections: [
            InsightSection(title: "Nodes", note: reading.chosen == nil ? "Choose a JSON column to list the nodes of one value."
                           : "Every node of the value from json_tree, with the expression that reads it (->> returns SQL text, numbers and NULL; -> returns JSON).", table: nodes),
            InsightSection(title: "JSON columns", note: !reading.available ? "This SQLite build has no JSON functions."
                           : "Columns whose text values are valid JSON in a sample of up to \(sample) text values from the first \(scan) rows of each table. A column counts as JSON when nine in ten sampled values are valid and some are objects or arrays.",
                           table: columns)
        ])
    }
}
