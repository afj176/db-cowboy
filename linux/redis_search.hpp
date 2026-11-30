#pragma once

#include "search_hits.hpp"

// Search and vectors in Redis (README, Redis search): Search indexes with their fields, queried with FT.SEARCH, KNN
// over an index's VECTOR field, and Redis 8 vector sets queried with VSIM. All three only read.
namespace RedisSearch {
struct VectorField { std::string name, dataType; int dimensions = 0; std::string metric, algorithm; };
struct Index { std::string name, on, prefixes; long long documents = 0; std::string fields; std::vector<VectorField> vectors; };
struct VectorSet { std::string key; long long size = 0, dimensions = 0; std::string quantization, raw; };

struct Reading {
    std::string server;
    std::vector<Index> indexes;
    std::string indexNote;
    std::vector<VectorSet> sets;
    std::string setNote;
    size_t sampled = 0;
};

// What a search target is called in the picker: a Search index or a vector set.
inline std::string targetName(const Index& index) { return "Index · " + index.name; }
inline std::string targetName(const VectorSet& set) { return "Vector set · " + set.key; }

inline std::string upper(std::string text) {
    for (auto& ch : text) ch = static_cast<char>(g_ascii_toupper(ch));
    return text;
}

// A field of FT.INFO's attributes list. Flags such as SORTABLE stand alone, so this looks a name up and takes the
// value after it rather than reading the list in pairs.
inline std::string attribute(const std::vector<std::string>& parts, const std::string& name) {
    for (size_t i = 0; i + 1 < parts.size(); ++i)
        if (g_ascii_strcasecmp(parts[i].c_str(), name.c_str()) == 0) return parts[i + 1];
    return "";
}

// The fields of an index from FT.INFO's attributes, and its VECTOR fields with their settings.
inline std::pair<std::string, std::vector<VectorField>> readAttributes(const std::vector<std::vector<std::string>>& attributes) {
    std::string fields;
    std::vector<VectorField> vectors;
    for (const auto& parts : attributes) {
        const auto name = attribute(parts, "attribute"), type = attribute(parts, "type");
        auto field = name + " " + type;
        const auto first = field.find_first_not_of(' '), last = field.find_last_not_of(' ');
        field = first == std::string::npos ? "" : field.substr(first, last - first + 1);
        fields += (fields.empty() ? "" : ", ") + field;
        if (g_ascii_strcasecmp(type.c_str(), "VECTOR") == 0)
            vectors.push_back({name, upper(attribute(parts, "data_type")), std::atoi(attribute(parts, "dim").c_str()),
                upper(attribute(parts, "distance_metric")), upper(attribute(parts, "algorithm"))});
    }
    return {fields, vectors};
}

// How Redis reports a KNN distance for each metric; all three are lower-is-closer.
inline std::string measure(const std::string& metric) {
    if (metric == "COSINE") return "cosine distance";
    if (metric == "IP") return "inner product distance";
    return "L2 distance";
}

// A vector as the bytes a VECTOR field of this data type stores.
inline std::string blob(const VectorField& field, const std::vector<double>& values) {
    if (field.dimensions > 0 && static_cast<int>(values.size()) != field.dimensions)
        throw std::invalid_argument(field.name + " holds vectors of " + std::to_string(field.dimensions) + " numbers; this one has " + std::to_string(values.size()) + ".");
    if (field.dataType == "FLOAT32" || field.dataType.empty()) return SearchHits::float32(values);
    if (field.dataType == "FLOAT64") {
        std::string bytes(values.size() * 8, '\0');
        for (size_t i = 0; i < values.size(); ++i) {
            uint64_t bits;
            std::memcpy(&bits, &values[i], 8);
            for (int b = 0; b < 8; ++b) bytes[i * 8 + b] = static_cast<char>((bits >> (8 * b)) & 0xff);
        }
        return bytes;
    }
    throw std::invalid_argument(field.name + " stores " + field.dataType + " vectors; DB Cowboy searches FLOAT32 and FLOAT64 fields.");
}

// The KNN query FT.SEARCH takes for a VECTOR field: the k nearest by the field's metric, as __distance.
inline std::string knn(const VectorField& field, int limit) {
    if (field.name.empty() || !std::ranges::all_of(field.name, [](char c) { return g_ascii_isalnum(c) || c == '_'; }))
        throw std::invalid_argument("DB Cowboy searches vector fields named with letters, digits and underscores; " + field.name + " isn't.");
    return "*=>[KNN " + std::to_string(limit) + " @" + field.name + " $vector AS __distance]";
}

inline InsightReport report(const Reading& reading, const SearchHits::Search* search, const std::string& note) {
    const auto vectorIndexes = std::ranges::count_if(reading.indexes, [](const auto& i) { return !i.vectors.empty(); });
    auto facts = ServerFacts::kept({
        {"Server", reading.server},
        {"Search indexes", reading.indexNote.empty() ? std::to_string(reading.indexes.size()) : ""},
        {"With vector fields", vectorIndexes > 0 ? std::to_string(vectorIndexes) : ""},
        {"Vector sets in the sample", reading.setNote.empty() ? std::to_string(reading.sets.size()) + " of " + std::to_string(reading.sampled) + " keys" : ""}});
    auto indexes = Figures::table({"Index", "On", "Prefixes", "Documents", "Fields", "Vectors"});
    for (const auto& i : reading.indexes) {
        std::string vectors;
        for (const auto& v : i.vectors)
            vectors += (vectors.empty() ? "" : ", ") + v.name + ": " + std::to_string(v.dimensions) + " × " + v.dataType + ", " + v.metric + ", " + v.algorithm;
        Figures::addRow(indexes, {i.name, i.on, i.prefixes, std::to_string(i.documents), i.fields, vectors});
    }
    auto sets = Figures::table({"Key", "Elements", "Dimensions", "Quantization"});
    for (const auto& s : reading.sets) Figures::addRow(sets, {s.key, std::to_string(s.size), std::to_string(s.dimensions), s.quantization});
    const std::string hint = reading.indexes.empty() && reading.sets.empty()
        ? "This server has no Search indexes and the sample found no vector sets."
        : "Choose an index or vector set. A Search index takes a query such as cold @kind:{fresh}, or a vector like [0.1, 0.2, 0.3] for its nearest neighbours; a vector set takes a vector or the name of one of its elements.";
    std::vector<InsightSection> sections;
    sections.push_back({"Search indexes", !reading.indexNote.empty() ? reading.indexNote : reading.indexes.empty() ? "This server has no Search indexes."
        : "Search indexes from FT._LIST and FT.INFO. Indexes cover database 0.", std::move(indexes)});
    sections.push_back({"Vector sets", !reading.setNote.empty() ? reading.setNote : reading.sets.empty()
        ? "No vector sets among the " + std::to_string(reading.sampled) + " keys sampled." : "Vector sets in the sampled keys, from VCARD, VDIM and VINFO.", std::move(sets)});
    return SearchHits::report(std::move(facts), search, !search ? hint : note, std::move(sections));
}
}  // namespace RedisSearch
