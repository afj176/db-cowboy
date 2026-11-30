#pragma once

#include "figures.hpp"

#include <json-glib/json-glib.h>

#include <optional>

// Redis modules, its equivalent of extensions (README, Redis modules): the modules the server has loaded (INFO modules),
// Search indexes and their schemas (FT._LIST, FT.INFO), and the keys of module types in a sample of the database (JSON,
// time series, Bloom and Cuckoo filters, Top-K, Count-Min sketch, t-digest, vector sets). Redis 8 ships JSON, Search,
// time series and the probabilistic types built in.
namespace RedisModules {
struct Module { std::string name, version, usedBy, uses; };
struct ModuleKey { std::string key, type, summary; };
struct SearchIndex { std::string name, on, prefixes; long long documents = 0; std::string fields; };
struct Reading {
    std::string server;
    std::vector<Module> modules;
    std::optional<std::vector<SearchIndex>> indexes;
    std::string indexNote;
    std::vector<ModuleKey> keys;
    size_t sampled = 0;
    long long databaseSize = 0;
};

inline const std::map<std::string, std::string>& keyTypes() {
    static const std::map<std::string, std::string> types{
        {"ReJSON-RL", "JSON"}, {"TSDB-TYPE", "Time series"}, {"MBbloom--", "Bloom filter"}, {"MBbloomCF", "Cuckoo filter"},
        {"TopK-TYPE", "Top-K"}, {"CMSk-TYPE", "Count-Min sketch"}, {"TDIS-TYPE", "t-digest"}, {"vectorset", "Vector set"}};
    return types;
}

// A friendly name for a key type: the module type's name, or the core type as Redis reports it.
inline std::string typeName(const std::string& type) { const auto found = keyTypes().find(type); return found == keyTypes().end() ? type : found->second; }

// "8.0.1" from a module's numeric version 80001; other numbers as they are.
inline std::string version(const std::string& text) {
    char* end = nullptr;
    const auto number = std::strtol(text.c_str(), &end, 10);
    if (text.empty() || *end || number < 10000) return text;
    return std::to_string(number / 10000) + "." + std::to_string(number / 100 % 100) + "." + std::to_string(number % 100);
}

// The module lines of INFO modules: module:name=search,ver=80001,usedby=[],using=[ReJSON],…
inline std::vector<Module> parseModules(const std::string& info) {
    std::vector<Module> modules;
    size_t start = 0;
    while (start < info.size()) {
        auto end = info.find('\n', start);
        if (end == std::string::npos) end = info.size();
        auto line = info.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.starts_with("module:")) continue;
        std::map<std::string, std::string> fields;
        size_t at = 7;
        while (at < line.size()) {
            const auto equals = line.find('=', at);
            if (equals == std::string::npos) break;
            auto stop = equals + 1;
            if (stop < line.size() && line[stop] == '[') stop = line.find(']', stop) + 1;
            stop = line.find(',', std::max(stop, equals + 1));
            if (stop == std::string::npos) stop = line.size();
            fields[line.substr(at, equals - at)] = line.substr(equals + 1, stop - equals - 1);
            at = stop + 1;
        }
        auto field = [&](const char* name) {
            auto value = fields.contains(name) ? fields[name] : std::string();
            std::erase(value, '['); std::erase(value, ']');
            for (size_t bar = 0; (bar = value.find('|', bar)) != std::string::npos;) { value.replace(bar, 1, ", "); bar += 2; }
            return value;
        };
        if (!field("name").empty()) modules.push_back({field("name"), version(field("ver")), field("usedby"), field("using")});
    }
    return modules;
}

inline std::string jsonString(const std::string& text) {
    std::unique_ptr<JsonNode, decltype(&json_node_unref)> node(json_node_init_string(json_node_alloc(), text.c_str()), json_node_unref);
    std::unique_ptr<char, decltype(&g_free)> json(json_to_string(node.get(), false), g_free);
    return json.get();
}

// A JSON document as one entry per leaf, keyed by its JSONPath ($.a.b[0]), up to limit leaves; an empty object or array
// is a leaf of its own. JSON.GET with the root path returns the matches as an array.
inline std::pair<std::vector<std::pair<std::string, std::string>>, bool> flattenJson(const std::string& json, size_t limit) {
    std::vector<std::pair<std::string, std::string>> leaves;
    bool limited = false;
    std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
    if (!json_parser_load_from_data(parser.get(), json.c_str(), -1, nullptr)) throw std::runtime_error("Redis returned unreadable JSON.");
    std::function<void(JsonNode*, const std::string&)> walk = [&](JsonNode* value, const std::string& path) {
        if (leaves.size() >= limit) { limited = true; return; }
        if (JSON_NODE_HOLDS_OBJECT(value) && json_object_get_size(json_node_get_object(value)) > 0) {
            auto object = json_node_get_object(value);
            std::unique_ptr<GList, decltype(&g_list_free)> names(json_object_get_members(object), g_list_free);
            for (auto item = names.get(); item; item = item->next) {
                const std::string name = static_cast<const char*>(item->data);
                const bool simple = !name.empty() && !g_ascii_isdigit(name[0]) &&
                    std::ranges::all_of(name, [](char c) { return g_ascii_isalnum(c) || c == '_'; });
                walk(json_object_get_member(object, name.c_str()), simple ? path + "." + name : path + "[" + jsonString(name) + "]");
            }
        } else if (JSON_NODE_HOLDS_ARRAY(value) && json_array_get_length(json_node_get_array(value)) > 0) {
            auto items = json_node_get_array(value);
            for (guint i = 0; i < json_array_get_length(items); ++i) walk(json_array_get_element(items, i), path + "[" + std::to_string(i) + "]");
        } else {
            std::unique_ptr<char, decltype(&g_free)> text(json_to_string(value, false), g_free);
            leaves.emplace_back(path, text.get());
        }
    };
    auto root = json_parser_get_root(parser.get());
    if (JSON_NODE_HOLDS_ARRAY(root) && json_array_get_length(json_node_get_array(root)) == 1) root = json_array_get_element(json_node_get_array(root), 0);
    walk(root, "$");
    return {std::move(leaves), limited};
}

