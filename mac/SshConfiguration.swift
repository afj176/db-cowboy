import AppKit
import SwiftUI

struct SshConfiguration: View {
    let prior: SshSettings?
    let startup: EngineStartupProbe?
    let apply: (SshSettings?, String) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var draft: SshSettings
    @State private var port: String
    @State private var secret: String
    @State private var needsSecretForRoute = false
    @State private var resetTrust = false

    init(prior: SshSettings?, entered: String, startup: EngineStartupProbe? = nil,
         apply: @escaping (SshSettings?, String) -> Void) {
        self.prior = prior
        self.startup = startup
        self.apply = apply
        _draft = State(initialValue: prior ?? SshSettings())
        _port = State(initialValue: String(prior?.port ?? 22))
        _secret = State(initialValue: entered)
    }

    private var valid: Bool {
        SshTunnel.addressToken(draft.host) && SshTunnel.addressToken(draft.user) &&
            Int(port).map { (1...65535).contains($0) } == true &&
            (draft.keyFile.isEmpty || (draft.keyFile.hasPrefix("/") && !draft.keyFile.contains("%")))
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("PostgreSQL SSH tunnel").font(.title2.bold())
            Text("Connect to PostgreSQL through a bastion. SSH listens on loopback only.").foregroundStyle(.secondary)
            TextField("SSH host", text: routeField($draft.host))
            TextField("SSH port", text: routeField($port))
            TextField("SSH user", text: routeField($draft.user))
            HStack {
                let keyPath = routeField($draft.keyFile)
                TextField("Private key path (optional)", text: keyPath)
                Button("Choose key…") {
                    let picker = NSOpenPanel()
                    picker.canChooseDirectories = false
                    picker.allowsMultipleSelection = false
                    if picker.runModal() == .OK, let path = picker.url?.path { keyPath.wrappedValue = path }
                }
            }
            SecureField("SSH password or key passphrase", text: $secret,
                        prompt: Text(needsSecretForRoute ? "Re-enter for this SSH route" : "SSH password or key passphrase"))
            Toggle("Remember SSH secret when saving the connection", isOn: $draft.rememberSecret)

            if prior?.hostKey.isEmpty == false {
                Toggle("Reset recorded SSH host key on reconnect", isOn: trustReset)
                    .disabled(prior?.host != draft.host || prior?.port != Int(port))
            } else {
                Text("The first connection asks you to verify the server key, then records it.").font(.caption).foregroundStyle(.secondary)
            }
            HStack {
                Button("Use direct connection") { apply(nil, ""); dismiss() }
                Spacer()
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                Button("Use SSH tunnel") {
                    if applyDraft() { dismiss() }
                }.keyboardShortcut(.defaultAction).disabled(!valid)
            }
        }.padding(18).frame(width: 550)
            .task {
                if let startup { await startup.run { try verifyStartup() } }
            }
    }

    private var trustReset: Binding<Bool> {
        Binding(get: { resetTrust }, set: { enabled in
            if enabled && !resetTrust { clearSecretForRoute() }
            resetTrust = enabled
        })
    }

    private func applyDraft() -> Bool {
        guard valid, let number = Int(port) else { return false }
        draft.port = number
        if resetTrust || prior?.host != draft.host || prior?.port != number { draft.hostKey = "" }
        apply(draft, secret)
        return true
    }

    @MainActor
    private func verifyStartup() throws {
        guard secret == "fixture-ssh-password", prior?.hostKey == "fixture-host-key" else {
            throw EngineStartupProbe.Failure("The SSH editor did not open with its existing route and entered credential.")
        }
        trustReset.wrappedValue = true
        guard secret.isEmpty, needsSecretForRoute else {
            throw EngineStartupProbe.Failure("Resetting trust did not clear the entered SSH credential.")
        }
        trustReset.wrappedValue = false
        secret = "password-for-original-bastion"
        routeField($draft.host).wrappedValue = "new-bastion.example.invalid"
        guard secret.isEmpty, applyDraft() else {
            throw EngineStartupProbe.Failure("The new bastion retained the previous route's credential or could not be applied.")
        }
    }

    private func routeField(_ field: Binding<String>) -> Binding<String> {
        Binding(get: { field.wrappedValue }, set: { value in
            guard field.wrappedValue != value else { return }
            clearSecretForRoute()
            field.wrappedValue = value
        })
    }

    private func clearSecretForRoute() {
        if !secret.isEmpty { needsSecretForRoute = true }
        secret = ""
    }
}

/// Pins a bastion's host key before any credential is sent: recorded key → unchanged; the user's own
/// known_hosts → trusted silently; otherwise the user confirms the scanned fingerprint.
@MainActor
enum SshHostKeyTrust {
    static func verify(_ route: SshSettings?) async throws -> SshSettings? {
        guard var settings = route, settings.hostKey.isEmpty else { return route }
        let current = settings
        let key: SshHostKey
        do {
            key = try await Task.detached { try SshTunnel.resolveHostKey(current) }.value
        } catch {
            throw ConnectionProbeFailure(stage: .ssh, details: error.localizedDescription)
        }
        if !key.known {
            let alert = NSAlert()
            alert.alertStyle = .warning
            alert.messageText = "Verify the SSH server"
            alert.informativeText = "DB Cowboy has not connected to \(current.user)@\(current.host):\(current.port) before. " +
                "Check that this fingerprint matches the server's before you trust it.\n\n\(key.fingerprint)"
            alert.addButton(withTitle: "Trust and connect")
            alert.addButton(withTitle: "Cancel")
            guard alert.runModal() == .alertFirstButtonReturn else {
                throw ConnectionProbeFailure(stage: .ssh, details: "The SSH server's host key was not trusted. Nothing was recorded.")
            }
        }
        settings.hostKey = key.line
        return settings
    }
}
