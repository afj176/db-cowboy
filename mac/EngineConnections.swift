import AppKit
import Foundation
import Security
import SwiftUI

/// Saved connections for the non-PostgreSQL engines (README, Saved connections).
enum EngineKind: String, Codable, CaseIterable, Identifiable, Sendable {
    case mongodb, redis, sqlite, mysql, arango, cql

    var id: String { rawValue }

    var title: String {
        switch self {
        case .mongodb: return "MongoDB"
        case .redis: return "Redis"
        case .sqlite: return "SQLite"
        case .mysql: return "MySQL and MariaDB"
        case .arango: return "ArangoDB"
        case .cql: return "Cassandra and ScyllaDB"
        }
    }
}

enum EnginePasswordPolicy: String, Codable, CaseIterable, Identifiable, Sendable {
    case ask, session, system

    var id: String { rawValue }

    var title: String {
        switch self {
        case .ask: return ProfilePasswordPolicy.ask.rawValue
        case .session: return ProfilePasswordPolicy.session.rawValue
        case .system: return ProfilePasswordPolicy.keychain.rawValue
        }
    }
}

struct EngineConnection: Codable, Identifiable, Equatable, Sendable {
    var id = UUID()
    var engine: EngineKind
    var name: String
    var address: String
    var passwordPolicy = EnginePasswordPolicy.ask
    var favorite = false
    var production = false
    var lastConnected: Date?
}

/// Splits the password out of `scheme://user:password@host…` URIs. SQLite addresses are file paths.
enum EngineAddress {
    private static func userInfoBounds(_ uri: String) -> (start: String.Index, at: String.Index)? {
        guard let scheme = uri.range(of: "://") else { return nil }
        let rest = uri[scheme.upperBound...]
        let end = rest.firstIndex(where: { $0 == "/" || $0 == "?" || $0 == "#" }) ?? rest.endIndex
        guard let at = rest[..<end].lastIndex(of: "@") else { return nil }
        return (scheme.upperBound, at)
    }

    static func split(_ uri: String, engine: EngineKind) -> (address: String, password: String) {
        guard engine != .sqlite, let bounds = userInfoBounds(uri),
              let colon = uri[bounds.start..<bounds.at].firstIndex(of: ":") else { return (uri, "") }
        let encoded = String(uri[uri.index(after: colon)..<bounds.at])
        return (String(uri[..<colon]) + String(uri[bounds.at...]), encoded.removingPercentEncoding ?? encoded)
    }

    static func hasCredentials(_ address: String, engine: EngineKind) -> Bool {
        engine != .sqlite && userInfoBounds(address) != nil
    }

    static func withPassword(_ address: String, password: String, engine: EngineKind) -> String {
        guard engine != .sqlite, !password.isEmpty, let bounds = userInfoBounds(address) else { return address }
        let encoded = password.addingPercentEncoding(withAllowedCharacters: .urlPasswordAllowed) ?? password
        return String(address[..<bounds.at]) + ":" + encoded + String(address[bounds.at...])
    }

    static func defaultName(_ address: String, engine: EngineKind) -> String {
        if engine == .sqlite { return URL(fileURLWithPath: address).lastPathComponent }
        var text = Substring(address)
        if let scheme = address.range(of: "://") { text = address[scheme.upperBound...] }
        if let bounds = userInfoBounds(address) { text = address[address.index(after: bounds.at)...] }
        if let query = text.firstIndex(of: "?") { text = text[..<query] }
        return text.isEmpty ? address : String(text)
    }
}

/// Keychain items for saved engine connections, keyed by the connection id.
struct EngineSecrets {
    private func item(_ id: UUID) -> [String: Any] {
        [kSecClass as String: kSecClassGenericPassword,
         kSecAttrService as String: "com.dbcowboy.App.engines",
         kSecAttrAccount as String: id.uuidString]
    }

    func read(_ id: UUID) throws -> String? {
        var query = item(id)
        query[kSecReturnData as String] = true
        query[kSecMatchLimit as String] = kSecMatchLimitOne
        var value: CFTypeRef?
        let status = SecItemCopyMatching(query as CFDictionary, &value)
        if status == errSecItemNotFound { return nil }
        try check(status)
        guard let data = value as? Data, let secret = String(data: data, encoding: .utf8) else {
            throw DatabaseError(message: "The Keychain item does not contain a connection password.")
        }
        return secret
    }

    func write(_ secret: String, for id: UUID) throws {
        let query = item(id)
        let attributes = [kSecValueData as String: Data(secret.utf8)]
        let status = SecItemUpdate(query as CFDictionary, attributes as CFDictionary)
        if status == errSecItemNotFound {
            var newItem = item(id)
            newItem[kSecValueData as String] = Data(secret.utf8)
            newItem[kSecAttrLabel as String] = "DB Cowboy connection password"
            let added = SecItemAdd(newItem as CFDictionary, nil)
            if added == errSecDuplicateItem {
                try check(SecItemUpdate(query as CFDictionary, attributes as CFDictionary))
            } else {
                try check(added)
            }
        } else {
            try check(status)
        }
    }

