import AppKit
import SwiftUI

/// What the time series sheet reads next: the chosen measure. Changed on the main actor only.
final class MongoMeasureInputs: ObservableObject, @unchecked Sendable {
    @Published var measures: [String] = []
    @Published var measure = ""
}

/// What the GridFS sheet reads next: the bucket and the file to preview, and the image the last read found.
final class MongoGridFsInputs: ObservableObject, @unchecked Sendable {
    @Published var buckets: [String] = []
    @Published var bucket = ""
    @Published var image: Data?
    var chosen = ""
    var files: [MongoGridFs.FileEntry] = []
}

/// Whether the change stream sheet should watch, what the last read found, and the stream itself.
final class MongoWatchInputs: ObservableObject, @unchecked Sendable {
    @Published var wanted = false
    @Published var watching = false
    @Published var unavailable = false
    let watcher = MongoChangeWatcher()
}

enum MongoExtraView: String, Identifiable, CaseIterable {
    case changes = "Change stream", timeSeries = "Time series", rules = "Validation rules", gridFs = "GridFS files", health = "Index health"
    var id: String { rawValue }
}

/// The More views menu (README, MongoDB views): change stream, time series, validation rules, GridFS files and index
/// health, each in an InsightSheet. GridFS covers the database; the others need a collection.
struct MongoExtrasMenu: View {
    let session: MongoWorkspace
    let collection: String?
    let isView: Bool
    @State private var showing: MongoExtraView?

    var body: some View {
        Menu {
            ForEach(MongoExtraView.allCases) { view in
                Button(view.rawValue) { showing = view }
                    .disabled(view != .gridFs && (collection == nil || isView))
            }
        } label: {
            Label("More views", systemImage: "ellipsis.circle")
        }
        .fixedSize()
        .help("Change stream, time series, validation rules, GridFS files and index health")
        .accessibilityLabel("More MongoDB views")
        .sheet(item: $showing) { view in sheet(view) }
    }

    @ViewBuilder
    private func sheet(_ view: MongoExtraView) -> some View {
        let name = collection ?? ""
        switch view {
        case .changes:
            MongoChangeSheet(session: session, collection: name)
        case .timeSeries:
            MongoTimeSeriesSheet(session: session, collection: name)
        case .rules:
            InsightSheet(title: "Validation rules", subtitle: "\(name) · its validator as fields",
                         load: { [session] in try await Task.detached { try MongoValidation.report(session.validationRules(collection: name)) }.value })
        case .gridFs:
            MongoGridFsSheet(session: session, collection: name)
        case .health:
            InsightSheet(title: "Index health", subtitle: "\(name) · index sizes and use",
                         load: { [session] in try await Task.detached { try MongoIndexHealth.report(session.indexHealth(collection: name)) }.value })
        }
    }
}

/// Start and Stop; while watching, the sheet reads again about once a second and each read adds what arrived.
struct MongoChangeSheet: View {
    let session: MongoWorkspace
    let collection: String
    @StateObject private var inputs = MongoWatchInputs()

    var body: some View {
        InsightSheet(title: "Change stream", subtitle: "\(collection) · inserts, updates and deletes as they happen",
                     load: { [session, collection, inputs] in try await Self.read(session, collection, inputs) },
                     tools: { [inputs] reload in AnyView(MongoChangeTools(inputs: inputs, reload: reload)) })
    }

    @MainActor
    private static func read(_ session: MongoWorkspace, _ collection: String, _ inputs: MongoWatchInputs) async throws -> InsightReport {
        let wanted = inputs.wanted
        let watcher = inputs.watcher
        let read = try await Task.detached { try watcher.read(session, collection: collection, wanted: wanted) }.value
        inputs.watching = read.watching
        inputs.unavailable = read.unavailable
        if wanted && !read.watching { inputs.wanted = false }
        return read.report
    }
}

struct MongoChangeTools: View {
    @ObservedObject var inputs: MongoWatchInputs
    let reload: () -> Void

