#pragma once

#include "figures.hpp"

#include <json-glib/json-glib.h>

#include <functional>
#include <map>
#include <set>
#include <stdexcept>

// The shape a MongoDB collection's documents actually have (README, MongoDB schema): every field path in a random
// sample with how often it appears, its mix of BSON types, distinct values in the sample, and examples. Documents
// arrive as canonical Extended JSON, which keeps every BSON type, so the analysis is the same in each edition.
namespace MongoSchema {
inline constexpr int sampleSize = 1000;
inline constexpr size_t maxPaths = 400, distinctCap = 1000;
inline constexpr int maxDepth = 6;

struct Field {
    std::string path;
    int present = 0;
    std::map<std::string, int> types;
    std::set<std::string> distinct;
    std::vector<std::string> examples;
    bool distinctCapped = false;
    int seenIn = -1;
    std::set<std::string> typesInDocument;
};

struct Analysis { int sampled = 0; std::vector<Field> fields; bool pathsCapped = false; };

// The fixed colour of each BSON type in the figure, so a type keeps its colour across collections.
inline std::string typeRole(const std::string& type) {
    if (type == "string") return Figures::series(0);
    if (type == "int" || type == "long" || type == "double" || type == "decimal") return Figures::series(1);
    if (type == "objectId") return Figures::series(2);
    if (type == "date" || type == "timestamp") return Figures::series(3);
    if (type == "bool") return Figures::series(4);
    if (type == "object") return Figures::series(5);
    if (type == "array") return Figures::series(6);
    if (type == "null") return "muted";
    return Figures::series(7);
}

// The single $-key of an Extended JSON type wrapper ($code may carry $scope), or empty.
inline std::string wrapper(JsonObject* object) {
    std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(object), g_list_free);
    const auto count = g_list_length(members.get());
    if (count == 0) return "";
    const std::string first = static_cast<const char*>(members->data);
    if (first.empty() || first[0] != '$') return "";
    if (count == 1) return first;
    return count == 2 && json_object_has_member(object, "$code") && json_object_has_member(object, "$scope") ? "$code" : "";
}

// The BSON type of a canonical Extended JSON value.
inline std::string typeOf(JsonNode* value) {
    if (JSON_NODE_HOLDS_NULL(value)) return "null";
    if (JSON_NODE_HOLDS_ARRAY(value)) return "array";
    if (JSON_NODE_HOLDS_VALUE(value)) {
        const auto type = json_node_get_value_type(value);
        return type == G_TYPE_STRING ? "string" : type == G_TYPE_BOOLEAN ? "bool" : "double";
    }
    static const std::map<std::string, std::string> wrappers{
        {"$oid", "objectId"}, {"$date", "date"}, {"$numberInt", "int"}, {"$numberLong", "long"}, {"$numberDouble", "double"},
        {"$numberDecimal", "decimal"}, {"$binary", "binData"}, {"$regularExpression", "regex"}, {"$timestamp", "timestamp"},
        {"$minKey", "minKey"}, {"$maxKey", "maxKey"}, {"$code", "javascript"}, {"$symbol", "symbol"}, {"$undefined", "undefined"},
        {"$dbPointer", "dbPointer"}};
    const auto found = wrappers.find(wrapper(json_node_get_object(value)));
    return found == wrappers.end() ? "object" : found->second;
}

inline std::string scalar(JsonNode* node) {
    if (!node || !JSON_NODE_HOLDS_VALUE(node)) return "";
    if (json_node_get_value_type(node) == G_TYPE_STRING) return json_node_get_string(node);
    std::unique_ptr<char, decltype(&g_free)> text(json_to_string(node, false), g_free);
    return text.get();
}

inline std::string dateDisplay(JsonNode* date) {
    std::string millis = JSON_NODE_HOLDS_OBJECT(date) ? scalar(json_object_get_member(json_node_get_object(date), "$numberLong")) : scalar(date);
    char* end = nullptr;
    const auto ms = g_ascii_strtoll(millis.c_str(), &end, 10);
    if (millis.empty() || !end || *end || ms <= -62135596800000LL || ms >= 253402300800000LL) return millis;
    std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> when(g_date_time_new_from_unix_utc(ms / 1000 - (ms % 1000 < 0 ? 1 : 0)), g_date_time_unref);
    if (!when) return millis;
    std::unique_ptr<char, decltype(&g_free)> text(g_date_time_format(when.get(), "%Y-%m-%d %H:%M:%SZ"), g_free);
    return text.get();
}

