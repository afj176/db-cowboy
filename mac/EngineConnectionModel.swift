import Foundation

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