    func remove(_ id: UUID) throws {
        let status = SecItemDelete(item(id) as CFDictionary)
        if status != errSecItemNotFound { try check(status) }
    }

    private func check(_ status: OSStatus) throws {
        guard status == errSecSuccess else {
            let detail = SecCopyErrorMessageString(status, nil) as String? ?? "OSStatus \(status)"
            throw DatabaseError(message: "macOS Keychain could not access this password. \(detail)")
        }
    }
}

/// The saved-connection list shared by every engine workspace, Home and the rail. Used from the main thread only.
final class EngineConnectionLibrary: ObservableObject {
    static let shared = EngineConnectionLibrary()

    @Published private(set) var connections: [EngineConnection] = []
    @Published private(set) var active: [EngineKind: String] = [:]
    @Published var selected: [EngineKind: UUID] = [:]
    /// A saved connection chosen on Home, the rail or New connection, opened when its workspace appears.
    var pending: [EngineKind: UUID] = [:]
    /// The password typed in New connection for the pending connection, used once instead of asking again.
    var pendingSecret: [EngineKind: String] = [:]
    private(set) var problem = ""
    private var activeSecrets: [EngineKind: String] = [:]
    private var sessionSecrets: [UUID: String] = [:]
    private var store = WorkspaceStore()

    init() { reload() }

    func use(_ store: WorkspaceStore) {
        self.store = store
        reload()
    }

    private func reload() {
        do {
            let loaded = try store.engineConnections()
            if loaded != connections { connections = loaded }
            problem = ""
        } catch {
            if !connections.isEmpty { connections = [] }
            problem = "Saved connections could not be read. \(error.localizedDescription)"
        }
    }

    private func persist(_ updated: [EngineConnection]) throws {
        try store.saveEngineConnections(updated)
        connections = updated
    }

    static func ordered(_ first: EngineConnection, _ second: EngineConnection) -> Bool {
        if first.favorite != second.favorite { return first.favorite }
        let a = first.lastConnected ?? .distantPast, b = second.lastConnected ?? .distantPast
        if a != b { return a > b }
        return first.name.localizedCaseInsensitiveCompare(second.name) == .orderedAscending
    }

    func saved(for engine: EngineKind) -> [EngineConnection] {
        connections.filter { $0.engine == engine }.sorted(by: Self.ordered)
    }

    func recent(limit: Int) -> [EngineConnection] {
        let used = connections.filter { $0.lastConnected != nil }
            .sorted { ($0.lastConnected ?? .distantPast) > ($1.lastConnected ?? .distantPast) }
        return Array(used.prefix(limit))
    }

    func connection(_ id: UUID?) -> EngineConnection? {
        guard let id else { return nil }
        return connections.first { $0.id == id }
    }

    func existing(_ engine: EngineKind, address: String) -> EngineConnection? {
        connections.first { $0.engine == engine && $0.address == address }
    }

    /// The saved name of the connection open in `engine`'s workspace, if its address is saved.
    func activeName(_ engine: EngineKind) -> String? {
        guard let address = active[engine] else { return nil }
        return connections.first { $0.engine == engine && $0.address == address }?.name
    }

    func isProduction(_ engine: EngineKind) -> Bool {
        guard let address = active[engine] else { return false }
        return connections.contains { $0.engine == engine && $0.address == address && $0.production }
    }

    /// The address and password of the last successful connection in this app session.
    func lastConnected(_ engine: EngineKind) -> (address: String, password: String)? {
        guard let address = active[engine] else { return nil }
        return (address, activeSecrets[engine] ?? "")
    }

    func sessionSecret(_ id: UUID) -> String? { sessionSecrets[id] }

    func rememberForSession(_ secret: String, id: UUID) { sessionSecrets[id] = secret }

    /// Called by a workspace after it opens `uri` successfully.
    func recordConnected(_ engine: EngineKind, address uri: String) {
        let parts = EngineAddress.split(uri.trimmingCharacters(in: .whitespacesAndNewlines), engine: engine)
        active[engine] = parts.address
        activeSecrets[engine] = parts.password
        var updated = connections
        var changed = false
        for index in updated.indices where updated[index].engine == engine && updated[index].address == parts.address {
            updated[index].lastConnected = Date()
            changed = true
            if updated[index].passwordPolicy == .session && !parts.password.isEmpty {
                sessionSecrets[updated[index].id] = parts.password
            }
        }
        if let match = updated.first(where: { $0.engine == engine && $0.address == parts.address }),
           connection(selected[engine])?.address != parts.address {
            selected[engine] = match.id
        }
        if changed { try? persist(updated) }
    }

