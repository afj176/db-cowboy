import SwiftUI

/// Draws a Figure in the current theme. Hovering a mark shows its description under the figure; clicking a mark with
/// a key reports it.
struct FigureCanvas: View {
    let figure: Figure
    var picked: ((String) -> Void)?
    @Environment(\.trail) private var theme
    @State private var hovered = ""

    private func color(_ role: String) -> Color { TrailTheme.color(Figures.roleColor(role, dark: theme.isDark)) }

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            ScrollView([.horizontal, .vertical]) {
                Canvas { context, _ in
                    for mark in figure.marks {
                        let rect = CGRect(x: mark.x, y: mark.y, width: mark.w, height: mark.h)
                        switch mark.kind {
                        case "Text", "Label":
                            let text = Text(mark.text).font(.trail(mark.size, mark.bold ? .semibold : .regular)).foregroundColor(color(mark.role))
                            let width = mark.w > 0 ? mark.w : figure.width - mark.x
                            let resolved = context.resolve(text)
                            let box = CGRect(x: mark.x, y: mark.y, width: max(1, width), height: mark.size * 1.5)
                            var clipped = context
                            clipped.clip(to: Path(box))
                            clipped.draw(resolved, in: box)
                        case "Line":
                            var path = Path()
                            path.move(to: CGPoint(x: mark.x, y: mark.y))
                            path.addLine(to: CGPoint(x: mark.x + mark.w, y: mark.y + mark.h))
                            context.stroke(path, with: .color(color(mark.role)), lineWidth: 1.4)
                        case "Dot":
                            context.fill(Path(ellipseIn: rect), with: .color(color(mark.role)))
                        default:
                            context.fill(Path(roundedRect: rect, cornerRadius: 2), with: .color(color(mark.role)))
                        }
                    }
                }
                .frame(width: figure.width, height: figure.height)
                .contentShape(Rectangle())
                .gesture(SpatialTapGesture().onEnded { value in
                    if let mark = Figures.hit(figure, x: value.location.x, y: value.location.y), !mark.key.isEmpty { picked?(mark.key) }
                })
                .onContinuousHover { phase in
                    switch phase {
                    case .active(let location): hovered = Figures.hit(figure, x: location.x, y: location.y)?.tip ?? ""
                    case .ended: hovered = ""
                    }
                }
                .accessibilityElement(children: .ignore)
                .accessibilityLabel(figure.marks.compactMap { $0.kind == "Rect" || $0.kind == "Dot" ? ($0.tip.isEmpty ? nil : $0.tip) : nil }
                    .prefix(40).joined(separator: "; "))
            }
            Text(hovered.isEmpty ? " " : hovered).font(.trail(12)).foregroundStyle(.secondary).lineLimit(1)
        }
    }
}

/// The sheet each engine's signature view shares: facts, a drawn figure, and tables in sections.
struct InsightSheet: View {
    let title: String
    let subtitle: String
    let load: @Sendable () async throws -> InsightReport
    /// Receives the key of a clicked mark; returning true closes the sheet.
    var picked: ((String) -> Bool)?
    var figureHeight: CGFloat = 300
    /// Inputs under the header (such as a graph's start document); they get a closure that reads again.
    var tools: ((@escaping () -> Void) -> AnyView)?
    /// When set, a click on a mark calls this and reads again, instead of picked.
    var expand: ((String) -> Void)?
    @Environment(\.dismiss) private var dismiss
    @State private var report: InsightReport?
    @State private var problem = ""
    @State private var loading = false
    @State private var readAt: Date?
    @State private var section = ""
    @State private var options = ResultGridOptions()

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                VStack(alignment: .leading, spacing: 2) {
                    Text(subtitle).font(.trail(18, .semibold))
                    Text(readAt.map { "Read at \($0.formatted(date: .omitted, time: .standard))" } ?? "Reading…")
                        .font(.trail(12)).foregroundStyle(.secondary)
                }
                Spacer()
                Button("Refresh") { Task { await refresh() } }.disabled(loading)
                Button("Done") { dismiss() }.keyboardShortcut(.defaultAction)
            }
            if let tools { tools({ Task { await refresh() } }) }
            if !problem.isEmpty {
                Text(problem).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            if let report {
                if !report.facts.isEmpty {
                    Grid(alignment: .leading, horizontalSpacing: 24, verticalSpacing: 6) {
                        ForEach(Array(stride(from: 0, to: report.facts.count, by: 2)), id: \.self) { start in
                            GridRow {
                                ForEach(report.facts[start..<min(start + 2, report.facts.count)]) { fact in
                                    Text(fact.name).foregroundStyle(.secondary)
                                    Text(fact.value).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
                                }
                            }
                        }
                    }
                    .font(.trail(13))
                    .padding(14)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .trailPanel()
                }
                if report.figure != nil || !report.caption.isEmpty {
                    VStack(alignment: .leading, spacing: 6) {
                        if let figure = report.figure {
                            FigureCanvas(figure: figure) { key in
                                if let expand {
                                    guard !loading else { return }
                                    expand(key)
                                    Task { await refresh() }
                                } else if picked?(key) == true { dismiss() }
                            }
                                .frame(maxHeight: min(figureHeight, figure.height + 30))
                                .accessibilityLabel(title)
                        }
                        if !report.caption.isEmpty {
                            Text(report.caption).font(.trail(12.5)).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                        }
                    }
                    .padding(12)
                    .trailPanel()
                }
                let current = report.sections.first { $0.title == section } ?? report.sections.first
                if report.sections.count > 1 {
                    Picker("Section", selection: Binding(get: { current?.title ?? "" }, set: { section = $0 })) {
                        ForEach(report.sections) { Text($0.title).tag($0.title) }
                    }
                    .pickerStyle(.segmented)
                    .labelsHidden()
                    .fixedSize()
                } else if let current {
                    TrailCaps(current.title)
                }
                if let current {
                    if !current.note.isEmpty {
                        Text(current.note).font(.trail(12.5)).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    }
                    SqlResultTable(output: current.table, options: $options)
                        .frame(minHeight: 180)
                        .padding(8)
                        .trailPanel()
                        .id(current.title)
                }
            } else if loading {
                ProgressView().frame(maxWidth: .infinity)
            }
        }
        .padding(20)
        .frame(minWidth: 860, minHeight: 640)
        .task { await refresh() }
    }

    func refresh() async {
        loading = true
        defer { loading = false }
        do {
            report = try await load()
            problem = ""
            readAt = Date()
        } catch {
            problem = error.localizedDescription
        }
    }
}

/// A toolbar button that opens an InsightSheet.
struct InsightButton: View {
    let label: String
    let systemImage: String
    let help: String
    let title: String
    let subtitle: String
    let load: @Sendable () async throws -> InsightReport
    var picked: ((String) -> Bool)?
    @State private var showing = false

    var body: some View {
        Button { showing = true } label: { Label(label, systemImage: systemImage) }
            .help(help)
            .accessibilityLabel(title)
            .sheet(isPresented: $showing) { InsightSheet(title: title, subtitle: subtitle, load: load, picked: picked) }
    }
}
