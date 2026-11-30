import Foundation

struct ExtensionGuide: Decodable, Sendable {
    let name, title, category, summary, docs, insight: String
    let preload: Bool

    static let entries: [Self] = {
        guard let file = Bundle.main.url(forResource: "postgresql-extensions", withExtension: "json"),
              let data = try? Data(contentsOf: file) else { return [] }
        return (try? JSONDecoder().decode([Self].self, from: data)) ?? []
    }()

    enum Status: String, CaseIterable, Identifiable {
        case all = "All", installed = "Installed", ready = "Ready to install"
        case absent = "Not on this server", visual = "Has a visual"
        var id: Self { self }
    }

    struct Row: Identifiable {
        let id: String
        let server: ExtensionInfo?
        let guide: ExtensionGuide?
        var title: String { guide?.title ?? id }
        var category: String { guide?.category ?? "Other" }
        var summary: String { guide?.summary ?? server?.description ?? "" }
        var installed: Bool { !(server?.installed ?? "").isEmpty }
        var available: Bool { !(server?.available ?? "").isEmpty }
        var outdated: Bool { installed && available && server?.installed != server?.available }
        var visual: Bool { !(guide?.insight ?? "").isEmpty || id == "vectorscale" }

        func label(online: Bool) -> String {
            guard online else { return "Guide" }
            if outdated { return "Update available" }
            if installed { return "Installed \(server?.installed ?? "")" }
            return available ? "Ready to install" : "Not on this server"
        }
    }

    static func catalogue(_ server: [ExtensionInfo], guide: [Self] = entries) -> [Row] {
        let items = Dictionary(grouping: server, by: \.name)
        let guideNames = Set(guide.map(\.name))
        let known = guide.map { Row(id: $0.name, server: items[$0.name]?.first, guide: $0) }
        let additional = server.filter { !guideNames.contains($0.name) }
            .sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
            .map { Row(id: $0.name, server: $0, guide: nil) }
        let rows = known + additional
        return rows.filter(\.installed) + rows.filter { !$0.installed && $0.available } + rows.filter { !$0.installed && !$0.available }
    }

    static func filtered(_ rows: [Row], text: String, category: String, status: Status, online: Bool) -> [Row] {
        let query = text.trimmingCharacters(in: .whitespacesAndNewlines)
        return rows.filter { row in
            guard category.isEmpty || row.category == category else { return false }
            if !query.isEmpty && ![row.id, row.title, row.category, row.summary].contains(where: {
                $0.localizedCaseInsensitiveContains(query)
            }) { return false }
            switch status {
            case .all: return true
            case .visual: return row.visual
            case .installed: return online && row.installed
            case .ready: return online && row.available && !row.installed
            case .absent: return online && !row.available && !row.installed
            }
        }
    }

    static func check(_ guide: [Self] = entries) throws {
        let rows = catalogue([
            ExtensionInfo(name: "pg_trgm", installed: "1.5", available: "1.6", schema: "public", description: "", requires: []),
            ExtensionInfo(name: "fixture_only", installed: "", available: "2", schema: "", description: "Server-only entry", requires: [])
        ], guide: guide)
        guard guide.count >= 80, Set(guide.map(\.name)).count == guide.count,
              rows.first?.id == "pg_trgm", rows.first?.outdated == true,
              filtered(rows, text: "trigram", category: "Text & matching", status: .visual, online: false).map(\.id) == ["pg_trgm"],
              filtered(rows, text: "Server-only", category: "Other", status: .ready, online: true).map(\.id) == ["fixture_only"],
              filtered(rows, text: "", category: "", status: .absent, online: false).isEmpty else {
            throw DatabaseError(message: "PostgreSQL extension guide data, merge, or filtering failed.")
        }
    }
}
