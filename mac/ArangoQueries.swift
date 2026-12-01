import Foundation

/// AQL queries in ArangoDB (README, ArangoDB queries): the queries running now and the recent slow ones from
/// /_api/query/current and /_api/query/slow with their bind variables, run time and state, the tracking settings from
/// /_api/query/properties, and a profiled run's plan with each step's own run time and row counts. Nothing here kills a
/// query or changes a setting.
enum ArangoQueries {
    struct Query: Sendable, Equatable {
        var id: String, slow: Bool, user: String, aql: String, bindVars: String
        var seconds: Double
        var state: String, started: String
        var stream: Bool
        var peakMemory: Int
    }
    struct Tracking: Sendable, Equatable {
        var enabled: Bool, trackSlow: Bool, trackBindVars: Bool
        var slowThreshold: Double, streamingThreshold: Double
        var maxSlow: Int, maxLength: Int
    }
    struct Reading: Sendable { var running: [Query] = [], slow: [Query] = [], tracking: Tracking?, notes: [String] = [] }

    /// Who sees what: ArangoDB lists other accounts' queries only to a superuser.
    static let rightsNote = "ArangoDB lists other accounts' queries only to a superuser (read-write on the _system database); other accounts see their own."

    private static func text(_ item: [String: Any]?, _ name: String) -> String { ArangoSearch.text(item, name) }
    private static func number(_ item: [String: Any]?, _ name: String) -> Double { ArangoCollections.number(item?[name]) ?? 0 }
    private static func flag(_ item: [String: Any]?, _ name: String) -> Bool { ArangoCollections.boolean(item?[name]) ?? false }
    private static func grouped(_ value: Int) -> String { ArangoCollections.grouped(value) }

    static func readQuery(_ item: [String: Any], slow: Bool) -> Query {
        let binds = (item["bindVars"] as? [String: Any]).flatMap { $0.isEmpty ? nil : ArangoSearch.json($0) } ?? ""
        return Query(id: text(item, "id"), slow: slow, user: text(item, "user"), aql: text(item, "query"), bindVars: binds,
                     seconds: number(item, "runTime"), state: text(item, "state"), started: text(item, "started"),
                     stream: flag(item, "stream"), peakMemory: Int(number(item, "peakMemoryUsage")))
    }

    static func readTracking(_ item: [String: Any]) -> Tracking {
        Tracking(enabled: flag(item, "enabled"), trackSlow: flag(item, "trackSlowQueries"), trackBindVars: flag(item, "trackBindVars"),
                 slowThreshold: number(item, "slowQueryThreshold"), streamingThreshold: number(item, "slowStreamingQueryThreshold"),
                 maxSlow: Int(number(item, "maxSlowQueries")), maxLength: Int(number(item, "maxQueryStringLength")))
    }

    /// "1.5 s" or "0.25 s".
    static func seconds(_ value: Double) -> String {
        var result = String(format: value >= 10 ? "%.1f" : "%.2f", value)
        while result.contains("."), let last = result.last, last == "0" || last == "." {
            result.removeLast()
            if last == "." { break }
        }
        return result + " s"
    }

    static func clip(_ text: String, _ length: Int) -> String {
        let flat = text.split(whereSeparator: { $0 == "\n" || $0 == "\r" || $0 == "\t" || $0 == " " }).joined(separator: " ")
        return flat.count > length ? String(flat.prefix(length)) + "…" : flat
    }

    private static func table(_ queries: [Query]) -> QueryResult {
        var listed = Figures.table(["Query", "User", "State", "Run time", "Started", "Bind variables", "AQL"])
        for q in queries {
            listed.rows.append([q.id, q.user, !q.state.isEmpty ? q.state : q.slow ? "finished" : "running", seconds(q.seconds), q.started,
                                q.bindVars.count > 500 ? String(q.bindVars.prefix(500)) + "…" : q.bindVars, clip(q.aql, 1000) + (q.stream ? " (streaming)" : "")])
            listed.nullColumns.append([])
        }
        return listed
    }

    static func report(_ reading: Reading) -> InsightReport {
        let t = reading.tracking
        let facts = ServerFacts.kept([
            ("Tracking", t.map { $0.enabled ? "On" : "Off" } ?? ""),
            ("Slow query threshold", t.map { seconds($0.slowThreshold) + ($0.trackSlow ? "" : " (slow queries not kept)") } ?? ""),
            ("Streaming threshold", t.map { seconds($0.streamingThreshold) } ?? ""),
            ("Slow queries kept", t.map { grouped($0.maxSlow) } ?? ""),
            ("Bind variables", t.map { $0.trackBindVars ? "Recorded" : "Not recorded" } ?? ""),
            ("Query text kept", t.map { grouped($0.maxLength) + " characters" } ?? ""),
            ("Running now", grouped(reading.running.count)),
            ("Recent slow", grouped(reading.slow.count))
        ])
        // The longest queries first, running ones in copper and finished slow ones in teal.
        let all = reading.running + reading.slow
        let longest = max(1e-6, all.map(\.seconds).max() ?? 0)
        let ordered = all.enumerated().sorted { $0.element.seconds != $1.element.seconds ? $0.element.seconds > $1.element.seconds : $0.offset < $1.offset }.map(\.element)
        let bars = ordered.prefix(16).map { q in
            Figures.BarRow(label: clip(q.aql, 48), segments: [
                Figures.Segment(share: q.seconds / longest, role: q.slow ? "teal" : "accent", tip: (q.slow ? "Slow, finished" : "Running") + " · " + seconds(q.seconds))
            ], right: seconds(q.seconds), key: q.id, tip: "\(q.user) · \(clip(q.aql, 300))")
        }
        let notes = ([rightsNote] + reading.notes).joined(separator: " ")
        let caption = all.isEmpty ? "No queries are running and none were slow recently. " + rightsNote
            : "Each bar is a query's run time: running in copper, finished slow queries in teal. DB Cowboy only reads these lists; it never kills a query."
        let threshold = t.map { " (threshold \(seconds($0.slowThreshold)))" } ?? ""
        return InsightReport(facts: facts, figure: bars.isEmpty ? nil : Figures.bars(Array(bars), width: 860, labelWidth: 320, rightWidth: 90), caption: caption, sections: [
            InsightSection(title: "Running", note: reading.running.isEmpty ? "No AQL queries are running in this database. " + notes
                           : "AQL queries running now, from /_api/query/current. " + notes, table: table(reading.running)),
            InsightSection(title: "Slow", note: reading.slow.isEmpty ? "No slow queries are recorded\(threshold). " + notes
                           : "Finished queries that ran longer than the threshold, from /_api/query/slow. " + notes, table: table(reading.slow))
        ])
    }

