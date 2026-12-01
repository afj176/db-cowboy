import Foundation

enum ProfilePasswordPolicy: String, CaseIterable {
    case ask = "Ask when connecting"
    case session = "This app session"
    case keychain = "Save in Keychain"
}

struct ProfileCredentialKey: Equatable, Sendable {
    let id: UUID
    var ssh = false
}

struct SavedConnection: Codable, Identifiable, Sendable {
    var id = UUID()
    var name: String
    var address: String
    var production: Bool?
    var rememberPassword: Bool?
    var ssh: SshSettings?
    var favorite: Bool?
    var tag: String?
    var lastConnected: Date?
    var passwordID: UUID?
    var sshSecretID: UUID?
    var startsReadOnly: Bool?
    var keepPasswordForSession: Bool?
    var passwordPolicy: ProfilePasswordPolicy {
        get { rememberPassword == true ? .keychain : keepPasswordForSession == true ? .session : .ask }
        set {
            rememberPassword = newValue == .keychain
            keepPasswordForSession = newValue == .session
        }
    }
    var passwordKey: UUID { passwordID ?? id }
    var sshSecretKey: UUID { sshSecretID ?? id }
    var credentialKeys: [ProfileCredentialKey] {
        var keys: [ProfileCredentialKey] = []
        if rememberPassword == true { keys.append(.init(id: passwordKey)) }
        if ssh?.rememberSecret == true { keys.append(.init(id: sshSecretKey, ssh: true)) }
        return keys
    }
    var displayName: String {
        (favorite == true ? "★ " : "") + name + (production == true ? " · Production" : "")
    }

    var endpoint: String { Database.profileEndpoint(address) }

    func usesRoute(of previous: SavedConnection) -> Bool {
        previous.acceptsRoute(ssh)
    }

    func acceptsRoute(_ route: SshSettings?) -> Bool {
        ssh.map { route?.matchesAuthentication($0) == true } ?? (route == nil)
    }

    func allowsReviewedWrites(on route: SshSettings?) -> Bool {
        startsReadOnly == false && acceptsRoute(route)
    }

    func matchesSessionSettings(_ other: Self) -> Bool {
        id == other.id && address == other.address && ssh == other.ssh &&
        (startsReadOnly != false) == (other.startsReadOnly != false) &&
        passwordPolicy == other.passwordPolicy && passwordKey == other.passwordKey && sshSecretKey == other.sshSecretKey
    }

    static func ordered(_ profiles: [SavedConnection], matching query: String = "") -> [SavedConnection] {
        let terms = query.split(whereSeparator: \.isWhitespace).map(String.init)
        return profiles.filter { profile in
            let summary = [profile.name, profile.endpoint, profile.tag ?? "",
                           profile.production == true ? "Production" : ""].joined(separator: " ")
            return terms.allSatisfy { summary.localizedCaseInsensitiveContains($0) }
        }.sorted { first, second in
            let pinned = first.favorite == true, otherPinned = second.favorite == true
            if pinned != otherPinned { return pinned }
            if first.lastConnected != second.lastConnected {
                return (first.lastConnected ?? .distantPast) > (second.lastConnected ?? .distantPast)
            }
            let name = first.name.localizedCaseInsensitiveCompare(second.name)
            return name == .orderedSame ? first.id.uuidString < second.id.uuidString : name == .orderedAscending
        }
    }

    func duplicate() throws -> SavedConnection {
        var copy = self
        copy.id = UUID()
        copy.name += " copy"
        copy.address = try Database.savedAddress(address)
        copy.passwordPolicy = .ask
        copy.passwordID = nil
        copy.sshSecretID = nil
        copy.ssh?.rememberSecret = false
        copy.favorite = false
        copy.lastConnected = nil
        return copy
    }
}

struct SessionProfilePasswords {
    private struct Entry {
        let address: String
        let route: SshSettings?
        let credential: String
    }

    private var entries: [UUID: Entry] = [:]

