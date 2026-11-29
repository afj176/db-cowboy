import AppKit
import SwiftUI
import UniformTypeIdentifiers

@main
enum DBCowboy {
    @MainActor
    static func main() async {
        let command = CommandLine.arguments.dropFirst().first
        if command == "--startup-check" {
            do { NativeStartupCheck.active = try NativeStartupCheck() }
            catch {
                FileHandle.standardError.write(Data(("Could not create startup fixture: " + error.localizedDescription + "\n").utf8))
                exit(EXIT_FAILURE)
            }
        }
        if ["--check", "--check-mongo", "--check-redis", "--check-sqlite", "--check-mysql", "--check-arango", "--check-cql"].contains(command ?? "") {
            do {
                if command == "--check" {
                    try Database.check()
                    try WorkspaceStore.check()
                    try ResultChartModel.check()
                    try ResultChartSVG.check()
                    try SQLLanguage.check()
                    guard CellJSONPreview.check() else {
                        throw DatabaseError(message: "JSON cell previews changed a token or accepted invalid JSON.")
                    }
                    try CommandSearch.check()
                    try ExtensionGuide.check()
                    try VectorLens.check()
                    try ProfilePasswords.checkFixture()
                }
                if command == "--check-redis" {
                    try await RedisWorkspace.check { RedisNetwork($0) }
                } else if command == "--check-sqlite" {
                    try SqliteWorkspace.check()
                } else if command == "--check-mysql" {
                    try MySqlWorkspace.check()
                } else if command == "--check-arango" {
                    try await ArangoWorkspace.check()
                } else if command == "--check-cql" {
                    try CqlWorkspace.check()
                } else if command == "--check-mongo" {
                    try MongoWorkspace.check()
                }
                exit(EXIT_SUCCESS)
            } catch {
                FileHandle.standardError.write(Data((error.localizedDescription + "\n").utf8))
                exit(EXIT_FAILURE)
            }
        }
        CowboyScene.main()
    }
}

@MainActor
final class EngineStartupProbe {
    struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ description: String) { errorDescription = description }
    }

    let address: String
    private(set) var outcome: Result<Void, Error>?

    init(address: String) { self.address = address }

    init?(variable: String, schemes: Set<String>, path: String, users: Set<String> = ["cowboy_reader"]) throws {
        guard let address = ProcessInfo.processInfo.environment[variable] else { return nil }
        guard let uri = URLComponents(string: address), let scheme = uri.scheme, schemes.contains(scheme), uri.host == "127.0.0.1",
              uri.port != nil, uri.path == path, let user = uri.user, users.contains(user), uri.password?.isEmpty == false,
              uri.query == nil, uri.fragment == nil else {
            throw Failure("\(variable) must use its dedicated loopback fixture reader and database.")
        }
        self.address = address
    }

    func run(_ check: @MainActor () async throws -> Void) async {
        do { try await check(); outcome = .success(()) }
        catch { outcome = .failure(error) }
    }

    func wait(_ checkpoint: String, until ready: @MainActor () -> Bool) async throws {
        for _ in 0..<200 {
            try Task.checkCancellation()
            if ready() { return }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        throw Failure("The fixture stopped at \(checkpoint).")
    }
}

@MainActor
private final class NativeStartupCheck {
    static var active: NativeStartupCheck?
    static let title = "Survey Office startup fixture"
    static let sql = "SELECT 42 AS startup_probe;"

    private let directory: URL
    private let preferenceDomain: String
    let preferences: UserDefaults
    var appearanceSample: NativeAppearanceSample?
    let store: WorkspaceStore
    let postgres: String?
    let vector: EngineStartupProbe?
    let mongo: EngineStartupProbe?
    let redis: EngineStartupProbe?
    let sqlite: EngineStartupProbe?
    let mySql: EngineStartupProbe?
    let arango: EngineStartupProbe?
    let cql: EngineStartupProbe?

    init() throws {
        let environment = ProcessInfo.processInfo.environment
        postgres = environment["DBCOWBOY_STARTUP_POSTGRES_URI"]
        if environment["DBCOWBOY_STARTUP_VECTOR"] == "1" {
            guard let postgres else { throw EngineStartupProbe.Failure("Vector Lab requires the PostgreSQL startup fixture URI.") }
            vector = EngineStartupProbe(address: postgres)
        } else {
            vector = nil
        }
        mongo = try EngineStartupProbe(variable: "DBCOWBOY_STARTUP_MONGO_URI", schemes: ["mongodb"], path: "/cowboy_mongo_fixture")
        redis = try EngineStartupProbe(variable: "DBCOWBOY_STARTUP_REDIS_URI", schemes: ["redis"], path: "/3")
        sqlite = ProcessInfo.processInfo.environment["DBCOWBOY_STARTUP_SQLITE_FILE"].map { EngineStartupProbe(address: $0) }
        mySql = try EngineStartupProbe(variable: "DBCOWBOY_STARTUP_MYSQL_URI", schemes: ["mysql", "mariadb"],
                                       path: "/cowboy_fixture", users: ["cowboy_reader", "cowboy_digest_reader"])
        arango = try EngineStartupProbe(variable: "DBCOWBOY_STARTUP_ARANGO_URI", schemes: ["http", "https"], path: "/cowboy_arango_fixture")
        cql = try EngineStartupProbe(variable: "DBCOWBOY_STARTUP_CQL_URI", schemes: ["cassandra", "scylla"], path: "/cowboy_cql_fixture")
        directory = FileManager.default.temporaryDirectory.appendingPathComponent("dbcowboy-startup-\(UUID())", isDirectory: true)
        preferenceDomain = "com.dbcowboy.App.startup.\(UUID())"
        guard let preferences = UserDefaults(suiteName: preferenceDomain) else {
            throw EngineStartupProbe.Failure("Could not create isolated appearance preferences.")
        }
        self.preferences = preferences
        store = WorkspaceStore(directory: directory)
        let draft = SQLDraft(title: Self.title, sql: Self.sql)
        do { try store.saveWorkspace(SQLWorkspace(drafts: [draft], selected: 0, nextTitle: 2), for: nil) }
        catch {
            try? FileManager.default.removeItem(at: directory)
            throw error
        }
    }

    func finish(_ error: String? = nil) -> Never {
        preferences.removePersistentDomain(forName: preferenceDomain)
        try? FileManager.default.removeItem(at: directory)
        if let error {
            FileHandle.standardError.write(Data(("macOS startup check: " + error + "\n").utf8))
            exit(EXIT_FAILURE)
        }
        print("macOS startup check passed: workspace window, Survey Office themes, restored SQL draft, command completion, credential scope, and six engine sheets."
            + (postgres == nil ? "" : " PostgreSQL workbench, read-only controls, and two-table staged batch passed.")
            + (vector == nil ? "" : " Vector Lab exact rankings retained all three visualizations.")
            + (mongo == nil ? "" : " MongoDB stage preview and BSON inspection passed.")
            + (redis == nil ? "" : " Redis hash inspection and pattern changes passed.")
            + (sqlite == nil ? "" : " SQLite paging and file integrity passed.")
            + (mySql == nil ? "" : " MySQL or MariaDB paging and specialist inspection passed.")
            + (arango == nil ? "" : " ArangoDB edge navigation passed.")
            + (cql == nil ? "" : " CQL paging and secondary index inspection passed."))
        exit(EXIT_SUCCESS)
    }
}

private struct NativeAppearanceSample: Equatable {
    let choice: WorkspaceAppearance
    let scheme: ColorScheme
}

private struct CowboyScene: App {
    @AppStorage private var appearance: WorkspaceAppearance

    init() {
        _appearance = AppStorage(wrappedValue: WorkspaceAppearance.system, WorkspaceAppearance.preferenceKey,
                                 store: NativeStartupCheck.active?.preferences)
    }

    var body: some Scene {
        Window("DB Cowboy", id: "workspace") {
            Workspace(appearance: $appearance, startupCheck: NativeStartupCheck.active)
                .preferredColorScheme(appearance.colorScheme)
        }.defaultSize(width: 1150, height: 760)
        Settings {
            Form {
                AppearanceOptions(selection: $appearance).pickerStyle(.menu)
            }.padding(20).frame(width: 340)
                .preferredColorScheme(appearance.colorScheme)
        }
    }
}

private struct Workspace: View {
    @Binding var appearance: WorkspaceAppearance
    private struct QueryTab: Identifiable {
        var id = UUID()
        var title: String
        var sql = ""
        var result = QueryResult()
        var resultTitle = "Query results"
        var selection = NSRange(location: 0, length: 0)
        var batch: [QueryResult] = []
        var selectedResult = 0
        var favorite = false
        var charts: [ChartDefinition] = []
        var plans: [PostgresPlan] = []
        var selectedPlan: Int?
    }

    private enum QueryOutput: Hashable {
        case result(Int), plan(Int)
    }

    private enum QueryPanel: String, Identifiable {
        case details, saveSnippet, library
        var id: Self { self }
    }

    @State private var url = ""
    @State private var password = ""
    @State private var sessionPassword = ""
    @State private var sessionProfilePasswords = SessionProfilePasswords()
    @State private var connectionFailures: [UUID: String] = [:]
    @State private var retryPassword: Set<UUID> = []
    @State private var configuredSsh: SshSettings?
    @State private var connectedSsh: SshSettings?
    @State private var enteredSshSecret = ""
    @State private var sessionSshSecret = ""
    @State private var tunnel: SshTunnel?
    @State private var sourceURI = ""
    @State private var activeProfileSettings: SavedConnection?
    @State private var showSsh = false
    @State private var profiles: [SavedConnection] = []
    @State private var selectedProfile: UUID?
    @State private var activeProfile: UUID?
    @State private var activeProduction = false
    @State private var profileStoreReady = false
    @State private var workspaceWritable = true
    @State private var localStateLoaded = false
    @State private var library = QueryLibrary()
    @State private var libraryWritable = true
    @State private var queryPanel: QueryPanel?
    @State private var queryName = ""
    @State private var queryFavorite = false
    @State private var snippetSQL = ""
    @State private var snippetToDelete: SavedSnippet?
    @State private var askingForName = false
    @State private var profileName = ""
    @State private var profileProduction = false
    @State private var profilePasswordPolicy = ProfilePasswordPolicy.ask
    @State private var profileError = ""
    @State private var profileToRemove: SavedConnection?
    @State private var showConnections = false
    @State private var afterConnectionLibrary: ConnectionLibraryAction?
    @State private var connectionEditor: ConnectionEditorRequest?
    @State private var connection: String?
    @State private var endpoint = ""
    @State private var relations: [Relation] = []
    @State private var selected: Relation?
    @State private var lastRelation: RelationBookmark?
    @State private var lastOutput: WorkspaceOutput = .query
    @State private var resumeOutputAfterEditor = false
    @State private var section = RelationSection.rows
    @State private var showObjectExplorer = true
    @State private var search = ""
    @State private var tabs = [QueryTab(title: "Query 1")]
    @State private var activeTab = 0
    @State private var nextTab = 2
    @State private var history: [SQLHistoryEntry] = []
    @State private var showActivity = false
    @State private var activitySection = ActivityView.Section.sessions
    @State private var result = QueryResult()
    @State private var inspectedRelation: Relation?
    @State private var gridOptions = ResultGridOptions()
    @State private var resultColumnWidths: [Int: CGFloat] = [:]
    @State private var filterColumn: FilterColumn?
    @State private var inspectedCell: InspectedCell?
    @State private var filterText = ""
    @State private var referenceChoices: ReferenceChoices?
    @State private var title = "Connect to PostgreSQL"
    @State private var statusMessage = "Disconnected"
    @State private var sessionEvents: [WorkspaceSessionEvent] = []
    @State private var showingSessionLog = false
    @State private var operationStarted: ContinuousClock.Instant?
    @State private var lastOperation: Duration?
    @State private var sqlCancellation: SQLCancellation?
    @State private var cancellingSQL = false

    private var status: String {
        get { statusMessage }
        nonmutating set {
            statusMessage = newValue
            let entry = String(newValue.prefix(1_200))
            guard !entry.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
                  entry != sessionEvents.last?.message else { return }
            sessionEvents.append(WorkspaceSessionEvent(message: entry))
            if sessionEvents.count > 200 { sessionEvents.removeFirst() }
        }
    }

    private var busy: Bool {
        get { operationStarted != nil }
        nonmutating set {
            if newValue && operationStarted == nil {
                operationStarted = .now
            } else if !newValue, let started = operationStarted {
                lastOperation = started.duration(to: .now)
                operationStarted = nil
            }
        }
    }
    @State private var selectedRow: Int?
    @State private var checkedRows: Set<Int> = []
    @State private var resultRelation: Relation?
    @State private var tablePage = 0
    @State private var allowRowEdits = false
    @State private var pending: [RowChange] = []
    @State private var stageDraft: RowEditorRequest?
    @State private var reviewChanges = false
    @State private var deleteDraft: DeleteDraft?
    @State private var confirmingDiscard = false
    @State private var confirmingDiscardInReview = false

    private struct DeleteDraft: Identifiable {
        let id = UUID()
        let changes: [RowChange]
    }
    @State private var chartRequest: ChartRequest?
    @State private var displayedQuery: UUID?
    @State private var showSavedCharts = false
    @State private var chartAfterLibrary: ChartRequest?
    @State private var showRelationshipDiagram = false
    @State private var showCommands = false
    @State private var activeEngine: EngineKind?
    @ObservedObject private var engineLibrary = EngineConnectionLibrary.shared
    @State private var mongoWorkspace = MongoView.WorkspaceState()
    @State private var redisWorkspace = RedisView.WorkspaceState()
    @State private var sqliteWorkspace = SqliteView.WorkspaceState()
    @State private var mySqlWorkspace = MySqlView.WorkspaceState()
    @State private var arangoWorkspace = ArangoView.WorkspaceState()
    @State private var cqlWorkspace = CqlView.WorkspaceState()
    @State private var selectedCommand: WorkspaceCommand?
    @State private var editorFocusRequest = 0
    @FocusState private var passwordFocused: Bool

    private struct FilterColumn: Identifiable {
        let id: Int
    }

    private struct ChartRequest: Identifiable {
        let id = UUID()
        let result: QueryResult
        let query: UUID?
        let resultSet: Int
        var definition: ChartDefinition?
    }

    private enum ConnectionLibraryAction { case connect(UUID, reconnect: Bool), disconnect, edit(UUID), remove(UUID), new }
    private struct ConnectionEditorRequest: Identifiable {
        let id = UUID()
        var original: SavedConnection?
        var startup: EngineStartupProbe?
    }

    private struct ReferenceChoices: Identifiable {
        let id = UUID()
        let result: QueryResult
    }

    @State private var suggestions: [SQLLanguage.Suggestion] = []
    @State private var showCompletions = false
    @State private var completionRequest: (tab: UUID, source: String, range: Range<Int>)?
    @State private var extensionItems: [ExtensionInfo] = []
    @State private var extensionSelection: String?
    @State private var managingExtensions = false
    @State private var allowExtensionChanges = false
    @State private var extensionPlan: ExtensionPlan?
    @State private var readOnlySQL = true
    @State private var sqlWriteReview: SQLWriteReview?

    private struct SQLWriteReview: Identifiable {
        let id = UUID()
        let connection: String
        let tab: Int
        let sql: String
        let statements: [String]
        let document: String
        let ranges: [Range<Int>]
    }

