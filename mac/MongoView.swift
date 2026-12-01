import AppKit
import SwiftUI

struct MongoView: View {
    private let startup: EngineStartupProbe?
    @Environment(\.trail) private var theme
    @State private var address = ""
    @State private var editingConnection = false
    /// The last schema sample, so a click on a field can open the documents that have it.
    @State private var schemaShape = MongoSchema.Analysis()
    @Binding private var database: String
    @Binding private var session: MongoWorkspace?
    @Binding private var collections: [MongoWorkspace.Source]
    @Binding private var objectSearch: String
    @Binding private var selectedCollection: String?
    @Binding private var selectedDocument: Int?
    @Binding private var mode: MongoWorkspace.Mode
    @Binding private var documentOrder: MongoWorkspace.DocumentOrder
    @Binding private var filter: String
    @Binding private var pipeline: String
    enum PipelineResult: String, CaseIterable {
        case full = "Full pipeline"
        case input = "Stage input"
        case output = "Stage output"
    }

    struct AggregationRead: Equatable {
        let pipeline: String
        let scope: PipelineResult
        let stage: Int?

        var title: String {
            guard let stage else { return "Full pipeline" }
            return "Stage \(stage) \(scope == .output ? "output" : "input")"
        }
    }
    @Binding private var pipelineResult: PipelineResult
    @Binding private var stageNumber: String
    @Binding private var preview: MongoWorkspace.Preview
    @Binding private var pageStarts: [Int32]
    @Binding private var appliedFilter: String?
    @Binding private var appliedOrder: MongoWorkspace.DocumentOrder?
    @Binding private var appliedAggregation: AggregationRead?
    @Binding private var inspected: [MongoWorkspace.Field]
    @Binding private var operation: Task<Void, Never>?
    @Binding private var status: String
    /// Reviewed document edits (README, MongoDB): the toggle, the staged batch and the inspected collection.
    @Binding private var edits: DocumentEdits.Session

