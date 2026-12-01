import SwiftUI

/// The views of reviewed row edits for MySQL, MariaDB and SQLite (README, Row edits): the staging bar above a table's
/// rows, the row editor, and the review sheet that lists each change with the statements it runs. The data lives in
/// EngineChanges.Session; each engine's view loads tables and rows into it and applies it.

/// The bar above a table's rows: the "Enable row edits" toggle, the staging buttons, and the batch summary.
struct EngineChangesBar: View {
    @Binding var enabled: Bool
    let summary: String
    /// Why a staging button is disabled; nil when every button the selection allows is on.
    let note: String?
    let pending: Int
    let canInsert: Bool
    let canEdit: Bool
    let canDelete: Bool
    let busy: Bool
    let insert: () -> Void
    let edit: () -> Void
    let delete: () -> Void
    let discard: () -> Void
    let review: () -> Void
    @State private var confirmingDiscard = false
    @Environment(\.trail) private var theme

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 10) {
                Toggle("Enable row edits", isOn: $enabled).toggleStyle(.switch).disabled(busy)
                    .help("Stage inserts, edits and deletes for this table; nothing is written until you review and apply them.")
                Spacer()
                Button("Insert row", action: insert).disabled(!canInsert || busy)
                Button("Edit selected row", action: edit).disabled(!canEdit || busy)
                Button("Delete selected rows", action: delete).disabled(!canDelete || busy)
            }
            if let note {
                Text(note).font(.trail(12)).foregroundStyle(theme.ink3).fixedSize(horizontal: false, vertical: true)
            }
            HStack(spacing: 10) {
                Image(systemName: pending == 0 ? "info.circle" : "tray.full").foregroundStyle(theme.ink2).accessibilityHidden(true)
                Text(summary).font(.trail(13).monospacedDigit()).foregroundStyle(theme.ink)
                Spacer()
                Button("Discard") { confirmingDiscard = true }.disabled(pending == 0 || busy)
                Button(enabled ? "Review and apply" : "Review changes", action: review).buttonStyle(.trailPrimary).disabled(pending == 0 || busy)
            }
        }
        .buttonStyle(.trail)
        .padding(.horizontal, 14)
        .padding(.vertical, 10)
        .background(RoundedRectangle(cornerRadius: 12).fill(pending == 0 ? theme.track : theme.warningFill))
        .overlay(RoundedRectangle(cornerRadius: 12).strokeBorder(pending == 0 ? theme.line : theme.warningBorder, lineWidth: 1))
        .alert("Discard staged changes?", isPresented: $confirmingDiscard) {
            Button("Cancel", role: .cancel) {}
            Button("Discard", role: .destructive, action: discard)
        } message: {
            Text("Discard \(pending) local changes? No database writes have been made.")
        }
    }
}

struct EngineRowEditorRequest: Identifiable {
    let id = UUID()
    let table: EngineChanges.Table
    let kind: EngineChanges.Change.Kind
    var original: [EngineChanges.Field] = []
    var key: [EngineChanges.Cell] = []
}

/// Stages one insert or edit: each column uses its default (or keeps its value), is SQL NULL when nullable, or is set
/// to the text typed here. An edit stages only the columns that changed.
struct EngineRowEditor: View {
    private enum Mode: String, Hashable { case omit, null, value }
    private struct Field: Identifiable {
        let column: EngineChanges.Column
        let original: String?
        var mode: Mode
        var text: String
        var id: String { column.name }
    }

    let request: EngineRowEditorRequest
    let engine: String
    /// How typed values become column values, for an engine that says more than "Stage this change…" (Cassandra, ScyllaDB).
    let note: String?
    /// Stages the change; returns why it couldn't be staged, or nil.
    let stage: (EngineChanges.Change) -> String?
    @Environment(\.dismiss) private var dismiss
    @State private var fields: [Field]
    @State private var error = ""

