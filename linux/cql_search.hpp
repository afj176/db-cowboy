#pragma once

#include "search_hits.hpp"

#include <map>
#include <regex>

// Indexes and vectors in Cassandra (README, Cassandra search): the keyspace's secondary and storage-attached (SAI)
// indexes with their options, vector<float, n> columns, and nearest neighbours with ORDER BY … ANN OF, which needs a SAI
// index on the column (Cassandra 5.0+). Scores come from similarity_cosine, similarity_dot_product or
// similarity_euclidean, as the index is set up; all three are higher-is-closer. ScyllaDB 6 has no vectors.
namespace CqlSearch {
struct Index { std::string table, name, kind, target, className, options; };
struct VectorColumn { std::string table, column; int dimensions = 0; std::string index, similarity; };

struct Reading {
    std::string keyspace;
    std::vector<Index> indexes;
    std::vector<VectorColumn> vectors;
    // Each table's primary key columns in order, for labels.
    std::map<std::string, std::vector<std::string>> keys;
    // Each table's other columns that aren't vectors, for the fields shown with a hit.
    std::map<std::string, std::vector<std::string>> others;
};

inline std::string targetName(const VectorColumn& column) { return column.table + "." + column.column + " (vector)"; }

inline const std::string noVectors = "This keyspace has no vector columns. Vector search needs Cassandra 5.0 or later; ScyllaDB 6 has no vectors.";

// The dimensions of a type such as vector<float, 768>, or 0 when it isn't a vector.
inline int dimensions(const std::string& type) {
    static const std::regex pattern(R"(^vector<\s*float\s*,\s*(\d+)\s*>$)", std::regex::icase);
    std::smatch match;
    return std::regex_match(type, match, pattern) ? std::atoi(match[1].str().c_str()) : 0;
}

// Whether an index is storage-attached, by its class name ('sai' or StorageAttachedIndex).
inline bool sai(const std::string& className) {
    return g_ascii_strcasecmp(className.c_str(), "sai") == 0 || className.ends_with("StorageAttachedIndex");
}

// The CQL function that scores a vector index's similarity: cosine unless the index says otherwise.
inline std::string scoreFunction(std::string similarity) {
    for (auto& ch : similarity) ch = static_cast<char>(g_ascii_toupper(ch));
    if (similarity == "DOT_PRODUCT") return "similarity_dot_product";
    if (similarity == "EUCLIDEAN") return "similarity_euclidean";
    return "similarity_cosine";
}

// A vector as a CQL literal; the numbers are parsed first, so nothing else can reach the statement.
inline std::string literal(const std::vector<double>& vector) {
    std::string text = "[";
    for (size_t i = 0; i < vector.size(); ++i) {
        const float single = static_cast<float>(vector[i]);
        // The shortest text that reads back as the same float.
        std::string shortest;
        for (int digits = 1; digits <= 9; ++digits) {
            char buffer[G_ASCII_DTOSTR_BUF_SIZE];
            g_ascii_formatd(buffer, sizeof buffer, ("%." + std::to_string(digits) + "g").c_str(), single);
            if (static_cast<float>(g_ascii_strtod(buffer, nullptr)) == single) { shortest = buffer; break; }
        }
        text += (i ? ", " : "") + shortest;
    }
    return text + "]";
}

// An options map as the driver displays it, {class_name: sai, target: embedding}, read back into pairs.
inline std::map<std::string, std::string> options(const std::string& shown) {
    std::map<std::string, std::string> result;
    if (shown.size() < 2 || shown.front() != '{' || shown.back() != '}') return result;
    const auto body = shown.substr(1, shown.size() - 2);
    static const std::regex entry(R"((?:^|, )([A-Za-z_][A-Za-z0-9_]*): )");
    std::vector<std::pair<size_t, std::smatch>> found;
    for (auto it = std::sregex_iterator(body.begin(), body.end(), entry); it != std::sregex_iterator(); ++it) found.emplace_back(it->position(), *it);
    for (size_t i = 0; i < found.size(); ++i) {
        const auto start = found[i].first + found[i].second.length();
        const auto end = i + 1 < found.size() ? found[i + 1].first : body.size();
        result[found[i].second[1].str()] = body.substr(start, end - start);
    }
    return result;
}

inline InsightReport report(const Reading& reading, const SearchHits::Search* search, const std::string& note) {
    const auto attached = std::ranges::count_if(reading.indexes, [](const auto& i) { return sai(i.className); });
    const auto ann = std::ranges::count_if(reading.vectors, [](const auto& v) { return !v.index.empty(); });
    auto facts = ServerFacts::kept({
        {"Keyspace", reading.keyspace},
        {"Indexes", std::to_string(reading.indexes.size()) + (attached > 0 ? " (" + std::to_string(attached) + " storage-attached)" : "")},
        {"Vector columns", std::to_string(reading.vectors.size())},
        {"Searchable with ANN", ann > 0 ? std::to_string(ann) : ""}});
    auto indexes = Figures::table({"Table", "Index", "Kind", "Target", "Type", "Options"});
    for (const auto& i : reading.indexes)
        Figures::addRow(indexes, {i.table, i.name, i.kind, i.target, sai(i.className) ? "Storage-attached (SAI)" : !i.className.empty() ? i.className : "Secondary", i.options});
    auto vectors = Figures::table({"Table", "Column", "Dimensions", "SAI index", "Similarity"});
    for (const auto& v : reading.vectors)
        Figures::addRow(vectors, {v.table, v.column, std::to_string(v.dimensions), v.index.empty() ? "None (ANN needs one)" : v.index, v.index.empty() ? "" : v.similarity});
    const std::string hint = reading.vectors.empty() ? noVectors : "Choose a vector column with a SAI index and enter a vector like [0.1, 0.2, 0.3] for its nearest rows.";
    std::vector<InsightSection> sections;
    sections.push_back({"Vector columns", reading.vectors.empty() ? noVectors : "vector<float, n> columns and the SAI index ANN uses on each.", std::move(vectors)});
    sections.push_back({"Indexes", reading.indexes.empty() ? "This keyspace has no secondary or storage-attached indexes." : "Indexes from system_schema.indexes with their options.", std::move(indexes)});
    return SearchHits::report(std::move(facts), search, !search ? hint : note, std::move(sections));
}
}  // namespace CqlSearch
