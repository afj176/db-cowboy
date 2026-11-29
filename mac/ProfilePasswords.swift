import Foundation
import Security

struct ProfilePasswords {
    private let keychain: SecKeychain?

    init(keychain: SecKeychain? = nil) {
        self.keychain = keychain
    }

    private func item(_ id: UUID, ssh: Bool) -> [String: Any] {
        [kSecClass as String: kSecClassGenericPassword,
         kSecAttrService as String: "com.dbcowboy.App.postgresql",
         kSecAttrAccount as String: id.uuidString + (ssh ? ":ssh" : "")]
    }

    private func match(_ id: UUID, ssh: Bool) -> [String: Any] {
        var query = item(id, ssh: ssh)
        if let keychain { query[kSecMatchSearchList as String] = [keychain] }
        return query
    }

    func read(_ id: UUID, ssh: Bool = false) throws -> String? {
        var query = match(id, ssh: ssh)
        query[kSecReturnData as String] = true
        query[kSecMatchLimit as String] = kSecMatchLimitOne
        var value: CFTypeRef?
        let status = SecItemCopyMatching(query as CFDictionary, &value)
        if status == errSecItemNotFound { return nil }
        try check(status)
        guard let data = value as? Data, let password = String(data: data, encoding: .utf8) else {
            throw DatabaseError(message: "The Keychain item does not contain a PostgreSQL password.")
        }
        return password
    }

    func write(_ password: String, for id: UUID, ssh: Bool = false) throws {
        let query = match(id, ssh: ssh)
        let attributes = [kSecValueData as String: Data(password.utf8)]
        let status = SecItemUpdate(query as CFDictionary, attributes as CFDictionary)
        if status == errSecItemNotFound {
            var newItem = item(id, ssh: ssh)
            if let keychain { newItem[kSecUseKeychain as String] = keychain }
            newItem[kSecValueData as String] = Data(password.utf8)
            newItem[kSecAttrLabel as String] = ssh ? "DB Cowboy SSH credential" : "DB Cowboy PostgreSQL password"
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

    func remove(_ id: UUID, ssh: Bool = false) throws {
        let status = SecItemDelete(match(id, ssh: ssh) as CFDictionary)
        if status != errSecItemNotFound { try check(status) }
    }

    func saveProfiles(_ profiles: [SavedConnection], in store: WorkspaceStore,
                      adding credentials: [(ProfileCredentialKey, String)] = [],
                      retiring retired: [ProfileCredentialKey]) throws -> Bool {
        try store.saveProfiles(profiles, adding: credentials, retiring: retired,
                               writeCredential: { try write($1, for: $0.id, ssh: $0.ssh) },
                               removeCredential: { try remove($0.id, ssh: $0.ssh) })
    }

    private func check(_ status: OSStatus) throws {
        guard status == errSecSuccess else {
            let detail = SecCopyErrorMessageString(status, nil) as String? ?? "OSStatus \(status)"
            throw DatabaseError(message: "macOS Keychain could not access this password. \(detail)")
        }
    }

    static func checkFixture() throws {
        guard let path = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_KEYCHAIN_PATH"] else { return }
        var keychain: SecKeychain?
        let open = path.withCString { SecKeychainOpen($0, &keychain) }
        guard open == errSecSuccess, let keychain else {
            throw DatabaseError(message: "Could not open the disposable Keychain fixture (OSStatus \(open)).")
        }
        let passwords = ProfilePasswords(keychain: keychain)
        let id = UUID(), other = UUID()
        defer {
            try? passwords.remove(id)
            try? passwords.remove(id, ssh: true)
        }
        try passwords.write("fixture-雪-first", for: id)
        try passwords.write("fixture-ssh-passphrase", for: id, ssh: true)
        guard try passwords.read(id) == "fixture-雪-first", try passwords.read(other) == nil,
              try passwords.read(id, ssh: true) == "fixture-ssh-passphrase" else {
            throw DatabaseError(message: "Keychain password lookup or profile isolation failed.")
        }
        try passwords.write("fixture-雪-updated", for: id)
        guard try passwords.read(id) == "fixture-雪-updated" else {
            throw DatabaseError(message: "Keychain password replacement failed.")
        }
        try passwords.remove(id)
        try passwords.remove(id)
        guard try passwords.read(id) == nil, try passwords.read(id, ssh: true) == "fixture-ssh-passphrase" else {
            throw DatabaseError(message: "Keychain password removal failed.")
        }
    }
}
