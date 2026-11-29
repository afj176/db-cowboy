import AppKit
import SwiftUI

struct ConnectionEditor: View {
    private enum Field: Hashable { case host, database, password, tls }

    let original: SavedConnection?
    let save: (SavedConnection, String, String) async throws -> Void
    let test: (SavedConnection, String, String) async throws -> (String, SshSettings?)
    let canOpen: Bool
    let open: (SavedConnection, String, String) async throws -> Void
    let startup: EngineStartupProbe?
    @Environment(\.dismiss) private var dismiss
    @State private var fields: PostgresConnectionFields
    @State private var profile: SavedConnection
    @State private var password = ""
    @State private var needsPasswordForRoute = false
    @State private var sshSecret = ""
    @State private var showSsh = false
    @State private var sshStartup: EngineStartupProbe?
    @State private var showCertificates = false
    @FocusState private var field: Field?
    @State private var importedAddress: String?
    @State private var importText = ""
    @State private var status = ""
    @State private var failure: ConnectionProbeFailure?
    @State private var copyFeedback = ""
    @State private var completedTest = false
    @State private var working = false
    @State private var probe: Task<Void, Never>?
    @State private var cancellingProbe = false

    init(original: SavedConnection?,
         save: @escaping (SavedConnection, String, String) async throws -> Void,
         test: @escaping (SavedConnection, String, String) async throws -> (String, SshSettings?),
         canOpen: Bool,
         startup: EngineStartupProbe? = nil,
         open: @escaping (SavedConnection, String, String) async throws -> Void) {
        self.original = original
        self.save = save
        self.test = test
        self.open = open
        self.canOpen = canOpen
        self.startup = startup
        _fields = State(initialValue: original.flatMap { try? Database.connectionFields($0.address) } ?? PostgresConnectionFields())
        _profile = State(initialValue: original ?? SavedConnection(name: "", address: ""))
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 13) {
            HStack {
                RowdyArt(pose: "03-connect", size: 48)
                Text(original == nil ? "New PostgreSQL connection" : "Edit PostgreSQL connection").font(.title2.bold())
            }
            Form {
                DisclosureGroup("Import or copy connection string") {
                    SecureField("PostgreSQL URL or connection string", text: $importText)
                    HStack {
                        Button("Import", action: loadConnection).disabled(importText.isEmpty)
                        Button("Copy PostgreSQL URL", action: copyConnection)
                    }
                }
                Section("Endpoint") {
                    TextField("Connection name", text: $profile.name)
                    TextField("Host", text: routeField(\.host)).focused($field, equals: .host)
                    TextField("Port", text: routeField(\.port))
                    TextField("Database", text: routeField(\.database)).focused($field, equals: .database)
                    TextField("User", text: routeField(\.user))
                    SecureField("Password", text: $password, prompt: Text(needsPasswordForRoute ? "Re-enter for this endpoint" : "Password"))
                        .focused($field, equals: .password)
                }
                Section("Security") {
                    Picker("Password storage", selection: $profile.passwordPolicy) {
                        ForEach(ProfilePasswordPolicy.allCases, id: \.self) { policy in Text(policy.rawValue).tag(policy) }
                    }
                    Picker("TLS", selection: routeField(\.sslMode)) {
                        ForEach(PostgresConnectionFields.sslModes, id: \.self) { mode in
                            Text(mode.isEmpty ? (original == nil ? "Automatic" : "Driver default") : mode).tag(mode)
                        }
                    }.focused($field, equals: .tls)
                    DisclosureGroup("TLS certificates", isExpanded: $showCertificates) {
                        certificateField("Root CA", text: routeField(\.rootCertificate))
                        certificateField("Client certificate", text: routeField(\.clientCertificate))
                        certificateField("Client private key", text: routeField(\.clientKey))
                    }
                    LabeledContent("Transport") {
                        Button {
                            showSsh = true
                        } label: {
                            Text(profile.ssh.map { "\($0.user)@\($0.host):\($0.port)" } ?? "Direct · Configure SSH…")
                        }
                    }
                }
                Section("Profile") {
                    TextField("Tag", text: Binding(get: { profile.tag ?? "" }, set: { profile.tag = $0 }))
                    Toggle("Favorite", isOn: Binding(get: { profile.favorite == true }, set: { profile.favorite = $0 }))
                    Toggle("Production connection", isOn: Binding(get: { profile.production == true }, set: { profile.production = $0 }))
                    Picker("On connect", selection: Binding(get: { profile.startsReadOnly != false },
                                                             set: { profile.startsReadOnly = $0 })) {
                        Text("Read-only").tag(true)
                        Text("Review writes before applying").tag(false)
                    }
                }
            }.frame(minHeight: 400, maxHeight: 510).disabled(working)
            if let failure {
                VStack(alignment: .leading, spacing: 4) {
                    Label(failure.headline, systemImage: "exclamationmark.circle").font(.callout.bold())
                    Text(failure.advice).font(.callout)
                    HStack {
                        Button(failure.actionTitle) { focusOnFailure(failure.stage) }
                        Button("Copy diagnostic summary") { copyDiagnostic(failure.summary, asTechnical: false, to: .general) }
                        if !copyFeedback.isEmpty { Text(copyFeedback).font(.caption) }
                    }
                    if !failure.details.isEmpty {
                        DisclosureGroup("Technical details") {
                            ScrollView {
                                Text(failure.details).font(.caption.monospaced()).textSelection(.enabled)
                                    .frame(maxWidth: .infinity, alignment: .leading)
                            }.frame(maxHeight: 100)
                            Button("Copy technical details") { copyDiagnostic(failure.technicalReport, asTechnical: true, to: .general) }
                        }.id(failure.headline)
                    }
                }
            } else if !status.isEmpty { Text(status).textSelection(.enabled).font(.callout) }
            HStack {
                if working { ProgressView().controlSize(.small) }
                Button("Test connection") { runProbe() }.disabled(working)
                Spacer()
                Button(probe == nil ? "Cancel" : "Cancel test") {
                    if let probe {
                        cancellingProbe = true
                        status = "Cancelling connection test…"
                        probe.cancel()
                    } else { dismiss() }
                }.keyboardShortcut(.cancelAction).disabled(cancellingProbe || (working && probe == nil))
                Button("Save profile") { saveProfile(using: save, progress: "Saving profile…") }.disabled(working)
                Button("Save & connect") {
                    saveProfile(using: open, progress: "Checking the connection…")
                }.keyboardShortcut(.defaultAction).disabled(working || !canOpen)
            }
        }.padding(20).frame(width: 530).interactiveDismissDisabled(working)
            .onChange(of: fields) { _ in clearTestResult() }
            .onChange(of: password) { _ in clearTestResult() }
            .onChange(of: profile.passwordPolicy) { _ in clearTestResult() }
            .sheet(isPresented: $showSsh) {
                SshConfiguration(prior: profile.ssh, entered: sshSecret, startup: sshStartup, apply: applySsh)
            }
            .task {
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
    }