    /// Saves `record`, replacing the saved connection with the same id.
    func save(_ record: EngineConnection) throws {
        var updated = connections
        if let index = updated.firstIndex(where: { $0.id == record.id }) { updated[index] = record }
        else { updated.append(record) }
        try persist(updated)
        selected[record.engine] = record.id
        if record.passwordPolicy != .session { sessionSecrets[record.id] = nil }
    }

    func remove(_ id: UUID) throws {
        try persist(connections.filter { $0.id != id })
        sessionSecrets[id] = nil
        for (engine, value) in selected where value == id { selected[engine] = nil }
    }
}

struct EngineSaveRequest: Identifiable {
    let id = UUID()
    let engine: EngineKind
    let address: String
    let secret: String
    let tested: Bool
    let existing: EngineConnection?
}

/// The "Saved" connections menu in each engine workspace's sidebar footer; it also opens pending connections.
@MainActor
struct EngineConnectionMenu: View {
    private let engine: EngineKind
    private let draft: String
    private let connected: Bool
    private let busy: Bool
    private let report: (String) -> Void
    private let open: (String) -> Void
    @ObservedObject private var library = EngineConnectionLibrary.shared
    @State private var saving: EngineSaveRequest?
    @State private var asking: EngineConnection?
    @State private var askedPassword = ""
    @State private var removing: EngineConnection?

    /// `draft` is the address typed in the workspace; `open` fills the address field and connects.
    init(engine: EngineKind, draft: String, connected: Bool, busy: Bool,
         report: @escaping (String) -> Void, open: @escaping (String) -> Void) {
        self.engine = engine
        self.draft = draft
        self.connected = connected
        self.busy = busy
        self.report = report
        self.open = open
    }

    private var saved: [EngineConnection] { library.saved(for: engine) }

    private var selectedConnection: EngineConnection? { library.connection(library.selected[engine]) }

    var body: some View {
        HStack(spacing: 10) {
            Menu("Saved") {
                if !library.problem.isEmpty { Text(library.problem) }
                if saved.isEmpty { Text("No saved \(engine.title) connections") }
                ForEach(saved) { connection in
                    Button(connection.favorite ? "★ " + connection.name : connection.name) { choose(connection) }
                }
                Divider()
                Button("Save connection…", action: beginSave)
                Button("Remove \(selectedConnection?.name ?? "saved connection")…") { removing = selectedConnection }
                    .disabled(selectedConnection == nil)
            }.trailMenu().disabled(busy).help("Saved \(engine.title) connections")
        }
        .sheet(item: $saving) { request in
            EngineConnectionSaveSheet(request: request) { message in
                saving = nil
                if let message { report(message) }
            }
        }
        .sheet(item: $asking) { connection in askSheet(connection) }
        .alert("Remove saved connection?", isPresented: Binding(get: { removing != nil }, set: {
            if !$0 { removing = nil }
        }), presenting: removing) { connection in
            Button("Cancel", role: .cancel) { removing = nil }
            Button("Remove connection", role: .destructive) { remove(connection) }
        } message: { connection in
            Text("\(connection.name) and its saved password will be removed. The current session stays open.")
        }
        .onAppear(perform: openPending)
    }

