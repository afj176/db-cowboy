#pragma once

#include "arango_services.hpp"

#include <json-glib/json-glib.h>

#include <map>
#include <optional>
#include <set>

// ArangoDB collections in detail (README, ArangoDB collections): every index of every collection with its fields,
// uniqueness, sparseness, selectivity estimate, memory and the options its type takes (TTL expiry, GeoJSON, prefix
// fields, vector parameters and so on), each collection's figures from /_api/collection/{name}/figures, and the JSON
// Schema rule a collection checks documents against, written out readably. Everything here only reads.
namespace ArangoCollections {
struct Index {
    std::string collection, name, type;
    std::vector<std::string> fields;
    bool unique = false, sparse = false;
    std::optional<double> selectivity;
    std::optional<long long> memory;
    std::string options;
};
struct Schema { std::string level, message, rule; std::vector<std::string> summary; };
struct Detail {
    std::string name;
    bool edge = false;
    long long documents = 0, documentsSize = 0, indexes = 0, indexMemory = 0;
    std::vector<std::pair<std::string, std::string>> figures;
    std::optional<Schema> schema;
};
struct Reading { std::vector<Detail> collections; std::vector<Index> indexes; std::vector<std::string> notes; };

using ArangoServices::text;

inline JsonNode* member(JsonObject* holder, const char* name) {
    return holder && json_object_has_member(holder, name) ? json_object_get_member(holder, name) : nullptr;
}
inline JsonObject* objectMember(JsonObject* holder, const char* name) {
    auto node = member(holder, name);
    return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : nullptr;
}
inline std::optional<double> number(JsonNode* node) {
    if (!node || !JSON_NODE_HOLDS_VALUE(node)) return std::nullopt;
    const auto type = json_node_get_value_type(node);
    if (type == G_TYPE_DOUBLE) return json_node_get_double(node);
    if (type == G_TYPE_INT64) return static_cast<double>(json_node_get_int(node));
    return std::nullopt;
}
inline long long whole(JsonObject* holder, const char* name) { return static_cast<long long>(number(member(holder, name)).value_or(0)); }
inline std::optional<bool> boolean(JsonNode* node) {
    if (!node || !JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_BOOLEAN) return std::nullopt;
    return json_node_get_boolean(node) != FALSE;
}
inline std::string raw(JsonNode* node) {
    std::unique_ptr<char, decltype(&g_free)> value(json_to_string(node, false), g_free);
    return value.get();
}
inline std::string join(const std::vector<std::string>& items, const char* separator = ", ") {
    std::string result;
    for (const auto& item : items) result += (result.empty() ? "" : separator) + item;
    return result;
}
inline std::string grouped(long long value) {
    auto digits = std::to_string(value < 0 ? -value : value);
    for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3) digits.insert(static_cast<size_t>(i), ",");
    return (value < 0 ? "-" : "") + digits;
}
// "3600" or "0.5": a number without trailing zeros.
inline std::string plain(double value) {
    auto result = Figures::format("%.3f", value);
    while (result.find('.') != std::string::npos && (result.back() == '0' || result.back() == '.')) {
        const bool dot = result.back() == '.';
        result.pop_back();
        if (dot) break;
    }
    return result;
}

// The names in a list of fields: strings, objects with a name (or field), or objects holding fields of their own.
inline std::vector<std::string> names(JsonNode* list) {
    std::vector<std::string> result;
    if (!list || !JSON_NODE_HOLDS_ARRAY(list)) return result;
    auto items = json_node_get_array(list);
    for (guint i = 0; i < json_array_get_length(items); ++i) {
        auto item = json_array_get_element(items, i);
        std::string name;
        if (JSON_NODE_HOLDS_VALUE(item) && json_node_get_value_type(item) == G_TYPE_STRING) name = json_node_get_string(item);
        else if (JSON_NODE_HOLDS_OBJECT(item)) {
            auto value = json_node_get_object(item);
            if (json_object_has_member(value, "fields")) name = join(names(json_object_get_member(value, "fields")), " ");
            else name = text(value, "name").empty() ? text(value, "field") : text(value, "name");
        }
        if (!name.empty()) result.push_back(name);
    }
    return result;
}

