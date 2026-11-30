#pragma once

#include "sql_language.hpp"

#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// ArangoDB Query Language lexical services: keywords, strings, comments and bind parameters.
namespace AqlLanguage {
inline const std::set<std::string> keywords = [] {
    std::istringstream text(
        "FOR IN RETURN FILTER SEARCH SORT LIMIT LET COLLECT WINDOW WITH INTO KEEP AGGREGATE COUNT OPTIONS PRUNE "
        "GRAPH SHORTEST_PATH K_SHORTEST_PATHS K_PATHS ALL_SHORTEST_PATHS OUTBOUND INBOUND ANY ALL NONE AT LEAST "
        "DISTINCT ASC DESC NOT AND OR LIKE TRUE FALSE NULL INSERT UPDATE REPLACE REMOVE UPSERT");
    return std::set<std::string>(std::istream_iterator<std::string>(text), {});
}();

// Highlight ranges in bytes, as SQLLanguage::highlights measures them.
inline std::vector<SQLLanguage::Highlight> highlights(std::string_view text) {
    using SQLLanguage::Syntax;
    std::vector<SQLLanguage::Highlight> spans;
    auto letter = [](unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$' || c >= 0x80; };
    auto digit = [](unsigned char c) { return c >= '0' && c <= '9'; };
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = text[i];
        const size_t start = i;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
        std::optional<Syntax> syntax;
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n' && text[i] != '\r') ++i;
            syntax = Syntax::comment;
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            const auto end = text.find("*/", i + 2);
            i = end == std::string_view::npos ? text.size() : end + 2;
            syntax = Syntax::comment;
        } else if (c == '\'' || c == '"' || c == '`') {
            ++i;
            while (i < text.size()) {
                if (text[i] == '\\') { i = std::min(text.size(), i + 2); continue; }
                if (static_cast<unsigned char>(text[i++]) == c) break;
            }
            syntax = c == '`' ? Syntax::identifier : Syntax::string;
        } else if (c == '@') {
            ++i;
            if (i < text.size() && text[i] == '@') ++i;
            while (i < text.size() && (letter(text[i]) || digit(text[i]))) ++i;
            syntax = Syntax::identifier;
        } else if (letter(c)) {
            while (i < text.size() && (letter(text[i]) || digit(text[i]))) ++i;
            std::string word(text.substr(start, i - start));
            for (auto& ch : word) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 32);
            if (keywords.contains(word)) syntax = Syntax::keyword;
        } else if (digit(c)) {
            while (i < text.size() && (letter(text[i]) || digit(text[i]) || text[i] == '.')) ++i;
            syntax = Syntax::number;
        } else {
            ++i;
        }
        if (syntax) spans.push_back({start, i, *syntax});
    }
    return spans;
}
}  // namespace AqlLanguage

