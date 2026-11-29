import SwiftUI

struct WorkspaceCommand {
    let title: String
    let detail: String
    let run: () -> Void

    var searchText: String { "\(title) \(detail)" }
}

struct CommandPalette: View {
    let commands: [WorkspaceCommand]
    let choose: (WorkspaceCommand) -> Void
    @Environment(\.dismiss) private var dismiss
    @FocusState private var searchFocused: Bool
    @State private var query = ""
    @State private var selection: Int?

    private var matches: [Int] {
        CommandSearch.matches(query, entries: commands.map(\.searchText))
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Image(systemName: "magnifyingglass").foregroundStyle(.secondary).accessibilityHidden(true)
                TextField("Search commands, tables, connections, and favorite queries", text: $query)
                    .textFieldStyle(.roundedBorder)
                    .focused($searchFocused)
                    .onSubmit { activate(selection ?? matches.first) }
                    .onMoveCommand { direction in
                        if direction == .down { move(by: 1) }
                        if direction == .up { move(by: -1) }
                    }
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction)
            }
            if matches.isEmpty {
                Text("No matching commands.").foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .center)
            } else {
                ScrollViewReader { scroll in
                    List(selection: $selection) {
                        ForEach(matches, id: \.self) { index in
                            let command = commands[index]
                            VStack(alignment: .leading, spacing: 3) {
                                Text(command.title).fontWeight(.medium)
                                Text(command.detail).font(.caption).foregroundStyle(.secondary)
                            }
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .contentShape(Rectangle())
                            .onTapGesture(count: 2) { activate(index) }
                            .accessibilityAction { activate(index) }
                            .tag(index)
                        }
                    }
                    .onChange(of: selection) { index in
                        if let index { scroll.scrollTo(index) }
                    }
                }
            }
            HStack {
                Text("\(matches.count) results").font(.caption).foregroundStyle(.secondary)
                Spacer()
                Button("Open") { activate(selection ?? matches.first) }
                    .keyboardShortcut(.defaultAction).disabled(matches.isEmpty)
            }
        }
        .padding(16).frame(width: 580, height: 410)
        .onAppear {
            selection = matches.first
            searchFocused = true
        }
        .onChange(of: query) { _ in selection = matches.first }
    }

    private func move(by offset: Int) {
        let rows = matches
        guard !rows.isEmpty else { return }
        let current = selection.flatMap { rows.firstIndex(of: $0) } ?? 0
        selection = rows[min(max(current + offset, 0), rows.count - 1)]
    }

    private func activate(_ selected: Int?) {
        guard let selected, matches.contains(selected) else { return }
        choose(commands[selected])
    }
}
