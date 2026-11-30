import AppKit
import SwiftUI

/// The query editor every engine workspace shares: the coloring editor in the engine's own language, recent queries
/// for the connection, and queries saved by name for the engine. ⌘Return runs, through the workspace's Run button.
struct EngineQueryBox: View {
    let engine: EngineKind
    let identity: String?
    let language: QueryLanguage
    @Binding var text: String
    /// Bind values kept with a saved query (AQL); nil for engines without parameters.
    var parameters: Binding<String>?
    var height: CGFloat = 96
    var editable = true
    var report: (String) -> Void = { _ in }
    /// Tables or collections that ⌃Space offers, with the language's keywords.
    var catalog: [EngineCompletion.Item] = []

    @ObservedObject private var library = EngineConnectionLibrary.shared
    @State private var selection = NSRange(location: 0, length: 0)
    @State private var naming = false
    @State private var name = ""
    @State private var problem = ""
    @State private var completion: (start: Int, items: [EngineCompletion.Item])?

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            SQLEditor(text: $text, selection: $selection, editable: editable, language: language)
                .frame(height: height)
                .trailPanel()
                .accessibilityLabel("\(language.name) query")
                .popover(isPresented: Binding(get: { completion != nil }, set: { if !$0 { completion = nil } }), arrowEdge: .bottom) {
                    completionList
                }
                .background {
                    // ⌃Space completes the word at the caret.
                    Button("Complete", action: complete).keyboardShortcut(.space, modifiers: .control).hidden().disabled(!editable)
                }
            HStack(spacing: 8) {
                let recent = identity.map { library.history(engine, identity: $0) } ?? []
                let saved = library.saved(engine)
                Menu("Recent queries") {
                    ForEach(recent) { entry in
                        Button(entry.title) { open(entry.text, entry.parameters) }
                    }
                }
                .disabled(recent.isEmpty || !editable)
                .fixedSize()
                .accessibilityLabel("Recent \(language.name) queries")
                Menu("Saved queries") {
                    ForEach(saved) { entry in
                        Button(entry.name) { open(entry.text, entry.parameters) }
                    }
                    if !saved.isEmpty {
                        Divider()
                        Menu("Delete") {
                            ForEach(saved) { entry in
                                Button(entry.name, role: .destructive) { delete(entry.name) }
                            }
                        }
                    }
                }
                .disabled(saved.isEmpty || !editable)
                .fixedSize()
                .accessibilityLabel("Saved \(language.name) queries")
                Button("Save query…") {
                    name = ""
                    problem = ""
                    naming = true
                }
                .buttonStyle(.trail)
                .disabled(text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || !editable)
                .popover(isPresented: $naming, arrowEdge: .bottom) { namingForm }
                Spacer()
            }
            .controlSize(.small)
            .id(library.queryRevision)
        }
    }

    private var completionList: some View {
        VStack(alignment: .leading, spacing: 2) {
            if let completion, completion.items.isEmpty {
                Text("No matches.").foregroundStyle(.secondary).padding(8)
            }
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    ForEach(completion?.items ?? []) { item in
                        Button { insert(item) } label: {
                            HStack {
                                Text(item.label).font(.trailMono(12.5))
                                Spacer()
                                Text(item.kind).font(.trail(11)).foregroundStyle(.secondary)
                            }
                            .padding(.horizontal, 10).padding(.vertical, 4)
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                    }
                }
            }
            .frame(maxHeight: 280)
        }
        .frame(width: 300)
        .padding(.vertical, 6)
        .accessibilityLabel("Completions")
    }

    private func complete() {
        guard let found = EngineCompletion.complete(text, caret: selection.location, language: language, catalog: catalog) else {
            report("Completion isn't offered inside a string, comment or quoted name.")
            return
        }
        completion = found
    }

    private func insert(_ item: EngineCompletion.Item) {
        guard let start = completion?.start else { return }
        let source = text as NSString
        let end = min(max(start, selection.location), source.length)
        text = source.replacingCharacters(in: NSRange(location: start, length: end - start), with: item.insertion)
        selection = NSRange(location: start + (item.insertion as NSString).length, length: 0)
        completion = nil
    }

    private var namingForm: some View {
        VStack(alignment: .leading, spacing: 8) {
            TextField("Name", text: $name, prompt: Text("Late shipments")).frame(width: 240).onSubmit(save)
            if !problem.isEmpty { Text(problem).font(.trail(12)).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }
            HStack {
                Spacer()
                Button("Save", action: save).keyboardShortcut(.defaultAction)
            }
        }
        .padding(14)
    }

    private func open(_ query: String, _ values: String) {
        text = query
        parameters?.wrappedValue = values
    }

    private func save() {
        let title = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !title.isEmpty else { problem = "Enter a name for the query."; return }
        do {
            try library.save(engine, name: title, text: text, parameters: parameters?.wrappedValue ?? "")
            naming = false
            report("Saved “\(title)”.")
        } catch {
            problem = "The query could not be saved. \(error.localizedDescription)"
        }
    }

    private func delete(_ title: String) {
        do {
            try library.deleteSaved(engine, name: title)
            report("Deleted the saved query “\(title)”.")
        } catch {
            report("The saved query could not be deleted. \(error.localizedDescription)")
        }
    }
}
