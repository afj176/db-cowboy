#pragma once

#include "figures.hpp"

#include <json-glib/json-glib.h>

#include <mutex>
#include <stdexcept>

// The graph explorer for an ArangoDB named graph (README, ArangoDB graph): start from a document, draw its neighbours
// to a chosen depth and direction, click a document to draw its neighbours too, or find the shortest path to another
// document. Every read is one AQL traversal sent through the workspace's read-only AQL path.
class ArangoGraph {
public:
    static constexpr size_t nodeLimit = 300;
    static constexpr std::array<const char*, 3> directions{"ANY", "OUTBOUND", "INBOUND"};
    struct Node { std::string id, label, collection, document; };
    struct Edge { std::string id, from, to, collection; };

    std::string graph, start, direction = "ANY", target, selected;
    int depth = 1;
    bool capped = false;
    std::vector<std::string> missing;
    std::map<std::string, Node> nodes;
    std::map<std::string, Edge> edges;
    // The explorer is filled on a worker thread and drawn on the main one.
    std::mutex lock;

    static std::string project(const std::string& name) {
        return "{ id: " + name + "._id, label: TO_STRING(" + name + ".name || " + name + ".title || " + name + ".label || " + name +
            "._key), doc: UNSET(" + name + ", \"_rev\") }";
    }

    static std::string parameters(std::initializer_list<std::pair<const char*, std::string>> text, std::optional<int> depthValue = {}) {
        std::unique_ptr<JsonBuilder, decltype(&g_object_unref)> builder(json_builder_new(), g_object_unref);
        json_builder_begin_object(builder.get());
        for (const auto& [name, value] : text) { json_builder_set_member_name(builder.get(), name); json_builder_add_string_value(builder.get(), value.c_str()); }
        if (depthValue) { json_builder_set_member_name(builder.get(), "depth"); json_builder_add_int_value(builder.get(), *depthValue); }
        json_builder_end_object(builder.get());
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(json_builder_get_root(builder.get()), json_node_unref);
        std::unique_ptr<char, decltype(&g_free)> textValue(json_to_string(root.get(), false), g_free);
        return textValue.get();
    }

    // The AQL for a traversal from a document, and its bind parameters as JSON.
    static std::pair<std::string, std::string> traversal(const std::string& graph, const std::string& from, int depth, const std::string& direction) {
        if (std::ranges::find(directions, direction) == directions.end()) throw std::invalid_argument("Choose ANY, OUTBOUND or INBOUND.");
        const auto query = "LET start = DOCUMENT(@start)\nRETURN {\n  start: start == null ? null : " + project("start") +
            ",\n  hops: (FOR v, e IN 1..@depth " + direction + " @start GRAPH @graph LIMIT " + std::to_string(nodeLimit) +
            "\n         RETURN { v: v == null ? null : " + project("v") + ", e: { id: e._id, from: e._from, to: e._to } })\n}";
        return {query, parameters({{"start", from}, {"graph", graph}}, std::clamp(depth, 1, 3))};
    }

    // The AQL for the shortest path between two documents, and its bind parameters as JSON.
    static std::pair<std::string, std::string> shortestPath(const std::string& graph, const std::string& from, const std::string& to) {
        const auto query = "LET start = DOCUMENT(@start)\nRETURN {\n  start: start == null ? null : " + project("start") +
            ",\n  hops: (FOR v, e IN ANY SHORTEST_PATH @start TO @target GRAPH @graph\n         RETURN { v: v == null ? null : " + project("v") +
            ", e: e == null ? null : { id: e._id, from: e._from, to: e._to } })\n}";
        return {query, parameters({{"start", from}, {"target", to}, {"graph", graph}})};
    }

    static std::string collectionOf(const std::string& id) { const auto slash = id.find('/'); return slash == std::string::npos ? "" : id.substr(0, slash); }

    void clear() { nodes.clear(); edges.clear(); missing.clear(); capped = false; selected.clear(); }

    static std::string member(JsonObject* object, const char* name) {
        auto node = json_object_get_member(object, name);
        return node && JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : "";
    }

