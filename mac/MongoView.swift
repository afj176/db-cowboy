import AppKit
import SwiftUI

struct MongoView: View {
    private let startup: EngineStartupProbe?
    private let close: (() -> Void)?
    @Environment(\.dismiss) private var dismiss
    @State private var address = ""
    @State private var editingConnection = false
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
    }

    init(state: Binding<WorkspaceState>, startup: EngineStartupProbe? = nil, close: (() -> Void)? = nil) {
        self.startup = startup
        self.close = close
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
    }

    var body: some View {
        Group {
            if let session {
                HSplitView {
                    collectionList(session).frame(minWidth: 180, idealWidth: 222, maxWidth: 340)
                    VStack(alignment: .leading, spacing: 0) {
                        pageHeader
                        DisclosureGroup("Use another URI", isExpanded: $editingConnection) {
                            connectionForm(switching: true).padding(.top, 8)
                        }.padding(.horizontal, 26).padding(.vertical, 6).disabled(operation != nil)
                        queryPane(session)
                        statusLine
                    }.frame(minWidth: 600)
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

    private var pageHeader: some View {
        EnginePageHeader(engine: "MongoDB", path: headerPath, title: selectedCollection ?? session?.database ?? "MongoDB",
                         badge: headerBadge,
                         closeShortcut: operation == nil, close: leave) {
            EngineConnectionMenu(engine: .mongodb, draft: address, connected: session != nil, busy: operation != nil,
                                 report: { status = $0 }, open: { address = $0; connect() })
            Label("Read-only", systemImage: "lock").font(.callout.weight(.semibold))
                .help("This workspace permits browsing, find filters, and read-only aggregation.")
        }
    }

    private var headerPath: [String] {
        guard let session else { return [] }
        guard let source = selectedSource else { return [session.database] }
        return [session.database, source.isView ? "Views" : "Collections"]
    }

    private var headerBadge: String? {
        if let source = selectedSource { return source.isView ? "View" : "Collection" }
        return session == nil ? nil : "Database"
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
        address = probe.address
        connect()
        await operation?.value
        guard let session, collections.contains(where: { $0.name == "shipments" && !$0.isView }),
              collections.contains(where: { $0.name == "shipment_summary" && $0.isView }) else {
            throw EngineStartupProbe.Failure("Catalog discovery did not show the fixture collection and view.")
        }
        selectedCollection = "shipments"
        try await probe.wait("the initial document preview") { operation == nil && !preview.documents.isEmpty }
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
            HStack {
                EngineSectionCaption("Collection explorer")
                Spacer()
                Button { refresh(session) } label: {
                    Image(systemName: "arrow.clockwise")
                }.buttonStyle(.borderless).help("Refresh collections").accessibilityLabel("Refresh collections")
                    .disabled(operation != nil)
            }.padding(.horizontal, 14).padding(.top, 22).padding(.bottom, 10)
            TextField("Find object…", text: $objectSearch).engineField()
                .padding(.horizontal, 14).padding(.bottom, 12).disabled(operation != nil)
            Text(session.database).font(.system(size: 17, weight: .bold)).lineLimit(1)
                .padding(.horizontal, 19).padding(.bottom, 4)
            if visible.isEmpty {
                VStack {
                    RowdyArt(pose: "07-empty-search", size: 56)
                    Text(collections.isEmpty ? "No readable collections or views" : "No matching objects").foregroundStyle(.secondary)
                }.frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                List(selection: $selectedCollection) {
                    if !ordinary.isEmpty {
                        Section("Collections") { ForEach(ordinary) { sourceRow($0) } }
                    }
                    if !views.isEmpty {
                        Section("Views") { ForEach(views) { sourceRow($0) } }
                    }
                }.scrollContentBackground(.hidden).disabled(operation != nil)
            }
            Divider()
            Button("Disconnect", action: disconnect).disabled(operation != nil)
                .padding(10)
        }.engineSidebar()
            .onChange(of: objectSearch) { _ in
                if let selectedCollection, !matchingSources.contains(where: { $0.name == selectedCollection }) {
                    self.selectedCollection = nil
                }
            }
    }

    private func sourceRow(_ source: MongoWorkspace.Source) -> some View {
        Text(source.name).fontWeight(source.name == selectedCollection ? .semibold : .regular).tag(source.name)
    }

    private var matchingSources: [MongoWorkspace.Source] {
        let filter = objectSearch.trimmingCharacters(in: .whitespacesAndNewlines)
        return collections.filter { filter.isEmpty || $0.name.localizedCaseInsensitiveContains(filter) }
    }

    private var selectedSource: MongoWorkspace.Source? { collections.first { $0.name == selectedCollection } }

    private func queryPane(_ session: MongoWorkspace) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            EngineTabStrip("Query mode", selection: $mode,
                           tabs: MongoWorkspace.Mode.allCases.filter { selectedSource?.isView != true || $0.showsQuery }
                               .map { EngineTab($0.rawValue, $0) })
                .disabled(operation != nil)
            HStack(spacing: 8) {
                Button(mode == .validation ? "Load validation" : mode == .indexes ? "Load indexes" : "Run", action: { run(session) })
                    .buttonStyle(.surveyTool)
                    .disabled(selectedCollection == nil || operation != nil)
                    .keyboardShortcut(.return, modifiers: .command)
                if mode == .find {
                    Picker("Document order", selection: $documentOrder) {
                        ForEach(MongoWorkspace.DocumentOrder.allCases) { Text($0.title).tag($0) }
                    }.pickerStyle(.menu).fixedSize().disabled(operation != nil)
                }
                if mode == .aggregate {
                    Picker("Preview", selection: $pipelineResult) {
                        ForEach(PipelineResult.allCases, id: \.self) { Text($0.rawValue).tag($0) }
                    }.fixedSize()
                    if pipelineResult != .full {
                        TextField("Stage number", text: $stageNumber).frame(maxWidth: 130)
                    }
                }
                Spacer()
            }.disabled(operation != nil).padding(.top, 8)
            if mode.showsQuery {
                TextEditor(text: mode == .find ? $filter : $pipeline)
                    .font(.system(.body, design: .monospaced)).frame(height: 90)
                    .accessibilityLabel(Text(mode == .find ? "Extended JSON find filter" : "Extended JSON aggregation pipeline"))
                    .disabled(operation != nil)
                    .border(Color.secondary.opacity(0.25))
            }
            if mode == .find, selectedSource?.isView == false, let offset = pageStarts.last {
                HStack {
                    Button("Previous page") { run(session, pages: Array(pageStarts.dropLast())) }
                        .disabled(pageStarts.count < 2)
                    Text("Page \(pageStarts.count)").monospacedDigit()
                    Button("Next page") { run(session, pages: pageStarts + [offset + Int32(preview.documents.count)]) }
                        .disabled(!preview.limited || preview.documents.isEmpty || offset > Int32.max - Int32(preview.documents.count))
                    Spacer()
                }.buttonStyle(.surveyTool).disabled(operation != nil || !matchesCurrentFind)
            }
            HStack(spacing: 0) {
                HSplitView {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(resultHeading).font(.headline)
                        List(preview.documents, selection: $selectedDocument) { document in
                            Text(document.title).lineLimit(1).tag(document.id)
                        }
                    }.frame(minWidth: 155, idealWidth: 220)
                    bsonInspector.frame(minWidth: 260)
                }.padding(.trailing, 18)
                documentInspector
            }
        }.padding(.horizontal, 26).padding(.top, 4)
            .onChange(of: selectedDocument) { _ in inspectDocument() }
            .onChange(of: mode) { _ in clearPreview() }
            .onChange(of: documentOrder) { _ in
                guard mode == .find else { return }
                run(session)
            }
            .onChange(of: selectedCollection) { name in
                clearPreview()
                if selectedSource?.isView == true && !mode.showsQuery { mode = .find }
                if name != nil { run(session) }
            }
    }

    private var bsonInspector: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                EngineSectionCaption("BSON fields")
                Spacer()
                Button("Copy Extended JSON", action: copyDocument).buttonStyle(.surveyTool).disabled(document == nil)
            }
            if document != nil {
                List {
                    OutlineGroup(inspected, children: \.children) { field in
                        VStack(alignment: .leading, spacing: 3) {
                            HStack {
                                Text(field.name).fontWeight(.medium)
                                Text(field.type).font(.caption).foregroundStyle(.secondary)
                            }
                            if !field.value.isEmpty {
                                Text(field.value).font(.system(.caption, design: .monospaced))
                                    .lineLimit(3).textSelection(.enabled)
                            }
                        }
                    }
                }
            } else {
                Text(mode == .validation ? "Load validation to inspect the collection’s settings." :
                        mode == .indexes ? "Select an index to inspect its keys and options." : "Select a document to inspect its fields.")
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
    }

    private var documentInspector: some View {
        EngineInspector(mode == .indexes ? "Index inspector" : mode == .validation ? "Validation inspector" : "Document inspector",
                        title: document?.title ?? selectedCollection, facts: inspectorFacts,
                        writeActions: ["Insert document", "Edit document", "Delete document"])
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
        let uri = address.trimmingCharacters(in: .whitespacesAndNewlines)
        let name = database.trimmingCharacters(in: .whitespacesAndNewlines)
        perform("Opening MongoDB…", work: {
            let session = try MongoWorkspace(address: uri, database: name)
            return (session, try session.collections())
        }) { result in
            let switching = session != nil
            session = result.0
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
        session = nil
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
