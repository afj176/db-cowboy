import AppKit
import SwiftUI

struct RedisView: View {
    enum InspectorTab: Hashable { case entries, details, ttl }
    private enum PageMove: Sendable { case first, previous, next }

    private let startup: EngineStartupProbe?
    @State private var endpoint = ""
    @State private var editingConnection = false
    @Binding private var session: RedisWorkspace?
    @Binding private var keys: RedisWorkspace.Keys
    @Binding private var keyGroups: [RedisWorkspace.KeyGroup]
    @Binding private var collapsedKeyGroups: Set<Data>
    @Binding private var detail: RedisWorkspace.Inspection?
    @Binding private var selection: Int?
    @Binding private var chosenEntry: Int?
    @Binding private var inspectorTab: InspectorTab
    @Binding private var keyPattern: String
    @Binding private var fieldPattern: String
    @Binding private var scannedPattern: String
    @Binding private var inspectedPattern: String
    @Binding private var status: String
    @Binding private var operation: Task<Void, Never>?
    @Binding private var keyStarts: [String]
    @Binding private var entryStarts: [String]
    /// Reviewed typed edits (README, Redis): the staged batch and the "Enable edits" toggle of the selected key.
    @Binding private var edits: RedisEditBatch
    @Binding private var editsEnabled: Bool
    @State private var editRequest: RedisEditRequest?
    @State private var reviewingEdits = false
    @State private var editCluster = false
    @State private var editNotice: EditNotice?

    struct EditNotice: Identifiable {
        let id = UUID()
        let title: String
        let message: String
    }

