import SwiftUI

struct VectorLab: View {
    private enum Display: String, CaseIterable, Identifiable {
        case neighbors = "Nearest rows", constellation = "Constellation", atlas = "PCA atlas", matrix = "Similarity matrix"
        case experiments = "Search experiments"
        var id: Self { self }
        var isVisualization: Bool { self == .constellation || self == .atlas || self == .matrix }
    }

    private struct LensSelection: Equatable {
        let row: Int?
        let display: Display
        let sampleID: UUID
    }

    private struct Projection {
        let selection: LensSelection
        let lens: VectorLens
    }

    let address: String
    let password: String
    let endpoint: String
    let profileID: UUID?
    let startup: EngineStartupProbe?
    let openDraft: (String, String) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var inventory: [VectorColumnInfo] = []
    @State private var selectedColumn: VectorColumnInfo?
    @State private var extensionSchema = ""
    @State private var scopes: [VectorScopeInfo] = []
    @State private var selectedScope = ""
    @State private var labels: [VectorLabelChoice] = []
    @State private var labelChoice = ""
    @State private var colorGroups = VectorColorGroups()
    @State private var colorBy = ""
    @State private var showMetadata = false
    @State private var search = ""
    @State private var metric = VectorMetric.cosine
    @State private var sample = QueryResult()
    @State private var sampleID = UUID()
    @State private var dimensions: [VectorLens.Dimension] = []
    @State private var selectedDimension = 0
    @State private var selectedRow: Int?
    @State private var focusHistory: [Int] = []
    @State private var pastedVector = ""
    @State private var neighbors = QueryResult()
    @State private var exploringNeighbors = false
    @State private var neighborSearch: VectorRankedSearch?
    @State private var rankedSearch: VectorRankedSearch?
    @State private var coverage = ""
    @State private var status = ""
    @State private var busy = false
    @State private var display = Display.neighbors
    @State private var atlasZoom = 1.0
    @State private var selectingAtlasRegion = false
    @State private var atlasRegion: [Int]?
    @GestureState private var atlasDrag: CGRect? = nil
    @State private var projection: Projection?
    @State private var comparison = ""
    @State private var quality: VectorSearchQuality?
    @State private var health: VectorColumnHealth?
    @State private var showHealth = false
    @State private var targetScope = ""
    @State private var counterparts = QueryResult()
    @State private var counterpart: Int?
    @State private var ranks: [VectorRankChange]?
    @State private var primaryKey: [String] = []
    @State private var pinnedRow: Int?
    @State private var sampleLoaded = false
    @State private var neighborsLoaded = false
    @State private var recentObservationID = UUID()
    @State private var investigations = VectorInvestigations()
    @State private var investigationsWritable = true
    @State private var namingInvestigation = false
    @State private var investigationName = ""
    private let workspaceStore = WorkspaceStore()

    init(address: String, password: String, endpoint: String, profileID: UUID?, startup: EngineStartupProbe? = nil,
         openDraft: @escaping (String, String) -> Void) {
        self.address = address
        self.password = password
        self.endpoint = endpoint
        self.profileID = profileID
        self.startup = startup
        self.openDraft = openDraft
    }

    private var lensSelection: LensSelection { LensSelection(row: selectedRow, display: display, sampleID: sampleID) }

