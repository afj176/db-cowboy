import Foundation

/// Pub/Sub (README, Redis Pub/Sub): the active channels with their subscriber counts (PUBSUB CHANNELS and NUMSUB),
/// the pattern subscription count (PUBSUB NUMPAT) and shard channels, and a live view of the messages on a channel or
/// pattern, received on a connection of its own with SUBSCRIBE or PSUBSCRIBE. Subscribing only reads; the view keeps
/// the newest messages and stops when asked.
enum RedisPubSub {
    static let messagesKept = 500
    static let channelLimit = 500
    static let listDenied = "Listing channels needs the PUBSUB CHANNELS, NUMSUB and NUMPAT permissions (+pubsub|channels, +pubsub|numsub, +pubsub|numpat) for this account."
    static let listenDenied = "Listening needs the SUBSCRIBE and PSUBSCRIBE permissions and access to the channels (&* or allchannels) for this account."

    struct Message: Sendable, Equatable {
        var at: Date
        var channel: String
        var pattern: String
        var payload: String
    }

    struct Overview: Sendable {
        var server = ""
        var channels: [(channel: String, subscribers: Int64)] = []
        var patterns: Int64 = -1
        var shardChannels: [String] = []
        var note = ""
    }

    /// What a listen subscribes to: words with glob characters (*, ? or [) are patterns for PSUBSCRIBE, the rest are
    /// channels for SUBSCRIBE.
    static func targets(_ text: String) throws -> (channels: [String], patterns: [String]) {
        var channels: [String] = [], patterns: [String] = []
        var seen = Set<String>()
        for word in text.split(whereSeparator: \.isWhitespace).map(String.init) where seen.insert(word).inserted {
            if word.contains(where: { "*?[".contains($0) }) { patterns.append(word) } else { channels.append(word) }
        }
        if channels.count + patterns.count == 0 { throw RedisFailure("Enter a channel, or a pattern such as news:*.") }
        if channels.count + patterns.count > 20 { throw RedisFailure("Listen to at most 20 channels and patterns at once.") }
        return (channels, patterns)
    }

    /// The messages a live view holds: the newest `messagesKept`, with a count of all received. Safe to add from the
    /// receiving task while the view reads.
    final class Feed: @unchecked Sendable {
        private let lock = NSLock()
        private var messages: [Message] = []
        private var count: Int64 = 0
        private var listeningNow = true
        private var problemNow = ""
        let target: String
        let started = Date()

        init(target: String) { self.target = target }

        var received: Int64 { lock.lock(); defer { lock.unlock() }; return count }
        var listening: Bool {
            get { lock.lock(); defer { lock.unlock() }; return listeningNow }
            set { lock.lock(); listeningNow = newValue; lock.unlock() }
        }
        var problem: String {
            get { lock.lock(); defer { lock.unlock() }; return problemNow }
            set { lock.lock(); problemNow = newValue; lock.unlock() }
        }

        func add(_ message: Message) {
            lock.lock()
            count += 1
            messages.insert(message, at: 0)
            if messages.count > RedisPubSub.messagesKept { messages.removeLast(messages.count - RedisPubSub.messagesKept) }
            lock.unlock()
        }

        /// Newest first.
        func newest() -> [Message] { lock.lock(); defer { lock.unlock() }; return messages }
    }

    static func clip(_ payload: String) -> String { payload.count > 400 ? String(payload.prefix(400)) + "…" : payload }

