import SwiftUI

struct RowEditorRequest: Identifiable {
    let change: RowChange
    let columns: [RowEditorColumn]
    let original: [String: String]
    var id: UUID { change.id }
}

struct RowEditor: View {
    private enum Mode: String, Hashable { case omit, null, value }
    private struct Field: Identifiable {
        let column: RowEditorColumn
        let original: String?
        var mode = Mode.omit
        var text: String
        var id: String { column.name }
    }

    let request: RowEditorRequest
    let stage: (RowChange) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var fields: [Field]
    @State private var error = ""

    init(request: RowEditorRequest, stage: @escaping (RowChange) -> Void) {
        self.request = request
        self.stage = stage
        _fields = State(initialValue: request.columns.map { column in
            let original = request.original[column.name]
            return Field(column: column, original: original, text: original ?? "")
        })
    }

    var body: some View {
        let change = request.change
        return VStack(alignment: .leading, spacing: 12) {
            Text("\(change.kind.rawValue) · \(change.relation.qualified)").font(.title2.bold())
            Text("Stage this change for review before writing it to PostgreSQL.").foregroundStyle(.secondary)
            if fields.isEmpty {
                Text(change.kind == .insert ? "The row will use the table's defaults." :
                        "This table has no editable columns outside its primary key.").foregroundStyle(.secondary)
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 12) {
                        ForEach($fields) { $field in
                            VStack(alignment: .leading, spacing: 6) {
                                HStack {
                                    Text(field.column.name).font(.headline)
                                    Text(field.column.type).font(.caption.monospaced()).foregroundStyle(.secondary)
                                    if !field.column.nullable { Text("Required").font(.caption) }
                                    if field.column.hasDefault { Text("Has a default").font(.caption) }
                                }
                                HStack {
                                    Picker("\(field.column.name) input mode", selection: $field.mode) {
                                        Text(change.kind == .insert ? "Use default" : "Keep original").tag(Mode.omit)
                                        if field.column.nullable { Text("SQL NULL").tag(Mode.null) }
                                        Text("Set value").tag(Mode.value)
                                    }.labelsHidden().frame(width: 135)
                                    TextField(field.original == nil && change.kind == .update ? "SQL NULL" : field.column.type,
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
                Button("Stage \(change.kind.rawValue.lowercased())") { submit() }
                    .keyboardShortcut(.defaultAction).disabled(change.kind == .update && fields.isEmpty)
            }
        }.padding(18).frame(minWidth: 580)
    }

    private func submit() {
        var change = request.change
        let values = fields.compactMap { field -> RowFieldValue? in
            guard field.mode != .omit else { return nil }
            let text = field.mode == .null ? nil : field.text
            guard change.kind == .insert || text != field.original else { return nil }
            return RowFieldValue(name: field.column.name, text: text)
        }
        if change.kind == .update && values.isEmpty {
            error = "There are no changed column values to stage."
            return
        }
        change.textValues = values
        stage(change)
        dismiss()
    }
}
