import Foundation

/// The slow log and latency monitor (README, Redis slow log and latency): SLOWLOG GET 128 with each command's
/// duration, arguments and client, and LATENCY LATEST with each event's LATENCY HISTORY drawn as a chart. Both are
/// admin commands the account needs permission for; the view says so when it hasn't, and says when latency
/// monitoring is off (latency-monitor-threshold 0).
enum RedisLatency {
    static let slowLogCount = 128
    static let slowLogDenied = "Reading the slow log needs the SLOWLOG GET permission (+slowlog|get) for this account."
    static let latencyDenied = "Reading latency events needs the LATENCY LATEST and LATENCY HISTORY permissions (+latency|latest, +latency|history) for this account."
    static let monitorOff = "Latency monitoring is off: latency-monitor-threshold is 0, so Redis records no latency events. An administrator can turn it on with CONFIG SET latency-monitor-threshold <milliseconds>."

    struct SlowEntry: Sendable {
        var id: Int64, time: Int64, micros: Int64
        var arguments: [String]
        var client: String, name: String
    }

    struct Event: Sendable {
        var name: String
        var time: Int64, latest: Int64, max: Int64
    }

    struct Reading: Sendable {
        var server = ""
        var slow: [SlowEntry] = []
        var slowLength: Int64 = -1
        var slowNote = ""
        /// slowlog-log-slower-than in microseconds when the account may read it, else empty.
        var slowerThan = ""
        var events: [Event] = []
        var history: [String: [(time: Int64, milliseconds: Int64)]] = [:]
        var latencyNote = ""
        /// latency-monitor-threshold in milliseconds when known (CONFIG GET or LATENCY DOCTOR), else empty.
        var threshold = ""
    }

    /// A SLOWLOG GET entry: id, Unix time, microseconds, arguments, and (Redis 4+) client address and name.
    static func parseSlow(_ entry: RedisNode) -> SlowEntry? {
        let parts = entry.all
        guard parts.count >= 4 else { return nil }
        return SlowEntry(id: parts[0].number, time: parts[1].number, micros: parts[2].number, arguments: parts[3].all.map(\.value),
                         client: parts.count > 4 ? parts[4].value : "", name: parts.count > 5 ? parts[5].value : "")
    }

    /// A LATENCY LATEST row: event name, Unix time of the latest spike, its milliseconds, the most ever.
    static func parseEvent(_ row: RedisNode) -> Event? {
        let parts = row.all
        guard parts.count >= 4 else { return nil }
        return Event(name: parts[0].value, time: parts[1].number, latest: parts[2].number, max: parts[3].number)
    }

    /// Monitoring is off when the threshold reads 0, or when LATENCY DOCTOR says it's disabled.
    static func thresholdFromDoctor(_ doctor: String) -> String {
        doctor.lowercased().contains("latency monitoring is disabled") ? "0" : ""
    }

    /// A command line as the slow log keeps it: arguments quoted when they hold spaces, clipped.
    static func command(_ arguments: [String]) -> String {
        let text = arguments.map { a in
            a.isEmpty || a.contains(where: \.isWhitespace) ? "\"" + a.replacingOccurrences(of: "\"", with: "\\\"") + "\"" : a
        }.joined(separator: " ")
        return text.count > 200 ? String(text.prefix(200)) + "…" : text
    }

    private static func clock(_ unix: Int64) -> String { unix <= 0 ? "" : RedisFigures.clock(Double(unix), "yyyy-MM-dd HH:mm:ss") }