    /// omitsOptional: an insert starts every nullable column at "Use default" (Cassandra and ScyllaDB leave it unset).
    init(request: EngineRowEditorRequest, engine: String, note: String? = nil, omitsOptional: Bool = false,
         stage: @escaping (EngineChanges.Change) -> String?) {
        self.request = request
        self.engine = engine
        self.note = note
        self.stage = stage
        let insert = request.kind == .insert
        // An edit can't change the key that finds its row.
        let settable = request.table.assignable.filter { insert || !request.table.key.contains($0.name) }
        _fields = State(initialValue: settable.map { column in
            let original = request.original.first { $0.name == column.name }?.value
            let text = original?.editText
            // A required column without a default needs a value to insert.
            let mode: Mode = insert && !column.hasDefault && !(omitsOptional && column.nullable) ? .value : .omit
            return Field(column: column, original: text, mode: mode, text: text ?? "")
        })
    }

    private var generated: [String] { request.table.columns.filter(\.generated).map(\.name) }

    var body: some View {
        let insert = request.kind == .insert
        return VStack(alignment: .leading, spacing: 12) {
            Text("\(insert ? "Insert" : "Edit") · \(request.table.name)").font(.title2.bold())
            Text("Stage this change for review before writing it to \(engine).").foregroundStyle(.secondary)
            if let note {
                Text(note).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            if !generated.isEmpty {
                Text("Generated columns are computed by the database and can't be set: \(generated.joined(separator: ", ")).")
                    .font(.caption).foregroundStyle(.secondary)
            }
            if fields.isEmpty {
                Text(insert ? "The row will use the table's defaults." : "This table has no columns that can be set.")
                    .foregroundStyle(.secondary)
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 12) {
                        ForEach($fields) { $field in
                            VStack(alignment: .leading, spacing: 6) {
                                HStack {
                                    Text(field.column.name).font(.headline)
                                    Text(field.column.type).font(.caption.monospaced()).foregroundStyle(.secondary)
                                    ForEach(field.column.notes, id: \.self) { note in Text(note).font(.caption) }
                                }
                                HStack {
                                    Picker("\(field.column.name) input mode", selection: $field.mode) {
                                        Text(insert ? "Use default" : "Keep original").tag(Mode.omit)
                                        if field.column.nullable { Text("SQL NULL").tag(Mode.null) }
                                        Text("Set value").tag(Mode.value)
                                    }.labelsHidden().frame(width: 135)
                                    TextField(field.original == nil && !insert ? "SQL NULL" : field.column.type,
                                              text: $field.text, axis: .vertical)
                                        .font(.system(.body, design: .monospaced)).textFieldStyle(.roundedBorder)
                                        .lineLimit(1...4).disabled(field.mode != .value)
                                        .accessibilityLabel("\(field.column.name) value")
                                }
                            }
                            Divider()
                        }
                    }.padding(.trailing, 10)
                }.frame(minHeight: 180, idealHeight: 400, maxHeight: 490)
            }
            if !error.isEmpty { Text(error).foregroundStyle(.red) }
            HStack {
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                Spacer()
                Button(insert ? "Stage insert" : "Stage edit") { submit() }
                    .keyboardShortcut(.defaultAction).disabled(!insert && fields.isEmpty)
            }
        }.padding(18).frame(minWidth: 580)
    }

    private func submit() {
        let insert = request.kind == .insert
        var values: [EngineChanges.Value] = []
        for field in fields where field.mode != .omit {
            let text = field.mode == .null ? nil : field.text
            // An edit stages only what changed.
            if !insert && text == field.original { continue }
            values.append(EngineChanges.Value(name: field.column.name, text: text))
        }
        if !insert && values.isEmpty {
            error = "There are no changed column values to stage."
            return
        }
        let change = EngineChanges.Change(table: request.table.name, kind: request.kind, values: values,
                                          original: request.original, key: request.key)
        if let problem = stage(change) {
            error = problem
            return
        }
        dismiss()
    }
}

