import SwiftUI

struct RelationshipDiagram: View {
    let focus: Relation
    let uri: String
    let password: String
    let openTable: (Relation) -> Void

    @Environment(\.dismiss) private var dismiss
    @State private var wholeSchema = false
    @State private var graph: RelationshipGraph?
    @State private var error: String?
    @State private var zoom = 1.0

    private let pitchX: CGFloat = 252
    private let pitchY: CGFloat = 104
    private let cardWidth: CGFloat = 172

    private var tables: [Relation] {
        var tables = [focus]
        for link in graph?.links ?? [] {
            for table in [link.source, link.target] where !tables.contains(where: {
                $0.schema == table.schema && $0.name == table.name
            }) { tables.append(table) }
        }
        return tables
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Relationships").font(.title2.bold())
                Text(focus.qualified).foregroundStyle(.secondary)
                Spacer()
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction)
            }
            HStack {
                Picker("Scope", selection: $wholeSchema) {
                    Text("Selected table").tag(false)
                    Text("Schema").tag(true)
                }.pickerStyle(.segmented).frame(maxWidth: 320)
                Spacer()
                Slider(value: $zoom, in: 0.65...1.4, step: 0.05) {
                    Text("Zoom")
                }.frame(maxWidth: 200)
            }
            if let graph {
                diagram
                Text(graph.truncated ? "Showing the first 40 foreign keys." :
                     graph.links.isEmpty ? "No visible declared foreign keys in this scope." :
                     "Arrows point to referenced tables. Select a table to browse its rows.")
                     .font(.caption).foregroundStyle(.secondary)
                if !graph.links.isEmpty {
                    List(graph.links.indices, id: \.self) { index in
                        let link = graph.links[index]
                        VStack(alignment: .leading, spacing: 2) {
                            Text(link.name).fontWeight(.medium)
                            Text("\(link.source.qualified) (\(link.sourceColumns)) → \(link.target.qualified) (\(link.targetColumns))")
                                .foregroundStyle(.secondary).textSelection(.enabled)
                        }
                    }.frame(height: 128)
                }
            } else if let error {
                Text(error).foregroundStyle(.secondary).textSelection(.enabled)
                Spacer()
            } else {
                ProgressView("Reading foreign keys…").frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
        .padding(20).frame(minWidth: 780, minHeight: 520)
        .task(id: wholeSchema) {
            let scope = wholeSchema
            graph = nil
            error = nil
            do {
                let loaded = try await Task.detached {
                    try Database.relationshipGraph(focus, wholeSchema: scope, uri: uri, password: password)
                }.value
                if !Task.isCancelled { graph = loaded }
            } catch {
                if !Task.isCancelled { self.error = error.localizedDescription }
            }
        }
    }

    private var diagram: some View {
        let nodes = tables
        let links = graph?.links ?? []
        let width = pitchX * CGFloat(min(3, nodes.count))
        let height = pitchY * CGFloat((nodes.count + 2) / 3)
        return ScrollView([.horizontal, .vertical]) {
            ZStack(alignment: .topLeading) {
                Canvas { context, _ in
                    for link in links {
                        guard let source = nodes.firstIndex(where: {
                            $0.schema == link.source.schema && $0.name == link.source.name
                        }), let target = nodes.firstIndex(where: {
                            $0.schema == link.target.schema && $0.name == link.target.name
                        }) else { continue }
                        context.stroke(arrow(source: source, target: target),
                                       with: .color(.secondary), lineWidth: 1.5)
                    }
                }.accessibilityHidden(true)
                ForEach(nodes.indices, id: \.self) { index in
                    let table = nodes[index]
                    Button { openTable(table) } label: {
                        VStack(alignment: .leading, spacing: 4) {
                            Text(table.schema).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                            Label(table.name, systemImage: "tablecells").lineLimit(1)
                        }
                        .frame(width: cardWidth - 18, height: 43, alignment: .leading)
                        .padding(.horizontal, 8).padding(.vertical, 4)
                        .background(.background, in: RoundedRectangle(cornerRadius: 8))
                        .overlay(RoundedRectangle(cornerRadius: 8)
                            .strokeBorder(index == 0 ? Color.accentColor : Color.secondary.opacity(0.45)))
                    }
                    .buttonStyle(.plain)
                    .help("Browse rows in \(table.qualified)")
                    .accessibilityLabel("Browse rows in \(table.qualified)")
                    .position(center(index))
                }
            }
            .frame(width: width, height: height)
            .scaleEffect(zoom, anchor: .topLeading)
            .frame(width: width * zoom, height: height * zoom, alignment: .topLeading)
        }
        .background(Color.secondary.opacity(0.06), in: RoundedRectangle(cornerRadius: 8))
        .frame(minHeight: 220, maxHeight: .infinity)
        .accessibilityLabel("Foreign key map")
    }

    private func center(_ index: Int) -> CGPoint {
        CGPoint(x: pitchX * (CGFloat(index % 3) + 0.5), y: pitchY * (CGFloat(index / 3) + 0.5))
    }

    private func arrow(source: Int, target: Int) -> Path {
        let from = center(source), to = center(target)
        if from.y == to.y && abs(from.x - to.x) > pitchX {
            let start = CGPoint(x: from.x, y: from.y - 26)
            let end = CGPoint(x: to.x, y: to.y - 26)
            return Path { path in
                path.move(to: start)
                path.addLine(to: CGPoint(x: start.x, y: start.y - 15))
                path.addLine(to: CGPoint(x: end.x, y: end.y - 15))
                path.addLine(to: end)
                path.move(to: CGPoint(x: end.x - 4, y: end.y - 7))
                path.addLine(to: end)
                path.addLine(to: CGPoint(x: end.x + 4, y: end.y - 7))
            }
        }
        let startX = from.x + (from.x > to.x ? -1 : 1) * cardWidth / 2
        let endX = to.x + (from.x < to.x ? -1 : 1) * cardWidth / 2
        let sameColumn = from.x == to.x
        let start = CGPoint(x: startX, y: from.y - (source == target ? 11 : 0))
        let end = CGPoint(x: endX, y: to.y + (source == target ? 11 : 0))
        let controlX = sameColumn ? startX + 29 : (startX + endX) / 2
        let headX = endX + (controlX < endX ? -7 : 7)
        return Path { path in
            path.move(to: start)
            path.addCurve(to: end, control1: CGPoint(x: controlX, y: start.y),
                          control2: CGPoint(x: controlX, y: end.y))
            path.move(to: CGPoint(x: headX, y: end.y - 4))
            path.addLine(to: end)
            path.addLine(to: CGPoint(x: headX, y: end.y + 4))
        }
    }
}
