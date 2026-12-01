import SwiftUI

/// The Redis views beyond the key browser (README, Redis): the live server card, slow log and latency, streams,
/// Pub/Sub, the command console and the cluster, each an InsightSheet opened from the header.
struct RedisExtraButtons: View {
    let session: RedisWorkspace

    var body: some View {
        RedisLiveButton(session: session)
        InsightButton(label: "Slow log", systemImage: "tortoise",
                      help: "The slow log (SLOWLOG GET 128) and latency events with their history (LATENCY LATEST and HISTORY)",
                      title: "Show this Redis server's slow log and latency events", subtitle: "Slow log and latency",
                      load: { [session] in RedisLatency.report(try await session.latency()) })
        RedisStreamsButton(session: session)
        RedisPubSubButton(session: session)
        RedisConsoleButton(session: session)
        RedisClusterButton(session: session)
    }
}

/// Calls reload every few seconds while the sheet is open, and says so.
struct RedisRepeat: View {
    let seconds: Double
    let reload: () -> Void

    var body: some View {
        Text("Read again every \(Int(seconds)) seconds while this sheet is open.")
            .font(.trail(12)).foregroundStyle(.secondary)
            .task {
                while !Task.isCancelled {
                    try? await Task.sleep(nanoseconds: UInt64(seconds * 1_000_000_000))
                    if Task.isCancelled { break }
                    reload()
                }
            }
    }
}

/// The live server card's samples, kept while its sheet is open. Changed on the main actor only.
final class RedisLiveHistory: ObservableObject, @unchecked Sendable {
    var samples: [RedisLive.Sample] = []
}

struct RedisLiveButton: View {
    let session: RedisWorkspace
    @StateObject private var history = RedisLiveHistory()
    @State private var showing = false

    var body: some View {
        Button { history.samples = []; showing = true } label: { Label("Live", systemImage: "waveform.path.ecg") }
            .help("Memory, fragmentation, operations per second, hit rate and clients from INFO every 2 seconds, drawn as sparklines")
            .accessibilityLabel("Show this Redis server live")
            .sheet(isPresented: $showing) {
                InsightSheet(title: "Show this Redis server live", subtitle: "Live server",
                             load: { [session, history] in try await Self.read(session, history) },
                             tools: { reload in AnyView(RedisRepeat(seconds: Double(RedisLive.intervalSeconds), reload: reload)) })
            }
    }

    @MainActor
    private static func read(_ session: RedisWorkspace, _ history: RedisLiveHistory) async throws -> InsightReport {
        let sample = try await session.liveSample()
        history.samples = RedisLive.add(history.samples, sample)
        return RedisLive.report(history.samples)
    }
}

struct RedisStreamsButton: View {
    let session: RedisWorkspace
    @StateObject private var inputs = SearchInputs()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("Streams", systemImage: "arrow.right.arrow.left") }
            .help("A stream's consumer groups with their lag and pending entries, its consumers, and the ones that look stuck (XINFO, XPENDING)")
            .accessibilityLabel("Show this Redis database's streams and consumer groups")
            .sheet(isPresented: $showing) {
                InsightSheet(title: "Show this Redis database's streams and consumer groups", subtitle: "Streams and consumer groups",
                             load: { [session, inputs] in try await Self.read(session, inputs) },
                             tools: { [inputs] reload in AnyView(RedisStreamTools(inputs: inputs, reload: reload)) })
            }
    }

    @MainActor
    private static func read(_ session: RedisWorkspace, _ inputs: SearchInputs) async throws -> InsightReport {
        let read = try await session.streamsRead(target: inputs.target)
        inputs.targets = read.targets
        inputs.target = read.target
        return read.report
    }
}

struct RedisStreamTools: View {
    @ObservedObject var inputs: SearchInputs
    let reload: () -> Void