    private func askSheet(_ connection: EngineConnection) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Password for \(connection.name)").font(.headline)
            Text(connection.address).font(.system(.caption, design: .monospaced)).foregroundStyle(.secondary)
                .lineLimit(2).textSelection(.enabled)
            SecureField("Password", text: $askedPassword).onSubmit { submitAsked(connection) }
            HStack {
                Spacer()
                Button("Cancel") {
                    askedPassword = ""
                    asking = nil
                }.keyboardShortcut(.cancelAction)
                Button("Connect") { submitAsked(connection) }.keyboardShortcut(.defaultAction)
            }
        }.padding().frame(width: 420)
    }

    private func openPending() {
        guard let id = library.pending[engine] else { return }
        library.pending[engine] = nil
        let typed = library.pendingSecret[engine]
        library.pendingSecret[engine] = nil
        guard let connection = library.connection(id) else { return }
        if let typed, !typed.isEmpty, !busy {
            library.selected[engine] = connection.id
            launch(connection, secret: typed)
        } else {
            choose(connection)
        }

    }

    private func choose(_ connection: EngineConnection) {
        guard !busy else { return }
        library.selected[engine] = connection.id
        if !EngineAddress.hasCredentials(connection.address, engine: engine) {
            launch(connection, secret: "")
        } else if connection.passwordPolicy == .session, let secret = library.sessionSecret(connection.id) {
            launch(connection, secret: secret)
        } else if connection.passwordPolicy == .system {
            let id = connection.id
            Task { @MainActor in
                do {
                    let secret = try await Task.detached { try EngineSecrets().read(id) }.value
                    if let secret {
                        launch(connection, secret: secret)
                    } else {
                        report("The Keychain item for \(connection.name) is missing. Enter its password.")
                        asking = connection
                    }
                } catch {
                    report(error.localizedDescription)
                }
            }
        } else {
            asking = connection
        }
    }

    private func submitAsked(_ connection: EngineConnection) {
        let secret = askedPassword
        askedPassword = ""
        asking = nil
        launch(connection, secret: secret)
    }

    private func launch(_ connection: EngineConnection, secret: String) {
        open(EngineAddress.withPassword(connection.address, password: secret, engine: engine))
    }

    private func beginSave() {
        let typed = draft.trimmingCharacters(in: .whitespacesAndNewlines)
        let address: String, secret: String, tested: Bool
        if !typed.isEmpty {
            let parts = EngineAddress.split(typed, engine: engine)
            address = parts.address
            secret = parts.password
            tested = connected && library.active[engine] == parts.address
        } else if connected, let last = library.lastConnected(engine) {
            address = last.address
            secret = last.password
            tested = true
        } else {
            report("Enter an address or connect first, then save the connection.")
            return
        }
        saving = EngineSaveRequest(engine: engine, address: address, secret: secret, tested: tested,
                                   existing: library.existing(engine, address: address))
    }

    private func remove(_ connection: EngineConnection) {
        removing = nil
        let id = connection.id, name = connection.name
        do {
            try library.remove(id)
        } catch {
            report("Could not remove \(name). \(error.localizedDescription)")
            return
        }
        Task { @MainActor in
            do {
                try await Task.detached { try EngineSecrets().remove(id) }.value
                report("Removed \(name).")
            } catch {
                report("Removed \(name). Its Keychain item could not be removed. \(error.localizedDescription)")
            }
        }
    }
}

@MainActor
private struct EngineConnectionSaveSheet: View {
    private let request: EngineSaveRequest
    private let finish: (String?) -> Void
    @State private var name: String
    @State private var policy: EnginePasswordPolicy
    @State private var favorite: Bool
    @State private var production: Bool
    @State private var working = false
    @State private var problem = ""

    init(request: EngineSaveRequest, finish: @escaping (String?) -> Void) {
        self.request = request
        self.finish = finish
        let existing = request.existing
        _name = State(initialValue: existing?.name ?? EngineAddress.defaultName(request.address, engine: request.engine))
        _policy = State(initialValue: existing?.passwordPolicy ?? .ask)
        _favorite = State(initialValue: existing?.favorite ?? false)
        _production = State(initialValue: existing?.production ?? false)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Save \(request.engine.title) connection").font(.headline)
            Text(request.address).font(.system(.caption, design: .monospaced)).foregroundStyle(.secondary)
                .lineLimit(3).textSelection(.enabled)
            TextField("Connection name", text: $name)
            if request.engine != .sqlite {
                Picker("Password storage", selection: $policy) {
                    ForEach(EnginePasswordPolicy.allCases) { option in
                        Text(option.title).tag(option)
                            .disabled(option == .system && request.secret.isEmpty)
                    }
                }
            }
            Toggle("Favorite", isOn: $favorite)
            Toggle("Production connection", isOn: $production)
            if !request.tested {
                Text("This address has not connected successfully yet. It is saved untested.")
                    .foregroundStyle(.secondary)
            }
            if !problem.isEmpty { Text(problem).foregroundStyle(.secondary).textSelection(.enabled) }
            HStack {
                Spacer()
                Button("Cancel") { finish(nil) }.keyboardShortcut(.cancelAction)
                Button("Save", action: save).keyboardShortcut(.defaultAction)
                    .disabled(name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
            }
        }.padding().frame(width: 450).disabled(working).interactiveDismissDisabled(working)
    }

    private func save() {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty, !working else { return }
        let chosen = request.engine == .sqlite ? EnginePasswordPolicy.ask : policy
        var record = request.existing ?? EngineConnection(engine: request.engine, name: trimmed, address: request.address)
        record.name = trimmed
        record.passwordPolicy = chosen
        record.favorite = favorite
        record.production = production
        if request.tested && record.lastConnected == nil { record.lastConnected = Date() }
        let saved = record
        let id = saved.id, secret = request.secret
        let storesSecret = chosen == .system && !secret.isEmpty
        let fresh = request.existing == nil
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
                finish("Saved \(trimmed).")
            } catch {
                if fresh && storesSecret { _ = Task.detached { try? EngineSecrets().remove(id) } }
                problem = error.localizedDescription
            }
        }
    }
}