// A short display of a value for the examples column.
inline std::string display(JsonNode* value, const std::string& type) {
    std::string text;
    if (type == "string") text = json_node_get_string(value);
    else if ((type == "int" || type == "long" || type == "double" || type == "decimal") && JSON_NODE_HOLDS_OBJECT(value)) {
        std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_values(json_node_get_object(value)), g_list_free);
        text = members ? scalar(static_cast<JsonNode*>(members->data)) : "";
    } else if (type == "objectId") text = scalar(json_object_get_member(json_node_get_object(value), "$oid"));
    else if (type == "date") text = dateDisplay(json_object_get_member(json_node_get_object(value), "$date"));
    else if (type == "bool") text = json_node_get_boolean(value) ? "true" : "false";
    else if (type == "null") text = "null";
    else if (type == "object") text = "{…}";
    else if (type == "array") text = "[" + std::to_string(json_array_get_length(json_node_get_array(value))) + " items]";
    else { std::unique_ptr<char, decltype(&g_free)> raw(json_to_string(value, false), g_free); text = raw.get(); }
    if (g_utf8_strlen(text.c_str(), -1) > 60) {
        const auto cut = g_utf8_offset_to_pointer(text.c_str(), 60) - text.c_str();
        text = text.substr(0, cut) + "…";
    }
    return text;
}

inline Analysis analyze(const std::vector<std::string>& documents) {
    std::map<std::string, Field> fields;
    Analysis result;
    std::function<void(const std::string&, JsonNode*, int, int)> visit = [&](const std::string& path, JsonNode* value, int document, int depth) {
        auto found = fields.find(path);
        if (found == fields.end()) {
            if (fields.size() >= maxPaths) { result.pathsCapped = true; return; }
            found = fields.emplace(path, Field{path}).first;
        }
        auto& field = found->second;
        const auto type = typeOf(value);
        if (field.seenIn != document) { field.seenIn = document; ++field.present; field.typesInDocument.clear(); }
        if (field.typesInDocument.insert(type).second) ++field.types[type];
        if (type != "object" && type != "array") {
            const auto shown = display(value, type);
            if (field.distinct.size() < distinctCap) {
                if (field.distinct.insert(shown).second && field.examples.size() < 3) field.examples.push_back(shown);
            } else if (!field.distinct.contains(shown)) field.distinctCapped = true;
        }
        if (depth >= maxDepth) return;
        auto members = [&](JsonObject* object) {
            std::unique_ptr<GList, decltype(&g_list_free)> names(json_object_get_members(object), g_list_free);
            for (auto item = names.get(); item; item = item->next) {
                const std::string name = static_cast<const char*>(item->data);
                visit(path + "." + name, json_object_get_member(object, name.c_str()), document, depth + 1);
            }
        };
        if (type == "object") members(json_node_get_object(value));
        else if (type == "array") {
            auto items = json_node_get_array(value);
            for (guint i = 0; i < json_array_get_length(items); ++i) {
                auto item = json_array_get_element(items, i);
                if (typeOf(item) == "object") members(json_node_get_object(item));
            }
        }
    };
    for (const auto& text : documents) {
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), text.c_str(), static_cast<gssize>(text.size()), nullptr)) continue;
        auto root = json_parser_get_root(parser.get());
        if (!root || !JSON_NODE_HOLDS_OBJECT(root)) continue;
        auto object = json_node_get_object(root);
        std::unique_ptr<GList, decltype(&g_list_free)> names(json_object_get_members(object), g_list_free);
        for (auto item = names.get(); item; item = item->next) {
            const std::string name = static_cast<const char*>(item->data);
            visit(name, json_object_get_member(object, name.c_str()), result.sampled, 1);
        }
        ++result.sampled;
    }
    for (auto& [path, field] : fields) result.fields.push_back(std::move(field));
    // _id first, then ordinal path order (std::map is already ordinal).
    std::ranges::stable_partition(result.fields, [](const Field& field) { return field.path == "_id"; });
    return result;
}

inline std::string share(double value) { return Figures::format(value > 0 && value < .01 ? "%.1f" : "%.0f", value * 100) + "%"; }

// Types, most common first, as "string 97% · double 3%".
inline std::string typeMix(const Field& field, int sampled) {
    std::vector<std::pair<std::string, int>> types(field.types.begin(), field.types.end());
    std::ranges::stable_sort(types, std::greater{}, &std::pair<std::string, int>::second);
    std::string text;
    for (const auto& [type, count] : types) text += (text.empty() ? "" : " · ") + type + " " + share(static_cast<double>(count) / sampled);
    return text;
}

inline std::string quoted(const std::string& text) {
    std::unique_ptr<JsonNode, decltype(&json_node_unref)> node(json_node_init_string(json_node_alloc(), text.c_str()), json_node_unref);
    std::unique_ptr<char, decltype(&g_free)> json(json_to_string(node.get(), false), g_free);
    return json.get();
}

// The filter a click on a field opens: its rarest type when it has several (ignoring null when two other types
// compete), else that it exists.
inline std::string filterFor(const Field& field) {
    if (field.types.size() > 1) {
        const bool skipNull = std::ranges::count_if(field.types, [](const auto& type) { return type.first != "null"; }) > 1;
        const std::pair<const std::string, int>* rare = nullptr;
        for (const auto& type : field.types)
            if (!(skipNull && type.first == "null") && (!rare || type.second < rare->second)) rare = &type;
        return "{ " + quoted(field.path) + ": { \"$type\": " + quoted(rare->first) + " } }";
    }
    return "{ " + quoted(field.path) + ": { \"$exists\": true } }";
}