    var body: some View {
        HStack(alignment: .bottom, spacing: 10) {
            Picker("Stream", selection: $inputs.target) {
                ForEach(inputs.targets, id: \.self) { Text($0).tag($0) }
            }
            .frame(minWidth: 320)
            .disabled(inputs.targets.isEmpty)
            Button("Read", action: reload).buttonStyle(.trailPrimary)
                .disabled(inputs.targets.isEmpty)
                .accessibilityLabel("Read the chosen stream")
        }
    }
}

/// The Pub/Sub sheet's input and its live subscription. Changed on the main actor only.
final class RedisPubSubState: ObservableObject, @unchecked Sendable {
    @Published var text = ""
    @Published var listener: RedisListener?
    @Published var listening = false
    @Published var problem = ""

    func stop() {
        listener?.stop()
        listening = false
    }
}

struct RedisPubSubButton: View {
    let session: RedisWorkspace
    @StateObject private var state = RedisPubSubState()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("Pub/Sub", systemImage: "dot.radiowaves.left.and.right") }
            .help("Active channels and subscribers (PUBSUB), and a live view of a channel or pattern on a connection of its own")
            .accessibilityLabel("Show this Redis server's Pub/Sub channels and listen to one")
            .sheet(isPresented: $showing, onDismiss: { state.stop(); state.listener = nil }) {
                InsightSheet(title: "Show this Redis server's Pub/Sub channels and listen to one", subtitle: "Pub/Sub",
                             load: { [session, state] in try await Self.read(session, state) },
                             tools: { [session, state] reload in AnyView(RedisPubSubTools(session: session, state: state, reload: reload)) })
            }
    }

    @MainActor
    private static func read(_ session: RedisWorkspace, _ state: RedisPubSubState) async throws -> InsightReport {
        RedisPubSub.report(try await session.pubSub(), state.listener?.feed)
    }
}

struct RedisPubSubTools: View {
    let session: RedisWorkspace
    @ObservedObject var state: RedisPubSubState
    let reload: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .bottom, spacing: 10) {
                TextField("Channel or pattern", text: $state.text, prompt: Text("cowboy:news   or   cowboy:*"))
                    .trailField(mono: true).frame(minWidth: 300)
                    .accessibilityLabel("Channels or patterns to listen to")
                    .onSubmit(listen)
                if state.listening {
                    Button("Stop") { state.stop(); reload() }
                        .accessibilityLabel("Stop listening")
                } else {
                    Button("Listen", action: listen).buttonStyle(.trailPrimary)
                        .disabled(state.text.trimmingCharacters(in: .whitespaces).isEmpty)
                        .accessibilityLabel("Listen to the channels or patterns")
                }
            }
            if !state.problem.isEmpty {
                Text(state.problem).font(.trail(12)).foregroundStyle(.secondary)
            }
        }
        .task(id: state.listening) {
            // While listening the messages are read again every second.
            while state.listening && !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                if Task.isCancelled { break }
                reload()
            }
        }
        .onDisappear { state.stop() }
    }

    private func listen() {
        let text = state.text
        Task { @MainActor in
            state.stop()
            do {
                state.listener = try await session.listen(text)
                state.listening = true
                state.problem = ""
            } catch {
                state.problem = error.localizedDescription
            }
            reload()
        }
    }
}

/// The console's command line, completions and syntax help. Changed on the main actor only.
final class RedisConsoleState: ObservableObject, @unchecked Sendable {
    @Published var line = ""
    @Published var hint = ""
    @Published var suggestions: [String] = []
    var submitted = ""
}

