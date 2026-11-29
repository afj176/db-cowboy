import Foundation
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

struct SshSettings: Codable, Equatable, Sendable {
    var host = ""
    var user = ""
    var keyFile = ""
    var hostKey = ""
    var port = 22
    var rememberSecret = false

    func matchesAuthentication(_ other: SshSettings) -> Bool {
        host == other.host && port == other.port && user == other.user && keyFile == other.keyFile
            && (other.hostKey.isEmpty || hostKey == other.hostKey)
    }
}

struct SshHostKey: Sendable {
    let line: String
    let fingerprint: String
    let known: Bool
}

final class SshTunnel: @unchecked Sendable {
    private final class Child {
        private var pid: pid_t = -1
        private var status: Int32 = 0
        var succeeded: Bool { status == 0 }

        func start(_ arguments: [String], log: String, askpass: String? = nil, fifo: String? = nil) throws {
            let executable = "/usr/bin/ssh"
            var args = ([executable] + arguments).map { strdup($0) } + [nil]
            var environment = ProcessInfo.processInfo.environment
            environment["LC_ALL"] = "C"
            environment["SSH_ASKPASS_REQUIRE"] = askpass == nil ? "never" : "force"
            environment["SSH_ASKPASS"] = askpass
            environment["DBCOWBOY_SSH_FIFO"] = fifo
            var env = environment.map { strdup("\($0.key)=\($0.value)") } + [nil]
            defer {
                args.forEach { free($0) }
                env.forEach { free($0) }
            }
            #if canImport(Darwin)
            var actions: posix_spawn_file_actions_t?
            var attributes: posix_spawnattr_t?
            #else
            var actions = posix_spawn_file_actions_t()
            var attributes = posix_spawnattr_t()
            #endif
            guard posix_spawn_file_actions_init(&actions) == 0 else {
                throw DatabaseError(message: "Could not prepare the OpenSSH process.")
            }
            defer { posix_spawn_file_actions_destroy(&actions) }
            guard posix_spawnattr_init(&attributes) == 0 else {
                throw DatabaseError(message: "Could not prepare the OpenSSH process group.")
            }
            defer { posix_spawnattr_destroy(&attributes) }
            guard posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0,
                  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) == 0,
                  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, log, O_WRONLY | O_CREAT | O_APPEND, 0o600) == 0,
                  posix_spawnattr_setpgroup(&attributes, 0) == 0,
                  posix_spawnattr_setflags(&attributes, Int16(POSIX_SPAWN_SETPGROUP)) == 0,
                  posix_spawn(&pid, executable, &actions, &attributes, &args, &env) == 0 else {
                pid = -1
                throw DatabaseError(message: "Could not start OpenSSH. Verify that /usr/bin/ssh is installed.")
            }
        }

        func running() -> Bool {
            guard pid > 0 else { return false }
            var result: pid_t
            repeat { result = waitpid(pid, &status, WNOHANG) } while result < 0 && errno == EINTR
            if result == 0 { return true }
            if result > 0 { kill(-pid, SIGKILL) }
            pid = -1
            return false
        }

        func stop() {
            guard pid > 0 else { return }
            kill(-pid, SIGTERM)
            for _ in 0..<10 {
                if !running() { return }
                Thread.sleep(forTimeInterval: 0.02)
            }
            kill(-pid, SIGKILL)
            while waitpid(pid, &status, 0) < 0 && errno == EINTR {}
            pid = -1
        }

        deinit { stop() }
    }

    private let directory: String
    private let master = Child()
    private(set) var port = 0
    private(set) var recordedKey = ""

    private init() throws {
        var pattern = Array("/tmp/dbcowboy-ssh-XXXXXX".utf8CString)
        let path = pattern.withUnsafeMutableBufferPointer { buffer -> String? in
            guard let path = mkdtemp(buffer.baseAddress!) else { return nil }
            return String(cString: path)
        }
        guard let path else { throw DatabaseError(message: "Could not create a private SSH session directory.") }
        directory = path
    }

    deinit {
        master.stop()
        try? FileManager.default.removeItem(atPath: directory)
    }

    static func open(_ settings: SshSettings, secret: String, target: String, targetPort: Int) throws -> SshTunnel {
        let tunnel = try SshTunnel()
        try tunnel.start(settings, secret: secret, target: target, targetPort: targetPort)
        return tunnel
    }

    static func addressToken(_ value: String) -> Bool {
        let allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-%".utf8
        return !value.isEmpty && !value.hasPrefix("-") && value.utf8.allSatisfy { allowed.contains($0) }
    }

    private static func availablePort() throws -> Int {
        #if canImport(Darwin)
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        #else
        let fd = socket(AF_INET, Int32(SOCK_STREAM.rawValue), 0)
        #endif
        guard fd >= 0 else { throw DatabaseError(message: "Could not allocate a loopback SSH port.") }
        defer { close(fd) }
        _ = fcntl(fd, F_SETFD, FD_CLOEXEC)
        var address = sockaddr_in()
        address.sin_family = sa_family_t(AF_INET)
        address.sin_addr = in_addr(s_addr: in_addr_t(INADDR_LOOPBACK).bigEndian)
        var length = socklen_t(MemoryLayout<sockaddr_in>.size)
        #if canImport(Darwin)
        address.sin_len = UInt8(length)
        #endif
        let status = withUnsafeMutablePointer(to: &address) { ptr in
            ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { socketAddress in
                bind(fd, socketAddress, length) == 0 && getsockname(fd, socketAddress, &length) == 0
            }
        }
        guard status else { throw DatabaseError(message: "Could not allocate a loopback SSH port.") }
        return Int(UInt16(bigEndian: address.sin_port))
    }

    private func readFile(_ path: String, limit: Int) -> String {
        guard let handle = FileHandle(forReadingAtPath: path) else { return "" }
        defer { try? handle.close() }
        return String(decoding: (try? handle.read(upToCount: limit)) ?? Data(), as: UTF8.self)
    }

    private func start(_ settings: SshSettings, secret: String, target: String, targetPort: Int) throws {
        guard Self.addressToken(settings.host), Self.addressToken(settings.user), Self.addressToken(target),
              (1...65535).contains(settings.port), (1...65535).contains(targetPort) else {
            throw DatabaseError(message: "Enter a valid SSH host, SSH user, and TCP database endpoint.")
        }
        guard !settings.keyFile.utf8.contains(0), !settings.keyFile.contains("%"),
              settings.keyFile.isEmpty || settings.keyFile.hasPrefix("/") else {
            throw DatabaseError(message: "Enter an absolute path to the SSH private key without % characters.")
        }
        guard secret.utf8.count <= 4000, !secret.utf8.contains(where: { [0, 10, 13].contains($0) }) else {
            throw DatabaseError(message: "The SSH secret must be a single line.")
        }
        guard !settings.keyFile.isEmpty || !secret.isEmpty else {
            throw DatabaseError(message: "Enter an SSH password or select a private key.")
        }
        guard !settings.hostKey.isEmpty else {
            throw DatabaseError(message: "Verify the SSH server's host key before connecting.")
        }
        guard settings.hostKey.utf8.count <= 4096, settings.hostKey.hasPrefix("dbcowboy "),
              !settings.hostKey.utf8.contains(where: { [0, 10, 13].contains($0) }) else {
            throw DatabaseError(message: "The recorded SSH host key is invalid.")
        }
        let known = directory + "/known_hosts", control = directory + "/control", log = directory + "/ssh.log"
        let files = FileManager.default
        guard files.createFile(atPath: known, contents: Data((settings.hostKey + "\n").utf8),
                               attributes: [.posixPermissions: 0o600]) else {
            throw DatabaseError(message: "Could not prepare the private SSH session directory.")
        }
        let askpass = directory + "/askpass", fifo = directory + "/secret"
        var reader: Int32 = -1, writer: Int32 = -1
        defer {
            if reader >= 0 { close(reader) }
            if writer >= 0 { close(writer) }
        }
        if !secret.isEmpty {
            let helper = "#!/bin/sh\nIFS= read -r answer < \"$DBCOWBOY_SSH_FIFO\" || exit 1\nrm -f \"$DBCOWBOY_SSH_FIFO\"\nprintf '%s\\n' \"$answer\"\n"
            guard files.createFile(atPath: askpass, contents: Data(helper.utf8), attributes: [.posixPermissions: 0o700]),
                  mkfifo(fifo, 0o600) == 0 else {
                throw DatabaseError(message: "Could not prepare the private SSH password prompt.")
            }
            reader = openFIFO(fifo, mode: O_RDONLY)
            writer = reader < 0 ? -1 : openFIFO(fifo, mode: O_WRONLY)
            let line = Array((secret + "\n").utf8)
            guard writer >= 0, line.withUnsafeBytes({ write(writer, $0.baseAddress, $0.count) }) == line.count else {
                throw DatabaseError(message: "Could not supply the SSH password to OpenSSH.")
            }
        }

        let base = ["-F", "/dev/null", "-S", control, "-p", String(settings.port), "-l", settings.user]
        var args = base + ["-N", "-M", "-T", "-o", "ControlPersist=no", "-o", "ExitOnForwardFailure=yes",
            "-o", "ConnectTimeout=8", "-o", "ServerAliveInterval=20", "-o", "ServerAliveCountMax=2",
            "-o", "ForwardAgent=no", "-o", "UpdateHostKeys=no", "-o", "HashKnownHosts=no", "-o", "CheckHostIP=no",
            "-o", "HostKeyAlias=dbcowboy", "-o", "GlobalKnownHostsFile=/dev/null", "-o", "UserKnownHostsFile=\(known)",
            "-o", "StrictHostKeyChecking=yes",
            "-o", "NumberOfPasswordPrompts=1", "-o", secret.isEmpty ? "BatchMode=yes" : "BatchMode=no"]
        if settings.keyFile.isEmpty {
            args += ["-o", "PubkeyAuthentication=no", "-o", "PreferredAuthentications=password,keyboard-interactive"]
        } else {
            args += ["-o", "IdentitiesOnly=yes", "-o", "PreferredAuthentications=publickey", "-i", settings.keyFile]
        }
        try master.start(args + ["--", settings.host], log: log,
                         askpass: secret.isEmpty ? nil : askpass, fifo: secret.isEmpty ? nil : fifo)
        let deadline = ProcessInfo.processInfo.systemUptime + 12
        while master.running() && !files.fileExists(atPath: control) && ProcessInfo.processInfo.systemUptime < deadline {
            Thread.sleep(forTimeInterval: 0.03)
        }
        guard files.fileExists(atPath: control), master.running() else {
            let reason = readFile(log, limit: 4096)
            throw DatabaseError(message: reason.isEmpty ? "SSH authentication timed out." : "Could not open the SSH tunnel. \(reason)")
        }
        if !secret.isEmpty {
            try files.removeItem(atPath: askpass)
            try? files.removeItem(atPath: fifo)
        }
        recordedKey = readFile(known, limit: 4097).split(separator: "\n").first.map(String.init) ?? ""
        guard recordedKey.hasPrefix("dbcowboy ") else {
            throw DatabaseError(message: "OpenSSH did not record the SSH server's host key.")
        }
        let destination = target.contains(":") ? "[\(target)]" : target
        for _ in 0..<3 {
            let candidate = try Self.availablePort()
            let request = Child()
            let forward = "127.0.0.1:\(candidate):\(destination):\(targetPort)"
            try request.start(base + ["-O", "forward", "-L", forward, "--", settings.host], log: log)
            let stop = ProcessInfo.processInfo.systemUptime + 3
            while request.running() && ProcessInfo.processInfo.systemUptime < stop { Thread.sleep(forTimeInterval: 0.02) }
            if !request.running() && request.succeeded { port = candidate; return }
        }
        throw DatabaseError(message: "OpenSSH could not start a PostgreSQL loopback forward. " + readFile(log, limit: 4096))
    }

    /// Finds the key to pin for a bastion without authenticating: the user's own known_hosts first,
    /// then ssh-keyscan. `known` is true when the key came from known_hosts and needs no confirmation.
    static func resolveHostKey(_ settings: SshSettings) throws -> SshHostKey {
        guard addressToken(settings.host), (1...65535).contains(settings.port) else {
            throw DatabaseError(message: "Enter a valid SSH host and port.")
        }
        let name = settings.port == 22 ? settings.host : "[\(settings.host)]:\(settings.port)"
        let userKnown = NSHomeDirectory() + "/.ssh/known_hosts"
        if FileManager.default.fileExists(atPath: userKnown) {
            let found = runTool("/usr/bin/ssh-keygen", ["-F", name, "-f", userKnown])
            if found.status == 0, !found.output.contains("@revoked"), let key = preferredKey(found.output) {
                return SshHostKey(line: "dbcowboy \(key.type) \(key.key)", fingerprint: "", known: true)
            }
        }
        let scanned = runTool("/usr/bin/ssh-keyscan",
                              ["-T", "8", "-p", String(settings.port), "-t", "ed25519,ecdsa,rsa", settings.host])
        guard let key = preferredKey(scanned.output) else {
            throw DatabaseError(message: "Could not read the SSH server's host key from \(settings.host):\(settings.port).")
        }
        let listed = runTool("/usr/bin/ssh-keygen", ["-l", "-E", "sha256", "-f", "-"], input: "\(key.type) \(key.key)\n")
        let fields = listed.output.split(whereSeparator: { $0 == " " || $0 == "\n" }).map(String.init)
        guard listed.status == 0, let fingerprint = fields.first(where: { $0.hasPrefix("SHA256:") }) else {
            throw DatabaseError(message: "Could not compute the SSH server's host key fingerprint.")
        }
        let kind = fields.last.map { $0.trimmingCharacters(in: CharacterSet(charactersIn: "()")) } ?? key.type
        return SshHostKey(line: "dbcowboy \(key.type) \(key.key)", fingerprint: "\(kind) \(fingerprint)", known: false)
    }

    private static func preferredKey(_ output: String) -> (type: String, key: String)? {
        let typeCharacters = Array("abcdefghijklmnopqrstuvwxyz0123456789@.-".utf8)
        let keyCharacters = Array("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+/=".utf8)
        func rank(_ type: String) -> Int {
            if type == "ssh-ed25519" { return 0 }
            if type.hasPrefix("ecdsa-sha2-") { return 1 }
            if type == "ssh-rsa" { return 2 }
            return 3
        }
        var best: (type: String, key: String)?
        for line in output.split(separator: "\n") {
            let fields = line.split(separator: " ").map(String.init)
            guard fields.count >= 3, !fields[0].hasPrefix("#"), !fields[0].hasPrefix("@"),
                  !fields[1].isEmpty, fields[1].utf8.allSatisfy({ typeCharacters.contains($0) }),
                  !fields[2].isEmpty, fields[2].utf8.count <= 3000,
                  fields[2].utf8.allSatisfy({ keyCharacters.contains($0) }) else { continue }
            if let current = best, rank(current.type) <= rank(fields[1]) { continue }
            best = (type: fields[1], key: fields[2])
        }
        return best
    }

    private static func runTool(_ path: String, _ arguments: [String], input: String? = nil) -> (status: Int32, output: String) {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: path)
        process.arguments = arguments
        var environment = ProcessInfo.processInfo.environment
        environment["LC_ALL"] = "C"
        process.environment = environment
        let output = Pipe(), feed = Pipe()
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        if input == nil { process.standardInput = FileHandle.nullDevice } else { process.standardInput = feed }
        do { try process.run() } catch { return (-1, "") }
        if let input {
            feed.fileHandleForWriting.write(Data(input.utf8))
            try? feed.fileHandleForWriting.close()
        }
        let data = output.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        return (process.terminationStatus, String(decoding: data.prefix(65536), as: UTF8.self))
    }

    private func openFIFO(_ path: String, mode: Int32) -> Int32 {
        #if canImport(Darwin)
        Darwin.open(path, mode | O_NONBLOCK | O_CLOEXEC)
        #else
        Glibc.open(path, mode | O_NONBLOCK | O_CLOEXEC)
        #endif
    }

    static func checkFixture(_ uri: String) throws {
        let env = ProcessInfo.processInfo.environment
        guard let portText = env["DBCOWBOY_TEST_SSH_PORT"] else { return }
        guard let port = Int(portText), let user = env["DBCOWBOY_TEST_SSH_USER"],
              let secret = env["DBCOWBOY_TEST_SSH_PASSWORD"], let certificate = env["DBCOWBOY_TEST_SSH_CERTIFICATE"],
              let keyFile = env["DBCOWBOY_TEST_SSH_KEY_FILE"], let passphrase = env["DBCOWBOY_TEST_SSH_KEY_PASSPHRASE"],
              let wrongHostKey = env["DBCOWBOY_TEST_SSH_WRONG_HOST_KEY"] else {
            throw DatabaseError(message: "The disposable SSH fixture is incomplete.")
        }
        let targetPort = try Database.tunnelTarget(uri).port
        let fixture = "postgresql:///?host=dbcowboy-postgres.test&hostaddr=127.0.0.1&port=\(targetPort)&user=postgres&dbname=postgres&sslmode=verify-full&sslrootcert=\(certificate)"
        let credential = try Database.urlPassword(uri)
        func verify(_ tunnel: SshTunnel, address: String = fixture) throws {
            let forwarded = try Database.tunneledAddress(address, port: tunnel.port)
            let result = try Database.read(forwarded, sql: "SELECT current_setting('transaction_read_only'), (SELECT ssl FROM pg_stat_ssl WHERE pid=pg_backend_pid())", password: credential)
            guard result.rows == [["on", "t"]],
                  try Database.probeConnection(forwarded, password: credential).hasSuffix(" · TLS on") else {
                throw DatabaseError(message: "The SSH fixture did not preserve PostgreSQL TLS and the read-only default.")
            }
        }
        var settings = SshSettings(host: "127.0.0.1", user: user, port: port)
        settings.hostKey = try resolveHostKey(settings).line
        let initial = try open(settings, secret: secret, target: "127.0.0.1", targetPort: targetPort)
        try verify(initial)
        settings.hostKey = initial.recordedKey
        var key = settings
        key.keyFile = keyFile
        try verify(open(key, secret: passphrase, target: "127.0.0.1", targetPort: targetPort))
        var wrong = settings
        wrong.hostKey = wrongHostKey
        do {
            _ = try open(wrong, secret: secret, target: "127.0.0.1", targetPort: targetPort)
            throw DatabaseError(message: "OpenSSH accepted a changed bastion key.")
        } catch let error as DatabaseError where error.message.contains("HOST IDENTIFICATION HAS CHANGED") {}
        let invalidName = fixture.replacingOccurrences(of: "dbcowboy-postgres.test", with: "wrong-postgres.test")
        do {
            try verify(open(settings, secret: secret, target: "127.0.0.1", targetPort: targetPort), address: invalidName)
            throw DatabaseError(message: "PostgreSQL accepted a mismatched TLS hostname through SSH.")
        } catch let failure as ConnectionProbeFailure where failure.stage == .encryption &&
                    failure.details.contains("wrong-postgres.test") {}
    }
}
