import AppKit
import SwiftUI

struct InspectedCell: Identifiable {
    let id = UUID()
    let column: String
    let value: String?
    let formattedJSON: String?

    init(column: String, value: String?) {
        self.column = column
        self.value = value
        formattedJSON = value.flatMap(CellJSONPreview.format)
    }
}

struct CellInspector: View {
    let cell: InspectedCell
    let copy: (String) -> Void
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text(cell.column).font(.headline)
            if let raw = cell.value {
                if let formatted = cell.formattedJSON {
                    DisclosureGroup("Formatted JSON") {
                        ScrollView { Text(formatted).font(.system(.body, design: .monospaced)).textSelection(.enabled) }
                            .frame(maxHeight: 180)
                    }
                }
                ScrollView([.vertical, .horizontal]) {
                    Text(raw).font(.system(.body, design: .monospaced)).textSelection(.enabled)
                        .frame(maxWidth: .infinity, alignment: .topLeading)
                }.accessibilityLabel("Cell value")
            } else {
                Text("SQL NULL").frame(maxHeight: .infinity, alignment: .topLeading)
            }
            HStack {
                Spacer()
                if let raw = cell.value { Button("Copy value") { copy(raw) } }
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction)
            }
        }.padding(18).frame(width: 560, height: 370)
    }
}

struct SqlResultTable: View {
    let output: QueryResult
    var options: Binding<ResultGridOptions>? = nil
    /// The checked rows; a caller that stages row edits passes a binding to read them.
    var selection: Binding<Set<Int>>? = nil
    @State private var column = 0
    @State private var widths: [Int: CGFloat] = [:]
    @State private var ownSelection: Set<Int> = []
    private var selectedRows: Set<Int> {
        get { selection?.wrappedValue ?? ownSelection }
        nonmutating set {
            if let selection { selection.wrappedValue = newValue } else { ownSelection = newValue }
        }
    }
    @State private var copyFeedback = ""
    @State private var inspectedCell: InspectedCell?
    @Environment(\.trail) private var theme

    private var visibleRows: [Int] {
        options?.wrappedValue.visibleRows(in: output) ?? Array(output.rows.indices)
    }

    var body: some View {
        Group {
            if output.columns.isEmpty {
                Text("Choose a table or run a SELECT query.").font(.trail(13.5)).foregroundStyle(theme.ink3)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                let rows = visibleRows
                VStack(alignment: .leading, spacing: 6) {
                    if let options { resultControls(options, rows: rows) }
                    resultGrid(rows: rows)
                }
            }
        }.onChange(of: output.columns) { _ in
            column = 0
            widths = [:]
            clearSelection()
            options?.wrappedValue = ResultGridOptions()
        }.onChange(of: output.presentationID) { _ in clearSelection() }
            .onChange(of: output.rows) { _ in clearSelection() }
            .onChange(of: output.nullColumns) { _ in clearSelection() }
            .onChange(of: visibleRows) { rows in selectedRows.formIntersection(rows) }
            .onChange(of: selectedRows) { _ in copyFeedback = "" }
            .sheet(item: $inspectedCell) { cell in CellInspector(cell: cell, copy: copyCell) }
    }

    private func resultGrid(rows: [Int]) -> some View {
        ScrollView([.horizontal, .vertical]) {
            LazyVStack(alignment: .leading, spacing: 0) {
                    HStack(spacing: 0) {
                        if options != nil {
                            Color.clear.frame(width: 54, height: 1).accessibilityLabel("Select")
                        }
                        ForEach(output.columns.indices, id: \.self) { index in
                            HStack(spacing: 0) {
                                cell(output.columns[index], header: true)
                                    .frame(maxWidth: .infinity, alignment: .leading)
                                ResultColumnGrip(name: output.columns[index], width: Binding(
                                    get: { widths[index] ?? ResultColumnGrip.initialWidth(output.columns[index]) },
                                    set: { widths[index] = $0 }))
                            }.frame(width: width(index))
                        }
                    }
                    .frame(minHeight: 40)
                    .background(theme.gridHeader)
                    .overlay(alignment: .bottom) { Rectangle().fill(theme.line).frame(height: 1) }
                    ForEach(rows, id: \.self) { row in
                        HStack(spacing: 0) {
                            if options != nil {
                                Toggle("Select row \(row + 1)", isOn: Binding(get: { selectedRows.contains(row) }, set: { selected in
                                    if selected { selectedRows.insert(row) } else { selectedRows.remove(row) }
                                })).toggleStyle(.checkbox).labelsHidden().frame(width: 54)
                            }
                            ForEach(output.columns.indices, id: \.self) { column in
                                let null = output.isNull(row: row, column: column)
                                let value = output.rows[row][column]
                                let inspect = { inspectedCell = InspectedCell(column: output.columns[column], value: null ? nil : value) }
                                cell(null ? "∅" : value, header: false).frame(width: width(column), alignment: .leading)
                                    .contentShape(Rectangle())
                                    .onTapGesture(count: 2, perform: inspect)
                                    .accessibilityAction(named: Text("Inspect cell")) { inspect() }
                                    .contextMenu {
                                        Button("Inspect cell", action: inspect)
                                        Button("Copy cell") { copyCell(null ? "NULL" : value) }
                                        if let options {
                                            Button("Filter to this value") {
                                                self.column = column
                                                options.wrappedValue.filters[column] = null ? "@NULL" : "=" + value
                                            }
                                        }
                                    }
                            }
                        }
                        .frame(minHeight: 40)
                        .background(selectedRows.contains(row) ? theme.selectedRow : Color.clear)
                        .overlay(alignment: .leading) {
                            if selectedRows.contains(row) { Rectangle().fill(theme.ok).frame(width: 3) }
                        }
                        .overlay(alignment: .bottom) { Rectangle().fill(theme.rowLine).frame(height: 1) }
                    }
                }
        }
    }