    func password(for profile: SavedConnection?, address: String, route: SshSettings?) -> String {
        guard let profile, profile.passwordPolicy == .session, profile.address == address,
              profile.acceptsRoute(route), let entry = entries[profile.id], entry.address == address else { return "" }
        let sameTransport = entry.route.map { route?.matchesAuthentication($0) == true } ?? (route == nil)
        return sameTransport ? entry.credential : ""
    }

    mutating func remember(_ credential: String, for profile: SavedConnection, address: String, route: SshSettings?) {
        guard profile.passwordPolicy == .session, profile.address == address, profile.acceptsRoute(route), !credential.isEmpty else {
            remove(profile.id)
            return
        }
        entries[profile.id] = Entry(address: address, route: route, credential: credential)
    }

    mutating func remove(_ id: UUID) { entries[id] = nil }
}

struct SQLDraft: Codable {
    var title: String
    var sql: String
    var favorite: Bool?
    var charts: [ChartDefinition]?
}

struct SavedSnippet: Codable, Identifiable {
    var id = UUID()
    var name: String
    var sql: String
}

struct QueryLibrary: Codable {
    var snippets: [SavedSnippet] = []
    var closed: [SQLDraft] = []
}

struct VectorBookmark: Codable, Equatable, Sendable {
    let columns: [String]
    let key: String
}

struct VectorRankedSearch: Codable, Equatable, Sendable {
    let seed: VectorBookmark
    let scope: String
    let filter: String
    let metric: VectorMetric
}

struct VectorInvestigation: Codable, Equatable, Identifiable, Sendable {
    var id = UUID()
    var name: String
    let source: [String]
    let scope: String
    let filter: String
    let display: String
    let metric: String
    let focus: VectorBookmark?
    let pin: VectorBookmark?
    var restoreNeighbors: Bool?
    var label: String? = nil
    var colorBy: String? = nil
    var rankedSearch: VectorRankedSearch? = nil
}

struct VectorInvestigations: Codable, Sendable {
    var last: VectorInvestigation?
    var saved: [VectorInvestigation] = []
}

enum WorkspaceOutput: String {
    case query, table, activity
    case vectorLab = "vector-lab"
}

struct SQLWorkspace: Codable {
    var drafts: [SQLDraft]
    var selected: Int
    var nextTitle: Int
    var history: [SQLHistoryEntry]?
    var lastRelation: RelationBookmark?
    var lastOutput: String? = nil

    var preferredOutput: WorkspaceOutput {
        lastOutput.flatMap(WorkspaceOutput.init(rawValue:)) ?? (lastRelation == nil ? .query : .table)
    }
}

struct SQLHistoryEntry: Codable, Identifiable {
    var id = UUID()
    var sql: String
    var timestamp = Date()
    var rows: Int
    var explained: Bool
    var elapsedMilliseconds: Int64? = nil
}

/// A query run against one of the non-PostgreSQL engines. The text and parameters never include a password.
struct EngineQuery: Codable, Identifiable, Equatable, Sendable {
    var id = UUID()
    let engine: String
    let identity: String
    let text: String
    let parameters: String
    var at = Date()
    let rows: Int
    let milliseconds: Int64

    var title: String {
        let line = text.split(whereSeparator: \.isNewline).map { $0.trimmingCharacters(in: .whitespaces) }.joined(separator: " ")
        return line.count > 80 ? String(line.prefix(80)) + "…" : line
    }
}

/// A query saved by name for one engine. Saved queries are shared by that engine's connections.
struct EngineSavedQuery: Codable, Identifiable, Equatable, Sendable {
    var id: String { "\(engine)\u{1}\(name)" }
    let engine: String
    let name: String
    let text: String
    let parameters: String
    var at = Date()
}

struct StoredQueryHistory {
    var profileID: UUID?
    var entries: [SQLHistoryEntry]
}

struct WorkspaceStore: Sendable {
    private let directory: URL
    private static let vectorLock = NSLock()

