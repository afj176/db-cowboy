#pragma once

#include "search_hits.hpp"

#include <json-glib/json-glib.h>

// Atlas Search and Vector Search in MongoDB (README, MongoDB search): a collection's search and vector indexes from
// $listSearchIndexes, a $search text query ranked by searchScore, and $vectorSearch from a pasted vector. They need
// MongoDB Atlas, or MongoDB Community 8.2+ with mongot; without them the view says so.
namespace MongoSearch {
struct VectorPath { std::string path; int dimensions = 0; std::string similarity; };
struct Index { std::string name, type, status; bool queryable = false; std::string definition; std::vector<VectorPath> vectors; };
struct Reading { std::string collection; std::vector<Index> indexes; std::string note; };

inline const std::string unavailable =
    "Search and vector indexes need MongoDB Atlas, or MongoDB Community 8.2 or later with mongot running beside mongod. This server has neither.";

// Whether an error is the server saying it has no search (no mongot), rather than a failed query.
inline bool notEnabled(const std::string& message, uint32_t code) {
    auto lower = message;
    for (auto& ch : lower) ch = static_cast<char>(g_ascii_tolower(ch));
    return code == 31082 || code == 6047401 || lower.find("requires additional configuration") != std::string::npos ||
        message.find("SearchNotEnabled") != std::string::npos || lower.find("mongot") != std::string::npos;
}

inline std::string json(JsonNode* node) {
    if (!node) return "";
    std::unique_ptr<char, decltype(&g_free)> text(json_to_string(node, false), g_free);
    return text.get();
}

// A string as a JSON literal.
inline std::string quote(const std::string& value) {
    std::unique_ptr<JsonNode, decltype(&json_node_unref)> node(json_node_init_string(json_node_alloc(), value.c_str()), json_node_unref);
    return json(node.get());
}

inline std::string text(JsonObject* object, const char* name) {
    if (!object || !json_object_has_member(object, name)) return "";
    auto node = json_object_get_member(object, name);
    if (JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING) return json_node_get_string(node);
    return JSON_NODE_HOLDS_NULL(node) ? "" : json(node);
}

inline std::optional<double> number(JsonNode* node) {
    if (!node) return std::nullopt;
    if (JSON_NODE_HOLDS_VALUE(node)) {
        const auto type = json_node_get_value_type(node);
        if (type == G_TYPE_DOUBLE || type == G_TYPE_INT64) return json_node_get_double(node);
    }
    // Relaxed Extended JSON writes large or special numbers as {"$numberDouble": "…"} and the like.
    if (JSON_NODE_HOLDS_OBJECT(node)) {
        auto object = json_node_get_object(node);
        for (const char* key : {"$numberDouble", "$numberLong", "$numberInt", "$numberDecimal"})
            if (json_object_has_member(object, key)) return ServerFacts::number(text(object, key));
    }
    return std::nullopt;
}

// One index from a $listSearchIndexes document, with its vector fields when it's a vector index.
inline Index read(JsonObject* item) {
    JsonObject* definition = item && json_object_has_member(item, "latestDefinition") && JSON_NODE_HOLDS_OBJECT(json_object_get_member(item, "latestDefinition"))
        ? json_object_get_object_member(item, "latestDefinition") : nullptr;
    Index index;
    index.name = text(item, "name");
    index.type = text(item, "type").empty() ? "search" : text(item, "type");
    index.status = text(item, "status");
    index.queryable = json_object_has_member(item, "queryable") && JSON_NODE_HOLDS_VALUE(json_object_get_member(item, "queryable")) &&
        json_node_get_value_type(json_object_get_member(item, "queryable")) == G_TYPE_BOOLEAN && json_object_get_boolean_member(item, "queryable");
    if (definition && json_object_has_member(definition, "fields") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(definition, "fields"))) {
        auto fields = json_object_get_array_member(definition, "fields");
        for (guint i = 0; i < json_array_get_length(fields); ++i) {
            auto node = json_array_get_element(fields, i);
            if (!JSON_NODE_HOLDS_OBJECT(node)) continue;
            auto field = json_node_get_object(node);
            if (text(field, "type") != "vector") continue;
            const auto dimensions = json_object_has_member(field, "numDimensions") ? number(json_object_get_member(field, "numDimensions")) : std::nullopt;
            index.vectors.push_back({text(field, "path"), dimensions ? static_cast<int>(*dimensions) : 0, text(field, "similarity")});
        }
    }
    std::string shown = "{}";
    if (definition) {
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> node(json_node_init_object(json_node_alloc(), definition), json_node_unref);
        shown = json(node.get());
    }
    index.definition = SearchHits::clip(shown, 400);
    return index;
}