// The command that summarises a module key, and the INFO fields worth showing from its reply.
inline std::optional<std::pair<std::string, std::vector<std::string>>> summaryCommand(const std::string& type) {
    if (type == "ReJSON-RL") return std::pair<std::string, std::vector<std::string>>{"JSON.TYPE", {}};
    if (type == "TSDB-TYPE") return std::pair<std::string, std::vector<std::string>>{"TS.INFO", {"totalSamples", "retentionTime", "firstTimestamp", "lastTimestamp"}};
    if (type == "MBbloom--") return std::pair<std::string, std::vector<std::string>>{"BF.INFO", {"Capacity", "Number of items inserted", "Size"}};
    if (type == "MBbloomCF") return std::pair<std::string, std::vector<std::string>>{"CF.INFO", {"Number of items inserted", "Number of buckets", "Size"}};
    if (type == "TopK-TYPE") return std::pair<std::string, std::vector<std::string>>{"TOPK.INFO", {"k", "width", "depth"}};
    if (type == "CMSk-TYPE") return std::pair<std::string, std::vector<std::string>>{"CMS.INFO", {"width", "depth", "count"}};
    if (type == "TDIS-TYPE") return std::pair<std::string, std::vector<std::string>>{"TDIGEST.INFO", {"Compression", "Observations"}};
    if (type == "vectorset") return std::pair<std::string, std::vector<std::string>>{"VINFO", {"vector-dim", "size", "quant-type"}};
    return std::nullopt;
}

// "Capacity 100 · Size 296" from a flat INFO reply's name and value pairs.
inline std::string summarize(const std::vector<std::pair<std::string, std::string>>& pairs, const std::vector<std::string>& fields) {
    std::string text;
    for (const auto& field : fields)
        for (const auto& [name, value] : pairs)
            if (name == field) { text += (text.empty() ? "" : " · ") + name + " " + value; break; }
    return text;
}

inline InsightReport report(const Reading& reading) {
    std::string modules;
    for (const auto& m : reading.modules) modules += (modules.empty() ? "" : ", ") + m.name + " " + m.version;
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Server", reading.server}, {"Modules", reading.modules.empty() ? "None loaded" : modules},
        {"Search indexes", reading.indexes ? std::to_string(reading.indexes->size()) : ""},
        {"Keys sampled", reading.sampled == 0 ? "" : std::to_string(reading.sampled) + " of " + std::to_string(reading.databaseSize)},
        {"Module keys in the sample", std::to_string(reading.keys.size())}});
    std::map<std::string, int> counts;
    for (const auto& key : reading.keys) ++counts[typeName(key.type)];
    std::vector<std::pair<std::string, int>> groups(counts.begin(), counts.end());
    std::ranges::stable_sort(groups, std::greater{}, &std::pair<std::string, int>::second);
    int most = 1;
    for (const auto& [_, count] : groups) most = std::max(most, count);
    std::vector<Figures::BarRow> rows;
    for (size_t i = 0; i < groups.size(); ++i)
        rows.push_back({groups[i].first, {{static_cast<double>(groups[i].second) / most, Figures::series(static_cast<int>(i)),
            std::to_string(groups[i].second) + " " + groups[i].first + " keys"}}, std::to_string(groups[i].second) + " keys", groups[i].first});
    if (!rows.empty()) result.figure = Figures::bars(rows, 860, 200, 120);
    result.caption = reading.modules.empty()
        ? "This server has no modules loaded. Redis 8 includes JSON, Search, time series and the probabilistic types; earlier versions load them as modules."
        : rows.empty() ? "No keys of a module type turned up in the sample."
        : "Keys of each module type in a sample of this database. Open one from the key list to see its contents.";
    auto moduleTable = Figures::table({"Module", "Version", "Used by", "Uses"});
    for (const auto& m : reading.modules) Figures::addRow(moduleTable, {m.name, m.version, m.usedBy, m.uses});
    auto indexTable = Figures::table({"Index", "On", "Prefixes", "Documents", "Fields"});
    for (const auto& x : reading.indexes.value_or(std::vector<SearchIndex>{})) Figures::addRow(indexTable, {x.name, x.on, x.prefixes, std::to_string(x.documents), x.fields});
    auto ordered = reading.keys;
    std::ranges::stable_sort(ordered, [](const ModuleKey& a, const ModuleKey& b) { return typeName(a.type) != typeName(b.type) ? typeName(a.type) < typeName(b.type) : a.key < b.key; });
    auto keyTable = Figures::table({"Key", "Type", "Summary"});
    for (const auto& k : ordered) Figures::addRow(keyTable, {k.key, typeName(k.type), k.summary});
    result.sections.push_back({"Modules", reading.modules.empty() ? "No modules are loaded." : "From INFO modules.", std::move(moduleTable)});
    result.sections.push_back({"Search indexes", reading.indexNote.empty() ? "Search indexes with what they index and their fields, from FT._LIST and FT.INFO." : reading.indexNote,
        std::move(indexTable)});
    result.sections.push_back({"Module keys", "Keys of module types in the sample, with a short summary of each.", std::move(keyTable)});
    return result;
}
}  // namespace RedisModules
