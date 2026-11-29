import AppKit
import SwiftUI

struct RedisView: View {
    enum InspectorTab: Hashable { case entries, details, ttl }
    private enum PageMove: Sendable { case first, previous, next }

    private let startup: EngineStartupProbe?
    private let close: (() -> Void)?
    @Environment(\.dismiss) private var dismiss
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

    struct WorkspaceState {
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

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil, close: (() -> Void)? = nil) {
        self.startup = startup
        self.close = close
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
    }

    var body: some View {
        Group {
            if let session {
                HSplitView {
                    keyBrowser(session).frame(minWidth: 210, idealWidth: 240, maxWidth: 360).disabled(operation != nil)
                    VStack(alignment: .leading, spacing: 0) {
                        pageHeader
                        DisclosureGroup("Use another URI", isExpanded: $editingConnection) {
                            connectionForm(switching: true).padding(.top, 8)
                        }.padding(.horizontal, 26).padding(.vertical, 6).disabled(operation != nil)
                        keyDetails(session).disabled(operation != nil)
                        statusLine
                    }.frame(minWidth: 560)
                }
            } else {
                VStack(alignment: .leading, spacing: 0) {
                    pageHeader
                    VStack(spacing: 18) {
                        RowdyArt(pose: "03-connect", size: 96)
                        connectionForm(switching: false).frame(maxWidth: 480)
                    }.padding(24).frame(maxWidth: .infinity, maxHeight: .infinity)
                    statusLine
                }
            }
        }.frame(minWidth: 810, minHeight: 560)
            .onDisappear { operation?.cancel() }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
    }

    private var selectedKey: Data? {
        guard let selection, keys.values.indices.contains(selection) else { return nil }
        return keys.values[selection]
    }

    private var pageHeader: some View {
        EnginePageHeader(engine: "Redis", path: selectedKey == nil ? [] : [session?.databaseName ?? ""],
                         title: selectedKey.map { RedisWorkspace.display($0) } ?? session?.databaseName ?? "Redis",
                         badge: headerBadge, closeShortcut: operation == nil, close: leave) {
            EngineConnectionMenu(engine: .redis, draft: endpoint, connected: session != nil, busy: operation != nil,
                                 report: { status = $0 }, open: { endpoint = $0; connect() })
            Label("Read-only", systemImage: "lock").font(.callout.weight(.semibold))
                .help("Browse keys and inspect their values and expiration.")
        }
    }

    private var headerBadge: String? {
        guard session != nil else { return nil }
        guard selectedKey != nil else { return "Database" }
        guard let detail, detail.type != "none" else { return "Key" }
        return detail.type.capitalized
    }

    private var statusLine: some View {
        HStack {
            if operation != nil { ProgressView().controlSize(.small) }
            Text(status).textSelection(.enabled)
            Spacer()
            if operation != nil {
                Button("Cancel") {
                    operation?.cancel()
                    status = "Canceling…"
                }.keyboardShortcut(.cancelAction)
            }
        }.engineNote()
    }

    private func leave() {
        operation?.cancel()
        if let close { close() } else { dismiss() }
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
        VStack(alignment: .leading, spacing: 8) {
            EngineSectionCaption("Key browser").padding(.top, 10)
            TextField("Key pattern", text: $keyPattern, prompt: Text("*")).engineField()
                .onSubmit { scan(session, move: .first) }
            Button("Scan") { scan(session, move: .first) }.keyboardShortcut(.return, modifiers: .command)
            HStack {
                Button("Previous keys") { scan(session, move: .previous) }
                    .disabled(keyStarts.count < 2 || !matchesKeyPattern)
                Button("Next keys") { scan(session, move: .next) }
                    .disabled(keys.cursor == "0" || !matchesKeyPattern)
            }
            if !matchesKeyPattern {
                Text("Showing the previous scan. Scan to apply the key pattern.").font(.caption).foregroundStyle(.secondary)
            }
            if keys.values.isEmpty {
                Text("No matching keys on this page.").foregroundStyle(.secondary)
                    .frame(maxHeight: .infinity)
            } else {
                List(selection: $selection) {
                    ForEach(keyGroups) { group in
                        DisclosureGroup(isExpanded: Binding(
                            get: { !collapsedKeyGroups.contains(group.id) },
                            set: { expanded in
                                if expanded { collapsedKeyGroups.remove(group.id) }
                                else { collapsedKeyGroups.insert(group.id) }
                            }
                        )) {
                            ForEach(group.indexes, id: \.self) { index in
                                Text(RedisWorkspace.display(keys.values[index]))
                                    .fontWeight(index == selection ? .semibold : .regular).lineLimit(1).tag(index)
                            }
                        } label: {
                            Text(group.label).lineLimit(1)
                        }
                    }
                }.scrollContentBackground(.hidden)
            }
            Spacer(minLength: 0)
            Button("Disconnect", action: disconnect)
        }.padding(14).engineSidebar()
            .onChange(of: selection) { selected in
                detail = nil
                chosenEntry = nil
                entryStarts = ["0"]
                inspectorTab = .entries
                fieldPattern = "*"
                if selected != nil { inspect(session, move: .first) }
            }
    }