// The $search stage for words: every indexed text field, through the index's dynamic or static mapping.
inline std::string textStage(const std::string& index, const std::string& query) {
    return "{\"$search\": {\"index\": " + quote(index) + ", \"text\": {\"query\": " + quote(query) + ", \"path\": {\"wildcard\": \"*\"}}}}";
}

// The $vectorSearch stage: the nearest documents by the index's first vector path, ten candidates per result.
inline std::string vectorStage(const Index& index, const std::vector<double>& vector, int limit) {
    if (index.vectors.empty()) throw std::invalid_argument(index.name + " has no vector field; search it with words instead.");
    const auto& path = index.vectors.front();
    if (path.dimensions > 0 && static_cast<int>(vector.size()) != path.dimensions)
        throw std::invalid_argument(path.path + " holds vectors of " + std::to_string(path.dimensions) + " numbers; this one has " + std::to_string(vector.size()) + ".");
    return "{\"$vectorSearch\": {\"index\": " + quote(index.name) + ", \"path\": " + quote(path.path) + ", \"queryVector\": " + SearchHits::vectorText(vector) +
        ", \"numCandidates\": " + std::to_string(std::min(10'000, limit * 10)) + ", \"limit\": " + std::to_string(limit) + "}}";
}

// A hit's label: its _id as text.
inline std::string label(JsonObject* document) {
    if (!document || !json_object_has_member(document, "_id")) return "(no _id)";
    return text(document, "_id");
}

inline InsightReport report(const Reading& reading, const SearchHits::Search* search, const std::string& note) {
    const auto vectors = std::ranges::count(reading.indexes, std::string("vectorSearch"), &Index::type);
    const auto building = std::ranges::count_if(reading.indexes, [](const auto& i) { return !i.queryable; });
    auto facts = ServerFacts::kept({
        {"Collection", reading.collection},
        {"Search indexes", reading.note.empty() ? std::to_string(static_cast<long>(reading.indexes.size()) - vectors) : ""},
        {"Vector indexes", reading.note.empty() ? std::to_string(vectors) : ""},
        {"Not yet queryable", building > 0 ? std::to_string(building) : ""}});
    auto indexes = Figures::table({"Index", "Type", "Status", "Queryable", "Vectors", "Definition"});
    for (const auto& i : reading.indexes) {
        std::string paths;
        for (const auto& v : i.vectors) paths += (paths.empty() ? "" : ", ") + v.path + ": " + std::to_string(v.dimensions) + " dimensions, " + v.similarity;
        Figures::addRow(indexes, {i.name, i.type == "vectorSearch" ? "Vector Search" : "Atlas Search", i.status, i.queryable ? "Yes" : "No", paths, i.definition});
    }
    const std::string hint = !reading.note.empty() ? reading.note
        : reading.indexes.empty() ? reading.collection + " has no search or vector indexes."
        : "Choose an index. An Atlas Search index takes words; a Vector Search index takes a vector like [0.1, 0.2, 0.3].";
    std::vector<InsightSection> sections;
    sections.push_back({"Search indexes", !reading.note.empty() ? reading.note : reading.indexes.empty() ? reading.collection + " has no search or vector indexes."
        : "Search and vector indexes from $listSearchIndexes.", std::move(indexes)});
    return SearchHits::report(std::move(facts), search, !search ? hint : note, std::move(sections));
}
}  // namespace MongoSearch
