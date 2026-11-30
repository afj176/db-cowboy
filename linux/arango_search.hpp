#pragma once

#include "arango_services.hpp"
#include "search_hits.hpp"

#include <json-glib/json-glib.h>

// Search in ArangoDB (README, ArangoDB search): ArangoSearch and search-alias views with the fields and analyzers they
// index, the database's analyzers with a box to see how one splits text (TOKENS), and vector indexes searched with
// APPROX_NEAR_COSINE, APPROX_NEAR_L2 or APPROX_NEAR_INNER_PRODUCT. Every query is AQL that only reads, checked by the
// same server-side parse as the AQL editor.
namespace ArangoSearch {
struct Field { std::string collection, path, analyzer; };
struct View { std::string name, type; std::vector<Field> fields; std::vector<std::string> collections; };
struct Analyzer { std::string name, type, properties, features; };
struct VectorIndex { std::string collection, name, field, metric; int dimensions = 0; };

struct Reading {
    std::vector<View> views;
    std::vector<Analyzer> analyzers;
    std::vector<VectorIndex> vectors;
    std::string vectorNote;
};

inline std::string targetName(const View& view) { return "View · " + view.name; }
inline std::string targetName(const VectorIndex& index) { return "Vectors · " + index.collection + "." + index.field; }
inline std::string targetName(const Analyzer& analyzer) { return "Analyzer · " + analyzer.name; }

inline const std::string vectorFlag = "Vector indexes need ArangoDB 3.12.4 or later started with --vector-index; this database has none.";

using ArangoServices::text;

inline JsonObject* member(JsonObject* holder, const char* name) {
    return holder && json_object_has_member(holder, name) && JSON_NODE_HOLDS_OBJECT(json_object_get_member(holder, name))
        ? json_object_get_object_member(holder, name) : nullptr;
}

inline JsonArray* list(JsonObject* holder, const char* name) {
    return holder && json_object_has_member(holder, name) && JSON_NODE_HOLDS_ARRAY(json_object_get_member(holder, name))
        ? json_object_get_array_member(holder, name) : nullptr;
}

inline std::string element(JsonArray* values, guint i) {
    auto node = json_array_get_element(values, i);
    return JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : "";
}

// The first analyzer a holder names, preferring one that isn't identity, else the inherited one.
inline std::string firstAnalyzer(JsonObject* holder, const std::string& fallback) {
    auto values = list(holder, "analyzers");
    if (!values || json_array_get_length(values) == 0) return fallback;
    for (guint i = 0; i < json_array_get_length(values); ++i)
        if (const auto name = element(values, i); name != "identity") return name;
    return element(values, 0).empty() ? fallback : element(values, 0);
}

// The fields an ArangoSearch view's links index, each with the analyzer it uses: the field's own analyzers, else the
// link's, else identity. Nested fields are written as dotted paths.
inline std::vector<Field> linkFields(const std::string& collection, JsonObject* link) {
    std::vector<Field> fields;
    std::function<void(JsonObject*, const std::string&, const std::string&)> walk = [&](JsonObject* holder, const std::string& prefix, const std::string& inherited) {
        const auto analyzer = firstAnalyzer(holder, inherited);
        auto children = member(holder, "fields");
        if (!children) return;
        std::unique_ptr<GList, decltype(&g_list_free)> names(json_object_get_members(children), g_list_free);
        for (auto item = names.get(); item; item = item->next) {
            const std::string name = static_cast<const char*>(item->data);
            const auto path = prefix.empty() ? name : prefix + "." + name;
            auto child = member(children, name.c_str());
            const auto own = firstAnalyzer(child, analyzer);
            auto nested = member(child, "fields");
            if (nested && json_object_get_size(nested) > 0) walk(child, path, own);
            else fields.push_back({collection, path, own});
        }
    };
    walk(link, "", "identity");
    return fields;
}

// The fields of an inverted index (behind a search-alias view), each with its analyzer.
inline std::vector<Field> invertedFields(const std::string& collection, JsonObject* index) {
    const auto fallback = text(index, "analyzer").empty() ? std::string("identity") : text(index, "analyzer");
    std::vector<Field> fields;
    auto values = list(index, "fields");
    for (guint i = 0; values && i < json_array_get_length(values); ++i) {
        auto node = json_array_get_element(values, i);
        if (JSON_NODE_HOLDS_VALUE(node)) fields.push_back({collection, json_node_get_string(node) ? json_node_get_string(node) : "", fallback});
        else if (JSON_NODE_HOLDS_OBJECT(node)) {
            auto field = json_node_get_object(node);
            fields.push_back({collection, text(field, "name"), text(field, "analyzer").empty() ? fallback : text(field, "analyzer")});
        }
    }
    return fields;
}

inline Analyzer readAnalyzer(JsonObject* item) {
    std::string features;
    if (auto values = list(item, "features"))
        for (guint i = 0; i < json_array_get_length(values); ++i) features += (features.empty() ? "" : ", ") + element(values, i);
    return {text(item, "name"), text(item, "type"), text(item, "properties"), features};
}

inline std::optional<VectorIndex> readVector(const std::string& collection, JsonObject* index) {
    if (text(index, "type") != "vector") return std::nullopt;
    auto fields = list(index, "fields");
    const auto field = fields && json_array_get_length(fields) > 0 ? element(fields, 0) : "";
    auto parameters = member(index, "params");
    int dimensions = 0;
    if (parameters && json_object_has_member(parameters, "dimension")) dimensions = static_cast<int>(json_object_get_int_member(parameters, "dimension"));
    return VectorIndex{collection, text(index, "name"), field, text(parameters, "metric"), dimensions};
}

// An attribute path as AQL: each part in backticks, refused when a part holds a backtick.
inline std::string access(const std::string& variable, const std::string& path) {
    std::string result = variable;
    size_t start = 0;
    while (true) {
        const auto end = path.find('.', start);
        const auto part = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part.find('`') != std::string::npos || part.find('\0') != std::string::npos)
            throw std::invalid_argument("DB Cowboy can't search the field " + path + ".");
        result += ".`" + part + "`";
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return result;
}

// Bind parameters as JSON.
struct Binds {
    std::unique_ptr<JsonBuilder, decltype(&g_object_unref)> builder{json_builder_new(), g_object_unref};
    Binds() { json_builder_begin_object(builder.get()); }
    Binds& text(const char* name, const std::string& value) { json_builder_set_member_name(builder.get(), name); json_builder_add_string_value(builder.get(), value.c_str()); return *this; }
    Binds& integer(const char* name, int value) { json_builder_set_member_name(builder.get(), name); json_builder_add_int_value(builder.get(), value); return *this; }
    Binds& numbers(const char* name, const std::vector<double>& values) {
        json_builder_set_member_name(builder.get(), name);
        json_builder_begin_array(builder.get());
        for (const auto value : values) json_builder_add_double_value(builder.get(), value);
        json_builder_end_array(builder.get());
        return *this;
    }
    std::string done() {
        json_builder_end_object(builder.get());
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(json_builder_get_root(builder.get()), json_node_unref);
        std::unique_ptr<char, decltype(&g_free)> serialized(json_to_string(root.get(), false), g_free);
        return serialized.get();
    }
};

// A view search: every indexed field matched against the words through its analyzer, best BM25 score first. An
// ArangoSearch view names the analyzer with ANALYZER(); a search-alias view takes it from its inverted indexes.
inline std::pair<std::string, std::string> textQuery(const View& view, const std::string& words, int limit) {
    std::vector<Field> fields;
    for (const auto& f : view.fields)
        if (fields.size() < 20 && std::ranges::none_of(fields, [&](const auto& g) { return g.path == f.path && g.analyzer == f.analyzer; })) fields.push_back(f);
    if (fields.empty()) throw std::invalid_argument(view.name + " indexes no fields DB Cowboy can name; search it from the AQL editor.");
    std::vector<std::string> analyzers;
    for (const auto& f : fields) if (std::ranges::find(analyzers, f.analyzer) == analyzers.end()) analyzers.push_back(f.analyzer);
    std::string conditions;
    for (const auto& f : fields) {
        const auto a = "@a" + std::to_string(std::ranges::find(analyzers, f.analyzer) - analyzers.begin());
        conditions += (conditions.empty() ? "" : " OR ") + (view.type == "arangosearch"
            ? "ANALYZER(" + access("d", f.path) + " IN TOKENS(@words, " + a + "), " + a + ")"
            : access("d", f.path) + " IN TOKENS(@words, " + a + ")");
    }
    const auto query = "FOR d IN @@view SEARCH " + conditions + " LET __score = BM25(d) SORT __score DESC LIMIT @limit RETURN MERGE(d, { __score })";
    Binds binds;
    binds.text("@view", view.name).text("words", words).integer("limit", limit);
    for (size_t i = 0; i < analyzers.size(); ++i) binds.text(("a" + std::to_string(i)).c_str(), analyzers[i]);
    return {query, binds.done()};
}

struct MetricInfo { std::string function; bool lowerIsCloser; std::string measure; };

// The AQL function and order for a vector index's metric; cosine and inner product rank highest first.
inline MetricInfo metric(const std::string& name) {
    if (name == "l2") return {"APPROX_NEAR_L2", true, "L2 distance"};
    if (name == "innerProduct") return {"APPROX_NEAR_INNER_PRODUCT", false, "inner product"};
    return {"APPROX_NEAR_COSINE", false, "cosine similarity"};
}

// The nearest documents by a vector index, the vector field left out of what comes back.
inline std::pair<std::string, std::string> vectorQuery(const VectorIndex& index, const std::vector<double>& vector, int limit) {
    if (index.dimensions > 0 && static_cast<int>(vector.size()) != index.dimensions)
        throw std::invalid_argument(index.field + " holds vectors of " + std::to_string(index.dimensions) + " numbers; this one has " + std::to_string(vector.size()) + ".");
    const auto chosen = metric(index.metric);
    const auto query = "FOR d IN @@collection LET __score = " + chosen.function + "(" + access("d", index.field) + ", @vector) SORT __score " +
        (chosen.lowerIsCloser ? "ASC" : "DESC") + " LIMIT @limit RETURN MERGE(UNSET(d, @hidden), { __score })";
    Binds binds;
    binds.text("@collection", index.collection).numbers("vector", vector).integer("limit", limit).text("hidden", index.field.substr(0, index.field.find('.')));
    return {query, binds.done()};
}

// A hit from a returned document: its _id, its __score, and its other top-level attributes.
inline SearchHits::Hit hit(JsonObject* document) {
    SearchHits::Hit hit;
    hit.label = hit.key = text(document, "_id");
    if (document && json_object_has_member(document, "__score")) {
        auto node = json_object_get_member(document, "__score");
        if (JSON_NODE_HOLDS_VALUE(node)) hit.score = json_node_get_double(node);
    }
    std::unique_ptr<GList, decltype(&g_list_free)> names(document ? json_object_get_members(document) : nullptr, g_list_free);
    for (auto item = names.get(); item && hit.fields.size() < 6; item = item->next) {
        const std::string name = static_cast<const char*>(item->data);
        if (name == "_id" || name == "_key" || name == "_rev" || name == "__score") continue;
        hit.fields.emplace_back(name, SearchHits::clip(text(document, name.c_str()), 160));
    }
    return hit;
}

inline InsightReport report(const Reading& reading, const SearchHits::Search* search, const std::string& note,
    const Analyzer* tried = nullptr, const std::vector<std::string>* tokens = nullptr) {
    const auto custom = std::ranges::count_if(reading.analyzers, [](const auto& a) { return a.name.find("::") != std::string::npos; });
    auto facts = ServerFacts::kept({
        {"Views", std::to_string(reading.views.size())},
        {"Analyzers", std::to_string(reading.analyzers.size()) + (custom > 0 ? " (" + std::to_string(custom) + " defined in this database)" : "")},
        {"Vector indexes", !reading.vectorNote.empty() && reading.vectors.empty() ? "" : std::to_string(reading.vectors.size())}});
    auto views = Figures::table({"View", "Type", "Collections", "Fields and analyzers"});
    for (const auto& v : reading.views) {
        std::string collections, fields;
        for (const auto& c : v.collections) collections += (collections.empty() ? "" : ", ") + c;
        for (const auto& f : v.fields) fields += (fields.empty() ? "" : ", ") + f.collection + "." + f.path + " (" + f.analyzer + ")";
        Figures::addRow(views, {v.name, v.type == "arangosearch" ? "ArangoSearch" : "search-alias", collections, fields});
    }
    auto ordered = reading.analyzers;
    std::ranges::stable_sort(ordered, [](const auto& a, const auto& b) {
        const bool ownA = a.name.find("::") != std::string::npos, ownB = b.name.find("::") != std::string::npos;
        return ownA != ownB ? ownA : a.name < b.name;
    });
    auto analyzers = Figures::table({"Analyzer", "Type", "Features", "Properties"});
    for (const auto& a : ordered) Figures::addRow(analyzers, {a.name, a.type, a.features, SearchHits::clip(a.properties, 200)});
    auto vectors = Figures::table({"Collection", "Index", "Field", "Metric", "Dimensions"});
    for (const auto& v : reading.vectors) Figures::addRow(vectors, {v.collection, v.name, v.field, v.metric, std::to_string(v.dimensions)});
    std::vector<InsightSection> sections;
    if (tried && tokens) {
        auto table = Figures::table({"#", "Token"});
        for (size_t i = 0; i < tokens->size(); ++i) Figures::addRow(table, {std::to_string(i + 1), (*tokens)[i]});
        sections.push_back({"Tokens", "How " + tried->name + " (" + tried->type + ") splits the text, from TOKENS(). A search matches documents whose indexed tokens include these.", std::move(table)});
    }
    sections.push_back({"Views", reading.views.empty() ? "This database has no ArangoSearch or search-alias views." : "Views with the collections and fields they index.", std::move(views)});
    sections.push_back({"Vector indexes", reading.vectors.empty() ? (!reading.vectorNote.empty() ? reading.vectorNote : "This database has no vector indexes.")
        : "Vector indexes with their metric and dimension.", std::move(vectors)});
    sections.push_back({"Analyzers", "Analyzers available here; those named database::name are this database's own.", std::move(analyzers)});
    const std::string hint = tokens ? std::to_string(tokens->size()) + " tokens from " + tried->name + "."
        : reading.views.empty() && reading.vectors.empty() ? "This database has no search views or vector indexes. Choose an analyzer to see how it splits text."
        : "Choose a view and enter words, a vector index and a vector like [0.1, 0.2, 0.3], or an analyzer and some text to see its tokens.";
    return SearchHits::report(std::move(facts), search, !search ? hint : note, std::move(sections));
}
}  // namespace ArangoSearch
