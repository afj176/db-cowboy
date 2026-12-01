import Foundation

/// Reviewed row edits for the engines other than PostgreSQL (README, Row edits): a table's inserts, edits and deletes are
/// staged here, listed for review with the exact statements that will run, and applied by the engine's workspace in one
/// transaction. The model holds no connection; MySqlWorkspace and SqliteWorkspace read tables and rows into it and write
/// a batch out of it.
enum EngineChanges {
    struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ message: String) { errorDescription = message }
    }

    /// A value as the engine read it. MySQL and MariaDB values are server text (binary columns as hex); SQLite values
    /// keep their storage class so a comparison binds the same type it read.
    enum Cell: Sendable, Equatable {
        case null
        case text(String)
        case integer(Int64)
        case real(Double)
        case blob([UInt8])

        var isNull: Bool { self == .null }

        /// The value as an editor starts from it: nil for NULL, a blob as hex.
        var editText: String? {
            switch self {
            case .null: return nil
            case .text(let text): return text
            case .integer(let number): return String(number)
            case .real(let number): return Self.realText(number)
            case .blob(let bytes): return Self.hex(bytes)
            }
        }

        /// The value as the review shows it: NULL, a quoted string, a number, or X'…' for bytes.
        var display: String {
            switch self {
            case .null: return "NULL"
            case .text(let text): return "'" + text.replacingOccurrences(of: "'", with: "''") + "'"
            case .integer(let number): return String(number)
            case .real(let number): return Self.realText(number)
            case .blob(let bytes): return "X'" + Self.hex(bytes) + "'"
            }
        }

        static func hex(_ bytes: [UInt8]) -> String { bytes.map { String(format: "%02X", $0) }.joined() }

        static func realText(_ number: Double) -> String {
            // The shortest text that reads back as the same double.
            "\(number)"
        }
    }

    struct Column: Sendable, Identifiable, Equatable {
        let name: String
        let type: String
        let nullable: Bool
        let hasDefault: Bool
        var generated = false
        /// MySQL and MariaDB binary columns: compared, shown and entered as hex.
        var binary = false
        var autoIncrement = false
        var id: String { name }

        /// What the editor says about the column, as PostgreSQL's row editor does.
        var notes: [String] {
            var notes: [String] = []
            if generated { notes.append("Generated") }
            if autoIncrement { notes.append("Auto-increment") }
            if !nullable && !generated { notes.append("Required") }
            if hasDefault && !autoIncrement && !generated { notes.append("Has a default") }
            if binary { notes.append("Hexadecimal") }
            return notes
        }
    }

    /// A table as staging sees it: its columns, the key that finds one row, and why it can't be edited when it can't.
    struct Table: Sendable, Equatable {
        let name: String
        let columns: [Column]
        /// The columns that find one row: the primary key, a unique key on NOT NULL columns, or SQLite's rowid.
        let key: [String]
        let keyLabel: String
        /// Why nothing in the table can be staged; nil when inserts can be.
        let readOnly: String?
        /// Why edit and delete can't be staged; nil when they can.
        let keyNote: String?

        var canInsert: Bool { readOnly == nil }
        var canChangeRows: Bool { readOnly == nil && keyNote == nil }
        var assignable: [Column] { columns.filter { !$0.generated } }

        func column(_ name: String) -> Column? { columns.first { $0.name == name } }
    }

    /// A column value an insert or edit assigns; nil text is SQL NULL. A column left out uses its default.
    struct Value: Sendable, Equatable {
        let name: String
        let text: String?
    }

    struct Field: Sendable, Equatable {
        let name: String
        let value: Cell
    }

    struct Change: Identifiable, Sendable {
        enum Kind: String, Sendable { case insert = "Insert", update = "Edit", delete = "Delete" }
        let id = UUID()
        let table: String
        let kind: Kind
        var values: [Value] = []
        /// The whole row as it was re-read by key when the change was staged; empty for an insert.
        var original: [Field] = []
        /// The key's values from that read, in the table's key order.
        var key: [Cell] = []

        func originalValue(_ name: String) -> Cell? { original.first { $0.name == name }?.value }

        /// Old → new for an edit, the assigned values for an insert, nothing for a delete.
        var reviewValues: String {
            if kind == .delete { return "" }
            if values.isEmpty { return "Every column uses its default." }
            return values.map { value in
                let next = value.text.map { Cell.text($0).display } ?? "NULL"
                if kind == .update, let before = originalValue(value.name) { return "\(value.name): \(before.display) → \(next)" }
                return "\(value.name) = \(next)"
            }.joined(separator: "\n")
        }

        var reviewOriginal: String {
            original.map { "\($0.name) = \($0.value.display)" }.joined(separator: "\n")
        }

        var caption: String { "\(kind.rawValue) · \(table)" }
    }

    /// One statement a change runs, with the values bound to its placeholders in order.
    struct Statement: Sendable, Equatable {
        let sql: String
        let parameters: [Cell]

        var review: String {
            guard !parameters.isEmpty else { return sql }
            let bound = parameters.enumerated().map { "\($0.offset + 1): \($0.element.display)" }
            return sql + "\n" + bound.joined(separator: "\n")
        }
    }

    /// The staging state of one workspace: the "Enable row edits" toggle, the batch and the tables it touches. It is
    /// reset when the connection or file changes; the toggle also turns off whenever a table opens.
    struct Session: Sendable {
        static let limit = 1_000
        var enabled = false
        private(set) var changes: [Change] = []
        private(set) var tables: [String: Table] = [:]

        var isEmpty: Bool { changes.isEmpty }

        mutating func reset() {
            enabled = false
            changes = []
            tables = [:]
        }

        mutating func discard() {
            changes = []
            tables = [:]
        }

        mutating func remove(_ id: UUID) {
            changes.removeAll { $0.id == id }
            let used = Set(changes.map(\.table))
            tables = tables.filter { used.contains($0.key) }
        }

        func isPending(table: String, key: [Cell]) -> Bool {
            changes.contains { $0.kind != .insert && $0.table == table && $0.key == key }
        }

        /// Adds a change after checking it against the table: editable, keyed for edit and delete, assignable columns,
        /// NOT NULL columns, one pending change per row and at most 1,000 changes.
        mutating func stage(_ change: Change, in table: Table) throws {
            guard enabled else { throw Failure("Turn on Enable row edits to stage changes.") }
            guard change.table == table.name else { throw Failure("The change names a different table.") }
            if let reason = table.readOnly { throw Failure(reason) }
            if change.kind != .insert {
                if let reason = table.keyNote { throw Failure(reason) }
                guard change.key.count == table.key.count, !change.original.isEmpty else {
                    throw Failure("The row's key wasn't read, so the change can't be staged.")
                }
                guard !isPending(table: table.name, key: change.key) else {
                    throw Failure("This row already has a pending change.")
                }
            }
            var named = Set<String>()
            for value in change.values {
                guard let column = table.column(value.name) else { throw Failure("\(table.name) has no column \(value.name).") }
                guard named.insert(value.name).inserted else { throw Failure("\(value.name) is assigned twice.") }
                if column.generated { throw Failure("\(value.name) is a generated column, so its value can't be set.") }
                if value.text == nil && !column.nullable { throw Failure("\(value.name) can't be NULL.") }
                if change.kind == .update && table.key.contains(value.name) {
                    throw Failure("\(value.name) is part of the key that finds the row, so an edit can't change it.")
                }
                if column.binary, let text = value.text, !Self.isHex(text) {
                    throw Failure("\(value.name) takes hexadecimal digits, two for each byte.")
                }
            }
            if change.kind == .update && change.values.isEmpty { throw Failure("There are no changed column values to stage.") }
            if change.kind == .delete && !change.values.isEmpty { throw Failure("A delete assigns no values.") }
            guard changes.count < Self.limit else {
                throw Failure("A batch holds at most 1,000 changes. Apply or discard some first.")
            }
            changes.append(change)
            tables[table.name] = table
        }

        /// "3 pending changes · 2 inserts · 1 delete · nothing has been written yet", or "No pending changes".
        var summary: String {
            guard !changes.isEmpty else { return "No pending changes" }
            func count(_ kind: Change.Kind, _ noun: String) -> String {
                let n = changes.filter { $0.kind == kind }.count
                return n == 0 ? "" : " · \(n) \(noun)\(n == 1 ? "" : "s")"
            }
            let total = "\(changes.count) pending change\(changes.count == 1 ? "" : "s")"
            return total + count(.insert, "insert") + count(.update, "edit") + count(.delete, "delete") + " · nothing has been written yet"
        }

        /// Why the batch can't be applied now; nil when it can.
        var applyNote: String? {
            if changes.isEmpty { return "There are no pending changes to apply." }
            if !enabled { return "Turn on Enable row edits to apply the batch." }
            return nil
        }

        static func isHex(_ text: String) -> Bool {
            text.utf8.count % 2 == 0 && text.utf8.allSatisfy { (48...57).contains($0) || (65...70).contains($0) || (97...102).contains($0) }
        }

        static func applyTitle(_ count: Int) -> String { count == 1 ? "Apply 1 change" : "Apply \(count) changes" }
        static func committed(_ count: Int) -> String { count == 1 ? "Committed 1 change" : "Committed \(count) changes" }
    }

    /// A statement that didn't affect exactly one row.
    static func conflict(_ change: Change, matched: Int) -> Failure {
        Failure("\(change.kind.rawValue) on \(change.table) matched \(matched) rows: a row may have changed; the entire batch was rolled back.")
    }

    static func permission(_ table: String, _ detail: String) -> Failure {
        Failure("This account can't write to the table \(table) (\(detail)); the entire batch was rolled back.")
    }

    /// The status when "Enable row edits" turns on: "Row edits on for parcels", with why the table can't be edited.
    static func enabledStatus(_ table: Table) -> String {
        let reason = table.readOnly ?? table.keyNote
        return "Row edits on for \(table.name)" + (reason.map { " · " + $0 } ?? "")
    }

    /// A table whose columns or key changed between staging and apply.
    static func changedTable(_ table: String) -> Failure {
        Failure("\(table) changed since the batch was staged; the entire batch was rolled back. Discard the staged changes and reload the table.")
    }
}