    static func report(_ reading: Reading) -> InsightReport {
        let slowest = reading.slow.max { $0.micros < $1.micros }
        let monitor = reading.threshold == "0" ? "Off (latency-monitor-threshold is 0)"
            : !reading.threshold.isEmpty ? "On · events over \(reading.threshold) ms"
            : !reading.events.isEmpty ? "On" : ""
        var entries = ""
        if reading.slowNote.isEmpty {
            entries = reading.slowLength >= 0 && reading.slowLength > Int64(reading.slow.count)
                ? "\(RedisFigures.grouped(reading.slow.count)) newest of \(RedisFigures.grouped(reading.slowLength))" : RedisFigures.grouped(reading.slow.count)
        }
        let slower = reading.slowerThan.isEmpty ? "" : reading.slowerThan == "-1" ? "Never (slow log off)" : Figures.micros(Double(reading.slowerThan) ?? .nan)
        let facts = ServerFacts.kept([
            ("Server", reading.server),
            ("Slow log entries", entries),
            ("Logged when slower than", slower),
            ("Slowest logged", slowest.map { "\(Figures.micros(Double($0.micros))) · \(command(Array($0.arguments.prefix(3))))" } ?? ""),
            ("Latency monitor", monitor),
            ("Latency events", reading.latencyNote.isEmpty ? RedisFigures.grouped(reading.events.count) : "")
        ])
        var figure: Figure?
        var caption: String
        if reading.history.values.contains(where: { !$0.isEmpty }) {
            var series: [RedisFigures.Series] = []
            for (i, name) in reading.history.keys.sorted(by: { $0.utf8.lexicographicallyPrecedes($1.utf8) }).enumerated() {
                let points = (reading.history[name] ?? []).map { (x: Double($0.time), y: Double($0.milliseconds)) }
                series.append(RedisFigures.Series(name: name, points: points, role: Figures.series(i)))
            }
            figure = RedisFigures.lines(series, width: 860, height: 260, unit: "ms")
            caption = "Each line is a latency event from LATENCY HISTORY: the spikes over latency-monitor-threshold Redis recorded for it, in milliseconds, at most one a second and the last 160 kept."
        } else if !reading.slow.isEmpty {
            let top = Array(reading.slow.sorted { $0.micros > $1.micros }.prefix(12))
            let most = max(1, Double(top[0].micros))
            figure = Figures.bars(top.map { e in
                Figures.BarRow(label: command(Array(e.arguments.prefix(2))), segments: [Figures.Segment(share: Double(e.micros) / most, role: "accent", tip: "")],
                               right: Figures.micros(Double(e.micros)), key: "", tip: "\(command(e.arguments)) · \(Figures.micros(Double(e.micros))) at \(clock(e.time))")
            }, width: 860, labelWidth: 260)
            caption = (reading.threshold == "0" ? monitorOff + " " : !reading.latencyNote.isEmpty ? reading.latencyNote + " " : "No latency events are recorded. ") +
                "The bars are the slowest commands in the slow log; durations are the command's own execution time, not counting network or queueing."
        } else {
            caption = !reading.slowNote.isEmpty && !reading.latencyNote.isEmpty ? reading.slowNote + " " + reading.latencyNote
                : reading.threshold == "0" ? monitorOff + " The slow log is empty." : "The slow log is empty and no latency events are recorded."
        }
        var slow = Figures.table(["ID", "Time", "Duration", "Command", "Client", "Client name"])
        for e in reading.slow {
            RedisFigures.add(&slow, [String(e.id), clock(e.time), Figures.micros(Double(e.micros)), command(e.arguments), e.client, e.name])
        }
        var events = Figures.table(["Event", "Latest at", "Latest", "Most ever", "Samples kept"])
        for e in reading.events {
            RedisFigures.add(&events, [e.name, clock(e.time), "\(RedisFigures.grouped(e.latest)) ms", "\(RedisFigures.grouped(e.max)) ms",
                                       reading.history[e.name].map { RedisFigures.grouped($0.count) } ?? ""])
        }
        let slowNote = !reading.slowNote.isEmpty ? reading.slowNote : reading.slow.isEmpty ? "The slow log is empty."
            : "Commands slower than slowlog-log-slower-than, newest first, from SLOWLOG GET 128. Redis keeps at most 32 arguments of each, and 128 characters of each argument."
        let eventNote = !reading.latencyNote.isEmpty ? reading.latencyNote : reading.threshold == "0" ? monitorOff
            : reading.events.isEmpty ? "No event has crossed latency-monitor-threshold since the server started or the monitor was reset."
            : "Latency events from LATENCY LATEST: the newest spike and the worst one for each."
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [
            InsightSection(title: "Slow log", note: slowNote, table: slow),
            InsightSection(title: "Latency events", note: eventNote, table: events)
        ])
    }
}
