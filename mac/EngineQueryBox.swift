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

    @ObservedObject private var library = EngineConnectionLibrary.shared
    @State private var selection = NSRange(location: 0, length: 0)
    @State private var naming = false
    @State private var name = ""
    @State private var problem = ""

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            SQLEditor(text: $text, selection: $selection, editable: editable, language: language)
                .frame(height: height)
                .trailPanel()
                .accessibilityLabel("\(language.name) query")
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
