import SwiftUI

/// What the Search sheet's next read uses: the picked index, view or column and the words or vector. Changed on the
/// main actor only.
final class SearchInputs: ObservableObject, @unchecked Sendable {
    @Published var targets: [String] = []
    @Published var target = ""
    @Published var text = ""
}

/// Opens each engine's Search sheet: the engine's search and vector indexes, and a search when there's text to run.
struct SearchButton: View {
    let title: String
    let subtitle: String
    let help: String
    let pickerLabel: String
    let prompt: String
    /// Reads the targets and, when the text isn't empty, searches the target (or the first one).
    let load: @Sendable (_ target: String, _ text: String) async throws -> SearchRead
    @StateObject private var inputs = SearchInputs()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("Search", systemImage: "magnifyingglass") }
            .help(help)
            .accessibilityLabel(title)
            .sheet(isPresented: $showing) {
                InsightSheet(title: title, subtitle: subtitle,
                             load: { [load, inputs] in try await Self.read(load, inputs) },
                             tools: { [pickerLabel, prompt] reload in AnyView(SearchTools(inputs: inputs, pickerLabel: pickerLabel, prompt: prompt, reload: reload)) })
            }
    }

    @MainActor
    private static func read(_ load: @Sendable (String, String) async throws -> SearchRead, _ inputs: SearchInputs) async throws -> InsightReport {
        let read = try await load(inputs.target, inputs.text.trimmingCharacters(in: .whitespacesAndNewlines))
        inputs.targets = read.targets
        inputs.target = read.target
        return read.report
    }
}

struct SearchTools: View {
    @ObservedObject var inputs: SearchInputs
    let pickerLabel: String
    let prompt: String
    let reload: () -> Void

    var body: some View {
        HStack(alignment: .bottom, spacing: 10) {
            Picker(pickerLabel, selection: $inputs.target) {
                ForEach(inputs.targets, id: \.self) { Text($0).tag($0) }
            }
            .frame(minWidth: 260)
            .disabled(inputs.targets.isEmpty)
            TextField("Search", text: $inputs.text, prompt: Text(prompt))
                .trailField(mono: true).frame(minWidth: 300)
                .accessibilityLabel("Search text or vector")
                .onSubmit(reload)
            Button("Search", action: reload).buttonStyle(.trailPrimary)
                .disabled(inputs.targets.isEmpty || inputs.text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                .accessibilityLabel("Run the search")
        }
    }
}