    init(directory: URL? = nil) {
        self.directory = directory ?? FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Application Support/DB Cowboy", isDirectory: true)
    }

    func profiles() throws -> [SavedConnection] {
        try load([SavedConnection].self, key: "connections") ?? []
    }

    func saveProfiles(_ profiles: [SavedConnection]) throws {
        try save(profiles, key: "connections")
    }

    /// Stage fresh credentials before publishing their IDs, then retire unreferenced credentials.
    func saveProfiles(_ profiles: [SavedConnection], adding credentials: [(ProfileCredentialKey, String)],
                      retiring retired: [ProfileCredentialKey],
                      writeCredential: (ProfileCredentialKey, String) throws -> Void,
                      removeCredential: (ProfileCredentialKey) throws -> Void) throws -> Bool {
        var attempted: [ProfileCredentialKey] = []
        do {
            for (key, value) in credentials {
                attempted.append(key)
                try writeCredential(key, value)
            }
            try saveProfiles(profiles)
        } catch {
            for key in attempted { try? removeCredential(key) }
            throw error
        }
        let referenced = profiles.flatMap(\.credentialKeys)
        var removed = true
        for key in retired where !referenced.contains(key) {
            do { try removeCredential(key) } catch { removed = false }
        }
        return removed
    }

    func workspace(for id: UUID?) throws -> SQLWorkspace? {
        try load(SQLWorkspace.self, key: "workspace-\(id?.uuidString ?? "scratch")")
    }

    func saveWorkspace(_ workspace: SQLWorkspace, for id: UUID?) throws {
        try save(workspace, key: "workspace-\(id?.uuidString ?? "scratch")")
    }

    func otherQueryHistories(excluding active: UUID?) throws -> [StoredQueryHistory] {
        let files: [String]
        do {
            files = try FileManager.default.contentsOfDirectory(atPath: directory.path)
        } catch let error as NSError where error.domain == NSCocoaErrorDomain &&
                    error.code == NSFileReadNoSuchFileError {
            return []
        }
        return try files.sorted().compactMap { name in
            guard name.hasPrefix("workspace-"), name.hasSuffix(".json") else { return nil }
            let key = String(name.dropFirst("workspace-".count).dropLast(".json".count))
            let id = UUID(uuidString: key)
            guard (key == "scratch" || id?.uuidString == key), id != active,
                  let entries = try workspace(for: id)?.history, !entries.isEmpty else { return nil }
            return StoredQueryHistory(profileID: id, entries: entries)
        }
    }

    func clearStoredQueryHistory(for id: UUID?) throws {
        guard var saved = try workspace(for: id), let history = saved.history, !history.isEmpty else { return }
        saved.history = []
        try saveWorkspace(saved, for: id)
    }

    func queryLibrary() throws -> QueryLibrary {
        try load(QueryLibrary.self, key: "query-library") ?? QueryLibrary()
    }

    func saveQueryLibrary(_ library: QueryLibrary) throws {
        try save(library, key: "query-library")
    }

    func engineConnections() throws -> [EngineConnection] {
        try load([EngineConnection].self, key: "engine-connections") ?? []
    }

    func saveEngineConnections(_ connections: [EngineConnection]) throws {
        try save(connections, key: "engine-connections")
    }

    /// Recent SQLite files, newest first (README, SQLite recent files).
    func sqliteRecent() throws -> [SqliteRecentFile] {
        try load([SqliteRecentFile].self, key: "sqlite-recent") ?? []
    }

    func saveSqliteRecent(_ files: [SqliteRecentFile]) throws {
        try save(files, key: "sqlite-recent")
    }

    /// Recent engine queries, newest first. Running the same text again moves it to the top instead of adding a copy.
    func engineHistory() throws -> [EngineQuery] {
        try load([EngineQuery].self, key: "engine-history") ?? []
    }

