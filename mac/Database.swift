import CLibPQ
import Foundation

struct Relation: Hashable, Sendable {
    let schema: String
    let name: String
    var kind = "r"
    var keyed = true
    var objectID: String? = nil
    var qualified: String { "\(schema).\(name)" }
    var editable: Bool { kind == "r" || kind == "p" }
}

struct ForeignKeyLink: Sendable {
    let name: String
    let source: Relation
    let target: Relation
    let sourceColumns: String
    let targetColumns: String
}

struct RelationshipGraph: Sendable {
    let links: [ForeignKeyLink]
    let truncated: Bool
}

struct RowEditAccess: Equatable, Sendable {
    let insert: Bool
    let update: Bool
    let delete: Bool
}

extension Relation {
    func rowEditNote(enabled: Bool, access: RowEditAccess?) -> String? {
        guard editable else { return "This relation is read-only in the table browser." }
        if let access, !access.insert && !access.update && !access.delete {
            return "This connection has no staged write access to this table."
        }
        guard enabled else { return "Enable row edits to stage changes." }
        if !keyed { return "Updates and deletes require a primary key." }
        guard let access, !(access.insert && access.update && access.delete) else { return nil }
        let actions = [(access.insert, "inserts"), (access.update, "updates"), (access.delete, "deletes")]
            .compactMap { allowed, action in allowed ? action : nil }
        return "This connection can stage " + actions.joined(separator: ", ") + "."
    }
}

struct QueryResult: Sendable {
    let presentationID = UUID()
    var columns: [String] = []
    var rows: [[String]] = []
    var truncated = false
    var connectionLabel = ""
    var snapshots: [String] = []
    var affected = 0
    var committed = false
    var nullColumns: [Set<Int>] = []
    var primaryKey: [String] = []
    var rowEditAccess: RowEditAccess?
    var partialProjection = false
    /// MySQL, MariaDB and SQLite browse pages: each row's key in exact form, for staging row edits.
    var rowKeys: [[String]] = []

    func isNull(row: Int, column: Int) -> Bool {
        nullColumns.indices.contains(row) && nullColumns[row].contains(column)
    }

    var sessionCounts: (total: Int, active: Int, idle: Int, waiting: Int) {
        let state = columns.firstIndex(of: "state")
        let wait = columns.firstIndex(of: "wait_event_type")
        func read(_ row: [String], _ index: Int?) -> String {
            index.flatMap { row.indices.contains($0) ? row[$0] : nil } ?? ""
        }
        return (rows.count, rows.filter { read($0, state) == "active" }.count,
                rows.filter { read($0, state).hasPrefix("idle") }.count, rows.filter { read($0, wait) == "Lock" }.count)
    }

    func selectingRows(_ indices: [Int]) -> QueryResult {
        var result = self
        result.rows = indices.map { rows[$0] }
        result.nullColumns = indices.map { nullColumns.indices.contains($0) ? nullColumns[$0] : [] }
        result.snapshots = snapshots.count == rows.count ? indices.map { snapshots[$0] } : []
        return result
    }

    func rowTextValues(_ row: Int) throws -> String {
        var values: [String: String] = [:]
        for column in columns.indices where !isNull(row: row, column: column) {
            values[columns[column]] = rows[row][column]
        }
        return String(decoding: try JSONSerialization.data(withJSONObject: values), as: UTF8.self)
    }

    func json(row: Int? = nil) throws -> Data {
        let existing = Set(columns)
        var used = Set<String>()
        let names = columns.map { column in
            if used.insert(column).inserted { return column }
            var suffix = 2
            while existing.contains("\(column)_\(suffix)") || used.contains("\(column)_\(suffix)") { suffix += 1 }
            let name = "\(column)_\(suffix)"
            used.insert(name)
            return name
        }
        func object(_ index: Int) -> [String: Any] {
            Dictionary(uniqueKeysWithValues: names.enumerated().map { column, name in
                (name, isNull(row: index, column: column) ? NSNull() as Any : rows[index][column] as Any)
            })
        }
        let value: Any
        if let row { value = object(row) }
        else { value = rows.indices.map(object) }
        return try JSONSerialization.data(withJSONObject: value, options: [.prettyPrinted, .sortedKeys])
    }

    var csv: String {
        func line(_ values: [String]) -> String {
            values.map { "\"" + $0.replacingOccurrences(of: "\"", with: "\"\"") + "\"" }
                .joined(separator: ",")
        }
        return ([line(columns)] + rows.map(line)).joined(separator: "\r\n") + "\r\n"
    }

    func clipboardTable(rows indices: [Int]) -> String {
        let special = CharacterSet(charactersIn: "\t\r\n\"")
        func line(_ values: [String]) -> String {
            values.map { value in
                if value.rangeOfCharacter(from: special) != nil {
                    return "\"" + value.replacingOccurrences(of: "\"", with: "\"\"") + "\""
                }
                return value
            }.joined(separator: "\t")
        }
        return ([line(columns)] + indices.map { row in
            line(rows[row].indices.map { column in isNull(row: row, column: column) ? "NULL" : rows[row][column] })
        }).joined(separator: "\r\n")
    }
}

struct DatabaseOverview: Sendable {
    let database: String
    let size: String
    let version: String
    let tables: String
    let vectorColumns: Int
    let extensions: String
}

struct DatabaseHomeSnapshot: Sendable {
    let overview: DatabaseOverview?
    let largest: QueryResult?
    let idle: QueryResult?
    let extensions: QueryResult?
}

struct ResultGridOptions {
    struct Sort: Equatable {
        let column: Int
        let descending: Bool
    }

    var search = ""
    var filters: [Int: String] = [:]
    var sort: Sort?

    func projected(_ result: QueryResult) -> QueryResult {
        result.selectingRows(visibleRows(in: result))
    }

    func visibleRows(in result: QueryResult) -> [Int] {
        let find = search.trimmingCharacters(in: .whitespacesAndNewlines)
        let filtered = result.rows.indices.filter { index in
            let row = result.rows[index]
            let matches = find.isEmpty || row.indices.contains { column in
                !result.isNull(row: index, column: column) && row[column].localizedCaseInsensitiveContains(find)
            }
            return matches && filters.allSatisfy { column, filter in
                guard row.indices.contains(column) else { return true }
                let empty = result.isNull(row: index, column: column)
                if filter == "@NULL" { return empty }
                if empty { return false }
                if filter.hasPrefix("=") { return row[column].utf8.elementsEqual(filter.dropFirst().utf8) }
                return row[column].localizedCaseInsensitiveContains(filter)
            }
        }
        guard let sort, result.columns.indices.contains(sort.column) else { return filtered }
        let column = sort.column
        let keys = filtered.map { index in
            (row: index, key: SortKey(result.isNull(row: index, column: column) ? nil : result.rows[index][column]))
        }
        return keys.sorted { first, second in
            let comparison = first.key.compare(second.key)
            if comparison == .orderedSame { return first.row < second.row }
            return comparison == (sort.descending ? .orderedDescending : .orderedAscending)
        }.map(\.row)
    }

    private struct SortKey {
        let text: String?
        let number: Number?

        init(_ value: String?) {
            text = value
            number = value.flatMap(Number.parse)
        }

        func compare(_ other: SortKey) -> ComparisonResult {
            guard let text else { return other.text == nil ? .orderedSame : .orderedAscending }
            guard let right = other.text else { return .orderedDescending }
            switch (number, other.number) {
            case let (a?, b?): return a == b ? .orderedSame : (a < b ? .orderedAscending : .orderedDescending)
            case (_?, nil): return .orderedAscending
            case (nil, _?): return .orderedDescending
            case (nil, nil): return text.localizedCaseInsensitiveCompare(right)
            }
        }
    }

    private struct Number: Comparable {
        let sign: Int
        let power: Int64
        let digits: [UInt8]

        static func < (lhs: Number, rhs: Number) -> Bool {
            if lhs.sign != rhs.sign { return lhs.sign < rhs.sign }
            if lhs.power != rhs.power { return lhs.sign < 0 ? lhs.power > rhs.power : lhs.power < rhs.power }
            return lhs.sign < 0 ? rhs.digits.lexicographicallyPrecedes(lhs.digits) : lhs.digits.lexicographicallyPrecedes(rhs.digits)
        }

        static func parse(_ text: String) -> Number? {
            let bytes = text.utf8
            guard let first = bytes.first else { return nil }
            let sign = first == 45 ? -1 : 1
            let start = first == 45 || first == 43 ? bytes.index(after: bytes.startIndex) : bytes.startIndex
            var digits: [UInt8] = []
            var decimalPoint: Int?
            var exponent: Int32 = 0
            for index in bytes[start...].indices {
                let byte = bytes[index]
                if (48...57).contains(byte) { digits.append(byte) }
                else if byte == 46 && decimalPoint == nil { decimalPoint = digits.count }
                else if byte == 101 || byte == 69 {
                    guard let parsed = Int32(String(decoding: bytes[bytes.index(after: index)...], as: UTF8.self)) else { return nil }
                    exponent = parsed
                    break
                } else { return nil }
            }
            guard !digits.isEmpty else { return nil }
            guard let significant = digits.firstIndex(where: { $0 != 48 }),
                  let last = digits.lastIndex(where: { $0 != 48 }) else { return Number(sign: 0, power: 0, digits: []) }
            return Number(sign: sign, power: Int64(exponent) + Int64(decimalPoint ?? digits.count) - Int64(significant),
                          digits: Array(digits[significant...last]))
        }
    }
}

enum RelationSection: String, CaseIterable, Identifiable, Codable, Sendable {
    case rows = "Rows"
    case columns = "Columns"
    case indexes = "Indexes"
    case foreignKeys = "Foreign keys"
    case relationships = "Relationships"
    case overview = "Overview"

    var id: Self { self }
}

struct RelationBookmark: Codable, Equatable, Sendable {
    let schema: String
    let name: String
    let section: RelationSection

    func matches(_ relation: Relation) -> Bool {
        schema == relation.schema && name == relation.name
    }
}

struct DatabaseError: LocalizedError {
    let message: String
    var position: Int? = nil
    var statement: Int? = nil
    var errorDescription: String? { message }
}

struct ConnectionProbeFailure: LocalizedError, Sendable {
    enum Stage: Sendable { case ssh, reach, encryption, signIn, database }

    let stage: Stage
    let details: String

    var headline: String {
        switch stage {
        case .ssh: "Could not open the SSH tunnel"
        case .reach: "Could not reach PostgreSQL"
        case .encryption: "Could not establish encryption"
        case .signIn: "Could not sign in to PostgreSQL"
        case .database: "Could not open the database"
        }
    }

    var advice: String {
        switch stage {
        case .ssh: "Check the bastion address and SSH credentials. If its recorded host key changed, verify the new key before resetting it."
        case .reach: "Check the host, port, and network route. With SSH, the database endpoint must be reachable from the bastion."
        case .encryption: "Check the TLS mode, server hostname, and certificate files against your database provider’s settings."
        case .signIn: "Check the database user, password, and server access rules. Some users also require a client certificate."
        case .database: "Check the database name and the user’s permission to connect."
        }
    }

    var actionTitle: String {
        switch stage {
        case .ssh: "Review SSH settings"
        case .reach: "Edit host"
        case .encryption: "Review TLS settings"
        case .signIn: "Edit password"
        case .database: "Edit database name"
        }
    }

    var summary: String { "\(headline)\n\(advice)" }
    var technicalReport: String { details.isEmpty ? summary : "\(summary)\n\n\(details)" }

    var errorDescription: String? { "\(headline). \(advice)\n\(details)" }

    static func postgres(_ details: String, lastStatus: ConnStatusType? = nil,
                         needsPassword: Bool = false) -> Self {
        let text = details.lowercased()
        let stage: Stage
        if text.contains("database \"") && (text.contains("does not exist") || text.contains("permission denied for database")) {
            stage = .database
        } else if needsPassword || text.contains("authentication failed") || text.contains("pg_hba.conf") ||
                    text.contains("role \"") || text.contains("connection slots") || text.contains("too many clients") {
            stage = .signIn
        } else if lastStatus == CONNECTION_SSL_STARTUP || lastStatus == CONNECTION_GSS_STARTUP ||
                    text.contains("certificate") || text.contains("ssl") || text.contains("tls") || text.contains("gssapi") {
            stage = .encryption
        } else if lastStatus == CONNECTION_AUTH_OK || lastStatus == CONNECTION_CHECK_WRITABLE || lastStatus == CONNECTION_CHECK_STANDBY {
            stage = .database
        } else {
            stage = .reach
        }
        return Self(stage: stage, details: details.trimmingCharacters(in: .whitespacesAndNewlines))
    }
}

final class SQLCancellation: @unchecked Sendable {
    enum Kind { case sql, read, stagedChanges, extensionChange }
    let prefix = "/* dbc-cancel \(UUID().uuidString) */ "
    let kind: Kind
    private let lock = NSLock()
    private var requested = false
    private var sealed = false
    private var backend: String?

    init(kind: Kind = .sql) { self.kind = kind }

    func request() -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard !sealed, !requested else { return false }
        requested = true
        return true
    }

    func checkpoint(backend: String? = nil, sealing: Bool = false) throws {
        lock.lock()
        defer { lock.unlock() }
        if requested {
            switch kind {
            case .sql: throw DatabaseError(message: "SQL run cancelled. The transaction was not committed.")
            case .read: throw DatabaseError(message: "PostgreSQL read cancelled.")
            case .stagedChanges: throw DatabaseError(message: "Staged changes cancelled. The transaction was not committed.")
            case .extensionChange: throw DatabaseError(message: "Extension change cancelled. The transaction was not committed.")
            }
        }
        if let backend { self.backend = backend }
        if sealing { sealed = true }
    }

    func finish() {
        lock.lock()
        sealed = true
        backend = nil
        lock.unlock()
    }

    // Keep the running transaction pinned until the signal request returns.
    func dispatch(_ send: (String, String) throws -> Bool) throws -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard requested, !sealed, let backend else { return false }
        return try send(backend, prefix)
    }
}

struct RowChange: Identifiable, Sendable {
    enum Kind: String, Sendable { case insert = "Insert", update = "Update", delete = "Delete" }
    let id = UUID()
    let relation: Relation
    let kind: Kind
    var original = ""
    var values = "{}"
    var textValues: [RowFieldValue]?
    var rowSnapshot: [RowFieldValue]?
    var targetKey: [RowFieldValue] = []

    func targetsSameRow(as other: RowChange) -> Bool {
        guard kind != .insert, other.kind != .insert,
              relation.schema == other.relation.schema, relation.name == other.relation.name else { return false }
        if !targetKey.isEmpty && !other.targetKey.isEmpty { return targetKey == other.targetKey }
        return original == other.original
    }

    var reviewValues: String {
        guard let textValues else { return values }
        if textValues.isEmpty { return "Use column defaults" }
        return textValues.map { field in
            let next = field.text.map { String(reflecting: $0) } ?? "SQL NULL"
            if kind == .update, let prior = rowSnapshot?.first(where: { $0.name == field.name }) {
                let previous = prior.text.map { String(reflecting: $0) } ?? "SQL NULL"
                return "\(field.name) = \(previous) → \(next)"
            }
            return "\(field.name) = \(next)"
        }.joined(separator: "\n")
    }

    static func batchSummary(_ changes: [RowChange]) -> String {
        guard !changes.isEmpty else { return "No staged changes" }
        let kinds: [(Kind, String)] = [(.insert, "insert"), (.update, "update"), (.delete, "delete")]
        let total = "\(changes.count) staged change\(changes.count == 1 ? "" : "s")"
        let breakdown = kinds.compactMap { kind, label -> String? in
            let count = changes.filter { $0.kind == kind }.count
            return count > 0 ? "\(count) \(label)\(count == 1 ? "" : "s")" : nil
        }
        return ([total] + breakdown).joined(separator: " · ")
    }
}

struct RowFieldValue: Equatable, Sendable {
    let name: String
    let text: String?
}

struct RowEditorColumn: Sendable, Identifiable {
    let name: String
    let type: String
    let nullable: Bool
    let hasDefault: Bool
    var id: String { name }
}

struct ExtensionInfo: Identifiable, Equatable, Sendable {
    var name: String
    var installed: String
    var available: String
    var schema: String
    var description: String
    var requires: [String]
    var id: String { name }
}

enum ExtensionAction: String, CaseIterable, Sendable {
    case install = "Install", update = "Update", remove = "Remove"
}

struct ExtensionPlan: Equatable, Sendable {
    var target: ExtensionInfo
    var action: ExtensionAction
    var missing: [String]
    var sql: String
}

struct ExtensionFootprint: Sendable {
    var counts = QueryResult(columns: ["Object", "Count"])
    var columns = QueryResult(columns: ["Table", "Column", "Type"])
    var indexes = QueryResult(columns: ["Table", "Index", "Method", "Size", "Bytes", "Operator classes", "Parameters", "Status", "Scans"])
}

struct VectorColumnInfo: Identifiable, Hashable, Sendable {
    let schema: String
    let table: String
    let column: String
    let storage: String
    let dimensions: String
    let indexes: String
    let typeSchema: String
    var relationKind = "r"
    var hnswAvailable = true

    var id: [String] { [schema, table, column] }
    var label: String { "\(schema).\(table).\(column)" }
    var canExplore: Bool { storage != "sparsevec" }
    var canDraftIndex: Bool { indexes.isEmpty && hnswAvailable && ["r", "p", "m"].contains(relationKind) }
}

enum VectorMetric: String, CaseIterable, Identifiable, Codable, Sendable {
    case cosine = "Cosine distance", l2 = "L2 distance", innerProduct = "Negative inner product"
    var id: Self { self }

    var sqlOperator: String {
        switch self {
        case .cosine: return "<=>"
        case .l2: return "<->"
        case .innerProduct: return "<#>"
        }
    }
}

struct VectorScopeInfo: Identifiable, Sendable {
    let id: String
    let label: String
}

struct VectorLabelChoice: Identifiable, Sendable {
    let id: String
    let title: String
}

struct VectorInspection: Sendable {
    var scopes: [VectorScopeInfo]
    var coverage: QueryResult
    var rows: QueryResult
    let primaryKey: [String]
    let appliedScope: String
    let restoredFocus: String?
    let restoredPin: String?
    let notice: String
    let labels: [VectorLabelChoice]
    let appliedLabel: String
    var ranked = false
}

struct VectorColumnHealth: Sendable {
    struct Counts: Sendable {
        let rows: Int64
        let embedded: Int64
        var missing: Int64 { rows - embedded }
    }
    struct Space: Identifiable, Sendable {
        let scope: VectorScopeInfo
        let counts: Counts
        var id: String { scope.id }
    }
    let totals: Counts
    let spaces: [Space]
    let linked: (relation: String, counts: Counts)?
    let sampleCount: Int
    let zeroCount: Int
    let norms: ClosedRange<Double>?
    let dimensions: [Int: Int]
}

struct VectorSearchRun: Sendable {
    let rows: [[String]]
    let plan: String
    let indexes: [String]
    let milliseconds: Double
    let approximate: Bool
}

struct VectorSearchQuality: Sendable {
    let planned: VectorSearchRun
    let exact: VectorSearchRun
    let shared: Int
}

struct VectorRankChange: Identifiable, Sendable {
    let id: String
    let label: String
    var left: Int?
    var right: Int?
}

struct PostgresConnectionFields: Equatable, Sendable {
    var host = "localhost"
    var port = "5432"
    var database = "postgres"
    var user = ""
    var sslMode = ""
    var rootCertificate = ""
    var clientCertificate = ""
    var clientKey = ""

    static let sslModes = ["", "disable", "allow", "prefer", "require", "verify-ca", "verify-full"]
}

enum Database {
    private static let sqlPreviewLimit = 2_000
    private static func parseAddress(_ uri: String, allowKeywords: Bool = false) throws -> [(name: String, value: String)] {
        guard (allowKeywords || uri.hasPrefix("postgresql://") || uri.hasPrefix("postgres://")), !uri.utf8.contains(0) else {
            throw DatabaseError(message: "Enter a PostgreSQL connection URL.")
        }
        var error: UnsafeMutablePointer<CChar>?
        guard let options = PQconninfoParse(uri, &error) else {
            if let error { PQfreemem(error) }
            throw DatabaseError(message: "The PostgreSQL connection URL is invalid.")
        }
        defer { PQconninfoFree(options) }
        var parts: [(String, String)] = []
        var option = options
        while let keyword = option.pointee.keyword {
            if let value = option.pointee.val, value.pointee != 0 {
                parts.append((String(cString: keyword), String(cString: value)))
            }
            option = option.advanced(by: 1)
        }
        return parts
    }

    static func urlPassword(_ uri: String) throws -> String {
        try parseAddress(uri).first { $0.name == "password" }?.value ?? ""
    }

    static func profileEndpoint(_ uri: String) -> String {
        guard let parts = try? parseAddress(uri) else { return "Saved PostgreSQL connection" }

        func option(_ key: String) -> String { parts.first(where: { $0.name == key })?.value ?? "" }
        let host = option("host").isEmpty ? option("hostaddr") : option("host")
        let name = host.isEmpty ? "Local socket" : host
        let port = option("port")
        let user = option("user")
        let database = option("dbname")
        let address = name + (port.isEmpty ? "" : " : " + port)
        return (user.isEmpty ? "" : user + " @ ") + address + (database.isEmpty ? "" : " / " + database)
    }

    static func connectionFields(_ address: String) throws -> PostgresConnectionFields {
        let options = Dictionary(uniqueKeysWithValues: try parseAddress(address).map { ($0.name, $0.value) })
        return PostgresConnectionFields(host: options["host"] ?? "", port: options["port"] ?? "",
                                        database: options["dbname"] ?? "", user: options["user"] ?? "",
                                        sslMode: options["sslmode"] ?? "", rootCertificate: options["sslrootcert"] ?? "",
                                        clientCertificate: options["sslcert"] ?? "", clientKey: options["sslkey"] ?? "")
    }

    static func connectionAddress(_ form: PostgresConnectionFields, preserving original: String?) throws -> String {
        func clean(_ text: String) -> String { text.trimmingCharacters(in: .whitespacesAndNewlines) }
        let host = clean(form.host), port = clean(form.port), sslMode = clean(form.sslMode)
        guard port.split(separator: ",", omittingEmptySubsequences: false).allSatisfy({ part in
            part.isEmpty || (part.utf8.allSatisfy { (48...57).contains($0) } && Int(part).map { (1...65_535).contains($0) } == true)
        }) else { throw DatabaseError(message: "Enter a PostgreSQL port from 1 to 65535.") }
        guard PostgresConnectionFields.sslModes.contains(sslMode) else {
            throw DatabaseError(message: "Choose a PostgreSQL TLS mode.")
        }
        var values = try original.map { try Dictionary(uniqueKeysWithValues: parseAddress($0).map { ($0.name, $0.value) }) } ?? [:]
        if host != values["host", default: ""] { values.removeValue(forKey: "hostaddr") }
        let hasCertificates = !form.rootCertificate.isEmpty || !form.clientCertificate.isEmpty || !form.clientKey.isEmpty
        let tls = sslMode.isEmpty && (original == nil || hasCertificates)
            ? defaultTLS(host, hasCertificates: hasCertificates) : sslMode
        if form.rootCertificate == "system" && tls != "verify-full" {
            throw DatabaseError(message: "System CA roots require verify-full TLS.")
        }
        let updated = ["host": host, "port": port, "dbname": form.database, "user": form.user, "sslmode": tls,
                       "sslrootcert": form.rootCertificate, "sslcert": form.clientCertificate, "sslkey": form.clientKey]
        for (key, value) in updated { values[key] = value.isEmpty ? nil : value }
        return try savedAddress(encodedAddress(values))
    }

    private static func defaultTLS(_ host: String, hasCertificates: Bool) -> String {
        let loopback = ["", "localhost", "127.0.0.1", "::1", "[::1]"].contains(host.lowercased())
        return !hasCertificates && (loopback || host.hasPrefix("/")) ? "disable" : "verify-full"
    }