// The options an index type takes, in words: TTL expiry, GeoJSON, minimum word length, value types and prefix fields
// of multi-dimensional indexes, stored values, caching, estimates, an inverted index's analyzer and sort, and a vector
// index's metric, dimensions and lists.
inline std::string options(JsonObject* index) {
    std::vector<std::string> parts;
    const auto type = text(index, "type");
    if (const auto expire = number(member(index, "expireAfter"))) parts.push_back("expires after " + plain(*expire) + " s");
    if (const auto geo = boolean(member(index, "geoJson"))) parts.push_back(*geo ? "GeoJSON" : "coordinate pairs");
    if (boolean(member(index, "legacyPolygons")).value_or(false)) parts.push_back("legacy polygons");
    if (const auto shortest = number(member(index, "minLength"))) parts.push_back("min length " + Figures::format("%.0f", *shortest));
    if (const auto types = text(index, "fieldValueTypes"); !types.empty()) parts.push_back(types + " values");
    if (const auto prefix = names(member(index, "prefixFields")); !prefix.empty()) parts.push_back("prefix fields " + join(prefix));
    if (const auto stored = names(member(index, "storedValues")); !stored.empty()) parts.push_back("stores " + join(stored));
    if (boolean(member(index, "cacheEnabled")).value_or(false)) parts.push_back("cached");
    if (type == "persistent" && !boolean(member(index, "estimates")).value_or(true)) parts.push_back("no estimates");
    if (type == "persistent" && !boolean(member(index, "deduplicate")).value_or(true)) parts.push_back("no array deduplication");
    if (const auto analyzer = text(index, "analyzer"); !analyzer.empty()) parts.push_back("analyzer " + analyzer);
    if (boolean(member(index, "includeAllFields")).value_or(false)) parts.push_back("all fields");
    if (const auto sort = names(member(objectMember(index, "primarySort"), "fields")); !sort.empty()) parts.push_back("sorted by " + join(sort));
    if (auto parameters = objectMember(index, "params")) {
        if (const auto metric = text(parameters, "metric"); !metric.empty()) parts.push_back("metric " + metric);
        if (const auto dimension = text(parameters, "dimension"); !dimension.empty()) parts.push_back(dimension + " dimensions");
        if (const auto lists = text(parameters, "nLists"); !lists.empty()) parts.push_back(lists + " lists");
        if (const auto factory = text(parameters, "factory"); !factory.empty()) parts.push_back("factory " + factory);
    }
    if (const auto training = text(index, "trainingState"); !training.empty()) parts.push_back("training " + training);
    return join(parts);
}

inline Index readIndex(const std::string& collection, JsonObject* index) {
    auto figures = objectMember(index, "figures");
    std::optional<long long> memory;
    if (const auto bytes = number(member(figures, "memory"))) memory = static_cast<long long>(*bytes);
    else if (const auto size = number(member(figures, "indexSize"))) memory = static_cast<long long>(*size);
    return {collection, text(index, "name"), text(index, "type"), names(member(index, "fields")), boolean(member(index, "unique")).value_or(false),
        boolean(member(index, "sparse")).value_or(false), number(member(index, "selectivityEstimate")), memory, options(index)};
}

// A figure's path in plain words, for the ones ArangoDB documents; others keep their dotted path.
inline std::string figureName(const std::string& path) {
    static const std::map<std::string, std::string> words{{"indexes.count", "Indexes"}, {"indexes.size", "Index memory"},
        {"documentsSize", "Documents size"}, {"cacheInUse", "Cache in use"}, {"cacheSize", "Cache size"}, {"cacheUsage", "Cache usage"},
        {"engine.documents", "Documents (storage engine)"}};
    const auto found = words.find(path);
    return found == words.end() ? path : found->second;
}

// Every figure ArangoDB reports for a collection, flattened to name and value.
inline std::vector<std::pair<std::string, std::string>> flatten(JsonNode* figures) {
    std::vector<std::pair<std::string, std::string>> flat;
    std::function<void(JsonNode*, const std::string&)> walk = [&](JsonNode* value, const std::string& path) {
        if (JSON_NODE_HOLDS_OBJECT(value)) {
            auto holder = json_node_get_object(value);
            std::unique_ptr<GList, decltype(&g_list_free)> keys(json_object_get_members(holder), g_list_free);
            for (auto key = keys.get(); key; key = key->next) {
                const std::string name = static_cast<const char*>(key->data);
                walk(json_object_get_member(holder, name.c_str()), path.empty() ? name : path + "." + name);
            }
        } else if (JSON_NODE_HOLDS_ARRAY(value) && path == "engine.indexes") {
            auto items = json_node_get_array(value);
            for (guint i = 0; i < json_array_get_length(items); ++i) {
                auto item = json_array_get_element(items, i);
                if (!JSON_NODE_HOLDS_OBJECT(item)) continue;
                auto index = json_node_get_object(item);
                flat.emplace_back("Index entries · " + text(index, "type") + " " + text(index, "id"), grouped(whole(index, "count")));
            }
        } else if (const auto amount = number(value)) {
            const bool size = path.ends_with("ize") || path.ends_with("Usage");
            flat.emplace_back(figureName(path), size ? Figures::bytes(*amount) : *amount == std::floor(*amount) ? grouped(static_cast<long long>(*amount)) : plain(*amount));
        } else if (const auto flag = boolean(value)) {
            flat.emplace_back(figureName(path), *flag ? "Yes" : "No");
        } else if (JSON_NODE_HOLDS_VALUE(value) && json_node_get_value_type(value) == G_TYPE_STRING) {
            flat.emplace_back(figureName(path), json_node_get_string(value));
        } else flat.emplace_back(figureName(path), raw(value));
    };
    if (figures) walk(figures, "");
    return flat;
}

