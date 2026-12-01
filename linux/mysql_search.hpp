#pragma once

#include "search_hits.hpp"

#include <map>
#include <regex>

// Search and vectors in MySQL and MariaDB (README, MySQL search): FULLTEXT indexes searched with MATCH … AGAINST and
// ranked by relevance, and VECTOR columns. MariaDB 11.7+ finds nearest neighbours with VEC_DISTANCE_COSINE or
// VEC_DISTANCE_EUCLIDEAN, by the distance its vector index uses; MySQL 9 stores vectors but has no distance functions
// outside HeatWave, so its vector columns are listed only.
namespace MySqlSearch {
struct FullText { std::string table, index; std::vector<std::string> columns; };
struct VectorColumn { std::string table, column; int dimensions = 0; std::string index, distance; };

struct Reading {
    std::string version;
    bool mariaDb = false;
    std::vector<FullText> fullTexts;
    std::vector<VectorColumn> vectors;
    std::map<std::string, std::vector<std::string>> keys;
    // Why vectors can't be searched here, or empty when they can.
    std::string vectorNote;
};

inline std::string targetName(const FullText& target) { return target.table + " · " + target.index + " (full text)"; }
inline std::string targetName(const VectorColumn& target) { return target.table + "." + target.column + " (vector)"; }

inline const std::string fullTextQuery =
    "SELECT TABLE_NAME, INDEX_NAME, GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR '\\n') FROM information_schema.STATISTICS "
    "WHERE TABLE_SCHEMA = DATABASE() AND INDEX_TYPE = 'FULLTEXT' GROUP BY TABLE_NAME, INDEX_NAME ORDER BY TABLE_NAME, INDEX_NAME";
inline const std::string vectorQuery =
    "SELECT c.TABLE_NAME, c.COLUMN_NAME, c.COLUMN_TYPE, COALESCE(MIN(s.INDEX_NAME), '') FROM information_schema.COLUMNS c "
    "LEFT JOIN information_schema.STATISTICS s ON s.TABLE_SCHEMA = c.TABLE_SCHEMA AND s.TABLE_NAME = c.TABLE_NAME AND s.COLUMN_NAME = c.COLUMN_NAME AND s.INDEX_TYPE = 'VECTOR' "
    "WHERE c.TABLE_SCHEMA = DATABASE() AND c.DATA_TYPE = 'vector' GROUP BY c.TABLE_NAME, c.COLUMN_NAME, c.COLUMN_TYPE ORDER BY c.TABLE_NAME, c.COLUMN_NAME";
inline const std::string keyQuery =
    "SELECT TABLE_NAME, GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR '\\n') FROM information_schema.STATISTICS "
    "WHERE TABLE_SCHEMA = DATABASE() AND INDEX_NAME = 'PRIMARY' GROUP BY TABLE_NAME";

inline std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (size_t end; (end = text.find('\n', start)) != std::string::npos; start = end + 1) parts.push_back(text.substr(start, end - start));
    parts.push_back(text.substr(start));
    return parts;
}

// The number of dimensions in a column type such as vector(768).
inline int dimensions(const std::string& columnType) {
    static const std::regex pattern(R"(vector\s*\(\s*(\d+)\s*\))", std::regex::icase);
    std::smatch match;
    return std::regex_search(columnType, match, pattern) ? std::atoi(match[1].str().c_str()) : 0;
}

// The distance a MariaDB vector index uses, from SHOW CREATE TABLE; euclidean unless it says cosine. SHOW CREATE TABLE
// writes it as `DISTANCE`='cosine'.
inline std::string indexDistance(const std::string& createTable, const std::string& index) {
    static const std::regex pattern(R"(\bDISTANCE`?\s*=\s*'?(\w+)'?)", std::regex::icase);
    std::string quoted = "`";
    for (const char ch : index) { if (ch == '`') quoted += '`'; quoted += ch; }
    quoted += '`';
    for (const auto& line : lines(createTable)) {
        auto upper = line;
        for (auto& ch : upper) ch = static_cast<char>(g_ascii_toupper(ch));
        if (upper.find("VECTOR KEY") == std::string::npos || line.find(quoted) == std::string::npos) continue;
        std::smatch match;
        if (!std::regex_search(line, match, pattern)) return "euclidean";
        auto value = match[1].str();
        for (auto& ch : value) ch = static_cast<char>(g_ascii_tolower(ch));
        return value;
    }
    return "euclidean";
}