    static func report(_ overview: Overview, _ feed: Feed?) -> InsightReport {
        let messages = feed?.newest() ?? []
        var listening = "Nothing yet"
        var received = ""
        if let feed {
            listening = "\(feed.target) · \(feed.listening ? "since" : "stopped, started") \(RedisFigures.clock(feed.started.timeIntervalSince1970, "HH:mm:ss"))"
            received = feed.received > Int64(messages.count) ? "\(RedisFigures.grouped(feed.received)) · newest \(RedisFigures.grouped(messages.count)) kept"
                : RedisFigures.grouped(feed.received)
        }
        let active = !overview.note.isEmpty ? "" : overview.channels.count >= channelLimit ? "\(RedisFigures.grouped(channelLimit)) or more" : RedisFigures.grouped(overview.channels.count)
        let facts = ServerFacts.kept([
            ("Server", overview.server),
            ("Active channels", active),
            ("Pattern subscriptions", overview.patterns < 0 ? "" : RedisFigures.grouped(overview.patterns)),
            ("Shard channels", overview.shardChannels.isEmpty ? "" : RedisFigures.grouped(overview.shardChannels.count)),
            ("Listening to", listening),
            ("Messages received", received)
        ])
        var figure: Figure?
        var caption: String
        if !messages.isEmpty {
            var counts: [String: Int] = [:]
            for m in messages { counts[m.channel, default: 0] += 1 }
            let top = counts.map { (channel: $0.key, count: $0.value) }
                .sorted { $0.count != $1.count ? $0.count > $1.count : $0.channel.utf8.lexicographicallyPrecedes($1.channel.utf8) }.prefix(15)
            let most = Double(top.first?.count ?? 1)
            figure = Figures.bars(top.map { c in
                Figures.BarRow(label: c.channel, segments: [Figures.Segment(share: Double(c.count) / most, role: "teal", tip: "")],
                               right: "\(RedisFigures.grouped(c.count)) messages", key: c.channel, tip: "\(c.channel) · \(RedisFigures.grouped(c.count)) of the kept messages")
            }, width: 860, labelWidth: 220)
            caption = "Messages per channel among the ones kept."
        } else if !overview.channels.isEmpty {
            let top = overview.channels.sorted { $0.subscribers != $1.subscribers ? $0.subscribers > $1.subscribers : $0.channel.utf8.lexicographicallyPrecedes($1.channel.utf8) }.prefix(15)
            let most = max(1, Double(top.first?.subscribers ?? 1))
            figure = Figures.bars(top.map { c in
                Figures.BarRow(label: c.channel, segments: [Figures.Segment(share: Double(c.subscribers) / most, role: "series:1", tip: "")],
                               right: "\(RedisFigures.grouped(c.subscribers)) subscribers", key: c.channel, tip: "\(c.channel) · \(RedisFigures.grouped(c.subscribers)) subscribers")
            }, width: 860, labelWidth: 220)
            caption = "Channels with the most subscribers, from PUBSUB NUMSUB. Pattern subscriptions aren't counted per channel."
        } else {
            caption = !overview.note.isEmpty ? overview.note : "No channel has a subscriber right now."
        }
        if let problem = feed?.problem, !problem.isEmpty { caption = problem + " " + caption }
        caption += " Listen opens a connection of its own with SUBSCRIBE (or PSUBSCRIBE for a pattern); it only receives, and keeps the newest " +
            "\(RedisFigures.grouped(messagesKept)) messages until Stop."
        var table = Figures.table(["Received", "Channel", "Pattern", "Message"])
        for m in messages { RedisFigures.add(&table, [RedisFigures.clock(m.at.timeIntervalSince1970, "HH:mm:ss.SSS"), m.channel, m.pattern, clip(m.payload)]) }
        var channels = Figures.table(["Channel", "Subscribers"])
        for c in overview.channels { RedisFigures.add(&channels, [c.channel, RedisFigures.grouped(c.subscribers)]) }
        for shard in overview.shardChannels { RedisFigures.add(&channels, [shard + " (shard channel)", ""]) }
        return InsightReport(facts: facts, figure: figure, caption: caption, sections: [
            InsightSection(title: "Messages", note: feed == nil ? "Enter a channel or pattern and choose Listen." : messages.isEmpty ? "No messages yet." : "Newest first.", table: table),
            InsightSection(title: "Channels", note: !overview.note.isEmpty ? overview.note : "Channels with at least one subscriber, from PUBSUB CHANNELS and NUMSUB.", table: channels)
        ])
    }
}