    var body: some View {
        HStack(spacing: 10) {
            Button(inputs.wanted ? "Stop" : "Start watching") {
                inputs.wanted.toggle()
                reload()
            }
            .buttonStyle(.trailPrimary)
            .disabled(inputs.unavailable)
            .accessibilityLabel("Start or stop watching the change stream")
            if inputs.watching {
                Text("Reading new events about once a second.").font(.trail(12)).foregroundStyle(.secondary)
            }
        }
        .task(id: inputs.wanted) {
            while inputs.wanted && !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 1_200_000_000)
                if inputs.wanted && !Task.isCancelled { reload() }
            }
        }
    }
}

/// A measure picker; choosing one reads again.
struct MongoTimeSeriesSheet: View {
    let session: MongoWorkspace
    let collection: String
    @StateObject private var inputs = MongoMeasureInputs()

    var body: some View {
        InsightSheet(title: "Time series", subtitle: "\(collection) · measurements over time",
                     load: { [session, collection, inputs] in try await Self.read(session, collection, inputs) },
                     figureHeight: 320,
                     tools: { [inputs] reload in AnyView(MongoMeasureTools(inputs: inputs, reload: reload)) })
    }

    @MainActor
    private static func read(_ session: MongoWorkspace, _ collection: String, _ inputs: MongoMeasureInputs) async throws -> InsightReport {
        let measure = inputs.measure
        let reading = try await Task.detached { try session.timeSeries(collection: collection, measure: measure) }.value
        inputs.measures = reading.measures
        inputs.measure = reading.measure
        return MongoTimeSeries.report(reading)
    }
}

struct MongoMeasureTools: View {
    @ObservedObject var inputs: MongoMeasureInputs
    let reload: () -> Void

    var body: some View {
        if !inputs.measures.isEmpty {
            Picker("Measure", selection: Binding(get: { inputs.measure }, set: { inputs.measure = $0; reload() })) {
                ForEach(inputs.measures, id: \.self) { Text($0).tag($0) }
            }
            .frame(maxWidth: 260)
        }
    }
}

/// A bucket picker, the files as bars (click one to preview it), and an image preview above the facts.
struct MongoGridFsSheet: View {
    let session: MongoWorkspace
    let collection: String
    @StateObject private var inputs = MongoGridFsInputs()

    var body: some View {
        InsightSheet(title: "GridFS", subtitle: "\(session.database) · GridFS files",
                     load: { [session, collection, inputs] in try await Self.read(session, collection, inputs) },
                     tools: { [inputs] reload in AnyView(MongoGridFsTools(inputs: inputs, reload: reload)) },
                     expand: { [inputs] key in
                         guard let index = Int(key), index >= 0, index < inputs.files.count else { return }
                         inputs.chosen = inputs.files[index].filter
                     })
    }

    @MainActor
    private static func read(_ session: MongoWorkspace, _ collection: String, _ inputs: MongoGridFsInputs) async throws -> InsightReport {
        var near = ""
        if collection.hasSuffix(".files") || collection.hasSuffix(".chunks"), let dot = collection.lastIndex(of: ".") {
            near = String(collection[..<dot])
        }
        let bucket = inputs.bucket, chosen = inputs.chosen
        let read = try await Task.detached { try session.gridFs(bucket: bucket, near: near, chosen: chosen) }.value
        inputs.buckets = read.buckets
        inputs.bucket = read.bucket
        inputs.files = read.files
        var image: Data?
        if let preview = read.preview, !preview.bytes.isEmpty, ["png", "jpeg", "gif", "webp"].contains(preview.kind) { image = preview.bytes }
        inputs.image = image
        return read.report
    }
}

struct MongoGridFsTools: View {
    @ObservedObject var inputs: MongoGridFsInputs
    let reload: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            if !inputs.buckets.isEmpty {
                Picker("Bucket", selection: Binding(get: { inputs.bucket }, set: { inputs.bucket = $0; inputs.chosen = ""; reload() })) {
                    ForEach(inputs.buckets, id: \.self) { Text($0).tag($0) }
                }
                .frame(maxWidth: 260)
            }
            if let data = inputs.image {
                if let image = NSImage(data: data) {
                    Image(nsImage: image)
                        .resizable()
                        .scaledToFit()
                        .frame(maxWidth: 480, maxHeight: 220, alignment: .leading)
                        .accessibilityLabel("GridFS image preview")
                } else {
                    Text("macOS couldn't decode this image.").font(.trail(12)).foregroundStyle(.secondary)
                }
            }
        }
    }
}
