import Foundation

/// ArangoDB's extension points (README, ArangoDB services): the Foxx microservices mounted in the database, with their
/// version, development mode and manifest, and the user-defined AQL functions with their code. The lists only read.
enum ArangoServices {
    struct Service: Sendable { var mount: String, name: String, version: String, development: Bool, legacy: Bool, description: String, author: String, license: String }
    struct Function: Sendable { var name: String, deterministic: Bool, code: String }
    struct Reading: Sendable { var services: [Service] = [], serviceNote = "", functions: [Function] = [], functionNote = "" }

    static func text(_ object: [String: Any]?, _ name: String) -> String {
        switch object?[name] {
        case let value as String: value
        case nil, is NSNull: ""
        case let value?: String(decoding: (try? JSONSerialization.data(withJSONObject: value, options: [.fragmentsAllowed])) ?? Data(), as: UTF8.self)
        }
    }

    static func flag(_ object: [String: Any], _ name: String) -> Bool { (object[name] as? NSNumber)?.boolValue == true && String(cString: (object[name] as! NSNumber).objCType) == "c" }

    static func readService(_ item: [String: Any], _ details: [String: Any]?) -> Service {
        let manifest = details?["manifest"] as? [String: Any]
        return Service(mount: text(item, "mount"), name: text(item, "name"), version: text(item, "version"), development: flag(item, "development"),
                       legacy: flag(item, "legacy"), description: text(manifest, "description"), author: text(manifest, "author"), license: text(manifest, "license"))
    }

    static func readFunction(_ item: [String: Any]) -> Function {
        Function(name: text(item, "name"), deterministic: flag(item, "isDeterministic"), code: text(item, "code"))
    }

    static func report(_ reading: Reading) -> InsightReport {
        let namespaces = Set(reading.functions.compactMap { f in f.name.range(of: "::", options: .backwards).map { String(f.name[..<$0.lowerBound]) } }).sorted()
        let development = reading.services.filter(\.development).count
        let facts = ServerFacts.kept([
            ("Foxx services", reading.serviceNote.isEmpty ? "\(reading.services.count)" : ""),
            ("In development mode", development > 0 ? "\(development)" : ""),
            ("AQL functions", reading.functionNote.isEmpty ? "\(reading.functions.count)" : ""),
            ("Function namespaces", namespaces.joined(separator: ", "))
        ])
        var services = Figures.table(["Mount", "Service", "Version", "Mode", "Description", "Author", "Licence"])
        for s in reading.services.sorted(by: { $0.mount < $1.mount }) {
            services.rows.append([s.mount, s.name, s.version, s.development ? "Development" : s.legacy ? "Legacy" : "Production", s.description, s.author, s.license])
            services.nullColumns.append([])
        }
        var functions = Figures.table(["Function", "Deterministic", "Code"])
        for f in reading.functions.sorted(by: { $0.name < $1.name }) {
            let code = f.code.split(whereSeparator: { $0.isWhitespace }).joined(separator: " ")
            functions.rows.append([f.name, f.deterministic ? "Yes" : "No", code.count > 300 ? String(code.prefix(300)) + "…" : code])
            functions.nullColumns.append([])
        }
        let caption = reading.services.isEmpty && reading.functions.isEmpty ? "This database has no Foxx services or user-defined AQL functions."
            : "Foxx services run JavaScript inside ArangoDB under their own URL; user-defined AQL functions extend AQL. Both are listed here and never changed."
        return InsightReport(facts: facts, figure: nil, caption: caption, sections: [
            InsightSection(title: "Foxx services", note: !reading.serviceNote.isEmpty ? reading.serviceNote : reading.services.isEmpty
                           ? "No Foxx services are mounted in this database (system services aside)." : "Services mounted in this database, from /_api/foxx.", table: services),
            InsightSection(title: "AQL functions", note: !reading.functionNote.isEmpty ? reading.functionNote : reading.functions.isEmpty
                           ? "No user-defined AQL functions are registered." : "User-defined AQL functions, from /_api/aqlfunction.", table: functions)
        ])
    }
}