    private func applySsh(_ settings: SshSettings?, secret: String) {
        let sameRoute = profile.ssh.map { settings?.matchesAuthentication($0) == true } ?? (settings == nil)
        if !sameRoute { clearPasswordForRoute() }
        profile.ssh = settings
        sshSecret = secret
        clearTestResult()
    }

    @MainActor
    private func verifyStartup(_ probe: EngineStartupProbe) async throws {
        let diagnosis = ConnectionProbeFailure(stage: .database, details: "The fixture database is missing.")
        let clipboard = NSPasteboard.withUniqueName()
        defer { clipboard.releaseGlobally() }
        copyDiagnostic(diagnosis.summary, asTechnical: false, to: clipboard)
        guard clipboard.string(forType: .string) == diagnosis.summary else {
            throw EngineStartupProbe.Failure("Copying the diagnostic summary changed its message.")
        }
        copyDiagnostic(diagnosis.technicalReport, asTechnical: true, to: clipboard)
        guard clipboard.string(forType: .string) == "\(diagnosis.summary)\n\n\(diagnosis.details)" else {
            throw EngineStartupProbe.Failure("Copying technical details omitted the driver message.")
        }
        copyFeedback = ""
        let initialSsh = SshSettings(host: "bastion.example.invalid", user: "cowboy", hostKey: "fixture-host-key")
        let sshPassword = "fixture-ssh-password"
        applySsh(initialSsh, secret: sshPassword)
        password = "original-postgres-fixture"
        profile.name = "Credential scope startup fixture"
        guard password == "original-postgres-fixture", sshSecret == sshPassword else {
            throw EngineStartupProbe.Failure("Renaming a profile discarded its entered credentials.")
        }
        routeField(\.host).wrappedValue = "old-endpoint.example.invalid"
        guard password.isEmpty, needsPasswordForRoute, sshSecret == sshPassword else {
            throw EngineStartupProbe.Failure("Changing the PostgreSQL host did not scope the database password to its previous endpoint.")
        }

        importText = "postgresql://cowboy:imported%40fixture@imported.example.invalid/postgres?sslmode=verify-full"
        loadConnection()
        guard fields.host == "imported.example.invalid", password == "imported@fixture", sshSecret == sshPassword,
              try Database.urlPassword(candidateAddress()).isEmpty else {
            throw EngineStartupProbe.Failure("The import lost its explicit password or carried it into the stored URL.")
        }
        routeField(\.rootCertificate).wrappedValue = "/fixture/changed-root.pem"
        guard password.isEmpty, sshSecret == sshPassword else {
            throw EngineStartupProbe.Failure("Changing the root certificate did not clear the database password independently of SSH.")
        }

        password = "password-for-old-bastion"
        let sshProbe = EngineStartupProbe(address: probe.address)
        sshStartup = sshProbe
        showSsh = true
        defer { showSsh = false; sshStartup = nil }
        try await probe.wait("SSH credential editor") { sshProbe.outcome != nil }
        try sshProbe.outcome?.get()
        showSsh = false
        guard profile.ssh?.host == "new-bastion.example.invalid", profile.ssh?.hostKey == "", sshSecret.isEmpty, password.isEmpty else {
            throw EngineStartupProbe.Failure("Applying a changed SSH route retained an old credential or host key.")
        }
        try await save(candidate(), password, sshSecret)
    }