inline InsightReport report(const std::string& collection, const Analysis& analysis, long long estimated) {
    const int n = std::max(1, analysis.sampled);
    std::vector<const Field*> mixed;
    size_t everywhere = 0;
    for (const auto& field : analysis.fields) {
        if (std::ranges::count_if(field.types, [](const auto& type) { return type.first != "null"; }) > 1) mixed.push_back(&field);
        if (field.present == analysis.sampled) ++everywhere;
    }
    std::string mixedNames = mixed.empty() ? "None" : "";
    for (size_t i = 0; i < mixed.size() && i < 4; ++i) mixedNames += (i ? ", " : "") + mixed[i]->path;
    if (mixed.size() > 4) mixedNames += " and " + std::to_string(mixed.size() - 4) + " more";
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Collection", collection},
        {"Documents sampled", estimated > analysis.sampled ? std::to_string(analysis.sampled) + " of about " + std::to_string(estimated) : std::to_string(analysis.sampled)},
        {"Field paths", std::to_string(analysis.fields.size()) + (analysis.pathsCapped ? " (stopped at the limit)" : "")},
        {"In every document", std::to_string(everywhere)},
        {"Mixed types", mixedNames},
        {"Sampled with", "$sample, read only"}});
    std::vector<Figures::BarRow> rows;
    std::set<std::string> used;
    for (const auto& field : analysis.fields) for (const auto& [type, _] : field.types) used.insert(type);
    for (size_t i = 0; i < analysis.fields.size() && i < 80; ++i) {
        const auto& field = analysis.fields[i];
        const auto depth = std::ranges::count(field.path, '.');
        const auto dot = field.path.rfind('.');
        Figures::BarRow row{std::string(2 * depth, ' ') + (dot == std::string::npos ? field.path : field.path.substr(dot + 1)), {},
            share(static_cast<double>(field.present) / n) + (field.types.size() > 1 ? " · " + std::to_string(field.types.size()) + " types" : ""),
            field.path, field.path + " · in " + share(static_cast<double>(field.present) / n) + " · " + typeMix(field, n)};
        std::vector<std::pair<std::string, int>> types(field.types.begin(), field.types.end());
        std::ranges::stable_sort(types, std::greater{}, &std::pair<std::string, int>::second);
        for (const auto& [type, count] : types)
            row.segments.push_back({static_cast<double>(count) / n, typeRole(type),
                field.path + ": " + type + " in " + share(static_cast<double>(count) / n) + " of sampled documents"});
        rows.push_back(std::move(row));
    }
    auto bars = Figures::bars(rows, 860, 220, 120);
    for (auto& mark : bars.marks) mark.y += 24;
    // A legend of the types present, above the bars, in the order of their colours.
    std::vector<std::string> legend(used.begin(), used.end());
    std::ranges::stable_sort(legend, {}, typeRole);
    double x = 0;
    for (const auto& type : legend) {
        bars.marks.push_back({"Rect", x, 5, 10, 10, typeRole(type), "", "", type});
        bars.marks.push_back({"Text", x + 14, 2, 0, 0, "muted", type, "", "", 11});
        x += 14 + type.size() * 6.5 + 14;
    }
    bars.height += 24;
    result.figure = std::move(bars);
    result.caption = analysis.sampled == 0 ? "The collection is empty, so there is nothing to sample."
        : std::string("Bar length is the share of sampled documents that have the field; colours are BSON types. Click a field to filter on it") +
            (mixed.empty() ? "." : " (fields with mixed types filter on their rarest type).") +
            (analysis.fields.size() > 80 ? " The first 80 of " + std::to_string(analysis.fields.size()) + " paths are drawn; the table lists all." : "");
    auto table = Figures::table({"Field", "Present", "Types", "Distinct in sample", "Examples"});
    for (const auto& field : analysis.fields) {
        std::string examples;
        for (const auto& example : field.examples) examples += (examples.empty() ? "" : ", ") + example;
        Figures::addRow(table, {field.path, share(static_cast<double>(field.present) / n), typeMix(field, n),
            field.distinct.empty() ? "" : std::to_string(field.distinct.size()) + (field.distinctCapped ? "+" : ""), examples});
    }
    auto mixedTable = Figures::table({"Field", "Types", "Present"});
    for (const auto* field : mixed) Figures::addRow(mixedTable, {field->path, typeMix(*field, n), share(static_cast<double>(field->present) / n)});
    result.sections.push_back({"Fields", "Distinct counts and examples come from the sample, not the whole collection.", std::move(table)});
    result.sections.push_back({"Mixed types", mixed.empty() ? "Every field has one type in the sample (null aside)." : "Fields whose values have more than one type, besides null.", std::move(mixedTable)});
    return result;
}
}  // namespace MongoSchema
