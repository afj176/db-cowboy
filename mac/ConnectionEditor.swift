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
    @Environment(\.trail) private var theme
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
        VStack(alignment: .leading, spacing: 0) {
            VStack(alignment: .leading, spacing: 6) {
                Text(original.map { "Edit \($0.displayName)" } ?? "New PostgreSQL connection")
                    .font(.trail(22, .heavy)).tracking(-0.5).foregroundStyle(theme.ink)
                Text("Paste a connection string or fill in the fields. Nothing is saved until you connect.")
                    .font(.trail(13.5)).foregroundStyle(theme.ink3)
            }
            .padding(EdgeInsets(top: 24, leading: 28, bottom: 4, trailing: 28))
            ScrollView {
                fieldsForm.padding(EdgeInsets(top: 18, leading: 28, bottom: 18, trailing: 28))
            }
            .disabled(working)
            VStack(alignment: .leading, spacing: 10) {
                checkStrip
                diagnostics
            }
            .padding(.horizontal, 28)
            HStack(spacing: 10) {
                if working { ProgressView().controlSize(.small) }
                Button("Test") { runProbe() }.disabled(working)
                Spacer()
                Button(probe == nil ? "Cancel" : "Cancel test") {
                    if let probe {
                        cancellingProbe = true
                        status = "Cancelling connection test…"
                        probe.cancel()
                    } else { dismiss() }
                }.keyboardShortcut(.cancelAction).disabled(cancellingProbe || (working && probe == nil))
                Button("Save") { saveProfile(using: save, progress: "Saving connection…") }
                    .disabled(working).help("Save without connecting")
                Button("Connect") {
                    saveProfile(using: open, progress: "Checking the connection…")
                }
                .buttonStyle(.trailPrimary)
                .keyboardShortcut(.defaultAction).disabled(working || !canOpen)
            }
            .buttonStyle(.trail)
            .padding(EdgeInsets(top: 18, leading: 28, bottom: 22, trailing: 28))
        }
        .frame(minWidth: 560, maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .interactiveDismissDisabled(working)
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

    private var fieldsForm: some View {
        VStack(alignment: .leading, spacing: 16) {
            TrailLabeled("Connection string") {
                HStack(spacing: 8) {
                    SecureField("Connection string", text: $importText,
                                prompt: Text("postgresql://user@host:5432/database"))
                        .trailField(mono: true).onSubmit(loadConnection)
                    Button("Fill fields", action: loadConnection).disabled(importText.isEmpty)
                    Button("Copy URL", action: copyConnection).help("Copy the PostgreSQL URL without the password")
                }
                .buttonStyle(.trail)
            }
            HStack(alignment: .top, spacing: 12) {
                TrailLabeled("Host") {
                    TextField("Host", text: routeField(\.host)).focused($field, equals: .host).trailField()
                }
                TrailLabeled("Port") { TextField("Port", text: routeField(\.port)).trailField() }.frame(width: 120)
            }
            HStack(alignment: .top, spacing: 12) {
                TrailLabeled("User") { TextField("User", text: routeField(\.user)).trailField() }
                TrailLabeled("Password") {
                    SecureField("Password", text: $password, prompt: Text(needsPasswordForRoute ? "Re-enter for this endpoint" : "Password"))
                        .focused($field, equals: .password).trailField()
                }
            }
            HStack(alignment: .top, spacing: 12) {
                TrailLabeled("Database") {
                    TextField("Database", text: routeField(\.database)).focused($field, equals: .database).trailField()
                }
                TrailLabeled("Name") { TextField("Connection name", text: $profile.name).trailField() }
            }
            HStack(alignment: .top, spacing: 16) {
                TrailLabeled("Remember password") {
                    TrailSegmented("Remember password", selection: $profile.passwordPolicy, segments: [
                        TrailSegment("Keychain", ProfilePasswordPolicy.keychain),
                        TrailSegment("This session", ProfilePasswordPolicy.session),
                        TrailSegment("Ask", ProfilePasswordPolicy.ask)
                    ])
                }
                TrailLabeled("Opens as") {
                    TrailSegmented("Opens as", selection: Binding(get: { profile.startsReadOnly != false },
                                                                  set: { profile.startsReadOnly = $0 }),
                                   segments: [TrailSegment("Read-only", true), TrailSegment("Editable", false)])
                        .help("Editable sessions still review every write before it runs.")
                }
            }
            disclosureRow
            if showCertificates { tlsSettings }
            HStack(alignment: .top, spacing: 12) {
                TrailLabeled("Tag") {
                    TextField("Tag", text: Binding(get: { profile.tag ?? "" }, set: { profile.tag = $0 })).trailField()
                }
                .frame(maxWidth: 260)
                Spacer()
            }
        }
    }

    private var tlsTitle: String {
        fields.sslMode.isEmpty ? (original == nil ? "automatic" : "driver default") : fields.sslMode
    }

    private var disclosureRow: some View {
        HStack(spacing: 18) {
            Button { showCertificates.toggle() } label: {
                Label("TLS: \(tlsTitle)", systemImage: showCertificates ? "chevron.down" : "chevron.right")
            }
            Button { showSsh = true } label: {
                Label("SSH tunnel: " + (profile.ssh.map { "\($0.user)@\($0.host):\($0.port)" } ?? "off"),
                      systemImage: "chevron.right")
            }
            Toggle("Production", isOn: Binding(get: { profile.production == true }, set: { profile.production = $0 }))
                .toggleStyle(.checkbox)
            Toggle("Favorite", isOn: Binding(get: { profile.favorite == true }, set: { profile.favorite = $0 }))
                .toggleStyle(.checkbox)
        }
        .buttonStyle(.plain)
        .font(.trail(13.5, .semibold))
        .foregroundStyle(theme.ink)
    }

    private var tlsSettings: some View {
        VStack(alignment: .leading, spacing: 10) {
            Picker("TLS mode", selection: routeField(\.sslMode)) {
                ForEach(PostgresConnectionFields.sslModes, id: \.self) { mode in
                    Text(mode.isEmpty ? (original == nil ? "Automatic" : "Driver default") : mode).tag(mode)
                }
            }
            .focused($field, equals: .tls)
            .frame(maxWidth: 320)
            certificateField("Root CA", text: routeField(\.rootCertificate))
            certificateField("Client certificate", text: routeField(\.clientCertificate))
            certificateField("Client private key", text: routeField(\.clientKey))
        }
        .padding(14)
        .background(RoundedRectangle(cornerRadius: 12).fill(theme.surface))
        .overlay(RoundedRectangle(cornerRadius: 12).strokeBorder(theme.line, lineWidth: 1))
    }

    private enum StepState { case waiting, running, done, failed }

    private struct CheckStep {
        let stage: ConnectionProbeFailure.Stage
        let title: String
    }

    private var checkSteps: [CheckStep] {
        var steps: [CheckStep] = []
        if profile.ssh != nil { steps.append(CheckStep(stage: .ssh, title: "SSH tunnel")) }
        steps.append(CheckStep(stage: .reach, title: "Reached host"))
        steps.append(CheckStep(stage: .encryption, title: fields.sslMode == "disable" ? "TLS off" : "TLS verified"))
        steps.append(CheckStep(stage: .signIn, title: "Signed in"))
        steps.append(CheckStep(stage: .database, title: "Opening \(fields.database.isEmpty ? "database" : fields.database)"))
        return steps
    }

    private func stepState(_ index: Int, of steps: [CheckStep]) -> StepState {
        if completedTest { return .done }
        if let failure, let failed = steps.firstIndex(where: { $0.stage == failure.stage }) {
            return index < failed ? .done : index == failed ? .failed : .waiting
        }
        if working { return index == 0 ? .running : .waiting }
        return .waiting
    }

    private func stepColor(_ state: StepState) -> Color {
        switch state {
        case .done: return theme.ok
        case .failed: return theme.warningText
        case .running, .waiting: return theme.ink2
        }
    }

    /// The staged check: Reached host → TLS verified → Signed in → Opening the database, on a soft teal panel.
    private var checkStrip: some View {
        let steps = checkSteps
        return HStack(spacing: 16) {
            ForEach(Array(steps.enumerated()), id: \.offset) { item in
                let state = stepState(item.offset, of: steps)
                HStack(spacing: 6) {
                    if state == .running {
                        ProgressView().controlSize(.small)
                    } else {
                        Image(systemName: state == .done ? "checkmark.circle.fill" : state == .failed ? "xmark.circle.fill" : "circle.dashed")
                            .foregroundStyle(stepColor(state))
                    }
                    Text(item.element.title).font(.trail(13, .semibold)).foregroundStyle(stepColor(state))
                }
                .accessibilityElement(children: .combine)
            }
            Spacer(minLength: 0)
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 14)
        .background(RoundedRectangle(cornerRadius: 12).fill(theme.okSoft))
    }

    @ViewBuilder private var diagnostics: some View {
        if let failure {
            VStack(alignment: .leading, spacing: 4) {
                Label(failure.headline, systemImage: "exclamationmark.circle").font(.trail(13.5, .bold))
                Text(failure.advice).font(.trail(13))
                HStack {
                    Button(failure.actionTitle) { focusOnFailure(failure.stage) }
                    Button("Copy diagnostic summary") { copyDiagnostic(failure.summary, asTechnical: false, to: .general) }
                    if !copyFeedback.isEmpty { Text(copyFeedback).font(.trail(12)) }
                }
                .buttonStyle(.trail)
                if !failure.details.isEmpty {
                    DisclosureGroup("Technical details") {
                        ScrollView {
                            Text(failure.details).font(.trailMono(11)).textSelection(.enabled)
                                .frame(maxWidth: .infinity, alignment: .leading)
                        }.frame(maxHeight: 100)
                        Button("Copy technical details") { copyDiagnostic(failure.technicalReport, asTechnical: true, to: .general) }
                    }.id(failure.headline)
                }
            }
            .foregroundStyle(theme.ink)
        } else if !status.isEmpty {
            Text(status).textSelection(.enabled).font(.trail(13)).foregroundStyle(theme.ink2)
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
