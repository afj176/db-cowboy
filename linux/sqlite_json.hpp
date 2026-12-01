#pragma once

#include "figures.hpp"

#include <map>
#include <string>
#include <vector>

// JSON columns in a SQLite file (README, SQLite JSON): columns whose text values are JSON, found with json_valid over a
// sample of rows, and one value at a time drawn as a tree from json_tree. Each node carries its path, ready to use with
// the ->> operator.
namespace SqliteJson {
// A column and what its sample held: text values, how many were valid JSON, and how many were objects or arrays.
struct Column {
    std::string table, name, declaredType;
    long long sampled = 0, valid = 0, structured = 0;
    std::string label() const { return table + "." + name; }
};

// One node of json_tree: its id and parent's id, key, JSON type, the value of a scalar, and its full path.
struct Node {
    long long id = 0, parent = -1;
    std::string key, type, atom, path;
};

struct Reading {
    bool available = true;
    std::string version;
    std::vector<Column> columns;
    std::optional<Column> chosen;
    // Which JSON value of the chosen column is shown, counting from 0, and whether there is another after it.
    long long position = 0;
    bool moreValues = false;
    std::vector<Node> nodes;
    bool truncated = false;
    long long valueBytes = 0;
};

// Rows read from the top of each table, of which at most `sample` text values are tested.
constexpr int scan = 1000, sample = 200, nodeLimit = 400;

// The sampling query for one column; the names are already quoted.
inline std::string sampleQuery(const std::string& table, const std::string& column) {
    return "SELECT count(*), coalesce(sum(json_valid(v)), 0), coalesce(sum(CASE WHEN json_valid(v) THEN json_type(v) IN ('object', 'array') ELSE 0 END), 0) "
        "FROM (SELECT v FROM (SELECT " + column + " AS v FROM main." + table + " LIMIT " + std::to_string(scan) +
        ") WHERE typeof(v) = 'text' LIMIT " + std::to_string(sample) + ")";
}

// A column holds JSON when nine in ten sampled text values are valid JSON and at least one is an object or array.
inline bool isJson(const Column& column) {
    return column.sampled > 0 && column.valid * 10 >= column.sampled * 9 && column.structured > 0;
}

// The expression that reads a node's value, such as "payload" ->> '$.items[0].sku'.
inline std::string extract(const std::string& column, const std::string& path) {
    std::string quoted = "\"";
    for (char ch : column) { if (ch == '"') quoted += '"'; quoted += ch; }
    quoted += "\" ->> '";
    for (char ch : path) { if (ch == '\'') quoted += '\''; quoted += ch; }
    return quoted + "'";
}

// The label of a node in the tree: $ for the root, [n] for an array element, the key for a member.
inline std::string nodeLabel(const Node& node, const std::map<long long, const Node*>& byId) {
    const auto parent = byId.find(node.parent);
    if (node.parent < 0 || parent == byId.end()) return "$";
    return parent->second->type == "array" ? "[" + node.key + "]" : node.key;
}

inline std::string clipped(const std::string& text, size_t characters) {
    if (g_utf8_strlen(text.c_str(), -1) <= static_cast<glong>(characters)) return text;
    const auto end = g_utf8_offset_to_pointer(text.c_str(), static_cast<glong>(characters));
    return std::string(text.c_str(), static_cast<size_t>(end - text.c_str())) + "…";
}

inline std::string summary(const Node& node, size_t children) {
    if (node.type == "object") return children == 1 ? "{1 member}" : "{" + std::to_string(children) + " members}";
    if (node.type == "array") return children == 1 ? "[1 element]" : "[" + std::to_string(children) + " elements]";
    if (node.type == "text") return "\"" + clipped(node.atom, 60) + "\"";
    if (node.type == "true" || node.type == "false" || node.type == "null") return node.type;
    return node.atom;
}

inline std::string role(const std::string& type) {
    if (type == "object") return Figures::series(0);
    if (type == "array") return Figures::series(1);
    if (type == "text") return Figures::series(2);
    if (type == "integer" || type == "real") return Figures::series(3);
    return "muted";
}

// The value as an indented tree in the order json_tree returns it (depth first): one row per node with an elbow line
// from its parent, a dot coloured by type, the key and a short value. Each row's key is the node's path.
inline Figure tree(const std::vector<Node>& nodes, double width) {
    constexpr double rowHeight = 22, indent = 20, left = 6;
    if (nodes.empty()) return {width, 30, {{"Text", 12, 8, 0, 0, "muted", "Choose a JSON column to draw one of its values."}}};
    Figure figure{width, 0, {}};
    std::map<long long, const Node*> byId;
    for (const auto& node : nodes) byId[node.id] = &node;
    std::map<long long, int> depth;
    std::map<long long, size_t> row, children;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const auto parentDepth = depth.find(node.parent);
        depth[node.id] = byId.contains(node.parent) && parentDepth != depth.end() ? parentDepth->second + 1 : 0;
        row[node.id] = i;
        ++children[node.parent];
    }
    double widest = 0;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const double x = left + depth[node.id] * indent, y = static_cast<double>(i) * rowHeight;
        if (const auto parentRow = row.find(node.parent); parentRow != row.end()) {
            const double px = left + depth[node.parent] * indent + 5, top = static_cast<double>(parentRow->second) * rowHeight + 16;
            figure.marks.push_back({"Line", px, top, 0, y + 11 - top, "line"});
            figure.marks.push_back({"Line", px, y + 11, x - px, 0, "line"});
        }
        const auto label = nodeLabel(node, byId);
        const auto count = children.find(node.id);
        const auto value = summary(node, count == children.end() ? 0 : count->second);
        const auto tip = node.path + " · " + node.type + " · click to copy the ->> expression";
        figure.marks.push_back({"Dot", x, y + 6, 10, 10, role(node.type), "", node.path, tip});
        const double labelWidth = std::min(220.0, 8 + static_cast<double>(g_utf8_strlen(label.c_str(), -1)) * 7.2);
        figure.marks.push_back({"Text", x + 16, y + 3, labelWidth, 0, "ink", label, node.path, tip, 12, true});
        figure.marks.push_back({"Text", x + 22 + labelWidth, y + 3, 360, 0, "muted", value, node.path, tip, 12});
        widest = std::max(widest, x + 22 + labelWidth + 360);
    }
    figure.width = std::max(width, widest);
    figure.height = static_cast<double>(nodes.size()) * rowHeight + 4;
    return figure;
}

