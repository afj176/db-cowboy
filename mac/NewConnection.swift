import AppKit
import SwiftUI

/// A caps-free field label (12.5pt semibold, ink-2) over its control, as in the New connection dialog.
struct TrailLabeled<Content: View>: View {
    private let title: String
    private let content: Content
    @Environment(\.trail) private var theme

    init(_ title: String, @ViewBuilder content: () -> Content) {
        self.title = title
        self.content = content()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(title).font(.trail(12.5, .semibold)).foregroundStyle(theme.ink2)
            content
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}

/// One dialog for every engine: the engine list on the left, the chosen engine's fields on the right.
/// PostgreSQL shows `postgres` (ConnectionEditor); the other engines save through `EngineConnectionLibrary`.
struct NewConnectionSheet<Postgres: View>: View {
    private let picksEngine: Bool
    private let engineOriginal: EngineConnection?
    private let openEngine: (EngineConnection, String) -> Void
    private let postgres: Postgres
    @State private var engine: EngineKind?
    @Environment(\.trail) private var theme

    /// `engine` nil starts on PostgreSQL. `openEngine` opens a saved engine connection with the password typed here.
    init(engine: EngineKind?, picksEngine: Bool, engineOriginal: EngineConnection?,
         openEngine: @escaping (EngineConnection, String) -> Void, @ViewBuilder postgres: () -> Postgres) {
        self.picksEngine = picksEngine
        self.engineOriginal = engineOriginal
        self.openEngine = openEngine
        self.postgres = postgres()
        _engine = State(initialValue: engineOriginal?.engine ?? engine)
    }

    static var choices: [(code: String, title: String, engine: EngineKind?)] {
        [("PG", "PostgreSQL", nil), ("MG", "MongoDB", .mongodb), ("RD", "Redis", .redis), ("SQ", "SQLite", .sqlite),
         ("MY", "MySQL · MariaDB", .mysql), ("AR", "ArangoDB", .arango), ("CQ", "Cassandra · ScyllaDB", .cql)]
    }

