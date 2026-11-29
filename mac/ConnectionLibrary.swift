import SwiftUI

struct ConnectionLibrary: View {
    let profiles: [SavedConnection]
    let active: UUID?
    let activeSettings: SavedConnection?
    let connectionFailures: [UUID: String]
    let maySwitch: Bool
    let connect: (UUID, Bool) -> Void
    let disconnect: () -> Void
    let newConnection: () -> Void
    let editConnection: (UUID) -> Void
    let remove: (UUID) -> Void
    let save: (UUID, String, String, Bool, Bool) throws -> Void
    let duplicate: (UUID) throws -> UUID
    @Environment(\.dismiss) private var dismiss
    @FocusState private var searchFocused: Bool
    @State private var search = ""
    @State private var selected: UUID?
    @State private var name = ""
    @State private var tag = ""
    @State private var favorite = false
    @State private var production = false
    @State private var status = ""

    private var matches: [SavedConnection] { SavedConnection.ordered(profiles, matching: search) }
    private var profile: SavedConnection? { matches.first { $0.id == selected } }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Connections").font(.title2.bold())
                Spacer()
                Button("New connection", action: newConnection)
                Button("Done") { dismiss() }.keyboardShortcut(.cancelAction)
            }
            HSplitView {
                VStack(alignment: .leading, spacing: 8) {
                    TextField("Search connections", text: $search).textFieldStyle(.roundedBorder)
                        .focused($searchFocused)
                    if matches.isEmpty {
                        Text(profiles.isEmpty ? "No saved connections." : "No matching connections.")
                            .foregroundStyle(.secondary)
                    }
                    List(matches, selection: $selected) { row in
                        VStack(alignment: .leading, spacing: 3) {
                            Text(row.displayName).fontWeight(.medium).lineLimit(1)
                            Text(row.endpoint).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                        }.tag(row.id)
                    }
                }.frame(minWidth: 265)
                if let profile {
                    let isActive = profile.id == active
                    let current = activeSettings?.matchesSessionSettings(profile) == true
                    VStack(alignment: .leading, spacing: 10) {
                        Text(profile.endpoint).font(.headline).textSelection(.enabled)
                        // Grouped so the stack stays within the 10-child ViewBuilder limit of macOS 13.
                        Group {
                            if isActive { Label("Active connection", systemImage: "checkmark.circle") }
                            if isActive && !current {
                                Text("Saved settings changed. Reconnect to apply them.").font(.caption).foregroundStyle(.secondary)
                            }
                            if let last = profile.lastConnected {
                                Text("Last connected \(last.formatted(date: .abbreviated, time: .shortened))")
                                    .font(.caption).foregroundStyle(.secondary)
                            }
                            if let failure = connectionFailures[profile.id] {
                                Label(failure, systemImage: "exclamationmark.circle").font(.callout).textSelection(.enabled)
                            }
                            if let ssh = profile.ssh {
                                Label("\(ssh.user)@\(ssh.host) : \(ssh.port)", systemImage: "lock.shield")
                                    .font(.caption).textSelection(.enabled)
                            }
                        }
                        TextField("Connection name", text: $name).textFieldStyle(.roundedBorder)
                        TextField("Tag", text: $tag).textFieldStyle(.roundedBorder)
                        Toggle("Favorite", isOn: $favorite)
                        Toggle("Production connection", isOn: $production)
                        HStack {
                            Button("Save details") {
                                do {
                                    try save(profile.id, name, tag, favorite, production)
                                    status = "Connection details saved."
                                } catch { status = error.localizedDescription }
                            }.disabled(name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                            Button("Duplicate") {
                                do {
                                    let id = try duplicate(profile.id)
                                    search = ""
                                    selected = id
                                } catch { status = error.localizedDescription }
                            }
                            Button("Edit endpoint…") { editConnection(profile.id) }
                            Button("Remove…", role: .destructive) { remove(profile.id) }
                        }
                        Spacer()
                        if !status.isEmpty { Text(status).font(.caption).textSelection(.enabled) }
                        HStack {
                            Button(current ? "Open workspace" : isActive ? "Reconnect to apply" : "Connect") {
                                connect(profile.id, false)
                            }.buttonStyle(.borderedProminent).disabled(!current && !maySwitch)
                            if isActive {
                                Menu("Session actions") {
                                    Button("Reconnect with saved settings") { connect(profile.id, true) }
                                    Button("Disconnect active session", action: disconnect)
                                }.disabled(!maySwitch)
                            }
                        }
                    }.padding(.leading, 10).frame(minWidth: 335)
                } else {
                    Text("Select a saved connection.").foregroundStyle(.secondary).frame(minWidth: 335)
                }
            }
        }
        .frame(width: 690, height: 445).padding(16)
        .onAppear {
            selected = matches.first(where: { $0.id == active })?.id ?? matches.first?.id
            loadDetails()
            searchFocused = true
        }
        .onChange(of: selected) { _ in loadDetails() }
        .onChange(of: search) { _ in
            if profile == nil && (selected == nil || !search.isEmpty) { selected = matches.first?.id }
        }
    }

    private func loadDetails() {
        guard let profile else { return }
        name = profile.name
        tag = profile.tag ?? ""
        production = profile.production == true
        favorite = profile.favorite == true
        status = ""
    }
}