inline InsightReport report(const Reading& reading) {
    std::vector<Column> json;
    for (const auto& c : reading.columns) if (isJson(c)) json.push_back(c);
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"JSON in this build", reading.available ? "Yes" : "No"},
        {"Columns sampled", reading.available ? std::to_string(reading.columns.size()) : ""},
        {"JSON columns", reading.available ? std::to_string(json.size()) : ""},
        {"Shown", reading.chosen ? reading.chosen->label() + " · value " + std::to_string(reading.position + 1) + (reading.moreValues ? "" : " (the last)") : ""},
        {"Value size", reading.chosen ? Figures::bytes(static_cast<double>(reading.valueBytes)) : ""},
        {"Nodes", reading.chosen ? std::to_string(reading.nodes.size()) + (reading.truncated ? " (the first " + std::to_string(nodeLimit) + ")" : "") : ""}});
    auto columns = Figures::table({"Table", "Column", "Declared type", "Text values sampled", "Valid JSON", "Objects or arrays", "JSON column"});
    std::vector<Column> listed;
    for (const auto& c : reading.columns) if (c.sampled > 0 && c.valid > 0) listed.push_back(c);
    std::ranges::stable_sort(listed, [](const Column& a, const Column& b) {
        if (isJson(a) != isJson(b)) return isJson(a);
        return g_ascii_strcasecmp(a.label().c_str(), b.label().c_str()) < 0;
    });
    for (const auto& c : listed)
        Figures::addRow(columns, {c.table, c.name, c.declaredType, std::to_string(c.sampled), std::to_string(c.valid), std::to_string(c.structured), isJson(c) ? "Yes" : "No"});
    auto nodes = Figures::table({"Path", "Key", "Type", "Value", "Expression"});
    if (reading.chosen)
        for (const auto& n : reading.nodes) Figures::addRow(nodes, {n.path, n.key, n.type, n.atom, extract(reading.chosen->name, n.path)});
    result.caption = !reading.available
        ? "This SQLite build has no JSON functions. They are built in from SQLite 3.38; earlier builds have them only when JSON1 was compiled in."
        : json.empty() ? "No column held JSON objects or arrays in the first " + std::to_string(scan) + " rows of each table."
        : !reading.chosen ? "Choose a JSON column to draw one of its values as a tree."
        : "Each node is a key or element of the value: objects are green, arrays blue, text orange, numbers pink. Click a node to copy its ->> expression.";
    if (reading.chosen) result.figure = tree(reading.nodes, 860);
    result.sections.push_back({"Nodes", !reading.chosen ? "Choose a JSON column to list the nodes of one value." :
        "Every node of the value from json_tree, with the expression that reads it (->> returns SQL text, numbers and NULL; -> returns JSON).", std::move(nodes)});
    result.sections.push_back({"JSON columns", !reading.available ? "This SQLite build has no JSON functions." :
        "Columns whose text values are valid JSON in a sample of up to " + std::to_string(sample) + " text values from the first " + std::to_string(scan) +
        " rows of each table. A column counts as JSON when nine in ten sampled values are valid and some are objects or arrays.", std::move(columns)});
    return result;
}
}  // namespace SqliteJson