    private func keyDetails(_ session: RedisWorkspace) -> some View {
        HStack(spacing: 0) {
            VStack(alignment: .leading, spacing: 10) {
                if let selection, keys.values.indices.contains(selection) {
                    if let detail {
                        EngineTabStrip("Key inspector", selection: $inspectorTab, tabs: [
                            EngineTab(detail.type == "hash" ? "Fields" : "Entries", InspectorTab.entries),
                            EngineTab("Key details", InspectorTab.details),
                            EngineTab("TTL", InspectorTab.ttl)
                        ])
                    }
                    HStack(spacing: 8) {
                        Button("Copy key") { copyKey(keys.values[selection]) }
                        Button("Refresh key") { inspect(session, move: .first) }
                        Spacer()
                    }.buttonStyle(.surveyTool).padding(.top, 8)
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
                                LabeledContent("Type", value: detail.type)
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
                } else {
                    VStack(spacing: 10) {
                        RowdyArt(pose: "04-find-object", size: 72)
                        Text("Select a key to inspect its type, TTL and value.").foregroundStyle(.secondary)
                    }.frame(maxWidth: .infinity, maxHeight: .infinity)
                }
                Spacer(minLength: 0)
            }.padding(.horizontal, 26).padding(.top, 4).padding(.bottom, 8)
            if selectedKey != nil { keyInspector(session) }
        }
    }

    private func countLabel(_ detail: RedisWorkspace.Inspection) -> String {
        detail.type == "hash" ? "Fields" : detail.type == "string" ? "Bytes" : "Entries"
    }

    private func keyInspector(_ session: RedisWorkspace) -> some View {
        var facts: [EngineFact] = []
        if let detail, detail.type != "none" {
            facts.append(EngineFact("Type", detail.type.capitalized))
            if let count = detail.count { facts.append(EngineFact(countLabel(detail), count.formatted())) }
            facts.append(EngineFact(detail.ttl >= 0 ? "Expires in" : "Expiration", RedisWorkspace.describeExpiration(detail.ttl)))
        }
        facts.append(EngineFact("Logical database", session.databaseName))
        let actions = detail?.type == "hash" ? ["Set field", "Delete field", "Change TTL", "Delete key"] :
            ["Set value", "Change TTL", "Delete key"]
        return EngineInspector("Key inspector", title: selectedKey.map { RedisWorkspace.display($0) },
                               facts: facts, writeActions: actions)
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
                    Text(entry.name).lineLimit(1).frame(width: 150, alignment: .leading)
                    Text(entry.value).font(.system(.body, design: .monospaced)).lineLimit(1)
                }.tag(entry.id)
            }
            if let chosenEntry, let entry = detail.entries.first(where: { $0.id == chosenEntry }) {
                VStack(alignment: .leading, spacing: 6) {
                    Text(entry.value).font(.system(.callout, design: .monospaced))
                        .textSelection(.enabled).lineLimit(5)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(8).background(.regularMaterial, in: RoundedRectangle(cornerRadius: 6))
                        .accessibilityLabel(Text("Selected value preview, \(entry.value)"))
                    Button("Copy value preview") {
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
        let address = endpoint.trimmingCharacters(in: .whitespacesAndNewlines)
        let pattern = keyPattern
        run("Opening Redis…", work: {
            let session = try RedisWorkspace(address: address)
            return (session, try await session.scan(pattern, cursor: "0", verifyStandalone: true))
        }) {
            session = $0.0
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

    private func disconnect() {
        session = nil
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