    /// Adds a query and keeps the 50 newest per engine and connection. A file that can't be read is left as it is.
    func addEngineQuery(_ query: EngineQuery) throws -> [EngineQuery] {
        var list = try engineHistory()
        list.removeAll { $0.engine == query.engine && $0.identity == query.identity && $0.text == query.text && $0.parameters == query.parameters }
        list.insert(query, at: 0)
        var counts: [String: Int] = [:]
        list = list.filter { item in
            let key = "\(item.engine)\u{1}\(item.identity)"
            counts[key, default: 0] += 1
            return counts[key]! <= 50
        }
        list = Array(list.sorted { $0.at > $1.at }.prefix(500))
        try save(list, key: "engine-history")
        return list
    }

    func engineSavedQueries() throws -> [EngineSavedQuery] {
        try load([EngineSavedQuery].self, key: "engine-saved-queries") ?? []
    }

    /// Saves a query under a name, replacing one of the same name for that engine.
    func saveEngineQuery(_ query: EngineSavedQuery) throws {
        var list = try engineSavedQueries()
        list.removeAll { $0.engine == query.engine && $0.name.caseInsensitiveCompare(query.name) == .orderedSame }
        list.append(query)
        try save(list, key: "engine-saved-queries")
    }

    func deleteEngineQuery(engine: String, name: String) throws {
        var list = try engineSavedQueries()
        list.removeAll { $0.engine == engine && $0.name == name }
        try save(list, key: "engine-saved-queries")
    }

    func vectorInvestigations(for id: UUID) throws -> VectorInvestigations {
        try load(VectorInvestigations.self, key: "vectors-\(id.uuidString)") ?? VectorInvestigations()
    }

    func saveVectorInvestigations(_ views: VectorInvestigations, for id: UUID) throws {
        try save(views, key: "vectors-\(id.uuidString)")
    }

    func updateVectorInvestigations(for id: UUID, _ update: (inout VectorInvestigations) -> Void) throws -> VectorInvestigations {
        Self.vectorLock.lock()
        defer { Self.vectorLock.unlock() }
        var views = try vectorInvestigations(for: id)
        update(&views)
        try saveVectorInvestigations(views, for: id)
        return views
    }

    private func load<T: Decodable>(_ type: T.Type, key: String) throws -> T? {
        let file = directory.appendingPathComponent(key).appendingPathExtension("json")
        do {
            return try JSONDecoder().decode(type, from: Data(contentsOf: file))
        } catch let error as NSError where error.domain == NSCocoaErrorDomain
                    && error.code == NSFileReadNoSuchFileError {
            return nil
        }
    }