// Boolean mode when the search uses its operators (+word -word "phrase" prefix* and the like), else natural language.
inline std::string mode(const std::string& query) {
    return query.find_first_of("+-\"*()<>~@") != std::string::npos ? "IN BOOLEAN MODE" : "IN NATURAL LANGUAGE MODE";
}

// The MariaDB function for a distance: VEC_DISTANCE_COSINE or VEC_DISTANCE_EUCLIDEAN.
inline std::string distanceFunction(const std::string& distance) { return distance == "cosine" ? "VEC_DISTANCE_COSINE" : "VEC_DISTANCE_EUCLIDEAN"; }

// Whether this server can search vectors: MariaDB from 11.7. MySQL 9 has the type but no distance functions outside
// HeatWave; older servers have no vectors at all.
inline std::string vectorSupport(const std::string& version, bool mariaDb) {
    static const std::regex pattern(R"((\d+)\.(\d+))");
    std::smatch match;
    int major = 0, minor = 0;
    if (std::regex_search(version, match, pattern)) { major = std::atoi(match[1].str().c_str()); minor = std::atoi(match[2].str().c_str()); }
    const auto parsed = std::to_string(major) + "." + std::to_string(minor);
    if (mariaDb) return major > 11 || (major == 11 && minor >= 7) ? "" : "Vectors need MariaDB 11.7 or later; this server is MariaDB " + parsed + ".";
    return major >= 9 ? "MySQL stores VECTOR columns but has no distance functions outside HeatWave, so they're listed here and not searched."
                      : "Vectors need MariaDB 11.7 or later, or MySQL 9.0 or later; this server is MySQL " + parsed + ".";
}

inline InsightReport report(const Reading& reading, const SearchHits::Search* search, const std::string& note) {
    auto facts = ServerFacts::kept({
        {"Server", reading.version},
        {"Full-text indexes", std::to_string(reading.fullTexts.size())},
        {"Vector columns", !reading.vectors.empty() || reading.vectorNote.empty() ? std::to_string(reading.vectors.size()) : ""},
        {"Vector search", reading.vectorNote.empty() ? "Yes, with VEC_DISTANCE" : "Not on this server"}});
    auto fullTexts = Figures::table({"Table", "Index", "Columns"});
    for (const auto& f : reading.fullTexts) {
        std::string columns;
        for (const auto& c : f.columns) columns += (columns.empty() ? "" : ", ") + c;
        Figures::addRow(fullTexts, {f.table, f.index, columns});
    }
    auto vectors = Figures::table({"Table", "Column", "Dimensions", "Vector index", "Distance"});
    for (const auto& v : reading.vectors) Figures::addRow(vectors, {v.table, v.column, std::to_string(v.dimensions), v.index, v.index.empty() ? "" : v.distance});
    std::string hint = reading.fullTexts.empty() && reading.vectors.empty()
        ? "This database has no FULLTEXT indexes or VECTOR columns."
        : "Choose a full-text index and enter words (natural language, or +must -not \"a phrase\" prefix* for boolean mode), or a vector column and a vector like [0.1, 0.2, 0.3].";
    if (!reading.vectorNote.empty() && !search) hint += " " + reading.vectorNote;
    std::vector<InsightSection> sections;
    sections.push_back({"Full-text indexes", reading.fullTexts.empty() ? "This database has no FULLTEXT indexes." : "FULLTEXT indexes from information_schema.STATISTICS.", std::move(fullTexts)});
    sections.push_back({"Vector columns", reading.vectors.empty() ? (!reading.vectorNote.empty() ? reading.vectorNote : "This database has no VECTOR columns.")
        : !reading.vectorNote.empty() ? reading.vectorNote : "VECTOR columns, with the vector index and distance each one uses.", std::move(vectors)});
    return SearchHits::report(std::move(facts), search, !search ? hint : note, std::move(sections));
}
}  // namespace MySqlSearch