struct RedisConsoleButton: View {
    let session: RedisWorkspace
    @StateObject private var state = RedisConsoleState()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("Console", systemImage: "terminal") }
            .help("Run Redis read commands, with completion and syntax help; commands the server flags as writing or administrative are refused")
            .accessibilityLabel("Open the Redis command console")
            .sheet(isPresented: $showing) {
                InsightSheet(title: "Open the Redis command console", subtitle: "Command console",
                             load: { [session, state] in try await Self.read(session, state) },
                             tools: { [session, state] reload in AnyView(RedisConsoleTools(session: session, state: state, reload: reload)) })
            }
    }

    @MainActor
    private static func read(_ session: RedisWorkspace, _ state: RedisConsoleState) async throws -> InsightReport {
        let line = state.submitted
        if line.trimmingCharacters(in: .whitespaces).isEmpty {
            return InsightReport(facts: [], figure: nil, caption: "Type a read command, such as GET shipment:summary or XINFO GROUPS stream:orders, and press Return. Commands the server flags as writing or administrative are refused before they are sent.", sections: [])
        }
        return RedisConsole.report(try await session.runCommand(line))
    }
}

struct RedisConsoleTools: View {
    let session: RedisWorkspace
    @ObservedObject var state: RedisConsoleState
    let reload: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .bottom, spacing: 10) {
                TextField("Command", text: $state.line, prompt: Text("GET shipment:summary"))
                    .trailField(mono: true).frame(minWidth: 420)
                    .accessibilityLabel("Redis command")
                    .onSubmit(run)
                Button("Run", action: run).buttonStyle(.trailPrimary)
                    .disabled(state.line.trimmingCharacters(in: .whitespaces).isEmpty)
                    .accessibilityLabel("Run the command")
            }
            if !state.suggestions.isEmpty {
                HStack(spacing: 6) {
                    ForEach(state.suggestions, id: \.self) { suggestion in
                        Button(suggestion) { state.line = suggestion + " " }
                            .font(.trail(12))
                            .accessibilityLabel("Complete with \(suggestion)")
                    }
                }
            }
            Text(state.hint.isEmpty ? " " : state.hint).font(.trail(12)).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true).textSelection(.enabled)
        }
        .onChange(of: state.line) { line in update(line) }
    }

    private func run() {
        state.submitted = state.line
        reload()
    }

    private func update(_ line: String) {
        Task { @MainActor in
            let names = (try? await session.commandNames()) ?? []
            let words = line.split(separator: " ", omittingEmptySubsequences: false)
            state.suggestions = words.count <= 2 && !line.isEmpty ? RedisConsole.complete(line, names).filter { $0 != line.trimmingCharacters(in: .whitespaces).uppercased() } : []
            let help = (try? await session.commandHelp(line)) ?? ""
            if state.line == line { state.hint = help }
        }
    }
}

/// The cluster sheet's key to look up. Changed on the main actor only.
final class RedisKeyInput: ObservableObject, @unchecked Sendable {
    @Published var key = ""
}

struct RedisClusterButton: View {
    let session: RedisWorkspace
    @StateObject private var input = RedisKeyInput()
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label("Cluster", systemImage: "square.grid.3x3") }
            .help("Redis Cluster shards, slot ranges and node health (CLUSTER SHARDS), and which slot and node a key belongs to")
            .accessibilityLabel("Show this Redis server's cluster shards and slots")
            .sheet(isPresented: $showing) {
                InsightSheet(title: "Show this Redis server's cluster shards and slots", subtitle: "Cluster",
                             load: { [session, input] in try await Self.read(session, input) },
                             tools: { [input] reload in AnyView(RedisClusterTools(input: input, reload: reload)) })
            }
    }

    @MainActor
    private static func read(_ session: RedisWorkspace, _ input: RedisKeyInput) async throws -> InsightReport {
        RedisCluster.report(try await session.clusterState(key: input.key))
    }
}

struct RedisClusterTools: View {
    @ObservedObject var input: RedisKeyInput
    let reload: () -> Void

    var body: some View {
        HStack(alignment: .bottom, spacing: 10) {
            TextField("Key", text: $input.key, prompt: Text("{cargo}:north"))
                .trailField(mono: true).frame(minWidth: 300)
                .accessibilityLabel("Key to find the slot of")
                .onSubmit(reload)
            Button("Find slot", action: reload).buttonStyle(.trailPrimary)
                .accessibilityLabel("Find the key's slot and owner")
        }
    }
}