    private func routeField(_ keyPath: WritableKeyPath<PostgresConnectionFields, String>) -> Binding<String> {
        Binding(get: { fields[keyPath: keyPath] }, set: { value in
            guard fields[keyPath: keyPath] != value else { return }
            clearPasswordForRoute()
            fields[keyPath: keyPath] = value
        })
    }

    private func clearPasswordForRoute() {
        if !password.isEmpty { needsPasswordForRoute = true }
        password = ""
    }

    private func clearTestResult() {
        if failure != nil || completedTest { status = "" }
        failure = nil
        completedTest = false
        copyFeedback = ""
    }

    private func copyDiagnostic(_ text: String, asTechnical: Bool, to clipboard: NSPasteboard) {
        clipboard.clearContents()
        copyFeedback = clipboard.setString(text, forType: .string) ?
            (asTechnical ? "Technical details copied" : "Diagnostic summary copied") : "Could not copy"
    }

    private func focusOnFailure(_ stage: ConnectionProbeFailure.Stage) {
        switch stage {
        case .ssh: showSsh = true
        case .reach: field = .host
        case .encryption:
            showCertificates = true
            field = .tls
        case .signIn: field = .password
        case .database: field = .database
        }
    }

    private func certificateField(_ label: String, text: Binding<String>) -> some View {
        HStack {
            TextField(label, text: text)
            Button("Choose…") {
                let panel = NSOpenPanel()
                panel.title = "Choose \(label)"
                panel.canChooseDirectories = false
                panel.allowsMultipleSelection = false
                if panel.runModal() == .OK, let path = panel.url?.path { text.wrappedValue = path }
            }.accessibilityLabel("Choose \(label)")
        }
    }

    private func loadConnection() {
        clearTestResult()
        do {
            let imported = try Database.importConnection(importText)
            fields = try Database.connectionFields(imported.address)
            importedAddress = imported.address
            password = imported.password
            needsPasswordForRoute = false
            importText = ""
            status = "Connection fields imported."
        } catch { status = error.localizedDescription }
    }

    private func copyConnection() {
        clearTestResult()
        do {
            let address = try candidateAddress()
            NSPasteboard.general.clearContents()
            if NSPasteboard.general.setString(address, forType: .string) {
                status = "Copied PostgreSQL URL without the password."
            } else {
                status = "Could not copy the PostgreSQL URL."
            }
        } catch { status = error.localizedDescription }
    }

    private func candidateAddress() throws -> String {
        try Database.connectionAddress(fields, preserving: importedAddress ?? original?.address)
    }

    private func candidate() throws -> SavedConnection {
        var result = profile
        result.address = try candidateAddress()
        result.name = result.name.trimmingCharacters(in: .whitespacesAndNewlines)
        if result.name.isEmpty { result.name = Database.profileEndpoint(result.address) }
        result.tag = result.tag?.trimmingCharacters(in: .whitespacesAndNewlines)
        if result.ssh != nil { _ = try Database.tunnelTarget(result.address) }
        if try original.map({ try Database.savedAddress($0.address) }) != result.address || original?.ssh != result.ssh {
            result.lastConnected = nil
        }
        return result
    }

    private func runProbe() {
        clearTestResult()
        do {
            let profile = try candidate()
            working = true
            status = "Testing PostgreSQL connection…"
            probe = Task { @MainActor in
                defer {
                    probe = nil
                    cancellingProbe = false
                    working = false
                }
                do {
                    let (report, settings) = try await test(profile, password, sshSecret)
                    try Task.checkCancellation()
                    self.profile.ssh = settings
                    status = report
                    completedTest = true
                }
                catch {
                    if Task.isCancelled { status = "Connection test cancelled." }
                    else if let diagnostic = error as? ConnectionProbeFailure { failure = diagnostic }
                    else { status = error.localizedDescription }
                }
            }
        } catch { status = error.localizedDescription }
    }

    private func saveProfile(using action: @escaping (SavedConnection, String, String) async throws -> Void, progress: String) {
        clearTestResult()
        do {
            let profile = try candidate()
            working = true
            status = progress
            Task { @MainActor in
                defer { working = false }
                do {
                    try await action(profile, password, sshSecret)
                    dismiss()
                } catch let diagnostic as ConnectionProbeFailure {
                    failure = diagnostic
                } catch { status = error.localizedDescription }
            }
        } catch { status = error.localizedDescription }
    }
}