    private func resultControls(_ options: Binding<ResultGridOptions>, rows: [Int]) -> some View {
        VStack(alignment: .leading, spacing: 5) {
            HStack {
                TextField("Search loaded rows", text: options.search)
                Text("\(rows.count) of \(output.rows.count) loaded").font(.caption).foregroundStyle(.secondary)
                Button("Copy selection") { copySelection(rows) }.disabled(selectedRows.isEmpty)
                Button("Reset view") { options.wrappedValue = ResultGridOptions() }
            }
            .buttonStyle(.trail)
            if !copyFeedback.isEmpty { Text(copyFeedback).font(.caption).foregroundStyle(.secondary) }
            HStack {
                let selected = min(column, output.columns.count - 1)
                Picker("Column", selection: $column) {
                    ForEach(output.columns.indices, id: \.self) { Text(output.columns[$0]).tag($0) }
                }
                TextField("Filter column", text: Binding(get: { options.wrappedValue.filters[selected] ?? "" }, set: {
                    options.wrappedValue.filters[selected] = $0.isEmpty ? nil : $0
                })).help("Use = for an exact match, or @NULL for SQL NULL.")
                Menu("Sort") {
                    Button("Ascending") { options.wrappedValue.sort = .init(column: selected, descending: false) }
                    Button("Descending") { options.wrappedValue.sort = .init(column: selected, descending: true) }
                    Button("Original order") { options.wrappedValue.sort = nil }
                }
            }
        }.textFieldStyle(.roundedBorder)
    }

    private func clearSelection() {
        selectedRows.removeAll()
        copyFeedback = ""
    }

    private func copyCell(_ value: String) {
        NSPasteboard.general.clearContents()
        copyFeedback = NSPasteboard.general.setString(value, forType: .string) ? "Cell value copied." : "Could not copy the cell."
    }

    private func copySelection(_ rows: [Int]) {
        let picked = rows.filter { selectedRows.contains($0) }
        guard !picked.isEmpty else { return }
        NSPasteboard.general.clearContents()
        copyFeedback = NSPasteboard.general.setString(output.clipboardTable(rows: picked), forType: .string) ?
            "Copied \(picked.count.formatted()) \(picked.count == 1 ? "row" : "rows")." : "Could not copy the rows."
    }

    private func cell(_ content: String, header: Bool) -> some View {
        Text(content).font(header ? .trail(13, .bold) : .trailMono(12.5)).foregroundStyle(theme.ink)
            .lineLimit(1).textSelection(.enabled).help(content)
            .padding(.horizontal, 14).padding(.vertical, 5)
    }


    private func width(_ column: Int) -> CGFloat {
        widths[column] ?? ResultColumnGrip.initialWidth(output.columns[column])
    }
}

struct ResultColumnGrip: View {
    let name: String
    @Binding var width: CGFloat
    @State private var start: CGFloat?

    static func initialWidth(_ title: String) -> CGFloat {
        min(260, max(140, CGFloat(title.count * 8 + 70)))
    }

    var body: some View {
        Rectangle().fill(.secondary.opacity(0.40)).frame(width: 1, height: 16)
            .frame(width: 10, height: 26).contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 1, coordinateSpace: .global).onChanged { move in
                if start == nil { start = width }
                if let start { resize(start + move.translation.width) }
            }.onEnded { _ in start = nil })
            .onTapGesture(count: 2) { width = Self.initialWidth(name) }
            .help("Drag to resize. Double-click to reset.")
            .accessibilityLabel("Resize column \(name)")
            .accessibilityValue("\(Int(width)) points")
            .accessibilityAdjustableAction { direction in
                switch direction {
                case .increment: resize(width + 16)
                case .decrement: resize(width - 16)
                @unknown default: break
                }
            }
    }

    private func resize(_ proposed: CGFloat) {
        width = min(800, max(80, proposed))
    }
}