    private var lens: VectorLens? {
        guard let projection, projection.selection == lensSelection else { return nil }
        return projection.lens
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                RowdyArt(pose: "05-vector-exploration", size: 48)
                Text("Vector Lab").font(.title2.bold())
                Text(endpoint).foregroundStyle(.secondary)
                Spacer()
                Label("Read-only", systemImage: "lock")
                if let column = selectedColumn, column.canDraftIndex {
                    Button("Draft index") {
                        openDraft("Index \(column.table).\(column.column)", Database.vectorIndexDraft(column, metric: metric))
                    }.disabled(busy)
                }
                investigationMenu
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction).disabled(busy)
            }
            if inventory.isEmpty && !busy {
                Text("No readable pgvector columns were reported.").foregroundStyle(.secondary)
                if !extensionSchema.isEmpty {
                    Button("Draft vector table") {
                        openDraft("Vector table", Database.vectorTableDraft(extensionSchema: extensionSchema))
                    }
                }
            } else {
                controls
                if let selectedColumn {
                    Text([selectedColumn.storage, selectedColumn.dimensions.isEmpty ? nil : "\(selectedColumn.dimensions) dimensions",
                          selectedColumn.indexes.isEmpty ? nil : selectedColumn.indexes]
                        .compactMap { $0 }.joined(separator: " · "))
                        .foregroundStyle(.secondary)
                }
                if !coverage.isEmpty { Text(coverage).font(.headline) }
                if selectedColumn?.canExplore == false {
                    Text("Sparse vector index workspace").font(.headline)
                    Spacer()
                } else {
                    HSplitView {
                        samplePane.frame(minWidth: 310)
                        detailPane.frame(minWidth: 420)
                    }
                }
            }
            HStack {
                if busy { ProgressView().controlSize(.small) }
                Text(status).textSelection(.enabled)
                Spacer()
            }
        }
        .padding().frame(minWidth: 780, minHeight: 530)
        .task {
            await loadInventory()
            if let startup { await startup.run { try await verifyStartup(startup) } }
        }
        .interactiveDismissDisabled(busy)
        .sheet(isPresented: $showHealth) {
            if let health { healthSheet(health) }
        }
        .onDisappear(perform: rememberInvestigation)
        .task(id: busy ? nil : captureInvestigation(name: "Last investigation", id: recentObservationID)) {
            guard !busy, profileID != nil, sampleLoaded else { return }
            do { try await Task.sleep(nanoseconds: 300_000_000) }
            catch { return }
            rememberInvestigation()
        }
        .alert("Save investigation", isPresented: $namingInvestigation) {
            TextField("Investigation name", text: $investigationName)
            Button("Cancel", role: .cancel) {}
            Button("Save") { saveInvestigation() }
                .disabled(investigationName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
        }
        .task(id: lensSelection) { [selection = lensSelection] in
            comparison = ""
            guard selection == lensSelection, selection.display.isVisualization,
                  let index = selection.row, sample.rows.indices.contains(index) else { return }
            let rows = sample.rows
            let result = await Task.detached { VectorLens(rows: rows, anchor: index) }.value
            if !Task.isCancelled { projection = Projection(selection: selection, lens: result) }
        }
        .onChange(of: selectedRow) { _ in atlasRegion = nil; pastedVector = ""; clearNeighbors(); clearExperiments() }
        .onChange(of: pastedVector) { _ in clearNeighbors() }
        .onChange(of: display) { _ in resetAtlas() }
        .onChange(of: metric) { _ in clearNeighbors(); quality = nil; ranks = nil }
        .onChange(of: search) { _ in clearNeighbors(); quality = nil }
        .onChange(of: targetScope) { _ in counterparts = QueryResult(); counterpart = nil; ranks = nil }
        .onChange(of: counterpart) { _ in ranks = nil }
    }

    @MainActor
    private func verifyStartup(_ probe: EngineStartupProbe) async throws {
        guard let column = inventory.first(where: {
            $0.schema == "public" && $0.table == "dbcowboy_vector_lab" && $0.column == "half_embedding"
        }) else { throw EngineStartupProbe.Failure("Vector Lab did not discover the fixture column.") }
        selectedColumn = column
        guard await loadSample(), let seed = sample.rows.firstIndex(where: { $0[3] == "[1]" }) else {
            throw EngineStartupProbe.Failure("Vector Lab did not load the fixture seed.")
        }
        focusRow(seed)
        for (view, distance) in [(Display.constellation, VectorMetric.cosine), (.atlas, .l2), (.matrix, .cosine)] {
            display = view
            metric = distance
            try await probe.wait(view.rawValue) { lens != nil }
            await findNeighbors(in: view)
            let expectedKeys = distance == .l2 ? ["[1]", "[2]", "[5]"] : ["[1]", "[2]"]
            guard display == view, exploringNeighbors, selectedRow == 0, rankedSearch?.seed.key == "[1]",
                  rankedSearch?.metric == distance, sample.columns.last == "distance",
                  sample.rows.map({ $0[3] }) == expectedKeys, Double(sample.rows[0][6]) == 0,
                  let nextDistance = Double(sample.rows[1][6]), nextDistance > 0 else {
                throw EngineStartupProbe.Failure("The exact search did not retain \(view.rawValue) and its ranked PostgreSQL distances.")
            }
            try await probe.wait("ranked \(view.rawValue)") {
                guard let lens else { return false }
                switch view {
                case .constellation: return lens.neighborhood.count == 2
                case .atlas: return lens.points.count == expectedKeys.count
                case .matrix: return lens.matrix.count == 2
                default: return false
                }
            }
        }
    }

    private var investigationMenu: some View {
        Menu("Investigations") {
            Button("Save investigation…") {
                let name = search.trimmingCharacters(in: .whitespacesAndNewlines)
                investigationName = "\(selectedColumn?.table ?? "Vector Lab") · \(name.isEmpty ? anchor?.first ?? "Sample" : name)"
                namingInvestigation = true
            }.disabled(profileID == nil || !sampleLoaded || !investigationsWritable)
            if !investigations.saved.isEmpty {
                Divider()
                ForEach(investigations.saved) { view in
                    Button(view.name) { Task { await restoreInvestigation(view) } }
                }
            } else if profileID == nil {
                Text("Save this connection as a profile to keep investigations.")
            } else {
                Text("No saved investigations")
            }
        }.disabled(busy)
    }

    private var controls: some View {
        HStack {
            Picker("Column", selection: Binding(get: { selectedColumn }, set: { column in
                selectedColumn = column
                selectedScope = ""
                scopes = []
                labels = []
                labelChoice = ""
                colorBy = ""
                clearSample()
            })) {
                ForEach(inventory) { Text($0.label).tag(Optional($0)) }
            }
            Picker("Space", selection: Binding(get: { selectedScope }, set: { scope in
                selectedScope = scope
                clearSample()
            })) {
                Text("All spaces").tag("")
                ForEach(scopes) { Text($0.label).tag($0.id) }
            }
            .disabled(scopes.isEmpty)
            Picker("Label", selection: Binding(get: { labelChoice }, set: { choice in
                labelChoice = choice
                Task { await loadSample() }
            })) {
                Text("Automatic").tag("")
                ForEach(labels) { Text($0.title).tag($0.id) }
            }.disabled(labels.isEmpty)
            if selectedColumn?.canExplore == false {
                Picker("Distance", selection: $metric) {
                    ForEach(VectorMetric.allCases) { Text($0.rawValue).tag($0) }
                }
            } else {
                TextField("Filter labels", text: $search).textFieldStyle(.roundedBorder)
                    .onSubmit { Task { await loadSample() } }
                Button("Load sample") { Task { await loadSample() } }.disabled(selectedColumn == nil)
                Button("Column health") { Task { await loadHealth() } }.disabled(selectedColumn == nil)
            }
        }.disabled(busy)
    }

    private func loadHealth() async {
        guard !busy, let column = selectedColumn, column.canExplore else { return }
        let scope = selectedScope
        busy = true
        status = "Reading column health…"
        defer { busy = false }
        do {
            health = try await Task.detached { try Database.vectorHealth(column, scope: scope, uri: address, password: password) }.value
            showHealth = true
            status = "Column health snapshot ready."
        } catch { status = error.localizedDescription }
    }

    private func healthSheet(_ report: VectorColumnHealth) -> some View {
        let scope = scopes.first { $0.id == selectedScope }?.label ?? "All spaces"
        let counts = report.linked?.counts ?? report.totals
        let fraction = counts.rows > 0 ? (Double(counts.embedded) / Double(counts.rows)).formatted(.percent.precision(.fractionLength(1))) : "—"
        let norm = report.norms.map { "\($0.lowerBound.formatted(.number.precision(.fractionLength(3))))–\($0.upperBound.formatted(.number.precision(.fractionLength(3))))" } ?? "—"
        return VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Column health").font(.title2.bold())
                Spacer()
                Button("Close") { showHealth = false }.keyboardShortcut(.cancelAction)
            }
            Text("\(selectedColumn?.label ?? "") · Read-only snapshot").foregroundStyle(.secondary)
            HStack(spacing: 18) {
                healthFact("Coverage", fraction)
                healthFact("Missing", counts.missing.formatted())
                healthFact("Zero vectors", report.sampleCount > 0 ? report.zeroCount.formatted() : "—")
                healthFact("Norm range", norm)
            }
            if let linked = report.linked {
                Text("\(linked.counts.embedded.formatted()) of \(linked.counts.rows.formatted()) rows in \(linked.relation) have an embedding in \(scope). Each linked record counts once.")
            }
            Text("Whole column · \(report.totals.rows.formatted()) rows · \(report.totals.embedded.formatted()) embedded · \(report.totals.missing.formatted()) missing")
            let dimensions = report.dimensions.keys.sorted().map { "\($0)D: \(report.dimensions[$0, default: 0])" }.joined(separator: " · ")
            Text("\(scope) · \(report.sampleCount.formatted()) vectors sampled (up to 500)\(dimensions.isEmpty ? "" : " · \(dimensions)")")
                .foregroundStyle(.secondary)
            if report.spaces.count > 1 {
                Divider()
                Text("Embedding sets").font(.headline)
                ScrollView {
                    VStack(alignment: .leading, spacing: 9) {
                        ForEach(report.spaces) { space in
                            HStack {
                                VStack(alignment: .leading, spacing: 4) {
                                    Text(space.scope.label)
                                    Text("\(space.counts.rows.formatted()) rows · \(space.counts.embedded.formatted()) embedded · \(space.counts.missing.formatted()) missing")
                                        .font(.caption).foregroundStyle(.secondary)
                                    ProgressView(value: Double(space.counts.rows), total: Double(max(1, report.spaces.first?.counts.rows ?? 1)))
                                }
                                Spacer()
                                Button("Explore") {
                                    showHealth = false
                                    selectedScope = space.scope.id
                                    search = ""
                                    Task { await loadSample() }
                                }.disabled(space.counts.embedded == 0)
                            }
                        }
                    }
                }.frame(maxHeight: 240)
            }
        }.padding(18).frame(minWidth: 560)
    }

    private func healthFact(_ title: String, _ value: String) -> some View {
        VStack(alignment: .leading) {
            Text(title).font(.caption).foregroundStyle(.secondary)
            Text(value).font(.headline.monospacedDigit())
        }.frame(maxWidth: .infinity, alignment: .leading)
    }

    private var visibleSampleRows: [Int] {
        if dimensions.count > 1, let group = dimensions.first(where: { $0.id == selectedDimension }) {
            return group.rows
        }
        return Array(sample.rows.indices)
    }

    private var sampleSummary: String {
        if exploringNeighbors { return "\(sample.rows.count) ranked by distance" }
        let count = dimensions.count > 1 ? "\(visibleSampleRows.count) of \(sample.rows.count)" : "\(sample.rows.count)"
        return "\(count) sampled\(sample.truncated ? " · sample limit reached" : "")"
    }

    private var samplePane: some View {
        VStack(alignment: .leading) {
            Text(exploringNeighbors ? "Exact neighbors" : "Embeddings").font(.headline)
            if dimensions.count > 1 {
                Picker("Dimensions", selection: Binding(get: { selectedDimension }, set: { size in
                    guard size != selectedDimension, let group = dimensions.first(where: { $0.id == size }) else { return }
                    selectedDimension = size
                    focusHistory.removeAll()
                    selectedRow = group.rows.first
                })) {
                    ForEach(dimensions) { group in
                        Text("\(group.id)D · \(group.rows.count.formatted()) rows").tag(group.id)
                    }
                }.disabled(busy)
            }
            List(selection: Binding(get: { selectedRow }, set: { focusRow($0) })) {
                ForEach(visibleSampleRows, id: \.self) { index in
                    VStack(alignment: .leading) {
                        Text(exploringNeighbors ? "\(index + 1). \(sample.rows[index][0])" : sample.rows[index][0])
                        if exploringNeighbors {
                            Text("Distance \(sample.rows[index][6])").font(.caption.monospacedDigit())
                        }
                        Text(sample.rows[index][1]).lineLimit(1).font(.system(.caption, design: .monospaced))
                            .foregroundStyle(.secondary)
                    }.tag(index)
                }
            }.disabled(busy)
            HStack {
                Button {
                    if let previous = focusHistory.popLast() { selectedRow = previous }
                } label: {
                    Label("Previous focus", systemImage: "arrow.left").labelStyle(.iconOnly)
                }.help("Back to the previous focus").disabled(busy || focusHistory.isEmpty)
                Button("Pin as reference") { pinnedRow = selectedRow }
                    .disabled(busy || selectedRow == nil || selectedRow == pinnedRow)
                if pinnedRow != nil { Button("Clear pin") { pinnedRow = nil }.disabled(busy) }
                Button("Metadata") { showMetadata = true }
                    .disabled(busy || selectedMetadata.isEmpty)
                    .popover(isPresented: $showMetadata, arrowEdge: .top) { metadataView }
            }
            if let pinnedRow, sample.rows.indices.contains(pinnedRow) {
                Text(referenceSummary(sample.rows[pinnedRow])).font(.caption).foregroundStyle(.secondary)
            }
            if let anchor, let values = VectorLens.components(anchor[1]) {
                vectorFingerprint(values)
            }
            Text(sampleSummary).font(.caption).foregroundStyle(.secondary)
        }
    }

    private func vectorFingerprint(_ vector: [Double]) -> some View {
        let focus = VectorLens.fingerprint(vector)
        let reference = pinnedRow.flatMap { index in
            sample.rows.indices.contains(index) ? VectorLens.components(sample.rows[index][1]) : nil
        }.map(VectorLens.fingerprint) ?? []
        let magnitude = (focus + reference).map { abs($0.mean) }.max() ?? 0
        return VStack(alignment: .leading, spacing: 5) {
            Text("Vector fingerprint").font(.caption.bold())
            fingerprintRow(focus, title: "Selected", magnitude: magnitude)
            if !reference.isEmpty {
                fingerprintRow(reference, title: "Pinned reference", magnitude: magnitude)
            }
        }
        .help("Signed mean by component band. Selected and pinned values share the same color scale.")
    }

    private func fingerprintRow(_ bands: [VectorLens.Band], title: String, magnitude: Double) -> some View {
        VStack(alignment: .leading, spacing: 3) {
            Text("\(title) · \(bands.last?.end ?? 0) dimensions").font(.caption2).foregroundStyle(.secondary)
            HStack(spacing: 1) {
                ForEach(bands.indices, id: \.self) { index in
                    let band = bands[index]
                    let caption = "\(title), components \(band.start + 1)–\(band.end) · mean \(band.mean.formatted(.number.precision(.fractionLength(5))))"
                    RoundedRectangle(cornerRadius: 1)
                        .fill((band.mean < 0 ? Color.orange : Color.teal).opacity(0.18 + (magnitude > 0 ? abs(band.mean) / magnitude : 0) * 0.82))
                        .frame(maxWidth: .infinity).frame(height: 14)
                        .help(caption).accessibilityLabel(caption)
                }
            }
        }
    }

    private var selectedMetadata: [String: VectorColorGroups.Field] {
        guard let selectedRow, colorGroups.metadata.indices.contains(selectedRow) else { return [:] }
        return colorGroups.metadata[selectedRow]
    }

    private var metadataView: some View {
        VStack(alignment: .leading, spacing: 9) {
            Text(anchor?[0] ?? "Embedding metadata").font(.headline)
            if let anchor, let vector = VectorLens.components(anchor[1]) {
                Text("\(vector.count) dimensions · Read-only sample").font(.caption).foregroundStyle(.secondary)
            }
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    ForEach(labels.filter { selectedMetadata[$0.id] != nil }) { field in
                        VStack(alignment: .leading, spacing: 3) {
                            Text(field.title).font(.caption).foregroundStyle(.secondary)
                            Text(selectedMetadata[field.id]?.displayText ?? "SQL NULL").textSelection(.enabled)
                        }.frame(maxWidth: .infinity, alignment: .leading)
                    }
                }
            }.frame(maxHeight: 270)
        }.padding(14).frame(width: 360)
    }

    private func referenceSummary(_ reference: [String]) -> String {
        let header = "Reference · \(reference[0])"
        guard let anchor else { return header }
        guard anchor[2] == reference[2], let a = VectorLens.components(anchor[1]), let b = VectorLens.components(reference[1]), a.count == b.count else {
            return header + " · select an embedding in the same space and dimension"
        }
        let pairs = zip(a, b)
        let l2 = sqrt(pairs.reduce(0.0) { $0 + pow($1.0 - $1.1, 2) })
        let dot = pairs.reduce(0.0) { $0 + $1.0 * $1.1 }
        let norms = sqrt(a.reduce(0.0) { $0 + $1 * $1 }) * sqrt(b.reduce(0.0) { $0 + $1 * $1 })
        let cosine = norms > 0 ? max(-1, min(1, dot / norms)).formatted(.number.precision(.fractionLength(4))) : "—"
        return header + " · cosine \(cosine) · L2 \(l2.formatted(.number.precision(.fractionLength(4))))"
    }

    private var neighborsPane: some View {
        VStack(alignment: .leading) {
            Text("Exact nearest neighbors").font(.headline)
            TextField("Paste vector JSON", text: $pastedVector)
                .textFieldStyle(.roundedBorder).font(.system(.body, design: .monospaced))
                .help("Search the selected embedding space using a pasted vector.")
                .disabled(!sampleLoaded || busy)
            HStack {
                Picker("Distance", selection: $metric) {
                    ForEach(VectorMetric.allCases) { Text($0.rawValue).tag($0) }
                }
                Button("Find neighbors") { Task { await findNeighbors() } }
                    .disabled(!sampleLoaded || (selectedRow == nil && pastedVectorInput.isEmpty))
            }.disabled(busy)
            Button("Explore results") { exploreNeighbors() }
                .disabled(neighbors.rows.isEmpty || busy)
            List(neighbors.rows.indices, id: \.self) { index in
                HStack {
                    Text(neighbors.rows[index][0])
                    Spacer()
                    Text(neighbors.rows[index][1]).monospacedDigit()
                }
            }
        }
    }

    private var detailPane: some View {
        VStack(alignment: .leading) {
            HStack {
                Picker("View", selection: $display) {
                    ForEach(Display.allCases) { Text($0.rawValue).tag($0) }
                }.pickerStyle(.menu).disabled(busy)
                if display.isVisualization {
                    Picker("Distance", selection: $metric) {
                        ForEach(VectorMetric.allCases) { Text($0.rawValue).tag($0) }
                    }.pickerStyle(.menu).disabled(busy)
                    Button("Find neighbors in view") {
                        let destination = display
                        Task { await findNeighbors(in: destination) }
                    }.disabled(busy || !sampleLoaded || anchor == nil)
                }
            }
            if (display == .atlas || display == .constellation) && !colorGroups.fields.isEmpty {
                Picker("Color by", selection: $colorBy) {
                    Text("Single color").tag("")
                    ForEach(labels.filter { colorGroups.fields[$0.id] != nil }) { Text($0.title).tag($0.id) }
                }.pickerStyle(.menu).disabled(busy)
                if let grouping = colorGroups.fields[colorBy] {
                    ScrollView(.horizontal) {
                        HStack(spacing: 10) {
                            ForEach(grouping.values.indices, id: \.self) { index in
                                HStack(spacing: 4) {
                                    Circle().fill(groupColor(index, grouping: grouping)).frame(width: 8, height: 8)
                                    Text(grouping.description(index))
                                }
                            }
                        }.font(.caption)
                    }
                }
            }
            if display == .neighbors {
                neighborsPane
            } else if display == .experiments {
                experimentPane
            } else if let lens, let anchor = selectedRow {
                switch display {
                case .neighbors, .experiments: EmptyView()
                case .atlas: atlas(lens, anchor: anchor)
                case .constellation: constellation(lens, anchor: anchor)
                case .matrix: matrix(lens)
                }
            } else {
                Text(selectedRow == nil ? "Select an embedding to explore the sample." : "Computing sample projection…")
                    .foregroundStyle(.secondary).frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
    }

    private var anchor: [String]? {
        guard let selectedRow, sample.rows.indices.contains(selectedRow) else { return nil }
        return sample.rows[selectedRow]
    }

    private var experimentPane: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                Picker("Distance", selection: $metric) {
                    ForEach(VectorMetric.allCases) { Text($0.rawValue).tag($0) }
                }.disabled(busy)
                if let anchor {
                    Text(anchor[0]).font(.headline)
                    Button("Check search quality") { Task { await checkQuality(anchor) } }
                        .disabled(busy || anchor[3] == "NULL")
                    if anchor[3] == "NULL" { Text("Search quality requires a readable primary key.").font(.caption) }
                    if let quality { qualityReport(quality) }
                    Divider()
                    Text("Compare pipelines").font(.headline)
                    if anchor[4] == "NULL" {
                        Text("Pipeline comparison requires a readable record or foreign key.").font(.caption)
                    } else if scopes.contains(where: { $0.id != anchor[2] }) {
                        Picker("Other space", selection: $targetScope) {
                            Text("Choose a space").tag("")
                            ForEach(scopes.filter { $0.id != anchor[2] }) { Text($0.label).tag($0.id) }
                        }.disabled(busy)
                        Button("Find matching embeddings") { Task { await loadCounterparts(anchor) } }
                            .disabled(busy || targetScope.isEmpty)
                        if !counterparts.columns.isEmpty && counterparts.rows.isEmpty {
                            Button("Explore other space") {
                                selectedScope = targetScope
                                search = ""
                                display = .neighbors
                                Task { await loadSample() }
                            }.disabled(busy)
                        } else if !counterparts.rows.isEmpty {
                            Picker("Matching embedding", selection: $counterpart) {
                                Text("Choose an embedding").tag(Optional<Int>.none)
                                ForEach(counterparts.rows.indices, id: \.self) { index in
                                    let row = counterparts.rows[index]
                                    Text("\(index + 1). \(row[0]) · \(String(row[1].prefix(52)))").tag(Optional(index))
                                }
                            }.disabled(busy)
                            Button("Compare nearest records") { Task { await comparePipelines(anchor) } }
                                .disabled(busy || counterpart == nil)
                        }
                        if let ranks { pipelineReport(ranks) }
                    } else {
                        Text("This column has one visible embedding space.").font(.caption)
                    }
                } else {
                    Text("Select an embedding to run an experiment.").foregroundStyle(.secondary)
                }
            }.frame(maxWidth: .infinity, alignment: .leading)
        }
    }

    private func qualityReport(_ result: VectorSearchQuality) -> some View {
        let plannedKeys = Set(result.planned.rows.map { $0[3] })
        let missed = result.exact.rows.filter { !plannedKeys.contains($0[3]) }
        let denominator = result.exact.rows.count
        return VStack(alignment: .leading, spacing: 7) {
            if result.planned.approximate && denominator > 0 {
                Text("\(result.shared) of \(denominator) exact neighbors returned · \((Double(result.shared) / Double(denominator)).formatted(.percent.precision(.fractionLength(1)))) overlap")
                    .font(.headline)
            } else if result.planned.approximate {
                Text("The exact baseline returned no neighbors.").font(.headline)
            } else {
                Text("PostgreSQL chose an exact search plan.").font(.headline)
            }
            Text("Planned \(result.planned.milliseconds.formatted(.number.precision(.fractionLength(2)))) ms · \(result.planned.rows.count) rows")
            Text("Exact \(result.exact.milliseconds.formatted(.number.precision(.fractionLength(2)))) ms · \(denominator) rows")
            if !result.planned.indexes.isEmpty { Text(result.planned.indexes.joined(separator: ", ")).font(.caption) }
            Text("One read-only snapshot. Both searches use the selected space and current label filter. Timings can vary, and ties can change the top 25.")
                .font(.caption).foregroundStyle(.secondary)
            ForEach(missed.indices, id: \.self) { index in Text("Missed · \(missed[index][0]) · \(missed[index][1])") }
            DisclosureGroup("Query plans") {
                Text("PLANNED\n" + result.planned.plan + "\n\nEXACT\n" + result.exact.plan)
                    .font(.system(.caption, design: .monospaced)).textSelection(.enabled)
            }
        }
    }

    private func pipelineReport(_ result: [VectorRankChange]) -> some View {
        VStack(alignment: .leading, spacing: 7) {
            Text("\(result.filter { $0.left != nil && $0.right != nil }.count) shared · \(result.filter { $0.right == nil }.count) left only · \(result.filter { $0.left == nil }.count) right only")
                .font(.headline)
            Text("Up to 25 embedding rows per space, grouped by underlying record. The anchor record is excluded.")
                .font(.caption).foregroundStyle(.secondary)
            Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 4) {
                GridRow { Text("Record").bold(); Text("Left").bold(); Text("Right").bold() }
                ForEach(result) { item in
                    GridRow { Text(item.label); Text(item.left.map(String.init) ?? "—"); Text(item.right.map(String.init) ?? "—") }
                }
            }
        }
    }

    private func clearExperiments() {
        quality = nil
        targetScope = ""
        counterparts = QueryResult()
        counterpart = nil
        ranks = nil
    }

    private func checkQuality(_ anchor: [String]) async {
        guard !busy, let column = selectedColumn else { return }
        busy = true
        status = "Comparing PostgreSQL search plans…"
        quality = nil
        let filter = search, distance = metric, label = labelChoice
        defer { busy = false }
        do {
            quality = try await Task.detached {
                try Database.vectorSearchQuality(column, anchor: anchor, search: filter, metric: distance, uri: address, password: password, labelChoice: label)
            }.value
            status = "Search quality measured in a read-only snapshot."
        } catch { status = error.localizedDescription }
    }

    private func loadCounterparts(_ anchor: [String]) async {
        guard !busy, let column = selectedColumn, !targetScope.isEmpty else { return }
        busy = true
        status = "Looking for the same record in the selected space…"
        counterparts = QueryResult()
        counterpart = nil
        ranks = nil
        let scope = targetScope, label = labelChoice
        defer { busy = false }
        do {
            counterparts = try await Task.detached {
                try Database.vectorCounterparts(column, recordKey: anchor[4], scope: scope, uri: address, password: password, labelChoice: label)
            }.value
            if counterparts.rows.count == 1 { counterpart = 0 }
            status = counterparts.rows.isEmpty ? "This record has no embedding in the selected space." :
                "\(counterparts.rows.count) matching embeddings\(counterparts.truncated ? " · preview limited" : "")."
        } catch { status = error.localizedDescription }
    }

    private func comparePipelines(_ anchor: [String]) async {
        guard !busy, let column = selectedColumn, let counterpart, counterparts.rows.indices.contains(counterpart) else { return }
        busy = true
        status = "Comparing nearest records across embedding spaces…"
        ranks = nil
        let other = counterparts.rows[counterpart], distance = metric, label = labelChoice
        defer { busy = false }
        do {
            ranks = try await Task.detached {
                try Database.vectorComparePipelines(column, left: anchor, right: other, metric: distance, uri: address, password: password, labelChoice: label)
            }.value
            status = "Pipeline comparison measured in a read-only snapshot."
        } catch { status = error.localizedDescription }
    }

    private func atlas(_ lens: VectorLens, anchor: Int) -> some View {
        let extent = max(lens.points.map { max(abs($0.x), abs($0.y)) }.max() ?? 0, 1e-30)
        return VStack(alignment: .leading) {
            Text("PC1 × PC2 · \(lens.points.count) comparable rows · \(lens.variance.formatted(.percent.precision(.fractionLength(1)))) variance")
                .font(.caption).foregroundStyle(.secondary)
            HStack {
                Toggle("Select region", isOn: $selectingAtlasRegion).toggleStyle(.button)
                Button("Clear selection") { atlasRegion = nil }.disabled(atlasRegion == nil)
                Spacer()
                Button {
                    atlasZoom = max(1, atlasZoom / 1.25)
                } label: {
                    Label("Zoom out", systemImage: "minus.magnifyingglass").labelStyle(.iconOnly)
                }.disabled(atlasZoom <= 1)
                Button {
                    atlasZoom = min(4, atlasZoom * 1.25)
                } label: {
                    Label("Zoom in", systemImage: "plus.magnifyingglass").labelStyle(.iconOnly)
                }.disabled(atlasZoom >= 4)
                Button("Reset zoom") { atlasZoom = 1 }.disabled(atlasZoom == 1)
            }
            GeometryReader { geometry in
                let width = geometry.size.width * atlasZoom
                let height = geometry.size.height * atlasZoom
                let scale = min(width, height) * 0.42 / extent
                let positions = lens.points.map { CGPoint(x: width / 2 + $0.x * scale, y: height / 2 - $0.y * scale) }
                let selected = Set(atlasRegion ?? [])
                ScrollView([.horizontal, .vertical]) {
                    ZStack {
                        Canvas { context, size in
                            var axes = Path()
                            axes.move(to: CGPoint(x: 0, y: size.height / 2))
                            axes.addLine(to: CGPoint(x: size.width, y: size.height / 2))
                            axes.move(to: CGPoint(x: size.width / 2, y: 0))
                            axes.addLine(to: CGPoint(x: size.width / 2, y: size.height))
                            context.stroke(axes, with: .color(.secondary.opacity(0.4)))
                        }
                        ForEach(lens.points.indices, id: \.self) { index in
                            let row = lens.points[index].row
                            let highlighted = atlasRegion == nil ? row == anchor : selected.contains(row)
                            Button { focusRow(row) } label: {
                                Circle().fill(plotColor(row, anchor: anchor))
                                    .overlay { if highlighted { Circle().strokeBorder(.primary, lineWidth: 1.5) } }
                                    .frame(width: highlighted ? 12 : 8, height: highlighted ? 12 : 8)
                                    .opacity(atlasRegion == nil || highlighted ? 1 : 0.35)
                            }.buttonStyle(.plain).help(pointDescription(row)).accessibilityLabel(pointDescription(row))
                                .position(positions[index])
                        }
                        if selectingAtlasRegion {
                            Rectangle().fill(Color.clear).contentShape(Rectangle())
                                .gesture(DragGesture(minimumDistance: 3)
                                    .updating($atlasDrag) { drag, bounds, _ in bounds = atlasBounds(from: drag.startLocation, to: drag.location) }
                                    .onEnded { drag in
                                        let bounds = atlasBounds(from: drag.startLocation, to: drag.location)
                                        let matches = lens.points.indices.filter { bounds.contains(positions[$0]) }.map { lens.points[$0].row }
                                        if matches.count == 1, let row = matches.first { focusRow(row) }
                                        else { atlasRegion = matches }
                                    })
                        }
                        if let atlasDrag {
                            Rectangle().fill(Color.accentColor.opacity(0.13))
                                .border(Color.accentColor)
                                .frame(width: atlasDrag.width, height: atlasDrag.height)
                                .position(x: atlasDrag.midX, y: atlasDrag.midY)
                                .allowsHitTesting(false)
                        }
                    }.frame(width: width, height: height)
                }
            }
            if let atlasRegion {
                Text("\(atlasRegion.count) embeddings selected").font(.caption.bold())
                if !atlasRegion.isEmpty {
                    ScrollView {
                        VStack(alignment: .leading, spacing: 3) {
                            ForEach(atlasRegion.prefix(15), id: \.self) { row in
                                Text(pointDescription(row)).font(.caption)
                            }
                        }.frame(maxWidth: .infinity, alignment: .leading)
                    }
                    .frame(maxHeight: 90)
                }
            }
        }
    }

    private func atlasBounds(from start: CGPoint, to end: CGPoint) -> CGRect {
        CGRect(x: min(start.x, end.x), y: min(start.y, end.y),
               width: abs(end.x - start.x), height: abs(end.y - start.y))
    }

    private func resetAtlas() {
        atlasZoom = 1
        selectingAtlasRegion = false
        atlasRegion = nil
    }

    private func groupColor(_ index: Int, grouping: VectorColorGroups.Grouping) -> Color {
        guard grouping.values[index] != nil else { return .secondary }
        return Color(hue: (0.57 + Double(index) * 0.618).truncatingRemainder(dividingBy: 1), saturation: 0.76, brightness: 0.78)
    }

    private func plotColor(_ row: Int, anchor: Int) -> Color {
        guard let grouping = colorGroups.fields[colorBy], grouping.rowGroups.indices.contains(row) else {
            return row == anchor ? .orange : .teal
        }
        return groupColor(grouping.rowGroups[row], grouping: grouping)
    }

    private func pointDescription(_ row: Int) -> String {
        let title = sample.rows[row][0]
        guard let grouping = colorGroups.fields[colorBy], grouping.rowGroups.indices.contains(row) else { return title }
        return title + " · " + grouping.description(grouping.rowGroups[row])
    }

    private func constellation(_ lens: VectorLens, anchor: Int) -> some View {
        let nearby = Array(lens.neighborhood.filter { $0.row != anchor }.prefix(6))
        return VStack(alignment: .leading) {
            Text("Cosine similarity · nearest 6 in the loaded sample")
                .font(.caption).foregroundStyle(.secondary)
            if nearby.isEmpty { Text("No comparable nonzero neighbors in this sample.") }
            GeometryReader { geometry in
                let center = CGPoint(x: geometry.size.width / 2, y: geometry.size.height / 2)
                let positions = nearby.indices.map { index in
                    let angle = Double(index) * 2 * .pi / Double(nearby.count)
                    return CGPoint(x: center.x + cos(angle) * geometry.size.width * 0.30,
                                   y: center.y + sin(angle) * geometry.size.height * 0.30)
                }
                ZStack {
                    Canvas { context, _ in
                        for point in positions {
                            var link = Path()
                            link.move(to: center)
                            link.addLine(to: point)
                            context.stroke(link, with: .color(.teal.opacity(0.6)), lineWidth: 2)
                        }
                    }
                    Label(sample.rows[anchor][0], systemImage: "circle.fill")
                        .foregroundStyle(plotColor(anchor, anchor: anchor)).lineLimit(1).padding(6).background(.regularMaterial).position(center)
                    ForEach(nearby.indices, id: \.self) { index in
                        Button { focusRow(nearby[index].row) } label: {
                            VStack {
                                Label(sample.rows[nearby[index].row][0], systemImage: "circle.fill")
                                    .foregroundStyle(plotColor(nearby[index].row, anchor: anchor)).lineLimit(1)
                                Text(nearby[index].cosine.formatted(.number.precision(.fractionLength(3))))
                                    .font(.caption.monospacedDigit())
                            }.frame(maxWidth: 135)
                        }.help(pointDescription(nearby[index].row)).position(positions[index])
                    }
                }
            }
        }
    }

    private func matrix(_ lens: VectorLens) -> some View {
        VStack(alignment: .leading) {
            Text(comparison.isEmpty ? "Pairwise cosine · choose a cell to compare" : comparison).font(.caption)
            if lens.matrix.isEmpty { Text("Choose a nonzero vector to compare cosine similarity.") }
            ScrollView([.horizontal, .vertical]) {
                Grid(alignment: .leading, horizontalSpacing: 2, verticalSpacing: 2) {
                    GridRow {
                        Text("")
                        ForEach(lens.matrix.indices, id: \.self) { Text("\($0 + 1)").font(.caption) }
                    }
                    ForEach(lens.matrix.indices, id: \.self) { row in
                        GridRow {
                            Text("\(row + 1)  \(sample.rows[lens.neighborhood[row].row][0])")
                                .font(.caption).lineLimit(1).frame(width: 110, alignment: .leading)
                            ForEach(lens.matrix[row].indices, id: \.self) { col in
                                let score = lens.matrix[row][col]
                                let caption = "\(sample.rows[lens.neighborhood[row].row][0]) ↔ \(sample.rows[lens.neighborhood[col].row][0]) · \(score.formatted(.number.precision(.fractionLength(5))))"
                                Button { comparison = caption } label: {
                                    RoundedRectangle(cornerRadius: 2).fill((score >= 0 ? Color.orange : Color.teal)
                                        .opacity(0.18 + abs(score) * 0.82)).frame(width: 21, height: 21)
                                }.buttonStyle(.plain).help(caption).accessibilityLabel(caption)
                            }
                        }
                    }
                }
            }
        }
    }

    private func focusRow(_ index: Int?) {
        atlasRegion = nil
        guard selectedRow != index else { return }
        if let selectedRow, index != nil {
            if focusHistory.count == 50 { focusHistory.removeFirst() }
            focusHistory.append(selectedRow)
        }
        selectedRow = index
    }

    private func clearSample() {
        exploringNeighbors = false
        rankedSearch = nil
        sample = QueryResult()
        sampleID = UUID()
        dimensions = []
        selectedDimension = 0
        colorGroups = VectorColorGroups()
        sampleLoaded = false
        primaryKey = []
        selectedRow = nil
        focusHistory.removeAll()
        pastedVector = ""
        resetAtlas()
        pinnedRow = nil
        clearNeighbors()
        coverage = ""
    }

    private func exploreNeighbors(in destination: Display = .atlas) {
        guard !busy, !neighbors.rows.isEmpty else { return }
        let ranked = Database.vectorNeighborSample(neighbors)
        sample = ranked
        sampleID = UUID()
        dimensions = VectorLens.dimensions(in: ranked.rows)
        selectedDimension = dimensions.first?.id ?? 0
        exploringNeighbors = true
        rankedSearch = neighborSearch
        selectedRow = 0
        pinnedRow = nil
        focusHistory.removeAll()
        pastedVector = ""
        clearNeighbors()
        clearExperiments()
        resetAtlas()
        colorGroups = VectorColorGroups(rows: ranked.rows)
        if colorGroups.fields[colorBy] == nil { colorBy = "" }
        display = destination
        status = "Exploring \(ranked.rows.count) exact neighbors · \(metric.rawValue)"
    }

    private func clearNeighbors() {
        neighbors = QueryResult()
        neighborsLoaded = false
        neighborSearch = nil
    }

    private func loadInventory() async {
        guard !busy else { return }
        busy = true
        status = "Discovering pgvector columns…"
        do {
            let address = address, password = password
            let (columns, schema) = try await Task.detached {
                let columns = try Database.vectorInventory(address, password: password, includeSparse: true)
                let schema = columns.isEmpty ? try Database.extensionInventory(address, password: password)
                    .first(where: { $0.name == "vector" && !$0.installed.isEmpty })?.schema : nil
                return (columns, schema)
            }.value
            inventory = columns
            extensionSchema = schema ?? ""
            selectedColumn = inventory.first
            status = inventory.isEmpty ? "" : "Choose a column to inspect."
        } catch {
            status = error.localizedDescription
        }
        busy = false
        guard let profileID, !inventory.isEmpty else { return }
        do {
            investigations = try workspaceStore.vectorInvestigations(for: profileID)
            if let last = investigations.last { await restoreInvestigation(last) }
        } catch {
            investigationsWritable = false
            status = "Could not read saved investigations. \(error.localizedDescription)"
        }
    }

    @discardableResult
    private func loadSample(restore: VectorInvestigation? = nil) async -> Bool {
        guard !busy, let column = selectedColumn, column.canExplore else { return false }
        let scope = selectedScope
        let filter = search
        let label = labelChoice
        busy = true
        status = "Loading vector coverage and sample…"
        defer { busy = false }
        do {
            let result = try await Task.detached {
                try Database.vectorInspect(column, scope: scope, search: filter, uri: address, password: password,
                                           restore: restore, labelChoice: label)
            }.value
            scopes = result.scopes
            clearSample()
            sample = result.rows
            sampleLoaded = true
            exploringNeighbors = result.ranked
            if result.ranked { rankedSearch = restore?.rankedSearch }
            primaryKey = result.primaryKey
            selectedScope = result.appliedScope
            labels = result.labels
            labelChoice = result.appliedLabel
            colorGroups = VectorColorGroups(rows: sample.rows)
            if colorGroups.fields[colorBy] == nil { colorBy = "" }
            if let focus = result.restoredFocus { selectedRow = sample.rows.firstIndex { $0[3] == focus } }
            if result.ranked, selectedRow == nil, !sample.rows.isEmpty { selectedRow = 0 }
            dimensions = VectorLens.dimensions(in: sample.rows)
            let group = selectedRow.flatMap { focus in dimensions.first { $0.rows.contains(focus) } } ?? dimensions.first
            selectedDimension = group?.id ?? 0
            if dimensions.count > 1, selectedRow == nil { selectedRow = group?.rows.first }
            if let pin = result.restoredPin { pinnedRow = sample.rows.firstIndex { $0[3] == pin } }
            if let counts = result.coverage.rows.first, counts.count == 3 {
                coverage = "\(counts[1]) of \(counts[0]) embedded · \(counts[2]) missing"
            }
            if !result.notice.isEmpty { status = result.notice }
            else if let restore { status = "Restored \(restore.name)." }
            else { status = "Select a row to find neighbors in its embedding space." }
            return result.notice.isEmpty
        } catch {
            clearSample()
            status = error.localizedDescription
            return false
        }
    }

    private func captureInvestigation(name: String, id: UUID = UUID()) -> VectorInvestigation? {
        guard sampleLoaded, let column = selectedColumn else { return nil }
        func bookmark(_ index: Int?) -> VectorBookmark? {
            guard let index, sample.rows.indices.contains(index), !primaryKey.isEmpty, sample.rows[index][3] != "NULL" else { return nil }
            return VectorBookmark(columns: primaryKey, key: sample.rows[index][3])
        }
        return VectorInvestigation(id: id, name: name, source: column.id, scope: selectedScope, filter: search,
                                   display: display.rawValue, metric: metric.rawValue, focus: bookmark(selectedRow), pin: bookmark(pinnedRow),
                                   restoreNeighbors: rankedSearch == nil && display == .neighbors && neighborsLoaded && pastedVectorInput.isEmpty,
                                   label: labelChoice.isEmpty ? nil : labelChoice,
                                   colorBy: colorBy.isEmpty ? nil : colorBy, rankedSearch: rankedSearch)
    }

    private func rememberInvestigation() {
        guard let profileID, investigationsWritable, let view = captureInvestigation(name: "Last investigation", id: recentObservationID) else { return }
        if let last = investigations.last, last.source == view.source, last.scope == view.scope, last.filter == view.filter,
           last.display == view.display, last.metric == view.metric, last.focus == view.focus, last.pin == view.pin, last.label == view.label,
           last.colorBy == view.colorBy, last.rankedSearch == view.rankedSearch,
           (last.restoreNeighbors ?? false) == view.restoreNeighbors { return }
        do {
            investigations = try workspaceStore.updateVectorInvestigations(for: profileID) { $0.last = view }
        } catch { status = "Could not remember the Vector Lab view. \(error.localizedDescription)" }
    }

    private func saveInvestigation() {
        let name = investigationName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let profileID, investigationsWritable, !name.isEmpty, var view = captureInvestigation(name: name) else { return }
        do {
            investigations = try workspaceStore.updateVectorInvestigations(for: profileID) { next in
                if let previous = next.saved.firstIndex(where: { $0.name == view.name && $0.source == view.source }) {
                    view.id = next.saved.remove(at: previous).id
                }
                next.saved.insert(view, at: 0)
                next.last = view
            }
            if exploringNeighbors && view.rankedSearch == nil {
                status = "Investigation saved. Restoring ranked results requires a seed row with a readable primary key."
            } else {
                status = selectedRow != nil && view.focus == nil || pinnedRow != nil && view.pin == nil ?
                    "Investigation saved. Restoring selected rows requires a readable primary key." : "Investigation saved locally."
            }
        } catch { status = error.localizedDescription }
    }

    private func restoreInvestigation(_ view: VectorInvestigation) async {
        guard !busy else { return }
        guard let column = inventory.first(where: { $0.id == view.source }) else {
            status = "The saved vector column is unavailable."
            return
        }
        clearSample()
        selectedColumn = column
        selectedScope = view.scope
        labelChoice = view.label ?? ""
        colorBy = view.colorBy ?? ""
        search = view.filter
        metric = VectorMetric(rawValue: view.metric) ?? .cosine
        display = Display(rawValue: view.display) ?? .neighbors
        let restored = await loadSample(restore: view)
        if restored, view.rankedSearch == nil, view.restoreNeighbors == true, selectedRow != nil { await findNeighbors() }
    }

    private var pastedVectorInput: String {
        pastedVector.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private func findNeighbors(in destination: Display? = nil) async {
        guard !busy, sampleLoaded, let column = selectedColumn else { return }
        let pasted = destination == nil ? pastedVectorInput : ""
        let row = selectedRow.flatMap { sample.rows.indices.contains($0) ? sample.rows[$0] : nil }
        let isPasted = !pasted.isEmpty
        guard let seed = isPasted ? pasted : row?[1] else { return }
        let scope = isPasted ? selectedScope : row?[2] ?? ""
        let filter = isPasted ? "" : search
        let anchorName = isPasted ? "pasted vector" : row?[0] ?? "selected embedding"
        let distance = metric
        let label = labelChoice
        busy = true
        status = "Searching PostgreSQL…"
        defer {
            busy = false
            if let destination, neighborsLoaded { exploreNeighbors(in: destination) }
        }
        do {
            neighbors = try await Task.detached {
                try Database.vectorNeighbors(column, scope: scope, search: filter, seed: seed,
                                             metric: distance, uri: address, password: password, labelChoice: label)
            }.value
            if !isPasted, let row, row[3] != "NULL", !primaryKey.isEmpty {
                neighborSearch = VectorRankedSearch(seed: VectorBookmark(columns: primaryKey, key: row[3]),
                    scope: scope, filter: filter, metric: distance)
            } else {
                neighborSearch = nil
            }
            neighborsLoaded = true
            status = "\(neighbors.rows.count) results · \(distance.rawValue) · anchor \(anchorName)"
        } catch {
            clearNeighbors()
            status = error.localizedDescription
        }
    }
}