    private func save<T: Encodable>(_ value: T, key: String) throws {
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true,
                                                attributes: [.posixPermissions: 0o700])
        let file = directory.appendingPathComponent(key).appendingPathExtension("json")
        try JSONEncoder().encode(value).write(to: file, options: .atomic)
        // Drafts and history hold executed SQL; keep them private to this user even if the directory predates 0700.
        try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: file.path)
    }

    static func check() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        let store = WorkspaceStore(directory: directory)
        defer { try? FileManager.default.removeItem(at: directory) }
        guard try store.otherQueryHistories(excluding: nil).isEmpty else {
            throw DatabaseError(message: "A new workspace has saved query history.")
        }
        let original = "postgresql://cowboy:fixture-secret@localhost:5432/outfitters?sslmode=verify-full"
        let safe = try Database.savedAddress(original)
        let ssh = SshSettings(host: "bastion.example", user: "cowboy", keyFile: "/tmp/fixture-key",
                              hostKey: "dbcowboy ssh-ed25519 fixture-key", port: 2222, rememberSecret: true)
        let profile = SavedConnection(name: "Lab", address: safe, production: true, rememberPassword: true, ssh: ssh,
                                      favorite: true, tag: "Ångström", lastConnected: Date(timeIntervalSince1970: 123),
                                      passwordID: UUID(), sshSecretID: UUID(), startsReadOnly: false)
        let second = SavedConnection(name: "Another", address: safe, lastConnected: Date(timeIntervalSince1970: 456))
        try store.saveProfiles([profile, second])
        try checkCredentialCommit(directory: directory, profile: profile)
        let savedVector = VectorInvestigation(name: "Investigation 雪", source: ["public", "records", "embedding"],
            scope: "[null,null,\"fixture\"]", filter: "Filter 雪", display: "Similarity matrix", metric: "L2 distance",
            focus: VectorBookmark(columns: ["id", "tenant"], key: "[14, \"hello\"]"),
            pin: VectorBookmark(columns: ["id", "tenant"], key: "[20, \"hello\"]"), label: "linked:title", colorBy: "row:category",
            rankedSearch: VectorRankedSearch(seed: VectorBookmark(columns: ["id", "tenant"], key: "[26, \"hello\"]"),
                scope: "[null,null,\"fixture\"]", filter: "Ranked 雪", metric: .l2))
        try store.saveVectorInvestigations(VectorInvestigations(last: savedVector, saved: [savedVector]), for: profile.id)
        let chart = ChartDefinition(resultSet: 1, kind: .line, axis: .time,
            category: ChartColumn(name: "day"), measures: [ChartColumn(name: "Value", occurrence: 1)],
            title: "Shipments 雪", unit: "USD", palette: .ocean, legend: false)
        let previous = RelationBookmark(schema: "Route.Archive", name: "Zone.雪", section: .indexes)
        try store.saveWorkspace(SQLWorkspace(drafts: [.init(title: "Query 2", sql: "SELECT '雪';\n", favorite: true, charts: [chart])],
                                             selected: 0, nextTitle: 3,
                                             history: [.init(sql: "SELECT 1", rows: 1, explained: false, elapsedMilliseconds: 38)], lastRelation: previous),
                                for: profile.id)
        try store.saveWorkspace(SQLWorkspace(drafts: [.init(title: "Scratch", sql: "SELECT 5")],
                                             selected: 0, nextTitle: 2,
                                             history: [.init(sql: "SELECT 5", rows: 1, explained: false)]), for: nil)
        try store.saveQueryLibrary(QueryLibrary(snippets: [.init(name: "Shipments", sql: "select * from shipments")],
                                               closed: [.init(title: "Closed tab", sql: "SELECT 9", favorite: true, charts: [chart])]))
        let reopened = WorkspaceStore(directory: directory)
        let profiles = try reopened.profiles()
        let vectors = try reopened.vectorInvestigations(for: profile.id)
        let unrelatedVectors = try reopened.vectorInvestigations(for: second.id)
        guard vectors.last == savedVector, vectors.saved == [savedVector], unrelatedVectors.last == nil, unrelatedVectors.saved.isEmpty else {
            throw DatabaseError(message: "Saved vector investigations did not stay with their profile.")
        }
        let workspace = try reopened.workspace(for: profile.id)
        let unrelated = try reopened.workspace(for: second.id)
        let scratch = try reopened.workspace(for: nil)
        let library = try reopened.queryLibrary()
        let legacy = try JSONDecoder().decode(SQLDraft.self, from: Data(#"{"title":"Old","sql":"SELECT 0"}"#.utf8))
        let copy = try profile.duplicate()
        var changedBastion = ssh
        changedBastion.hostKey = ""
        var session = profile
        session.passwordPolicy = .session
        var sessionPasswords = SessionProfilePasswords()
        sessionPasswords.remember("fixture-password", for: session, address: session.address, route: session.ssh)
        var renamed = session
        renamed.name = "Renamed"
        var relocated = session
        relocated.address += "&application_name=changed"
        var accessChanged = session
        accessChanged.startsReadOnly = !(session.startsReadOnly != false)
        var credentialChanged = profile
        credentialChanged.passwordID = UUID()
        guard session.matchesSessionSettings(renamed), !session.matchesSessionSettings(relocated),
              !session.matchesSessionSettings(accessChanged), !profile.matchesSessionSettings(credentialChanged) else {
            throw DatabaseError(message: "Saved profile changes were misclassified for the active session.")
        }
        guard sessionPasswords.password(for: renamed, address: renamed.address, route: renamed.ssh) == "fixture-password",
              sessionPasswords.password(for: relocated, address: relocated.address, route: relocated.ssh).isEmpty,
              sessionPasswords.password(for: session, address: session.address, route: changedBastion).isEmpty,
              sessionPasswords.password(for: profile, address: profile.address, route: profile.ssh).isEmpty,
              try session.duplicate().passwordPolicy == .ask else {
            throw DatabaseError(message: "Session passwords escaped the original connection profile or route.")
        }
        sessionPasswords.remove(session.id)
        try store.saveProfiles([session])
        let restoredSession = try reopened.profiles().first
        guard sessionPasswords.password(for: session, address: session.address, route: session.ssh).isEmpty,
              restoredSession?.passwordPolicy == .session, restoredSession?.rememberPassword == false,
              SessionProfilePasswords().password(for: restoredSession, address: session.address, route: session.ssh).isEmpty else {
            throw DatabaseError(message: "Session password policy or removal did not round-trip safely.")
        }
        guard copy.id != profile.id, copy.name == "Lab copy", copy.lastConnected == nil,
              copy.favorite == false, copy.rememberPassword == false, copy.ssh?.rememberSecret == false,
              copy.passwordKey == copy.id, profiles.first?.passwordKey == profile.passwordID,
              profiles.last?.passwordKey == second.id,
              copy.sshSecretKey == copy.id, profiles.first?.sshSecretKey == profile.sshSecretID,
              profiles.last?.sshSecretKey == second.id, copy.usesRoute(of: profile),
              !second.usesRoute(of: profile), !profile.acceptsRoute(changedBastion),
              profiles.first?.allowsReviewedWrites(on: ssh) == true,
              profiles.first?.allowsReviewedWrites(on: changedBastion) == false,
              profiles.last?.allowsReviewedWrites(on: nil) == false,
              !Database.profileEndpoint(original).contains("fixture-secret"),
              SavedConnection.ordered([second, profile]).map(\.id) == [profile.id, second.id],
              SavedConnection.ordered(profiles, matching: "ång outfitters").map(\.id) == [profile.id] else {
            throw DatabaseError(message: "Connection library ordering, filtering, or duplication did not match.")
        }
        guard profiles.first?.id == profile.id, profiles.first?.production == true, profiles.first?.rememberPassword == true,
              profiles.first?.ssh == ssh, profiles.last?.ssh == nil,
              profiles.first?.favorite == true, profiles.first?.tag == "Ångström",
              profiles.first?.lastConnected == profile.lastConnected, profiles.last?.lastConnected == second.lastConnected,
              profiles.last?.production == nil, profiles.last?.rememberPassword == nil,
              try Database.urlPassword(original) == "fixture-secret", try Database.urlPassword(safe).isEmpty,
              !safe.contains("fixture-secret"),
              safe.contains("sslmode=verify-full"), workspace?.nextTitle == 3,
              workspace?.drafts.first?.sql == "SELECT '雪';\n", workspace?.drafts.first?.favorite == true,
              workspace?.drafts.first?.charts == [chart], library.closed.first?.charts == [chart],
              workspace?.lastRelation == previous, workspace?.preferredOutput == .table,
              scratch?.lastRelation == nil, scratch?.preferredOutput == .query,
              chart.measures.first?.index(in: ["Value", "day", "Value"]) == 2,
              chart.measures.first?.index(in: ["Value", "day"]) == nil,
              workspace?.history?.first?.sql == "SELECT 1",
              workspace?.history?.first?.elapsedMilliseconds == 38,
              scratch?.history?.first?.elapsedMilliseconds == nil,
              unrelated == nil, scratch?.drafts.first?.sql == "SELECT 5",
              library.snippets.first?.name == "Shipments", library.closed.first?.title == "Closed tab",
              library.closed.first?.favorite == true, legacy.favorite == nil, legacy.charts == nil else {
            throw DatabaseError(message: "Saved connection or SQL workspace did not round-trip.")
        }
        let scratchHistory = try reopened.otherQueryHistories(excluding: profile.id)
        let profileHistory = try reopened.otherQueryHistories(excluding: nil)
        guard scratchHistory.count == 1, scratchHistory.first?.profileID == nil,
              scratchHistory.first?.entries.first?.sql == "SELECT 5", profileHistory.count == 1,
              profileHistory.first?.profileID == profile.id else {
            throw DatabaseError(message: "Cross-connection history lost its workspace scope.")
        }
        try reopened.clearStoredQueryHistory(for: profile.id)
        let cleared = try reopened.workspace(for: profile.id)
        let untouched = try reopened.workspace(for: nil)
        guard cleared?.history?.isEmpty == true, cleared?.drafts.first?.sql == "SELECT '雪';\n",
              untouched?.history?.first?.sql == "SELECT 5", try reopened.otherQueryHistories(excluding: nil).isEmpty else {
            throw DatabaseError(message: "Clearing query history did not preserve drafts and other workspaces.")
        }
        guard var saved = cleared else { throw DatabaseError(message: "The saved workspace is missing.") }
        for output in [WorkspaceOutput.query, .table, .activity, .vectorLab] {
            saved.lastOutput = output.rawValue
            try reopened.saveWorkspace(saved, for: profile.id)
            let persisted = try reopened.workspace(for: profile.id)
            guard persisted?.preferredOutput == output, persisted?.lastRelation == previous else {
                throw DatabaseError(message: "Remembering the workspace destination lost the saved table bookmark.")
            }
        }
    }

    private static func checkCredentialCommit(directory: URL, profile: SavedConnection) throws {
        let store = WorkspaceStore(directory: directory.appendingPathComponent("credential-fixture"))
        try store.saveProfiles([profile])
        let blocked = directory.appendingPathComponent("blocked-credential-fixture")
        try Data().write(to: blocked)
        var replacement = profile
        replacement.sshSecretID = UUID()
        let oldKeys = profile.credentialKeys
        let newKey = ProfileCredentialKey(id: replacement.sshSecretKey, ssh: true)
        var available = oldKeys
        let write: (ProfileCredentialKey, String) -> Void = { key, _ in available.append(key) }
        let remove: (ProfileCredentialKey) -> Void = { key in available.removeAll { $0 == key } }
        do {
            _ = try WorkspaceStore(directory: blocked).saveProfiles([replacement], adding: [(newKey, "new fixture secret")],
                retiring: oldKeys, writeCredential: write, removeCredential: remove)
            throw DatabaseError(message: "Credential commit accepted an invalid profile store path.")
        } catch where !(error is DatabaseError) {}
        guard available == oldKeys, try store.profiles().first?.credentialKeys == oldKeys else {
            throw DatabaseError(message: "A rejected profile write changed the previously saved credentials.")
        }
        let removed = try store.saveProfiles([replacement], adding: [(newKey, "new fixture secret")],
            retiring: oldKeys, writeCredential: write, removeCredential: { key in
                if try store.profiles().first?.sshSecretKey == replacement.sshSecretKey { remove(key) }
            })
        guard removed, available == replacement.credentialKeys else {
            throw DatabaseError(message: "Credential rotation did not preserve referenced keys and retire the old SSH secret.")
        }
        let cleared = try store.saveProfiles([], adding: [], retiring: available, writeCredential: write,
            removeCredential: { key in
                if !key.ssh { throw DatabaseError(message: "Fixture keychain is locked.") }
                remove(key)
            })
        guard !cleared, try store.profiles().isEmpty, available == oldKeys.filter({ !$0.ssh }) else {
            throw DatabaseError(message: "A credential cleanup failure rolled back a committed profile removal.")
        }
    }
}