/// Lists the batch for review: each change's old → new values, its original row and the exact statements with their
/// parameter values; a change can be removed, and the batch applied in one transaction.
struct EngineChangeReview: View {
    @Binding var session: EngineChanges.Session
    /// host:port/database or the file path.
    let connection: String
    let production: Bool
    let engine: String
    let statements: (EngineChanges.Change, EngineChanges.Table) throws -> [EngineChanges.Statement]
    let apply: () -> Void
    /// Engines that apply change by change (Cassandra, ScyllaDB): how applying is described, and each change's values and
    /// original row as the engine writes them. nil keeps the one-transaction wording and the values as staged.
    var guidance: String? = nil
    var describeValues: ((EngineChanges.Change, EngineChanges.Table) -> String)? = nil
    var describeOriginal: ((EngineChanges.Change, EngineChanges.Table) -> String)? = nil
    @Environment(\.dismiss) private var dismiss
    @State private var selected: UUID?
    @State private var confirmingDiscard = false

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Review changes").font(.title2.bold())
            HStack(spacing: 10) {
                Text(connection).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                if production {
                    Label("Production connection", systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange)
                }
            }
            Text(session.summary).font(.callout.monospacedDigit())
            Text(session.enabled ? applyText : "You can inspect or remove staged changes. Close this review and turn on Enable row edits to apply them.")
                .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            HStack(alignment: .top, spacing: 12) {
                List(selection: $selected) {
                    ForEach(Array(session.changes.enumerated()), id: \.element.id) { index, change in
                        Text("\(index + 1). \(change.caption)").tag(change.id)
                    }
                }
                .frame(width: 230)
                .accessibilityLabel("Staged changes")
                detail.frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            }
            .frame(minHeight: 300)
            HStack {
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction)
                Button("Discard", role: .destructive) { confirmingDiscard = true }.disabled(session.isEmpty)
                Spacer()
                Button(EngineChanges.Session.applyTitle(session.changes.count)) {
                    dismiss()
                    apply()
                }
                .keyboardShortcut(.defaultAction)
                .disabled(session.applyNote != nil)
            }
        }
        .padding(18)
        .frame(minWidth: 760, minHeight: 520)
        .onAppear { selected = session.changes.first?.id }
        .alert("Discard staged changes?", isPresented: $confirmingDiscard) {
            Button("Cancel", role: .cancel) {}
            Button("Discard", role: .destructive) {
                session.discard()
                dismiss()
            }
        } message: {
            Text("Discard \(session.changes.count) local changes? No database writes have been made.")
        }
    }

    @ViewBuilder private var detail: some View {
        if let change = session.changes.first(where: { $0.id == selected }) {
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    Text(change.caption).font(.headline)
                    if change.kind != .delete {
                        Text(change.kind == .update ? "Old → new" : "Values").font(.subheadline.bold())
                        Text(valuesText(change)).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                    }
                    if !change.original.isEmpty {
                        DisclosureGroup(change.kind == .delete ? "Row to delete" : "Original row") {
                            Text(originalText(change)).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                                .frame(maxWidth: .infinity, alignment: .leading)
                        }
                    }
                    Text("Statements that will run").font(.subheadline.bold())
                    Text(statementText(change)).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                    Button("Remove change") {
                        session.remove(change.id)
                        selected = session.changes.first?.id
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.trailing, 10)
            }
        } else {
            Text(session.isEmpty ? "No pending changes" : "Select a change to see its statements.").foregroundStyle(.secondary)
        }
    }

    private var applyText: String {
        guidance ?? "\(engine) applies this batch in one transaction. If any change doesn't match exactly one row, the entire batch is rolled back."
    }

    private func valuesText(_ change: EngineChanges.Change) -> String {
        guard let describeValues, let table = session.tables[change.table] else { return change.reviewValues }
        return describeValues(change, table)
    }

    private func originalText(_ change: EngineChanges.Change) -> String {
        guard let describeOriginal, let table = session.tables[change.table] else { return change.reviewOriginal }
        return describeOriginal(change, table)
    }

    private func statementText(_ change: EngineChanges.Change) -> String {
        guard let table = session.tables[change.table] else { return "The table for this change is missing." }
        do { return try statements(change, table).map(\.review).joined(separator: "\n\n") }
        catch { return error.localizedDescription }
    }
}