    private static func encodedAddress(_ values: [String: String]) throws -> String {
        let unreserved = CharacterSet(charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~")
        let parts = try values.keys.sorted().map { key -> String in
            guard let value = values[key], !value.utf8.contains(0),
                  let encoded = value.addingPercentEncoding(withAllowedCharacters: unreserved) else {
                throw DatabaseError(message: "The connection fields contain invalid text.")
            }
            return "\(key)=\(encoded)"
        }
        return "postgresql:///?" + parts.joined(separator: "&")
    }

    static func importConnection(_ source: String) throws -> (address: String, password: String) {
        let text = source.trimmingCharacters(in: .whitespacesAndNewlines)
        let scheme = text.lowercased()
        let uri = scheme.hasPrefix("postgresql://") || scheme.hasPrefix("postgres://")
        var normalized = text
        if uri, let colon = text.firstIndex(of: ":") { normalized = text[..<colon].lowercased() + String(text[colon...]) }
        guard !text.isEmpty, !text.utf8.contains(0) else {
            throw DatabaseError(message: "Paste a PostgreSQL connection string.")
        }
        var values: [String: String]
        if !uri && text.contains(";"), let npgsql = npgsqlOptions(text) {
            values = npgsql
        } else if (uri || !hasUnquotedSemicolon(text)),
                  let native = try? parseAddress(normalized, allowKeywords: !uri) {
            values = Dictionary(uniqueKeysWithValues: native.map { ($0.name, $0.value) })
        } else if !uri, let npgsql = npgsqlOptions(text) {
            values = npgsql
        } else {
            throw DatabaseError(message: "The PostgreSQL connection string is invalid.")
        }
        guard uri || ["host", "hostaddr", "dbname"].contains(where: { values[$0]?.isEmpty == false }) else {
            throw DatabaseError(message: "The connection string needs a host or database name.")
        }
        let password = values.removeValue(forKey: "password") ?? ""
        if values["sslmode", default: ""].isEmpty {
            let hasCertificates = ["sslrootcert", "sslcert", "sslkey"].contains { values[$0]?.isEmpty == false }
            values["sslmode"] = defaultTLS(values["host"] ?? values["hostaddr"] ?? "", hasCertificates: hasCertificates)
        }
        let base = try savedAddress(encodedAddress(values))
        return (try connectionAddress(connectionFields(base), preserving: base), password)
    }

    private static func hasUnquotedSemicolon(_ text: String) -> Bool {
        var quote: Character?
        var escaped = false
        for character in text {
            if escaped { escaped = false; continue }
            if character == "\\" { escaped = true; continue }
            if let active = quote {
                if character == active { quote = nil }
            } else if character == "'" || character == "\"" {
                quote = character
            } else if character == ";" {
                return true
            }
        }
        return false
    }

    private static func npgsqlOptions(_ text: String) -> [String: String]? {
        let aliases = ["host": "host", "server": "host", "port": "port", "database": "dbname",
                       "username": "user", "userid": "user", "user": "user", "password": "password",
                       "sslmode": "sslmode", "rootcertificate": "sslrootcert",
                       "sslcertificate": "sslcert", "sslkey": "sslkey"]
        var cursor = text.startIndex
        var values: [String: String] = [:]
        func advance() { text.formIndex(after: &cursor) }
        func skipSpace() {
            while cursor < text.endIndex && text[cursor].isWhitespace { advance() }
        }
        while cursor < text.endIndex {
            skipSpace()
            if cursor == text.endIndex { break }
            if text[cursor] == ";" { advance(); continue }
            let start = cursor
            while cursor < text.endIndex && text[cursor] != "=" && text[cursor] != ";" { advance() }
            guard cursor < text.endIndex, text[cursor] == "=", cursor > start else { return nil }
            let key = text[start..<cursor].lowercased().filter { !$0.isWhitespace }
            advance()
            skipSpace()
            var value = ""
            if cursor < text.endIndex && (text[cursor] == "'" || text[cursor] == "\"") {
                let quote = text[cursor]
                advance()
                var closed = false
                while cursor < text.endIndex {
                    let character = text[cursor]
                    advance()
                    if character == quote {
                        if cursor == text.endIndex || text[cursor] != quote { closed = true; break }
                        advance()
                    }
                    value.append(character)
                }
                guard closed else { return nil }
                skipSpace()
                guard cursor == text.endIndex || text[cursor] == ";" else { return nil }
            } else {
                let start = cursor
                while cursor < text.endIndex && text[cursor] != ";" { advance() }
                value = text[start..<cursor].trimmingCharacters(in: .whitespacesAndNewlines)
                if aliases[key] != nil && aliases[key] != "password" && value.contains("=") { return nil }
            }
            if let name = aliases[key] {
                if name == "sslmode" {
                    switch value.lowercased() {
                    case "verifyca": value = "verify-ca"
                    case "verifyfull": value = "verify-full"
                    default: value = value.lowercased()
                    }
                }
                values[name] = value
            }
        }
        return values.isEmpty ? nil : values
    }

    static func tunnelTarget(_ uri: String) throws -> (hostname: String, destination: String, port: Int) {
        let parts = try parseAddress(uri)
        func option(_ name: String) -> String { parts.first { $0.name == name }?.value ?? "" }
        let host = option("host"), address = option("hostaddr"), port = option("port")
        let hostname = host.isEmpty ? address : host
        guard SshTunnel.addressToken(hostname), address.isEmpty || SshTunnel.addressToken(address),
              port.utf8.allSatisfy({ (48...57).contains($0) }),
              let number = Int(port.isEmpty ? "5432" : port), (1...65535).contains(number) else {
            throw DatabaseError(message: "Enter a PostgreSQL URL with one TCP host and port for SSH forwarding.")
        }
        return (hostname, address.isEmpty ? hostname : address, number)
    }

    static func tunneledAddress(_ uri: String, port: Int) throws -> String {
        let target = try tunnelTarget(uri)
        let parts = try parseAddress(uri).filter { !["host", "hostaddr", "port"].contains($0.name) }
        let parameters = [("host", target.hostname), ("hostaddr", "127.0.0.1"), ("port", String(port))] + parts
        let unreserved = CharacterSet(charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~")
        let encoded = try parameters.map { key, value -> String in
            guard let component = value.addingPercentEncoding(withAllowedCharacters: unreserved) else {
                throw DatabaseError(message: "Could not prepare the PostgreSQL address for SSH forwarding.")
            }
            return "\(key)=\(component)"
        }
        return "postgresql:///?" + encoded.joined(separator: "&")
    }

    static func savedAddress(_ uri: String) throws -> String {
        let allowed: Set<String> = ["host", "hostaddr", "port", "dbname", "user", "sslmode",
                                    "sslrootcert", "sslcert", "sslkey", "sslcrl", "sslcrldir",
                                    "sslnegotiation", "sslcertmode", "sslcompression",
                                    "ssl_min_protocol_version", "ssl_max_protocol_version",
                                    "gssencmode", "gsslib", "gssdelegation", "krbsrvname",
                                    "channel_binding", "target_session_attrs", "load_balance_hosts", "require_auth"]
        let ignored: Set<String> = ["password", "passfile", "sslpassword", "connect_timeout",
                                    "client_encoding", "application_name", "fallback_application_name"]
        let unreserved = CharacterSet(charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~")
        let parts = try parseAddress(uri).compactMap { key, value -> String? in
            if ignored.contains(key) { return nil }
            guard allowed.contains(key), let encoded = value.addingPercentEncoding(withAllowedCharacters: unreserved) else {
                throw DatabaseError(message: "Saved profiles do not support the \(key) URL option.")
            }
            return "\(key)=\(encoded)"
        }
        return "postgresql:///?" + parts.joined(separator: "&")
    }

    static func read(_ uri: String, sql: String, limit: Int = 200, password: String = "",
                     cancellation: SQLCancellation? = nil) throws -> QueryResult {
        try withReadOperation(uri, password: password, cancellation: cancellation) { connection in
            try query(connection, sql, limit: limit, cancellation: cancellation)
        }
    }

    static func probeConnection(_ address: String, password: String) throws -> String {
        try Task.checkCancellation()
        return try withConnection(address, password: password, probing: true) { connection in
            let user = PQuser(connection).map { String(cString: $0) } ?? "unknown"
            let version = PQparameterStatus(connection, "server_version").map { String(cString: $0) } ?? "version unavailable"
            return "Connected as \(user) · PostgreSQL \(version) · TLS \(PQsslInUse(connection) == 1 ? "on" : "off")"
        }
    }

    static func visibleRelation(_ bookmark: RelationBookmark, uri: String, password: String = "") throws -> Relation? {
        try withConnection(uri, password: password) { connection in
            try visibleRelation(connection, schema: bookmark.schema, name: bookmark.name).rows.first.map(catalogueRelation)
        }
    }

    static func catalogueRelation(_ row: [String]) -> Relation {
        Relation(schema: row[0], name: row[1], kind: row[2], keyed: row[3] == "true", objectID: row[4])
    }

    static func workspaceCatalogue(_ uri: String, password: String, keeping targets: [Relation] = [], limit: Int = 2_000,
                                   cancellation: SQLCancellation? = nil)
        throws -> (catalogue: QueryResult, installed: [String]) {
        try withReadOperation(uri, password: password, cancellation: cancellation) { connection in
            try command(connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ")
            var response = try query(connection, catalogue + " LIMIT $1", limit: limit,
                                     parameters: [String(limit + 1)], drain: true, cancellation: cancellation)
            if response.truncated {
                for target in targets where !response.rows.contains(where: { $0[0] == target.schema && $0[1] == target.name }) {
                    let visible = try visibleRelation(connection, schema: target.schema, name: target.name, cancellation: cancellation)
                    response.rows.append(contentsOf: visible.rows)
                    response.nullColumns.append(contentsOf: visible.nullColumns)
                }
            }
            let installed = (try? installedExtensionNames(connection, cancellation: cancellation)) ?? []
            return (response, installed)
        }
    }

    private static func visibleRelation(_ connection: OpaquePointer, schema: String, name: String,
                                        cancellation: SQLCancellation? = nil) throws -> QueryResult {
        try query(connection, """
            SELECT * FROM (\(catalogue)) AS visible
            WHERE nspname = $1 AND relname = $2
            """, limit: 1, parameters: [schema, name], cancellation: cancellation)
    }

    static func completions(_ uri: String, password: String, prefix: String, qualifier: String? = nil) throws -> [SQLLanguage.Suggestion] {
        try withConnection(uri, password: password) { connection in
            let result = try query(connection, completionSQL, limit: 30, parameters: [prefix, qualifier ?? ""])
            return result.rows.map { SQLLanguage.Suggestion(label: $0[0], insertion: $0[1], kind: $0[2]) }
        }
    }

    static func readBatch(_ uri: String, statements: [String], password: String,
                          cancellation: SQLCancellation? = nil, stopAtPreview: Bool = false) throws -> [QueryResult] {
        try statementBatch(uri, statements: statements, password: password, write: false, cancellation: cancellation,
                           stopAtPreview: stopAtPreview && statements.count == 1)
    }

    static func writeBatch(_ uri: String, statements: [String], password: String,
                           cancellation: SQLCancellation? = nil) throws -> [QueryResult] {
        try statementBatch(uri, statements: statements, password: password, write: true, cancellation: cancellation)
    }

    static func cancel(_ run: SQLCancellation, uri: String, password: String) throws -> Bool {
        try run.dispatch { pid, prefix in
            try withConnection(uri, password: password) { connection in
                try command(connection, "SET LOCAL statement_timeout = '2s'")
                for _ in 0..<8 {
                    let response = try query(connection, """
                        SELECT pg_catalog.pg_cancel_backend(pid)
                        FROM pg_catalog.pg_stat_activity
                        WHERE pid = $1::integer AND datname = pg_catalog.current_database()
                          AND state = 'active' AND pg_catalog.starts_with(query, $2)
                        """, limit: 1, parameters: [pid, prefix])
                    if let sent = response.rows.first?.first { return sent == "t" }
                    Thread.sleep(forTimeInterval: 0.04)
                    _ = try query(connection, "SELECT pg_catalog.pg_stat_clear_snapshot()")
                }
                return false
            }
        }
    }

    private static func statementBatch(_ uri: String, statements: [String], password: String,
                                       write: Bool, cancellation: SQLCancellation?, stopAtPreview: Bool = false) throws -> [QueryResult] {
        guard !statements.isEmpty, !statements.contains(where: SQLLanguage.closesTransaction) else {
            throw DatabaseError(message: "Run SQL within the transaction managed by DB Cowboy.")
        }
        defer { cancellation?.finish() }
        try cancellation?.checkpoint()
        return try withConnection(uri, password: password, write: write, restrictedSearchPath: false) { connection in
            // Seal before returning the connection to a transaction pool.
            defer { cancellation?.finish() }
            if let cancellation {
                let pid = try query(connection, "SELECT pg_catalog.pg_backend_pid()").rows[0][0]
                try cancellation.checkpoint(backend: pid)
            }
            var results: [QueryResult] = []
            for (index, statement) in statements.enumerated() {
                try command(connection, "SET LOCAL statement_timeout = '30s'")
                try command(connection, "SET LOCAL standard_conforming_strings = on")
                try cancellation?.checkpoint()
                let result: QueryResult
                do {
                    result = try query(connection, (cancellation?.prefix ?? "") + statement,
                                       limit: sqlPreviewLimit, drain: !stopAtPreview)
                } catch var error as DatabaseError {
                    try cancellation?.checkpoint()
                    if let position = error.position {
                        error.position = position - (cancellation?.prefix.utf8.count ?? 0)
                        error.statement = index
                    }
                    throw error
                } catch {
                    try cancellation?.checkpoint()
                    throw error
                }
                try cancellation?.checkpoint()
                if stopAtPreview && result.truncated { return [result] }
                guard PQtransactionStatus(connection) == PQTRANS_INTRANS,
                      try query(connection, "SHOW transaction_read_only").rows == [[write ? "off" : "on"]] else {
                    throw DatabaseError(message: "A statement changed the transaction mode. Remaining statements were not run.")
                }
                results.append(result)
            }
            try cancellation?.checkpoint(sealing: true)
            if write {
                try commitChanges(connection)
                for index in results.indices { results[index].committed = true }
            }
            return results
        }
    }

    private static func withReadOperation<T>(_ uri: String, password: String, cancellation: SQLCancellation?,
                                             body: (OpaquePointer) throws -> T) throws -> T {
        guard let cancellation else { return try withConnection(uri, password: password, body: body) }
        try cancellation.checkpoint()
        return try withConnection(uri, password: password) { connection in
            try cancellableOperation(connection, cancellation: cancellation) { try body(connection) }
        }
    }

    private static func cancellableOperation<T>(_ connection: OpaquePointer, cancellation: SQLCancellation,
                                                 body: () throws -> T) throws -> T {
        defer { cancellation.finish() }
        try cancellation.checkpoint(backend: String(PQbackendPID(connection)))
        let value: T
        do {
            value = try body()
        } catch {
            try cancellation.checkpoint(sealing: true)
            throw error
        }
        try cancellation.checkpoint(sealing: true)
        return value
    }

    private static func withConnection<T>(_ uri: String, password: String, write: Bool = false,
                                          restrictedSearchPath: Bool = true,
                                          probing: Bool = false, body: (OpaquePointer) throws -> T) throws -> T {
        guard uri.hasPrefix("postgresql://") || uri.hasPrefix("postgres://"),
              !uri.utf8.contains(0), !password.utf8.contains(0) else {
            throw DatabaseError(message: "Enter a valid PostgreSQL URL and SQL statement.")
        }

        var keys = ["dbname", "connect_timeout", "client_encoding", "application_name"]
        var values = [uri, "8", "UTF8", "DB Cowboy"]
        if !password.isEmpty {
            keys.append("password")
            values.append(password)
        }
        if let roots = try fallbackRootCertificate(uri) {
            keys.append("sslrootcert")
            values.append(roots)
        }
        let keyStorage = keys.map { strdup($0) }
        let valueStorage = values.map { strdup($0) }
        defer {
            keyStorage.forEach { free($0) }
            valueStorage.forEach { free($0) }
        }
        let keywords: [UnsafePointer<CChar>?] = keyStorage.map { $0.map { UnsafePointer($0) } } + [nil]
        let parameters: [UnsafePointer<CChar>?] = valueStorage.map { $0.map { UnsafePointer($0) } } + [nil]
        let opened = probing ? PQconnectStartParams(keywords, parameters, 1) : PQconnectdbParams(keywords, parameters, 1)
        guard let connection = opened else {
            throw DatabaseError(message: "Unable to allocate a connection.")
        }
        defer { PQfinish(connection) }
        func failure() -> DatabaseError { DatabaseError(message: String(cString: PQerrorMessage(connection))) }
        if probing {
            var lastStatus = PQstatus(connection)
            func probeError(_ message: String) -> ConnectionProbeFailure {
                .postgres(message, lastStatus: lastStatus, needsPassword: PQconnectionNeedsPassword(connection) == 1)
            }
            guard lastStatus != CONNECTION_BAD else { throw probeError(failure().message) }
            let deadline = ContinuousClock.now.advanced(by: .seconds(8))
            var state = PGRES_POLLING_WRITING
            while state != PGRES_POLLING_OK {
                try Task.checkCancellation()
                guard state != PGRES_POLLING_FAILED else { throw probeError(failure().message) }
                guard ContinuousClock.now < deadline else {
                    throw probeError("PostgreSQL did not finish connecting within eight seconds.")
                }
                let fd = PQsocket(connection)
                guard fd >= 0 else { throw probeError(failure().message) }
                var socket = pollfd(fd: fd, events: Int16(state == PGRES_POLLING_READING ? POLLIN : POLLOUT), revents: 0)
                let ready = poll(&socket, 1, 100)
                if ready < 0 && errno != EINTR {
                    throw DatabaseError(message: "Could not wait for the PostgreSQL socket.")
                }
                if ready > 0 {
                    state = PQconnectPoll(connection)
                    if state != PGRES_POLLING_FAILED { lastStatus = PQstatus(connection) }
                }
            }
            try Task.checkCancellation()
            return try body(connection)
        }
        guard PQstatus(connection) == CONNECTION_OK else {
            throw ConnectionProbeFailure.postgres(failure().message,
                                                  needsPassword: PQconnectionNeedsPassword(connection) == 1)
        }

        for statement in [write ? "BEGIN READ WRITE" : "BEGIN READ ONLY",
                          "SET LOCAL statement_timeout = '30s'", "SET LOCAL lock_timeout = '5s'",
                          "SET LOCAL standard_conforming_strings = on"] {
            try command(connection, statement)
        }
        if write && restrictedSearchPath { try command(connection, "SET LOCAL search_path = pg_catalog") }
        return try body(connection)
    }

    private static func fallbackRootCertificate(_ uri: String) throws -> String? {
        let options = try parseAddress(uri)
        let environment = ProcessInfo.processInfo.environment
        guard options.contains(where: { $0.name == "sslmode" && $0.value == "verify-full" }),
              !options.contains(where: { ($0.name == "sslrootcert" || $0.name == "service") && !$0.value.isEmpty }),
              environment["PGSSLROOTCERT"]?.isEmpty != false,
              environment["PGSERVICE"]?.isEmpty != false else { return nil }
        let files = FileManager.default
        let home = environment["HOME"].flatMap { $0.isEmpty ? nil : URL(fileURLWithPath: $0, isDirectory: true) }
            ?? files.homeDirectoryForCurrentUser
        let userRoot = home.appendingPathComponent(".postgresql/root.crt")
        guard !files.fileExists(atPath: userRoot.path) else { return nil }
        #if os(macOS)
        return "/etc/ssl/cert.pem"
        #else
        return "/etc/ssl/certs/ca-certificates.crt"
        #endif
    }

    private static func command(_ connection: OpaquePointer, _ sql: String) throws {
        guard let response = PQexec(connection, sql) else {
            throw DatabaseError(message: String(cString: PQerrorMessage(connection)))
        }
        defer { PQclear(response) }
        guard PQresultStatus(response) == PGRES_COMMAND_OK else {
            throw DatabaseError(message: String(cString: PQresultErrorMessage(response)))
        }
    }

    private static func query(_ connection: OpaquePointer, _ sql: String, limit: Int = 200,
                              parameters: [String] = [], drain: Bool = false, cancellation: SQLCancellation? = nil) throws -> QueryResult {
        try cancellation?.checkpoint()
        let statement = cancellation.map { $0.prefix + sql } ?? sql
        guard !sql.utf8.contains(0), parameters.allSatisfy({ !$0.utf8.contains(0) }) else {
            throw DatabaseError(message: "Invalid SQL text or parameter.")
        }
        let storage = parameters.map { strdup($0) }
        defer { storage.forEach { free($0) } }
        let values: [UnsafePointer<CChar>?] = storage.map { $0.map { UnsafePointer($0) } }
        guard PQsendQueryParams(connection, statement, Int32(values.count), nil, values, nil, nil, 0) == 1,
              PQsetSingleRowMode(connection) == 1 else {
            throw DatabaseError(message: String(cString: PQerrorMessage(connection)))
        }
        var result = QueryResult()
        result.connectionLabel = String(cString: PQdb(connection)) + " @ " + String(cString: PQhost(connection))
        while let response = PQgetResult(connection) {
            defer { PQclear(response) }
            switch PQresultStatus(response) {
            case PGRES_COMMAND_OK:
                result.affected = Int(String(cString: PQcmdTuples(response))) ?? 0
                continue
            case PGRES_SINGLE_TUPLE, PGRES_TUPLES_OK:
                if PQresultStatus(response) == PGRES_TUPLES_OK,
                   let verb = String(cString: PQcmdStatus(response)).split(separator: " ").first,
                   ["INSERT", "UPDATE", "DELETE", "MERGE"].contains(verb) {
                    result.affected = Int(String(cString: PQcmdTuples(response))) ?? 0
                }
                let columns = 0..<PQnfields(response)
                if result.columns.isEmpty {
                    result.columns = columns.map { String(cString: PQfname(response, $0)) }
                }
                guard PQntuples(response) > 0 else { continue }
                if result.rows.count == limit {
                    result.truncated = true
                    if drain { continue }
                    return result
                }
                var nulls: Set<Int> = []
                result.rows.append(columns.map { column in
                    if PQgetisnull(response, 0, column) == 1 {
                        nulls.insert(Int(column))
                        return "NULL"
                    }
                    return String(cString: PQgetvalue(response, 0, column))
                })
                result.nullColumns.append(nulls)
            case PGRES_EMPTY_QUERY:
                continue
            case PGRES_COPY_IN, PGRES_COPY_OUT, PGRES_COPY_BOTH:
                // Leave COPY mode and collect what is left so the connection can take the next command.
                PQputCopyEnd(connection, "COPY is not supported in DB Cowboy")
                while let rest = PQgetResult(connection) { PQclear(rest) }
                throw DatabaseError(message: "COPY to or from the client is not supported here. Use SELECT, or run COPY from psql.")
            default:
                // libpq's PG_DIAG_STATEMENT_POSITION is the field code 'P'.
                let position = PQresultErrorField(response, 0x50).flatMap { Int(String(cString: $0)) }
                let error = DatabaseError(message: String(cString: PQresultErrorMessage(response)), position: position)
                // The statement has ended; collect trailing results so the next command is not refused as
                // "another command is already in progress".
                while let rest = PQgetResult(connection) { PQclear(rest) }
                throw error
            }
        }
        return result
    }

    private static func quote(_ value: String) -> String {
        "\"" + value.replacingOccurrences(of: "\"", with: "\"\"") + "\""
    }

    static func vectorTableDraft(extensionSchema: String) -> String {
        """
        -- Match the dimension to the embeddings you will store.
        CREATE TABLE documents (
            id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
            content text NOT NULL,
            embedding \(quote(extensionSchema))."vector"(384)
        );
        """
    }

    static func vectorIndexDraft(_ column: VectorColumnInfo, metric: VectorMetric) -> String {
        let expressionGuide = """
        -- Use a fixed-dimension expression and a predicate for that embedding space.
        -- Choose an operator class that matches the distance used by your query.
        -- CREATE INDEX ON schema_name.table_name USING hnsw
        --     ((embedding::extension_schema.vector(dimensions)) extension_schema.vector_cosine_ops)
        --     WHERE embedding_space = 'replace_me';
        """
        let limit = column.storage == "halfvec" ? 4000 : 2000
        guard let dimensions = Int(column.dimensions), dimensions > 0 else {
            return "-- The column does not declare a fixed dimension.\n" + expressionGuide
        }
        guard !column.canExplore || dimensions <= limit else {
            return "-- \(dimensions) dimensions exceed this HNSW type's limit of \(limit). Choose an indexable cast or reduced-dimension expression.\n" + expressionGuide
        }
        let distance: String
        switch metric {
        case .cosine: distance = "_cosine_ops"
        case .l2: distance = "_l2_ops"
        case .innerProduct: distance = "_ip_ops"
        }
        let sparseNote = column.canExplore ? "" : "-- HNSW supports up to 1,000 nonzero elements per sparse vector.\n"
        return """
        -- HNSW index draft. Building this index can block writes until the transaction ends.
        -- Use an external session for CREATE INDEX CONCURRENTLY.
        \(sparseNote)CREATE INDEX ON \(quote(column.schema)).\(quote(column.table)) USING hnsw
            (\(quote(column.column)) \(quote(column.typeSchema)).\(quote(column.storage + distance)))
            WITH (m = 16, ef_construction = 64);
        """
    }

    private static func unpackBrowse(_ result: QueryResult) -> QueryResult {
        var unpacked = result
        unpacked.columns.removeLast()
        for index in unpacked.rows.indices {
            unpacked.snapshots.append(unpacked.rows[index].removeLast())
            unpacked.nullColumns[index].remove(unpacked.columns.count)
        }
        return unpacked
    }

    static func browse(_ relation: Relation, page: Int = 0, uri: String, password: String = "",
                       cancellation: SQLCancellation? = nil) throws -> QueryResult {
        let pageSize = 250
        let table = quote(relation.schema) + "." + quote(relation.name)
        return try withReadOperation(uri, password: password, cancellation: cancellation) { connection in
            try command(connection, "SET LOCAL search_path = pg_catalog")
            let readable = try readableProjection(connection, table: table, cancellation: cancellation)
            var order = ""
            var primaryKey: [String] = []
            if relation.keyed && relation.editable {
                let key = try query(connection, """
                    SELECT a.attname
                    FROM pg_catalog.pg_index i
                    CROSS JOIN LATERAL pg_catalog.unnest(i.indkey) WITH ORDINALITY AS part(number, position)
                    JOIN pg_catalog.pg_attribute a ON a.attrelid = i.indrelid AND a.attnum = part.number
                    WHERE i.indrelid = pg_catalog.to_regclass($1) AND i.indisprimary
                      AND part.position <= i.indnkeyatts ORDER BY part.position
                    """, parameters: [table], cancellation: cancellation)
                primaryKey = key.rows.map { $0[0] }
                if let readable, !primaryKey.allSatisfy(readable.contains) { primaryKey = [] }
                if !primaryKey.isEmpty { order = " ORDER BY " + primaryKey.map { "t." + quote($0) }.joined(separator: ", ") }
            }
            // A truncated row preview leaves the connection busy, so read grants first.
            var editAccess: RowEditAccess? = nil
            if relation.editable && readable == nil {
                let grants = try query(connection, rowEditAccessSQL, limit: 1, parameters: [table], cancellation: cancellation).rows[0]
                editAccess = RowEditAccess(insert: grants[0] == "true", update: grants[1] == "true", delete: grants[2] == "true")
            }
            let projection = readable?.map { "t." + quote($0) }.joined(separator: ", ") ??
                (editAccess != nil ? "t.*, pg_catalog.to_jsonb(t)::text" : "t.*")
            var response = try query(connection, "SELECT \(projection) FROM \(table) AS t\(order) LIMIT $1 OFFSET $2",
                                     limit: pageSize, parameters: [String(pageSize + 1), String(page * pageSize)], cancellation: cancellation)
            response.primaryKey = primaryKey
            response.partialProjection = readable != nil
            response.rowEditAccess = readable == nil ? editAccess : RowEditAccess(insert: false, update: false, delete: false)
            return editAccess != nil ? unpackBrowse(response) : response
        }
    }

    private static func readableProjection(_ connection: OpaquePointer, table: String,
                                           cancellation: SQLCancellation? = nil) throws -> [String]? {
        let result = try query(connection, """
            SELECT pg_catalog.has_table_privilege(c.oid, 'SELECT')::text, a.attname
            FROM pg_catalog.pg_class c
            LEFT JOIN pg_catalog.pg_attribute a ON a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped
                AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
            WHERE c.oid = $1::pg_catalog.regclass
            ORDER BY a.attnum
            """, limit: 1600, parameters: [table], drain: true, cancellation: cancellation)
        if result.rows.first?.first == "true" { return nil }
        let names = result.rows.map { $0[1] }.filter { !$0.isEmpty }
        guard !names.isEmpty else {
            throw DatabaseError(message: "The current role cannot read any columns in this relation.")
        }
        return names
    }

    static func apply(_ changes: [RowChange], uri: String, password: String, cancellation: SQLCancellation? = nil,
                      beforeCommit: (@Sendable () -> Void)? = nil) throws {
        try cancellation?.checkpoint()
        try withConnection(uri, password: password, write: true) { connection in
            func applyRows() throws {
                for change in changes { try apply(change, connection: connection, cancellation: cancellation) }
            }
            if let cancellation { try cancellableOperation(connection, cancellation: cancellation, body: applyRows) }
            else { try applyRows() }
            beforeCommit?()
            try commitChanges(connection)
        }
    }

    private static func commitChanges(_ connection: OpaquePointer) throws {
        do { try command(connection, "COMMIT") }
        catch {
            if PQstatus(connection) != CONNECTION_OK {
                throw DatabaseError(message: "Commit outcome unknown. Refresh the affected tables before retrying.")
            }
            throw error
        }
    }

    private static let rowEditAccessSQL = """
            WITH target AS (SELECT $1::pg_catalog.regclass AS oid),
                 access AS (
                    SELECT oid, NOT pg_catalog.pg_is_in_recovery() AND (
                        pg_catalog.has_table_privilege(oid, 'INSERT, UPDATE, DELETE, TRUNCATE')
                        OR CASE WHEN pg_catalog.current_setting('server_version_num')::integer >= 170000
                            THEN pg_catalog.has_table_privilege(oid, 'MAINTAIN') ELSE false END
                    ) AS can_lock
                    FROM target
                 ),
                 writable AS (
                    SELECT a.attnum, coalesce(a.attnum = ANY(i.indkey[0:i.indnkeyatts-1]), false) AS key
                    FROM access
                    JOIN pg_catalog.pg_attribute a ON a.attrelid = access.oid
                    LEFT JOIN pg_catalog.pg_index i ON i.indrelid = access.oid AND i.indisprimary
                    WHERE a.attnum > 0 AND NOT a.attisdropped AND a.attgenerated = '' AND a.attidentity <> 'a'
                 )
            SELECT (can_lock AND (pg_catalog.has_table_privilege(oid, 'INSERT') OR EXISTS (
                        SELECT FROM writable WHERE pg_catalog.has_column_privilege(oid, attnum, 'INSERT'))))::text,
                   (can_lock AND EXISTS (SELECT FROM writable
                        WHERE NOT key AND pg_catalog.has_column_privilege(oid, attnum, 'UPDATE')))::text,
                   (can_lock AND pg_catalog.has_table_privilege(oid, 'DELETE'))::text
            FROM access
            """

    private static let rowColumns = """
            SELECT a.attname, (a.attgenerated = '' AND a.attidentity <> 'a')::text,
                   coalesce(a.attnum = ANY(i.indkey[0:i.indnkeyatts-1]), false)::text,
                   pg_catalog.format_type(a.atttypid, NULL),
                   pg_catalog.format_type(a.atttypid, a.atttypmod),
                   (NOT a.attnotnull)::text, (a.atthasdef OR a.attidentity <> '')::text,
                   pg_catalog.has_column_privilege(c.oid, a.attnum, 'INSERT')::text,
                   pg_catalog.has_column_privilege(c.oid, a.attnum, 'UPDATE')::text
            FROM pg_catalog.pg_class c
            JOIN pg_catalog.pg_attribute a ON a.attrelid = c.oid
            LEFT JOIN pg_catalog.pg_index i ON i.indrelid = c.oid AND i.indisprimary
            WHERE c.oid = $1::pg_catalog.regclass AND c.relkind IN ('r','p')
              AND a.attnum > 0 AND NOT a.attisdropped
            ORDER BY a.attnum
            """

    static func editableColumns(_ relation: Relation, insert: Bool, uri: String, password: String) throws -> [RowEditorColumn] {
        try withConnection(uri, password: password) { connection in
            let table = quote(relation.schema) + "." + quote(relation.name)
            let metadata = try query(connection, rowColumns, limit: 1600, parameters: [table])
            guard !metadata.rows.isEmpty else { throw DatabaseError(message: "The table has no visible columns.") }
            return metadata.rows.filter { $0[1] == "true" && (insert || $0[2] == "false") &&
                $0[insert ? 7 : 8] == "true" }.map {
                RowEditorColumn(name: $0[0], type: $0[4], nullable: $0[5] == "true", hasDefault: $0[6] == "true")
            }
        }
    }

    private static func apply(_ change: RowChange, connection: OpaquePointer, cancellation: SQLCancellation?) throws {
        func run(_ sql: String, limit: Int = 200, parameters: [String] = []) throws -> QueryResult {
            try query(connection, sql, limit: limit, parameters: parameters, cancellation: cancellation)
        }
        let table = quote(change.relation.schema) + "." + quote(change.relation.name)
        guard !table.utf8.contains(0) else { throw DatabaseError(message: "Invalid relation name.") }
        _ = try run("LOCK TABLE \(table) IN ROW EXCLUSIVE MODE")
        if let expected = change.relation.objectID {
            let identity = try run("SELECT pg_catalog.to_regclass($1)::pg_catalog.oid::text", limit: 1,
                                   parameters: [table]).rows.first?.first
            guard identity == expected else {
                throw DatabaseError(message: "\(table) was replaced after the batch was staged. Discard the staged changes and reload the table.")
            }
        }
        let metadata = try run(rowColumns, limit: 1600, parameters: [table]).rows
        guard !metadata.isEmpty else { throw DatabaseError(message: "Staged writes require a PostgreSQL table.") }
        var predicates: [String] = []
        var parameters: [String] = []
        var original: String?
        if change.kind != .insert {
            guard metadata.contains(where: { $0[2] == "true" }) else {
                throw DatabaseError(message: "Updating or deleting a row requires a primary key.")
            }
            if let snapshot = change.rowSnapshot {
                let before = Dictionary(uniqueKeysWithValues: snapshot.map { ($0.name, $0) })
                guard before.count == metadata.count else {
                    throw DatabaseError(message: "The table changed since the row was loaded. Refresh it before retrying.")
                }
                for column in metadata {
                    guard let field = before[column[0]] else {
                        throw DatabaseError(message: "The table changed since the row was loaded. Refresh it before retrying.")
                    }
                    let name = "t." + quote(column[0])
                    guard let text = field.text else {
                        predicates.append("pg_catalog.to_jsonb(\(name)) IS NULL")
                        continue
                    }
                    parameters.append(text)
                    predicates.append("pg_catalog.to_jsonb(\(name)) IS NOT NULL")
                    predicates.append("pg_catalog.format('%s', \(name)) COLLATE pg_catalog.\"C\" = $\(parameters.count)::pg_catalog.text")
                    if column[2] == "true" {
                        parameters.append(text)
                        predicates.append("\(name) = $\(parameters.count)::\(column[3])")
                    }
                }
            } else {
                parameters.append(change.original)
                predicates.append("pg_catalog.to_jsonb(t) = $1::pg_catalog.jsonb")
                original = "pg_catalog.jsonb_populate_record(NULL::\(table), $1::pg_catalog.jsonb) AS original"
                predicates += metadata.filter { $0[2] == "true" }.map {
                    let name = quote($0[0])
                    return "t.\(name) = original.\(name)"
                }
            }
        }
        let predicate = predicates.joined(separator: " AND ")
        let result: QueryResult
        switch change.kind {
        case .delete:
            let using = original.map { " USING " + $0 } ?? ""
            result = try run("DELETE FROM \(table) AS t\(using) WHERE \(predicate)",
                               parameters: parameters)
        case .insert, .update:
            let insert = change.kind == .insert
            let fields: [RowFieldValue]
            let patch: String?
            if let text = change.textValues {
                fields = text
                patch = nil
            } else {
                let keys = try run("SELECT pg_catalog.jsonb_object_keys($1::pg_catalog.jsonb)",
                                     limit: 1600, parameters: [change.values])
                guard !keys.truncated else { throw DatabaseError(message: "Too many fields in the staged change.") }
                fields = keys.rows.map { RowFieldValue(name: $0[0], text: nil) }
                parameters.append(change.values)
                patch = "pg_catalog.jsonb_populate_record(NULL::\(table), $\(parameters.count)::pg_catalog.jsonb) AS patch"
            }
            let assignments = try fields.map { field -> (name: String, value: String) in
                guard let column = metadata.first(where: { $0[0] == field.name }), column[1] == "true",
                      insert || column[2] == "false" else {
                    throw DatabaseError(message: "Cannot write column \(field.name).")
                }
                let name = quote(field.name)
                if patch != nil { return (name, "patch.\(name)") }
                guard let text = field.text else { return (name, "NULL::\(column[3])") }
                parameters.append(text)
                return (name, "$\(parameters.count)::\(column[3])")
            }
            if insert {
                if assignments.isEmpty {
                    result = try run("INSERT INTO \(table) DEFAULT VALUES")
                } else {
                    let columns = assignments.map { $0.name }.joined(separator: ", ")
                    let values = assignments.map { $0.value }.joined(separator: ", ")
                    let input = patch.map { "SELECT \(values) FROM \($0)" } ?? "VALUES (\(values))"
                    result = try run("INSERT INTO \(table) (\(columns)) \(input)", parameters: parameters)
                }
            } else {
                guard !assignments.isEmpty else { throw DatabaseError(message: "Enter at least one changed field.") }
                let update = assignments.map { "\($0.name) = \($0.value)" }.joined(separator: ", ")
                let sources = [original, patch].compactMap { $0 }
                let source = sources.isEmpty ? "" : " FROM " + sources.joined(separator: ", ")
                result = try run("""
                    UPDATE \(table) AS t SET \(update)\(source)
                    WHERE \(predicate)
                    """, parameters: parameters)
            }
        }
        guard result.affected == 1 else {
            throw DatabaseError(message: "A row changed or is no longer writable. The batch was rolled back.")
        }
    }

    static let catalogue = """
        SELECT n.nspname, c.relname, c.relkind,
               EXISTS (SELECT 1 FROM pg_catalog.pg_index i WHERE i.indrelid = c.oid AND i.indisprimary)::text, c.oid::text
        FROM pg_catalog.pg_class c
        JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
        WHERE c.relkind IN ('r','p','v','m','f')
          AND n.nspname NOT IN ('pg_catalog','information_schema')
          AND left(n.nspname, 3) <> 'pg_'
          AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
          AND (pg_catalog.has_table_privilege(c.oid, 'SELECT') OR pg_catalog.has_any_column_privilege(c.oid, 'SELECT'))
        ORDER BY 1, 2
        """

    private static let completionSQL = """
        WITH objects AS (
            SELECT c.oid, n.nspname, c.relname
            FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
            WHERE c.relkind IN ('r','p','v','m','f') AND left(n.nspname, 3) <> 'pg_'
              AND n.nspname <> 'information_schema' AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
        ), candidates AS (
            SELECT nspname || '.' || relname AS label,
                   pg_catalog.format('%I.%I', nspname, relname) AS insertion,
                   'Relation' AS kind, relname::text AS name, 0 AS priority,
                   nspname::text AS qualifier, pg_catalog.quote_ident(relname) AS member
            FROM objects WHERE pg_catalog.has_table_privilege(oid, 'SELECT')
            UNION ALL
            SELECT nspname || '.' || relname || '.' || a.attname, pg_catalog.quote_ident(a.attname),
                   'Column', a.attname::text, 1, relname::text, pg_catalog.quote_ident(a.attname)
            FROM objects JOIN pg_catalog.pg_attribute a ON a.attrelid = objects.oid
            WHERE a.attnum > 0 AND NOT a.attisdropped AND pg_catalog.has_column_privilege(objects.oid, a.attnum, 'SELECT')
        )
        SELECT label, CASE WHEN $2 = '' THEN insertion ELSE member END, kind FROM candidates
        WHERE ($2 = '' AND pg_catalog.starts_with(pg_catalog.lower(label), pg_catalog.lower($1)))
           OR (pg_catalog.starts_with(pg_catalog.lower(name), pg_catalog.lower($1))
               AND ($2 = '' OR qualifier = $2 OR (kind = 'Column'
                   AND NOT EXISTS (SELECT FROM candidates AS scoped WHERE scoped.qualifier = $2))))
        ORDER BY priority, label LIMIT 30
        """

    private static let extensionInventorySQL = """
        SELECT coalesce(a.name, e.extname), coalesce(e.extversion, ''),
               coalesce(a.default_version, ''), coalesce(n.nspname, ''), coalesce(a.comment, ''),
               coalesce((SELECT pg_catalog.array_to_string(v.requires, ',')
                         FROM pg_catalog.pg_available_extension_versions() v
                         WHERE v.name = a.name AND v.version = a.default_version), '')
        FROM pg_catalog.pg_available_extensions() a
        FULL JOIN pg_catalog.pg_extension e ON e.extname = a.name
        LEFT JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace
        ORDER BY 1
        """

    private static func extensionInventory(_ connection: OpaquePointer, cancellation: SQLCancellation? = nil) throws -> [ExtensionInfo] {
        try query(connection, extensionInventorySQL, limit: 2000, drain: true, cancellation: cancellation).rows.map {
            ExtensionInfo(name: $0[0], installed: $0[1], available: $0[2], schema: $0[3],
                          description: $0[4], requires: $0[5].split(separator: ",").map(String.init))
        }
    }

    static func extensionFootprint(_ extensionName: String, uri: String, password: String) throws -> ExtensionFootprint {
        try withConnection(uri, password: password) { connection in
            let source = try query(connection, """
                WITH installed AS (
                    SELECT oid FROM pg_catalog.pg_extension WHERE extname = $1
                ), members AS (
                    SELECT d.classid, d.objid FROM pg_catalog.pg_depend d
                    JOIN installed e ON e.oid = d.refobjid
                    WHERE d.refclassid = 'pg_catalog.pg_extension'::pg_catalog.regclass AND d.deptype = 'e'
                ), counts AS (
                    SELECT pg_catalog.unnest(ARRAY['Functions', 'Types', 'Operators', 'Index methods', 'Relations']) AS name,
                           pg_catalog.unnest(ARRAY[
                               count(*) FILTER (WHERE classid = 'pg_catalog.pg_proc'::pg_catalog.regclass),
                               count(*) FILTER (WHERE classid = 'pg_catalog.pg_type'::pg_catalog.regclass),
                               count(*) FILTER (WHERE classid = 'pg_catalog.pg_operator'::pg_catalog.regclass),
                               count(*) FILTER (WHERE classid = 'pg_catalog.pg_am'::pg_catalog.regclass),
                               count(*) FILTER (WHERE classid = 'pg_catalog.pg_class'::pg_catalog.regclass)
                           ])::text AS detail
                    FROM members
                ), columns AS (
                    SELECT pg_catalog.format('%I.%I', n.nspname, c.relname) AS relation, a.attname::text AS name,
                           pg_catalog.format_type(a.atttypid, a.atttypmod) AS detail
                    FROM pg_catalog.pg_attribute a
                    JOIN pg_catalog.pg_class c ON c.oid = a.attrelid
                    JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
                    JOIN pg_catalog.pg_type t ON t.oid = a.atttypid
                    LEFT JOIN pg_catalog.pg_type elem ON t.typcategory = 'A' AND elem.oid = t.typelem
                    JOIN members m ON m.classid = 'pg_catalog.pg_type'::pg_catalog.regclass AND m.objid = coalesce(elem.oid, t.oid)
                    WHERE a.attnum > 0 AND NOT a.attisdropped AND c.relkind IN ('r', 'p', 'm')
                      AND n.nspname NOT IN ('pg_catalog', 'information_schema')
                      AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                      AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
                    ORDER BY 1, 2 LIMIT 201
                ), indexes AS (
                    SELECT pg_catalog.format('%I.%I', n.nspname, t.relname) AS relation, i.relname::text AS name,
                           am.amname::text AS detail, pg_catalog.pg_relation_size(i.oid) AS size_bytes,
                           (SELECT pg_catalog.string_agg(pg_catalog.format('%I.%I', ns.nspname, op.opcname), ', ' ORDER BY k.ordinality)
                            FROM pg_catalog.unnest(x.indclass::oid[]) WITH ORDINALITY k(oid, ordinality)
                            JOIN pg_catalog.pg_opclass op ON op.oid = k.oid
                            JOIN pg_catalog.pg_namespace ns ON ns.oid = op.opcnamespace) AS operator_classes,
                           coalesce(pg_catalog.array_to_string(i.reloptions, ', '), 'Default') AS parameters,
                           CASE WHEN x.indisvalid THEN 'Valid' ELSE 'Invalid' END AS status,
                           pg_catalog.pg_stat_get_numscans(i.oid)::text AS scans
                    FROM pg_catalog.pg_index x
                    JOIN pg_catalog.pg_class i ON i.oid = x.indexrelid
                    JOIN pg_catalog.pg_class t ON t.oid = x.indrelid
                    JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace
                    JOIN pg_catalog.pg_am am ON am.oid = i.relam
                    WHERE n.nspname NOT IN ('pg_catalog', 'information_schema')
                      AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                      AND pg_catalog.has_table_privilege(t.oid, 'SELECT')
                      AND EXISTS (
                          SELECT 1 FROM members m
                          WHERE (m.classid = 'pg_catalog.pg_opclass'::pg_catalog.regclass AND m.objid = ANY(x.indclass::oid[]))
                             OR (m.classid = 'pg_catalog.pg_am'::pg_catalog.regclass AND m.objid = am.oid)
                      )
                    ORDER BY size_bytes DESC, 1, 2 LIMIT 201
                )
                SELECT 0 AS section, '' AS relation, name, detail, '' AS size, NULL::bigint AS size_bytes,
                       '' AS operator_classes, '' AS parameters, '' AS status, '' AS scans FROM counts
                UNION ALL SELECT 1, relation, name, detail, '', NULL::bigint, '', '', '', '' FROM columns
                UNION ALL SELECT 2, relation, name, detail, pg_catalog.pg_size_pretty(size_bytes), size_bytes,
                                 operator_classes, parameters, status, scans FROM indexes
                ORDER BY section, size_bytes DESC NULLS LAST, relation, name
                """, limit: 407, parameters: [extensionName])
            var footprint = ExtensionFootprint()
            for row in source.rows {
                switch row[0] {
                case "0": footprint.counts.rows.append([row[2], row[3]])
                case "1":
                    if footprint.columns.rows.count == 200 { footprint.columns.truncated = true }
                    else { footprint.columns.rows.append(Array(row[1...3])) }
                default:
                    if footprint.indexes.rows.count == 200 { footprint.indexes.truncated = true }
                    else { footprint.indexes.rows.append(Array(row.dropFirst())) }
                }
            }
            return footprint
        }
    }

    static func extensionSettings(_ extensionName: String, uri: String, password: String) throws -> QueryResult {
        let prefix = ["vector": "hnsw", "pg_cron": "cron", "pg_partman": "pg_partman_bgw"][extensionName] ?? extensionName
        return try withConnection(uri, password: password) { connection in
            // pgvector registers its settings when the library first loads in this backend.
            if extensionName == "vector" {
                let readableType = try query(connection, """
                    SELECT n.nspname FROM pg_catalog.pg_extension e
                    JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace
                    JOIN pg_catalog.pg_type t ON t.typnamespace = n.oid AND t.typname = 'vector'
                    WHERE e.extname = 'vector' AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                      AND pg_catalog.has_type_privilege(t.oid, 'USAGE')
                    """, limit: 1)
                if let schema = readableType.rows.first?.first {
                    _ = try query(connection, "SELECT '[0]'::\(quote(schema)).\"vector\" IS NOT NULL", limit: 1)
                }
            }
            return try query(connection, """
                SELECT name AS "Parameter", setting || CASE WHEN coalesce(unit,'') = '' THEN '' ELSE ' ' || unit END AS "Value",
                       short_desc AS "Description", context AS "Context"
                FROM pg_catalog.pg_settings
                WHERE pg_catalog.split_part(name, '.', 1) = $1
                   OR ($2 = 'vector' AND pg_catalog.split_part(name, '.', 1) = 'ivfflat')
                ORDER BY name
                """, parameters: [prefix, extensionName])
        }
    }

    static func extensionInventory(_ uri: String, password: String) throws -> [ExtensionInfo] {
        try withConnection(uri, password: password) { connection in try extensionInventory(connection) }
    }

    private static func installedExtensionNames(_ connection: OpaquePointer, cancellation: SQLCancellation? = nil) throws -> [String] {
        try query(connection, "SELECT extname FROM pg_catalog.pg_extension ORDER BY extname", limit: .max,
                  cancellation: cancellation).rows.compactMap(\.first)
    }

    private static func installedExtensionSchema(_ name: String, _ connection: OpaquePointer,
                                                 relation: String = "") throws -> String {
        guard let schema = try query(connection, """
            SELECT n.nspname FROM pg_catalog.pg_extension e
            LEFT JOIN pg_catalog.pg_depend d ON $2 <> '' AND d.refclassid = 'pg_catalog.pg_extension'::pg_catalog.regclass
                 AND d.refobjid = e.oid AND d.classid = 'pg_catalog.pg_class'::pg_catalog.regclass AND d.deptype = 'e'
            LEFT JOIN pg_catalog.pg_class c ON c.oid = d.objid AND c.relname = $2
            JOIN pg_catalog.pg_namespace n ON n.oid = CASE WHEN $2 = '' THEN e.extnamespace ELSE c.relnamespace END
            WHERE e.extname = $1
            """, limit: 1, parameters: [name, relation]).rows.first?.first else {
            throw DatabaseError(message: "\(name) or its requested view is unavailable in this database.")
        }
        return quote(schema)
    }

    static func extensionInsight(_ name: String, section: Int, uri: String, password: String,
                                 first: String = "", second: String = "") throws -> QueryResult {
        try withConnection(uri, password: password) {
            try extensionInsight(name, section: section, connection: $0, first: first, second: second)
        }
    }

    static func refreshExtensionInsight(_ name: String, section: Int, uri: String, password: String,
                                        first: String, second: String) throws -> (installed: [String], result: Result<QueryResult, Error>?) {
        try withConnection(uri, password: password) { connection in
            try command(connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ")
            let installed = try installedExtensionNames(connection)
            guard installed.contains(name) else { return (installed, nil) }
            return (installed, Result {
                try extensionInsight(name, section: section, connection: connection, first: first, second: second)
            })
        }
    }

    private static func extensionInsight(_ name: String, section: Int, connection: OpaquePointer,
                                         first: String, second: String) throws -> QueryResult {
        guard let page = ExtensionInsight.page(for: name), page.sections.indices.contains(section) else {
            throw DatabaseError(message: "Choose an available extension view.")
        }
        let schema = try installedExtensionSchema(name, connection, relation: name == "citus" && section == 1 ? "citus_tables" : "")
        try command(connection, "SET LOCAL search_path = pg_catalog")
        let sql = page.sections[section].sql.replacingOccurrences(of: "@ext@", with: schema)
        let parameters = name == "pg_trgm" ? [first, second] : (sql.contains("$1") ? [name] : [])
        return try query(connection, sql, parameters: parameters)
    }

    static func spatialSample(_ layer: [String], uri: String, password: String) throws -> QueryResult {
        guard layer.count == 6, layer.prefix(3).allSatisfy({ !$0.utf8.contains(0) }) else {
            throw DatabaseError(message: "Choose a readable PostGIS column.")
        }
        return try withConnection(uri, password: password) { connection in
            let schema = try installedExtensionSchema("postgis", connection)
            try command(connection, "SET LOCAL search_path = pg_catalog")
            let table = quote(layer[0]) + "." + quote(layer[1])
            let column = quote(layer[2])
            return try query(connection, """
                WITH sample AS MATERIALIZED (
                    SELECT \(schema).ST_Centroid(\(column)::\(schema).geometry) AS point FROM \(table)
                    WHERE \(column) IS NOT NULL LIMIT 1000
                ) SELECT \(schema).ST_X(point) AS x, \(schema).ST_Y(point) AS y
                FROM sample WHERE NOT \(schema).ST_IsEmpty(point)
                """, limit: 1000)
        }
    }

    static func extensionPlan(_ action: ExtensionAction, name: String, inventory: [ExtensionInfo]) -> ExtensionPlan? {
        guard let target = inventory.first(where: { $0.name == name }) else { return nil }
        let identifier = quote(target.name)
        let version = "'" + target.available.replacingOccurrences(of: "'", with: "''") + "'"
        let installed = Set(inventory.filter { !$0.installed.isEmpty }.map(\.name))
        let missing = action == .install ? target.requires.filter { !installed.contains($0) } : []
        let sql: String
        switch action {
        case .install:
            guard target.installed.isEmpty, !target.available.isEmpty else { return nil }
            sql = "CREATE EXTENSION \(identifier) VERSION \(version)" + (missing.isEmpty ? "" : " CASCADE")
        case .update:
            guard !target.installed.isEmpty, !target.available.isEmpty, target.installed != target.available else { return nil }
            sql = "ALTER EXTENSION \(identifier) UPDATE TO \(version)"
        case .remove:
            guard !target.installed.isEmpty else { return nil }
            sql = "DROP EXTENSION \(identifier) RESTRICT"
        }
        return ExtensionPlan(target: target, action: action, missing: missing, sql: sql)
    }

    static func applyExtension(_ plan: ExtensionPlan, uri: String, password: String, cancellation: SQLCancellation? = nil,
                               beforeCommit: (@Sendable () -> Void)? = nil) throws {
        try cancellation?.checkpoint()
        try withConnection(uri, password: password, write: true, restrictedSearchPath: false) { connection in
            func validateAndApply() throws {
                let live = try extensionInventory(connection, cancellation: cancellation)
                guard extensionPlan(plan.action, name: plan.target.name, inventory: live) == plan else {
                    throw DatabaseError(message: "Extension state changed. Reopen the inventory to review the current version.")
                }
                _ = try query(connection, plan.sql, cancellation: cancellation)
            }
            if let cancellation { try cancellableOperation(connection, cancellation: cancellation, body: validateAndApply) }
            else { try validateAndApply() }
            beforeCommit?()
            do {
                try command(connection, "COMMIT")
            } catch {
                if PQstatus(connection) != CONNECTION_OK {
                    throw DatabaseError(message: "Commit outcome unknown. Refresh the extension inventory before retrying.")
                }
                throw error
            }
        }
    }

    private static let overviewSQL = """
            SELECT current_database(), pg_size_pretty(pg_database_size(current_database())),
                   current_setting('server_version'),
                   (SELECT count(*) FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
                    WHERE c.relkind IN ('r', 'p') AND n.nspname <> 'information_schema' AND left(n.nspname, 3) <> 'pg_'
                      AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                      AND (pg_catalog.has_table_privilege(c.oid, 'SELECT') OR pg_catalog.has_any_column_privilege(c.oid, 'SELECT'))),
                   (SELECT count(*) FROM pg_attribute a JOIN pg_type t ON t.oid = a.atttypid
                    JOIN pg_class c ON c.oid = a.attrelid JOIN pg_namespace n ON n.oid = c.relnamespace
                    JOIN pg_extension e ON e.extnamespace = t.typnamespace AND e.extname = 'vector'
                    WHERE t.typname IN ('vector', 'halfvec') AND a.attnum > 0
                      AND NOT a.attisdropped AND c.relkind IN ('r', 'p', 'v', 'm', 'f')
                      AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
                      AND pg_catalog.has_schema_privilege(t.typnamespace, 'USAGE') AND pg_catalog.has_type_privilege(t.oid, 'USAGE')
                      AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')),
                   (SELECT count(*) FROM pg_extension)
            """

    private static func overview(from result: QueryResult) -> DatabaseOverview? {
        guard let row = result.rows.first, row.count == 6, let vectors = Int(row[4]) else {
            return nil
        }
        return DatabaseOverview(database: row[0], size: row[1], version: row[2],
                                tables: row[3], vectorColumns: vectors, extensions: row[5])
    }

    static func overview(_ uri: String, password: String) throws -> DatabaseOverview {
        let result = try read(uri, sql: overviewSQL, limit: 1, password: password)
        guard let facts = overview(from: result) else {
            throw DatabaseError(message: "PostgreSQL returned an incomplete overview.")
        }
        return facts
    }

    static func homeSnapshot(_ uri: String, password: String) throws -> DatabaseHomeSnapshot {
        try withConnection(uri, password: password) { connection in
            func section(_ sql: String, limit: Int) throws -> QueryResult? {
                try command(connection, "SAVEPOINT home_section")
                do {
                    let result = try query(connection, sql, limit: limit, drain: true)
                    try command(connection, "RELEASE SAVEPOINT home_section")
                    return result
                } catch {
                    try command(connection, "ROLLBACK TO SAVEPOINT home_section")
                    try command(connection, "RELEASE SAVEPOINT home_section")
                    return nil
                }
            }
            return try DatabaseHomeSnapshot(
                overview: section(overviewSQL, limit: 1).flatMap { overview(from: $0) },
                largest: section(largestTables, limit: 5), idle: section(idleIndexes, limit: 5),
                extensions: section("SELECT extname, extversion FROM pg_catalog.pg_extension ORDER BY extname LIMIT 8", limit: 8))
        }
    }

    static let largestTables = """
        SELECT n.nspname AS schema, c.relname AS relation,
               pg_catalog.pg_size_pretty(size.bytes) AS total_size,
               greatest(c.reltuples, 0)::bigint AS estimated_rows
        FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
        CROSS JOIN LATERAL (SELECT pg_catalog.pg_total_relation_size(c.oid) AS bytes) size
        WHERE c.relkind IN ('r', 'm') AND n.nspname <> 'information_schema'
          AND n.nspname !~ '^pg_' AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
          AND pg_catalog.has_table_privilege(c.oid, 'SELECT')
        ORDER BY size.bytes DESC NULLS LAST, 1, 2 LIMIT 25
        """

    static let idleIndexes = """
        SELECT s.schemaname AS schema, s.relname AS relation, s.indexrelname AS index,
               pg_catalog.pg_size_pretty(size.bytes) AS index_size, stats.stats_reset
        FROM pg_catalog.pg_stat_user_indexes s JOIN pg_catalog.pg_index i ON i.indexrelid = s.indexrelid
        JOIN pg_catalog.pg_stat_database stats ON stats.datname = pg_catalog.current_database()
        CROSS JOIN LATERAL (SELECT pg_catalog.pg_relation_size(s.indexrelid) AS bytes) size
        WHERE s.idx_scan = 0 AND i.indisvalid AND NOT (i.indisunique OR i.indisprimary OR i.indisexclusion)
          AND pg_catalog.has_schema_privilege(s.schemaname, 'USAGE')
          AND pg_catalog.has_table_privilege(s.relid, 'SELECT')
        ORDER BY size.bytes DESC NULLS LAST, 1, 2, 3 LIMIT 25
        """

    static let sessions = """
        SELECT pid, usename AS role, application_name AS application, state,
               wait_event_type, wait_event, query_start, query
        FROM pg_catalog.pg_stat_activity
        WHERE datname = current_database() AND pid <> pg_backend_pid()
        ORDER BY query_start DESC NULLS LAST, pid
        """

    static let vectorColumns = """
        SELECT n.nspname AS schema, c.relname AS relation, a.attname AS column_name,
               t.typname AS storage_type, NULLIF(a.atttypmod, -1) AS dimensions,
               indexes.methods AS vector_indexes, tn.nspname AS type_schema, c.relkind::text,
               EXISTS (SELECT 1 FROM pg_catalog.pg_opclass op
                       JOIN pg_catalog.pg_am am ON am.oid = op.opcmethod
                       WHERE am.amname = 'hnsw' AND op.opcintype = t.oid AND op.opcnamespace = tn.oid
                         AND op.opcname = t.typname || '_cosine_ops')::text AS hnsw_available
        FROM pg_catalog.pg_extension e
        JOIN pg_catalog.pg_type t ON t.typnamespace = e.extnamespace
          AND (t.typname IN ('vector','halfvec') OR ($1::boolean AND t.typname = 'sparsevec'))
        JOIN pg_catalog.pg_attribute a ON a.atttypid = t.oid AND a.attnum > 0 AND NOT a.attisdropped
        JOIN pg_catalog.pg_class c ON c.oid = a.attrelid
        JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
        JOIN pg_catalog.pg_namespace tn ON tn.oid = t.typnamespace
        LEFT JOIN LATERAL (
            SELECT string_agg(DISTINCT am.amname::text, ', ' ORDER BY am.amname::text) AS methods
            FROM pg_catalog.pg_index i
            JOIN pg_catalog.pg_class ix ON ix.oid = i.indexrelid
            JOIN pg_catalog.pg_am am ON am.oid = ix.relam
            WHERE i.indrelid = c.oid AND a.attnum = ANY(i.indkey)
              AND i.indisvalid AND am.amname IN ('hnsw','ivfflat','diskann')
        ) indexes ON true
        WHERE e.extname = 'vector' AND c.relkind IN ('r','p','v','m','f')
          AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
          AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE')
          AND pg_catalog.has_type_privilege(t.oid, 'USAGE')
          AND pg_catalog.has_column_privilege(c.oid, a.attnum, 'SELECT')
        ORDER BY 1, 2, 3
        """

    private static func vectorInventory(_ connection: OpaquePointer, includeSparse: Bool = false) throws -> [VectorColumnInfo] {
        try query(connection, vectorColumns, limit: 2000, parameters: [includeSparse ? "true" : "false"], drain: true).rows.map {
            VectorColumnInfo(schema: $0[0], table: $0[1], column: $0[2], storage: $0[3],
                             dimensions: $0[4] == "NULL" ? "" : $0[4],
                             indexes: $0[5] == "NULL" ? "" : $0[5], typeSchema: $0[6],
                             relationKind: $0[7], hnswAvailable: $0[8] == "true")
        }
    }

    static func vectorInventory(_ uri: String, password: String, includeSparse: Bool = false) throws -> [VectorColumnInfo] {
        try withConnection(uri, password: password) { try vectorInventory($0, includeSparse: includeSparse) }
    }

    private struct VectorSource {
        let relation: String
        let from: String
        let value: String
        let label: String
        let scope: String
        let order: String
        let rowKey: String
        let recordKey: String
        let unscoped: Bool
        let primaryKey: [String]
        let linked: (name: String, relation: String, join: String)?
        let labels: [VectorLabelChoice]
        let labelChoice: String
        let metadata: String
    }

    private static func vectorKey(_ columns: [String]) -> String {
        guard !columns.isEmpty else { return "NULL::jsonb" }
        let expressions = columns.map { "t." + quote($0) }
        let present = expressions.map { "\($0) IS NOT NULL" }.joined(separator: " AND ")
        return "CASE WHEN \(present) THEN pg_catalog.jsonb_build_array(\(expressions.joined(separator: ", "))) END"
    }

    private static func vectorSource(_ column: VectorColumnInfo, _ connection: OpaquePointer,
                                     labelChoice: String = "", collectLabels: Bool = false) throws -> VectorSource {
        guard try vectorInventory(connection).contains(where: { $0.id == column.id &&
            $0.storage == column.storage && $0.typeSchema == column.typeSchema && $0.dimensions == column.dimensions }) else {
            throw DatabaseError(message: "The vector column changed. Reopen Vector Lab to refresh it.")
        }
        let relation = quote(column.schema) + "." + quote(column.table)
        let columns = try query(connection, """
            SELECT a.attname, coalesce(a.attnum = ANY(i.indkey[0:i.indnkeyatts-1]), false)::text, coalesce(i.indnkeyatts, 0),
                   (typ.typname NOT IN ('vector','halfvec','sparsevec','json','jsonb','bytea') AND typ.typcategory <> 'C')::text
            FROM pg_catalog.pg_attribute a
            JOIN pg_catalog.pg_type typ ON typ.oid = a.atttypid
            LEFT JOIN pg_catalog.pg_index i ON i.indrelid = a.attrelid AND i.indisprimary
            WHERE a.attrelid = $1::pg_catalog.regclass
              AND a.attnum > 0 AND NOT a.attisdropped
              AND pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'SELECT')
            ORDER BY a.attnum
            """, limit: 1600, parameters: [relation]).rows
        let names = Set(columns.map { $0[0] })
        let labelColumn = ["word", "title", "name", "label", "sense_text", "content", "text", "id"]
            .first(where: names.contains)
        var label = labelColumn.map { "coalesce(pg_catalog.left(t.\(quote($0))::text, 160), 'Unlabeled')" } ?? "'Embedding'"
        let dimensions = ["model", "model_revision", "pipeline"]
        let scope = dimensions.map { names.contains($0) ? "t.\(quote($0))::text" : "NULL::text" }
            .joined(separator: ", ")
        var primary = columns.filter { $0[1] == "true" }.map { $0[0] }
        if primary.count != (columns.first.flatMap { Int($0[2]) } ?? 0) { primary = [] }
        var records = primary.filter { !dimensions.contains($0) }
        let refs = try query(connection, """
            SELECT f.oid, n.nspname, c.relname, a.attname, b.attname, selected.attname,
                   pg_catalog.cardinality(f.conkey), pg_catalog.has_table_privilege(c.oid, 'SELECT')::text
            FROM pg_catalog.pg_constraint f
            JOIN pg_catalog.pg_class c ON c.oid = f.confrelid
            JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
            CROSS JOIN LATERAL unnest(f.conkey, f.confkey) WITH ORDINALITY AS k(source, target, position)
            JOIN pg_catalog.pg_attribute a ON a.attrelid = f.conrelid AND a.attnum = k.source
            JOIN pg_catalog.pg_attribute b ON b.attrelid = c.oid AND b.attnum = k.target
            LEFT JOIN LATERAL (
                SELECT x.attname FROM pg_catalog.pg_attribute x
                WHERE x.attrelid = c.oid AND x.attnum > 0 AND NOT x.attisdropped
                  AND x.attname IN ('word','title','name','label')
                  AND pg_catalog.has_column_privilege(c.oid, x.attnum, 'SELECT')
                ORDER BY pg_catalog.array_position(ARRAY['word','title','name','label'], x.attname::text) LIMIT 1
            ) selected ON true
            WHERE f.conrelid = $1::pg_catalog.regclass AND f.contype = 'f' AND f.convalidated
              AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')
              AND pg_catalog.has_column_privilege(f.conrelid, k.source, 'SELECT')
              AND pg_catalog.has_column_privilege(c.oid, k.target, 'SELECT')
            ORDER BY f.oid, k.position
            """, limit: 1600, parameters: [relation]).rows
        var groups: [[[String]]] = []
        for field in refs {
            if groups.last?.first?.first == field[0] { groups[groups.count - 1].append(field) }
            else { groups.append([field]) }
        }
        groups.removeAll { fields in
            guard let first = fields.first, let count = Int(first[6]) else { return true }
            return fields.count != count
        }
        var from = relation + " t"
        var coverageLink: (name: String, relation: String, join: String)?
        var choices = columns.filter { $0[3] == "true" }.map {
            VectorLabelChoice(id: "row:" + $0[0], title: column.table + "." + $0[0])
        }
        if let context = groups.first(where: { $0[0][5] != "NULL" }) ?? (groups.count == 1 ? groups.first : nil) {
            let linked = context[0]
            records = context.map { $0[3] }
            let join = context.map { "t.\(quote($0[3])) = linked.\(quote($0[4]))" }.joined(separator: " AND ")
            let target = quote(linked[1]) + "." + quote(linked[2])
            if linked[7] == "true" { coverageLink = (linked[1] + "." + linked[2], target, join) }
            if collectLabels || labelChoice.hasPrefix("linked:") {
                let fields = try query(connection, """
                    SELECT a.attname FROM pg_catalog.pg_attribute a
                    JOIN pg_catalog.pg_type typ ON typ.oid = a.atttypid
                    WHERE a.attrelid = $1::pg_catalog.regclass AND a.attnum > 0 AND NOT a.attisdropped
                      AND pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'SELECT')
                      AND typ.typname NOT IN ('vector','halfvec','sparsevec','json','jsonb','bytea') AND typ.typcategory <> 'C'
                    ORDER BY a.attnum
                    """, limit: 1600, parameters: [target])
                choices += fields.rows.map { VectorLabelChoice(id: "linked:" + $0[0], title: linked[2] + "." + $0[0]) }
            }
            if linked[5] != "NULL" || ((collectLabels || labelChoice.hasPrefix("linked:")) && choices.contains(where: { $0.id.hasPrefix("linked:") })) {
                from += " LEFT JOIN \(target) linked ON \(join)"
            }
            if linked[5] != "NULL" {
                label = "coalesce(pg_catalog.left(linked.\(quote(linked[5]))::text, 160), \(label))"
            }
        }
        let applied = choices.contains(where: { $0.id == labelChoice }) ? labelChoice : ""
        if let separator = applied.firstIndex(of: ":") {
            let field = String(applied[applied.index(after: separator)...])
            let alias = applied.hasPrefix("linked:") ? "linked" : "t"
            label = "coalesce(pg_catalog.left(\(alias).\(quote(field))::text, 160), 'Unlabeled')"
        }
        let keys = primary.map { "t." + quote($0) }
        let preferred = Set(["row:model", "row:model_revision", "row:pipeline"])
        let local = choices.filter { $0.id.hasPrefix("row:") }
        let fields = (local.filter { preferred.contains($0.id) } + local.filter { !preferred.contains($0.id) }).prefix(20)
        let linkedFields = choices.filter { $0.id.hasPrefix("linked:") }.prefix(10)
        let metadata = (Array(fields) + Array(linkedFields)).map { choice -> String in
            let alias = choice.id.hasPrefix("row:") ? "t" : "linked"
            let field = quote(String(choice.id.dropFirst(alias == "t" ? 4 : 7)))
            let key = choice.id.replacingOccurrences(of: "'", with: "''")
            let value = "\(alias).\(field)::text"
            return "'\(key)', CASE WHEN pg_catalog.char_length(\(value)) > 1500 THEN pg_catalog.jsonb_build_array(pg_catalog.left(\(value), 1500)) ELSE pg_catalog.to_jsonb(\(value)) END"
        }
        return VectorSource(relation: relation, from: from, value: "t." + quote(column.column), label: label,
                            scope: "pg_catalog.jsonb_build_array(\(scope))",
                            order: keys.isEmpty ? "" : " ORDER BY " + keys.joined(separator: ", "),
                            rowKey: vectorKey(primary), recordKey: vectorKey(records),
                            unscoped: !dimensions.contains(where: names.contains), primaryKey: primary, linked: coverageLink,
                            labels: choices, labelChoice: applied, metadata: collectLabels && !metadata.isEmpty ?
                                "pg_catalog.jsonb_build_object(\(metadata.joined(separator: ", ")))::text" : "'{}'::text")
    }

    private static func vectorScope(_ key: String) -> VectorScopeInfo {
        let values = (try? JSONSerialization.jsonObject(with: Data(key.utf8))) as? [Any] ?? []
        let labels = zip(["Model", "Revision", "Pipeline"], values).compactMap { name, value -> String? in
            guard let value = value as? String else { return nil }
            return "\(name) \(value)"
        }
        return VectorScopeInfo(id: key, label: labels.isEmpty ? "Unlabeled space" : labels.joined(separator: " · "))
    }

    static func vectorHealth(_ column: VectorColumnInfo, scope: String, uri: String, password: String) throws -> VectorColumnHealth {
        try withConnection(uri, password: password) { connection in
            try command(connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ")
            let source = try vectorSource(column, connection)
            func counts(_ row: [String], offset: Int = 0) -> VectorColumnHealth.Counts {
                .init(rows: Int64(row[offset]) ?? 0, embedded: Int64(row[offset + 1]) ?? 0)
            }
            let totals = try query(connection, "SELECT count(*), count(\(source.value)) FROM \(source.relation) t", limit: 1)
            let grouped = try query(connection, """
                SELECT \(source.scope)::text, count(*), count(\(source.value))
                FROM \(source.relation) t GROUP BY 1 ORDER BY 2 DESC, 1 LIMIT 100
                """, limit: 100)
            let filter = "(NULLIF($1, '') IS NULL OR \(source.scope) = NULLIF($1, '')::jsonb)"
            let sample = try query(connection, """
                SELECT \(source.value)::text FROM \(source.relation) t
                WHERE \(source.value) IS NOT NULL AND \(filter)\(source.order) LIMIT 500
                """, limit: 500, parameters: [scope])
            var linked: (relation: String, counts: VectorColumnHealth.Counts)?
            if let target = source.linked {
                let covered = try query(connection, """
                    SELECT count(*), count(*) FILTER (WHERE EXISTS (
                        SELECT 1 FROM \(source.relation) t WHERE \(target.join) AND \(source.value) IS NOT NULL AND \(filter)))
                    FROM \(target.relation) linked
                    """, limit: 1, parameters: [scope])
                linked = (target.name, counts(covered.rows[0]))
            }
            let vectors = sample.rows.compactMap { VectorLens.components($0[0]) }
            let norms = vectors.map { $0.reduce(0.0, hypot) }
            let range = norms.min().flatMap { minimum in norms.max().map { minimum...$0 } }
            let dimensions = Dictionary(grouping: vectors, by: \.count).mapValues(\.count)
            return VectorColumnHealth(totals: counts(totals.rows[0]),
                spaces: grouped.rows.map { .init(scope: vectorScope($0[0]), counts: counts($0, offset: 1)) },
                linked: linked, sampleCount: norms.count, zeroCount: norms.filter { $0 == 0 }.count, norms: range, dimensions: dimensions)
        }
    }

    static func vectorInspect(_ column: VectorColumnInfo, scope: String, search: String, uri: String,
                              password: String, restore: VectorInvestigation? = nil, labelChoice: String = "") throws -> VectorInspection {
        try withConnection(uri, password: password) { connection in
            try command(connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ")
            let requestedLabel = restore == nil ? labelChoice : restore?.label ?? ""
            let source = try vectorSource(column, connection, labelChoice: requestedLabel, collectLabels: true)
            var scopes: [VectorScopeInfo]
            if source.unscoped {
                scopes = []
            } else {
                scopes = try query(connection, """
                    SELECT \(source.scope)::text AS space FROM \(source.relation) t
                    WHERE \(source.value) IS NOT NULL GROUP BY 1 ORDER BY count(*) DESC, 1 LIMIT 100
                    """, limit: 100).rows.map { vectorScope($0[0]) }
            }
            var appliedScope = scope
            var scopeAvailable = true
            var notice = ""
            if !scope.isEmpty, !scopes.contains(where: { $0.id == scope }) {
                let live = try query(connection, """
                    SELECT \(source.scope)::text FROM \(source.relation) t
                    WHERE \(source.value) IS NOT NULL AND \(source.scope) = $1::jsonb LIMIT 1
                    """, limit: 1, parameters: [scope])
                if let key = live.rows.first?.first { scopes.append(vectorScope(key)); appliedScope = key }
                else {
                    scopeAvailable = false
                    appliedScope = ""
                    notice = restore == nil ? "The selected embedding space is unavailable. Showing all spaces." :
                        "The saved embedding space is unavailable. Showing all spaces."
                }
            }
            let filter = "(NULLIF($1, '') IS NULL OR \(source.scope) = NULLIF($1, '')::jsonb)"
            let coverage = try query(connection, """
                SELECT count(*) AS rows, count(\(source.value)) AS embedded,
                       count(*) - count(\(source.value)) AS missing
                FROM \(source.relation) t WHERE \(filter)
                """, parameters: [appliedScope])
            let fields = """
                SELECT \(source.label) AS label, \(source.value)::text AS embedding, \(source.scope)::text AS space,
                       (\(source.rowKey))::text AS row_key, (\(source.recordKey))::text AS record_key, \(source.metadata) AS metadata
                FROM \(source.from)
                WHERE \(source.value) IS NOT NULL AND \(filter)
                """
            var rows = try query(connection, fields + "\n" + """
                AND ($2 = '' OR pg_catalog.strpos(pg_catalog.lower(\(source.label)), pg_catalog.lower($2)) > 0)
                \(source.order) LIMIT 501
                """, limit: 500, parameters: [appliedScope, search], drain: true)
            func appendNotice(_ message: String) {
                if !notice.isEmpty { notice += " " }
                notice += message
            }
            var ranked = false
            func restoreBookmark(_ bookmark: VectorBookmark?, description: String) throws -> String? {
                guard let bookmark else { return nil }
                if bookmark.columns == source.primaryKey, !source.primaryKey.isEmpty,
                   let key = (try? JSONSerialization.jsonObject(with: Data(bookmark.key.utf8))) as? [Any], key.count == source.primaryKey.count {
                    if let existing = rows.rows.first(where: { $0[3] == bookmark.key }) { return existing[3] }
                    if ranked {
                        appendNotice("The saved \(description) is outside the current ranked results.")
                        return nil
                    }
                    let live = try query(connection, fields + " AND (\(source.rowKey)) = $2::jsonb LIMIT 1",
                                         limit: 1, parameters: [appliedScope, bookmark.key])
                    if let first = live.rows.first {
                        if !rows.rows.contains(where: { $0[3] == first[3] }) { rows.rows.append(first) }
                        return first[3]
                    }
                }
                appendNotice("The saved \(description) is unavailable or its primary key changed.")
                return nil
            }
            if scopeAvailable, let search = restore?.rankedSearch,
               let key = try restoreBookmark(search.seed, description: "search seed"),
               let seed = rows.rows.first(where: { $0[3] == key }) {
                if seed[2] != search.scope {
                    appendNotice("The saved search seed changed embedding spaces. Showing the regular sample.")
                } else if (try? validateVector(seed[1], metric: search.metric, dimensions: column.dimensions)) == nil {
                    appendNotice("The saved search seed is invalid for this distance metric. Showing the regular sample.")
                } else {
                    try disableVectorIndexes(connection)
                    let result = try query(connection, vectorSearchSQL(column, source: source, metric: search.metric,
                        stableTies: true, includeEmbeddings: true), limit: 25, parameters: [search.scope, seed[1], search.filter])
                    rows = vectorNeighborSample(result)
                    ranked = true
                }
            }
            let focus = scopeAvailable ? try restoreBookmark(restore?.focus, description: "focus") : nil
            let pin = scopeAvailable ? try restoreBookmark(restore?.pin, description: "reference") : nil
            if !requestedLabel.isEmpty && source.labelChoice.isEmpty {
                if !notice.isEmpty { notice += " " }
                notice += "The selected label is unavailable. Using automatic labels."
            }
            return VectorInspection(scopes: scopes, coverage: coverage, rows: rows, primaryKey: source.primaryKey,
                                    appliedScope: appliedScope, restoredFocus: focus, restoredPin: pin, notice: notice,
                                    labels: source.labels, appliedLabel: source.labelChoice, ranked: ranked)
        }
    }

    private static func validateVector(_ seed: String, metric: VectorMetric, dimensions: String = "") throws {
        guard seed.utf8.count <= 512 * 1024, let values = VectorLens.components(seed), values.count <= 16_000 else {
            throw DatabaseError(message: "Use a JSON array with 1–16,000 finite vector components.")
        }
        if let expected = Int(dimensions), expected != values.count {
            throw DatabaseError(message: "This column requires \(expected) vector components. The input has \(values.count).")
        }
        if metric == .cosine, !values.contains(where: { $0 != 0 }) {
            throw DatabaseError(message: "Cosine distance requires a nonzero vector.")
        }
    }

    private static func disableVectorIndexes(_ connection: OpaquePointer) throws {
        for setting in ["enable_indexscan = off", "enable_indexonlyscan = off", "enable_bitmapscan = off", "enable_seqscan = on"] {
            try command(connection, "SET LOCAL \(setting)")
        }
    }

    private static func verifyVectorAnchor(_ source: VectorSource, anchor: [String], connection: OpaquePointer) throws {
        let key = anchor[3] == "NULL" ? source.recordKey : source.rowKey
        let identity = anchor[3] == "NULL" ? anchor[4] : anchor[3]
        let current = try query(connection, """
            SELECT 1 FROM \(source.relation) t WHERE (\(key)) = $1::jsonb
              AND \(source.scope) = $2::jsonb AND \(source.value)::text = $3 LIMIT 1
            """, limit: 1, parameters: [identity, anchor[2], anchor[1]])
        guard !current.rows.isEmpty else {
            throw DatabaseError(message: "An anchor changed or was removed. Load a fresh sample and select it again.")
        }
    }

    private static func vectorSearchSQL(_ column: VectorColumnInfo, source: VectorSource, metric: VectorMetric,
                                        stableTies: Bool, includeEmbeddings: Bool = false) -> String {
        let schema = quote(column.typeSchema)
        let type = schema + "." + quote(column.storage)
        let anchor = "CAST($2 AS \(type))"
        var distance = "\(source.value) OPERATOR(\(schema).\(metric.sqlOperator)) \(anchor)"
        if column.dimensions.isEmpty {
            distance = """
                CASE WHEN \(schema).vector_dims(\(source.value)) = \(schema).vector_dims(\(anchor))
                     THEN \(distance) END
                """
        }
        let tieBreak = stableTies ? ", label, row_key" : ""
        let preview = includeEmbeddings ? ", \(source.value)::text AS embedding, \(source.metadata) AS metadata" : ""
        return """
            SELECT \(source.label) AS label, \(distance) AS distance, \(source.scope)::text AS space,
                   (\(source.rowKey))::text AS row_key, (\(source.recordKey))::text AS record_key\(preview)
            FROM \(source.from)
            WHERE \(source.value) IS NOT NULL AND (NULLIF($1, '') IS NULL OR \(source.scope) = NULLIF($1, '')::jsonb)
              AND ($3 = '' OR pg_catalog.strpos(pg_catalog.lower(\(source.label)), pg_catalog.lower($3)) > 0)
              AND (\(distance)) < 'Infinity'::double precision ORDER BY distance\(tieBreak) LIMIT 25
            """
    }

    static func vectorNeighbors(_ column: VectorColumnInfo, scope: String, search: String, seed: String,
                                metric: VectorMetric, uri: String, password: String, labelChoice: String = "") throws -> QueryResult {
        try validateVector(seed, metric: metric, dimensions: column.dimensions)
        return try withConnection(uri, password: password) { connection in
            let source = try vectorSource(column, connection, labelChoice: labelChoice, collectLabels: true)
            try disableVectorIndexes(connection)
            return try query(connection, vectorSearchSQL(column, source: source, metric: metric, stableTies: true,
                                                         includeEmbeddings: true),
                             limit: 25, parameters: [scope, seed, search])
        }
    }

    static func vectorNeighborSample(_ result: QueryResult) -> QueryResult {
        let order = [0, 5, 2, 3, 4, 6, 1]
        return QueryResult(columns: order.map { result.columns[$0] }, rows: result.rows.map { row in order.map { row[$0] } })
    }

    static func vectorSearchQuality(_ column: VectorColumnInfo, anchor: [String], search: String, metric: VectorMetric,
                                    uri: String, password: String, labelChoice: String = "") throws -> VectorSearchQuality {
        try validateVector(anchor[1], metric: metric)
        return try withConnection(uri, password: password) { connection in
            try command(connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ")
            let source = try vectorSource(column, connection, labelChoice: labelChoice)
            guard source.rowKey != "NULL::jsonb" else { throw DatabaseError(message: "Search quality requires a readable primary key.") }
            try verifyVectorAnchor(source, anchor: anchor, connection: connection)
            let annIndexes = try query(connection, """
                WITH RECURSIVE tables(oid) AS (
                    SELECT $1::pg_catalog.regclass::oid
                    UNION SELECT i.inhrelid FROM tables t JOIN pg_catalog.pg_inherits i ON i.inhparent = t.oid
                ) SELECT ns.nspname, ix.relname FROM tables t JOIN pg_catalog.pg_index i ON i.indrelid = t.oid
                JOIN pg_catalog.pg_class ix ON ix.oid = i.indexrelid
                JOIN pg_catalog.pg_namespace ns ON ns.oid = ix.relnamespace
                JOIN pg_catalog.pg_am a ON a.oid = ix.relam
                WHERE i.indisvalid AND a.amname IN ('hnsw', 'ivfflat')
                """, limit: 10_000, parameters: [source.relation]).rows
            let sql = vectorSearchSQL(column, source: source, metric: metric, stableTies: false)
            let parameters = [anchor[2], anchor[1], search]
            func run() throws -> VectorSearchRun {
                let explained = try query(connection, "EXPLAIN (ANALYZE, VERBOSE, FORMAT JSON, TIMING OFF) " + sql,
                                          limit: 1, parameters: parameters)
                guard let plan = explained.rows.first?.first,
                      let entries = try JSONSerialization.jsonObject(with: Data(plan.utf8)) as? [[String: Any]],
                      let top = entries.first, let tree = top["Plan"] as? [String: Any],
                      let milliseconds = top["Execution Time"] as? Double else {
                    throw DatabaseError(message: "The PostgreSQL search plan is missing execution measurements.")
                }
                var indexes = Set<[String]>()
                func visit(_ node: [String: Any], schema parent: String) {
                    let schema = node["Schema"] as? String ?? parent
                    if let name = node["Index Name"] as? String { indexes.insert([schema, name]) }
                    for child in node["Plans"] as? [[String: Any]] ?? [] { visit(child, schema: schema) }
                }
                visit(tree, schema: "")
                let rows = try query(connection, sql, limit: 25, parameters: parameters).rows
                return VectorSearchRun(rows: rows, plan: plan, indexes: indexes.map { $0.filter { !$0.isEmpty }.joined(separator: ".") }.sorted(),
                                       milliseconds: milliseconds, approximate: annIndexes.contains { indexes.contains($0) })
            }
            let planned = try run()
            try disableVectorIndexes(connection)
            let exact = try run()
            guard !exact.approximate else { throw DatabaseError(message: "PostgreSQL still used an approximate index for the baseline.") }
            let exactKeys = Set(exact.rows.map { $0[3] })
            return VectorSearchQuality(planned: planned, exact: exact, shared: planned.rows.filter { exactKeys.contains($0[3]) }.count)
        }
    }

    static func vectorCounterparts(_ column: VectorColumnInfo, recordKey: String, scope: String, uri: String,
                                   password: String, labelChoice: String = "") throws -> QueryResult {
        try withConnection(uri, password: password) { connection in
            let source = try vectorSource(column, connection, labelChoice: labelChoice)
            guard recordKey != "NULL", source.recordKey != "NULL::jsonb" else {
                throw DatabaseError(message: "Pipeline comparison requires a readable record key or foreign key.")
            }
            return try query(connection, """
                SELECT \(source.label) AS label, \(source.value)::text AS embedding, \(source.scope)::text AS space,
                       (\(source.rowKey))::text AS row_key, (\(source.recordKey))::text AS record_key
                FROM \(source.from) WHERE \(source.value) IS NOT NULL AND \(source.scope) = $1::jsonb
                  AND (\(source.recordKey)) = $2::jsonb \(source.order) LIMIT 501
                """, limit: 500, parameters: [scope, recordKey])
        }
    }

    static func vectorComparePipelines(_ column: VectorColumnInfo, left: [String], right: [String], metric: VectorMetric,
                                       uri: String, password: String, labelChoice: String = "") throws -> [VectorRankChange] {
        guard left[2] != right[2], left[4] != "NULL", left[4] == right[4] else {
            throw DatabaseError(message: "Choose embeddings for the same record in different spaces.")
        }
        try validateVector(left[1], metric: metric)
        try validateVector(right[1], metric: metric)
        return try withConnection(uri, password: password) { connection in
            try command(connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ")
            let source = try vectorSource(column, connection, labelChoice: labelChoice)
            guard source.recordKey != "NULL::jsonb" else { throw DatabaseError(message: "The underlying record key is unavailable.") }
            try verifyVectorAnchor(source, anchor: left, connection: connection)
            try verifyVectorAnchor(source, anchor: right, connection: connection)
            try disableVectorIndexes(connection)
            let sql = vectorSearchSQL(column, source: source, metric: metric, stableTies: true)
            func ranked(_ anchor: [String]) throws -> [[String]] {
                let rows = try query(connection, sql, limit: 25, parameters: [anchor[2], anchor[1], ""]).rows
                guard !rows.contains(where: { $0[4] == "NULL" }) else { throw DatabaseError(message: "A neighbor has no underlying record key.") }
                var seen: Set<String> = [left[4]]
                return rows.filter { seen.insert($0[4]).inserted }
            }
            let a = try ranked(left), b = try ranked(right)
            let rightRanks = Dictionary(uniqueKeysWithValues: b.enumerated().map { ($0.element[4], $0.offset + 1) })
            let leftKeys = Set(a.map { $0[4] })
            return a.enumerated().map { VectorRankChange(id: $0.element[4], label: $0.element[0], left: $0.offset + 1, right: rightRanks[$0.element[4]]) } +
                b.enumerated().filter { !leftKeys.contains($0.element[4]) }.map {
                    VectorRankChange(id: $0.element[4], label: $0.element[0], left: nil, right: $0.offset + 1)
                }
        }
    }

    static func tableDraft(_ relation: Relation) -> String {
        "SELECT * FROM " + quote(relation.schema) + "." + quote(relation.name) + " LIMIT 100;"
    }

    static func tableDraft(_ relation: Relation, uri: String, password: String) throws -> String {
        let table = quote(relation.schema) + "." + quote(relation.name)
        return try withConnection(uri, password: password) { connection in
            guard let columns = try readableProjection(connection, table: table) else { return tableDraft(relation) }
            return "SELECT " + columns.map(quote).joined(separator: ", ") + " FROM " + table + " LIMIT 100;"
        }
    }

    static func referenceDrafts(_ relation: Relation, rowValues: String, uri: String, password: String = "",
                                column: String? = nil, cancellation: SQLCancellation? = nil) throws -> QueryResult {
        try withReadOperation(uri, password: password, cancellation: cancellation) { connection in
            try query(connection, """
                SELECT f.conname::text, tn.nspname::text || '.' || dst.relname::text,
                       CASE WHEN pg_catalog.bool_or(($3::jsonb ->> a.attname) IS NULL) THEN NULL
                            ELSE pg_catalog.format('SELECT * FROM %I.%I WHERE %s LIMIT 100;',
                                 tn.nspname, dst.relname,
                                 pg_catalog.string_agg(
                                     pg_catalog.format('%I = %L', b.attname, $3::jsonb ->> a.attname), ' AND ' ORDER BY part.position))
                       END AS draft_sql
                FROM pg_catalog.pg_constraint f
                JOIN pg_catalog.pg_class src ON src.oid = f.conrelid
                JOIN pg_catalog.pg_namespace sn ON sn.oid = src.relnamespace
                JOIN pg_catalog.pg_class dst ON dst.oid = f.confrelid
                JOIN pg_catalog.pg_namespace tn ON tn.oid = dst.relnamespace
                CROSS JOIN LATERAL ROWS FROM (pg_catalog.unnest(f.conkey), pg_catalog.unnest(f.confkey))
                    WITH ORDINALITY AS part(source_number, target_number, position)
                JOIN pg_catalog.pg_attribute a ON a.attrelid = src.oid AND a.attnum = part.source_number
                JOIN pg_catalog.pg_attribute b ON b.attrelid = dst.oid AND b.attnum = part.target_number
                WHERE f.contype = 'f' AND sn.nspname = $1 AND src.relname = $2
                  AND ($6 = '' OR src.oid::text = $6)
                  AND pg_catalog.has_schema_privilege(sn.oid, 'USAGE')
                  AND pg_catalog.has_table_privilege(src.oid, 'SELECT')
                  AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE')
                  AND pg_catalog.has_table_privilege(dst.oid, 'SELECT')
                GROUP BY f.oid, f.conname, tn.nspname, dst.relname
                HAVING NOT $4::boolean OR pg_catalog.bool_or(a.attname::text = $5)
                ORDER BY f.conname, f.oid
                LIMIT 101
                """, limit: 100, parameters: [relation.schema, relation.name, rowValues,
                                             column == nil ? "false" : "true", column ?? "", relation.objectID ?? ""],
                cancellation: cancellation)
        }
    }

    static func relationshipGraph(_ focus: Relation, wholeSchema: Bool, uri: String,
                                  password: String) throws -> RelationshipGraph {
        try withConnection(uri, password: password) { connection in
            let response = try query(connection, """
                SELECT f.conname::text,
                       sn.nspname::text, src.relname::text, src.relkind::text,
                       EXISTS (SELECT FROM pg_catalog.pg_index i WHERE i.indrelid = src.oid AND i.indisprimary),
                       tn.nspname::text, dst.relname::text, dst.relkind::text,
                       EXISTS (SELECT FROM pg_catalog.pg_index i WHERE i.indrelid = dst.oid AND i.indisprimary),
                       cols.source_columns, cols.target_columns, src.oid::text, dst.oid::text
                FROM pg_catalog.pg_constraint f
                JOIN pg_catalog.pg_class src ON src.oid = f.conrelid
                JOIN pg_catalog.pg_namespace sn ON sn.oid = src.relnamespace
                JOIN pg_catalog.pg_class dst ON dst.oid = f.confrelid
                JOIN pg_catalog.pg_namespace tn ON tn.oid = dst.relnamespace
                CROSS JOIN LATERAL (
                    SELECT pg_catalog.string_agg(pg_catalog.quote_ident(a.attname::text), ', ' ORDER BY part.position) AS source_columns,
                           pg_catalog.string_agg(pg_catalog.quote_ident(b.attname::text), ', ' ORDER BY part.position) AS target_columns
                    FROM ROWS FROM (pg_catalog.unnest(f.conkey), pg_catalog.unnest(f.confkey))
                         WITH ORDINALITY AS part(source_number, target_number, position)
                    JOIN pg_catalog.pg_attribute a ON a.attrelid = src.oid AND a.attnum = part.source_number
                    JOIN pg_catalog.pg_attribute b ON b.attrelid = dst.oid AND b.attnum = part.target_number
                ) cols
                WHERE f.contype = 'f' AND (NOT $3::boolean OR f.conparentid = 0)
                  AND ((sn.nspname = $1 AND ($3::boolean OR src.relname = $2))
                    OR (tn.nspname = $1 AND ($3::boolean OR dst.relname = $2)))
                  AND pg_catalog.has_schema_privilege(sn.oid, 'USAGE')
                  AND pg_catalog.has_schema_privilege(tn.oid, 'USAGE')
                  AND pg_catalog.has_table_privilege(src.oid, 'SELECT')
                  AND pg_catalog.has_table_privilege(dst.oid, 'SELECT')
                ORDER BY sn.nspname, src.relname, tn.nspname, dst.relname, f.conname, f.oid
                LIMIT 41
                """, limit: 40, parameters: [focus.schema, focus.name, wholeSchema ? "true" : "false"])
            let links = response.rows.map { row in
                ForeignKeyLink(name: row[0],
                               source: Relation(schema: row[1], name: row[2], kind: row[3], keyed: row[4] == "t", objectID: row[11]),
                               target: Relation(schema: row[5], name: row[6], kind: row[7], keyed: row[8] == "t", objectID: row[12]),
                               sourceColumns: row[9], targetColumns: row[10])
            }
            return RelationshipGraph(links: links, truncated: response.truncated)
        }
    }

    static func statement(for relation: Relation, section: RelationSection) -> String {
        func identifier(_ value: String) -> String {
            "\"" + value.replacingOccurrences(of: "\"", with: "\"\"") + "\""
        }
        let qualified = identifier(relation.schema) + "." + identifier(relation.name)
        // Escape PostgreSQL escape strings independently of standard_conforming_strings.
        let escaped = qualified.replacingOccurrences(of: "\\", with: "\\\\")
            .replacingOccurrences(of: "'", with: "''")
        let oid = "E'\(escaped)'::pg_catalog.regclass"
        switch section {
        case .rows:
            preconditionFailure("Use browse for paged table rows.")
        case .indexes:
            return """
                SELECT i.indexrelid::pg_catalog.regclass AS name, i.indisunique AS is_unique,
                       i.indisprimary AS primary_key, s.idx_scan AS scans,
                       pg_catalog.pg_get_indexdef(i.indexrelid) AS definition,
                       am.amname AS method, pg_catalog.pg_size_pretty(pg_catalog.pg_relation_size(i.indexrelid)) AS size,
                       s.idx_tup_read AS entries_read, i.indisvalid AS valid
                FROM pg_catalog.pg_index i
                JOIN pg_catalog.pg_class ix ON ix.oid = i.indexrelid
                JOIN pg_catalog.pg_am am ON am.oid = ix.relam
                LEFT JOIN pg_catalog.pg_stat_all_indexes s ON s.indexrelid = i.indexrelid
                WHERE i.indrelid = \(oid) AND pg_catalog.has_table_privilege(i.indrelid, 'SELECT')
                ORDER BY 1
                """
        case .columns:
            return """
                SELECT a.attname AS name, pg_catalog.format_type(a.atttypid, a.atttypmod) AS type,
                       a.attnotnull AS required, pg_catalog.pg_get_expr(d.adbin, d.adrelid) AS default_value,
                       pg_catalog.col_description(a.attrelid, a.attnum) AS description
                FROM pg_catalog.pg_attribute a
                LEFT JOIN pg_catalog.pg_attrdef d ON (d.adrelid, d.adnum) = (a.attrelid, a.attnum)
                WHERE a.attrelid = \(oid) AND a.attnum > 0 AND NOT a.attisdropped
                  AND pg_catalog.has_column_privilege(a.attrelid, a.attnum, 'SELECT')
                ORDER BY a.attnum
                """
        case .foreignKeys, .relationships:
            let whereClause = section == .foreignKeys ? "f.conrelid = \(oid)"
                : "(f.conrelid = \(oid) OR f.confrelid = \(oid))"
            return """
                SELECT f.conname AS constraint_name, f.conrelid::pg_catalog.regclass AS source,
                       f.confrelid::pg_catalog.regclass AS target, pg_catalog.pg_get_constraintdef(f.oid) AS definition
                FROM pg_catalog.pg_constraint f
                JOIN pg_catalog.pg_class src ON src.oid = f.conrelid
                JOIN pg_catalog.pg_class dst ON dst.oid = f.confrelid
                WHERE f.contype = 'f' AND \(whereClause)
                  AND pg_catalog.has_schema_privilege(src.relnamespace, 'USAGE')
                  AND pg_catalog.has_schema_privilege(dst.relnamespace, 'USAGE')
                  AND pg_catalog.has_table_privilege(src.oid, 'SELECT')
                  AND pg_catalog.has_table_privilege(dst.oid, 'SELECT')
                ORDER BY source, target, constraint_name
                """
        case .overview:
            return """
                WITH RECURSIVE tree AS (
                    SELECT oid, relkind FROM pg_catalog.pg_class WHERE oid = \(oid)
                    UNION ALL
                    SELECT child.oid, child.relkind FROM tree
                    JOIN pg_catalog.pg_inherits i ON i.inhparent = tree.oid
                    JOIN pg_catalog.pg_class child ON child.oid = i.inhrelid WHERE tree.relkind = 'p'
                ), storage AS (
                    SELECT oid, relkind FROM tree WHERE relkind <> 'p'
                )
                SELECT pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_total_relation_size(storage.oid)), 0)) AS total_size,
                       pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_table_size(storage.oid)), 0)) AS table_size,
                       pg_catalog.pg_size_pretty(coalesce(sum(pg_catalog.pg_indexes_size(storage.oid)), 0)) AS index_size,
                       (SELECT count(*) FROM pg_catalog.pg_index i JOIN storage s ON s.oid = i.indrelid) AS indexes,
                       count(*) FILTER (WHERE storage.relkind IN ('r', 'm', 'f')) AS storage_relations,
                       sum(s.n_live_tup) AS estimated_live_rows, sum(s.n_dead_tup) AS estimated_dead_rows,
                       max(greatest(s.last_analyze, s.last_autoanalyze)) AS last_analyzed,
                       max(greatest(s.last_vacuum, s.last_autovacuum)) AS last_vacuumed
                FROM storage LEFT JOIN pg_catalog.pg_stat_all_tables s ON s.relid = storage.oid
                """
        }
    }

    static func check() throws {
        guard let uri = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_URL"] else {
            throw DatabaseError(message: "Set DBCOWBOY_TEST_URL to the disposable fixture URL.")
        }
        let marker = try read(uri, sql: "SELECT marker FROM public.dbcowboy_ci_fixture")
        guard marker.rows == [["71d11840-fd52-460a-871b-e4134b17c232"]] else {
            throw DatabaseError(message: "Write checks require the bundled disposable PostgreSQL fixture.")
        }
        let copy = try read(uri, sql: "SELECT '雪' AS label, NULL::text AS label, 'NULL' AS label_2")
        let clipboardFixture = QueryResult(columns: ["id", "note"], rows: [["1", "snow\t\"雪\""], ["2", "ignored"], ["3", "a\nb"]],
                                           nullColumns: [[], [1], []])
        guard clipboardFixture.clipboardTable(rows: [2, 1, 0]) == "id\tnote\r\n3\t\"a\nb\"\r\n2\tNULL\r\n1\t\"snow\t\"\"雪\"\"\"" else {
            throw DatabaseError(message: "The row clipboard table lost display order, SQL NULL, or escaped text.")
        }
        let exportRows = QueryResult(columns: ["id", "note"], rows: [["10", "NULL"], ["2", "NULL"], ["3", "Depot"]],
                                     nullColumns: [[], [1], []])
        let sqlNull = ResultGridOptions(filters: [1: "@NULL"]).projected(exportRows)
        let numericDisplay = ["10", "1x", "2", "1000000000000000000000000000000000000000002",
                              "1000000000000000000000000000000000000000001", "-1e99999", ".0001", "+1.0000e-4",
                              "-0", "NULL", "1e100000", "-0.0001", "-0.0001000000000000000000000000000000000001", "1e-100000"]
        var numericResult = QueryResult(columns: ["value"], rows: numericDisplay.map { [$0] })
        numericResult.nullColumns = numericDisplay.indices.map { $0 == 9 ? [0] : [] }
        let numericAscending = ResultGridOptions(sort: .init(column: 0, descending: false)).visibleRows(in: numericResult)
        let numericDescending = ResultGridOptions(sort: .init(column: 0, descending: true)).visibleRows(in: numericResult)
        guard numericAscending == [9, 5, 12, 11, 8, 13, 6, 7, 2, 0, 4, 3, 10, 1],
              numericDescending == [1, 10, 3, 4, 0, 2, 6, 7, 13, 8, 11, 12, 5, 9] else {
            throw DatabaseError(message: "Result grid lost exact decimal order, type grouping, or stable numeric ties.")
        }
        let textNull = ResultGridOptions(filters: [1: "=NULL"]).projected(exportRows)
        let sorted = ResultGridOptions(sort: .init(column: 0, descending: true)).projected(exportRows)
        guard sqlNull.rows == [["2", "NULL"]], sqlNull.isNull(row: 0, column: 1),
              textNull.rows == [["10", "NULL"]], !textNull.isNull(row: 0, column: 1),
              sorted.rows.map({ $0[0] }) == ["10", "3", "2"] else {
            throw DatabaseError(message: "Relational grid export did not preserve visible order and SQL NULL types.")
        }
        let row = try JSONSerialization.jsonObject(with: copy.json(row: 0)) as? [String: Any]
        let list = try JSONSerialization.jsonObject(with: copy.selectingRows([0]).json()) as? [[String: Any]]
        guard row?["label"] as? String == "雪", row?["label_2"] as? String == "NULL", row?["label_3"] is NSNull,
              list?.count == 1, list?.first?["label_3"] is NSNull else {
            throw DatabaseError(message: "JSON results lost a duplicate alias, SQL NULL, or literal NULL text.")
        }
        let facts = try Self.overview(uri, password: "")
        guard !facts.size.isEmpty, facts.tables != "0", facts.extensions != "0", !facts.version.isEmpty else {
            throw DatabaseError(message: "PostgreSQL overview did not describe the fixture database.")
        }
        let home = try homeSnapshot(uri, password: "")
        guard home.largest?.rows.count == 5, home.idle != nil, home.extensions?.rows.contains(where: { $0[0] == "plpgsql" }) == true else {
            throw DatabaseError(message: "Home insights did not load the expected table, index, and extension sections.")
        }
        let snapshots = QueryResult(columns: ["state", "wait_event_type"],
                                    rows: [["idle in transaction", ""], ["active", "Lock"], ["", ""]]).sessionCounts
        guard snapshots == (total: 3, active: 1, idle: 1, waiting: 1) else {
            throw DatabaseError(message: "Activity counts did not match the displayed session snapshot.")
        }
        let password = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_PROFILE_PASSWORD"] ?? ""
        let originalAddress = "postgresql://crew:fixture-secret@db.old.example/ledger?hostaddr=127.0.0.1&sslmode=verify-full&sslrootcert=%2Ftmp%2Ffixture.pem"
        var fields = try connectionFields(originalAddress)
        let unchanged = try connectionAddress(fields, preserving: originalAddress)
        fields.host = "db.new.example"
        fields.database = "team & notes"
        fields.user = "crew+new"
        let changed = try connectionAddress(fields, preserving: originalAddress)
        let edited = try connectionFields(changed)
        let remote = try connectionAddress(PostgresConnectionFields(host: "db.remote.example"), preserving: nil)
        let local = try connectionAddress(PostgresConnectionFields(), preserving: nil)
        let report = try probeConnection(uri, password: "")
        var missingDatabase = try connectionFields(uri)
        missingDatabase.database = "dbcowboy_missing_probe_fixture"
        let badAddress = try connectionAddress(missingDatabase, preserving: uri)
        do {
            _ = try probeConnection(badAddress, password: urlPassword(uri))
            throw DatabaseError(message: "Connection test accepted a missing database.")
        } catch let failure as ConnectionProbeFailure where failure.stage == .database &&
                    failure.details.contains(missingDatabase.database) {
            guard failure.summary.contains(failure.headline), failure.summary.contains(failure.advice),
                  !failure.summary.contains(failure.details),
                  failure.technicalReport == "\(failure.summary)\n\n\(failure.details)" else {
                throw DatabaseError(message: "The connection diagnosis did not keep its summary separate from raw driver details.")
            }
        }
        do {
            _ = try workspaceCatalogue(badAddress, password: urlPassword(uri))
            throw DatabaseError(message: "Opening the workspace accepted a missing database.")
        } catch let failure as ConnectionProbeFailure where failure.stage == .database &&
                    failure.details.contains(missingDatabase.database) {}
        var missingUser = try connectionFields(uri)
        missingUser.user = "dbcowboy_missing_probe_user"
        do {
            _ = try probeConnection(connectionAddress(missingUser, preserving: uri), password: "invalid-fixture-password")
            throw DatabaseError(message: "Connection test accepted an unknown database user.")
        } catch let failure as ConnectionProbeFailure where failure.stage == .signIn {}
        do {
            _ = try workspaceCatalogue(connectionAddress(missingUser, preserving: uri), password: "invalid-fixture-password")
            throw DatabaseError(message: "Opening the workspace accepted an unknown database user.")
        } catch let failure as ConnectionProbeFailure where failure.stage == .signIn {}
        var missingRoot = try connectionFields(uri)
        missingRoot.sslMode = "verify-full"
        missingRoot.rootCertificate = "/nonexistent/dbcowboy-probe-fixture-ca.crt"
        do {
            _ = try probeConnection(connectionAddress(missingRoot, preserving: uri), password: urlPassword(uri))
            throw DatabaseError(message: "Connection test accepted a missing root certificate.")
        } catch let failure as ConnectionProbeFailure where failure.stage == .encryption {}
        guard unchanged == (try savedAddress(originalAddress)),
              edited.host == fields.host, edited.database == fields.database, edited.user == fields.user,
              changed.contains("sslrootcert=%2Ftmp%2Ffixture.pem"), !changed.contains("hostaddr="),
              try urlPassword(changed).isEmpty,
              try connectionFields(remote).sslMode == "verify-full", try connectionFields(local).sslMode == "disable",
              report.hasPrefix("Connected as "), report.contains(" · PostgreSQL "), report.hasSuffix(" · TLS off") else {
            throw DatabaseError(message: "Connection editor lost TLS settings, URI escaping, or connection test details.")
        }
        fields.port = "66000"
        do {
            _ = try connectionAddress(fields, preserving: originalAddress)
            throw DatabaseError(message: "Connection editor accepted an invalid port.")
        } catch let error as DatabaseError where error.message.contains("1 to 65535") {}
        try checkConnectionImport()
        try SshTunnel.checkFixture(uri)
        try checkRestrictedDiscovery(uri)
        _ = try read(savedAddress(uri), sql: "SELECT 1", password: password)
        let suggestions = try completions(uri, password: "", prefix: "dest")
        guard try completions(uri, password: "", prefix: "ship", qualifier: "public")
                .contains(where: { $0.label == "public.shipments" && $0.insertion == "shipments" && $0.kind == "Relation" }),
              try completions(uri, password: "", prefix: "dest", qualifier: "shipments")
                .contains(where: { $0.label == "public.shipments.destination" && $0.insertion == "destination" }),
              try completions(uri, password: "", prefix: "dest", qualifier: "shipment_alias")
                .contains(where: { $0.label == "public.shipments.destination" && $0.insertion == "destination" }) else {
            throw DatabaseError(message: "Qualified SQL completion did not preserve schema, table, and alias prefixes.")
        }
        guard suggestions.contains(where: { $0.label == "public.shipments.destination" }) else {
            throw DatabaseError(message: "PostgreSQL completion catalogue omitted a visible column.")
        }
        let formatted = try read(uri, sql: SQLLanguage.format("select 'a'\n'b' as value"))
        guard formatted.rows == [["ab"]] else {
            throw DatabaseError(message: "Formatting changed the meaning of the SQL fixture.")
        }
        let batch = try readBatch(uri, statements: ["SELECT generate_series(1, 2003)", "SELECT 7"], password: "")
        let diagnosticSQL = "SELECT 1;SELECT '雪🙂', missing_fixture_column"
        do {
            _ = try readBatch(uri, statements: SQLLanguage.statements(diagnosticSQL), password: "", cancellation: SQLCancellation())
            throw DatabaseError(message: "An invalid SQL batch unexpectedly succeeded.")
        } catch let error as DatabaseError where error.statement == 1 {
            let ranges = SQLLanguage.statementRanges(diagnosticSQL)
            guard error.position == 14,
                  let mark = SQLLanguage.errorSelection(in: diagnosticSQL, range: ranges[1], position: error.position ?? 0),
                  (diagnosticSQL as NSString).substring(with: mark) == "m" else {
                throw DatabaseError(message: "PostgreSQL's Unicode error position did not map to the failing statement.")
            }
        }
        guard batch.count == 2, batch[0].truncated, batch[0].rows.count == 2_000, batch[1].rows == [["7"]] else {
            throw DatabaseError(message: "Read-only statement batch lost a result set.")
        }
        let preview = try readBatch(uri, statements: ["SELECT generate_series(1, 2003)"], password: "",
                                    cancellation: SQLCancellation(), stopAtPreview: true)
        guard preview.count == 1, preview[0].truncated, preview[0].rows.count == 2_000 else {
            throw DatabaseError(message: "Cancellable single-statement execution lost the result preview limit.")
        }
        do {
            _ = try readBatch(uri, statements: ["SET TRANSACTION READ WRITE", "SELECT 7"], password: "")
            throw DatabaseError(message: "A statement batch changed the read-only transaction.")
        } catch let error as DatabaseError where error.message.contains("Remaining statements were not run") {}
        let writeFixture = "public.dbcowboy_sql_write_check"
        let createFixture = "CREATE TABLE \(writeFixture)(id integer PRIMARY KEY)"
        do {
            _ = try writeBatch(uri, statements: [createFixture, "SELECT 1 / 0"], password: "")
            throw DatabaseError(message: "A failed SQL write batch unexpectedly committed.")
        } catch let error as DatabaseError where error.message.contains("division by zero") {}
        guard try read(uri, sql: "SELECT to_regclass('\(writeFixture)') IS NULL").rows == [["t"]] else {
            throw DatabaseError(message: "A failed SQL write batch left its table behind.")
        }
        let wrote = try writeBatch(uri, statements: [createFixture,
            "INSERT INTO \(writeFixture) SELECT generate_series(1, 2003) RETURNING id"], password: "")
        guard wrote.count == 2, wrote[1].committed, wrote[1].affected == 2003, wrote[1].truncated, wrote[1].rows.count == 2_000,
            try read(uri, sql: "SELECT count(*) FROM \(writeFixture)").rows == [["2003"]] else {
            throw DatabaseError(message: "Write results or committed rows did not match the SQL fixture.")
        }
        _ = try writeBatch(uri, statements: ["DROP TABLE \(writeFixture)"], password: "")
        let ruleBatch = try writeBatch(uri, statements: SQLLanguage.statements("""
            CREATE TEMP TABLE editor_rule_probe (value integer) ON COMMIT DROP;
            CREATE RULE probe AS ON INSERT TO editor_rule_probe DO INSTEAD
                (NOTIFY editor_rule_probe; NOTIFY editor_rule_probe_alt);
            SELECT 7;
            """), password: "")
        guard ruleBatch.count == 3, ruleBatch.last?.rows == [["7"]] else {
            throw DatabaseError(message: "A rule with multiple actions did not run as a single SQL statement.")
        }
        let cancellation = SQLCancellation()
        let finished = DispatchSemaphore(value: 0)
        let interrupted = DispatchSemaphore(value: 0)
        DispatchQueue.global().async {
            defer { finished.signal() }
            do {
                _ = try writeBatch(uri, statements: [createFixture, "SELECT pg_catalog.pg_sleep(8)"],
                                   password: "", cancellation: cancellation)
            } catch let error as DatabaseError where error.message.contains("SQL run cancelled") {
                interrupted.signal()
            } catch {}
        }
        func waitUntilActive(_ token: SQLCancellation, statement: String = "pg_sleep", wait: String = "") throws -> Bool {
            try withConnection(uri, password: "") { observer in
                for _ in 0..<100 {
                    let state = try query(observer, """
                        SELECT FROM pg_catalog.pg_stat_activity
                        WHERE state = 'active' AND pg_catalog.starts_with(query, $1)
                          AND pg_catalog.strpos(query, $2) > 0 AND ($3 = '' OR wait_event_type = $3)
                        """, parameters: [token.prefix, statement, wait])
                    if !state.rows.isEmpty { return true }
                    Thread.sleep(forTimeInterval: 0.025)
                    _ = try query(observer, "SELECT pg_catalog.pg_stat_clear_snapshot()")
                }
                return false
            }
        }
        guard try waitUntilActive(cancellation), cancellation.request(), try cancel(cancellation, uri: uri, password: ""),
              finished.wait(timeout: .now() + 3) == .success, interrupted.wait(timeout: .now()) == .success,
              try read(uri, sql: "SELECT pg_catalog.to_regclass('\(writeFixture)') IS NULL").rows == [["t"]] else {
            throw DatabaseError(message: "SQL cancellation did not interrupt the active statement and roll back its preceding write.")
        }
        let readCancellation = SQLCancellation(kind: .read)
        let readFinished = DispatchSemaphore(value: 0)
        let readInterrupted = DispatchSemaphore(value: 0)
        DispatchQueue.global().async {
            defer { readFinished.signal() }
            do {
                _ = try read(uri, sql: "SELECT pg_catalog.pg_sleep(8)", cancellation: readCancellation)
            } catch let error as DatabaseError where error.message == "PostgreSQL read cancelled." {
                readInterrupted.signal()
            } catch {}
        }
        guard try waitUntilActive(readCancellation), readCancellation.request(), try cancel(readCancellation, uri: uri, password: ""),
              readFinished.wait(timeout: .now() + 3) == .success, readInterrupted.wait(timeout: .now()) == .success else {
            throw DatabaseError(message: "PostgreSQL read cancellation did not interrupt the active statement.")
        }
        let lockedFixture = "public.dbcowboy_sql_write_lock_check"
        _ = try writeBatch(uri, statements: [createFixture, "CREATE TABLE \(lockedFixture) (LIKE \(writeFixture))"], password: "")
        let changes = [RowChange(relation: Relation(schema: "public", name: "dbcowboy_sql_write_check"), kind: .insert, values: #"{"id":1}"#),
                       RowChange(relation: Relation(schema: "public", name: "dbcowboy_sql_write_lock_check"), kind: .insert, values: #"{"id":2}"#)]
        let holder = SQLCancellation()
        let holdingFinished = DispatchSemaphore(value: 0)
        DispatchQueue.global().async {
            defer { holdingFinished.signal() }
            _ = try? writeBatch(uri, statements: ["LOCK TABLE \(lockedFixture) IN ACCESS EXCLUSIVE MODE", "SELECT pg_catalog.pg_sleep(8)"],
                                password: "", cancellation: holder)
        }
        guard try waitUntilActive(holder) else { throw DatabaseError(message: "Could not acquire the staged-write fixture lock.") }
        let stagedCancel = SQLCancellation(kind: .stagedChanges)
        let applyFinished = DispatchSemaphore(value: 0)
        let applyInterrupted = DispatchSemaphore(value: 0)
        DispatchQueue.global().async {
            defer { applyFinished.signal() }
            do {
                try apply(changes, uri: uri, password: "", cancellation: stagedCancel)
            } catch let error as DatabaseError where error.message.hasPrefix("Staged changes cancelled.") {
                applyInterrupted.signal()
            } catch {}
        }
        guard try waitUntilActive(stagedCancel, statement: "dbcowboy_sql_write_lock_check", wait: "Lock"),
              stagedCancel.request(), try cancel(stagedCancel, uri: uri, password: ""),
              applyFinished.wait(timeout: .now() + 3) == .success, applyInterrupted.wait(timeout: .now()) == .success,
              try read(uri, sql: "SELECT count(*) FROM \(writeFixture)").rows == [["0"]] else {
            throw DatabaseError(message: "Cancelling a lock wait did not roll back the staged batch.")
        }
        guard holder.request(), try cancel(holder, uri: uri, password: ""),
              holdingFinished.wait(timeout: .now() + 3) == .success else {
            throw DatabaseError(message: "Could not release the staged-write fixture lock.")
        }
        let retry = SQLCancellation(kind: .stagedChanges)
        let sealed = DispatchSemaphore(value: 0)
        try apply(changes, uri: uri, password: "", cancellation: retry) {
            if !retry.request() { sealed.signal() }
        }
        guard sealed.wait(timeout: .now()) == .success,
              try read(uri, sql: "SELECT count(*) FROM \(writeFixture)").rows == [["1"]],
              try read(uri, sql: "SELECT count(*) FROM \(lockedFixture)").rows == [["1"]] else {
            throw DatabaseError(message: "The retried staged batch was not sealed before commit or did not persist both changes.")
        }
        _ = try writeBatch(uri, statements: ["DROP TABLE \(writeFixture)", "DROP TABLE \(lockedFixture)"], password: "")
        let install = try requirePlan(.install, name: "hstore", uri: uri)
        _ = try writeBatch(uri, statements: ["""
            CREATE FUNCTION public.dbcowboy_pause_extension_check() RETURNS event_trigger LANGUAGE plpgsql
            AS $$ BEGIN PERFORM pg_catalog.pg_sleep(8); END; $$
            """, "CREATE EVENT TRIGGER dbcowboy_pause_extension_check ON ddl_command_end WHEN TAG IN ('CREATE EXTENSION') " +
                "EXECUTE FUNCTION public.dbcowboy_pause_extension_check()"], password: "")
        let extensionCancel = SQLCancellation(kind: .extensionChange)
        let installFinished = DispatchSemaphore(value: 0)
        let installInterrupted = DispatchSemaphore(value: 0)
        DispatchQueue.global().async {
            defer { installFinished.signal() }
            do {
                try applyExtension(install, uri: uri, password: "", cancellation: extensionCancel)
            } catch let error as DatabaseError where error.message.hasPrefix("Extension change cancelled.") {
                installInterrupted.signal()
            } catch {}
        }
        guard try waitUntilActive(extensionCancel, statement: "CREATE EXTENSION", wait: "Timeout"),
              extensionCancel.request(), try cancel(extensionCancel, uri: uri, password: ""),
              installFinished.wait(timeout: .now() + 3) == .success, installInterrupted.wait(timeout: .now()) == .success,
              try read(uri, sql: "SELECT count(*) FROM pg_catalog.pg_extension WHERE extname = 'hstore'").rows == [["0"]] else {
            throw DatabaseError(message: "Cancelling extension installation did not roll back its PostgreSQL objects.")
        }
        _ = try writeBatch(uri, statements: ["DROP EVENT TRIGGER dbcowboy_pause_extension_check",
                                              "DROP FUNCTION public.dbcowboy_pause_extension_check()"], password: "")
        let mode = try read(uri, sql: "SELECT current_setting('transaction_read_only')")
        let relation = Relation(schema: "public", name: "shipments")
        let rows = try browse(relation, uri: uri)
        let checkpoints = Relation(schema: "public", name: "route_checkpoints")
        let firstPage = try browse(checkpoints, uri: uri)
        let secondPage = try browse(checkpoints, page: 1, uri: uri)
        guard firstPage.truncated, firstPage.rows.count == 250, firstPage.snapshots.count == 250,
              firstPage.rows.first == ["1", "1"], firstPage.rows.last == ["50", "3"],
              !secondPage.truncated, secondPage.rows.count == 50, secondPage.snapshots.count == 50,
              secondPage.rows.first == ["51", "3"], secondPage.rows.last == ["100", "3"] else {
            throw DatabaseError(message: "Table pages did not preserve composite primary-key order and row snapshots.")
        }
        let gridResult = try read(uri, sql: """
            SELECT * FROM (VALUES ('10', 'NULL'), ('2', NULL), ('3', 'Ångström'), ('2.00', 'Depot')) AS x(id, note)
            """)
        var grid = ResultGridOptions(sort: .init(column: 0, descending: false))
        guard grid.visibleRows(in: gridResult) == [1, 3, 2, 0] else {
            throw DatabaseError(message: "Result sorting did not preserve numeric ordering and tied row identity.")
        }
        grid.filters[1] = "@NULL"
        let nullRows = gridResult.selectingRows(grid.visibleRows(in: gridResult))
        grid.filters[1] = "=NULL"
        let literalRows = gridResult.selectingRows(grid.visibleRows(in: gridResult))
        grid = ResultGridOptions(search: "ång")
        guard nullRows.rows == [["2", "NULL"]], nullRows.isNull(row: 0, column: 1),
              literalRows.rows == [["10", "NULL"]], !literalRows.isNull(row: 0, column: 1),
              grid.visibleRows(in: gridResult) == [2],
              secondPage.selectingRows([49, 0]).snapshots == [secondPage.snapshots[49], secondPage.snapshots[0]] else {
            throw DatabaseError(message: "Result filtering lost SQL NULL, Unicode search, or row snapshot identity.")
        }
        let keys = try read(uri, sql: statement(for: relation, section: .foreignKeys))
        let large = try read(uri, sql: largestTables)
        let idle = try read(uri, sql: idleIndexes)
        guard large.rows.contains(where: { $0[1] == "shipments" }),
              idle.rows.contains(where: { $0[2] == "shipment_destination_idx" }),
              !idle.rows.contains(where: { $0[2] == "shipments_pkey" }) else {
            throw DatabaseError(message: "Database activity omitted readable storage or misclassified a constraint index.")
        }
        let partitionOverview = try read(uri, sql: statement(for: Relation(schema: "public", name: "shipment_archive", kind: "p"),
                                                             section: .overview))
        guard let partitions = partitionOverview.rows.first, partitions[3] == "2", partitions[4] == "2" else {
            throw DatabaseError(message: "The table overview did not include nested leaf partitions.")
        }
        let related = try read(uri, sql: statement(for: Relation(schema: "public", name: "depots"), section: .relationships))
        let index = try read(uri, sql: statement(for: relation, section: .indexes))
        let plan = try readBatch(uri, statements: [
            "EXPLAIN (VERBOSE, FORMAT JSON) SELECT s.id, g.n FROM public.shipments s CROSS JOIN generate_series(1,2) g(n)"
        ], password: "")
        let outline = PostgresPlan(raw: plan.first?.rows.first?.first ?? "")
        guard let root = outline.roots.first, root.children?.count == 2, root.rows != nil, root.cost != nil,
              !root.details.contains("\"Plans\""),
              PostgresPlan(raw: #"[{"Plan":{"Node Type":"Broken","Plans":null}}]"#).roots.isEmpty else {
            throw DatabaseError(message: "PostgreSQL EXPLAIN outline lost the plan hierarchy or accepted malformed children.")
        }
        let catalog = try extensionInventory(uri, password: "")
        let vectors = try withConnection(uri, password: "") { try query($0, vectorColumns, parameters: ["false"]) }
        _ = try read(uri, sql: sessions)
        guard let graphFocus = try visibleRelation(.init(schema: "public", name: "route_assignments", section: .rows), uri: uri) else {
            throw DatabaseError(message: "Missing relationship graph fixture.")
        }
        let previous = RelationBookmark(schema: "routes.archive", name: "route.zone", section: .columns)
        let missing = RelationBookmark(schema: "routes.archive", name: "missing.route.zone", section: .rows)
        let shortCatalog = try read(uri, sql: catalogue, limit: 1)
        guard let previousRelation = try visibleRelation(previous, uri: uri), previousRelation.objectID != nil,
              !shortCatalog.rows.contains(where: { $0[0] == previous.schema && $0[1] == previous.name }),
              try visibleRelation(missing, uri: uri) == nil else {
            throw DatabaseError(message: "Saved table lookup lost a qualified identifier beyond the catalogue preview.")
        }
        let missingRelation = Relation(schema: missing.schema, name: missing.name)
        let workspace = try workspaceCatalogue(uri, password: "", keeping: [previousRelation, missingRelation, previousRelation], limit: 1)
        let refreshed = workspace.catalogue
        guard refreshed.truncated, refreshed.rows.map(catalogueRelation) == shortCatalog.rows.map(catalogueRelation) + [previousRelation],
              refreshed.nullColumns.count == refreshed.rows.count else {
            throw DatabaseError(message: "Schema refresh lost a visible table outside the catalogue preview.")
        }
        let destinations = ExtensionInsight.destinations(for: workspace.installed)
        let mapped = ExtensionInsight.destinations(for: ["vector", "vectorscale", "postgres_fdw", "file_fdw", "plpgsql"])
        guard workspace.installed.contains("plpgsql"), !destinations.contains(where: { $0.name == "plpgsql" }),
              mapped.map(\.name) == ["file_fdw", "postgres_fdw", "vector"] else {
            throw DatabaseError(message: "Installed extension navigation omitted a supported tool or produced a duplicate.")
        }
        let graph = try relationshipGraph(graphFocus, wholeSchema: false, uri: uri, password: "")
        let schemaGraph = try relationshipGraph(graphFocus, wholeSchema: true, uri: uri, password: "")
        guard !graph.truncated, graph.links.count == 3,
              graph.links.contains(where: { $0.source == graphFocus && $0.target == graphFocus }),
              graph.links.contains(where: { $0.source.name == "route_audit" && !$0.source.keyed && $0.target == graphFocus }),
              graph.links.contains(where: {
                  $0.name == "route_zone_fk" && $0.source == graphFocus &&
                  $0.target == previousRelation &&
                  $0.sourceColumns == "\"Zone A\", zone_b" && $0.targetColumns == "a, b"
              }),
              schemaGraph.links.contains(where: { $0.name == "shipment_depot" }) else {
            throw DatabaseError(message: "Foreign key graph lost relation identity, direction or column order.")
        }
        let assignment = try browse(graphFocus, uri: uri)
        let keyDrafts = try referenceDrafts(graphFocus, rowValues: assignment.rowTextValues(0), uri: uri)
        let cellDrafts = try referenceDrafts(graphFocus, rowValues: assignment.rowTextValues(0), uri: uri, column: "Zone A")
        let unrelatedCell = try referenceDrafts(graphFocus, rowValues: assignment.rowTextValues(0), uri: uri, column: "id")
        guard keyDrafts.rows.first?.first == "previous_assignment_fk", keyDrafts.isNull(row: 0, column: 2),
              keyDrafts.rows.last?[2].contains("a = '2' AND b = '7'") == true,
              cellDrafts.rows == keyDrafts.rows.suffix(1).map({ $0 }), unrelatedCell.rows.isEmpty,
              let zoneDraft = keyDrafts.rows.last?[2], try read(uri, sql: zoneDraft).rows == [["2", "7"]] else {
            throw DatabaseError(message: "Foreign-key drafts changed composite column order or included a NULL key.")
        }
        var staleAssignment = graphFocus
        staleAssignment.objectID = previousRelation.objectID
        guard staleAssignment.objectID != nil, staleAssignment.objectID != graphFocus.objectID,
              try referenceDrafts(staleAssignment, rowValues: assignment.rowTextValues(0), uri: uri).rows.isEmpty else {
            throw DatabaseError(message: "A foreign-key lookup reused a row from a different table object.")
        }
        let labels = Relation(schema: "public", name: "route_labels")
        let labelData = try browse(labels, uri: uri)
        let lookupDrafts = try referenceDrafts(labels, rowValues: labelData.rowTextValues(0), uri: uri)
        let missingDrafts = try referenceDrafts(labels, rowValues: labelData.rowTextValues(1), uri: uri)
        guard let labelSQL = lookupDrafts.rows.first?[2],
              try read(uri, sql: labelSQL).rows == [[labelData.rows[0][1]]],
              missingDrafts.isNull(row: 0, column: 2) else {
            throw DatabaseError(message: "Foreign-key lookup did not preserve escaped array key text.")
        }
        guard mode.rows == [["on"]], rows.rows.count == 3,
              keys.rows.first?.first == "shipment_depot", related.rows == keys.rows,
              index.columns.contains("scans"), !outline.roots.isEmpty,
              catalog.contains(where: { $0.name == "plpgsql" }),
              vectors.columns.contains("dimensions") else {
            throw DatabaseError(message: "Unexpected fixture result.")
        }
        try checkWrites(uri, relation: relation)
        try checkRowEditor(uri)
        try checkExtensionManagement(uri)
        if ProcessInfo.processInfo.environment["DBCOWBOY_TEST_INSIGHTS"] == "1" {
            _ = try writeBatch(uri, statements: ["CREATE EXTENSION file_fdw"], password: "")
            defer { _ = try? writeBatch(uri, statements: ["DROP EXTENSION IF EXISTS file_fdw"], password: "") }
            let foreignData = try refreshExtensionInsight("file_fdw", section: 0, uri: uri, password: "", first: "", second: "")
            _ = try writeBatch(uri, statements: ["DROP EXTENSION file_fdw"], password: "")
            let afterRemoval = try refreshExtensionInsight("file_fdw", section: 0, uri: uri, password: "", first: "", second: "")
            guard foreignData.installed.contains("file_fdw"), try foreignData.result?.get().columns.isEmpty == false,
                  !afterRemoval.installed.contains("file_fdw"), afterRemoval.result == nil else {
                throw DatabaseError(message: "Refreshing an extension view did not detect its removal.")
            }
            let similarity = try extensionInsight("pg_trgm", section: 0, uri: uri, password: "", first: "PostgreSQL", second: "PostgreSQL")
            let settings = try extensionSettings("pg_stat_statements", uri: uri, password: "")
            guard settings.rows.contains(where: { $0[0] == "pg_stat_statements.track" }) else {
                throw DatabaseError(message: "The extension settings did not expose the preloaded extension parameter.")
            }
            let stats = try extensionInsight("pg_stat_statements", section: 0, uri: uri, password: "")
            let cache = try extensionInsight("pg_buffercache", section: 1, uri: uri, password: "")
            let relations = try extensionInsight("pg_buffercache", section: 0, uri: uri, password: "")
            let servers = try extensionInsight("postgres_fdw", section: 0, uri: uri, password: "")
            let tables = try extensionInsight("postgres_fdw", section: 1, uri: uri, password: "")
            let statementBars = ExtensionInsight.page(for: "pg_stat_statements")?.sections.first?.chart?.bars(stats.rows)
            let cacheBars = ExtensionInsight.page(for: "pg_buffercache")?.sections.first?.chart?.bars(relations.rows)
            guard let tokens = similarity.rows.first, tokens[0] == "1", tokens[4].contains("pos"), Int(tokens[6]) ?? 0 > 0,
                  stats.columns.contains("cache_hit_percent"), !stats.rows.isEmpty,
                  let buffers = cache.rows.first?.first, Int(buffers) ?? 0 > 0, !relations.rows.isEmpty,
                  statementBars?.first?.display.hasSuffix(" ms") == true,
                  cacheBars?.first?.display == relations.rows.first?[5],
                  servers.rows.contains(where: { $0[0] == "cowboy_fixture_remote" && $0[1].contains("host=unused.example") && $0[2] == "1" }),
                  tables.rows.contains(where: { $0[1] == "cowboy_fixture_foreign" }),
                  !(servers.csv + tables.csv).contains("fixture-mapping-secret") else {
                throw DatabaseError(message: "The extension workbench did not return the expected fixture data.")
            }
        }
        if ProcessInfo.processInfo.environment["DBCOWBOY_TEST_SPATIAL"] == "1" {
            let layers = try extensionInsight("postgis", section: 0, uri: uri, password: "").rows
                .filter { $0[1] == "cowboy_fixture_spatial" }
            guard let planar = layers.first(where: { $0[2] == "planar" }),
                  let geodesic = layers.first(where: { $0[2] == "geodesic" }),
                  try spatialSample(planar, uri: uri, password: "").rows == [["2", "2"]],
                  try spatialSample(geodesic, uri: uri, password: "").rows == [["10", "20"]] else {
                throw DatabaseError(message: "PostGIS did not return both expected sample centroids.")
            }
        }
        if ProcessInfo.processInfo.environment["DBCOWBOY_TEST_SCHEDULED"] == "1" {
            let jobs = try extensionInsight("pg_cron", section: 0, uri: uri, password: "")
            let runs = try extensionInsight("pg_cron", section: 1, uri: uri, password: "")
            let partitions = try extensionInsight("pg_partman", section: 0, uri: uri, password: "")
            let graphs = try extensionInsight("age", section: 0, uri: uri, password: "")
            guard jobs.rows.contains(where: { $0[1] == "cowboy fixture" && $0[5] == "f" }),
                  runs.rows.contains(where: { $0[2] == "failed" && $0[7] == "fixture failure" }),
                  partitions.rows.contains(where: { $0[0] == "public.cowboy_fixture_partitioned" && (Int($0[5]) ?? 0) > 0 }),
                  graphs.rows.contains(["cowboy_fixture_graph", "Depot", "ROUTES_TO"]) else {
                throw DatabaseError(message: "Scheduled jobs, partitions, or graph fixture rows were missing.")
            }
        }
        if let timescale = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_TIMESCALE_URL"] {
            let hypertables = try extensionInsight("timescaledb", section: 0, uri: timescale, password: "")
            let jobs = try extensionInsight("timescaledb", section: 1, uri: timescale, password: "")
            guard hypertables.rows.contains(where: { $0[1] == "cowboy_fixture_hypertable" && $0[2] == "1" }),
                  jobs.rows.contains(where: { $0[1] == "cowboy_fixture_job" && $0[4] == "f" }) else {
                throw DatabaseError(message: "TimescaleDB did not report the fixture hypertable and paused job.")
            }
        }
        if let citus = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_CITUS_URL"] {
            let nodes = try extensionInsight("citus", section: 0, uri: citus, password: "")
            let tables = try extensionInsight("citus", section: 1, uri: citus, password: "")
            guard nodes.rows.contains(where: { $0[2] == "coordinator" }),
                  tables.rows.contains(where: { $0[0].hasSuffix("cowboy_fixture_citus") && $0[1] == "local" }) else {
                throw DatabaseError(message: "Citus did not report the fixture coordinator and managed table.")
            }
        }
        if let pgmq = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_QUEUE_URL"] {
            let queues = try extensionInsight("pgmq", section: 0, uri: pgmq, password: "")
            guard queues.rows.contains(where: { $0[0] == "cowboy_fixture_queue" && $0[1] == "2" && $0[4] == "1" && $0[5] == "1" }) else {
                throw DatabaseError(message: "PGMQ did not report the fixture queue’s visible and in-flight messages.")
            }
        }
        if ProcessInfo.processInfo.environment["DBCOWBOY_TEST_VECTOR"] == "1" {
            let draftCatalogue = try vectorInventory(uri, password: "")
            let columns = draftCatalogue.filter { $0.table == "dbcowboy_vector_lab" }
            let footprint = try extensionFootprint("vector", uri: uri, password: "")
            let settings = try extensionSettings("vector", uri: uri, password: "")
            // pgvector 1.0 reports -1 for ivfflat.probes: it picks the number from the index.
            guard ["hnsw.ef_search", "ivfflat.probes"].allSatisfy({ name in
                settings.rows.contains(where: { $0[0] == name && (Int($0[1]) ?? 0) != 0 })
            }) else {
                throw DatabaseError(message: "The vector tuning defaults were absent from the diagnostic session.")
            }
            guard footprint.counts.rows.contains(where: { $0[0] == "Types" && (Int($0[1]) ?? 0) > 0 }),
                  footprint.columns.rows.contains(where: { $0[0] == "public.dbcowboy_extension_array" && $0[1] == "embeddings" && $0[2].hasSuffix("[]") }),
                  footprint.indexes.rows.contains(where: {
                      $0[1] == "dbcowboy_vector_ann_cosine" && $0[2] == "hnsw" && (Int64($0[4]) ?? 0) > 0 &&
                      $0[5] == "cowboy_vector.vector_cosine_ops" && $0[6] == "Default" && $0[7] == "Valid" && Int64($0[8]) != nil
                  }) else {
                throw DatabaseError(message: "The extension footprint lost object counts, array columns, or index dependencies.")
            }
            guard let full = columns.first(where: { $0.storage == "vector" }),
                  let half = columns.first(where: { $0.storage == "halfvec" }),
                  full.typeSchema == "cowboy_vector" else {
                throw DatabaseError(message: "Vector fixture columns were omitted from the inventory.")
            }
            guard half.canDraftIndex, draftCatalogue.first(where: { $0.table == "dbcowboy_vector_readonly" })?.canDraftIndex == false else {
                throw DatabaseError(message: "Vector index drafting was not gated by relation kind and HNSW availability.")
            }
            let draftColumns = try vectorInventory(uri, password: "", includeSparse: true)
            guard let sparse = draftColumns.first(where: { $0.table == "dbcowboy_sparse_vector_draft" }),
                  sparse.canDraftIndex, !sparse.canExplore, sparse.dimensions == "5000",
                  draftCatalogue.allSatisfy(\.canExplore) else {
                throw DatabaseError(message: "Sparse vector drafting was absent or exposed to dense exploration.")
            }
            try checkVectorDrafts(uri, column: half, sparse: sparse)
            let sample = try vectorInspect(full, scope: "", search: "", uri: uri, password: "")
            guard sample.coverage.rows == [["6", "5", "1"]], sample.scopes.count == 2,
                  let anchor = sample.rows.rows.first, anchor[0] == "Anchor" else {
                throw DatabaseError(message: "Vector fixture coverage or scope is incorrect.")
            }
            let metadata = VectorColorGroups(rows: sample.rows.rows)
            let grouping = metadata.fields["row:model_revision"]
            guard grouping?.values == ["r1", nil], grouping?.rowGroups == [0, 0, 1, 0, 0],
                  metadata.metadata[0]["row:label"]?.displayText == "Anchor",
                  metadata.metadata[2]["row:model_revision"]?.displayText == "SQL NULL" else {
                throw DatabaseError(message: "Vector metadata lost a readable value or its real SQL NULL.")
            }
            let health = try vectorHealth(full, scope: "", uri: uri, password: "")
            guard health.totals.rows == 6, health.totals.missing == 1, health.zeroCount == 1,
                  health.sampleCount == 5, health.norms == 0...1, health.dimensions == [2: 1, 3: 4],
                  health.spaces.first?.counts.rows == 5 && health.spaces.first?.counts.missing == 1 else {
                throw DatabaseError(message: "Vector column health omitted totals, missing groups, zero vectors, norms, or dimensions.")
            }
            let cosine = try vectorNeighbors(full, scope: anchor[2], search: "", seed: anchor[1],
                                            metric: .cosine, uri: uri, password: "")
            let pasted = try vectorNeighbors(full, scope: anchor[2], search: "", seed: "  [ 1, 0, 0 ]  ",
                                            metric: .cosine, uri: uri, password: "")
            let l2 = try vectorNeighbors(half, scope: anchor[2], search: "near", seed: anchor[1],
                                        metric: .l2, uri: uri, password: "")
            guard cosine.rows.map({ $0[0] }) == ["Anchor", "Near"], pasted.rows == cosine.rows,
                  l2.rows.map({ $0[0] }) == ["Near"] else {
                throw DatabaseError(message: "Vector fixture neighbors crossed dimensions or embedding spaces.")
            }
            let ranked = vectorNeighborSample(cosine)
            guard ranked.columns.last == "distance", ranked.rows.first?[1] == anchor[1],
                  ranked.rows.first?[6] == "0", VectorLens(rows: ranked.rows, anchor: 0).points.count == 2,
                  VectorColorGroups(rows: ranked.rows).metadata.first?["row:label"]?.displayText == "Anchor" else {
                throw DatabaseError(message: "Ranked neighbor previews lost their projection, metadata, or original distance.")
            }
            let rankedSearch = VectorRankedSearch(seed: VectorBookmark(columns: sample.primaryKey, key: anchor[3]),
                scope: anchor[2], filter: "", metric: .cosine)
            var rankedView = VectorInvestigation(name: "Ranked neighbors", source: full.id, scope: anchor[2],
                filter: "Other model", display: "PCA atlas", metric: VectorMetric.l2.rawValue,
                focus: VectorBookmark(columns: sample.primaryKey, key: ranked.rows[1][3]),
                pin: VectorBookmark(columns: sample.primaryKey, key: anchor[3]), rankedSearch: rankedSearch)
            let restoredRanked = try vectorInspect(full, scope: rankedView.scope, search: rankedView.filter, uri: uri,
                password: "", restore: rankedView)
            guard restoredRanked.ranked, restoredRanked.rows.rows == ranked.rows,
                  restoredRanked.restoredFocus == ranked.rows[1][3], restoredRanked.restoredPin == anchor[3] else {
                throw DatabaseError(message: "Saved ranked investigation changed the original search, focus, or pin.")
            }
            rankedView.rankedSearch = VectorRankedSearch(seed: VectorBookmark(columns: sample.primaryKey, key: "[999999]"),
                scope: anchor[2], filter: "", metric: .cosine)
            let expiredRanked = try vectorInspect(full, scope: rankedView.scope, search: "Anchor", uri: uri, password: "", restore: rankedView)
            guard !expiredRanked.ranked, expiredRanked.notice.contains("saved search seed is unavailable") else {
                throw DatabaseError(message: "An unavailable ranked seed did not fall back safely.")
            }
            let fallback = try vectorSearchQuality(full, anchor: anchor, search: "", metric: .cosine, uri: uri, password: "")
            guard !fallback.planned.approximate, fallback.exact.rows.count == 2, fallback.shared == 2 else {
                throw DatabaseError(message: "The vector experiment mislabeled an exact-only plan.")
            }
            var stale = anchor
            stale[3] = "[99999]"
            do {
                _ = try vectorSearchQuality(full, anchor: stale, search: "", metric: .cosine, uri: uri, password: "")
                throw DatabaseError(message: "The vector experiment accepted a stale anchor.")
            } catch let error as DatabaseError where error.message.contains("An anchor changed") {}
            let inventory = try vectorInventory(uri, password: "")
            guard let ann = inventory.first(where: { $0.table == "dbcowboy_vector_ann" }),
                  let pipeline = inventory.first(where: { $0.table == "dbcowboy_vector_pipeline" }) else {
                throw DatabaseError(message: "Missing vector experiment fixture tables.")
            }
            do {
                _ = try vectorNeighbors(ann, scope: "", search: "", seed: "[1,0]", metric: .cosine, uri: uri, password: "")
                throw DatabaseError(message: "A fixed-dimension column accepted an invalid pasted vector.")
            } catch let error as DatabaseError where error.message.contains("requires 3 vector components") {}
            let linked = try vectorHealth(pipeline, scope: #"[null,null,"right"]"#, uri: uri, password: "")
            guard linked.linked?.relation == "public.dbcowboy_vector_documents", linked.linked?.counts.rows == 4,
                  linked.linked?.counts.embedded == 3, linked.sampleCount == 4 else {
                throw DatabaseError(message: "Vector health counted embeddings instead of distinct linked records.")
            }
            let named = try vectorInspect(pipeline, scope: "", search: "1", uri: uri, password: "", labelChoice: "linked:id")
            let invalid = try vectorInspect(pipeline, scope: "", search: "", uri: uri, password: "", labelChoice: "row:hidden")
            let labeledNeighbors = try vectorNeighbors(pipeline, scope: #"[null,null,"right"]"#, search: "1", seed: "[1,0,0]",
                metric: .l2, uri: uri, password: "", labelChoice: "linked:id")
            guard named.appliedLabel == "linked:id", named.rows.rows.map({ $0[0] }) == ["1", "1", "1"],
                  VectorColorGroups(rows: named.rows.rows).metadata.first?["linked:title"]?.displayText == "Anchor document",
                  labeledNeighbors.rows.map({ $0[0] }) == ["1", "1"],
                  named.labels.contains(where: { $0.id == "row:id" }), !named.labels.contains(where: { $0.id == "row:embedding" }),
                  invalid.appliedLabel.isEmpty, invalid.notice.contains("automatic labels") else {
                throw DatabaseError(message: "Vector labels did not follow the readable catalogue or fall back when a label disappeared.")
            }
            let annAnchor = try vectorInspect(ann, scope: "", search: "", uri: uri, password: "").rows.rows[0]
            let quality = try vectorSearchQuality(ann, anchor: annAnchor, search: "", metric: .cosine, uri: uri, password: "")
            guard quality.planned.approximate, !quality.exact.approximate, quality.shared >= 20,
                  quality.exact.rows.count == 25, quality.planned.indexes.contains("public.dbcowboy_vector_ann_cosine") else {
                throw DatabaseError(message: "The vector experiment did not verify HNSW against its exact baseline.")
            }
            let bookmark = VectorInvestigation(name: "Fixture", source: ann.id, scope: "", filter: "", display: "Similarity matrix", metric: "L2 distance",
                focus: VectorBookmark(columns: ["id"], key: "[2000]"), pin: VectorBookmark(columns: ["id"], key: "[2700]"))
            let restored = try vectorInspect(ann, scope: "", search: "", uri: uri, password: "", restore: bookmark)
            guard restored.rows.rows.count == 502, restored.rows.truncated, restored.restoredFocus == "[2000]",
                  restored.restoredPin == "[2700]", restored.notice.isEmpty else {
                throw DatabaseError(message: "Vector bookmarks beyond the normal sample did not restore.")
            }
            let unavailableBookmarks = VectorInvestigation(name: "Unavailable", source: ann.id, scope: "", filter: "", display: "Similarity matrix", metric: "L2 distance",
                focus: VectorBookmark(columns: ["old_key"], key: "[2000]"), pin: VectorBookmark(columns: ["id"], key: "[9999]"))
            let unavailable = try vectorInspect(ann, scope: "", search: "", uri: uri, password: "", restore: unavailableBookmarks)
            guard unavailable.restoredFocus == nil, unavailable.restoredPin == nil, unavailable.notice.contains("saved focus"),
                  unavailable.notice.contains("saved reference") else {
                throw DatabaseError(message: "Vector bookmarks reported an unavailable record as restored.")
            }
            let missingScope = try vectorInspect(ann, scope: "[null,null,\"removed\"]", search: "", uri: uri, password: "", restore: bookmark)
            guard missingScope.appliedScope.isEmpty, missingScope.notice.contains("saved embedding space") else {
                throw DatabaseError(message: "A removed vector scope was not reported when restoring an investigation.")
            }
            let inspected = try vectorInspect(pipeline, scope: "", search: "", uri: uri, password: "")
            guard let left = inspected.rows.rows.first, left[0] == "Anchor document",
                  let target = inspected.scopes.first(where: { $0.id != left[2] }) else {
                throw DatabaseError(message: "The pipeline fixture did not resolve its related source record.")
            }
            let candidates = try vectorCounterparts(pipeline, recordKey: left[4], scope: target.id, uri: uri, password: "")
            guard candidates.rows.count == 2 else { throw DatabaseError(message: "The pipeline fixture did not report both counterpart embeddings.") }
            let ranks = try vectorComparePipelines(pipeline, left: left, right: candidates.rows[0], metric: .cosine, uri: uri, password: "")
            guard ranks.map(\.label) == ["Shared document", "Left document", "Right document"],
                  ranks[0].left == 1, ranks[0].right == 2, ranks[1].right == nil, ranks[2].left == nil else {
                throw DatabaseError(message: "The pipeline fixture did not match records or report side-specific neighbors.")
            }
        }
        do {
            _ = try read(uri, sql: "DELETE FROM public.shipments")
        } catch let error as DatabaseError where error.message.contains("read-only transaction") {
            return
        }
        throw DatabaseError(message: "Read-only transaction did not reject DELETE.")
    }

    private static func checkConnectionImport() throws {
        let uri = try importConnection("POSTGRESQL://crew:fixture%3Bsecret@db.example/ledger?sslmode=verify-full&sslrootcert=%2Ftmp%2Fca.pem&channel_binding=prefer")
        let keyword = try importConnection("host=db.example user=crew dbname='Sales Data' password='part;two' sslcert='/tmp/client cert.pem'")
        let dotnet = try importConnection(#"Host=db.example;Database="Sales Data";User ID=crew;Password="a;""b";SSL Mode=VerifyFull;SSL Certificate=/tmp/client.pem;SSL Key=/tmp/key.pem"#)
        let parsed = try connectionFields(dotnet.address)
        guard uri.password == "fixture;secret", try urlPassword(uri.address).isEmpty,
              uri.address.contains("channel_binding=prefer"), keyword.password == "part;two",
              try connectionFields(keyword.address).clientCertificate == "/tmp/client cert.pem",
              parsed.database == "Sales Data", parsed.sslMode == "verify-full", dotnet.password == "a;\"b",
              parsed.clientCertificate == "/tmp/client.pem", parsed.clientKey == "/tmp/key.pem" else {
            throw DatabaseError(message: "Connection import lost a field or exposed a password.")
        }
        var edited = try connectionFields(uri.address)
        edited.rootCertificate = ""
        let copied = try connectionAddress(edited, preserving: uri.address)
        guard !copied.contains("sslrootcert="), copied.contains("channel_binding=prefer") else {
            throw DatabaseError(message: "Clearing a certificate changed an unrelated connection option.")
        }
        for malformed in [#"host=localhost;password="unterminated"#, "host=localhost password=hidden;Pool=true"] {
            do {
                _ = try importConnection(malformed)
                throw DatabaseError(message: "A malformed connection string was imported.")
            } catch let error as DatabaseError where error.message == "The PostgreSQL connection string is invalid." {}
        }
        let env = ProcessInfo.processInfo.environment
        if let root = env["DBCOWBOY_TEST_SSH_CERTIFICATE"], let cert = env["DBCOWBOY_TEST_TLS_CERT"],
           let key = env["DBCOWBOY_TEST_TLS_KEY"] {
            let imported = try importConnection("host=dbcowboy-postgres.test hostaddr=127.0.0.1 user=postgres " +
                "password=cowboy-fixture sslmode=verify-full sslrootcert='\(root)' sslcert='\(cert)' sslkey='\(key)'")
            let result = try read(imported.address,
                sql: "SELECT client_dn FROM pg_catalog.pg_stat_ssl WHERE pid = pg_catalog.pg_backend_pid()",
                password: imported.password)
            guard result.rows.first?.first?.contains("CN=dbcowboy-fixture-client") == true else {
                throw DatabaseError(message: "The imported TLS client certificate was not presented to PostgreSQL.")
            }
        }
    }

    private static func checkRestrictedDiscovery(_ uri: String) throws {
        let base = try savedAddress(uri)
        var fields = try connectionFields(base)
        let key = "cowboy-discovery-fixture"
        fields.user = "dbcowboy_restricted"
        let restricted = try connectionAddress(fields, preserving: base)
        fields.user = "dbcowboy_empty"
        let empty = try connectionAddress(fields, preserving: base)
        let catalog = try read(restricted, sql: catalogue, password: key)
        let emptyCatalog = try read(empty, sql: catalogue, password: key)
        let insights = try homeSnapshot(restricted, password: key)
        let emptyInsights = try homeSnapshot(empty, password: key)
        let vectorFixture = ProcessInfo.processInfo.environment["DBCOWBOY_TEST_VECTOR"] == "1"
        let vectorRelation = vectorFixture ? [["public", "dbcowboy_vector_lab"]] : []
        let visible = [["cowboy_visible", "child"], ["cowboy_visible", "column_only"], ["cowboy_visible", "parent"]] + vectorRelation
        guard catalog.rows.map({ Array($0.prefix(2)) }) == visible,
              emptyCatalog.rows.map({ Array($0.prefix(2)) }) == vectorRelation,
              try read(empty, sql: "SELECT current_user", password: key).rows == [["dbcowboy_empty"]],
              try overview(restricted, password: key).tables == String(visible.count),
              try overview(empty, password: key).tables == String(vectorRelation.count),
              insights.largest?.rows.count == 2, insights.idle != nil, insights.extensions != nil,
              emptyInsights.largest?.rows.isEmpty == true else {
            throw DatabaseError(message: "A restricted role lost its usable session or discovered unreadable tables.")
        }
        let suggestions = try completions(restricted, password: key, prefix: "discovery")
        let withheld = try completions(restricted, password: key, prefix: "withheld")
        guard suggestions.map(\.label) == ["cowboy_visible.column_only.discovery_hint"], withheld.isEmpty,
              try completions(restricted, password: key, prefix: "withheld", qualifier: "column_only").isEmpty else {
            throw DatabaseError(message: "Restricted SQL completion did not honor column grants.")
        }
        let columnOnly = Relation(schema: "cowboy_visible", name: "column_only")
        let preview = try browse(columnOnly, uri: restricted, password: key)
        let permittedColumns = try read(restricted, sql: statement(for: columnOnly, section: .columns), password: key)
        let draft = try tableDraft(columnOnly, uri: restricted, password: key)
        let draftRows = try read(restricted, sql: draft, password: key)
        guard preview.partialProjection, preview.columns == ["discovery_hint"], preview.rows == [["available"]],
              preview.primaryKey.isEmpty, preview.snapshots.isEmpty,
              preview.rowEditAccess == RowEditAccess(insert: false, update: false, delete: false),
              permittedColumns.rows.map(\.first) == ["discovery_hint"], draftRows.rows == preview.rows else {
            throw DatabaseError(message: "Column-only table browsing did not match the connected role's read grants.")
        }
        let child = Relation(schema: "cowboy_visible", name: "child")
        let rows = try browse(child, uri: restricted, password: key)
        let parent = Relation(schema: "cowboy_visible", name: "parent")
        let readOnlyRows = try browse(parent, uri: restricted, password: key)
        let fieldsForUpdate = try editableColumns(child, insert: false, uri: restricted, password: key)
        guard rows.rowEditAccess == RowEditAccess(insert: true, update: true, delete: false),
              readOnlyRows.rowEditAccess == RowEditAccess(insert: false, update: false, delete: false),
              fieldsForUpdate.map(\.name) == ["visible_id"],
              parent.rowEditNote(enabled: true, access: readOnlyRows.rowEditAccess) ==
                "This connection has no staged write access to this table.",
              Relation(schema: "public", name: "keyless", keyed: false).rowEditNote(enabled: true, access: rows.rowEditAccess) ==
                "Updates and deletes require a primary key." else {
            throw DatabaseError(message: "Row-edit controls or fields did not reflect the connected role's PostgreSQL grants.")
        }
        let graph = try relationshipGraph(child, wholeSchema: true, uri: restricted, password: key)
        let keys = try read(restricted, sql: statement(for: child, section: .foreignKeys), password: key)
        let drafts = try referenceDrafts(child, rowValues: #"{"visible_id":"1","hidden_id":"99"}"#, uri: restricted, password: key)
        guard rows.rows.first?.first == "10", graph.links.map(\.name) == ["visible_link"],
              keys.rows.map({ $0[0] }) == ["visible_link"], drafts.rows.map({ $0[0] }) == ["visible_link"] else {
            throw DatabaseError(message: "Restricted table discovery showed a relationship to an inaccessible schema.")
        }
        if vectorFixture {
            let vectors = try vectorInventory(restricted, password: key)
            let footprint = try extensionFootprint("vector", uri: restricted, password: key)
            guard footprint.columns.rows.count == 1, footprint.columns.rows.first?[0] == "public.dbcowboy_vector_lab",
                  footprint.columns.rows.first?[1] == "embedding", footprint.indexes.rows.isEmpty else {
                throw DatabaseError(message: "The extension footprint exposed unreadable vector columns or indexes.")
            }
            guard vectors.count == 1, let vector = vectors.first, vector.column == "embedding",
                  try vectorInventory(empty, password: key).isEmpty,
                  try overview(restricted, password: key).vectorColumns == 1,
                  try overview(empty, password: key).vectorColumns == 0 else {
                throw DatabaseError(message: "Vector discovery failed to honor read access to the column and type.")
            }
            let sample = try vectorInspect(vector, scope: "", search: "", uri: restricted, password: key, labelChoice: "row:model")
            guard !sample.rows.rows.isEmpty, sample.appliedLabel.isEmpty, sample.labels.map(\.id) == ["row:id", "row:label"] else {
                throw DatabaseError(message: "Vector Lab did not preserve a column-scoped sample and its label permissions.")
            }
        }
    }

    private static func checkVectorDrafts(_ uri: String, column: VectorColumnInfo, sparse: VectorColumnInfo) throws {
        let index = vectorIndexDraft(column, metric: .l2)
        let sparseIndex = vectorIndexDraft(sparse, metric: .l2)
        guard SQLLanguage.statements(index).count == 1, SQLLanguage.statements(sparseIndex).count == 1 else {
            throw DatabaseError(message: "The vector index draft is not a single statement.")
        }
        try withConnection(uri, password: "", write: true) { connection in
            try command(connection, index)
            try command(connection, sparseIndex)
            let indexTypes = try query(connection, """
                SELECT opc.opcname, n.nspname FROM pg_catalog.pg_index x
                JOIN pg_catalog.pg_opclass opc ON opc.oid = ANY(x.indclass::oid[])
                JOIN pg_catalog.pg_namespace n ON n.oid = opc.opcnamespace
                WHERE (x.indrelid = 'public.dbcowboy_vector_lab'::pg_catalog.regclass AND opc.opcname = 'halfvec_l2_ops')
                   OR (x.indrelid = 'public.dbcowboy_sparse_vector_draft'::pg_catalog.regclass AND opc.opcname = 'sparsevec_l2_ops')
                ORDER BY 1
                """)
            guard indexTypes.rows == [["halfvec_l2_ops", column.typeSchema], ["sparsevec_l2_ops", sparse.typeSchema]] else {
                throw DatabaseError(message: "The draft did not build the selected HNSW operator class.")
            }
            try command(connection, "SET LOCAL search_path TO public")
            try command(connection, vectorTableDraft(extensionSchema: column.typeSchema))
            try command(connection, "ROLLBACK")
        }
        for dimensions in ["", "4096"] {
            let template = VectorColumnInfo(schema: column.schema, table: column.table, column: column.column,
                                            storage: column.storage, dimensions: dimensions, indexes: "", typeSchema: column.typeSchema)
            guard SQLLanguage.statements(vectorIndexDraft(template, metric: .cosine)).isEmpty else {
                throw DatabaseError(message: "The vector template contained executable SQL.")
            }
        }
    }

    private static func checkExtensionManagement(_ uri: String) throws {
        let install = try requirePlan(.install, name: "hstore", uri: uri)
        try applyExtension(install, uri: uri, password: "")
        do {
            try applyExtension(install, uri: uri, password: "")
            throw DatabaseError(message: "A stale extension install plan was accepted.")
        } catch let error as DatabaseError where error.message.contains("Extension state changed") {}
        let installed = try extensionInventory(uri, password: "").first { $0.name == "hstore" }
        guard installed?.schema == "public" else {
            throw DatabaseError(message: "Extension installation ignored the database's creation schema.")
        }
        try withConnection(uri, password: "", write: true) { connection in
            try command(connection, "CREATE TABLE public.dbcowboy_extension_use (value public.hstore)")
            try command(connection, "COMMIT")
        }
        let removal = try requirePlan(.remove, name: "hstore", uri: uri)
        do {
            try applyExtension(removal, uri: uri, password: "")
            throw DatabaseError(message: "Extension removal unexpectedly dropped dependent objects.")
        } catch let error as DatabaseError where error.message.contains("cannot drop extension") {}
        try withConnection(uri, password: "", write: true) { connection in
            try command(connection, "DROP TABLE public.dbcowboy_extension_use")
            try command(connection, "COMMIT")
        }
        try applyExtension(removal, uri: uri, password: "")
        guard let older = try read(uri, sql: """
            SELECT source FROM pg_catalog.pg_extension_update_paths('hstore')
            JOIN pg_catalog.pg_available_extension_versions() v ON v.name = 'hstore' AND v.version = source
            WHERE target = (SELECT default_version FROM pg_catalog.pg_available_extensions() WHERE name = 'hstore')
              AND path IS NOT NULL AND source <> target
            ORDER BY source DESC LIMIT 1
            """).rows.first?.first else {
            throw DatabaseError(message: "The hstore fixture needs a supported upgrade path.")
        }
        let version = "'" + older.replacingOccurrences(of: "'", with: "''") + "'"
        try withConnection(uri, password: "", write: true, restrictedSearchPath: false) { connection in
            try command(connection, "CREATE EXTENSION hstore VERSION \(version)")
            try command(connection, "COMMIT")
        }
        let update = try requirePlan(.update, name: "hstore", uri: uri)
        try applyExtension(update, uri: uri, password: "")
        let updated = try requirePlan(.remove, name: "hstore", uri: uri)
        guard updated.target.installed == updated.target.available else {
            throw DatabaseError(message: "Extension did not reach the previewed version.")
        }
        try applyExtension(updated, uri: uri, password: "")
    }

    private static func requirePlan(_ action: ExtensionAction, name: String, uri: String) throws -> ExtensionPlan {
        let inventory = try extensionInventory(uri, password: "")
        guard let plan = extensionPlan(action, name: name, inventory: inventory) else {
            throw DatabaseError(message: "Missing \(action.rawValue.lowercased()) plan for \(name).")
        }
        return plan
    }

    private static func checkRowEditor(_ uri: String) throws {
        let table = Relation(schema: "public", name: "row_editor_fixture")
        let columns = try editableColumns(table, insert: true, uri: uri, password: "")
        guard columns.map(\.name) == ["label", "payload", "keywords", "condition", "reference_table"],
              columns[0].hasDefault, !columns[0].nullable, columns[1].nullable else {
            throw DatabaseError(message: "The row editor did not respect generated columns, defaults, or nullability.")
        }
        let phrase = "Keep 'quotes'\nand newlines"
        try apply([RowChange(relation: table, kind: .insert, textValues: []),
                   RowChange(relation: table, kind: .insert, textValues: [
                    .init(name: "label", text: phrase),
                    .init(name: "payload", text: "null"),
                    .init(name: "keywords", text: #"{"north west","quoted value"}"#),
                    .init(name: "condition", text: "on hold")
                   ])], uri: uri, password: "")
        let inserted = try browse(table, uri: uri)
        guard inserted.rows.count == 2, inserted.rows[0][1] == "Default label",
              inserted.isNull(row: 0, column: 2), inserted.rows[1][1] == phrase,
              inserted.rows[1][2] == "null", !inserted.isNull(row: 1, column: 2),
              inserted.rows[1][3] == #"{"north west","quoted value"}"#, inserted.rows[1][4] == "on hold" else {
            throw DatabaseError(message: "Typed insert changed PostgreSQL values, defaults, or SQL NULL.")
        }
        func captured(_ result: QueryResult, row: Int) -> [RowFieldValue] {
            result.columns.indices.map { column in
                RowFieldValue(name: result.columns[column], text: result.isNull(row: row, column: column) ?
                              nil : result.rows[row][column])
            }
        }
        let before = captured(inserted, row: 1)
        try apply([RowChange(relation: table, kind: .update, original: inserted.snapshots[1],
                             textValues: [.init(name: "payload", text: nil)], rowSnapshot: before)],
                  uri: uri, password: "")
        do {
            try apply([RowChange(relation: table, kind: .update, original: inserted.snapshots[1],
                                 textValues: [.init(name: "label", text: "Stale")], rowSnapshot: before)],
                      uri: uri, password: "")
            throw DatabaseError(message: "A change from JSON null to SQL NULL was missed.")
        } catch let error as DatabaseError where error.message.contains("batch was rolled back") {}
        let afterNull = try browse(table, uri: uri)
        try apply([RowChange(relation: table, kind: .update, original: afterNull.snapshots[1],
                             textValues: [.init(name: "label", text: "")], rowSnapshot: captured(afterNull, row: 1))],
                  uri: uri, password: "")
        let edited = try browse(table, uri: uri)
        guard edited.rows[1][1].isEmpty, !edited.isNull(row: 1, column: 1),
              edited.isNull(row: 1, column: 2), edited.rows[1][4] == "on hold" else {
            throw DatabaseError(message: "Typed update did not distinguish SQL NULL from an empty value.")
        }
        let firstDelete = RowChange(relation: table, kind: .delete, original: inserted.snapshots[0],
                                    rowSnapshot: captured(inserted, row: 0))
        let staleDelete = RowChange(relation: table, kind: .delete, original: inserted.snapshots[1], rowSnapshot: before)
        do {
            try apply([firstDelete, staleDelete], uri: uri, password: "")
            throw DatabaseError(message: "A stale deletion did not abort the multi-row batch.")
        } catch let error as DatabaseError where error.message.contains("batch was rolled back") {}
        guard try browse(table, uri: uri).rows == edited.rows else {
            throw DatabaseError(message: "A stale deletion left a partially applied batch.")
        }
        try apply(edited.rows.indices.map { row in
            RowChange(relation: table, kind: .delete, original: edited.snapshots[row], rowSnapshot: captured(edited, row: row))
        }, uri: uri, password: "")
        let fixture = RelationBookmark(schema: "public", name: "dbcowboy_stage_identity_check", section: .rows)
        let create = "CREATE TABLE public.dbcowboy_stage_identity_check (id integer PRIMARY KEY)"
        let drop = "DROP TABLE public.dbcowboy_stage_identity_check"
        _ = try writeBatch(uri, statements: [create], password: "")
        defer { _ = try? writeBatch(uri, statements: [drop], password: "") }
        guard let original = try visibleRelation(fixture, uri: uri), let objectID = original.objectID else {
            throw DatabaseError(message: "The staged-write fixture has no relation identity.")
        }
        _ = try writeBatch(uri, statements: [drop, create, "INSERT INTO public.dbcowboy_stage_identity_check VALUES (1)"], password: "")
        guard let replacement = try visibleRelation(fixture, uri: uri), let replacementID = replacement.objectID,
              replacementID != objectID else { throw DatabaseError(message: "Replacing a table kept the same relation identity.") }
        do {
            try apply([RowChange(relation: original, kind: .insert, values: #"{"id":2}"#)], uri: uri, password: "")
            throw DatabaseError(message: "Staged writes reached a replacement table.")
        } catch let error as DatabaseError where error.message.contains("was replaced") { }
        guard try browse(replacement, uri: uri).rows == [["1"]] else {
            throw DatabaseError(message: "A stale batch wrote to the replacement table.")
        }
    }

    private static func checkWrites(_ uri: String, relation: Relation) throws {
        let initial = try browse(relation, uri: uri)
        guard let row = initial.rows.firstIndex(where: { $0.first == "101" }) else {
            throw DatabaseError(message: "Missing fixture row.")
        }
        let old = initial.snapshots[row]
        let insert = RowChange(relation: relation, kind: .insert, values: #"{"id":999,"destination":"Test"}"#)
        let preview = RowChange(relation: relation, kind: .update, textValues: [.init(name: "note", text: "NULL")],
                                rowSnapshot: [.init(name: "note", text: nil)])
        guard preview.reviewValues == "note = SQL NULL → \"NULL\"",
              RowChange.batchSummary([insert, preview]) == "2 staged changes · 1 insert · 1 update" else {
            throw DatabaseError(message: "Staged-change review did not preserve the distinction between a SQL NULL and text.")
        }
        let edit = RowChange(relation: relation, kind: .update, original: old,
                             values: #"{"destination":"Test update"}"#)
        try apply([insert, edit], uri: uri, password: "")
        do {
            try apply([RowChange(relation: relation, kind: .insert, values: #"{"id":998,"destination":"Rollback"}"#),
                       edit], uri: uri, password: "")
            throw DatabaseError(message: "A stale edit was accepted.")
        } catch let error as DatabaseError where error.message.contains("batch was rolled back") {}
        let updated = try browse(relation, uri: uri)
        guard let inserted = updated.rows.firstIndex(where: { $0.first == "999" }),
              let edited = updated.rows.firstIndex(where: { $0.first == "101" }),
              updated.rows[inserted] == ["999", "Test", "DEN"],
              updated.rows[edited][1] == "Test update",
              !updated.rows.contains(where: { $0.first == "998" }) else {
            throw DatabaseError(message: "Staged inserts, updates or rollback did not match the fixture.")
        }
        try apply([
            RowChange(relation: relation, kind: .delete, original: updated.snapshots[inserted]),
            RowChange(relation: relation, kind: .update, original: updated.snapshots[edited],
                      values: #"{"destination":"Durango"}"#)
        ], uri: uri, password: "")
    }
}

