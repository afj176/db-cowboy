import AppKit
import SwiftUI

struct PostgresPlanView: View {
    let plan: PostgresPlan
    @State private var selected: PostgresPlan.Operator?

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(plan.roots.isEmpty ? "Plan outline unavailable · PostgreSQL JSON shown below"
                : "Planner estimates · cost includes child nodes · statement execution was skipped")
                .font(.caption).foregroundStyle(.secondary)
            if plan.roots.isEmpty {
                detail
            } else {
                HSplitView {
                    List {
                        OutlineGroup(plan.roots, children: \.children) { node in
                            Button {
                                selected = node
                            } label: {
                                VStack(alignment: .leading, spacing: 4) {
                                    Text(node.title)
                                    Text(summary(node)).font(.caption).foregroundStyle(.secondary)
                                }.frame(maxWidth: .infinity, alignment: .leading)
                            }.buttonStyle(.plain)
                                .listRowBackground(selected?.id == node.id ? Color.accentColor.opacity(0.14) : Color.clear)
                        }
                    }.frame(minWidth: 220).accessibilityLabel("Plan nodes")
                    detail.frame(minWidth: 230)
                }
            }
        }.frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
    }

    private var detail: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(selected?.title ?? "Whole plan").font(.headline)
                Spacer()
                if selected != nil { Button("Show whole plan") { selected = nil } }
                Button("Copy JSON") {
                    NSPasteboard.general.clearContents()
                    NSPasteboard.general.setString(selected?.details ?? plan.raw, forType: .string)
                }
            }
            ScrollView([.horizontal, .vertical]) {
                Text(selected?.details ?? plan.raw).font(.system(.caption, design: .monospaced))
                    .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .topLeading)
            }.accessibilityLabel("Query plan details")
        }.padding(6)
    }

    private func summary(_ node: PostgresPlan.Operator) -> String {
        var fields: [String] = []
        if let rows = node.rows { fields.append("\(rows) estimated rows") }
        if let cost = node.cost {
            fields.append(cost.formatted(.number.precision(.fractionLength(2))) + " cost")
            if plan.roots.count == 1, let root = plan.roots.first?.cost, root > 0 {
                fields.append((cost / root).formatted(.percent.precision(.fractionLength(0))) + " of root cost")
            }
        }
        return fields.joined(separator: " · ")
    }
}