    // MARK: Profile

    /// A step of a profiled run: the plan step, what it produced, how often it was called, and its own time.
    struct ProfiledStep: Identifiable, Sendable {
        var step: ArangoWorkspace.AqlStep
        var items = 0, calls = 0, filtered = 0
        var seconds = 0.0, share = 0.0
        var id: Int { step.id }
    }

    struct Profile: Sendable {
        var steps: [ProfiledStep]
        var phases: [(phase: String, seconds: Double)]
        var seconds: Double
        var rows: Int
        var more: Bool
        var scannedFull: Int, scannedIndex: Int, filtered: Int, peakMemory: Int
        var rules: [String], indexes: [String], warnings: [String]
    }

    /// The plan's steps with the profile's numbers. ArangoDB reports each node's run time including the nodes it reads
    /// from, so a step's own time is its run time less its dependencies'.
    static func profiled(_ planNodes: [[String: Any]], _ statsNodes: [[String: Any]]) -> [ProfiledStep] {
        var stats: [Int: (items: Int, calls: Int, filtered: Int, runtime: Double)] = [:]
        for node in statsNodes {
            stats[Int(number(node, "id"))] = (Int(number(node, "items")), Int(number(node, "calls")), Int(number(node, "filtered")), number(node, "runtime"))
        }
        var own: [Int: Double] = [:]
        for node in planNodes {
            let id = Int(number(node, "id"))
            guard let mine = stats[id] else { continue }
            let before = (node["dependencies"] as? [Any] ?? []).compactMap { ArangoCollections.number($0) }.reduce(0.0) { $0 + (stats[Int($1)]?.runtime ?? 0) }
            own[id] = max(0, mine.runtime - before)
        }
        let total = max(1e-9, own.values.reduce(0, +))
        return ArangoWorkspace.planSteps(planNodes).0.map { step in
            guard let counted = stats[step.node] else { return ProfiledStep(step: step) }
            let time = own[step.node] ?? 0
            return ProfiledStep(step: step, items: counted.items, calls: counted.calls, filtered: counted.filtered, seconds: time, share: time / total)
        }
    }

    /// What the plan view shows under a profiled step.
    static func stepNote(_ step: ProfiledStep) -> String {
        guard step.calls > 0 else { return "Not run." }
        return String(format: "%.2f", step.seconds * 1000) + " ms here (" + String(format: "%.0f", step.share * 100) + "% of the run) · " +
            "\(grouped(step.items)) out, estimated \(grouped(Int(step.step.items.rounded()))) · \(grouped(step.calls)) \(step.calls == 1 ? "call" : "calls")" +
            (step.filtered > 0 ? " · \(grouped(step.filtered)) filtered" : "")
    }

    /// The phases ArangoDB reports for a profiled run, in the order it runs them; any others follow by name.
    static let phaseOrder = ["initializing", "parsing", "optimizing ast", "loading collections", "instantiating plan", "optimizing plan",
                             "instantiating executors", "executing", "finalizing"]

    static func phases(_ profile: [String: Any]?) -> [(phase: String, seconds: Double)] {
        guard let profile else { return [] }
        let names = phaseOrder.filter { profile[$0] != nil } + profile.keys.filter { !phaseOrder.contains($0) }.sorted()
        return names.compactMap { name in ArangoCollections.number(profile[name]).map { (name, $0) } }
    }

    /// The plan view's summary lines for a profile.
    static func summary(_ profile: Profile) -> [String] {
        func ms(_ value: Double) -> String { String(format: "%.2f ms", value * 1000) }
        var first = "Ran in \(ms(profile.seconds)) · \(grouped(profile.rows)) rows\(profile.more ? " and more" : "") · "
        first += "\(grouped(profile.scannedFull + profile.scannedIndex)) documents scanned"
        if profile.scannedFull > 0 { first += " (\(grouped(profile.scannedFull)) by full scan)" }
        if profile.filtered > 0 { first += " · \(grouped(profile.filtered)) filtered" }
        if profile.peakMemory > 0 { first += " · peak memory " + Figures.bytes(Double(profile.peakMemory)) }
        var lines = [first,
                     profile.phases.isEmpty ? "" : "Phases: " + profile.phases.map { "\($0.phase) \(ms($0.seconds))" }.joined(separator: ", "),
                     profile.indexes.isEmpty ? "No index is used." : "Indexes used: " + profile.indexes.joined(separator: ", "),
                     profile.rules.isEmpty ? "No optimizer rules applied." : "Optimizer rules: " + profile.rules.joined(separator: ", ")]
        lines += profile.warnings.map { "Warning: " + $0 }
        return lines
    }
}