    private var connectedProfile: SavedConnection? { connection == nil ? nil : profiles.first { $0.id == activeProfile } }
    @State private var extensionNotice = ""
    @State private var extensionInsightName: String?
    @State private var extensionDiagnosticName: String?
    @State private var installedDestinations: [ExtensionInsight.Destination] = []
    @State private var extensionSearch = ""
    @State private var extensionCategory = ""
    @State private var extensionStatus = ExtensionGuide.Status.all
    @State private var extensionOnline = false
    @State private var directExtension: ExtensionInsight.Destination?
    @State private var removedExtensionNotice: String?
    @State private var showVectorLab = false
    @State private var showingHome = true
    @State private var homeRequestID = UUID()
    @State private var homeSnapshot: DatabaseHomeSnapshot?
    @State private var homeResponseID: UUID?
    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.colorSchemeContrast) private var appearanceContrast

    private var highContrast: Bool { appearanceContrast == .increased }
    private var palette: SurveyPalette { appearance.palette(for: colorScheme) }
    private var headerBackground: Color {
        highContrast ? Color(nsColor: .controlBackgroundColor) : palette.headerBackground
    }
    private var workspaceBackground: Color {
        highContrast ? Color(nsColor: .windowBackgroundColor) : palette.background
    }
    private var rowHighlight: Color {
        highContrast ? Color(nsColor: .selectedContentBackgroundColor) : palette.selectionColor
    }
    private let store: WorkspaceStore
    private let startupCheck: NativeStartupCheck?

    @MainActor
    init(appearance: Binding<WorkspaceAppearance>, startupCheck: NativeStartupCheck? = nil) {
        _appearance = appearance
        self.startupCheck = startupCheck
        store = startupCheck?.store ?? WorkspaceStore()
        EngineConnectionLibrary.shared.use(store)
    }

    /// Engine workspaces are main-window routes under the Survey Office header, not sheets.
    private func openEngine(_ engine: EngineKind) {
        showingHome = true
        activeEngine = engine
    }

    @ViewBuilder
    private func engineWorkspace(_ engine: EngineKind) -> some View {
        let close: () -> Void = {
            activeEngine = nil
            showingHome = true
        }
        switch engine {
        case .mongodb: MongoView(state: $mongoWorkspace, startup: startupCheck?.mongo, close: close)
        case .redis: RedisView(state: $redisWorkspace, startup: startupCheck?.redis, close: close)
        case .sqlite: SqliteView(state: $sqliteWorkspace, startup: startupCheck?.sqlite, close: close)
        case .mysql: MySqlView(state: $mySqlWorkspace, startup: startupCheck?.mySql, close: close)
        case .arango: ArangoView(state: $arangoWorkspace, startup: startupCheck?.arango, close: close)
        case .cql: CqlView(state: $cqlWorkspace, startup: startupCheck?.cql, close: close)
        }
    }

    var body: some View {
        attachDialogs(layout)
            .onChange(of: showingHome) { home in
                if !home { activeEngine = nil }
            }
            .onChange(of: NativeAppearanceSample(choice: appearance, scheme: colorScheme)) { sample in
                startupCheck?.appearanceSample = sample
            }
            .task {
                if let startupCheck { await verifyStartup(using: startupCheck) }
            }
    }

    @MainActor
    private func waitForStartup(_ condition: () -> Bool) async -> Bool {
        for _ in 0..<100 {
            if Task.isCancelled { return false }
            if condition() { return true }
            try? await Task.sleep(nanoseconds: 50_000_000)
        }
        return false
    }

    @MainActor
    private func verifyStartupAppearance(using check: NativeStartupCheck) async {
        let themes: [(WorkspaceAppearance, ColorScheme)] = [
            (.surveyPaper, .light), (.blueprint, .light), (.canyonClay, .light),
            (.pineNight, .dark), (.midnightTransit, .dark)
        ]
        guard WorkspaceAppearance(rawValue: "Light") == .surveyPaper,
              WorkspaceAppearance(rawValue: "Dark") == .pineNight else {
            check.finish("Older appearance preferences no longer map to the corresponding Survey Office themes.")
        }
        for (choice, scheme) in themes {
            appearance = choice
            let sample = NativeAppearanceSample(choice: choice, scheme: scheme)
            guard await waitForStartup({ check.appearanceSample == sample }),
                  check.preferences.string(forKey: WorkspaceAppearance.preferenceKey) == choice.rawValue,
                  tabs.indices.contains(activeTab), tabs[activeTab].sql == NativeStartupCheck.sql else {
                check.finish("The \(choice.title) theme, its saved preference, or the open query draft did not survive the switch.")
            }
        }
        appearance = .system
        guard await waitForStartup({ check.appearanceSample?.choice == .system }),
              check.preferences.string(forKey: WorkspaceAppearance.preferenceKey) == WorkspaceAppearance.system.rawValue else {
            check.finish("The workspace did not return to following the system appearance.")
        }
    }

    @MainActor
    private func verifyStartup(using check: NativeStartupCheck) async {
        func workspaceWindow() -> NSWindow? {
            NSApplication.shared.windows.first { window in
                window.title == "DB Cowboy" && window.isVisible && (window.contentView?.bounds.width ?? 0) > 0
            }
        }
        guard await waitForStartup({ localStateLoaded && workspaceWindow() != nil }), let window = workspaceWindow() else {
            check.finish("The workspace window did not appear.")
        }
        guard showingHome, profileStoreReady, workspaceWritable, tabs.indices.contains(activeTab),
              tabs[activeTab].title == NativeStartupCheck.title, tabs[activeTab].sql == NativeStartupCheck.sql else {
            check.finish("Survey Office did not restore the isolated fixture draft.")
        }
        await verifyStartupAppearance(using: check)
        guard let complete = workspaceCommands().first(where: { $0.title == "Complete SQL" }) else {
            check.finish("SQL completion was missing from Commands.")
        }
        complete.run()
        guard !showingHome, await waitForStartup({ (window.attachedSheet?.contentView?.bounds.width ?? 0) > 0 }) else {
            check.finish("SQL completion did not open from Survey Office.")
        }
        showCompletions = false
        guard await waitForStartup({ window.attachedSheet == nil }) else {
            check.finish("SQL completion did not close.")
        }
        showingHome = true
        let engines: [(String, EngineKind, EngineStartupProbe?)] = [
            ("MongoDB", .mongodb, check.mongo), ("Redis", .redis, check.redis), ("SQLite", .sqlite, check.sqlite),
            ("MySQL and MariaDB", .mysql, check.mySql), ("ArangoDB", .arango, check.arango),
            ("Cassandra and ScyllaDB", .cql, check.cql)
        ]
        for (name, engine, probe) in engines {
            openEngine(engine)
            guard await waitForStartup({ activeEngine == engine && showingHome && window.attachedSheet == nil }) else {
                check.finish("The \(name) workspace did not open in the main window.")
            }
            if let probe {
                for _ in 0..<800 {
                    if Task.isCancelled || probe.outcome != nil { break }
                    try? await Task.sleep(nanoseconds: 50_000_000)
                }
                guard let outcome = probe.outcome else { check.finish("The \(name) workspace fixture timed out.") }
                if case .failure(let error) = outcome { check.finish("\(name) workspace: \(error.localizedDescription)") }
            }
            activeEngine = nil
            guard await waitForStartup({ activeEngine == nil && window.attachedSheet == nil }) else {
                check.finish("The \(name) workspace did not close.")
            }
        }
        if let endpoint = check.postgres {
            do { try await verifyPostgresStartup(endpoint, window: window, vector: check.vector) }
            catch { check.finish("PostgreSQL workbench: \(error.localizedDescription)") }
        }
        do { try await verifyConnectionEditorStartup(window: window, store: check.store) }
        catch { check.finish("Connection editor: \(error.localizedDescription)") }
        let closed = SQLDraft(title: "Closed draft fixture", sql: "SELECT 43;", favorite: true)
        library.closed = [closed]
        reopenTab()
        do {
            let saved = try check.store.workspace(for: nil)
            let savedLibrary = try check.store.queryLibrary()
            guard saved?.drafts.last?.sql == closed.sql, saved?.drafts.last?.favorite == true,
                  savedLibrary.closed.isEmpty, !showingHome else {
                check.finish("A reopened draft was not saved in the active workspace.")
            }
        } catch {
            check.finish("Could not verify saved drafts. \(error.localizedDescription)")
        }
        let recovery = SQLDraft(title: "Unsaved draft fixture", sql: "SELECT 44;")
        library.closed = [recovery]
        workspaceWritable = false
        reopenTab()
        guard tabs.last?.sql == recovery.sql, library.closed.first?.sql == recovery.sql else {
            check.finish("A workspace save failure removed the draft recovery copy.")
        }
        check.finish()
    }

    @MainActor
    private func verifyConnectionEditorStartup(window: NSWindow, store: WorkspaceStore) async throws {
        let probe = EngineStartupProbe(address: "")
        connectionEditor = ConnectionEditorRequest(startup: probe)
        defer { connectionEditor = nil }
        try await probe.wait("connection editor sheet") { (window.attachedSheet?.contentView?.bounds.width ?? 0) > 0 }
        try await probe.wait("credential scope and offline save") { probe.outcome != nil }
        try probe.outcome?.get()
        connectionEditor = nil
        try await probe.wait("connection editor dismissal") { window.attachedSheet == nil }
        guard let saved = try store.profiles().first(where: { $0.name == "Credential scope startup fixture" }),
              saved.endpoint.contains("imported.example.invalid"), saved.credentialKeys.isEmpty,
              saved.ssh?.host == "new-bastion.example.invalid", saved.ssh?.hostKey == "",
              try Database.urlPassword(saved.address).isEmpty else {
            throw EngineStartupProbe.Failure("The offline save carried credentials or SSH trust into the edited route.")
        }
    }

    @MainActor
    private func verifyPostgresStartup(_ address: String, window: NSWindow, vector: EngineStartupProbe?) async throws {
        guard let uri = URLComponents(string: address), uri.scheme == "postgresql", uri.host == "127.0.0.1",
              uri.port != nil, uri.path == "/postgres", uri.user == "cowboy", uri.password == nil,
              uri.query == "sslmode=disable", uri.fragment == nil else {
            throw EngineStartupProbe.Failure("Use the dedicated loopback PostgreSQL fixture URI.")
        }
        showingHome = false
        url = address
        connect()
        guard await waitForStartup({ !busy && connection != nil }), readOnlySQL, !allowRowEdits,
              let table = relations.first(where: { $0.schema == "public" && $0.name == "shipments" }) else {
            throw EngineStartupProbe.Failure("The fixture did not open with SQL and row edits locked.")
        }

        let first = "SELECT marker FROM public.dbcowboy_ci_fixture;"
        let second = "SELECT current_setting('transaction_read_only') AS read_only;"
        addTab(SQLDraft(title: "PostgreSQL workbench fixture", sql: first + "\n" + second))
        runSQL(explain: false, all: true)
        guard await waitForStartup({ !busy }), tabs[activeTab].batch.map(\.rows) ==
              [[["71d11840-fd52-460a-871b-e4134b17c232"]], [["on"]]],
              result.columns == ["read_only"], result.rows == [["on"]] else {
            throw EngineStartupProbe.Failure("Run all did not show both fixture results in a read-only transaction.")
        }

        tabs[activeTab].sql = "SELECT destination FROM public.shipments WHERE id = 101;"
        runSQL(explain: true)
        guard await waitForStartup({ !busy }), tabs[activeTab].plans.last?.roots.isEmpty == false,
              history.first?.explained == true else {
            throw EngineStartupProbe.Failure("The PostgreSQL plan or its history entry did not load.")
        }
        readOnlySQL = false
        runSQL(explain: false)
        guard !busy, !allowRowEdits, sqlWriteReview?.document == tabs[activeTab].sql,
              await waitForStartup({ window.attachedSheet != nil }) else {
            throw EngineStartupProbe.Failure("Write-enabled SQL did not wait for review, or it unlocked row edits.")
        }
        sqlWriteReview = nil
        readOnlySQL = true
        guard await waitForStartup({ window.attachedSheet == nil }) else {
            throw EngineStartupProbe.Failure("The SQL review sheet did not close.")
        }

        openRelationshipTable(table)
        guard await waitForStartup({ !busy && resultRelation == table }),
              result.rows.count == 3, result.rows.first?.first == "101", tablePage == 0 else {
            throw EngineStartupProbe.Failure("The shipments table did not open in primary-key order.")
        }
        selectTableView(.indexes)
        guard await waitForStartup({ !busy && title == "public.shipments · Indexes" }),
              result.rows.contains(where: { $0.contains("shipment_destination_idx") }) else {
            throw EngineStartupProbe.Failure("The table's index metadata did not load.")
        }
        try await verifyPostgresStagedInsert(window: window)
        if let vector {
            openWorkspaceVectorLab()
            defer { showVectorLab = false }
            try await vector.wait("Vector Lab sheet") { (window.attachedSheet?.contentView?.bounds.width ?? 0) > 0 }
            try await vector.wait("Vector Lab rankings") { vector.outcome != nil }
            try vector.outcome?.get()
            showVectorLab = false
            try await vector.wait("Vector Lab dismissal") { window.attachedSheet == nil }
        }
        disconnect()
    }

    @MainActor
    private func verifyPostgresStagedInsert(window: NSWindow) async throws {
        guard let connection, let table = relations.first(where: { $0.schema == "public" && $0.name == "row_editor_fixture" }) else {
            throw EngineStartupProbe.Failure("The PostgreSQL row editor fixture is missing.")
        }
        let password = sessionPassword
        let label = "startup-\(UUID().uuidString)"
        let selector = "label = '\(label)'"
        let tableName = "startup_batch_" + UUID().uuidString.replacingOccurrences(of: "-", with: "").lowercased()
        let temporaryTable = "public.\(tableName)"
        let createTable = "CREATE TABLE \(temporaryTable) (label text PRIMARY KEY)"
        func readFixture() async throws -> QueryResult {
            let results = try await Task.detached {
                try Database.readBatch(connection, statements: ["SELECT label, display_label, payload FROM public.row_editor_fixture WHERE \(selector)"],
                                       password: password)
            }.value
            guard let first = results.first else { throw EngineStartupProbe.Failure("The staged insert fixture did not return a result.") }
            return first
        }
        func writeFixture(_ statements: [String]) async throws {
            _ = try await Task.detached {
                try Database.writeBatch(connection, statements: statements, password: password)
            }.value
        }
        let cleanup = ["DROP TABLE IF EXISTS \(temporaryTable)", "DELETE FROM public.row_editor_fixture WHERE \(selector)"]
        func temporaryRelation() -> Relation? {
            relations.first { $0.schema == "public" && $0.name == tableName }
        }
        defer {
            stageDraft = nil
            reviewChanges = false
            allowRowEdits = false
        }

        openRelationshipTable(table)
        guard await waitForStartup({ !busy && resultRelation == table }), readOnlySQL, !canStageInsert, pending.isEmpty else {
            throw EngineStartupProbe.Failure("The staged insert fixture was not locked on open.")
        }
        allowRowEdits = true
        beginChange(.insert)
        guard await waitForStartup({ !busy && stageDraft != nil && window.attachedSheet != nil }),
              let request = stageDraft, request.columns.contains(where: { $0.name == "label" }),
              !request.columns.contains(where: { $0.name == "id" || $0.name == "display_label" }) else {
            throw EngineStartupProbe.Failure("The insert sheet did not respect PostgreSQL's generated columns.")
        }
        var change = request.change
        change.textValues = [RowFieldValue(name: "label", text: label)]
        stageChange(change)
        stageDraft = nil
        guard await waitForStartup({ window.attachedSheet == nil }), pending.count == 1,
              try await readFixture().rows.isEmpty else {
            throw EngineStartupProbe.Failure("The insert was written before review.")
        }

        allowRowEdits = false
        reviewChanges = true
        guard await waitForStartup({ window.attachedSheet != nil }), !canApplyPending else {
            throw EngineStartupProbe.Failure("The locked review enabled Apply.")
        }
        applyPending()
        guard !busy, pending.count == 1, try await readFixture().rows.isEmpty else {
            throw EngineStartupProbe.Failure("The locked review wrote the staged row.")
        }
        reviewChanges = false
        guard await waitForStartup({ window.attachedSheet == nil }) else {
            throw EngineStartupProbe.Failure("The locked review did not close.")
        }

        allowRowEdits = true
        do {
            try await writeFixture([createTable])
            refreshSchema()
            guard await waitForStartup({ !busy }), let second = temporaryRelation() else {
                throw EngineStartupProbe.Failure("The second PostgreSQL table did not enter the catalog.")
            }
            openRelationshipTable(second)
            guard await waitForStartup({ !busy && resultRelation == second }), pending.count == 1, pending.first?.relation == table else {
                throw EngineStartupProbe.Failure("Browsing a second PostgreSQL table changed the pending insert target.")
            }
            beginChange(.insert)
            guard await waitForStartup({ !busy && stageDraft != nil && window.attachedSheet != nil }),
                  let request = stageDraft, request.change.relation == second, request.columns.map(\.name) == ["label"] else {
                throw EngineStartupProbe.Failure("The second PostgreSQL insert sheet did not open for its own table.")
            }
            var secondChange = request.change
            secondChange.textValues = [RowFieldValue(name: "label", text: label)]
            stageChange(secondChange)
            stageDraft = nil
            guard await waitForStartup({ window.attachedSheet == nil }), pending.count == 2, canApplyPending else {
                throw EngineStartupProbe.Failure("The PostgreSQL batch did not retain changes for both tables.")
            }
            guard !canRefreshTableView else {
                throw EngineStartupProbe.Failure("The PostgreSQL row refresh stayed enabled with a staged batch.")
            }
            selectTableView(.indexes)
            guard await waitForStartup({ !busy && title == "\(second.qualified) · Indexes" }), canRefreshTableView else {
                throw EngineStartupProbe.Failure("The staged batch blocked the PostgreSQL index view or its refresh.")
            }
            let index = tableName + "_idx"
            try await writeFixture(["CREATE INDEX \(index) ON \(temporaryTable) (label)"])
            let keptChanges = pending.map(\.id)
            refreshTableView()
            guard await waitForStartup({
                !busy && result.rows.contains { $0.first.map { $0 == index || $0 == "public.\(index)" } == true }
            }), pending.map(\.id) == keptChanges, canApplyPending, readOnlySQL else {
                throw EngineStartupProbe.Failure("Refreshing index metadata lost a staged change or failed to show the new index.")
            }
            openRelationshipTable(table)
            guard await waitForStartup({ !busy && resultRelation == table }) else {
                throw EngineStartupProbe.Failure("The original PostgreSQL table did not reopen with a staged batch.")
            }
            try await writeFixture(["DROP TABLE \(temporaryTable)", createTable])
            refreshSchema()
            guard await waitForStartup({ !busy }), let replacement = temporaryRelation(), replacement.objectID != second.objectID,
                  resultRelation == table, pending.count == 2, stagedTargetUnavailable else {
                throw EngineStartupProbe.Failure("Refreshing the catalog did not lock the batch after a background table was replaced.")
            }
            reviewChanges = true
            guard await waitForStartup({ window.attachedSheet != nil }), !canApplyPending else {
                throw EngineStartupProbe.Failure("Review allowed the staged change to target a replacement table.")
            }
            removeStagedChange(secondChange)
            guard pending.count == 1, pending.first?.relation == table, canApplyPending, window.attachedSheet != nil else {
                throw EngineStartupProbe.Failure("Removing the stale table change did not restore Apply in the open review.")
            }
            applyPending()
            guard await waitForStartup({ !busy && window.attachedSheet == nil }), pending.isEmpty, readOnlySQL,
                  result.rows.contains(where: { $0.contains(label) }) else {
                throw EngineStartupProbe.Failure("Approving the staged insert did not commit and reload the row with SQL still locked.")
            }
            let stored = try await readFixture()
            guard stored.rows.count == 1, stored.rows[0][1] == label.uppercased(), stored.isNull(row: 0, column: 2) else {
                throw EngineStartupProbe.Failure("The committed row lost its generated value or SQL NULL.")
            }
        } catch {
            try? await writeFixture(cleanup)
            throw error
        }
        try await writeFixture(cleanup)
        guard try await readFixture().rows.isEmpty else {
            throw EngineStartupProbe.Failure("The staged insert fixture row was not removed.")
        }
    }

    private var layout: some View {
        VStack(spacing: 0) {
            HStack {
                if let icon = Bundle.main.url(forResource: "Rowdy", withExtension: "png"),
                   let image = NSImage(contentsOf: icon) {
                    Image(nsImage: image).resizable().frame(width: 30, height: 30)
                        .accessibilityHidden(true)
                }
                Text("DB Cowboy").font(.headline)
                Button(activeEngine != nil ? "Survey Office" : showingHome ? "Workbench" : "Home") {
                    if activeEngine != nil {
                        activeEngine = nil
                        showingHome = true
                    } else {
                        showingHome.toggle()
                    }
                }
                    .keyboardShortcut("1", modifiers: .command)
                if !showingHome && activeEngine == nil {
                    Button {
                        showObjectExplorer.toggle()
                    } label: {
                        Image(systemName: "sidebar.left")
                    }
                    .accessibilityLabel(showObjectExplorer ? "Hide object explorer" : "Show object explorer")
                    .help(showObjectExplorer ? "Hide object explorer" : "Show object explorer")
                    .keyboardShortcut("0", modifiers: [.command, .option])
                }
                Spacer()
                // Survey Office title bar: the command search reads as a field, as in designs/postgres.html.
                Button { showCommands = true } label: {
                    HStack(spacing: 24) {
                        Label("Search commands and objects", systemImage: "magnifyingglass")
                        Spacer(minLength: 0)
                        Text("⌘K").font(.caption).opacity(0.75)
                    }
                    .font(.callout)
                    .foregroundStyle(highContrast ? Color.primary : Color(red: 0.149, green: 0.294, blue: 0.251))
                    .padding(.horizontal, 12).padding(.vertical, 6)
                    .frame(width: 345)
                    .background(highContrast ? Color.clear : Color(red: 0.914, green: 0.937, blue: 0.894),
                                in: RoundedRectangle(cornerRadius: 5))
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Commands")
                .keyboardShortcut("k", modifiers: .command)
                .help("Search commands, tables, saved connections, and favorite queries")
                .disabled(busy)
                Spacer()
                Menu {
                    AppearanceOptions(selection: $appearance)
                } label: {
                    Image(systemName: "circle.lefthalf.filled")
                }.accessibilityLabel("Appearance").help("Appearance · \(appearance.title)")
                // ViewBuilder takes at most 10 children before macOS 14; keep the status labels in one group.
                if activeEngine == nil {
                    postgresHeaderLabels
                } else {
                    Label(routeStatus.identity, systemImage: "lock").lineLimit(1)
                }
            }
            .padding(10).foregroundStyle(highContrast ? Color.primary : Color.white).background(headerBackground)

            if activeEngine == nil { postgresConnectionBar }

            ZStack {
                workbench.opacity(showingHome || activeEngine != nil ? 0 : 1)
                    .allowsHitTesting(!showingHome && activeEngine == nil)
                    .accessibilityHidden(showingHome || activeEngine != nil).disabled(showingHome || activeEngine != nil)
                if showingHome && activeEngine == nil { home }
                if let engine = activeEngine { engineWorkspace(engine) }
            }

            statusStrip
        }
        .modifier(SurveyWorkspaceStyle(appearance: appearance))
    }

    private var postgresHeaderLabels: some View {
                Group {
                    if activeProduction { Label("Production", systemImage: "exclamationmark.triangle.fill") }
                    if !endpoint.isEmpty { Text(endpoint).lineLimit(1) }
                    if allowRowEdits {
                        Label("Row edits enabled", systemImage: "lock.open")
                    }
                    if !readOnlySQL {
                        Label("SQL writes require review", systemImage: "checkmark.shield")
                    }
                    if !allowRowEdits && readOnlySQL {
                        Label("Read-only", systemImage: "lock")
                    }
                }
    }

    private var postgresConnectionBar: some View {
            HStack {
                Picker("Connection", selection: $selectedProfile) {
                    Text("New connection").tag(UUID?.none)
                    ForEach(SavedConnection.ordered(profiles)) { profile in
                        Text(profile.displayName).tag(Optional(profile.id))
                    }
                }.pickerStyle(.menu).labelsHidden()
                SecureField("PostgreSQL connection URL", text: Binding(get: { url }, set: { value in
                    if value != url { password = "" }
                    url = value
                }))
                    .textFieldStyle(.roundedBorder).onSubmit(connect)
                SecureField(profiles.contains(where: { $0.id == selectedProfile && $0.address == url && $0.rememberPassword == true }) ?
                    "Override saved password" : "Password (optional)", text: $password)
                    .textFieldStyle(.roundedBorder).frame(maxWidth: 145)
                    .focused($passwordFocused).onSubmit(connect)
                Button("Connect", action: connect).buttonStyle(.borderedProminent)
                    .disabled(url.isEmpty || !pending.isEmpty)
                Button("Disconnect", action: disconnect)
                    .disabled(connection == nil || !pending.isEmpty)
                Button(configuredSsh == nil ? "SSH…" : "SSH on…") { showSsh = true }
                Menu("Profile actions") {
                    Button("Connection library…") { showConnections = true }.disabled(!profileStoreReady)
                    Button("New connection…") { connectionEditor = ConnectionEditorRequest() }.disabled(!profileStoreReady)
                    Button(connectedProfile == nil ? "Save current profile" : "Edit current profile") {
                        editCurrentProfile()
                    }.disabled(connection == nil || !profileStoreReady)
                    Button("Test connection", action: testConnection).disabled(url.isEmpty)
                    Button("Remove saved profile…", role: .destructive) {
                        profileToRemove = profiles.first { $0.id == selectedProfile }
                    }.disabled(selectedProfile == nil || !profileStoreReady)
                }
                Button("Extensions", action: openExtensions).disabled(busy)
                Menu("Activity") {
                    Button("Server sessions and query history") { openActivity(.sessions) }
                    Button("Largest tables") { showCatalogue("Largest tables", sql: Database.largestTables) }.disabled(connection == nil)
                    Button("Indexes with zero scans") { showCatalogue("Indexes with zero scans", sql: Database.idleIndexes) }.disabled(connection == nil)
                }
                Button("Vector Lab", action: openWorkspaceVectorLab)
                    .disabled(connection == nil)
            }
            .disabled(busy).padding(12)
    }

    /// Survey Office status bar: the Postgres connection, or the open engine page's identity.
    private var routeStatus: (connected: Bool, connection: String, identity: String) {
        guard let engine = activeEngine else {
            let access = allowRowEdits ? "Row edits enabled" : readOnlySQL ? "Read-only" : "SQL writes require review"
            let profile = connectedProfile.map { " / \($0.displayName)" } ?? ""
            return (connection != nil, connection == nil ? "Not connected" : "Connected · \(endpoint)",
                    "PostgreSQL\(profile) · \(access)")
        }
        var title = engine.title
        let address: String?
        let name: String?
        switch engine {
        case .mongodb:
            address = mongoWorkspace.session?.database
            name = mongoWorkspace.session?.database
        case .redis:
            address = redisWorkspace.session?.identity
            name = redisWorkspace.session?.databaseName
        case .sqlite:
            address = sqliteWorkspace.session.map { ($0.file.path as NSString).abbreviatingWithTildeInPath }
            name = sqliteWorkspace.session?.file.lastPathComponent
        case .mysql:
            address = mySqlWorkspace.session?.identity
            name = address.flatMap { $0.split(separator: "/").last.map(String.init) }
            if let product = mySqlWorkspace.overview?.engine { title = product }
        case .arango:
            address = arangoWorkspace.session?.identity
            name = address.flatMap { $0.split(separator: "/").last.map(String.init) }
        case .cql:
            address = cqlWorkspace.session?.identity
            name = address.flatMap { $0.split(separator: "/").last.map(String.init) }
            if let product = cqlWorkspace.session?.engine { title = product }
        }
        var identity = title
        if let name { identity += " / " + name }
        identity += " · Read-only"
        let summary: String = address.map { "Connected · " + $0 } ?? "Not connected"
        return (address != nil, summary, identity)
    }

    private var statusStrip: some View {
        let route = routeStatus
        return SurveyStatusBar(connected: route.connected, connection: route.connection, identity: route.identity) {
            if activeEngine == nil {
                Button("Session log") { showingSessionLog.toggle() }
                    .popover(isPresented: $showingSessionLog, arrowEdge: .bottom) {
                        WorkspaceSessionLog(events: sessionEvents)
                    }
            }
            if busy { ProgressView().controlSize(.small) }
            if activeEngine == nil { Text(status).textSelection(.enabled).lineLimit(1) }
            Spacer()
            if let operationStarted {
                TimelineView(.periodic(from: .now, by: 1)) { _ in
                    operationTime("Running", elapsed: operationStarted.duration(to: .now))
                }.fixedSize()
            } else if let lastOperation {
                operationTime("Last operation", elapsed: lastOperation).fixedSize()
            }
            if let sqlCancellation {
                Button(cancelTitle(sqlCancellation.kind), action: cancelSQL)
                    .keyboardShortcut(.cancelAction).disabled(cancellingSQL)
            }
        }.controlSize(.small)
    }

    private func operationTime(_ label: String, elapsed: Duration) -> some View {
        Text("\(label) · \(elapsed.formatted(.time(pattern: .minuteSecond(padMinuteToLength: 2))))")
            .font(.caption.monospacedDigit()).foregroundStyle(.secondary)
    }

    private func cancelTitle(_ kind: SQLCancellation.Kind) -> String {
        switch kind {
        case .sql: return "Cancel SQL"
        case .read: return "Cancel read"
        case .stagedChanges: return "Cancel changes"
        case .extensionChange: return "Cancel extension change"
        }
    }

    private var workbench: some View {
        HSplitView {
            if showObjectExplorer {
                VStack(alignment: .leading, spacing: 9) {
                    HStack {
                        Text("Object explorer").font(.headline)
                        Spacer()
                        Button(action: refreshSchema) { Image(systemName: "arrow.clockwise") }
                            .accessibilityLabel("Refresh schema").help("Refresh schema").disabled(connection == nil)
                    }
                    TextField("Find object", text: $search).textFieldStyle(.roundedBorder)
                    installedExtensionMenu
                    let matches = relations.filter {
                        search.isEmpty || $0.qualified.localizedCaseInsensitiveContains(search)
                    }
                    if connection == nil {
                        HStack {
                            RowdyArt(pose: "10-offline", size: 40)
                            Text("Connect to PostgreSQL to browse objects.").foregroundStyle(.secondary)
                        }
                    } else if matches.isEmpty {
                        HStack {
                            RowdyArt(pose: "07-empty-search", size: 40)
                            Text(relations.isEmpty ? "No readable tables or views for this role." : "No matching objects.")
                                .foregroundStyle(.secondary)
                        }
                    } else if selected == nil {
                        HStack {
                            RowdyArt(pose: "04-find-object", size: 40)
                            Text("Choose a relation to inspect.").foregroundStyle(.secondary)
                        }
                    }
                    let schemas = Dictionary(grouping: matches, by: \.schema)
                    List(selection: $selected) {
                        ForEach(schemas.keys.sorted(), id: \.self) { schema in
                            Section(schema) {
                                ForEach(schemas[schema] ?? [], id: \.self) { relation in
                                    Label(relation.name, systemImage: "tablecells")
                                        .help(relation.qualified).tag(relation)
                                }
                            }
                        }
                    }
                }
                .disabled(busy).padding(12).frame(minWidth: 200, idealWidth: 240)
            }

                VStack(alignment: .leading, spacing: 12) {
                    Text(title).font(.title2.bold())
                    HStack {
                        Picker("Inspect", selection: $section) {
                            ForEach(RelationSection.allCases) { Text($0.rawValue).tag($0) }
                        }.pickerStyle(.segmented).disabled(selected == nil || busy)
                        Button { refreshTableView() } label: { Image(systemName: "arrow.clockwise") }
                            .accessibilityLabel("Refresh table view").help("Refresh table view")
                            .disabled(!canRefreshTableView)
                        Menu("Table") {
                            ForEach(Array(RelationSection.allCases.enumerated()), id: \.element) { index, view in
                                Button(view == .relationships ? "Relationship diagram" : view.rawValue) {
                                    selectTableView(view)
                                }.keyboardShortcut(KeyEquivalent(Character(String(index + 1))), modifiers: [.command, .option])
                            }
                            Divider()
                            Button("Query this table in SQL") { openTableDraft() }
                        }.disabled(showingHome || connection == nil || selected == nil || busy)
                        Menu("Export") {
                            Button("CSV…") { exportRows(asJSON: false) }
                            Button("JSON…") { exportRows(asJSON: true) }
                        }.disabled(result.columns.isEmpty || busy)
                        Button("Chart", action: openNewChart)
                            .disabled(visibleRows.isEmpty || busy)
                    }
                    if displayedQuery == tabs[activeTab].id {
                        let tab = tabs[activeTab]
                        if tab.batch.count > 1 || !tab.plans.isEmpty {
                            HStack {
                                Picker("Query output", selection: Binding(
                                    get: { tabs[activeTab].selectedPlan.map(QueryOutput.plan) ?? .result(tabs[activeTab].selectedResult) },
                                    set: { output in
                                        switch output {
                                        case .result(let index):
                                            tabs[activeTab].selectedPlan = nil
                                            tabs[activeTab].selectedResult = index
                                        case .plan(let index):
                                            tabs[activeTab].selectedPlan = index
                                        }
                                        showTab()
                                    })) {
                                    if tab.batch.isEmpty {
                                        Text("Query results").tag(QueryOutput.result(0))
                                    } else {
                                        ForEach(tab.batch.indices, id: \.self) {
                                            Text("Result \($0 + 1)").tag(QueryOutput.result($0))
                                        }
                                    }
                                    ForEach(tab.plans.indices, id: \.self) {
                                        Text("Query plan \($0 + 1)").tag(QueryOutput.plan($0))
                                    }
                                }.pickerStyle(.menu)
                                if let index = tab.selectedPlan {
                                    Button {
                                        tabs[activeTab].plans.remove(at: index)
                                        tabs[activeTab].selectedPlan = nil
                                        showTab()
                                    } label: {
                                        Label("Close query plan", systemImage: "xmark").labelStyle(.iconOnly)
                                    }
                                }
                            }.disabled(busy)
                        }
                    }
                    if displayedQuery == tabs[activeTab].id,
                       let index = tabs[activeTab].selectedPlan {
                        let plan = tabs[activeTab].plans[index]
                        PostgresPlanView(plan: plan).id(plan.id)
                    } else {
                        rowActions
                        if !result.columns.isEmpty { resultTools }
                        HSplitView {
                            results.frame(minWidth: 240)
                            inspector.frame(minWidth: 180, idealWidth: 220)
                        }
                    }
                    if !pending.isEmpty || resultRelation != nil { stagedChangesBar }
                    Divider()
                    HStack {
                        Picker("SQL tab", selection: Binding(get: { activeTab }, set: {
                            activeTab = $0
                            showTab()
                            saveDrafts()
                        })) {
                            ForEach(tabs.indices, id: \.self) { index in
                                Text(tabs[index].favorite ? "★ \(tabs[index].title)" : tabs[index].title).tag(index)
                            }
                        }.pickerStyle(.menu)
                        Button { addTab() } label: { Label("New tab", systemImage: "plus") }
                            .keyboardShortcut("t", modifiers: .command)
                        Button(action: closeTab) { Label("Close tab", systemImage: "xmark") }
                            .disabled(tabs.count == 1)
                        Button("Query history") { openActivity(.history) }
                        Menu("Query tools") {
                            // Sections keep each builder under the 10-child limit that applies before macOS 14.
                            Section {
                                Button("Query details…", action: editTabDetails)
                                Button("Open SQL file…", action: openSQLFile)
                                Button("Save SQL file…", action: saveSQLFile)
                                Button("Copy selected row as JSON", action: copySelectedRow)
                                    .disabled(selectedRow == nil)
                            }
                            Section {
                                Button("Save as snippet…", action: beginSnippet)
                                Button("Query library…") { queryPanel = .library }
                                Button("Saved charts…") { showSavedCharts = true }
                                    .disabled(tabs[activeTab].charts.isEmpty)
                                Button("Reopen closed query", action: reopenTab)
                                    .keyboardShortcut("t", modifiers: [.command, .shift])
                                    .disabled(library.closed.isEmpty)
                            }
                            Section {
                                Button("Move tab left") { moveActiveTab(by: -1) }
                                    .disabled(activeTab == 0)
                                Button("Move tab right") { moveActiveTab(by: 1) }
                                    .disabled(activeTab == tabs.count - 1)
                            }
                        }
                    }.disabled(busy)
                    SQLEditor(text: Binding(get: { tabs[activeTab].sql }, set: {
                        tabs[activeTab].sql = $0
                        saveDrafts()
                    }), selection: $tabs[activeTab].selection, editable: !busy, focusRequest: editorFocusRequest)
                        .frame(height: 100)
                    let caret = SQLLanguage.caretLocation(tabs[activeTab].sql, utf16Offset: tabs[activeTab].selection.location)
                    Text("Ln \(caret.line), Col \(caret.column) · PostgreSQL · UTF-8")
                        .font(.caption.monospacedDigit()).foregroundStyle(.secondary)
                    HStack {
                        Toggle("Read-only SQL", isOn: $readOnlySQL)
                            .toggleStyle(.checkbox).disabled(busy || connection == nil)
                            .help("Turn off to review and confirm each run that can write to PostgreSQL.")
                        Button("Run statement") { runSQL(explain: false) }
                            .keyboardShortcut(.return, modifiers: .command)
                            .disabled(!canRun)
                        Button("Run all") { runSQL(explain: false, all: true) }
                            .keyboardShortcut(.return, modifiers: [.command, .shift])
                            .disabled(!canRun)
                        Button("Explain plan") { runSQL(explain: true) }
                            .disabled(!canRun)
                        Button("Format SQL", action: formatSQL)
                            .keyboardShortcut("f", modifiers: [.command, .shift])
                            .disabled(busy || tabs[activeTab].sql.isEmpty)
                        Button("Completions", action: completeSQL)
                            .keyboardShortcut(" ", modifiers: .control)
                            .disabled(busy)
                    }
                }.padding(14).frame(minWidth: 540)
            }

    }

    private var home: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 24) {
                HStack(spacing: 18) {
                    RowdyArt(pose: "01-welcome", size: 88)
                    VStack(alignment: .leading, spacing: 6) {
                        Text("Survey Office").font(.largeTitle.bold())
                        Text(connection == nil ? "Open a database workspace to browse your data." : endpoint)
                            .foregroundStyle(.secondary)
                        if let profile = connectedProfile { Text(profile.displayName).font(.callout) }
                    }
                    Spacer()
                    if connection != nil {
                        Button("Refresh insights") {
                            homeSnapshot = nil
                            homeRequestID = UUID()
                        }.disabled(busy)
                    }
                }
                if let facts = homeSnapshot?.overview, homeResponseID == homeRequestID {
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 135), spacing: 12)], spacing: 12) {
                        homeMetric("Tables", value: facts.tables, detail: facts.database)
                        if facts.vectorColumns > 0 {
                            homeMetric("Vector columns", value: facts.vectorColumns.formatted(), detail: "Ready to explore")
                        }
                        homeMetric("Extensions", value: facts.extensions, detail: "Installed")
                        homeMetric("Database size", value: facts.size, detail: "PostgreSQL \(facts.version)")
                    }
                }
                homeRoutes
                HStack {
                    RowdyArt(pose: "02-choose-engine", size: 40)
                    Text("Other databases").font(.headline)
                }
                LazyVGrid(columns: [GridItem(.adaptive(minimum: 220), alignment: .leading)], alignment: .leading) {
                    Button { openEngine(.mongodb) } label: {
                        Label("Open MongoDB", systemImage: "doc.text.magnifyingglass")
                    }
                    Button { openEngine(.redis) } label: {
                        Label("Open Redis", systemImage: "key")
                    }
                    Button { openEngine(.sqlite) } label: {
                        Label("Open SQLite file", systemImage: "folder")
                    }
                    Button { openEngine(.mysql) } label: {
                        Label("Open MySQL or MariaDB", systemImage: "tablecells")
                    }
                    Button { openEngine(.arango) } label: {
                        Label("Open ArangoDB", systemImage: "point.topleft.down.curvedto.point.bottomright.up")
                    }
                    Button { openEngine(.cql) } label: {
                        Label("Open Cassandra or ScyllaDB", systemImage: "tablecells")
                    }
                }
                if let snapshot = homeSnapshot, homeResponseID == homeRequestID {
                    homeInsights(snapshot)
                } else if connection != nil && homeResponseID == homeRequestID {
                    Text("Database insights are unavailable.").foregroundStyle(.secondary)
                }
                homeRecent
            }.padding(24).frame(maxWidth: 1060).frame(maxWidth: .infinity)
        }
        .task(id: homeRequestID) { await loadHomeSnapshot() }
    }

    private func homeMetric(_ title: String, value: String, detail: String) -> some View {
        VStack(alignment: .leading, spacing: 5) {
            Text(title).font(.headline)
            Text(value).font(.title2.monospacedDigit())
            Text(detail).font(.caption).foregroundStyle(.secondary).lineLimit(1)
        }.frame(maxWidth: .infinity, alignment: .leading).padding(12)
            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 9))
    }

    private var homeRoutes: some View {
        HStack {
            Button("Open SQL") { showingHome = false; editorFocusRequest += 1 }
            Button("Browse tables") { showingHome = false }.disabled(connection == nil)
            Button("Extensions", action: openExtensions).disabled(busy)
            installedExtensionMenu
            Menu("Activity") {
                Button("Server sessions and query history") { openActivity(.sessions) }
                Button("Largest tables") { showCatalogue("Largest tables", sql: Database.largestTables) }.disabled(connection == nil)
                Button("Indexes with zero scans") { showCatalogue("Indexes with zero scans", sql: Database.idleIndexes) }.disabled(connection == nil)
            }
            Spacer()
            Button("Connections") { showConnections = true }.disabled(!profileStoreReady)
            Button("New connection") { connectionEditor = ConnectionEditorRequest() }.disabled(!profileStoreReady)
        }.disabled(busy)
    }

    @ViewBuilder private var installedExtensionMenu: some View {
        if !installedDestinations.isEmpty {
            Menu("In this database") {
                ForEach(installedDestinations) { item in
                    Button(item.title) { openInstalledExtension(item) }
                }
            }
        }
    }

    private func openInstalledExtension(_ item: ExtensionInsight.Destination) {
        guard connection != nil, !busy, installedDestinations.contains(where: { $0.id == item.id }) else { return }
        if item.name == "vector" { openWorkspaceVectorLab() }
        else { directExtension = item }
    }

    private func homeInsights(_ snapshot: DatabaseHomeSnapshot) -> some View {
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 280), spacing: 14, alignment: .top)], alignment: .leading, spacing: 14) {
            homeCard("Largest tables") {
                if let tables = snapshot.largest {
                    if tables.rows.isEmpty { Text("No readable tables.").foregroundStyle(.secondary) }
                    ForEach(tables.rows.indices, id: \.self) { index in
                        let row = tables.rows[index]
                        Button { openHomeTable(schema: row[0], name: row[1]) } label: {
                            VStack(alignment: .leading, spacing: 3) {
                                Text(row[0] + "." + row[1]).lineLimit(1).help(row[0] + "." + row[1])
                                Text("\(row[2]) total · About \(row[3]) rows").font(.caption).foregroundStyle(.secondary)
                            }.frame(maxWidth: .infinity, alignment: .leading).padding(4)
                        }.disabled(busy)
                    }
                } else { Text("Table sizes are unavailable.").foregroundStyle(.secondary) }
            }
            homeCard("Indexes with zero scans") {
                if let indexes = snapshot.idle {
                    if !indexes.rows.isEmpty && !indexes.isNull(row: 0, column: 4) {
                        Text("Statistics reset \(indexes.rows[0][4])").font(.caption).foregroundStyle(.secondary)
                    }
                    if indexes.rows.isEmpty { Text("No matching indexes.").foregroundStyle(.secondary) }
                    ForEach(indexes.rows.indices, id: \.self) { index in
                        let row = indexes.rows[index]
                        Text(row[2]).lineLimit(1).help(row[2])
                        Text("\(row[0]).\(row[1]) · \(row[3])").font(.caption).foregroundStyle(.secondary)
                    }
                } else { Text("Index statistics are unavailable.").foregroundStyle(.secondary) }
            }
            homeCard("Installed extensions") {
                if let extensions = snapshot.extensions {
                    if extensions.rows.isEmpty { Text("No extensions installed.").foregroundStyle(.secondary) }
                    ForEach(extensions.rows.indices, id: \.self) { index in
                        let row = extensions.rows[index]
                        HStack {
                            Text(row[0]).lineLimit(1)
                            Spacer()
                            Text(row[1]).font(.caption.monospacedDigit()).foregroundStyle(.secondary)
                        }
                    }
                    Button("Manage extensions", action: openExtensions).disabled(busy)
                } else { Text("Extension details are unavailable.").foregroundStyle(.secondary) }
            }
        }
    }

    private func homeCard<Content: View>(_ title: String, @ViewBuilder content: () -> Content) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(title).font(.headline)
            content()
        }.frame(maxWidth: .infinity, alignment: .leading).padding(12)
            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 9))
    }

    private func openHomeTable(schema: String, name: String) {
        guard let connection, !busy else { return }
        if let relation = relations.first(where: { $0.schema == schema && $0.name == name }) {
            showingHome = false
            openRelationshipTable(relation)
            return
        }
        let credential = sessionPassword
        let bookmark = RelationBookmark(schema: schema, name: name, section: .rows)
        busy = true
        status = "Finding the table…"
        Task { @MainActor in
            do {
                let relation = try await Task.detached {
                    try Database.visibleRelation(bookmark, uri: connection, password: credential)
                }.value
                busy = false
                if let relation {
                    showingHome = false
                    openRelationshipTable(relation)
                } else { status = "This table is no longer available to the current role." }
            } catch {
                busy = false
                status = error.localizedDescription
            }
        }
    }

    private var homeRecent: some View {
        let recent = profiles.filter { $0.lastConnected != nil }
            .sorted { ($0.lastConnected ?? .distantPast) > ($1.lastConnected ?? .distantPast) }
        let engineRecent = engineLibrary.recent(limit: 4)
        return HStack(alignment: .top, spacing: 24) {
            VStack(alignment: .leading, spacing: 9) {
                Text("Recent connections").font(.headline)
                if recent.isEmpty && engineRecent.isEmpty {
                    Text("Opened connections will appear here.").foregroundStyle(.secondary)
                }
                ForEach(recent.prefix(4)) { profile in
                    Button { prepareSavedConnection(profile) } label: {
                        VStack(alignment: .leading, spacing: 3) {
                            Text(profile.displayName)
                            Text(profile.endpoint).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                        }.frame(maxWidth: .infinity, alignment: .leading).padding(6)
                    }.disabled(!pending.isEmpty)
                }
                ForEach(engineRecent) { saved in
                    Button {
                        engineLibrary.pending[saved.engine] = saved.id
                        openEngine(saved.engine)
                    } label: {
                        VStack(alignment: .leading, spacing: 3) {
                            Text(saved.name)
                            Text("\(saved.engine.title) · \(saved.address)").font(.caption).foregroundStyle(.secondary).lineLimit(1)
                        }.frame(maxWidth: .infinity, alignment: .leading).padding(6)
                    }
                }
            }.frame(maxWidth: .infinity, alignment: .leading)
            VStack(alignment: .leading, spacing: 9) {
                Text("Recent queries").font(.headline)
                if history.isEmpty { Text("Run a query to start your history.").foregroundStyle(.secondary) }
                ForEach(history.prefix(5)) { entry in
                    Button {
                        showingHome = false
                        addTab(SQLDraft(title: "From history", sql: entry.sql))
                        editorFocusRequest += 1
                    } label: {
                        VStack(alignment: .leading, spacing: 3) {
                            Text(entry.sql).font(.system(.body, design: .monospaced)).lineLimit(1)
                            Text(entry.timestamp.formatted()).font(.caption).foregroundStyle(.secondary)
                        }.frame(maxWidth: .infinity, alignment: .leading).padding(6)
                    }
                }
            }.frame(maxWidth: .infinity, alignment: .leading)
        }.disabled(busy)
    }

    @MainActor
    private func loadHomeSnapshot() async {
        guard let connection, homeResponseID != homeRequestID else { return }
        let request = homeRequestID
        let password = sessionPassword, session = tunnel
        let snapshot = await Task.detached {
            withExtendedLifetime(session) { try? Database.homeSnapshot(connection, password: password) }
        }.value
        guard !Task.isCancelled, homeRequestID == request else { return }
        homeSnapshot = snapshot
        homeResponseID = request
    }

    private func attachDialogs<Content: View>(_ content: Content) -> some View {
        content.sheet(isPresented: $showCommands, onDismiss: runSelectedCommand) {
            CommandPalette(commands: workspaceCommands()) { item in
                selectedCommand = item
                showCommands = false
            }
        }
        .sheet(isPresented: $showConnections, onDismiss: finishConnectionLibrary) {
            ConnectionLibrary(profiles: profiles, active: connectedProfile?.id,
                              activeSettings: activeProfileSettings, connectionFailures: connectionFailures, maySwitch: pending.isEmpty,
                              connect: { closeConnectionLibrary(.connect($0, reconnect: $1)) },
                              disconnect: { closeConnectionLibrary(.disconnect) },
                              newConnection: { closeConnectionLibrary(.new) },
                              editConnection: { closeConnectionLibrary(.edit($0)) },
                              remove: { closeConnectionLibrary(.remove($0)) },
                              save: saveConnectionDetails, duplicate: duplicateConnection)
        }
        .sheet(item: $connectionEditor, onDismiss: {
            guard resumeOutputAfterEditor else { return }
            resumeOutputAfterEditor = false
            resumeWorkspaceOutput()
        }) { request in
            ConnectionEditor(original: request.original, save: { candidate, password, sshSecret in
                try await saveFromConnectionEditor(candidate, password: password, sshSecret: sshSecret)
            }, test: { candidate, password, sshSecret in
                try await testFromConnectionEditor(candidate, original: request.original,
                                                   password: password, sshSecret: sshSecret)
            }, canOpen: pending.isEmpty, startup: request.startup, open: { candidate, password, sshSecret in
                try await saveFromConnectionEditor(candidate, password: password, sshSecret: sshSecret, open: true)
            })
        }
        .sheet(isPresented: $showRelationshipDiagram) {
            if let selected, let connection {
                RelationshipDiagram(focus: selected, uri: connection, password: sessionPassword,
                                    openTable: openRelationshipTable)
            }
        }
        .sheet(item: $sqlWriteReview) { review in
            VStack(alignment: .leading, spacing: 12) {
                Text("Execute with writes enabled?").font(.title2.bold())
                Text(endpoint).foregroundStyle(.secondary)
                if activeProduction { productionWarning }
                Text("DB Cowboy will commit these statements in one transaction if all succeed.")
                ScrollView([.horizontal, .vertical]) {
                    Text(review.sql).font(.system(.body, design: .monospaced)).textSelection(.enabled)
                        .frame(maxWidth: .infinity, alignment: .leading)
                }.frame(height: 200)
                HStack {
                    Spacer()
                    Button("Cancel") { sqlWriteReview = nil }.keyboardShortcut(.cancelAction)
                    Button("Execute & commit", role: .destructive) { runReviewedSQL(review) }
                }
            }.padding(20).frame(minWidth: 580)
        }
        .background(workspaceBackground)
        .onChange(of: selected) { _ in browse() }
        .onChange(of: section) { _ in browse() }
        .onChange(of: selectedProfile) { id in
            prepareProfile(profiles.first { $0.id == id })
        }
        .sheet(isPresented: $showSsh) {
            SshConfiguration(prior: configuredSsh, entered: enteredSshSecret) { settings, secret in
                let sameRoute = configuredSsh.map { settings?.matchesAuthentication($0) == true } ?? (settings == nil)
                if !sameRoute { password = "" }
                configuredSsh = settings
                enteredSshSecret = secret
            }
        }
        .onAppear(perform: loadLocalState)
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.willTerminateNotification)) { _ in
            tunnel = nil
        }
        .sheet(isPresented: $askingForName) {
            VStack(alignment: .leading, spacing: 12) {
                Text(connectedProfile == nil ? "Save PostgreSQL profile" : "Edit PostgreSQL profile").font(.headline)
                TextField("Connection name", text: $profileName)
                Toggle("Production connection", isOn: $profileProduction)
                Picker("Password storage", selection: $profilePasswordPolicy) {
                    ForEach(ProfilePasswordPolicy.allCases, id: \.self) { policy in
                        Text(policy.rawValue).tag(policy).disabled(policy == .keychain && sessionPassword.isEmpty)
                    }
                }
                Text("Your SQL drafts are saved with this profile.")
                    .foregroundStyle(.secondary)
                if !profileError.isEmpty { Text(profileError).foregroundStyle(.secondary).textSelection(.enabled) }
                if busy { ProgressView().controlSize(.small) }
                HStack {
                    Spacer()
                    Button("Cancel") { askingForName = false }.keyboardShortcut(.cancelAction)
                    Button("Save", action: saveProfile).keyboardShortcut(.defaultAction)
                        .disabled(profileName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                }
            }.padding().frame(width: 450).disabled(busy).interactiveDismissDisabled(busy)
        }
        .alert("Remove saved profile?", isPresented: Binding(get: { profileToRemove != nil }, set: {
            if !$0 { profileToRemove = nil }
        }), presenting: profileToRemove) { profile in
            Button("Cancel", role: .cancel) { profileToRemove = nil }
            Button("Remove profile", role: .destructive) { removeProfile(profile) }
        } message: { profile in
            Text("\(profile.name) and its remembered password will be removed from the connection list. Saved SQL and the current session are kept.")
        }
        .sheet(isPresented: $showActivity) { activitySheet }
        .sheet(item: $stageDraft) { request in RowEditor(request: request, stage: stageChange) }
        .sheet(isPresented: $reviewChanges) { reviewSheet }
        .alert("Discard staged changes?", isPresented: $confirmingDiscard) {
            Button("Cancel", role: .cancel) {}
            Button("Discard batch", role: .destructive, action: discardPending)
        } message: {
            Text("Discard \(pending.count) local changes from this batch?")
        }
        .sheet(item: $deleteDraft) { draft in deleteSheet(draft) }
        .sheet(item: $chartRequest) { request in
            ResultChart(result: request.result, initial: request.definition, resultSet: request.resultSet,
                        save: request.query.map { query in
                            { definition in saveChart(definition, to: query) }
                        })
        }
        .sheet(isPresented: $showSavedCharts, onDismiss: {
            chartRequest = chartAfterLibrary
            chartAfterLibrary = nil
        }) { savedCharts }
        .sheet(item: $filterColumn) { column in
            if result.columns.indices.contains(column.id) { columnFilter(column.id) }
        }
        .sheet(item: $inspectedCell) { cell in CellInspector(cell: cell, copy: copyCell) }
        .sheet(item: $referenceChoices) { choices in
            referencePicker(choices.result)
        }
        .onChange(of: visibleRows) { rows in
            if let selectedRow, !rows.contains(selectedRow) { self.selectedRow = nil }
            checkedRows.formIntersection(rows)
        }
        .onChange(of: allowRowEdits) { _ in
            checkedRows.removeAll()
        }
        .sheet(isPresented: $showCompletions) { completionSheet }
        .sheet(item: $queryPanel) { panel in
            if panel == .library { queryLibrarySheet }
            else { queryNameSheet(panel) }
        }
        .sheet(isPresented: $managingExtensions, onDismiss: {
            extensionInsightName = nil
            extensionDiagnosticName = nil
        }) {
            if let name = extensionDiagnosticName, let connection {
                ExtensionDiagnosticsView(name: name, address: connection, password: sessionPassword,
                                         back: { extensionDiagnosticName = nil })
            } else if let name = extensionInsightName, let connection {
                if name == "vector" || name == "vectorscale" {
                    VectorLab(address: connection, password: sessionPassword, endpoint: endpoint, profileID: connectedProfile?.id,
                              openDraft: openVectorDraft)
                } else if let page = ExtensionInsight.page(for: name) {
                    ExtensionWorkbench(name: name, page: page, address: connection, password: sessionPassword,
                        endpoint: endpoint, back: { extensionInsightName = nil }, openSQL: { sql in
                            managingExtensions = false
                            showingHome = false
                            addTab(SQLDraft(title: "Tracked statement", sql: "-- Replace any PostgreSQL parameter placeholders before running.\n" + sql))
                        }, updateInstalled: { installed in
                            installedDestinations = ExtensionInsight.destinations(for: installed)
                            if !installed.contains(name) {
                                extensionInsightName = nil
                                refreshExtensionInventory(notice: "\(name) is no longer installed in this database.")
                            }
                        })
                }
            } else {
                extensionSheet
            }
        }
        .sheet(isPresented: $showVectorLab) {
            if let connection {
                let probe = startupCheck?.vector
                VectorLab(address: connection, password: sessionPassword, endpoint: endpoint,
                          profileID: probe == nil ? connectedProfile?.id : nil, startup: probe, openDraft: openVectorDraft)
            }
        }
        .sheet(item: $directExtension, onDismiss: {
            if let notice = removedExtensionNotice {
                removedExtensionNotice = nil
                openExtensions(notice: notice)
            }
        }) { item in
            if let connection, let page = ExtensionInsight.page(for: item.name) {
                ExtensionWorkbench(name: item.name, page: page, address: connection, password: sessionPassword,
                    endpoint: endpoint, back: { directExtension = nil }, openSQL: { sql in
                        directExtension = nil
                        addTab(SQLDraft(title: "Tracked statement", sql: "-- Replace any PostgreSQL parameter placeholders before running.\n" + sql))
                        showingHome = false
                    }, updateInstalled: { installed in
                        installedDestinations = ExtensionInsight.destinations(for: installed)
                        if !installed.contains(item.name) {
                            removedExtensionNotice = "\(item.name) is no longer installed in this database."
                            directExtension = nil
                        }
                    })
            }
        }
    }

    private var canRun: Bool {
        connection != nil && !busy && !tabs[activeTab].sql.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    }

    private func workspaceCommands() -> [WorkspaceCommand] {
        var commands: [WorkspaceCommand] = []
        func add(_ title: String, _ detail: String, when enabled: Bool = true, run: @escaping () -> Void) {
            if enabled { commands.append(WorkspaceCommand(title: title, detail: detail, run: run)) }
        }
        let connected = connection != nil
        let availableToSwitch = pending.isEmpty
        let draft = !tabs[activeTab].sql.isEmpty
        add("Home", "Survey Office") { activeEngine = nil; showingHome = true }
        add("Open workbench", "Tables and queries") { showingHome = false }
        add("Open MongoDB", "Collections and read-only queries") { openEngine(.mongodb) }
        add("Open Redis", "Keys and read-only inspection") { openEngine(.redis) }
        add("Open SQLite file", "Tables, views and read-only queries") { openEngine(.sqlite) }
        add("Open MySQL or MariaDB", "Tables, views and read-only queries") { openEngine(.mysql) }
        add("Open ArangoDB", "Documents, edges and named graphs") { openEngine(.arango) }
        add("Open Cassandra or ScyllaDB", "CQL tables, keys and TTL") { openEngine(.cql) }
        add("New SQL tab", "Query") { showingHome = false; addTab(); editorFocusRequest += 1 }
        add("New connection", "Connections", when: profileStoreReady) { connectionEditor = ConnectionEditorRequest() }
        add("Connection library", "Connections", when: profileStoreReady) { showConnections = true }
        add("Connect to PostgreSQL", "Connections", when: availableToSwitch && !url.isEmpty, run: connect)
        add("Test connection", "Connections", when: !url.isEmpty, run: testConnection)
        add("Edit current profile", "Connections", when: connected && profileStoreReady, run: editCurrentProfile)
        add("Disconnect", "Connections", when: connected && availableToSwitch, run: disconnect)
        add("Configure SSH", "Connections") { showSsh = true }
        add("Refresh schema", "Object explorer", when: connected && !busy, run: refreshSchema)
        add("Run current statement", "Query", when: canRun) { showingHome = false; runSQL(explain: false) }
        add("Run all statements", "Query", when: canRun) { showingHome = false; runSQL(explain: false, all: true) }
        add("Show SQL results", "Query", when: !busy) { showingHome = false; showTab() }
        add("Explain query plan", "Query", when: canRun) { showingHome = false; runSQL(explain: true) }
        add("Format SQL", "Query", when: draft) { showingHome = false; formatSQL() }
        add("Complete SQL", "Query and completions") { showingHome = false; completeSQL() }
        add("Save snippet", "Query", when: draft, run: beginSnippet)
        add("Reopen closed query", "Query", when: !library.closed.isEmpty, run: reopenTab)
        add("Move tab left", "Query", when: activeTab > 0) { moveActiveTab(by: -1) }
        add("Move tab right", "Query", when: activeTab < tabs.count - 1) { moveActiveTab(by: 1) }
        add("Query library", "Query and saved snippets") { queryPanel = .library }
        add("Query history", "Activity") { openActivity(.history) }
        add("Chart results", "Results", when: !visibleRows.isEmpty, run: openNewChart)
        add("Saved charts", "Query", when: !tabs[activeTab].charts.isEmpty) { showSavedCharts = true }
        add("Open SQL file", "Query", run: openSQLFile)
        add("Save SQL file", "Query", run: saveSQLFile)
        add("Export CSV", "Results", when: !result.columns.isEmpty) { exportRows(asJSON: false) }
        add("Export JSON", "Results", when: !result.columns.isEmpty) { exportRows(asJSON: true) }
        add("Copy selected row as JSON", "Results", when: selectedRow != nil, run: copySelectedRow)
        add("Copy selection", "Results and table rows", when: !checkedRows.isEmpty || selectedRow != nil, run: copyResultSelection)
        add("Extensions", "PostgreSQL extension inventory", when: !busy, run: openExtensions)
        for item in installedDestinations { add(item.title, "In this database") { openInstalledExtension(item) } }
        add("Current sessions", "Activity") { openActivity(.sessions) }
        add("Largest tables", "Activity", when: connected) { showCatalogue("Largest tables", sql: Database.largestTables) }
        add("Indexes with zero scans", "Activity", when: connected) {
            showCatalogue("Indexes with zero scans", sql: Database.idleIndexes)
        }
        add("Query this table in SQL", "Tables", when: selected != nil, run: openTableDraft)
        add("Refresh table view", "Tables", when: canRefreshTableView, run: refreshTableView)
        add("Resume last table", "Tables", when: connected && !busy && activeProfile != nil && lastRelation != nil) {
            showingHome = false
            resumeLastRelation()
        }
        add("Relationship diagram", "Tables and foreign keys", when: selected != nil) { showRelationshipDiagram = true }
        add("Table overview", "Tables", when: connected && selected != nil) {
            showingHome = false
            selectTableView(.overview)
        }
        if let row = selectedRow, connected, resultRelation != nil, visibleRows.contains(row) {
            add("Follow foreign key", "Tables and foreign keys") { showingHome = false; openReferences(row) }
        }
        for profile in SavedConnection.ordered(profiles) where availableToSwitch {
            let duplicate = profiles.filter { $0.name == profile.name }.count > 1
            let name = duplicate ? "\(profile.displayName) · \(profile.id.uuidString.prefix(8))" : profile.displayName
            let detail = ["Saved connection", profile.endpoint, profile.tag ?? ""].filter { !$0.isEmpty }.joined(separator: " · ")
            add("Connect / \(name)", detail) { prepareSavedConnection(profile) }
        }
        for table in relations {
            add("Browse / \(table.qualified)", "Table · \(table.schema)") {
                showingHome = false
                openRelationshipTable(table)
            }
        }
        for (index, tab) in tabs.enumerated() where tab.favorite {
            add("Favorite / \(tab.title)", "Query tab \(index + 1)") {
                showingHome = false
                activeTab = index
                showTab()
                saveDrafts()
                editorFocusRequest += 1
            }
        }
        return commands
    }

    private func runSelectedCommand() {
        let command = selectedCommand
        selectedCommand = nil
        if !busy { command?.run() }
    }

    private func prepareProfile(_ profile: SavedConnection?) {
        url = profile?.address ?? ""
        password = ""
        configuredSsh = profile?.ssh
        enteredSshSecret = ""
    }

    private func prepareSavedConnection(_ profile: SavedConnection, reconnect: Bool = false) {
        guard !busy else { return }
        if !reconnect, activeProfileSettings?.matchesSessionSettings(profile) == true {
            showingHome = false
            status = "Using active session · \(profile.name)"
            _ = resumeWorkspaceTool()
            return
        }
        guard pending.isEmpty else { return }
        selectedProfile = profile.id
        prepareProfile(profile)
        if !retryPassword.contains(profile.id), profile.rememberPassword == true ||
            !sessionProfilePasswords.password(for: profile, address: profile.address, route: profile.ssh).isEmpty { connect() }
        else { passwordFocused = true }
    }

    private func closeConnectionLibrary(_ next: ConnectionLibraryAction) {
        afterConnectionLibrary = next
        showConnections = false
    }

    private func finishConnectionLibrary() {
        let action = afterConnectionLibrary
        afterConnectionLibrary = nil
        switch action {
        case .connect(let id, let reconnect):
            if let profile = profiles.first(where: { $0.id == id }) { prepareSavedConnection(profile, reconnect: reconnect) }
        case .disconnect:
            disconnect()
        case .new:
            connectionEditor = ConnectionEditorRequest()
        case .edit(let id):
            if let profile = profiles.first(where: { $0.id == id }) {
                connectionEditor = ConnectionEditorRequest(original: profile)
            }
        case .remove(let id):
            profileToRemove = profiles.first { $0.id == id }
        case nil:
            break
        }
    }

    private func saveConnectionDetails(_ id: UUID, _ name: String, _ tag: String, _ favorite: Bool, _ production: Bool) throws {
        let label = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard profileStoreReady, let index = profiles.firstIndex(where: { $0.id == id }) else {
            throw DatabaseError(message: "The saved connection is unavailable.")
        }
        guard !label.isEmpty else { throw DatabaseError(message: "Enter a connection name.") }
        var updated = profiles
        updated[index].name = label
        updated[index].tag = tag.trimmingCharacters(in: .whitespacesAndNewlines)
        updated[index].favorite = favorite
        updated[index].production = production
        try store.saveProfiles(updated)
        profiles = updated
        if connection != nil && id == activeProfile { activeProduction = production }
    }

    private func duplicateConnection(_ id: UUID) throws -> UUID {
        guard profileStoreReady, let original = profiles.first(where: { $0.id == id }) else {
            throw DatabaseError(message: "The saved connection is unavailable.")
        }
        let profile = try original.duplicate()
        let updated = profiles + [profile]
        try store.saveProfiles(updated)
        profiles = updated
        return profile.id
    }

    private func saveFromConnectionEditor(_ selection: SavedConnection, password: String, sshSecret: String,
                                          open: Bool = false) async throws {
        guard profileStoreReady, !busy else { throw DatabaseError(message: "The connection library is unavailable.") }
        guard !open || pending.isEmpty else { throw DatabaseError(message: "Apply or discard staged changes before connecting.") }
        var candidate = selection
        let index = profiles.firstIndex(where: { $0.id == candidate.id })
        let original = index.map { profiles[$0] }
        let priorAddress = try original.map { try Database.savedAddress($0.address) }
        let changed = priorAddress != candidate.address || original?.ssh != candidate.ssh
        let sameRoute = original.map { candidate.usesRoute(of: $0) } == true
        let remember = candidate.rememberPassword == true
        let previouslyRemembered = original?.rememberPassword == true
        if remember && password.isEmpty && (priorAddress != candidate.address || !sameRoute || !previouslyRemembered) {
            throw DatabaseError(message: "Enter a password or clear Remember password for this connection.")
        }
        let hasNewSecret = remember && !password.isEmpty
        if hasNewSecret { candidate.passwordID = UUID() }
        else if !remember { candidate.passwordID = nil }
        let passwordKey = candidate.passwordKey
        let remembersSsh = candidate.ssh?.rememberSecret == true
        let previouslyRememberedSsh = original?.ssh?.rememberSecret == true
        if remembersSsh && sshSecret.isEmpty {
            guard let former = original?.ssh, previouslyRememberedSsh,
                  candidate.ssh?.matchesAuthentication(former) == true else {
                throw DatabaseError(message: "Enter the SSH password or passphrase or clear Remember SSH secret.")
            }
        }
        let hasNewSshSecret = remembersSsh && !sshSecret.isEmpty
        if hasNewSshSecret { candidate.sshSecretID = UUID() }
        else if !remembersSsh { candidate.sshSecretID = nil }
        let sshKey = candidate.sshSecretKey
        busy = true
        defer { busy = false }
        let prepared: PreparedConnection?
        if open {
            let reusable = priorAddress == selection.address && sameRoute && remember ? original : nil
            let connectionPassword = password.isEmpty ? sessionProfilePasswords.password(for: selection, address: selection.address, route: selection.ssh) : password
            let route = try await SshHostKeyTrust.verify(selection.ssh)
            prepared = try await Task.detached {
                try Self.prepareConnection(selection.address, password: connectionPassword, reusable: reusable,
                                           ssh: route, sshSecret: sshSecret, profile: original)
            }.value
            candidate.ssh = prepared?.transport.settings
            candidate.lastConnected = Date()
        } else {
            prepared = nil
        }
        var updated = profiles
        if let index { updated[index] = candidate }
        else { updated.append(candidate) }
        let saved = updated
        let workspaceStore = store
        let removed = try await Task.detached {
            var additions: [(ProfileCredentialKey, String)] = []
            if hasNewSecret { additions.append((.init(id: passwordKey), password)) }
            if hasNewSshSecret { additions.append((.init(id: sshKey, ssh: true), sshSecret)) }
            return try ProfilePasswords().saveProfiles(saved, in: workspaceStore, adding: additions,
                                                        retiring: original?.credentialKeys ?? [])
        }.value
        profiles = saved
        connectionFailures[candidate.id] = nil
        retryPassword.remove(candidate.id)
        if candidate.passwordPolicy != .session || priorAddress != candidate.address || !sameRoute || !password.isEmpty {
            sessionProfilePasswords.remove(candidate.id)
        }
        if let prepared {
            selectedProfile = candidate.id
            url = candidate.address
            finishConnecting(candidate.address, profile: candidate, prepared: prepared, recordRecent: false)
            if !removed { status += " An old credential could not be removed from Keychain." }
            resumeOutputAfterEditor = true
            return
        }
        if selectedProfile == candidate.id && url == original?.address { prepareProfile(candidate) }
        if connection != nil && activeProfile == candidate.id && !changed { activeProduction = candidate.production == true }
        status = changed && connection != nil && activeProfile == candidate.id ?
            "Profile saved. The active session still uses its earlier endpoint." : "Saved \(candidate.name)."
        if !removed { status += " An old credential could not be removed from Keychain." }
    }

    private func testFromConnectionEditor(_ candidate: SavedConnection, original: SavedConnection?,
                                          password: String, sshSecret: String) async throws -> (String, SshSettings?) {
        let entered = password.isEmpty ? sessionProfilePasswords.password(for: candidate, address: candidate.address, route: candidate.ssh) : password
        let route = try await SshHostKeyTrust.verify(candidate.ssh)
        let worker = Task.detached {
            try Task.checkCancellation()
            let prior = try original.map { try Database.savedAddress($0.address) }
            let sameRoute = original.map { candidate.usesRoute(of: $0) } == true
            let reusable = prior == candidate.address && sameRoute && candidate.rememberPassword == true ? original : nil
            let credential = try Self.connectionCredential(for: candidate.address, entered: entered, profile: reusable)
            try Task.checkCancellation()
            let transport = try Self.transport(for: candidate.address, config: route, entered: sshSecret, profile: original)
            let report = try Database.probeConnection(transport.address, password: credential)
            return withExtendedLifetime(transport) { (report + (transport.tunnel == nil ? "" : " · SSH"), transport.settings) }
        }
        return try await withTaskCancellationHandler {
            try await worker.value
        } onCancel: {
            worker.cancel()
        }
    }

    private func editCurrentProfile() {
        let profile = connectedProfile
        profileName = profile?.name ?? endpoint
        profileProduction = profile?.production == true
        profilePasswordPolicy = profile?.passwordPolicy ?? .ask
        profileError = ""
        askingForName = true
    }

    private func caretByteOffset(_ tab: QueryTab) -> Int {
        let text = tab.sql as NSString
        return text.substring(to: min(tab.selection.location, text.length)).utf8.count
    }

    private func currentSQLRange(_ tab: QueryTab) -> Range<Int>? {
        let text = tab.sql as NSString
        let start = min(tab.selection.location, text.length)
        let count = min(tab.selection.length, text.length - start)
        let selected = text.substring(with: NSRange(location: start, length: count))
        if !selected.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            let offset = text.substring(to: start).utf8.count
            return offset..<(offset + selected.utf8.count)
        }
        return SQLLanguage.currentRange(tab.sql, caret: caretByteOffset(tab))
    }

    private func formatSQL() {
        let tab = tabs[activeTab]
        let current = tab.sql as NSString
        let start = min(tab.selection.location, current.length)
        let length = min(tab.selection.length, current.length - start)
        if length > 0 {
            let range = NSRange(location: start, length: length)
            let replacement = SQLLanguage.format(current.substring(with: range))
            tabs[activeTab].sql = current.replacingCharacters(in: range, with: replacement)
            tabs[activeTab].selection = NSRange(location: start, length: (replacement as NSString).length)
        } else {
            tabs[activeTab].sql = SQLLanguage.format(tab.sql)
        }
        saveDrafts()
    }

    private func completeSQL() {
        guard !busy else { return }
        let tab = tabs[activeTab]
        let caret = caretByteOffset(tab)
        guard let context = SQLLanguage.completionContext(tab.sql, caret: caret) else {
            status = "Place the caret outside a quoted value or comment."
            return
        }
        let bytes = Array(tab.sql.utf8)
        let prefix = String(decoding: bytes[context.range], as: UTF8.self)
        let qualifier = context.qualifier
        completionRequest = (tab.id, tab.sql, context.range)
        guard let connection else {
            suggestions = qualifier == nil ? SQLLanguage.complete(prefix, catalog: []) : []
            showCompletions = true
            return
        }
        let credential = sessionPassword
        busy = true
        Task { @MainActor in
            defer { busy = false }
            do {
                let catalog = try await Task.detached {
                    try Database.completions(connection, password: credential, prefix: prefix, qualifier: qualifier)
                }.value
                suggestions = qualifier == nil ? SQLLanguage.complete(prefix, catalog: catalog) : catalog
            } catch {
                status = error.localizedDescription
                suggestions = qualifier == nil ? SQLLanguage.complete(prefix, catalog: []) : []
            }
            guard tabs.indices.contains(activeTab), tabs[activeTab].id == tab.id,
                  tabs[activeTab].sql.utf8.elementsEqual(tab.sql.utf8) else { return }
            showCompletions = true
        }
    }

    private var completionSheet: some View {
        VStack(alignment: .leading) {
            HStack {
                Text("SQL completions").font(.title2.bold())
                Spacer()
                Button("Close") { showCompletions = false }.keyboardShortcut(.cancelAction)
            }
            if suggestions.isEmpty {
                Text("No matches.").foregroundStyle(.secondary)
            } else {
                List(suggestions) { suggestion in
                    Button {
                        showCompletions = false
                        guard let request = completionRequest, tabs.indices.contains(activeTab),
                              tabs[activeTab].id == request.tab,
                              tabs[activeTab].sql.utf8.elementsEqual(request.source.utf8) else { return }
                        var bytes = Array(request.source.utf8)
                        bytes.replaceSubrange(request.range, with: suggestion.insertion.utf8)
                        let end = request.range.lowerBound + suggestion.insertion.utf8.count
                        let caret = (String(decoding: bytes.prefix(end), as: UTF8.self) as NSString).length
                        tabs[activeTab].sql = String(decoding: bytes, as: UTF8.self)
                        tabs[activeTab].selection = NSRange(location: caret, length: 0)
                        saveDrafts()
                    } label: {
                        HStack {
                            Text(suggestion.label).font(.system(.body, design: .monospaced))
                            Spacer()
                            Text(suggestion.kind).foregroundStyle(.secondary)
                        }
                    }.buttonStyle(.plain)
                }
            }
        }.padding().frame(minWidth: 500, minHeight: 340)
    }

    private var rowActions: some View {
        HStack {
            if let resultRelation, resultRelation == selected, section == .rows {
                Button { browse(page: tablePage - 1) } label: { Image(systemName: "chevron.left") }
                    .accessibilityLabel("Previous page").help("Previous page")
                    .disabled(busy || tablePage == 0 || !pending.isEmpty)
                Button { browse(page: tablePage + 1) } label: { Image(systemName: "chevron.right") }
                    .accessibilityLabel("Next page").help("Next page")
                    .disabled(busy || !result.truncated || !pending.isEmpty)
                Text("Page \(tablePage + 1) · \(result.rows.count) rows")
                    .help(resultRelation.keyed ? "Primary-key order" : "Page order can vary without a primary key.")
            }
            Toggle("Enable row edits", isOn: $allowRowEdits)
                .disabled(connection == nil || busy)
            Button("Stage insert") { beginChange(.insert) }
                .disabled(!canStageInsert)
            Button("Stage update") { beginChange(.update) }
                .disabled(!canEditSelectedRow)
            Button(checkedRows.isEmpty ? "Stage delete" : "Stage delete (\(checkedRows.count))", action: beginDeleteRows)
                .disabled(deleteRows.isEmpty || !canSelectDeletions)
            Spacer()
        }
    }

    private var stagedChangesBar: some View {
        let note = result.partialProjection ? "Showing columns readable by this role. Staging row changes requires table-wide SELECT."
            : resultRelation?.rowEditNote(enabled: allowRowEdits, access: result.rowEditAccess)
        let summary = pending.isEmpty ? note ?? RowChange.batchSummary(pending) : RowChange.batchSummary(pending)
        return HStack {
            Text(summary).font(.callout.monospacedDigit())
            Spacer()
            Button("Discard batch…") { confirmingDiscard = true }
                .disabled(pending.isEmpty || busy)
            Button(allowRowEdits && !stagedTargetUnavailable ? "Review & apply" : "Review changes") { reviewChanges = true }
                .disabled(pending.isEmpty || busy)
        }
        .padding(8).background(.regularMaterial, in: RoundedRectangle(cornerRadius: 6))
    }

    private var canEditSelectedRow: Bool {
        canStageKeyedRows && result.rowEditAccess?.update != false && selectedSnapshotRow != nil
    }

    private var canStageInsert: Bool {
        allowRowEdits && !busy && resultRelation?.editable == true && result.rowEditAccess?.insert != false
    }

    private var canStageKeyedRows: Bool {
        allowRowEdits && !busy && resultRelation?.editable == true && resultRelation?.keyed == true
    }

    private var selectedSnapshotRow: Int? {
        guard let selectedRow, result.snapshots.indices.contains(selectedRow), visibleRows.contains(selectedRow) else { return nil }
        return selectedRow
    }

    private var canSelectDeletions: Bool {
        canStageKeyedRows && result.rowEditAccess?.delete != false
    }

    private var deleteRows: [Int] {
        if checkedRows.isEmpty { return selectedSnapshotRow.map { [$0] } ?? [] }
        return visibleRows.filter { checkedRows.contains($0) && result.snapshots.indices.contains($0) }
    }

    private func changeForRow(_ row: Int, relation: Relation, kind: RowChange.Kind) -> RowChange {
        let fields = result.columns.indices.map { column in
            RowFieldValue(name: result.columns[column], text: result.isNull(row: row, column: column) ? nil : result.rows[row][column])
        }
        let key = result.primaryKey.compactMap { name in fields.first { $0.name == name } }
        return RowChange(relation: relation, kind: kind, original: result.snapshots[row], rowSnapshot: fields, targetKey: key)
    }

    private func beginDeleteRows() {
        guard canSelectDeletions, let relation = resultRelation else { return }
        let changes = deleteRows.map { changeForRow($0, relation: relation, kind: .delete) }
            .filter { change in !pending.contains { $0.targetsSameRow(as: change) } }
        guard !changes.isEmpty else {
            status = "The selected rows already have staged changes."
            return
        }
        deleteDraft = DeleteDraft(changes: changes)
    }

    private func deleteSheet(_ draft: DeleteDraft) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(draft.changes.count == 1 ? "Stage row deletion" : "Stage \(draft.changes.count) row deletions")
                .font(.title2.bold())
            Text("The selected rows will be added to the batch for review.").foregroundStyle(.secondary)
            List(draft.changes) { change in
                Text(change.original).font(.system(.body, design: .monospaced)).textSelection(.enabled)
            }.frame(minHeight: 120)
            HStack {
                Button("Cancel") { deleteDraft = nil }.keyboardShortcut(.cancelAction)
                Spacer()
                Button("Stage deletions") {
                    pending.append(contentsOf: draft.changes)
                    checkedRows.removeAll()
                    deleteDraft = nil
                    status = draft.changes.count == 1 ? "One deletion staged for review" :
                        "\(draft.changes.count) deletions staged for review"
                }
            }
        }.padding(18).frame(width: 580, height: 360)
    }

    private func beginChange(_ kind: RowChange.Kind) {
        guard allowRowEdits, !busy, let connection, let relation = resultRelation, relation.editable else { return }
        let change: RowChange
        if kind == .insert {
            guard canStageInsert else { return }
            change = RowChange(relation: relation, kind: kind)
        } else {
            guard canEditSelectedRow, let selectedRow else { return }
            change = changeForRow(selectedRow, relation: relation, kind: kind)
            if pending.contains(where: { $0.targetsSameRow(as: change) }) {
                status = "This row already has a staged change."
                return
            }
        }
        let original = Dictionary(uniqueKeysWithValues: (change.rowSnapshot ?? []).compactMap { field in
            field.text.map { (field.name, $0) }
        })
        let password = sessionPassword
        busy = true
        status = "Reading editable columns…"
        Task { @MainActor in
            defer { busy = false }
            do {
                let columns = try await Task.detached {
                    try Database.editableColumns(relation, insert: kind == .insert, uri: connection, password: password)
                }.value
                stageDraft = RowEditorRequest(change: change, columns: columns, original: original)
                status = "Review the column values before staging."
            } catch {
                status = error.localizedDescription
            }
        }
    }

    private func stageChange(_ change: RowChange) {
        pending.append(change)
        status = "\(pending.count) changes staged"
    }

    private func removeStagedChange(_ change: RowChange) {
        pending.removeAll { $0.id == change.id }
    }

    private var reviewSheet: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                RowdyArt(pose: "06-review-changes", size: 48)
                Text("Review changes").font(.title2.bold())
            }
            Text(endpoint)
            if activeProduction { productionWarning }
            Text(RowChange.batchSummary(pending)).font(.callout.monospacedDigit())
            Text(stagedTargetUnavailable ? "A staged table changed or is no longer visible. Remove changes for that table to apply the remaining batch."
                : allowRowEdits ? "PostgreSQL applies this batch in one transaction. A conflict rolls back the batch."
                : "You can inspect or remove staged changes. Close this review and enable row edits to apply them.")
            List(pending) { change in
                VStack(alignment: .leading) {
                    Text("\(change.kind.rawValue) · \(change.relation.qualified)").font(.headline)
                    if change.kind != .delete { Text(change.reviewValues).textSelection(.enabled) }
                    if !change.original.isEmpty {
                        DisclosureGroup(change.kind == .delete ? "Row to delete" : "Original row") {
                            Text(change.original).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                        }
                    }
                    Button("Remove change") { removeStagedChange(change) }
                }
            }
            HStack {
                Button("Close") { reviewChanges = false }.keyboardShortcut(.cancelAction)
                Button("Discard batch…", role: .destructive) { confirmingDiscardInReview = true }.disabled(pending.isEmpty)
                Spacer()
                Button(pending.count == 1 ? "Apply 1 change" : "Apply \(pending.count) changes", action: applyPending)
                    .disabled(!canApplyPending)
            }
        }.padding().frame(minWidth: 620, minHeight: 400)
            .alert("Discard staged changes?", isPresented: $confirmingDiscardInReview) {
                Button("Cancel", role: .cancel) {}
                Button("Discard batch", role: .destructive, action: discardPending)
            } message: {
                Text("Discard \(pending.count) changes from this batch?")
            }
    }

    private func discardPending() {
        guard !busy, !pending.isEmpty else { return }
        pending.removeAll()
        reviewChanges = false
        status = "Staged changes discarded"
    }

    private var productionWarning: some View {
        Label("Production connection", systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange)
    }

    private var stagedTargetUnavailable: Bool {
        pending.contains { $0.relation.objectID != nil && !relations.contains($0.relation) }
    }

    private var canApplyPending: Bool {
        connection != nil && allowRowEdits && !busy && !pending.isEmpty && !stagedTargetUnavailable
    }

    private func applyPending() {
        guard let connection, canApplyPending else { return }
        let password = sessionPassword
        let batch = pending
        let cancellation = SQLCancellation(kind: .stagedChanges)
        let relation = resultRelation == selected && section == .rows ? resultRelation : nil
        let page = tablePage
        reviewChanges = false
        busy = true
        sqlCancellation = cancellation
        status = "Applying staged changes…"
        Task { @MainActor in
            defer { finishSQL() }
            do {
                try await Task.detached {
                    try Database.apply(batch, uri: connection, password: password, cancellation: cancellation) {
                        Task { @MainActor in
                            guard sqlCancellation === cancellation else { return }
                            sqlCancellation = nil
                            status = "Committing staged changes…"
                        }
                    }
                }.value
            } catch {
                status = error.localizedDescription
                return
            }
            sqlCancellation = nil
            pending.removeAll()
            let committed = "Committed \(batch.count) staged changes."
            guard let relation else {
                present(QueryResult(), title: "Query results")
                status = committed
                return
            }
            do {
                let (response, index) = try await Task.detached {
                    let current = try Database.browse(relation, page: page, uri: connection, password: password)
                    if page > 0 && current.rows.isEmpty {
                        return (try Database.browse(relation, uri: connection, password: password), 0)
                    }
                    return (current, page)
                }.value
                present(response, title: "\(relation.qualified) · Rows", inspection: relation)
                resultRelation = relation
                tablePage = index
                status = committed
            } catch {
                present(QueryResult(), title: "\(relation.qualified) · Rows")
                status = "\(committed) Could not reload rows. \(error.localizedDescription)"
            }
        }
    }

    private var visibleRows: [Int] { gridOptions.visibleRows(in: result) }

    private var resultTools: some View {
        HStack {
            TextField("Search loaded rows", text: $gridOptions.search)
                .textFieldStyle(.roundedBorder).frame(maxWidth: 300)
            Button("Reset view") { gridOptions = ResultGridOptions() }
                .disabled(gridOptions.search.isEmpty && gridOptions.filters.isEmpty && gridOptions.sort == nil)
            Button("Copy selection", action: copyResultSelection)
                .disabled(checkedRows.isEmpty && selectedRow == nil)
            Spacer()
            Text("\(visibleRows.count) of \(result.rows.count) loaded rows")
                .font(.caption).foregroundStyle(.secondary)
        }.disabled(busy)
    }

    private func columnFilter(_ index: Int) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Filter \(result.columns[index])").font(.headline)
            TextField("Contains, =exact, or @NULL", text: $filterText)
                .textFieldStyle(.roundedBorder)
            HStack {
                Button("Clear filter") {
                    gridOptions.filters.removeValue(forKey: index)
                    filterColumn = nil
                }.disabled(gridOptions.filters[index] == nil)
                Spacer()
                Button("Cancel") { filterColumn = nil }.keyboardShortcut(.cancelAction)
                Button("Apply") {
                    gridOptions.filters[index] = filterText.isEmpty ? nil : filterText
                    filterColumn = nil
                }.keyboardShortcut(.defaultAction)
            }
        }.padding(18).frame(width: 420)
    }

    private func resultHeader(_ column: Int) -> some View {
        let sort = gridOptions.sort?.column == column ? (gridOptions.sort?.descending == true ? " ↓" : " ↑") : ""
        let filtered = gridOptions.filters[column] != nil
        return HStack(spacing: 0) {
            Menu {
                Button("Sort ascending") { gridOptions.sort = .init(column: column, descending: false) }
                Button("Sort descending") { gridOptions.sort = .init(column: column, descending: true) }
                if !sort.isEmpty { Button("Clear sort") { gridOptions.sort = nil } }
                Divider()
                Button(filtered ? "Edit filter…" : "Filter column…") {
                    filterText = gridOptions.filters[column] ?? ""
                    filterColumn = FilterColumn(id: column)
                }
            } label: {
                HStack(spacing: 4) {
                    if filtered { Image(systemName: "line.3.horizontal.decrease.circle.fill").accessibilityHidden(true) }
                    Text(result.columns[column] + sort).fontWeight(.semibold).lineLimit(1)
                }
            }
            .menuStyle(.borderlessButton)
            .padding(8)
            .frame(maxWidth: .infinity, alignment: .leading)
            .help(filtered ? "Column filtered" : "Sort or filter this column")
            .disabled(busy)
            ResultColumnGrip(name: result.columns[column], width: Binding(
                get: { resultColumnWidth(column) }, set: { resultColumnWidths[column] = $0 }))
        }.frame(width: resultColumnWidth(column))
    }

    private func resultColumnWidth(_ column: Int) -> CGFloat {
        resultColumnWidths[column] ?? ResultColumnGrip.initialWidth(result.columns[column])
    }

    private var results: some View {
        let rows = visibleRows
        return VStack(alignment: .leading, spacing: 4) {
            ScrollView([.horizontal, .vertical]) {
                Grid(alignment: .leading, horizontalSpacing: 0, verticalSpacing: 1) {
                    GridRow {
                        Text("Select").font(.caption).padding(.horizontal, 6)
                        ForEach(result.columns.indices, id: \.self) { column in
                            resultHeader(column)
                        }
                    }.background(rowHighlight.opacity(highContrast ? 0.24 : 0.10))
                    ForEach(rows, id: \.self) { row in
                        GridRow {
                            Toggle("Select row \(row + 1)", isOn: Binding(
                                get: { checkedRows.contains(row) },
                                set: { value in
                                    if value { checkedRows.insert(row) } else { checkedRows.remove(row) }
                                }
                            )).toggleStyle(.checkbox).labelsHidden().padding(.horizontal, 6).disabled(busy)
                            ForEach(result.rows[row].indices, id: \.self) { column in
                                resultCell(row: row, column: column)
                            }
                        }
                        .background(selectedRow == row ? rowHighlight.opacity(highContrast ? 0.35 : 0.22) : .clear)
                        .contentShape(Rectangle())
                        .onTapGesture { selectedRow = row }
                        .accessibilityAddTraits(.isButton)
                        .accessibilityAction { selectedRow = row }
                    }
                }
            }
            if rows.isEmpty && !result.rows.isEmpty {
                Text("No loaded rows match these filters.").foregroundStyle(.secondary).padding(.horizontal, 8)
            }
        }
    }

    private var inspector: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 10) {
                Text("Row inspector").font(.headline)
                if let selectedRow, result.rows.indices.contains(selectedRow) {
                    Button("Copy row as JSON", action: copySelectedRow).disabled(busy)
                    if resultRelation != nil {
                        Button("Follow foreign key…") { openReferences(selectedRow) }
                            .disabled(busy)
                    }
                    ForEach(result.columns.indices, id: \.self) { index in
                        VStack(alignment: .leading) {
                            Text(result.columns[index]).font(.caption).foregroundStyle(.secondary)
                            Text(result.isNull(row: selectedRow, column: index) ? "SQL NULL" : result.rows[selectedRow][index])
                                .textSelection(.enabled)
                        }
                    }
                } else {
                    Text("Select a row to inspect its values.").foregroundStyle(.secondary)
                }
                Divider()
                Label(allowRowEdits ? "Row changes require review" : "Write actions are disabled",
                      systemImage: allowRowEdits ? "lock.open" : "lock")
                    .font(.caption).foregroundStyle(.secondary)
            }.frame(maxWidth: .infinity, alignment: .leading).padding(10)
        }
    }

    private func resultCell(row: Int, column: Int) -> some View {
        let value = result.isNull(row: row, column: column) ? nil : result.rows[row][column]
        return Text(value ?? "∅").lineLimit(1)
            .help(value ?? "SQL NULL")
            .padding(8).frame(width: resultColumnWidth(column), alignment: .leading)
            .contentShape(Rectangle())
            .onTapGesture(count: 2) { inspectCell(row: row, column: column) }
            .contextMenu {
                Button("Inspect cell") { inspectCell(row: row, column: column) }
                Button("Copy cell") { copyCell(value ?? "NULL") }
                Button("Filter to this value") { gridOptions.filters[column] = value.map { "=" + $0 } ?? "@NULL" }
                if resultRelation != nil {
                    Button("Follow foreign key…") { openReferences(row, column: result.columns[column]) }.disabled(busy)
                }
            }
            .accessibilityAction(named: Text("Inspect cell")) { inspectCell(row: row, column: column) }
    }

    private func inspectCell(row: Int, column: Int) {
        guard result.rows.indices.contains(row), result.columns.indices.contains(column) else { return }
        let value = result.isNull(row: row, column: column) ? nil : result.rows[row][column]
        inspectedCell = InspectedCell(column: result.columns[column], value: value)
    }

    private func copyCell(_ value: String) {
        NSPasteboard.general.clearContents()
        status = NSPasteboard.general.setString(value, forType: .string) ? "Cell value copied." : "Could not copy the cell."
    }

    private func openActivity(_ section: ActivityView.Section) {
        rememberWorkspaceOutput(.activity)
        activitySection = section
        showActivity = true
    }

    private func openWorkspaceVectorLab() {
        guard connection != nil else { return }
        if installedDestinations.contains(where: { $0.name == "vector" }) { rememberWorkspaceOutput(.vectorLab) }
        showVectorLab = true
    }

    private var activitySheet: some View {
        let credential = sessionPassword, session = tunnel
        let readSessions: (() async throws -> QueryResult)? = connection.map { address in
            {
                try await Task.detached {
                    try withExtendedLifetime(session) {
                        try Database.read(address, sql: Database.sessions, password: credential)
                    }
                }.value
            }
        }
        let historyScope = profiles.first { $0.id == activeProfile }?.name ??
            (activeProfile == nil ? "Scratch workspace" : "Previous workspace")
        return ActivityView(endpoint: endpoint, historyScope: historyScope, historyWritable: workspaceWritable,
                            history: $history, section: activitySection, otherHistories: {
            try store.otherQueryHistories(excluding: activeProfile).map { group in
                let name = profiles.first { $0.id == group.profileID }?.name ??
                    (group.profileID == nil ? "Scratch workspace" : "Removed connection")
                return (name, group.entries)
            }
        }, readSessions: readSessions,
                            openQuery: { entry in
            showingHome = false
            addTab(SQLDraft(title: "From history", sql: entry.sql))
            editorFocusRequest += 1
        }, clearHistory: { all in
            guard workspaceWritable else { throw DatabaseError(message: "The query history file could not be read.") }
            let others = all ? try store.otherQueryHistories(excluding: activeProfile) : []
            try store.saveWorkspace(workspaceSnapshot(history: []), for: activeProfile)
            history.removeAll()
            var failed = 0
            for group in others {
                do { try store.clearStoredQueryHistory(for: group.profileID) }
                catch { failed += 1 }
            }
            if failed > 0 {
                throw DatabaseError(message: "Could not clear history for \(failed) workspaces.")
            }
        })
    }

    private func editTabDetails() {
        let tab = tabs[activeTab]
        queryName = tab.title
        queryFavorite = tab.favorite
        queryPanel = .details
    }

    private func beginSnippet() {
        let tab = tabs[activeTab]
        let text = tab.sql as NSString
        let start = min(tab.selection.location, text.length)
        let length = min(tab.selection.length, text.length - start)
        let picked = text.substring(with: NSRange(location: start, length: length))
        snippetSQL = picked.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? tab.sql : picked
        guard !snippetSQL.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            status = "Enter some SQL before saving a snippet."
            return
        }
        queryName = tab.title
        queryPanel = .saveSnippet
    }

    private func queryNameSheet(_ panel: QueryPanel) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(panel == .details ? "Query details" : "Save to query library").font(.title2.bold())
            TextField(panel == .details ? "Query name" : "Snippet name", text: $queryName)
            if panel == .details { Toggle("Favorite this query", isOn: $queryFavorite) }
            HStack {
                Button("Cancel") { queryPanel = nil }.keyboardShortcut(.cancelAction)
                Spacer()
                Button("Save") {
                    let name = queryName.trimmingCharacters(in: .whitespacesAndNewlines)
                    guard !name.isEmpty else { return }
                    if panel == .details {
                        tabs[activeTab].title = name
                        tabs[activeTab].favorite = queryFavorite
                        saveDrafts()
                    } else {
                        library.snippets.append(SavedSnippet(name: name, sql: snippetSQL))
                        if persistLibrary() { status = "Snippet saved locally." }
                    }
                    queryPanel = nil
                }.keyboardShortcut(.defaultAction)
            }
        }.padding().frame(minWidth: 410)
    }

    private var queryLibrarySheet: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Query library").font(.title2.bold())
                Spacer()
                Button("Close") { queryPanel = nil }.keyboardShortcut(.cancelAction)
            }
            if library.snippets.isEmpty {
                Text("No snippets yet. Save SQL from Query tools.").foregroundStyle(.secondary)
            } else {
                List(library.snippets) { snippet in
                    VStack(alignment: .leading, spacing: 6) {
                        Text(snippet.name).font(.headline)
                        Text(snippet.sql).font(.system(.body, design: .monospaced)).lineLimit(3)
                        HStack {
                            Button("Open in new tab") {
                                showingHome = false
                                addTab(SQLDraft(title: snippet.name, sql: snippet.sql))
                                queryPanel = nil
                                editorFocusRequest += 1
                            }
                            Button("Delete…") { snippetToDelete = snippet }
                        }
                    }
                }
            }
        }.padding().frame(minWidth: 595, minHeight: 350)
        .alert("Delete saved snippet?", isPresented: Binding(get: { snippetToDelete != nil }, set: {
            if !$0 { snippetToDelete = nil }
        })) {
            Button("Cancel", role: .cancel) { snippetToDelete = nil }
            Button("Delete", role: .destructive) {
                if let id = snippetToDelete?.id {
                    library.snippets.removeAll { $0.id == id }
                    _ = persistLibrary()
                }
                snippetToDelete = nil
            }
        } message: {
            Text(snippetToDelete?.name ?? "")
        }
    }

    @discardableResult private func persistLibrary() -> Bool {
        guard libraryWritable else {
            status = "The query library could not be read. Changes are available for this session."
            return false
        }
        do {
            try store.saveQueryLibrary(library)
            return true
        } catch {
            status = "Could not save the query library. \(error.localizedDescription)"
            return false
        }
    }

    private func connect() {
        guard !busy, !url.isEmpty, pending.isEmpty else { return }
        let candidate = url.trimmingCharacters(in: .whitespacesAndNewlines)
        let profile = profiles.first { $0.id == selectedProfile && $0.address == candidate }
        let config = configuredSsh, sshSecret = enteredSshSecret
        let reusable = profile?.acceptsRoute(config) == true ? profile : nil
        if password.isEmpty, let reusable, retryPassword.contains(reusable.id) {
            status = "Enter a password to retry this connection."
            passwordFocused = true
            return
        }
        let entered = password.isEmpty ? sessionProfilePasswords.password(for: profile, address: candidate, route: config) : password
        busy = true
        status = "Connecting to PostgreSQL…"
        Task { @MainActor in
            do {
                let route = try await SshHostKeyTrust.verify(config)
                let prepared = try await Task.detached {
                    try Self.prepareConnection(candidate, password: entered, reusable: reusable,
                                               ssh: route, sshSecret: sshSecret, profile: profile)
                }.value
                finishConnecting(candidate, profile: profile, prepared: prepared)
            } catch {
                let diagnostic = error as? ConnectionProbeFailure
                if let reusable {
                    connectionFailures[reusable.id] = diagnostic?.summary ?? "Could not open the saved connection. Review its endpoint settings."
                    if diagnostic?.stage == .signIn { retryPassword.insert(reusable.id) }
                }
                status = error.localizedDescription + (connection == nil ? "" : "\nThe active PostgreSQL session is still open.")
                busy = false
                return
            }
            busy = false
            resumeWorkspaceOutput()
        }
    }

    private struct ConnectionTransport: Sendable {
        let address: String
        let secret: String
        let settings: SshSettings?
        let tunnel: SshTunnel?
    }

    private struct PreparedConnection: Sendable {
        let response: QueryResult
        let installed: [String]
        let credential: String
        let transport: ConnectionTransport
    }

    nonisolated private static func prepareConnection(_ address: String, password: String, reusable: SavedConnection?,
                                                      ssh: SshSettings?, sshSecret: String, profile: SavedConnection?) throws -> PreparedConnection {
        let credential = try Self.connectionCredential(for: address, entered: password, profile: reusable)
        let transport = try Self.transport(for: address, config: ssh, entered: sshSecret, profile: profile)
        let workspace = try Database.workspaceCatalogue(transport.address, password: credential)
        return PreparedConnection(response: workspace.catalogue, installed: workspace.installed, credential: credential, transport: transport)
    }

    nonisolated private static func transport(for address: String, config: SshSettings?, entered: String,
                                             profile: SavedConnection?) throws -> ConnectionTransport {
        guard var settings = config else { return ConnectionTransport(address: address, secret: "", settings: nil, tunnel: nil) }
        do {
            var secret = entered
            if secret.isEmpty, let profile, let saved = profile.ssh, saved.rememberSecret,
               settings.matchesAuthentication(saved) {
                guard let stored = try ProfilePasswords().read(profile.sshSecretKey, ssh: true), !stored.isEmpty else {
                    throw DatabaseError(message: "Enter the SSH password or passphrase. Its Keychain item is missing.")
                }
                secret = stored
            }
            let target = try Database.tunnelTarget(address)
            let tunnel = try SshTunnel.open(settings, secret: secret, target: target.destination, targetPort: target.port)
            settings.hostKey = tunnel.recordedKey
            return ConnectionTransport(address: try Database.tunneledAddress(address, port: tunnel.port),
                                       secret: secret, settings: settings, tunnel: tunnel)
        } catch {
            throw ConnectionProbeFailure(stage: .ssh, details: error.localizedDescription)
        }
    }

    nonisolated private static func connectionCredential(for address: String, entered: String, profile: SavedConnection?) throws -> String {
        do { return try credential(for: address, entered: entered, profile: profile) }
        catch { throw ConnectionProbeFailure(stage: .signIn, details: error.localizedDescription) }
    }

    nonisolated private static func credential(for address: String, entered: String, profile: SavedConnection?) throws -> String {
        let credential = entered.isEmpty ? try Database.urlPassword(address) : entered
        guard credential.isEmpty, let profile, profile.rememberPassword == true else { return credential }
        guard let saved = try ProfilePasswords().read(profile.passwordKey), !saved.isEmpty else {
            throw DatabaseError(message: "Enter a password. This profile's Keychain item is missing.")
        }
        return saved
    }

    private func testConnection() {
        let candidate = url.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !busy, !candidate.isEmpty else { return }
        let profile = profiles.first { $0.id == selectedProfile && $0.address == candidate }
        let config = configuredSsh, sshSecret = enteredSshSecret
        let entered = password.isEmpty ? sessionProfilePasswords.password(for: profile, address: candidate, route: config) : password
        let reusable = profile?.acceptsRoute(config) == true ? profile : nil
        busy = true
        status = "Testing PostgreSQL connection…"
        Task { @MainActor in
            defer { busy = false }
            do {
                let route = try await SshHostKeyTrust.verify(config)
                let (response, settings) = try await Task.detached {
                    let credential = try Self.credential(for: candidate, entered: entered, profile: reusable)
                    let transport = try Self.transport(for: candidate, config: route, entered: sshSecret, profile: profile)
                    let response = try Database.read(transport.address, sql: "SELECT current_user", password: credential)
                    return withExtendedLifetime(transport) { (response, transport.settings) }
                }.value
                if let settings { configuredSsh = settings }
                status = "Connected to \(response.connectionLabel) as \(response.rows.first?.first ?? "unknown")" +
                    (settings == nil ? "." : " through SSH.")
            } catch { status = error.localizedDescription }
        }
    }

    private func finishConnecting(_ candidate: String, profile: SavedConnection?, prepared: PreparedConnection,
                                  recordRecent: Bool = true) {
        let response = prepared.response, transport = prepared.transport
        if let profile, profile.acceptsRoute(transport.settings) {
            connectionFailures[profile.id] = nil
            retryPassword.remove(profile.id)
        }
        if profile?.id != activeProfile {
            saveDrafts()
            restoreDrafts(profile?.id)
        }
        if profile == nil { lastRelation = nil }
        sourceURI = candidate
        activeProfileSettings = profile.flatMap {
            $0.address == candidate && $0.acceptsRoute(transport.settings) ? $0 : nil
        }
        connection = transport.address
        homeRequestID = UUID()
        homeSnapshot = nil
        installedDestinations = ExtensionInsight.destinations(for: prepared.installed)
        tunnel = transport.tunnel
        connectedSsh = transport.settings
        configuredSsh = transport.settings
        sessionSshSecret = transport.secret
        enteredSshSecret = ""
        activeProduction = profile?.production == true
        let reviewedWrites = profile?.allowsReviewedWrites(on: transport.settings) == true
        readOnlySQL = !reviewedWrites
        allowRowEdits = reviewedWrites
        resultRelation = nil
        inspectedRelation = nil
        sessionPassword = prepared.credential
        if let profile, profile.acceptsRoute(transport.settings) {
            sessionProfilePasswords.remember(prepared.credential, for: profile, address: candidate, route: transport.settings)
        }
        endpoint = response.connectionLabel + (transport.tunnel == nil ? "" : " · SSH")
        password = ""
        if profile == nil { url = "" }
        selected = nil
        search = ""
        result = QueryResult()
        selectedRow = nil
        checkedRows.removeAll()
        for index in tabs.indices {
            tabs[index].result = QueryResult()
            tabs[index].plans = []
            tabs[index].selectedPlan = nil
            tabs[index].resultTitle = "Query results"
            tabs[index].batch = []
            tabs[index].selectedResult = 0
        }
        relations = response.rows.map(Database.catalogueRelation)
        title = "Select a relation or run SQL"
        if workspaceWritable {
            status = reviewedWrites ? "PostgreSQL · Writes require review" : "PostgreSQL · Read-only"
            if response.truncated { status += " · Showing the first 2,000 relations" }
            if response.rows.isEmpty { status += " · No readable tables or views for this role" }
        }
        if recordRecent, profileStoreReady, let profile, let index = profiles.firstIndex(where: { $0.id == profile.id }) {
            var updated = profiles
            updated[index].lastConnected = Date()
            do {
                try store.saveProfiles(updated)
                profiles = updated
            } catch {
                status = "Connected. Could not save the last connected time. \(error.localizedDescription)"
            }
        }
    }

    private func disconnect() {
        guard pending.isEmpty else { return }
        saveDrafts()
        connection = nil
        sourceURI = ""
        activeProfileSettings = nil
        homeRequestID = UUID()
        homeSnapshot = nil
        installedDestinations = []
        tunnel = nil
        connectedSsh = nil
        sessionSshSecret = ""
        enteredSshSecret = ""
        activeProduction = false
        readOnlySQL = true
        allowRowEdits = false
        resultRelation = nil
        inspectedRelation = nil
        sessionPassword = ""
        password = ""
        endpoint = ""
        relations.removeAll()
        selected = nil
        result = QueryResult()
        selectedRow = nil
        checkedRows.removeAll()
        for index in tabs.indices {
            tabs[index].result = QueryResult()
            tabs[index].plans = []
            tabs[index].selectedPlan = nil
            tabs[index].resultTitle = "Query results"
            tabs[index].batch = []
            tabs[index].selectedResult = 0
        }
        title = "Connect to PostgreSQL"
        status = "Disconnected"
    }

    private func loadLocalState() {
        guard !localStateLoaded else { return }
        localStateLoaded = true
        restoreDrafts(nil)
        do {
            profiles = try store.profiles()
            profileStoreReady = true
        } catch {
            status = "Could not load saved connections. \(error.localizedDescription)"
        }
        do {
            library = try store.queryLibrary()
            library.closed = Array(library.closed.prefix(20))
        } catch {
            libraryWritable = false
            status = "Could not read the query library. \(error.localizedDescription)"
        }
    }

    private func saveProfile() {
        guard connection != nil, profileStoreReady, !busy else { return }
        let name = profileName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { return }
        let passwordPolicy = profilePasswordPolicy
        let remember = passwordPolicy == .keychain
        let credential = sessionPassword
        let sshSecret = sessionSshSecret
        var ssh = connectedSsh
        let rememberSsh = ssh?.rememberSecret == true && !sshSecret.isEmpty
        ssh?.rememberSecret = rememberSsh
        guard !remember || !credential.isEmpty else {
            profileError = "Connect with a PostgreSQL password before saving it to Keychain."
            return
        }
        do {
            if let existing = connectedProfile,
               try Database.savedAddress(sourceURI) != Database.savedAddress(existing.address) ||
                   (existing.ssh.map { connectedSsh?.matchesAuthentication($0) != true } ?? (connectedSsh != nil)) {
                profileError = "Reconnect with the saved endpoint to update its credential."
                return
            }
            var updated = profiles
            let profile: SavedConnection
            let existing = updated.firstIndex { $0.id == activeProfile }
            let settingsWereCurrent = existing.map { activeProfileSettings?.matchesSessionSettings(updated[$0]) == true } ?? true
            let previousCredentials = existing.map { updated[$0].credentialKeys } ?? []
            if let existing {
                updated[existing].name = name
                updated[existing].production = profileProduction
                updated[existing].passwordPolicy = passwordPolicy
                updated[existing].passwordID = remember ? UUID() : nil
                updated[existing].ssh = ssh
                updated[existing].sshSecretID = rememberSsh ? UUID() : nil
                profile = updated[existing]
            } else {
                var newProfile = SavedConnection(name: name, address: try Database.savedAddress(sourceURI),
                                                 production: profileProduction, ssh: ssh, lastConnected: Date())
                newProfile.passwordPolicy = passwordPolicy
                profile = newProfile
                updated.append(profile)
            }
            busy = true
            profileError = ""
            let savedProfiles = updated
            let workspaceStore = store
            Task { @MainActor in
                defer { busy = false }
                do {
                    let removedOldCredentials = try await Task.detached {
                        var additions: [(ProfileCredentialKey, String)] = []
                        if remember { additions.append((.init(id: profile.passwordKey), credential)) }
                        if rememberSsh { additions.append((.init(id: profile.sshSecretKey, ssh: true), sshSecret)) }
                        return try ProfilePasswords().saveProfiles(savedProfiles, in: workspaceStore, adding: additions,
                                                                    retiring: previousCredentials)
                    }.value
                    askingForName = false
                    profiles = savedProfiles
                    sessionProfilePasswords.remember(credential, for: profile, address: profile.address, route: ssh)
                    activeProfile = profile.id
                    if settingsWereCurrent {
                        activeProfileSettings = profile
                        connectionFailures[profile.id] = nil
                        retryPassword.remove(profile.id)
                    }
                    activeProduction = profile.production == true
                    selectedProfile = profile.id
                    if existing == nil { workspaceWritable = true }
                    status = removedOldCredentials ? "Saved \(name)" : "Saved \(name). An old credential could not be removed from Keychain."
                    saveDrafts()
                } catch { profileError = error.localizedDescription }
            }
        } catch {
            profileError = error.localizedDescription
        }
    }

    private func removeProfile(_ profile: SavedConnection) {
        profileToRemove = nil
        guard !busy, profileStoreReady, profiles.contains(where: { $0.id == profile.id }) else { return }
        let updated = profiles.filter { $0.id != profile.id }
        let workspaceStore = store
        busy = true
        status = "Removing saved profile…"
        Task { @MainActor in
            defer { busy = false }
            do {
                let removedCredentials = try await Task.detached {
                    try ProfilePasswords().saveProfiles(updated, in: workspaceStore, retiring: profile.credentialKeys)
                }.value
                profiles = updated
                sessionProfilePasswords.remove(profile.id)
                connectionFailures[profile.id] = nil
                retryPassword.remove(profile.id)
                if selectedProfile == profile.id { selectedProfile = nil }
                status = "Removed saved profile \(profile.name)."
                if !removedCredentials { status += " A credential could not be removed from Keychain." }
            } catch { status = error.localizedDescription }
        }
    }

    private func restoreDrafts(_ id: UUID?) {
        activeProfile = id
        workspaceWritable = true
        tabs = [QueryTab(title: "Query 1")]
        history = []
        activeTab = 0
        nextTab = 2
        lastRelation = nil
        lastOutput = .query
        do {
            let workspace = try store.workspace(for: id)
            if id != nil {
                lastRelation = workspace?.lastRelation
                lastOutput = workspace?.preferredOutput ?? .query
            }
            if let saved = workspace, !saved.drafts.isEmpty {
                tabs = saved.drafts.map {
                    QueryTab(title: $0.title, sql: $0.sql, favorite: $0.favorite == true, charts: $0.charts ?? [])
                }
                activeTab = max(0, min(saved.selected, tabs.count - 1))
                nextTab = max(saved.nextTitle, tabs.count + 1)
                history = Array((saved.history ?? []).prefix(100))
            }
        } catch {
            workspaceWritable = false
            status = "Could not load saved SQL drafts. \(error.localizedDescription)"
        }
    }

    @discardableResult private func saveDrafts() -> Bool {
        guard workspaceWritable else { return false }
        do {
            try store.saveWorkspace(workspaceSnapshot(history: history), for: activeProfile)
            return true
        } catch {
            status = "Could not save SQL drafts. \(error.localizedDescription)"
            return false
        }
    }

    private func workspaceSnapshot(history: [SQLHistoryEntry]) -> SQLWorkspace {
        let drafts = tabs.map { SQLDraft(title: $0.title, sql: $0.sql, favorite: $0.favorite, charts: $0.charts) }
        return SQLWorkspace(drafts: drafts, selected: activeTab, nextTitle: nextTab, history: history,
                            lastRelation: activeProfile == nil ? nil : lastRelation,
                            lastOutput: activeProfile == nil ? nil : lastOutput.rawValue)
    }

    private func rememberRelation(_ relation: Relation, section: RelationSection) {
        let bookmark = RelationBookmark(schema: relation.schema, name: relation.name, section: section)
        guard bookmark != lastRelation || lastOutput != .table else { return }
        lastOutput = .table
        lastRelation = bookmark
        if activeProfile != nil { saveDrafts() }
    }

    private func resumeWorkspaceOutput() {
        guard activeProfile != nil, connection != nil else { return }
        if resumeWorkspaceTool() { return }
        if lastOutput == .table && lastRelation != nil {
            resumeLastRelation()
            return
        }
        if lastOutput == .vectorLab {
            status = "Vector Lab is unavailable on this connection. Showing SQL results."
        }
        if tabs.indices.contains(activeTab) {
            displayedQuery = tabs[activeTab].id
            title = tabs[activeTab].resultTitle
        }
    }

    private func resumeWorkspaceTool() -> Bool {
        if lastOutput == .activity {
            openActivity(.sessions)
            return true
        }
        if lastOutput == .vectorLab && installedDestinations.contains(where: { $0.name == "vector" }) {
            openWorkspaceVectorLab()
            return true
        }
        return false
    }

    private func rememberWorkspaceOutput(_ output: WorkspaceOutput) {
        guard activeProfile != nil, connection != nil, lastOutput != output else { return }
        lastOutput = output
        saveDrafts()
    }

    private func resumeLastRelation() {
        guard !busy, activeProfile != nil, let bookmark = lastRelation, let connection else { return }
        func open(_ relation: Relation) {
            if !relations.contains(where: bookmark.matches) { relations.append(relation) }
            section = bookmark.section
            selected = relation
            browse(page: 0)
        }
        if let relation = relations.first(where: bookmark.matches) {
            open(relation)
            return
        }
        let credential = sessionPassword
        busy = true
        status = "Finding the previous table…"
        Task { @MainActor in
            do {
                let relation = try await Task.detached {
                    try Database.visibleRelation(bookmark, uri: connection, password: credential)
                }.value
                busy = false
                if let relation { open(relation) }
                else { status = "Previous table unavailable. Choose a relation or run SQL." }
            } catch {
                busy = false
                status = "Could not restore the previous table. \(error.localizedDescription)"
            }
        }
    }

    private func openRelationshipTable(_ relation: Relation) {
        let catalogRelation = relations.first { $0.schema == relation.schema && $0.name == relation.name }
        if catalogRelation == nil { relations.append(relation) }
        if !relation.qualified.localizedCaseInsensitiveContains(search) { search = "" }
        showRelationshipDiagram = false
        let destination = catalogRelation ?? relation
        if section == .rows && selected == destination {
            browse()
            return
        }
        section = .rows
        selected = destination
    }

    private func openTableDraft() {
        guard let selected, let address = connection, !busy else { return }
        let credential = sessionPassword
        busy = true
        Task { @MainActor in
            defer { busy = false }
            do {
                let sql = try await Task.detached {
                    try Database.tableDraft(selected, uri: address, password: credential)
                }.value
                addTab(SQLDraft(title: selected.name, sql: sql))
                status = "Table query opened as a draft."
            } catch { status = error.localizedDescription }
        }
    }

    private func openVectorDraft(_ title: String, _ sql: String) {
        managingExtensions = false
        showVectorLab = false
        showingHome = false
        addTab(SQLDraft(title: title, sql: sql))
        status = "Vector SQL draft opened."
    }

    private func openReferences(_ row: Int, column: String? = nil) {
        guard let connection, let table = resultRelation, visibleRows.contains(row) else { return }
        let credential = sessionPassword
        let source = result
        executeCancellableRead(progress: "Reading foreign keys…", read: { cancellation in
            try Database.referenceDrafts(table, rowValues: source.rowTextValues(row), uri: connection,
                                         password: credential, column: column, cancellation: cancellation)
        }) { choices in
            if choices.rows.isEmpty {
                status = column == nil ? "No readable outgoing foreign keys on this table." : "No readable foreign keys use this column."
            } else if choices.rows.indices.allSatisfy({ choices.isNull(row: $0, column: 2) }) && !choices.truncated {
                status = "This row has NULL values in its outgoing foreign keys."
            } else {
                referenceChoices = ReferenceChoices(result: choices)
                status = "Foreign keys loaded · Read-only"
            }
        }
    }

    private func referencePicker(_ choices: QueryResult) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Follow foreign key").font(.title2.bold())
                Spacer()
                Button("Close") { referenceChoices = nil }.keyboardShortcut(.cancelAction)
            }
            if choices.truncated { Text("Showing the first 100 foreign keys.").foregroundStyle(.secondary) }
            List(choices.rows.indices, id: \.self) { index in
                let row = choices.rows[index]
                let missing = choices.isNull(row: index, column: 2)
                HStack {
                    VStack(alignment: .leading) {
                        Text(row[0]).fontWeight(.medium)
                        Text(row[1]).foregroundStyle(.secondary)
                    }
                    Spacer()
                    if missing {
                        Text("NULL key").foregroundStyle(.secondary)
                    } else {
                        Button("Open SQL draft") {
                            referenceChoices = nil
                            addTab(SQLDraft(title: "Reference / \(row[1])", sql: row[2]))
                            status = "Foreign-key lookup opened as a draft."
                        }
                    }
                }
            }
        }.padding(18).frame(minWidth: 540, minHeight: 300)
    }

    private func refreshSchema() {
        guard let connection else { return }
        let credential = sessionPassword
        let targets = [selected, inspectedRelation].compactMap { $0 } + pending.map(\.relation)
        executeCancellableRead(progress: "Refreshing schema…", read: { cancellation in
            try Database.workspaceCatalogue(connection, password: credential, keeping: targets, cancellation: cancellation)
        }) { workspace in
            status = installCatalogue(workspace.catalogue, installed: workspace.installed)
        }
    }

    private func installCatalogue(_ response: QueryResult, installed: [String]) -> String {
        installedDestinations = ExtensionInsight.destinations(for: installed)
        let refreshed = response.rows.map(Database.catalogueRelation)
        if let selected {
            self.selected = refreshed.first { $0.schema == selected.schema && $0.name == selected.name }
        }
        relations = refreshed
        let invalidated = inspectedRelation.map { !refreshed.contains($0) } ?? false
        if invalidated { present(QueryResult(), title: "Select a relation or run SQL") }
        let summary = response.truncated ? "Schema refreshed · Preview limited" :
            "Schema refreshed · \(refreshed.count) \(refreshed.count == 1 ? "relation" : "relations")"
        return invalidated ? summary + " · The inspected relation changed or is no longer readable" : summary
    }

    private var canRefreshTableView: Bool {
        connection != nil && selected != nil && !busy && (section != .rows || pending.isEmpty)
    }

    private func refreshTableView() {
        guard canRefreshTableView else { return }
        showingHome = false
        browse()
    }

    private func browse(page requestedPage: Int? = nil) {
        guard let connection, let selected else { return }
        let view = section
        if view == .rows {
            let page = requestedPage ?? (selected == resultRelation ? tablePage : 0)
            let credential = sessionPassword
            executeCancellableRead(read: { cancellation in
                try Database.browse(selected, page: page, uri: connection, password: credential, cancellation: cancellation)
            }) { response in
                present(response, title: "\(selected.qualified) · Rows", inspection: selected)
                resultRelation = selected
                tablePage = page
                status = selected.keyed ? "Primary-key order · Read-only" : "Page order can vary without a primary key · Read-only"
                rememberRelation(selected, section: view)
            }
            return
        }
        execute(connection, sql: Database.statement(for: selected, section: view)) { response in
            present(response, title: "\(selected.qualified) · \(view.rawValue)", inspection: selected)
            rememberRelation(selected, section: view)
        }
    }

    private func selectTableView(_ view: RelationSection) {
        guard !showingHome, !busy, selected != nil, connection != nil else { return }
        if view == .relationships {
            showRelationshipDiagram = true
        } else if view == section {
            browse()
        } else {
            section = view
        }
    }

    private func showCatalogue(_ title: String, sql: String) {
        guard let connection else { return }
        execute(connection, sql: sql) { response in
            showingHome = false
            present(response, title: title)
        }
    }

    private func openExtensions() {
        openExtensions(notice: "")
    }

    private func openExtensions(notice: String) {
        guard !busy else { return }
        extensionItems = []
        extensionOnline = false
        extensionSelection = nil
        extensionSearch = ""
        extensionCategory = ""
        extensionStatus = .all
        allowExtensionChanges = false
        extensionPlan = nil
        extensionNotice = ""
        managingExtensions = true
        syncExtensionSelection()
        refreshExtensionInventory(notice: notice)
    }

    private var extensionCatalogue: [ExtensionGuide.Row] { ExtensionGuide.catalogue(extensionItems) }
    private var displayedExtensions: [ExtensionGuide.Row] {
        ExtensionGuide.filtered(extensionCatalogue, text: extensionSearch, category: extensionCategory,
                                status: extensionStatus, online: extensionOnline)
    }

    private func syncExtensionSelection() {
        let visible = displayedExtensions
        if !visible.contains(where: { $0.id == extensionSelection }) {
            extensionSelection = visible.first?.id
        }
    }

    private func refreshExtensionInventory(notice: String = "") {
        guard let connection, !busy, extensionPlan == nil else { return }
        let credential = sessionPassword
        allowExtensionChanges = false
        busy = true
        extensionNotice = "Reading PostgreSQL extensions…"
        Task { @MainActor in
            defer { busy = false }
            do {
                extensionItems = try await Task.detached {
                    try Database.extensionInventory(connection, password: credential)
                }.value
                extensionOnline = true
                installedDestinations = ExtensionInsight.destinations(for: extensionItems.filter { !$0.installed.isEmpty }.map(\.name))
                extensionNotice = notice
            } catch {
                extensionOnline = false
                extensionItems = []
                if extensionStatus != .visual { extensionStatus = .all }
                extensionNotice = "Could not load server extensions. \(error.localizedDescription)"
            }
            syncExtensionSelection()
        }
    }

    private var extensionFilters: some View {
        let rows = extensionCatalogue
        let categories = Set(rows.map(\.category)).sorted()
        return VStack(alignment: .leading, spacing: 8) {
            if extensionOnline {
                Text("\(rows.filter(\.installed).count) installed · \(rows.filter { $0.available && !$0.installed }.count) ready to install · \(rows.filter(\.outdated).count) updates · \(rows.filter { $0.visual && $0.installed }.count) with a visual")
                    .foregroundStyle(.secondary)
            } else {
                Text("Built-in extension guide").foregroundStyle(.secondary)
            }
            HStack {
                TextField("Search extensions", text: $extensionSearch).textFieldStyle(.roundedBorder)
                Picker("Status", selection: $extensionStatus) {
                    ForEach(extensionOnline ? ExtensionGuide.Status.allCases : [.all, .visual]) { Text($0.rawValue).tag($0) }
                }
                Picker("Category", selection: $extensionCategory) {
                    Text("All categories").tag("")
                    ForEach(categories, id: \.self) { Text($0).tag($0) }
                }
            }.disabled(busy || extensionPlan != nil)
        }
    }

    private var extensionSheet: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("PostgreSQL extensions").font(.title2.bold())
                Text(endpoint).foregroundStyle(.secondary)
                Spacer()
                Button("Refresh inventory") { refreshExtensionInventory() }
                    .disabled(busy || connection == nil || extensionPlan != nil)
                if sqlCancellation?.kind == .extensionChange {
                    Button("Cancel extension change", action: cancelSQL)
                        .keyboardShortcut(.cancelAction).disabled(cancellingSQL)
                } else {
                    Button("Close") { managingExtensions = false }
                        .keyboardShortcut(.cancelAction).disabled(busy)
                }
            }
            extensionFilters
            HSplitView {
                List(displayedExtensions, selection: $extensionSelection) { row in
                    VStack(alignment: .leading) {
                        Text(row.title).fontWeight(.medium)
                        Text(row.label(online: extensionOnline)).font(.caption).foregroundStyle(.secondary)
                    }.tag(row.id)
                }.frame(minWidth: 220)
                    .disabled(extensionPlan != nil || busy)
                VStack(alignment: .leading, spacing: 12) {
                    if let plan = extensionPlan {
                        Text("\(plan.action.rawValue) \(plan.target.name)").font(.headline)
                        if activeProduction { productionWarning }
                        Text(plan.sql).font(.system(.body, design: .monospaced)).textSelection(.enabled)
                        if !plan.missing.isEmpty {
                            Text("PostgreSQL will install the missing dependencies (\(plan.missing.joined(separator: ", "))) and may install their dependencies.")
                        }
                        if plan.action == .remove {
                            Text("PostgreSQL refuses removal when other objects depend on the extension.")
                        }
                        HStack {
                            Button("Back") { extensionPlan = nil }.disabled(busy)
                            Button(plan.action.rawValue) { applyExtension(plan) }
                                .buttonStyle(.borderedProminent).disabled(busy || !allowExtensionChanges)
                        }
                    } else if let row = displayedExtensions.first(where: { $0.id == extensionSelection }) {
                        extensionDetails(row)
                    } else {
                        Text("No extensions match these filters.").foregroundStyle(.secondary)
                    }
                    let notice = cancellingSQL && sqlCancellation?.kind == .extensionChange ? status : extensionNotice
                    if !notice.isEmpty { Text(notice).textSelection(.enabled) }
                    Spacer()
                }.padding(12).frame(minWidth: 390, maxWidth: .infinity, alignment: .leading)
            }
        }.padding().frame(minWidth: 690, minHeight: 430)
            .interactiveDismissDisabled(busy)
            .onChange(of: extensionSearch) { _ in syncExtensionSelection() }
            .onChange(of: extensionCategory) { _ in syncExtensionSelection() }
            .onChange(of: extensionStatus) { _ in syncExtensionSelection() }
    }

    @ViewBuilder
    private func extensionDetails(_ row: ExtensionGuide.Row) -> some View {
        Text(row.title).font(.headline)
        Text("\(row.id) · \(row.category)").foregroundStyle(.secondary)
        if !row.summary.isEmpty { Text(row.summary) }
        if row.guide?.preload == true { Text("Requires server preload").font(.caption) }
        if let guide = row.guide, let url = URL(string: guide.docs) { Link("Documentation", destination: url) }
        if extensionOnline, let item = row.server {
            if row.installed {
                Button("Footprint and settings") { extensionDiagnosticName = item.name }
                if item.name == "vector" || item.name == "vectorscale" {
                    Button("Open Vector Lab") { extensionInsightName = item.name }
                } else if let page = ExtensionInsight.page(for: item.name) {
                    Button("Open \(page.title)") { extensionInsightName = item.name }
                }
            }
            Text("Installed \(item.installed.isEmpty ? "—" : item.installed) · Available \(item.available.isEmpty ? "—" : item.available)")
            if !item.schema.isEmpty { Text("Schema \(item.schema)") }
            if !item.requires.isEmpty { Text("Requires \(item.requires.joined(separator: ", "))") }
            Toggle("Enable extension changes", isOn: $allowExtensionChanges).disabled(busy || !pending.isEmpty)
            HStack {
                ForEach(ExtensionAction.allCases, id: \.self) { action in
                    let plan = Database.extensionPlan(action, name: item.name, inventory: extensionItems)
                    Button("\(action.rawValue)…") { extensionPlan = plan }.disabled(!allowExtensionChanges || plan == nil || busy)
                }
            }
        }
    }

    private func applyExtension(_ plan: ExtensionPlan) {
        guard let connection, !busy, extensionOnline, allowExtensionChanges, pending.isEmpty else { return }
        let credential = sessionPassword
        let cancellation = SQLCancellation(kind: .extensionChange)
        busy = true
        sqlCancellation = cancellation
        extensionNotice = "\(plan.action.rawValue) in progress…"
        status = extensionNotice
        Task { @MainActor in
            defer { finishSQL() }
            do {
                try await Task.detached {
                    try Database.applyExtension(plan, uri: connection, password: credential, cancellation: cancellation) {
                        Task { @MainActor in
                            guard sqlCancellation === cancellation else { return }
                            sqlCancellation = nil
                            extensionNotice = "Committing extension change…"
                            status = extensionNotice
                        }
                    }
                }.value
                sqlCancellation = nil
                homeRequestID = UUID()
                homeSnapshot = nil
                extensionPlan = nil
                resultRelation = nil
                extensionNotice = "\(plan.action.rawValue) completed for \(plan.target.name)."
                do {
                    let refreshed = try await Task.detached {
                        let inventory = try Database.extensionInventory(connection, password: credential)
                        let catalog = try Database.read(connection, sql: Database.catalogue, limit: 2000, password: credential)
                        return (inventory, catalog)
                    }.value
                    extensionItems = refreshed.0
                    installedDestinations = ExtensionInsight.destinations(for: extensionItems.filter { !$0.installed.isEmpty }.map(\.name))
                    relations = refreshed.1.rows.map(Database.catalogueRelation)
                    syncExtensionSelection()
                } catch {
                    allowExtensionChanges = false
                    extensionNotice += " Refresh failed. \(error.localizedDescription)"
                }
            } catch {
                extensionNotice = error.localizedDescription
            }
            status = extensionNotice
        }
    }

    private func runSQL(explain: Bool, all: Bool = false) {
        guard let connection, !busy else { return }
        let index = activeTab
        let document = tabs[index].sql
        let bytes = Array(document.utf8)
        let selection = all ? 0..<bytes.count : currentSQLRange(tabs[index]) ?? 0..<0
        let sql = String(decoding: bytes[selection], as: UTF8.self)
        let ranges = SQLLanguage.statementRanges(sql).map {
            ($0.lowerBound + selection.lowerBound)..<($0.upperBound + selection.lowerBound)
        }
        let statements = ranges.map { String(decoding: bytes[$0], as: UTF8.self) }
        guard !statements.isEmpty else {
            status = "Place the caret in a statement or select SQL to run."
            return
        }
        if explain && statements.count > 1 {
            status = "Select one statement to explain."
            return
        }
        if !explain && !readOnlySQL {
            sqlWriteReview = SQLWriteReview(connection: connection, tab: index, sql: sql, statements: statements,
                                           document: document, ranges: ranges)
            return
        }
        let batchMode = !explain && (all || statements.count > 1)
        let prefix = explain ? "EXPLAIN (VERBOSE, FORMAT JSON)\n" : ""
        let inputs = explain ? [prefix + statements[0]] : statements
        let credential = sessionPassword
        let cancellation = SQLCancellation()
        busy = true
        sqlCancellation = cancellation
        cancellingSQL = false
        status = explain ? "Reading planner estimates…" : batchMode ? "Running read-only statement batch…" : "Running read-only SQL…"
        let started = ContinuousClock.now
        Task { @MainActor in
            defer { finishSQL() }
            do {
                let batch = try await Task.detached {
                    try Database.readBatch(connection, statements: inputs, password: credential,
                                           cancellation: cancellation, stopAtPreview: !batchMode)
                }.value
                let elapsed = started.duration(to: .now)
                if explain {
                    tabs[index].plans.append(PostgresPlan(raw: batch.first?.rows.first?.first ?? ""))
                    tabs[index].selectedPlan = tabs[index].plans.count - 1
                } else {
                    tabs[index].plans = []
                    tabs[index].selectedPlan = nil
                    if batchMode {
                        tabs[index].batch = batch
                        tabs[index].selectedResult = max(0, batch.count - 1)
                    } else {
                        tabs[index].batch = []
                        tabs[index].selectedResult = 0
                        tabs[index].result = batch[0]
                        tabs[index].resultTitle = "Query results"
                    }
                }
                recordQuery(sql, rows: batch.reduce(0) { $0 + $1.rows.count }, explained: explain, elapsed: elapsed)
                showTab()
            } catch {
                status = error.localizedDescription
                markSQLError(error, in: index, document: document, ranges: ranges, prefixLength: prefix.utf8.count)
            }
        }
    }

    private func runReviewedSQL(_ review: SQLWriteReview) {
        sqlWriteReview = nil
        guard !busy, !readOnlySQL, connection == review.connection, tabs.indices.contains(review.tab) else { return }
        guard tabs[review.tab].sql == review.document else { status = "SQL changed. Review the updated statements before running."; return }
        let credential = sessionPassword
        let cancellation = SQLCancellation()
        sqlCancellation = cancellation
        cancellingSQL = false
        busy = true
        status = "Executing confirmed SQL…"
        let started = ContinuousClock.now
        Task { @MainActor in
            defer { finishSQL() }
            do {
                let results = try await Task.detached {
                    try Database.writeBatch(review.connection, statements: review.statements, password: credential,
                                            cancellation: cancellation)
                }.value
                let elapsed = started.duration(to: .now)
                tabs[review.tab].batch = results
                tabs[review.tab].plans = []
                tabs[review.tab].selectedPlan = nil
                tabs[review.tab].selectedResult = results.count - 1
                recordQuery(review.sql, rows: results.reduce(0) { $0 + $1.rows.count }, explained: false, elapsed: elapsed)
                showTab()
                let committed = "Committed \(results.count) statement\(results.count == 1 ? "" : "s")."
                let refresh = SQLCancellation(kind: .read)
                let targets = [selected, inspectedRelation].compactMap { $0 } + pending.map(\.relation)
                sqlCancellation = refresh
                cancellingSQL = false
                status = committed + " Refreshing schema…"
                do {
                    let workspace = try await Task.detached {
                        try Database.workspaceCatalogue(review.connection, password: credential,
                                                        keeping: targets, cancellation: refresh)
                    }.value
                    try refresh.checkpoint()
                    status = committed + " " + installCatalogue(workspace.catalogue, installed: workspace.installed)
                } catch {
                    status = committed + " Schema refresh did not finish. " + error.localizedDescription
                }
            } catch {
                status = error.localizedDescription
                markSQLError(error, in: review.tab, document: review.document, ranges: review.ranges)
            }
        }
    }

    private func finishSQL() {
        busy = false
        sqlCancellation = nil
        cancellingSQL = false
    }

    private func markSQLError(_ error: Error, in tab: Int, document: String, ranges: [Range<Int>], prefixLength: Int = 0) {
        guard activeTab == tab, tabs.indices.contains(tab), tabs[tab].sql == document,
              let failure = error as? DatabaseError, let index = failure.statement, ranges.indices.contains(index),
              let position = failure.position,
              let selection = SQLLanguage.errorSelection(in: document, range: ranges[index], position: position - prefixLength) else { return }
        tabs[tab].selection = selection
        editorFocusRequest += 1
    }

    private func cancelSQL() {
        guard let cancellation = sqlCancellation, let connection, !cancellingSQL else { return }
        guard cancellation.request() else {
            sqlCancellation = nil
            return
        }
        cancellingSQL = true
        switch cancellation.kind {
        case .sql: status = "Cancelling SQL…"
        case .read: status = "Cancelling PostgreSQL read…"
        case .stagedChanges: status = "Cancelling staged changes…"
        case .extensionChange: status = "Cancelling extension change…"
        }
        let credential = sessionPassword
        Task { @MainActor in
            do {
                let sent = try await Task.detached {
                    try Database.cancel(cancellation, uri: connection, password: credential)
                }.value
                if sqlCancellation === cancellation && !sent {
                    status = "Waiting for PostgreSQL to stop at the next statement boundary…"
                }
            } catch {
                if sqlCancellation === cancellation {
                    status = "Could not interrupt PostgreSQL. The run will stop at the next statement boundary."
                }
            }
        }
    }

    private func recordQuery(_ sql: String, rows: Int, explained: Bool, elapsed: Duration) {
        let parts = elapsed.components
        let milliseconds = parts.seconds * 1_000 + parts.attoseconds / 1_000_000_000_000_000
        history.insert(SQLHistoryEntry(sql: sql, rows: rows, explained: explained, elapsedMilliseconds: milliseconds), at: 0)
        if history.count > 100 { history.removeLast() }
        saveDrafts()
    }

    private func addTab(_ draft: SQLDraft? = nil, save: Bool = true) {
        if let draft {
            tabs.append(QueryTab(title: draft.title, sql: draft.sql, favorite: draft.favorite == true, charts: draft.charts ?? []))
        } else {
            tabs.append(QueryTab(title: "Query \(nextTab)"))
            nextTab += 1
        }
        activeTab = tabs.count - 1
        showTab()
        if save { saveDrafts() }
    }

    private func closeTab() {
        guard !busy, tabs.count > 1 else { return }
        let index = activeTab
        let tab = tabs[index]
        let previousClosed = library.closed
        library.closed.insert(SQLDraft(title: tab.title, sql: tab.sql, favorite: tab.favorite, charts: tab.charts), at: 0)
        if library.closed.count > 20 { library.closed.removeLast() }
        if !persistLibrary() && workspaceWritable {
            library.closed = previousClosed
            status = "Could not save the closed draft. The tab is still open."
            return
        }
        activeTab = min(index, tabs.count - 2)
        tabs.remove(at: index)
        showTab()
        saveDrafts()
    }

    private func reopenTab() {
        guard !busy, let draft = library.closed.first else { return }
        showingHome = false
        addTab(draft, save: false)
        guard saveDrafts() else {
            status = "Draft reopened for this session. A recovery copy remains in recently closed."
            return
        }
        library.closed.removeFirst()
        if !persistLibrary() { library.closed.insert(draft, at: 0) }
    }

    private func moveActiveTab(by offset: Int) {
        let destination = activeTab + offset
        guard !busy, tabs.indices.contains(destination) else { return }
        let tab = tabs.remove(at: activeTab)
        tabs.insert(tab, at: destination)
        activeTab = destination
        saveDrafts()
    }

    private func showTab() {
        rememberWorkspaceOutput(.query)
        let tab = tabs[activeTab]
        if tab.selectedPlan != nil {
            present(QueryResult(), title: "Estimated query plan")
            displayedQuery = tab.id
            status = "Query plan ready · planner estimates"
            return
        }
        if tab.batch.indices.contains(tab.selectedResult) {
            present(tab.batch[tab.selectedResult], title: "Result \(tab.selectedResult + 1) of \(tab.batch.count)")
            displayedQuery = tab.id
            return
        }
        present(tab.result, title: tab.resultTitle)
        displayedQuery = tab.id
        if tab.result.columns.isEmpty && tab.result.rows.isEmpty {
            status = connection == nil ? "Disconnected" : "PostgreSQL · Read-only"
        }
    }

    private func openNewChart() {
        guard !visibleRows.isEmpty else { return }
        let tab = tabs[activeTab]
        let query = displayedQuery == tab.id ? tab.id : nil
        let slot = tab.batch.indices.contains(tab.selectedResult) ? tab.selectedResult : 0
        chartRequest = ChartRequest(result: result.selectingRows(visibleRows), query: query,
                                    resultSet: query == nil ? 0 : slot)
    }

    private func saveChart(_ definition: ChartDefinition, to query: UUID) {
        guard let tab = tabs.firstIndex(where: { $0.id == query }) else { return }
        if let existing = tabs[tab].charts.firstIndex(where: { $0.id == definition.id }) {
            tabs[tab].charts[existing] = definition
        } else {
            tabs[tab].charts.append(definition)
        }
        saveDrafts()
    }

    private func chartResult(_ tab: QueryTab, _ slot: Int) -> QueryResult? {
        let selected = tab.batch.indices.contains(tab.selectedResult) ? tab.selectedResult : 0
        if displayedQuery == tab.id && selected == slot && !result.columns.isEmpty {
            return result.selectingRows(visibleRows)
        }
        if !tab.batch.isEmpty {
            guard tab.batch.indices.contains(slot), !tab.batch[slot].columns.isEmpty else { return nil }
            return tab.batch[slot]
        }
        return slot == 0 && !tab.result.columns.isEmpty ? tab.result : nil
    }

    private var savedCharts: some View {
        let tab = tabs[activeTab]
        return VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Saved charts").font(.title2.bold())
                Text(tab.title).foregroundStyle(.secondary)
                Spacer()
                Button("Done") { showSavedCharts = false }.keyboardShortcut(.cancelAction)
            }
            if tab.charts.isEmpty {
                Text("No saved charts for this query.").foregroundStyle(.secondary)
                Spacer()
            } else {
                List(tab.charts) { definition in
                    let data = chartResult(tab, definition.resultSet)
                    HStack {
                        VStack(alignment: .leading) {
                            Text(definition.displayName).fontWeight(.medium)
                            Text(data == nil ? "Run query to load result \(definition.resultSet + 1)" :
                                "\(definition.kind.rawValue) · Result \(definition.resultSet + 1)")
                                .foregroundStyle(.secondary)
                        }
                        Spacer()
                        Button("Open") {
                            if let data {
                                chartAfterLibrary = ChartRequest(result: data, query: tab.id,
                                    resultSet: definition.resultSet, definition: definition)
                                showSavedCharts = false
                            }
                        }.disabled(data == nil)
                        Button("Remove", role: .destructive) {
                            tabs[activeTab].charts.removeAll { $0.id == definition.id }
                            saveDrafts()
                        }
                    }
                }
            }
        }.padding(18).frame(minWidth: 560, minHeight: 340)
    }

    private func copyResultSelection() {
        guard !busy else { return }
        let rows = visibleRows.filter { checkedRows.isEmpty ? $0 == selectedRow : checkedRows.contains($0) }
        guard !rows.isEmpty else { return }
        NSPasteboard.general.clearContents()
        status = NSPasteboard.general.setString(result.clipboardTable(rows: rows), forType: .string) ?
            "Copied \(rows.count.formatted()) \(rows.count == 1 ? "row" : "rows")." : "Could not copy the rows."
    }

    private func copySelectedRow() {
        guard !busy, let selectedRow, result.rows.indices.contains(selectedRow) else { return }
        do {
            let text = String(decoding: try result.json(row: selectedRow), as: UTF8.self)
            NSPasteboard.general.clearContents()
            status = NSPasteboard.general.setString(text, forType: .string) ? "Row copied as JSON." : "Could not copy the row."
        } catch { status = error.localizedDescription }
    }

    private var sqlFileType: UTType { UTType(filenameExtension: "sql") ?? .plainText }

    private func openSQLFile() {
        guard !busy else { return }
        let panel = NSOpenPanel()
        panel.title = "Open SQL file"
        panel.allowedContentTypes = [sqlFileType]
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let path = panel.url else { return }
        busy = true
        status = "Opening SQL file…"
        Task { @MainActor in
            defer { busy = false }
            do {
                let sql = try await Task.detached {
                    try SQLLanguage.decodeFile(Data(contentsOf: path, options: .mappedIfSafe))
                }.value
                addTab(SQLDraft(title: path.deletingPathExtension().lastPathComponent, sql: sql))
                showingHome = false
                editorFocusRequest += 1
                status = "Opened \(path.lastPathComponent) as a SQL draft."
            } catch { status = error.localizedDescription }
        }
    }

    private func saveSQLFile() {
        guard !busy else { return }
        let tab = tabs[activeTab]
        let safeName = tab.title.replacingOccurrences(of: "/", with: "_")
        let name = safeName.lowercased().hasSuffix(".sql") ? safeName : "\(safeName).sql"
        saveDocument(Data(tab.sql.utf8), name: name, type: sqlFileType, title: "Save SQL file", completion: "Saved")
    }

    private func exportRows(asJSON: Bool) {
        guard !busy, !result.columns.isEmpty else { return }
        let visible = result.selectingRows(visibleRows)
        do {
            let data = asJSON ? try visible.json() : Data(visible.csv.utf8)
            saveDocument(data, name: asJSON ? "results.json" : "results.csv",
                         type: asJSON ? .json : .commaSeparatedText, title: "Export displayed rows",
                         completion: "Exported \(visible.rows.count) displayed rows to")
        } catch { status = error.localizedDescription }
    }

    private func saveDocument(_ data: Data, name: String, type: UTType, title: String, completion: String) {
        let panel = NSSavePanel()
        panel.title = title
        panel.allowedContentTypes = [type]
        panel.nameFieldStringValue = name
        guard panel.runModal() == .OK, let file = panel.url else { return }
        Task { @MainActor in
            do {
                try await Task.detached { try data.write(to: file, options: .atomic) }.value
                if !busy { status = "\(completion) \(file.lastPathComponent)" }
            } catch { if !busy { status = error.localizedDescription } }
        }
    }

    private func present(_ response: QueryResult, title: String, inspection: Relation? = nil) {
        if result.columns != response.columns {
            gridOptions = ResultGridOptions()
            resultColumnWidths = [:]
        }
        result = response
        inspectedRelation = inspection
        displayedQuery = nil
        resultRelation = nil
        self.title = title
        selectedRow = nil
        checkedRows.removeAll()
        let count = response.truncated ? "\(response.rows.count)+ rows · preview limited" : "\(response.rows.count) rows"
        if response.committed {
            let summary = response.columns.isEmpty ? "Statement completed" : count
            let affected = response.affected == 0 ? "" : " · \(response.affected) affected"
            status = "\(summary) · Committed\(affected)"
        } else {
            status = response.columns.isEmpty ? "Statement completed · Read-only" : "\(count) · Read-only"
        }
    }

    private func execute(_ address: String, sql: String, limit: Int = 200,
                         complete: @escaping (QueryResult) -> Void) {
        let credential = sessionPassword
        executeCancellableRead(read: { cancellation in
            try Database.read(address, sql: sql, limit: limit, password: credential, cancellation: cancellation)
        }, complete: complete)
    }

    private func executeCancellableRead<T: Sendable>(progress: String = "Reading PostgreSQL…",
            read: @escaping @Sendable (SQLCancellation) throws -> T, complete: @escaping (T) -> Void) {
        let cancellation = SQLCancellation(kind: .read)
        execute(progress: progress, cancellation: cancellation, read: { try read(cancellation) }, complete: complete)
    }

    private func execute<T: Sendable>(progress: String = "Reading PostgreSQL…", cancellation: SQLCancellation? = nil,
                                      read: @escaping @Sendable () throws -> T, complete: @escaping (T) -> Void) {
        guard !busy else { return }
        busy = true
        sqlCancellation = cancellation
        status = progress
        Task { @MainActor in
            defer { finishSQL() }
            do {
                let response = try await Task.detached {
                    try read()
                }.value
                complete(response)
            } catch {
                status = error.localizedDescription
            }
        }
    }
}