// A JSON Schema rule in words, one line per top-level property in name order: its type, whether it is required, and the
// pattern, bounds or allowed values it carries; then whether other attributes are allowed.
inline std::vector<std::string> describe(JsonObject* rule) {
    std::vector<std::string> lines;
    if (!rule) return lines;
    const auto required = names(member(rule, "required"));
    auto isRequired = [&](const std::string& name) { return std::ranges::find(required, name) != required.end(); };
    auto kind = [](JsonObject* property) {
        std::string result = "any value";
        if (auto type = member(property, "type")) {
            if (JSON_NODE_HOLDS_VALUE(type)) result = text(property, "type");
            else if (JSON_NODE_HOLDS_ARRAY(type)) result = join(names(type), " or ");
        }
        if (result == "array") {
            if (const auto items = text(objectMember(property, "items"), "type"); !items.empty()) result += " of " + items;
        }
        if (const auto pattern = text(property, "pattern"); !pattern.empty()) result += " matching " + pattern;
        if (number(member(property, "minimum"))) result += ", at least " + raw(member(property, "minimum"));
        if (number(member(property, "maximum"))) result += ", at most " + raw(member(property, "maximum"));
        if (number(member(property, "minLength"))) result += ", at least " + raw(member(property, "minLength")) + " characters";
        if (number(member(property, "maxLength"))) result += ", at most " + raw(member(property, "maxLength")) + " characters";
        if (auto allowed = member(property, "enum"); allowed && JSON_NODE_HOLDS_ARRAY(allowed)) {
            std::vector<std::string> values;
            auto items = json_node_get_array(allowed);
            for (guint i = 0; i < json_array_get_length(items); ++i) values.push_back(raw(json_array_get_element(items, i)));
            result += ", one of " + join(values);
        }
        return result;
    };
    std::vector<std::string> keys;
    auto properties = objectMember(rule, "properties");
    if (properties) {
        std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(properties), g_list_free);
        for (auto key = members.get(); key; key = key->next) keys.emplace_back(static_cast<const char*>(key->data));
        std::ranges::sort(keys);
        for (const auto& key : keys) {
            auto property = json_object_get_member(properties, key.c_str());
            lines.push_back(key + (isRequired(key) ? " (required)" : "") + ": " + kind(JSON_NODE_HOLDS_OBJECT(property) ? json_node_get_object(property) : nullptr));
        }
    }
    auto missing = required;
    std::ranges::sort(missing);
    for (const auto& name : missing)
        if (std::ranges::find(keys, name) == keys.end()) lines.push_back(name + " (required): any value");
    if (const auto others = boolean(member(rule, "additionalProperties")); others && !*others) lines.emplace_back("No other attributes allowed");
    return lines;
}

inline std::optional<Schema> readSchema(JsonNode* schema) {
    if (!schema || !JSON_NODE_HOLDS_OBJECT(schema)) return std::nullopt;
    auto value = json_node_get_object(schema);
    auto rule = member(value, "rule");
    return Schema{text(value, "level"), text(value, "message"), rule ? raw(rule) : "", describe(objectMember(value, "rule"))};
}

// A collection from its figures response (details=true), which also carries its count and schema.
inline Detail readDetail(const std::string& name, bool edge, JsonObject* response) {
    auto figures = objectMember(response, "figures");
    auto indexes = objectMember(figures, "indexes");
    return {name, edge, whole(response, "count"), whole(figures, "documentsSize"), whole(indexes, "count"), whole(indexes, "size"),
        flatten(member(response, "figures")), readSchema(member(response, "schema"))};
}

inline std::string percent(std::optional<double> share) {
    if (!share) return "";
    auto value = Figures::format("%.1f", *share * 100);
    if (value.ends_with(".0")) value.resize(value.size() - 2);
    return value + "%";
}