    var body: some View {
        HStack(spacing: 0) {
            if picksEngine { enginePicker }
            Group {
                if let engine {
                    EngineConnectionForm(engine: engine, original: engineOriginal, open: openEngine).id(engine)
                } else {
                    postgres
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        }
        .frame(width: picksEngine ? 920 : 690, height: 680)
        .background(theme.inspector)
    }

    private var enginePicker: some View {
        VStack(alignment: .leading, spacing: 2) {
            TrailCaps("Engine").padding(EdgeInsets(top: 4, leading: 10, bottom: 10, trailing: 10))
            ForEach(Array(Self.choices.enumerated()), id: \.offset) { item in
                let active = item.element.engine == engine
                Button { engine = item.element.engine } label: {
                    HStack(spacing: 10) {
                        TrailGlyph(name: item.element.code, engine: item.element.engine, size: 26)
                        Text(item.element.title).font(.trail(13.5, active ? .bold : .semibold)).foregroundStyle(theme.ink)
                            .lineLimit(1)
                        Spacer(minLength: 0)
                    }
                    .padding(.horizontal, 10)
                    .frame(height: 40)
                    .background(RoundedRectangle(cornerRadius: 9).fill(active ? theme.surface : Color.clear))
                    .overlay(alignment: .leading) {
                        if active { Rectangle().fill(theme.accent).frame(width: 3).padding(.vertical, 8) }
                    }
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityAddTraits(active ? AccessibilityTraits.isSelected : [])
            }
            Spacer(minLength: 8)
            RowdyArt(pose: "03-connect", size: 132).frame(maxWidth: .infinity)
        }
        .padding(EdgeInsets(top: 20, leading: 12, bottom: 20, trailing: 12))
        .frame(width: 236)
        .frame(maxHeight: .infinity)
        .background(theme.sunk)
        .overlay(alignment: .trailing) { Rectangle().fill(theme.line).frame(width: 1) }
    }
}

/// New or edit form for MongoDB, Redis, SQLite, MySQL and MariaDB, ArangoDB and Cassandra and ScyllaDB.
/// The connection string and the fields fill each other. Passwords never go into the saved address
/// (README, Saved connections); Keychain or this session keeps them, per the chosen policy.
struct EngineConnectionForm: View {
    private let engine: EngineKind
    private let original: EngineConnection?
    private let open: (EngineConnection, String) -> Void
    @Environment(\.dismiss) private var dismiss
    @Environment(\.trail) private var theme
    @State private var uri: String
    @State private var host = ""
    @State private var port = ""
    @State private var user = ""
    @State private var password = ""
    @State private var database = ""
    @State private var name: String
    @State private var policy: EnginePasswordPolicy
    @State private var production: Bool
    @State private var favorite: Bool
    @State private var working = false
    @State private var problem = ""

    init(engine: EngineKind, original: EngineConnection?, open: @escaping (EngineConnection, String) -> Void) {
        self.engine = engine
        self.original = original
        self.open = open
        _uri = State(initialValue: original?.address ?? "")
        _name = State(initialValue: original?.name ?? "")
        _policy = State(initialValue: original?.passwordPolicy ?? .ask)
        _production = State(initialValue: original?.production ?? false)
        _favorite = State(initialValue: original?.favorite ?? false)
    }

    private var example: String {
        switch engine {
        case .mongodb: return "mongodb://reader@localhost:27017/database"
        case .redis: return "redis://localhost:6379/0"
        case .sqlite: return "~/Documents/database.sqlite"
        case .mysql: return "mysql://reader@localhost:3306/database"
        case .arango: return "http://reader@localhost:8529/database"
        case .cql: return "cassandra://reader@localhost:9042/keyspace"
        }
    }

    private var defaultScheme: String {
        switch engine {
        case .mongodb: return "mongodb"
        case .redis: return "redis"
        case .sqlite: return "file"
        case .mysql: return "mysql"
        case .arango: return "http"
        case .cql: return "cassandra"
        }
    }

    private var databaseLabel: String {
        switch engine {
        case .redis: return "Database number"
        case .cql: return "Keyspace"
        default: return "Database"
        }
    }

    private var listTitle: String {
        switch engine {
        case .mysql: return "MySQL · MariaDB"
        case .cql: return "Cassandra · ScyllaDB"
        default: return engine.title
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            VStack(alignment: .leading, spacing: 6) {
                Text(original.map { "Edit \($0.name)" } ?? "New \(listTitle) connection")
                    .font(.trail(22, .heavy)).tracking(-0.5).foregroundStyle(theme.ink)
                Text(engine == .sqlite ? "Choose a database file. Nothing is saved until you connect." :
                        "Paste a connection string or fill in the fields. Nothing is saved until you connect.")
                    .font(.trail(13.5)).foregroundStyle(theme.ink3)
            }
            .padding(EdgeInsets(top: 24, leading: 28, bottom: 4, trailing: 28))
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    if engine == .sqlite { fileField } else { addressFields }
                    TrailLabeled("Name") {
                        TextField("Name", text: $name, prompt: Text(defaultName)).trailField()
                    }
                    accessRow
                    HStack(spacing: 18) {
                        Toggle("Production", isOn: $production).toggleStyle(.checkbox)
                        Toggle("Favorite", isOn: $favorite).toggleStyle(.checkbox)
                    }
                    .font(.trail(13.5))
                    if !problem.isEmpty {
                        Text(problem).font(.trail(13)).foregroundStyle(theme.warningText).textSelection(.enabled)
                    }
                }
                .padding(EdgeInsets(top: 18, leading: 28, bottom: 18, trailing: 28))
            }
            .disabled(working)
            HStack(spacing: 10) {
                if working { ProgressView().controlSize(.small) }
                Spacer()
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction).buttonStyle(.trail)
                Button("Connect", action: connect).keyboardShortcut(.defaultAction).buttonStyle(.trailPrimary)
                    .disabled(working || uri.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
            }
            .padding(EdgeInsets(top: 18, leading: 28, bottom: 22, trailing: 28))
        }
        .onAppear(perform: parse)
    }

    private var defaultName: String {
        let address = EngineAddress.split(uri.trimmingCharacters(in: .whitespacesAndNewlines), engine: engine).address
        return address.isEmpty ? "\(engine.title) connection" : EngineAddress.defaultName(address, engine: engine)
    }

    private var fileField: some View {
        TrailLabeled("Database file") {
            HStack(spacing: 8) {
                TextField("Database file", text: $uri, prompt: Text(example)).trailField(mono: true)
                Button("Choose…") {
                    let panel = NSOpenPanel()
                    panel.title = "Open SQLite database"
                    panel.canChooseDirectories = false
                    panel.allowsMultipleSelection = false
                    if panel.runModal() == .OK, let path = panel.url?.path { uri = path }
                }
                .buttonStyle(.trail)
            }
        }
    }

    private var addressFields: some View {
        VStack(alignment: .leading, spacing: 16) {
            TrailLabeled("Connection string") {
                TextField("Connection string", text: Binding(get: { uri }, set: { value in
                    uri = value
                    parse()
                }), prompt: Text(example)).trailField(mono: true)
            }
            HStack(alignment: .top, spacing: 12) {
                TrailLabeled("Host") { TextField("Host", text: part($host), prompt: Text("localhost")).trailField() }
                TrailLabeled("Port") { TextField("Port", text: part($port)).trailField() }.frame(width: 120)
            }
            HStack(alignment: .top, spacing: 12) {
                TrailLabeled("User") { TextField("User", text: part($user)).trailField() }
                TrailLabeled("Password") { SecureField("Password", text: part($password)).trailField() }
            }
            TrailLabeled(databaseLabel) { TextField(databaseLabel, text: part($database)).trailField() }
                .frame(maxWidth: 320)
        }
    }

    private var accessRow: some View {
        HStack(alignment: .top, spacing: 16) {
            if engine != .sqlite {
                TrailLabeled("Remember password") {
                    TrailSegmented("Remember password", selection: $policy, segments: [
                        TrailSegment("Keychain", EnginePasswordPolicy.system),
                        TrailSegment("This session", EnginePasswordPolicy.session),
                        TrailSegment("Ask", EnginePasswordPolicy.ask)
                    ])
                }
            }
            TrailLabeled("Opens as") {
                HStack(spacing: 8) {
                    Label("Read-only", systemImage: "lock").font(.trail(13, .semibold)).foregroundStyle(theme.okText)
                        .padding(.horizontal, 12).frame(height: 34)
                        .background(Capsule().fill(theme.okSoft))
                    Text("This edition reads \(engine.title) only.").font(.trail(12)).foregroundStyle(theme.ink3)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
    }

    /// A field binding that rebuilds the connection string when the field changes.
    private func part(_ value: Binding<String>) -> Binding<String> {
        Binding(get: { value.wrappedValue }, set: { text in
            value.wrappedValue = text
            rebuild()
        })
    }

    /// Fills the fields from the connection string when it parses as a URL.
    private func parse() {
        guard engine != .sqlite else { return }
        let text = uri.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let components = URLComponents(string: text), components.scheme != nil else { return }
        host = components.host ?? ""
        port = components.port.map(String.init) ?? ""
        user = components.user ?? ""
        password = components.password ?? ""
        database = String(components.path.drop(while: { $0 == "/" }))
    }

    /// Writes the fields back into the connection string, keeping its scheme and query.
    private func rebuild() {
        let text = uri.trimmingCharacters(in: .whitespacesAndNewlines)
        var components: URLComponents
        if text.isEmpty {
            components = URLComponents()
        } else if let parsed = URLComponents(string: text) {
            components = parsed
        } else {
            problem = "Edit the connection string directly; it has more than one host."
            return
        }
        if components.scheme == nil { components.scheme = defaultScheme }
        components.host = host.isEmpty ? nil : host
        components.port = Int(port)
        components.user = user.isEmpty ? nil : user
        components.password = password.isEmpty ? nil : password
        components.path = database.isEmpty ? "" : "/" + database
        if let rebuilt = components.string { uri = rebuilt }
    }

    private func connect() {
        let full = uri.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !full.isEmpty, !working else { return }
        let target = engine == .sqlite ? (full as NSString).expandingTildeInPath : full
        let parts = EngineAddress.split(target, engine: engine)
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let label = trimmed.isEmpty ? EngineAddress.defaultName(parts.address, engine: engine) : trimmed
        let chosen = engine == .sqlite ? EnginePasswordPolicy.ask : policy
        let secret = parts.password
        if chosen == .system && secret.isEmpty && original == nil && EngineAddress.hasCredentials(parts.address, engine: engine) {
            problem = "Enter the password to keep it in Keychain, or choose This session or Ask."
            return
        }
        let library = EngineConnectionLibrary.shared
        var record = original ?? library.existing(engine, address: parts.address)
            ?? EngineConnection(engine: engine, name: label, address: parts.address)
        record.name = label
        record.address = parts.address
        record.passwordPolicy = chosen
        record.production = production
        record.favorite = favorite
        let saved = record
        let id = saved.id
        let storesSecret = chosen == .system && !secret.isEmpty
        let keepsExisting = chosen == .system && secret.isEmpty
        working = true
        problem = ""
        Task { @MainActor in
            defer { working = false }
            do {
                try await Task.detached {
                    if storesSecret { try EngineSecrets().write(secret, for: id) }
                    else if !keepsExisting { try EngineSecrets().remove(id) }
                }.value
                try EngineConnectionLibrary.shared.save(saved)
                if chosen == .session && !secret.isEmpty { EngineConnectionLibrary.shared.rememberForSession(secret, id: id) }
                dismiss()
                open(saved, secret)
            } catch {
                problem = error.localizedDescription
            }
        }
    }
}