// The SQL-like languages of the other engines: which quotes make strings or identifiers, which comments exist, and
// their keywords.
namespace SqlDialects {
struct Dialect {
    std::string stringQuotes, identifierQuotes;
    bool hashComments, slashComments, brackets, dollarStrings, backslashEscapes;
    std::set<std::string> keywords;
};

inline std::set<std::string> words(const std::string& text) {
    std::istringstream stream(text);
    return std::set<std::string>(std::istream_iterator<std::string>(stream), {});
}
inline const std::string common =
    "SELECT FROM WHERE JOIN LEFT RIGHT INNER OUTER CROSS ON AS WITH RECURSIVE AND OR NOT NULL IS IN EXISTS "
    "BETWEEN LIKE CASE WHEN THEN ELSE END GROUP BY ORDER ASC DESC LIMIT OFFSET HAVING UNION ALL DISTINCT TRUE FALSE "
    "COUNT SUM AVG MIN MAX COALESCE CAST OVER PARTITION EXPLAIN INSERT INTO VALUES UPDATE SET DELETE CREATE ALTER DROP "
    "TABLE VIEW INDEX PRIMARY KEY ";
inline const Dialect mysql{"'\"", "`", true, false, false, false, true, words(common +
    "SHOW DESCRIBE FORMAT JSON TREE ANALYZE USE FORCE IGNORE REGEXP RLIKE DIV MOD XOR INTERVAL IFNULL IF GROUP_CONCAT NOW "
    "SYSTEM_TIME FOR ROW_NUMBER LEAD LAG RANK WINDOW")};
inline const Dialect sqlite{"'", "\"`", false, false, true, false, false, words(common +
    "QUERY PLAN PRAGMA GLOB MATCH ESCAPE COLLATE NOCASE IFNULL IIF GROUP_CONCAT ROWID STRICT WITHOUT ROW_NUMBER LEAD LAG "
    "RANK WINDOW FILTER")};
inline const Dialect cql{"'", "\"", false, true, false, true, false, words(
    "SELECT FROM WHERE AND IN CONTAINS KEY LIMIT PER PARTITION ORDER BY ASC DESC ALLOW FILTERING DISTINCT JSON AS COUNT "
    "TOKEN TTL WRITETIME CAST NULL TRUE FALSE GROUP INSERT UPDATE DELETE SET INTO VALUES IF EXISTS NOT CREATE TABLE "
    "KEYSPACE INDEX TYPE MATERIALIZED VIEW PRIMARY ANN OF")};

// Highlight ranges in bytes, as SQLLanguage::highlights measures them.
inline std::vector<SQLLanguage::Highlight> highlights(std::string_view text, const Dialect& dialect) {
    using SQLLanguage::Syntax;
    std::vector<SQLLanguage::Highlight> spans;
    auto letter = [](unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c >= 0x80; };
    auto digit = [](unsigned char c) { return c >= '0' && c <= '9'; };
    auto starts = [&](size_t i, const char* pair) { return i + 1 < text.size() && text[i] == pair[0] && text[i + 1] == pair[1]; };
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = text[i];
        const size_t start = i;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
        std::optional<Syntax> syntax;
        if (starts(i, "--") || (dialect.hashComments && c == '#') || (dialect.slashComments && starts(i, "//"))) {
            while (i < text.size() && text[i] != '\n' && text[i] != '\r') ++i;
            syntax = Syntax::comment;
        } else if (starts(i, "/*")) {
            const auto end = text.find("*/", i + 2);
            i = end == std::string_view::npos ? text.size() : end + 2;
            syntax = Syntax::comment;
        } else if (dialect.dollarStrings && starts(i, "$$")) {
            const auto end = text.find("$$", i + 2);
            i = end == std::string_view::npos ? text.size() : end + 2;
            syntax = Syntax::string;
        } else if (dialect.stringQuotes.find(static_cast<char>(c)) != std::string::npos ||
                   dialect.identifierQuotes.find(static_cast<char>(c)) != std::string::npos || (dialect.brackets && c == '[')) {
            const char close = c == '[' ? ']' : static_cast<char>(c);
            ++i;
            while (i < text.size()) {
                if (dialect.backslashEscapes && text[i] == '\\') { i = std::min(text.size(), i + 2); continue; }
                if (text[i++] != close) continue;
                if (c != '[' && i < text.size() && text[i] == close) { ++i; continue; }
                break;
            }
            syntax = dialect.stringQuotes.find(static_cast<char>(c)) != std::string::npos ? Syntax::string : Syntax::identifier;
        } else if (letter(c)) {
            while (i < text.size() && (letter(text[i]) || digit(text[i]) || text[i] == '$')) ++i;
            std::string word(text.substr(start, i - start));
            for (auto& ch : word) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 32);
            if (dialect.keywords.contains(word)) syntax = Syntax::keyword;
        } else if (digit(c)) {
            while (i < text.size() && (letter(text[i]) || digit(text[i]) || text[i] == '.')) ++i;
            syntax = Syntax::number;
        } else {
            ++i;
        }
        if (syntax) spans.push_back({start, i, *syntax});
    }
    return spans;
}
}  // namespace SqlDialects

// The languages the query editors color.
enum class QueryLanguage { sql, aql, mysql, sqlite, cql };

inline std::vector<SQLLanguage::Highlight> highlightQuery(std::string_view text, QueryLanguage language) {
    switch (language) {
        case QueryLanguage::aql: return AqlLanguage::highlights(text);
        case QueryLanguage::mysql: return SqlDialects::highlights(text, SqlDialects::mysql);
        case QueryLanguage::sqlite: return SqlDialects::highlights(text, SqlDialects::sqlite);
        case QueryLanguage::cql: return SqlDialects::highlights(text, SqlDialects::cql);
        case QueryLanguage::sql: break;
    }
    return SQLLanguage::highlights(text);
}