    // Adds the documents and edges of one traversal result (a row's JSON); the start becomes selected.
    void merge(const std::string& rowJson, bool select = true) {
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), rowJson.c_str(), -1, nullptr)) throw std::runtime_error("ArangoDB returned an unreadable traversal.");
        auto root = json_parser_get_root(parser.get());
        if (!root || !JSON_NODE_HOLDS_OBJECT(root)) throw std::runtime_error("ArangoDB returned an unexpected traversal.");
        auto row = json_node_get_object(root);
        auto addNode = [&](JsonObject* vertex) {
            const auto id = member(vertex, "id");
            if (id.empty() || nodes.contains(id)) return;
            if (nodes.size() >= nodeLimit) { capped = true; return; }
            std::unique_ptr<char, decltype(&g_free)> document(json_to_string(json_object_get_member(vertex, "doc"), false), g_free);
            const auto label = member(vertex, "label");
            nodes[id] = {id, label.empty() ? id : label, collectionOf(id), document.get()};
        };
        auto start = json_object_get_member(row, "start");
        if (start && JSON_NODE_HOLDS_OBJECT(start)) {
            addNode(json_node_get_object(start));
            if (select) selected = member(json_node_get_object(start), "id");
        }
        auto hops = json_object_get_member(row, "hops");
        if (!hops || !JSON_NODE_HOLDS_ARRAY(hops)) return;
        auto items = json_node_get_array(hops);
        for (guint i = 0; i < json_array_get_length(items); ++i) {
            auto hop = json_array_get_object_element(items, i);
            auto v = json_object_get_member(hop, "v");
            const bool present = v && JSON_NODE_HOLDS_OBJECT(v);
            if (present) addNode(json_node_get_object(v));
            auto e = json_object_get_member(hop, "e");
            if (!e || !JSON_NODE_HOLDS_OBJECT(e)) continue;
            auto edge = json_node_get_object(e);
            Edge value{member(edge, "id"), member(edge, "from"), member(edge, "to"), collectionOf(member(edge, "id"))};
            if (!present) {
                // A dangling edge: its far end is gone.
                const auto gone = nodes.contains(value.from) ? value.to : value.from;
                if (std::ranges::find(missing, gone) == missing.end()) missing.push_back(gone);
                continue;
            }
            edges.emplace(value.id, value);
        }
    }

    void select(const std::string& id) { if (nodes.contains(id)) selected = id; }

    InsightReport report() const {
        std::vector<std::string> collections;
        for (const auto& [_, node] : nodes) if (std::ranges::find(collections, node.collection) == collections.end()) collections.push_back(node.collection);
        std::ranges::sort(collections);
        auto linked = [&](const std::string& id) {
            return std::ranges::count_if(edges, [&](const auto& pair) { return pair.second.from == id || pair.second.to == id; });
        };
        std::vector<Figures::GraphNode> figureNodes;
        for (const auto& [id, node] : nodes)
            if (linked(id) > 0 || id == start || id == selected)
                figureNodes.push_back({id, node.label, static_cast<int>(std::ranges::find(collections, node.collection) - collections.begin()), id == start});
        if (figureNodes.empty())
            for (const auto& [id, node] : nodes)
                figureNodes.push_back({id, node.label, static_cast<int>(std::ranges::find(collections, node.collection) - collections.begin()), id == start});
        std::vector<Figures::GraphEdge> figureEdges;
        for (const auto& [id, edge] : edges) figureEdges.push_back({edge.from, edge.to, id + ": " + edge.from + " → " + edge.to});
        std::string counts;
        for (const auto& collection : collections)
            counts += (counts.empty() ? "" : ", ") + collection + " " +
                std::to_string(std::ranges::count_if(nodes, [&](const auto& pair) { return pair.second.collection == collection; }));
        std::string gone;
        for (const auto& id : missing) gone += (gone.empty() ? "" : ", ") + id;
        auto lower = direction;
        for (auto& ch : lower) ch = static_cast<char>(g_ascii_tolower(ch));
        InsightReport result;
        result.facts = ServerFacts::kept({
            {"Graph", graph}, {"Started from", start},
            {"Reach", target.empty() ? std::to_string(depth) + (depth == 1 ? " step · " : " steps · ") + lower : "Shortest path to " + target},
            {"Documents", std::to_string(nodes.size()) + (capped ? " (stopped at " + std::to_string(nodeLimit) + ")" : "")},
            {"Edges", std::to_string(edges.size())}, {"Collections", counts}, {"Selected", selected}, {"Missing documents", gone}});
        if (!figureNodes.empty()) result.figure = Figures::graph(figureNodes, figureEdges, 860, 440, selected);
        result.caption = nodes.empty() ? start + " wasn't found. Enter a document id such as collection/key."
            : std::string("The copper dot is where you started; other colours are collections. Click a document to select it and draw its neighbours.") +
                (missing.empty() ? "" : " " + std::to_string(missing.size()) + (missing.size() == 1 ? " edge points" : " edges point") + " to a document that no longer exists.");
        auto chosen = Figures::table({"Field", "Value"});
        if (const auto found = nodes.find(selected); found != nodes.end()) {
            std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
            if (json_parser_load_from_data(parser.get(), found->second.document.c_str(), -1, nullptr) && JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser.get()))) {
                auto document = json_node_get_object(json_parser_get_root(parser.get()));
                std::unique_ptr<GList, decltype(&g_list_free)> names(json_object_get_members(document), g_list_free);
                int shown = 0;
                for (auto item = names.get(); item && shown < 200; item = item->next, ++shown) {
                    auto value = json_object_get_member(document, static_cast<const char*>(item->data));
                    std::string text;
                    if (JSON_NODE_HOLDS_VALUE(value) && json_node_get_value_type(value) == G_TYPE_STRING) text = json_node_get_string(value);
                    else { std::unique_ptr<char, decltype(&g_free)> raw(json_to_string(value, false), g_free); text = raw.get(); }
                    if (g_utf8_strlen(text.c_str(), -1) > 400) text = text.substr(0, g_utf8_offset_to_pointer(text.c_str(), 400) - text.c_str()) + "…";
                    Figures::addRow(chosen, {static_cast<const char*>(item->data), text});
                }
            }
        }
        auto documents = Figures::table({"Document", "Label", "Collection", "Edges"});
        for (const auto& [id, node] : nodes) Figures::addRow(documents, {id, node.label, node.collection, std::to_string(linked(id))});
        auto edgeTable = Figures::table({"Edge", "From", "To"});
        for (const auto& [id, edge] : edges) Figures::addRow(edgeTable, {id, edge.from, edge.to});
        result.sections.push_back({"Selected document", nodes.contains(selected) ? selected : "Click a document to see its fields.", std::move(chosen)});
        result.sections.push_back({"Documents", "Every document drawn so far.", std::move(documents)});
        result.sections.push_back({"Edges", "", std::move(edgeTable)});
        return result;
    }
};