    struct WorkspaceState {
        var edits = RedisEditBatch()
        var editsEnabled = false
        var session: RedisWorkspace?
        var keys = RedisWorkspace.Keys()
        var keyGroups: [RedisWorkspace.KeyGroup] = []
        var collapsedKeyGroups: Set<Data> = []
        var detail: RedisWorkspace.Inspection?
        var selection: Int?
        var chosenEntry: Int?
        var inspectorTab = InspectorTab.entries
        var keyPattern = "*"
        var fieldPattern = "*"
        var scannedPattern = "*"
        var inspectedPattern = "*"
        var status = "Enter a Redis connection URI."
        var operation: Task<Void, Never>?
        var keyStarts = ["0"]
        var entryStarts = ["0"]
    }

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil) {
        self.startup = startup
        _session = state.session
        _keys = state.keys
        _keyGroups = state.keyGroups
        _collapsedKeyGroups = state.collapsedKeyGroups
        _detail = state.detail
        _selection = state.selection
        _chosenEntry = state.chosenEntry
        _inspectorTab = state.inspectorTab
        _keyPattern = state.keyPattern
        _fieldPattern = state.fieldPattern
        _scannedPattern = state.scannedPattern
        _inspectedPattern = state.inspectedPattern
        _status = state.status
        _operation = state.operation
        _keyStarts = state.keyStarts
        _entryStarts = state.entryStarts
        _edits = state.edits
        _editsEnabled = state.editsEnabled
    }

    var body: some View {
        HStack(spacing: 0) {
            sidebar
            EngineMain(tabs: tabs) {
                if let session {
                    keyPane(session).disabled(operation != nil)
                } else {
                    EngineConnectPane(engine: .redis) { connectionForm(switching: false) }
                }
            }
            if let session, selectedKey != nil { keyInspector(session) }
        }
        .frame(minWidth: 810, minHeight: 560)
            .sheet(item: $editRequest) { request in
                RedisEditSheet(request: request) { draft in
                    if let session { stageEdit(draft, session: session) }
                }
            }
            .sheet(isPresented: $reviewingEdits) { editReview }
            .alert(item: $editNotice) { notice in
                Alert(title: Text(notice.title), message: Text(notice.message), dismissButton: .default(Text("OK")))
            }
            .onDisappear { operation?.cancel() }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
    }

    private var selectedKey: Data? {
        guard let selection, keys.values.indices.contains(selection) else { return nil }
        return keys.values[selection]
    }

    private var sidebar: some View {
        EngineSidebar(engine: .redis, connected: session != nil, fallback: session?.databaseName ?? "Redis",
                      detail: session.map { "Redis · \($0.identity)" } ?? "", busy: operation != nil, draft: endpoint,
                      switching: $editingConnection, switchForm: AnyView(connectionForm(switching: true)),
                      report: { status = $0 }, open: { endpoint = $0; connect() }, disconnect: disconnect) {
            if let session { keyBrowser(session).disabled(operation != nil) }
        }
    }

    private var tabs: [TrailTab] {
        if let key = selectedKey {
            return [TrailTab(id: "key", title: RedisWorkspace.display(key), systemImage: "key", active: true,
                             select: {}, close: { selection = nil })]
        }
        if let session {
            return [TrailTab(id: "database", title: session.databaseName, systemImage: "cylinder", active: true, select: {})]
        }
        return [TrailTab(id: "connect", title: "Connect", systemImage: "bolt.horizontal", active: true, select: {})]
    }

    private var headerBadge: String? {
        guard session != nil else { return nil }
        guard selectedKey != nil else { return "Database" }
        guard let detail, detail.type != "none" else { return "Key" }
        return detail.type.capitalized
    }

    /// "6 fields · expires in 2 h 14 m".
    private var headerMeta: String? {
        guard selectedKey != nil, let detail, detail.type != "none" else { return nil }
        var parts: [String] = []
        if let count = detail.count { parts.append("\(count.formatted()) \(countLabel(detail).lowercased())") }
        parts.append(detail.ttl >= 0 ? "expires in \(RedisWorkspace.describeExpiration(detail.ttl))" :
                        RedisWorkspace.describeExpiration(detail.ttl))
        return parts.joined(separator: " · ")
    }

    @MainActor
    private func verifyStartup(_ probe: EngineStartupProbe) async throws {
        endpoint = probe.address
        keyPattern = "shipment:2048"
        connect()
        await operation?.value
        guard let session, session.databaseName == "db3" else {
            throw EngineStartupProbe.Failure("The fixture did not connect to Redis database 3.")
        }
        let fixtureKey = Data("shipment:2048".utf8)
        for _ in 0..<20 {
            if keys.values.contains(fixtureKey) || keys.cursor == "0" { break }
            scan(session, move: .next)
            await operation?.value
        }
        guard let index = keys.values.firstIndex(of: fixtureKey) else {
            throw EngineStartupProbe.Failure("The selected scan did not find the fixture hash.")
        }
        selection = index
        try await probe.wait("the hash inspector") { operation == nil && detail != nil }
        guard let displayed = detail, displayed.type == "hash", displayed.ttl > 0, displayed.entries.count == 4 else {
            throw EngineStartupProbe.Failure("The hash inspector did not show all fields and the key TTL.")
        }
        // Reviewed edits, read-only: off when the key opened; on offers the hash's actions; off again stages nothing.
        guard !editsEnabled, edits.isEmpty, editActions.isEmpty else {
            throw EngineStartupProbe.Failure("Redis edits were not off when shipment:2048 opened.")
        }
        setEdits(true, session: session)
        guard editsEnabled, status.hasPrefix("Edits on for shipment:2048"), editActions.map(\.title).contains("Set field…") else {
            throw EngineStartupProbe.Failure("Turning Redis edits on did not offer the hash's edits.")
        }
        setEdits(false, session: session)
        guard !editsEnabled, edits.isEmpty, editActions.isEmpty else {
            throw EngineStartupProbe.Failure("Redis edits did not turn off.")
        }

        fieldPattern = "dest*"
        keyPattern = "missing:*"
        guard !matchesKeyPattern, !matchesFieldPattern, detail?.entries.count == 4 else {
            throw EngineStartupProbe.Failure("Editing the patterns did not retain the previous scan and read.")
        }
        inspect(session, move: .first)
        await operation?.value
        guard matchesFieldPattern, detail?.entries.map(\.value) == ["Salt Lake City"] else {
            throw EngineStartupProbe.Failure("Refreshing the hash did not apply the new field pattern.")
        }
        scan(session, move: .first)
        await operation?.value
        guard matchesKeyPattern, keys.values.isEmpty, detail == nil else {
            throw EngineStartupProbe.Failure("A fresh scan did not replace the prior keys and inspector state.")
        }

        keyPattern = "scan:*"
        scan(session, move: .first)
        await operation?.value
        let firstKeys = keys.values
        scan(session, move: .next)
        await operation?.value
        guard keyStarts.count == 2 else { throw EngineStartupProbe.Failure("The second scan page lost its starting cursor.") }
        keyPattern = "different:*"
        scan(session, move: .previous)
        guard operation == nil, keyStarts.count == 2 else {
            throw EngineStartupProbe.Failure("Editing the pattern allowed a previous-page read.")
        }
        keyPattern = "scan:*"
        scan(session, move: .previous)
        await operation?.value
        guard keyStarts == ["0"], keys.values == firstKeys else {
            throw EngineStartupProbe.Failure("The previous key scan did not reread its original cursor.")
        }

        keyPattern = "page:list"
        scan(session, move: .first)
        await operation?.value
        for _ in 0..<20 where keys.values.isEmpty && keys.cursor != "0" {
            scan(session, move: .next)
            await operation?.value
        }
        guard let list = keys.values.firstIndex(of: Data("page:list".utf8)) else {
            throw EngineStartupProbe.Failure("The Redis fixture list was unavailable.")
        }
        selection = list
        try await probe.wait("the first list page") { operation == nil && detail?.entries.first?.value == "cargo-1" }
        inspect(session, move: .next)
        await operation?.value
        guard entryStarts.count == 2, detail?.entries.first?.value == "cargo-101" else {
            throw EngineStartupProbe.Failure("The second list page did not retain the previous starting cursor.")
        }
        guard var address = URLComponents(string: probe.address) else {
            throw EngineStartupProbe.Failure("The Redis fixture URL could not be edited.")
        }
        let originalPassword = address.password
        address.password = "incorrect-fixture-password"
        guard let rejected = address.string else { throw EngineStartupProbe.Failure("The rejected switch URL is invalid.") }
        endpoint = rejected
        connect()
        await operation?.value
        guard self.session?.databaseName == "db3", selection == list, entryStarts.count == 2,
              detail?.entries.first?.value == "cargo-101", endpoint == rejected else {
            throw EngineStartupProbe.Failure("The rejected Redis switch lost the current key or its page.")
        }
        inspect(session, move: .previous)
        await operation?.value
        guard entryStarts == ["0"], detail?.entries.first?.value == "cargo-1" else {
            throw EngineStartupProbe.Failure("The previous list page did not return to its original entries.")
        }

        address.password = originalPassword
        address.path = "/0"
        guard let accepted = address.string else { throw EngineStartupProbe.Failure("The database-zero switch URL is invalid.") }
        keyPattern = "unrelated"
        endpoint = accepted
        connect()
        await operation?.value
        guard self.session?.databaseName == "db0", keys.values == [Data("unrelated".utf8)], endpoint.isEmpty,
              selection == nil, detail == nil, keyStarts == ["0"], entryStarts == ["0"] else {
            throw EngineStartupProbe.Failure("The successful Redis switch carried over credentials, selection or paging state.")
        }
    }

    private func connectionForm(switching: Bool) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            if !switching { Text("Connect to Redis").font(.headline) }
            SecureField("Redis connection URI", text: $endpoint)
                .help("Use redis:// or rediss:// with an optional database number.")
            Text("Enter the URI for a standalone instance and a user with read access.")
                .foregroundStyle(.secondary)
            Button(switching ? "Switch connection" : "Connect", action: connect).keyboardShortcut(.defaultAction)
                .disabled(endpoint.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
        }.disabled(operation != nil)
    }

    private func keyBrowser(_ session: RedisWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailFindField(label: "Match keys", prompt: "*", text: $keyPattern, mono: true)
                .onSubmit { scan(session, move: .first) }
            HStack(spacing: 6) {
                Button("Scan") { scan(session, move: .first) }.keyboardShortcut(.return, modifiers: .command)
                Button { scan(session, move: .previous) } label: { Image(systemName: "chevron.left") }
                    .accessibilityLabel("Previous keys").help("Previous keys")
                    .disabled(keyStarts.count < 2 || !matchesKeyPattern)
                Button { scan(session, move: .next) } label: { Image(systemName: "chevron.right") }
                    .accessibilityLabel("Next keys").help("Next keys")
                    .disabled(keys.cursor == "0" || !matchesKeyPattern)
                Spacer()
            }
            .buttonStyle(.trail)
            .controlSize(.small)
            .padding(.horizontal, 12)
            .padding(.bottom, 4)
            if !matchesKeyPattern {
                Text("Showing the previous scan. Scan to apply the key pattern.")
                    .font(.trail(12)).foregroundStyle(.secondary).padding(.horizontal, 16).padding(.vertical, 4)
            }
            if keys.values.isEmpty {
                TrailEmptyState(text: "No matching keys on this page.", size: 72)
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 1) {
                        ForEach(keyGroups) { group in
                            keyGroupHeader(group, first: group.id == keyGroups.first?.id)
                            if !collapsedKeyGroups.contains(group.id) {
                                ForEach(group.indexes, id: \.self) { index in
                                    TrailSidebarRow(title: RedisWorkspace.display(keys.values[index]), mono: true,
                                                    selected: index == selection) { selection = index }
                                }
                            }
                        }
                    }
                    .padding(8)
                }
            }
        }
            .onChange(of: selection) { selected in
                // Edits are off whenever another key opens; a batch staged on another key stays for review.
                editsEnabled = false
                detail = nil
                chosenEntry = nil
                entryStarts = ["0"]
                inspectorTab = .entries
                fieldPattern = "*"
                if selected != nil { inspect(session, move: .first) }
            }
    }

    private func keyGroupHeader(_ group: RedisWorkspace.KeyGroup, first: Bool) -> some View {
        let collapsed = collapsedKeyGroups.contains(group.id)
        return Button {
            if collapsed { collapsedKeyGroups.remove(group.id) } else { collapsedKeyGroups.insert(group.id) }
        } label: {
            HStack(spacing: 6) {
                Image(systemName: collapsed ? "chevron.right" : "chevron.down").font(.system(size: 9, weight: .bold))
                    .foregroundStyle(.secondary).accessibilityHidden(true)
                TrailCaps("\(group.label) · \(group.indexes.count)")
                Spacer(minLength: 0)
            }
            .padding(EdgeInsets(top: first ? 8 : 14, leading: 10, bottom: 6, trailing: 10))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(collapsed ? "Expand \(group.label)" : "Collapse \(group.label)")
    }

    private func keyPane(_ session: RedisWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailObjectHeader(path: selectedKey == nil ? "Redis" : session.databaseName,
                              title: selectedKey.map { RedisWorkspace.display($0) } ?? session.databaseName,
                              mono: selectedKey != nil, type: headerBadge, meta: headerMeta) {
                EngineServerButton(title: "Redis", load: { [session] in try await session.serverStatus() })
                InsightButton(label: "Modules", systemImage: "puzzlepiece.extension",
                              help: "The loaded modules (JSON, Search, time series, probabilistic types), Search indexes and the module keys in a sample",
                              title: "Show this Redis server's modules, Search indexes and module keys", subtitle: "Modules, Search indexes and module keys",
                              load: { [session] in RedisModules.report(try await session.modules()) })
                SearchButton(title: "Search this Redis server's Search indexes and vector sets", subtitle: "Search indexes and vector sets",
                             help: "Search indexes and vector sets: full-text queries with FT.SEARCH, nearest neighbours with KNN and VSIM",
                             pickerLabel: "Index or vector set", prompt: "cold @kind:{fresh}   or   [0.1, 0.2, 0.3]",
                             load: { [session] target, text in try await session.search(target: target, text: text) })
                InsightButton(label: "Memory", systemImage: "memorychip",
                              help: "A treemap of key prefixes by memory, the biggest keys, and their encodings, from a sample of keys",
                              title: "Show where this Redis database's memory goes", subtitle: "Where this database's memory goes",
                              load: { [session] in RedisMemory.report(try await session.memory()) },
                              picked: { prefix in
                                  // A prefix lists its keys.
                                  guard operation == nil else { return false }
                                  keyPattern = RedisMemory.pattern(prefix)
                                  scan(session, move: .first)
                                  return true
                              })
                // Live server, slow log and latency, streams, Pub/Sub, console and cluster (README, Redis).
                RedisExtraButtons(session: session)
                EngineReadOnlyPill(engine: .redis, keyEdits: editsEnabled)
            }
            if let selection, keys.values.indices.contains(selection) {
                TrailViewBar {
                    if let detail {
                        TrailSegmented("Key view", selection: $inspectorTab, segments: [
                            TrailSegment(detail.type == "hash" ? "Fields" : "Entries", InspectorTab.entries),
                            TrailSegment("Key details", InspectorTab.details),
                            TrailSegment("TTL", InspectorTab.ttl)
                        ])
                    }
                } tools: {
                    Button("Copy key") { copyKey(keys.values[selection]) }
                    Button("Refresh key") { inspect(session, move: .first) }
                    // Key shape: a sorted set's scores, a geo set's positions, a HyperLogLog's estimate or a bitmap's bits.
                    InsightButton(label: "Shape", systemImage: "chart.bar.xaxis",
                                  help: "A sorted set's score histogram, a geo set's positions, a HyperLogLog's estimate or a bitmap's set bits",
                                  title: "Show the shape of this key", subtitle: "Key shape",
                                  load: { [session, key = keys.values[selection]] in RedisTypes.report(try await session.shape(key)) })
                }
                editsBar(session).padding(.horizontal, 24).padding(.top, 10)
                VStack(alignment: .leading, spacing: 10) {
                    if let detail {
                        if detail.type == "none" {
                            Text("The key has expired or been removed.").foregroundStyle(.secondary)
                        }
                        switch inspectorTab {
                        case .entries:
                            entryPreview(detail, key: keys.values[selection], session: session)
                        case .details:
                            LabeledContent("Logical database", value: session.databaseName)
                            if detail.type == "none" {
                                Text("Key unavailable")
                            } else {
                                LabeledContent("Type", value: RedisModules.typeName(detail.type))
                                if let count = detail.count {
                                    LabeledContent(countLabel(detail), value: count.formatted())
                                }
                            }
                        case .ttl:
                            Text(detail.ttl >= 0 ? "Expires in \(RedisWorkspace.describeExpiration(detail.ttl))" :
                                    RedisWorkspace.describeExpiration(detail.ttl))
                            if detail.ttl >= 0 {
                                LabeledContent("PTTL at last read", value: "\(detail.ttl.formatted()) ms")
                                Text("Refresh key to read the current TTL.").foregroundStyle(.secondary)
                            }
                        }
                    }
                    Spacer(minLength: 0)
                }
                .padding(.horizontal, 24)
                .padding(.vertical, 12)
            } else {
                if !edits.isEmpty { editsBar(session).padding(.horizontal, 24).padding(.top, 10) }
                TrailEmptyState(text: "Select a key to inspect its type, TTL and value.")
            }
        }
    }

    private func countLabel(_ detail: RedisWorkspace.Inspection) -> String {
        detail.type == "hash" ? "Fields" : detail.type == "string" ? "Bytes" : "Entries"
    }

    private func keyInspector(_ session: RedisWorkspace) -> some View {
        var facts: [EngineFact] = []
        if let detail, detail.type != "none" {
            facts.append(EngineFact("Type", detail.type.capitalized + (detail.count.map { " · \($0.formatted()) \(countLabel(detail).lowercased())" } ?? "")))
            facts.append(EngineFact(detail.ttl >= 0 ? "Expires in" : "Expiration", RedisWorkspace.describeExpiration(detail.ttl)))
        }
        facts.append(EngineFact("Logical database", session.databaseName))
        return EngineInspector(engine: .redis, "Key", title: selectedKey.map { RedisWorkspace.display($0) }, mono: true,
                               facts: facts)
    }

    private func entryPreview(_ detail: RedisWorkspace.Inspection, key: Data, session: RedisWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                if detail.type == "hash" {
                    TextField("Hash field pattern", text: $fieldPattern, prompt: Text("*"))
                        .onSubmit { inspect(session, move: .first) }
                }
                Button("Previous entries") { inspect(session, move: .previous) }
                    .disabled(entryStarts.count < 2 || (detail.type == "hash" && !matchesFieldPattern))
                Button("Next entries") { inspect(session, move: .next) }
                    .disabled(detail.cursor == "0" || (detail.type == "hash" && !matchesFieldPattern))
            }
            if detail.type == "hash" { hashCommands(key, cursor: detail.cursor) }
            if detail.type == "hash" && !matchesFieldPattern {
                Text("Showing the previous read. Refresh key to apply the field pattern.").font(.caption).foregroundStyle(.secondary)
            }
            List(detail.entries, selection: $chosenEntry) { entry in
                HStack(alignment: .firstTextBaseline) {
                    Text(entry.name).font(.trailMono(12.5)).lineLimit(1).frame(width: 170, alignment: .leading)
                    Text(entry.value).lineLimit(1)
                }
                .padding(.vertical, 6)
                .tag(entry.id)
            }
            .scrollContentBackground(.hidden)
            .trailPanel()
            if let chosenEntry, let entry = detail.entries.first(where: { $0.id == chosenEntry }) {
                VStack(alignment: .leading, spacing: 6) {
                    Text(entry.value).font(.trailMono(12.5))
                        .textSelection(.enabled).lineLimit(5)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(10).trailPanel()
                        .accessibilityLabel(Text("Selected value preview, \(entry.value)"))
                    Button("Copy value") {

                        NSPasteboard.general.clearContents()
                        status = NSPasteboard.general.setString(entry.value, forType: .string)
                            ? "Value preview copied." : "Could not copy the value preview."
                    }
                }
            }
        }
    }

    private func copyKey(_ key: Data) {
        let copy = RedisWorkspace.clipboardKey(key)
        NSPasteboard.general.clearContents()
        if NSPasteboard.general.setString(copy.text, forType: .string) {
            status = copy.escaped ? "Key copied as a Redis CLI argument." : "Key copied."
        } else {
            status = "Could not copy the key."
        }
    }

    private func hashCommands(_ key: Data, cursor: String) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Read-only command preview").font(.caption.weight(.semibold))
            Text("Refresh key").font(.caption)
            Text(RedisWorkspace.hashCommandPreview(key, filter: fieldPattern, cursor: "0"))
            if matchesFieldPattern && entryStarts.count > 1 {
                Text("Previous entries").font(.caption)
                Text(RedisWorkspace.hashCommandPreview(key, filter: fieldPattern, cursor: entryStarts[entryStarts.count - 2]))
            }
            if cursor != "0" && matchesFieldPattern {
                Text("Next entries").font(.caption)
                Text(RedisWorkspace.hashCommandPreview(key, filter: fieldPattern, cursor: cursor))
            }
        }.font(.system(.caption, design: .monospaced))
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
    }

    private func connect() {
        if blockedByEdits() { return }
        let address = endpoint.trimmingCharacters(in: .whitespacesAndNewlines)
        let pattern = keyPattern
        run("Opening Redis…", work: {
            let session = try RedisWorkspace(address: address)
            return (session, try await session.scan(pattern, cursor: "0", verifyStandalone: true))
        }) {
            session = $0.0
            editsEnabled = false
            EngineConnectionLibrary.shared.recordConnected(.redis, address: address)
            endpoint = ""
            editingConnection = false
            showKeys($0.1, pattern: pattern, starts: ["0"])
        }
    }

    private func pageStarts(_ history: [String], next: String, matches: Bool, move: PageMove) -> [String]? {
        switch move {
        case .first: return ["0"]
        case .previous where matches && history.count > 1: return Array(history.dropLast())
        case .next where matches && next != "0": return Array(history.suffix(100)) + [next]
        default: return nil
        }
    }

    private func scan(_ session: RedisWorkspace, move: PageMove) {
        guard let starts = pageStarts(keyStarts, next: keys.cursor, matches: matchesKeyPattern, move: move),
              let cursor = starts.last else { return }
        let pattern = keyPattern
        run("Scanning keys…", work: { try await session.scan(pattern, cursor: cursor) }) {
            showKeys($0, pattern: pattern, starts: starts)
        }
    }

    private func showKeys(_ page: RedisWorkspace.Keys, pattern: String, starts: [String]) {
        scannedPattern = pattern
        keyStarts = starts
        entryStarts = ["0"]
        selection = nil
        detail = nil
        chosenEntry = nil
        keys = page
        keyGroups = RedisWorkspace.groupKeys(page.values)
        collapsedKeyGroups = []
        status = "\(page.values.count) keys on this page" +
            (page.cursor == "0" ? " · Scan complete" : " · More keys available") +
            (page.limited ? " · Preview limited. Narrow the key pattern." : "")
    }

    private func inspect(_ session: RedisWorkspace, move: PageMove) {
        guard let selection, keys.values.indices.contains(selection) else { return }
        let expectedType = detail?.type
        guard let starts = pageStarts(entryStarts, next: detail?.cursor ?? "0",
                                  matches: expectedType != "hash" || matchesFieldPattern, move: move),
              let cursor = starts.last else { return }
        let key = keys.values[selection]
        let filter = fieldPattern
        run("Reading key…", work: {
            let result = try await session.inspect(key, filter: filter, cursor: cursor)
            if move != .first && result.type != expectedType {
                throw RedisFailure("The Redis key changed type or expired. Refresh key to start again.")
            }
            return result
        }) {
            detail = $0
            entryStarts = starts
            chosenEntry = $0.entries.first?.id
            inspectedPattern = filter
            status = "\($0.entries.count) entries displayed" + ($0.cursor == "0" ? "" : " · More entries available") +
                ($0.limited ? " · Preview limited" : "")
        }
    }

    private var matchesKeyPattern: Bool { RedisWorkspace.matchesScanPattern(keyPattern, scannedPattern) }
    private var matchesFieldPattern: Bool { RedisWorkspace.matchesScanPattern(fieldPattern, inspectedPattern) }

    private func run<Result: Sendable>(_ message: String, work: @escaping @Sendable () async throws -> Result,
                                       complete: @escaping (Result) -> Void) {
        guard operation == nil else { return }
        status = message
        operation = Task { @MainActor in
            defer { operation = nil }
            do {
                let result = try await work()
                try Task.checkCancellation()
                complete(result)
            } catch {
                status = Task.isCancelled ? "Redis operation stopped." : error.localizedDescription
            }
        }
    }

    // MARK: Reviewed edits (README, Redis)

    /// The selected key's actions while edits are on; none while they are off.
    private var editActions: [RedisEdits.Action] {
        guard editsEnabled, selectedKey != nil, let detail, detail.type != "none" else { return [] }
        return RedisEdits.actions(for: detail.type)
    }

    private var chosenDetailEntry: RedisWorkspace.Entry? {
        guard let chosenEntry, let detail else { return nil }
        return detail.entries.first { $0.id == chosenEntry }
    }

    private func editsBar(_ session: RedisWorkspace) -> some View {
        RedisEditsBar(enabled: Binding(get: { editsEnabled }, set: { setEdits($0, session: session) }),
                      canEnable: selectedKey != nil && detail != nil, actions: editActions, entrySelected: chosenDetailEntry != nil,
                      summary: edits.summary, pending: edits.changes.count, busy: operation != nil,
                      newKey: { editRequest = RedisEditRequest(kind: .create, key: Data()) },
                      act: { beginEdit($0, session: session) },
                      discard: {
                          edits.clear()
                          status = "Changes discarded"
                      },
                      review: { reviewingEdits = true })
    }

    private func setEdits(_ on: Bool, session: RedisWorkspace) {
        editsEnabled = on && selectedKey != nil
        guard editsEnabled, let key = selectedKey else { return }
        status = "Edits on for \(RedisWorkspace.display(key)) · nothing is written until you review and apply"
        Task { @MainActor in editCluster = (try? await session.clusterMode()) ?? false }
    }

    /// Says that staged changes must be applied or discarded before switching or reconnecting, when there are some.
    private func blockedByEdits() -> Bool {
        guard !edits.isEmpty else { return false }
        status = "Apply or discard staged changes before switching or reconnecting."
        editNotice = EditNotice(title: "Pending changes", message: status)
        return true
    }

    private func beginEdit(_ action: RedisEdits.Action, session: RedisWorkspace) {
        guard editsEnabled, operation == nil, let key = selectedKey else { return }
        let entry = chosenDetailEntry
        if action.needsEntry && entry == nil {
            status = "Select an entry first."
            return
        }
        var part = ""
        var index: Int64 = 0
        switch action.kind {
        case .hashSet, .hashDelete, .zsetAdd, .zsetRemove, .streamDelete, .jsonSet: part = entry?.name ?? ""
        case .setRemove: part = entry?.value ?? ""
        case .listSet, .listRemove: index = (Int64(entry?.name ?? "") ?? 1) - 1
        default: break
        }
        if !action.dialog {
            var draft = RedisChange(action.kind, key)
            draft.part = Data(part.utf8)
            draft.index = index
            stageEdit(draft, session: session)
            return
        }
        let request = RedisEditRequest(kind: action.kind, key: key, part: part, index: index)
        let byPart: [RedisEditKind] = [.hashSet, .zsetAdd, .jsonSet]
        let always: [RedisEditKind] = [.stringSet, .listSet]
        let reads = always.contains(action.kind) || (!part.isEmpty && byPart.contains(action.kind))
        guard reads else {
            editRequest = request
            return
        }
        let kind = action.kind
        let partData = Data(part.utf8)
        let position = index
        run("Reading the key…", work: { try await session.editText(kind, key: key, part: partData, index: position) }) { text in
            var prefilled = request
            prefilled.value = text ?? ""
            if text == nil { prefilled.note = "The current value isn't text under 1 MB; enter the new value." }
            editRequest = prefilled
            status = "Review the values before staging."
        }
    }

    /// Checks a change against the key as it is now and adds it to the batch, or says why it can't be staged.
    private func stageEdit(_ draft: RedisChange, session: RedisWorkspace) {
        guard operation == nil else { return }
        status = "Reading the key…"
        let cluster = editCluster
        operation = Task { @MainActor in
            defer { operation = nil }
            do {
                let change = try await session.stageEdit(draft)
                if let refused = edits.add(change, cluster: cluster) {
                    status = refused
                    editNotice = EditNotice(title: "Change not staged", message: refused)
                    return
                }
                status = "Changes staged locally · review and apply to commit"
            } catch {
                status = error.localizedDescription
                editNotice = EditNotice(title: "Change not staged", message: error.localizedDescription)
            }
        }
    }

    @ViewBuilder private var editReview: some View {
        if let session {
            RedisEditReview(batch: $edits, connection: "Redis · \(session.identity)",
                            production: EngineConnectionLibrary.shared.isProduction(.redis), enabled: editsEnabled,
                            cluster: editCluster, apply: { applyEdits(session) })
        }
    }

    /// Applies the batch in one MULTI … EXEC, then clears it and reads the keys again; on failure the batch stays staged
    /// (less any changes a partly failed transaction did write).
    private func applyEdits(_ session: RedisWorkspace) {
        guard operation == nil, editsEnabled, !edits.isEmpty else { return }
        let changes = edits.changes
        let structural = changes.contains { $0.kind == .create || $0.kind == .rename || $0.kind == .delete }
        let key = selectedKey
        let pattern = scannedPattern
        let filter = inspectedPattern
        let noun = changes.count == 1 ? "change" : "changes"
        status = "Applying \(changes.count) \(noun)…"
        operation = Task { @MainActor in
            defer { operation = nil }
            do {
                try await session.applyEdits(changes)
            } catch let partial as RedisPartialApply {
                edits.remove(ids: partial.written)
                editsFailed(partial.errorDescription ?? "")
                return
            } catch {
                editsFailed(error.localizedDescription)
                return
            }
            edits.clear()
            if structural {
                if let page = try? await session.scan(pattern, cursor: "0") { showKeys(page, pattern: pattern, starts: ["0"]) }
            } else if let key, let read = try? await session.inspect(key, filter: filter, cursor: "0") {
                detail = read
                entryStarts = ["0"]
                chosenEntry = read.entries.first?.id
            }
            status = "Committed \(changes.count) \(noun)"
        }
    }

    private func editsFailed(_ message: String) {
        status = message + " The staged changes are kept."
        editNotice = EditNotice(title: "Changes not applied",
                                message: message + "\n\nThe staged changes are kept, so you can fix them and apply again, or discard them.")
    }

    private func disconnect() {
        if blockedByEdits() { return }
        session = nil
        editsEnabled = false
        endpoint = ""
        editingConnection = false
        keys = RedisWorkspace.Keys()
        keyStarts = ["0"]
        entryStarts = ["0"]
        keyGroups = []
        collapsedKeyGroups = []
        selection = nil
        detail = nil
        chosenEntry = nil
        status = "Enter a Redis connection URI."
    }
}