inline InsightReport report(const Reading& reading) {
    std::map<std::string, int> counts;
    for (const auto& index : reading.indexes) ++counts[index.type];
    std::vector<std::pair<std::string, int>> ranked(counts.begin(), counts.end());
    std::ranges::stable_sort(ranked, [](const auto& a, const auto& b) { return a.second > b.second; });
    std::vector<std::string> types;
    for (const auto& [type, count] : ranked) types.push_back(type + " " + grouped(count));
    long long documents = 0, size = 0, memory = 0;
    int schemas = 0;
    for (const auto& c : reading.collections) { documents += c.documents; size += c.documentsSize; memory += c.indexMemory; schemas += c.schema ? 1 : 0; }
    InsightReport result;
    result.facts = ServerFacts::kept({{"Collections", grouped(static_cast<long long>(reading.collections.size()))}, {"Documents", grouped(documents)},
        {"Documents size", Figures::bytes(static_cast<double>(size))}, {"Index memory", Figures::bytes(static_cast<double>(memory))},
        {"Indexes", grouped(static_cast<long long>(reading.indexes.size()))}, {"Index types", join(types)},
        {"Schema rules", schemas > 0 ? std::to_string(schemas) : "None"}});
    // One bar per collection: its documents and its index memory, as shares of the largest collection.
    auto ordered = reading.collections;
    std::ranges::stable_sort(ordered, [](const auto& a, const auto& b) { return a.documentsSize + a.indexMemory > b.documentsSize + b.indexMemory; });
    double largest = 1;
    for (const auto& c : ordered) largest = std::max(largest, static_cast<double>(c.documentsSize + c.indexMemory));
    std::vector<Figures::BarRow> bars;
    for (const auto& c : ordered) {
        if (bars.size() == 24) break;
        bars.push_back({c.name, {{c.documentsSize / largest, "teal", "Documents " + Figures::bytes(static_cast<double>(c.documentsSize))},
                                 {c.indexMemory / largest, "accent", "Indexes " + Figures::bytes(static_cast<double>(c.indexMemory))}},
            Figures::bytes(static_cast<double>(c.documentsSize + c.indexMemory)), c.name,
            c.name + " · " + grouped(c.documents) + " documents · " + grouped(c.indexes) + " indexes"});
    }
    if (!bars.empty()) result.figure = Figures::bars(bars, 860, 200, 110);
    auto indexes = Figures::table({"Collection", "Index", "Type", "Fields", "Unique", "Sparse", "Selectivity", "Memory", "Options"});
    for (const auto& i : reading.indexes)
        Figures::addRow(indexes, {i.collection, i.name, i.type, join(i.fields), i.unique ? "Yes" : "No", i.sparse ? "Yes" : "No", percent(i.selectivity),
            i.memory ? Figures::bytes(static_cast<double>(*i.memory)) : "", i.options});
    auto collections = Figures::table({"Collection", "Type", "Documents", "Documents size", "Indexes", "Index memory", "Schema"});
    auto figures = Figures::table({"Collection", "Figure", "Value"});
    auto rules = Figures::table({"Collection", "Level", "Message", "Rule in words", "Rule"});
    for (const auto& c : reading.collections) {
        Figures::addRow(collections, {c.name, c.edge ? "Edges" : "Documents", grouped(c.documents), Figures::bytes(static_cast<double>(c.documentsSize)),
            grouped(c.indexes), Figures::bytes(static_cast<double>(c.indexMemory)), c.schema ? "Level " + c.schema->level : "None"});
        for (const auto& [figure, value] : c.figures) Figures::addRow(figures, {c.name, figure, value});
        if (c.schema) {
            auto rule = c.schema->rule;
            if (rule.size() > 2000) rule = rule.substr(0, 2000) + "…";
            Figures::addRow(rules, {c.name, c.schema->level, c.schema->message, join(c.schema->summary, "; "), rule});
        }
    }
    result.caption = reading.collections.empty() ? "This database has no collections."
        : "Each bar is a collection: documents in teal and index memory in copper, as shares of the largest. Figures come from the storage engine and can lag recent writes.";
    const auto notes = join(reading.notes, " ");
    result.sections.push_back({"Indexes", (notes.empty() ? "" : notes + " ") +
        "Every index with its fields and options. Selectivity is ArangoDB's estimate of distinct values per entry; 100% means every entry is unique.", std::move(indexes)});
    result.sections.push_back({"Collections", "Document counts, sizes and index memory per collection.", std::move(collections)});
    result.sections.push_back({"Figures", "Everything /_api/collection/{name}/figures reports, with details.", std::move(figures)});
    result.sections.push_back({"Schema rules", schemas == 0 ? "No collection here has a JSON Schema rule."
        : "Levels: none ignores the rule, new checks inserted documents, moderate also checks changes to documents that already pass, strict checks every insert and change. ArangoDB rejects failing writes with the message shown.",
        std::move(rules)});
    return result;
}
}  // namespace ArangoCollections
