import Foundation

/// MySQL and MariaDB plugins and components, their equivalent of PostgreSQL extensions (README, MySQL plugins): every
/// plugin with its type, status and licence from information_schema; on MariaDB also the plugins that are available
/// but not installed (ALL_PLUGINS); storage engines; and MySQL components when the account may read them.
enum MySqlPlugins {
    struct Plugin: Sendable {
        var name: String, version: String, status: String, type: String, library: String, author: String
        var description: String, license: String, load: String, maturity: String
        var installed: Bool { status.uppercased() != "NOT INSTALLED" }
    }

    struct Reading: Sendable {
        var mariaDb = false
        var listsAvailable = false
        var version = ""
        var plugins: [Plugin] = []
        var engines: QueryResult?
        var engineNote = ""
        var components: QueryResult?
        var componentNote = ""
    }

    /// MariaDB's ALL_PLUGINS adds the plugins a server could load; MySQL has only the installed ones.
    static func pluginQuery(allPlugins: Bool) -> String {
        """
        SELECT PLUGIN_NAME, COALESCE(PLUGIN_VERSION, ''), COALESCE(PLUGIN_STATUS, ''), COALESCE(PLUGIN_TYPE, ''), COALESCE(PLUGIN_LIBRARY, ''),
               COALESCE(PLUGIN_AUTHOR, ''), COALESCE(PLUGIN_DESCRIPTION, ''), COALESCE(PLUGIN_LICENSE, ''), COALESCE(LOAD_OPTION, ''),
               \(allPlugins ? "COALESCE(PLUGIN_MATURITY, '')" : "''")
        FROM information_schema.\(allPlugins ? "ALL_PLUGINS" : "PLUGINS")
        ORDER BY PLUGIN_TYPE, PLUGIN_NAME
        """
    }

    static let engineQuery = """
        SELECT ENGINE AS `Engine`, SUPPORT AS `Support`, COALESCE(TRANSACTIONS, '') AS `Transactions`, COALESCE(COMMENT, '') AS `Description`
        FROM information_schema.ENGINES ORDER BY SUPPORT = 'DEFAULT' DESC, SUPPORT = 'YES' DESC, ENGINE
        """

    static let componentQuery = "SELECT component_id AS `Id`, component_urn AS `Component` FROM mysql.component ORDER BY component_id"

    static func report(_ reading: Reading) -> InsightReport {
        let present = reading.plugins.filter(\.installed), available = reading.plugins.filter { !$0.installed }
        let active = present.filter { $0.status == "ACTIVE" }.count
        let defaultEngine = reading.engines?.rows.first { $0.count > 1 && $0[1] == "DEFAULT" }?[0] ?? ""
        let facts = ServerFacts.kept([
            ("Server", reading.version),
            ("Installed plugins", "\(present.count) (\(active) active)"),
            ("Available to install", reading.listsAvailable ? "\(available.count)" : ""),
            ("Default storage engine", defaultEngine),
            ("Authentication", present.filter { $0.type == "AUTHENTICATION" && $0.status == "ACTIVE" }.map(\.name).joined(separator: ", ")),
            ("Components", reading.components.map { "\($0.rows.count)" } ?? "")
        ])
        let types = Set(reading.plugins.map(\.type).filter { !$0.isEmpty }).sorted { $0.utf8.lexicographicallyPrecedes($1.utf8) }
        let most = Double(max(1, types.map { type in reading.plugins.filter { $0.type == type }.count }.max() ?? 1))
        let rows = types.map { type -> Figures.BarRow in
            let on = present.filter { $0.type == type && $0.status == "ACTIVE" }.count
            let off = present.filter { $0.type == type && $0.status != "ACTIVE" }.count
            let more = available.filter { $0.type == type }.count
            return Figures.BarRow(label: type.lowercased(), segments: [
                Figures.Segment(share: Double(on) / most, role: Figures.series(0), tip: "\(type): \(on) active"),
                Figures.Segment(share: Double(off) / most, role: "muted", tip: "\(type): \(off) installed but not active"),
                Figures.Segment(share: Double(more) / most, role: "soft", tip: "\(type): \(more) available to install")
            ], right: "\(on) active" + (more > 0 ? " · \(more) more" : ""))
        }
        let caption = types.isEmpty ? "The server listed no plugins."
            : "Plugins by type: green are active, grey are installed but not active" + (reading.listsAvailable ? ", light green are available to install." : ".") +
              (reading.listsAvailable && !available.isEmpty
                  ? " Installing one uses INSTALL SONAME and needs INSERT on mysql.plugin; DB Cowboy is read-only, so run it from a client that writes." : "")
        var installed = Figures.table(["Plugin", "Type", "Status", "Version", "Library", "Licence", "Load", "Description"])
        for p in present {
            installed.rows.append([p.name, p.type, p.status, p.version, p.library.isEmpty ? "Built in" : p.library, p.license, p.load, p.description])
            installed.nullColumns.append([])
        }
        var sections = [InsightSection(title: "Installed", note: "Every plugin the server has loaded or registered, by type.", table: installed)]
        if reading.listsAvailable {
            var table = Figures.table(["Plugin", "Type", "Library", "Maturity", "Version", "Description"])
            for p in available { table.rows.append([p.name, p.type, p.library, p.maturity, p.version, p.description]); table.nullColumns.append([]) }
            sections.append(InsightSection(title: "Available", note: available.isEmpty ? "Every plugin this server ships is already installed."
                                           : "Plugins in the server's plugin directory that aren't installed (MariaDB lists them in ALL_PLUGINS).", table: table))
        }
        sections.append(InsightSection(title: "Storage engines", note: reading.engineNote.isEmpty ? "Table storage engines and whether this server supports them." : reading.engineNote,
                                       table: reading.engines ?? Figures.table(["Engine", "Support", "Transactions", "Description"])))
        if !reading.mariaDb {
            sections.append(InsightSection(title: "Components", note: reading.componentNote.isEmpty ? "Components installed with INSTALL COMPONENT, from mysql.component." : reading.componentNote,
                                           table: reading.components ?? Figures.table(["Id", "Component"])))
        }
        return InsightReport(facts: facts, figure: rows.isEmpty ? nil : Figures.bars(rows, width: 860, labelWidth: 200, rightWidth: 150), caption: caption, sections: sections)
    }
}