    struct WorkspaceState {
        var database = ""
        var session: MongoWorkspace?
        var collections: [MongoWorkspace.Source] = []
        var objectSearch = ""
        var selectedCollection: String?
        var selectedDocument: Int?
        var mode: MongoWorkspace.Mode = .find
        var documentOrder: MongoWorkspace.DocumentOrder = .server
        var filter = "{}"
        var pipeline = "[]"
        var pipelineResult = PipelineResult.full
        var stageNumber = "1"
        var preview = MongoWorkspace.Preview()
        var pageStarts: [Int32] = []
        var appliedFilter: String?
        var appliedOrder: MongoWorkspace.DocumentOrder?
        var appliedAggregation: AggregationRead?
        var inspected: [MongoWorkspace.Field] = []
        var operation: Task<Void, Never>?
        var status = ""
        var edits = DocumentEdits.Session()
    }

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil) {
        self.startup = startup

        _database = state.database
        _session = state.session
        _collections = state.collections
        _objectSearch = state.objectSearch
        _selectedCollection = state.selectedCollection
        _selectedDocument = state.selectedDocument
        _mode = state.mode
        _documentOrder = state.documentOrder
        _filter = state.filter
        _pipeline = state.pipeline
        _pipelineResult = state.pipelineResult
        _stageNumber = state.stageNumber
        _preview = state.preview
        _pageStarts = state.pageStarts
        _appliedFilter = state.appliedFilter
        _appliedOrder = state.appliedOrder
        _appliedAggregation = state.appliedAggregation
        _inspected = state.inspected
        _operation = state.operation
        _status = state.status
        _edits = state.edits
    }

    var body: some View {
        HStack(spacing: 0) {
            sidebar
            EngineMain(tabs: tabs) {
                if let session {
                    queryPane(session)
                } else {
                    EngineConnectPane(engine: .mongodb) { connectionForm(switching: false) }
                }
            }
            if session != nil && selectedCollection != nil { documentInspector }
        }
        .frame(minWidth: 810, minHeight: 560)
            .onDisappear { operation?.cancel() }
            .task { @MainActor in
                if let startup { await startup.run { try await verifyStartup(startup) } }
            }
    }

    private var sidebar: some View {
        EngineSidebar(engine: .mongodb, connected: session != nil, fallback: session?.database ?? "MongoDB",
                      detail: session.map { "MongoDB · \($0.database)" } ?? "", busy: operation != nil, draft: address,
                      switching: $editingConnection, switchForm: AnyView(connectionForm(switching: true)),
                      report: { status = $0 }, open: { address = $0; connect() }, disconnect: disconnect) {
            if let session { collectionList(session) }
        }
    }

    private var tabs: [TrailTab] {
        if let selectedCollection {
            return [TrailTab(id: "collection", title: selectedCollection,
                             systemImage: selectedSource?.isView == true ? "eye" : "doc.on.doc", active: true,
                             select: {}, close: { self.selectedCollection = nil })]
        }
        if let session {
            return [TrailTab(id: "database", title: session.database, systemImage: "cylinder", active: true, select: {})]
        }
        return [TrailTab(id: "connect", title: "Connect", systemImage: "bolt.horizontal", active: true, select: {})]
    }

    private var headerPath: String {
        guard let session else { return "MongoDB" }
        guard let source = selectedSource else { return "MongoDB" }
        return "\(session.database) / \(source.isView ? "Views" : "Collections")"
    }

    private var headerBadge: String? {
        if let source = selectedSource { return source.isView ? "View" : "Collection" }
        return session == nil ? nil : "Database"
    }

    @MainActor
    private func verifyStartup(_ probe: EngineStartupProbe) async throws {
        address = probe.address
        connect()
        await operation?.value
        guard let session, collections.contains(where: { $0.name == "shipments" && !$0.isView }),
              collections.contains(where: { $0.name == "shipment_summary" && $0.isView }) else {
            throw EngineStartupProbe.Failure("Catalog discovery did not show the fixture collection and view.")
        }
        selectedCollection = "shipments"
        try await probe.wait("the initial document preview") { operation == nil && !preview.documents.isEmpty }
        guard !edits.enabled, edits.batch.isEmpty, documentKey != nil else {
            throw EngineStartupProbe.Failure("Document edits were not off when the collection opened.")
        }
        mode = .aggregate
        try await probe.wait("the aggregation mode change") { preview.documents.isEmpty }
        pipeline = #"[{"$match":{"state":"received"}}]"#
        pipelineResult = .output
        stageNumber = "1"
        run(session)
        await operation?.value
        let applied = "Aggregation · Stage 1 output"
        guard resultHeading == applied, preview.documents.count == 1,
              inspected.contains(where: { $0.name == "cost" && $0.type == "Decimal128" }) else {
            throw EngineStartupProbe.Failure("The stage preview did not populate the BSON inspector.")
        }

        stageNumber = "2"
        run(session)
        await operation?.value
        guard resultHeading == applied + " · Previous read", preview.documents.count == 1,
              status == "Choose a stage number in the current pipeline." else {
            throw EngineStartupProbe.Failure("A failed stage preview did not retain the last result.")
        }
        pipelineResult = .full
        run(session)
        await operation?.value
        guard resultHeading == "Aggregation · Full pipeline", preview.documents.count == 1 else {
            throw EngineStartupProbe.Failure("A successful full pipeline did not replace the previous stage result.")
        }

        let draft = pipeline
        address = "https://127.0.0.1/"
        connect()
        await operation?.value
        guard status.hasPrefix("Enter a mongodb://"), selectedCollection == "shipments",
              preview.documents.count == 1, mode == .aggregate, pipeline == draft else {
            throw EngineStartupProbe.Failure("A failed MongoDB switch discarded the current workspace or its drafts.")
        }
        address = probe.address
        connect()
        guard let pending = operation else { throw EngineStartupProbe.Failure("The MongoDB switch did not start.") }
        pending.cancel()
        await pending.value
        guard status == "Canceled.", selectedCollection == "shipments", preview.documents.count == 1, pipeline == draft else {
            throw EngineStartupProbe.Failure("A cancelled MongoDB switch discarded the current workspace or its drafts.")
        }
        connect()
        await operation?.value
        guard address.isEmpty, selectedCollection == nil, preview.documents.isEmpty, inspected.isEmpty,
              mode == .find, filter == "{}", pipeline == "[]", pipelineResult == .full, stageNumber == "1" else {
            throw EngineStartupProbe.Failure("A successful MongoDB switch retained the previous workspace state.")
        }
    }

    private func connectionForm(switching: Bool) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            if !switching { Text("Open a MongoDB database").font(.headline) }
            SecureField("MongoDB connection URI", text: $address)
                .help("Use mongodb:// or mongodb+srv://. Include credentials for an account with read access.")
            TextField("Database override (optional)", text: $database)
            Text("Enter a database name here or include one in the URI.").foregroundStyle(.secondary)
            Button(switching ? "Switch connection" : "Connect", action: connect)
                .disabled(address.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || operation != nil)
                .keyboardShortcut(.defaultAction)
        }.disabled(operation != nil)
    }

    private func collectionList(_ session: MongoWorkspace) -> some View {
        let visible = matchingSources
        let ordinary = visible.filter { !$0.isView }
        let views = visible.filter(\.isView)
        return VStack(alignment: .leading, spacing: 0) {
            HStack(alignment: .bottom, spacing: 4) {
                TrailFindField(label: "Find", prompt: "Collections and views…", text: $objectSearch)
                Button { refresh(session) } label: {
                    Image(systemName: "arrow.clockwise")
                }.buttonStyle(.borderless).help("Refresh collections").accessibilityLabel("Refresh collections")
                    .padding(.bottom, 14).padding(.trailing, 10)
            }
            .disabled(operation != nil)
            if visible.isEmpty {
                TrailEmptyState(text: collections.isEmpty ? "No readable collections or views" : "No matching objects", size: 72)
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 1) {
                        if !ordinary.isEmpty {
                            TrailGroupHeader(title: "Collections", count: ordinary.count, first: true)
                            ForEach(ordinary) { sourceRow($0) }
                        }
                        if !views.isEmpty {
                            TrailGroupHeader(title: "Views", count: views.count, first: ordinary.isEmpty)
                            ForEach(views) { sourceRow($0) }
                        }
                    }
                    .padding(8)
                }
                .disabled(operation != nil)
            }
        }
            .onChange(of: objectSearch) { _ in
                if let selectedCollection, !matchingSources.contains(where: { $0.name == selectedCollection }) {
                    self.selectedCollection = nil
                }
            }
    }

    private func sourceRow(_ source: MongoWorkspace.Source) -> some View {
        TrailSidebarRow(title: source.name, selected: source.name == selectedCollection) { selectedCollection = source.name }
    }

    private var matchingSources: [MongoWorkspace.Source] {
        let filter = objectSearch.trimmingCharacters(in: .whitespacesAndNewlines)
        return collections.filter { filter.isEmpty || $0.name.localizedCaseInsensitiveContains(filter) }
    }

    private var selectedSource: MongoWorkspace.Source? { collections.first { $0.name == selectedCollection } }

    private func queryPane(_ session: MongoWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            TrailObjectHeader(path: headerPath, title: selectedCollection ?? session.database, type: headerBadge,
                              meta: selectedCollection == nil ? nil : "\(preview.documents.count) in this read") {
                EngineServerButton(title: "MongoDB", load: { [session] in try await Task.detached { try session.serverStatus() }.value })
                if let collection = selectedCollection {
                    InsightButton(label: "Schema", systemImage: "list.bullet.indent",
                                  help: "Every field in a sample of documents: how often it appears, its BSON types, and examples",
                                  title: "Show the shape of this collection's documents",
                                  subtitle: "\(collection) · the shape of its documents",
                                  load: { [session] in
                                      let sampled = try await Task.detached { try session.sample(collection: collection, size: MongoSchema.sampleSize) }.value
                                      let analysis = MongoSchema.analyze(sampled.documents)
                                      await MainActor.run { schemaShape = analysis }
                                      return MongoSchema.report(collection: collection, analysis: analysis, estimated: sampled.estimated)
                                  },
                                  picked: { path in
                                      // A field opens the documents that have it (or its rarest type).
                                      guard operation == nil, let field = schemaShape.fields.first(where: { $0.path == path }) else { return false }
                                      mode = .find
                                      filter = MongoSchema.filterFor(field)
                                      run(session)
                                      return true
                                  })
                    if collections.first(where: { $0.name == collection })?.isView == false {
                        SearchButton(title: "Search this collection with its Atlas Search or Vector Search indexes",
                                     subtitle: "\(collection) · search and vector indexes",
                                     help: "This collection's search and vector indexes, a $search for words or a $vectorSearch from a vector",
                                     pickerLabel: "Search index", prompt: "cold crate   or   [0.1, 0.2, 0.3]",
                                     load: { [session] target, text in
                                         try await Task.detached { try session.search(collection: collection, target: target, text: text) }.value
                                     })
                            .id(collection)
                    }
                }
                MongoExtrasMenu(session: session, collection: selectedCollection, isView: selectedSource?.isView == true)
                EngineReadOnlyPill(engine: .mongodb)
            }
            TrailViewBar {
                TrailSegmented("Query mode", selection: $mode,
                               segments: MongoWorkspace.Mode.allCases.filter { selectedSource?.isView != true || $0.showsQuery }
                                   .map { TrailSegment($0.rawValue, $0) })
                    .disabled(operation != nil)
            } tools: {
                if mode == .find {
                    Picker("Sort", selection: $documentOrder) {
                        ForEach(MongoWorkspace.DocumentOrder.allCases) { Text($0.title).tag($0) }
                    }.pickerStyle(.menu).labelsHidden().fixedSize().disabled(operation != nil)
                }
                if mode == .aggregate {
                    Picker("Preview", selection: $pipelineResult) {
                        ForEach(PipelineResult.allCases, id: \.self) { Text($0.rawValue).tag($0) }
                    }.labelsHidden().fixedSize()
                    if pipelineResult != .full {
                        TextField("Stage", text: $stageNumber, prompt: Text("Stage")).trailField().frame(width: 80)
                    }
                }
                Button(mode == .validation ? "Load validation" : mode == .indexes ? "Load indexes" : "Find", action: { run(session) })
                    .buttonStyle(.trailPrimary)
                    .disabled(selectedCollection == nil || operation != nil)
                    .keyboardShortcut(.return, modifiers: .command)
            }
            .disabled(operation != nil)
            VStack(alignment: .leading, spacing: 10) {
                if mode == .find || !edits.batch.isEmpty {
                    DocumentEditsBar(edits: $edits, operation: $operation, status: $status, editor: session,
                                     collection: mode == .find ? selectedCollection : nil, selectedKey: documentKey,
                                     production: EngineConnectionLibrary.shared.isProduction(.mongodb),
                                     reload: { run(session, pages: pageStarts.isEmpty ? nil : pageStarts) })
                }
                if mode.showsQuery {
                    TextEditor(text: mode == .find ? $filter : $pipeline)
                        .font(.trailMono(12.5)).frame(height: 76)
                        .scrollContentBackground(.hidden)
                        .padding(6)
                        .trailPanel()
                        .accessibilityLabel(Text(mode == .find ? "Extended JSON find filter" : "Extended JSON aggregation pipeline"))
                        .disabled(operation != nil)
                }
                if mode == .find, selectedSource?.isView == false, let offset = pageStarts.last {
                    HStack {
                        Button("Previous page") { run(session, pages: Array(pageStarts.dropLast())) }
                            .disabled(pageStarts.count < 2)
                        Text("Page \(pageStarts.count)").monospacedDigit()
                        Button("Next page") { run(session, pages: pageStarts + [offset + Int32(preview.documents.count)]) }
                            .disabled(!preview.limited || preview.documents.isEmpty || offset > Int32.max - Int32(preview.documents.count))
                        Spacer()
                    }.buttonStyle(.trail).disabled(operation != nil || !matchesCurrentFind)
                }
                HSplitView {
                    documentList.frame(minWidth: 200, idealWidth: 260)
                    bsonInspector.frame(minWidth: 260)
                }
            }
            .padding(.horizontal, 24)
            .padding(.vertical, 12)
        }
            .onChange(of: selectedDocument) { _ in inspectDocument() }
            .onChange(of: mode) { _ in
                turnOffEdits()
                clearPreview()
            }
            .onChange(of: documentOrder) { _ in
                guard mode == .find else { return }
                run(session)
            }
            .onChange(of: selectedCollection) { name in
                turnOffEdits()
                clearPreview()
                if selectedSource?.isView == true && !mode.showsQuery { mode = .find }
                if name != nil { run(session) }
            }
    }

    /// Document cards: index in mono, the document title, then a one-line JSON summary.
    private var documentList: some View {
        VStack(alignment: .leading, spacing: 6) {
            TrailCaps(resultHeading)
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 6) {
                    ForEach(preview.documents) { item in
                        let active = item.id == selectedDocument
                        Button { selectedDocument = item.id } label: {
                            VStack(alignment: .leading, spacing: 3) {
                                Text("#\(item.id + 1)").font(.trailMono(11.5)).foregroundStyle(.secondary)
                                Text(item.title).font(.trail(13.5, active ? .bold : .semibold)).lineLimit(1)
                                Text(item.json.replacingOccurrences(of: "\n", with: " ")).font(.trailMono(11.5))
                                    .foregroundStyle(.secondary).lineLimit(1)
                            }
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(10)
                            .background(RoundedRectangle(cornerRadius: 10).fill(active ? Color.accentColor.opacity(0.10) : Color.clear))
                            .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(Color.secondary.opacity(active ? 0.45 : 0.2), lineWidth: 1))
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .accessibilityAddTraits(active ? AccessibilityTraits.isSelected : [])
                    }
                }
            }
        }
    }

    private var bsonInspector: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                TrailCaps("Fields")
                Spacer()
                Button("Copy Extended JSON", action: copyDocument).buttonStyle(.trail).disabled(document == nil)
            }
            if document != nil {
                List {
                    OutlineGroup(inspected, children: \.children) { field in
                        VStack(alignment: .leading, spacing: 3) {
                            HStack(spacing: 8) {
                                Text(field.name).font(.trailMono(12.5, .semibold))
                                Spacer(minLength: 4)
                                TrailTypePill(text: field.type)
                            }
                            if !field.value.isEmpty {
                                Text(field.value).font(.trailMono(12)).foregroundStyle(valueColor(field.type))
                                    .lineLimit(3).textSelection(.enabled)
                            }
                        }
                    }
                }
                .scrollContentBackground(.hidden)
                .trailPanel()
            } else {
                Text(mode == .validation ? "Load validation to inspect the collection’s settings." :
                        mode == .indexes ? "Select an index to inspect its keys and options." : "Select a document to inspect its fields.")
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
    }

    /// Values coloured by BSON type: strings teal, numbers blue, booleans and null copper.
    private func valueColor(_ type: String) -> Color {
        switch type {
        case "String": return theme.okText
        case "Int32", "Int64", "Double", "Decimal128": return theme.typeText
        case "Boolean", "Null": return theme.accent
        default: return theme.ink
        }
    }

    private var documentInspector: some View {
        EngineInspector(engine: .mongodb,
                        mode == .indexes ? "Index" : mode == .validation ? "Validation" : "Document",
                        title: document?.title ?? selectedCollection, facts: inspectorFacts)
    }

    private var inspectorFacts: [EngineFact] {
        guard document != nil else {
            guard let source = selectedSource else { return [] }
            return [EngineFact("Kind", source.isView ? "View" : "Collection"),
                    EngineFact("In this read", "\(preview.documents.count) \(mode == .indexes ? "indexes" : "documents")")]
        }
        let nested = inspected.filter { $0.type == "Document" }.map(\.name)
        let arrays = inspected.filter { $0.type == "Array" }.map(\.name)
        return [EngineFact("BSON type", "Object"),
                EngineFact("Top-level fields", inspected.count.formatted()),
                EngineFact("Nested objects", nested.isEmpty ? "None" : nested.joined(separator: ", ")),
                EngineFact("Array fields", arrays.isEmpty ? "None" : arrays.joined(separator: ", "))]
    }

    private var document: MongoWorkspace.Document? {
        preview.documents.first { $0.id == selectedDocument }
    }

    /// The selected document's {"_id": …} key, in Documents mode, for document edits.
    private var documentKey: String? {
        guard mode == .find, let document else { return nil }
        return MongoWorkspace.documentKey(document.json)
    }

    /// Document edits are off whenever a collection or view mode opens; a staged batch stays for review.
    private func turnOffEdits() {
        edits.enabled = false
        edits.collection = nil
    }

    private var matchesCurrentFind: Bool { appliedFilter == filter && appliedOrder == documentOrder }

    private var currentAggregation: AggregationRead {
        let number = Int(stageNumber.trimmingCharacters(in: .whitespaces))
        return AggregationRead(pipeline: pipeline, scope: pipelineResult,
                               stage: pipelineResult == .full ? nil : number.flatMap { $0 > 0 ? $0 : nil })
    }

    private var resultHeading: String {
        if mode == .find, appliedOrder != nil, !matchesCurrentFind { return "Documents · Previous read" }
        if mode == .aggregate, let appliedAggregation {
            return "Aggregation · \(appliedAggregation.title)" + (appliedAggregation == currentAggregation ? "" : " · Previous read")
        }
        return mode.rawValue
    }

    private func connect() {
        guard edits.batch.isEmpty else {
            status = "Apply or discard staged changes before switching or reconnecting."
            return
        }
        let uri = address.trimmingCharacters(in: .whitespacesAndNewlines)
        let name = database.trimmingCharacters(in: .whitespacesAndNewlines)
        perform("Opening MongoDB…", work: {
            let session = try MongoWorkspace(address: uri, database: name)
            return (session, try session.collections())
        }) { result in
            let switching = session != nil
            session = result.0
            edits = DocumentEdits.Session()
            EngineConnectionLibrary.shared.recordConnected(.mongodb, address: uri)
            address = ""
            database = ""
            editingConnection = false
            selectedCollection = nil
            objectSearch = ""
            if switching { resetQueryDrafts() }
            clearPreview()
            showCollections(result.1)
        }
    }

    private func refresh(_ session: MongoWorkspace) {
        perform("Refreshing collections…", work: { try session.collections() }, complete: showCollections)
    }

    private func showCollections(_ sources: [MongoWorkspace.Source]) {
        let prior = selectedSource
        collections = sources
        if let selectedCollection, !matchingSources.contains(where: { $0.name == selectedCollection }) { self.selectedCollection = nil }
        if selectedSource?.isView != prior?.isView { clearPreview() }
        if selectedSource?.isView == true && !mode.showsQuery { mode = .find }
        status = sources.isEmpty ? "No readable collections or views." : "\(sources.count) readable objects."
    }

    private func run(_ session: MongoWorkspace, pages requestedPages: [Int32]? = nil) {
        guard operation == nil, let source = selectedSource, !source.isView || mode.showsQuery else { return }
        let name = source.name
        let selectedMode = mode
        let order = documentOrder
        let aggregation = currentAggregation
        let input = selectedMode == .find ? filter : aggregation.pipeline
        let canPage = selectedMode == .find && !source.isView && order != .server
        let pages = canPage ? (requestedPages ?? [0]) : []
        let stage: MongoWorkspace.StagePreview?
        let scope: String
        if selectedMode == .aggregate && aggregation.scope != .full {
            guard let number = aggregation.stage else {
                status = "Enter a positive stage number."
                return
            }
            stage = .init(number: number, output: aggregation.scope == .output)
            scope = aggregation.title + " · "
        } else {
            stage = nil
            scope = ""
        }
        perform("Reading \(name)…", work: {
            try session.read(collection: name, query: input, mode: selectedMode, preview: stage, order: order, offset: pages.last ?? 0)
        }) {
            preview = $0
            pageStarts = pages
            appliedFilter = selectedMode == .find ? input : nil
            appliedOrder = selectedMode == .find ? order : nil
            appliedAggregation = selectedMode == .aggregate ? aggregation : nil
            selectedDocument = $0.documents.first?.id
            inspectDocument()
            if selectedMode == .validation {
                status = $0.documents.isEmpty ? "No validation rules or settings configured for \(name)." : "Validation settings for \(name)."
            } else {
                status = scope + "\($0.documents.count) \(selectedMode == .indexes ? "indexes" : "documents")." +
                    ($0.limited ? (canPage ? " More documents available." : " Preview limit reached.") : "")
            }
        }
    }

    private func perform<Result: Sendable>(_ message: String, work: @escaping @Sendable () throws -> Result,
                                           complete: @escaping (Result) -> Void) {
        guard operation == nil else { return }
        status = message
        operation = Task { @MainActor in
            defer { operation = nil }
            let worker = Task.detached(priority: .userInitiated, operation: work)
            do {
                let result = try await withTaskCancellationHandler {
                    try await worker.value
                } onCancel: {
                    worker.cancel()
                }
                try Task.checkCancellation()
                complete(result)
            } catch {
                status = Task.isCancelled ? "Canceled." : error.localizedDescription
            }
        }
    }

    private func inspectDocument() {
        guard let document else {
            inspected = []
            return
        }
        do {
            inspected = try MongoWorkspace.inspect(document)
        } catch {
            inspected = []
            status = error.localizedDescription
        }
    }

    private func copyDocument() {
        guard let document else { return }
        let pasteboard = NSPasteboard.general
        pasteboard.clearContents()
        status = pasteboard.setString(document.json, forType: .string) ? "Extended JSON copied." : "Could not copy Extended JSON."
    }

    private func clearPreview() {
        pageStarts = []
        appliedFilter = nil
        appliedOrder = nil
        appliedAggregation = nil
        selectedDocument = nil
        preview = MongoWorkspace.Preview()
        inspected = []
    }

    private func resetQueryDrafts() {
        mode = .find
        documentOrder = .server
        filter = "{}"
        pipeline = "[]"
        pipelineResult = .full
        stageNumber = "1"
    }

    private func disconnect() {
        guard edits.batch.isEmpty else {
            status = "Apply or discard staged changes before switching or reconnecting."
            return
        }
        session = nil
        edits = DocumentEdits.Session()
        address = ""
        database = ""
        editingConnection = false
        collections = []
        objectSearch = ""
        selectedCollection = nil
        resetQueryDrafts()
        clearPreview()
        status = "Disconnected."
    }
}
