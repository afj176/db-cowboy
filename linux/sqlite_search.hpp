#pragma once

#include "search_hits.hpp"

#include <optional>
#include <regex>

// Full-text search in a SQLite file (README, SQLite search): the file's FTS5 tables with their columns, tokenizer and
// content table, and a MATCH query ranked by bm25 with the matches marked by snippet(). FTS3 and FTS4 tables are
// listed; they have no bm25, so only FTS5 tables are searched.
namespace SqliteSearch {
struct Table {
    std::string name, module;
    std::vector<std::string> columns;
    std::string tokenizer;
    std::optional<std::string> content;
    long long rows = -1;
};

struct Reading {
    std::vector<Table> tables;
    bool fts5 = false;
};

// An option inside a virtual table's USING clause (tokenize, content, prefix), or nothing when it isn't given.
inline std::optional<std::string> option(const std::string& sql, const std::string& name) {
    static const std::regex pattern(R"((?:\(|,)\s*([A-Za-z_]+)\s*=\s*('(?:[^']|'')*'|"(?:[^"]|"")*"|[^,)]*))");
    for (auto it = std::sregex_iterator(sql.begin(), sql.end(), pattern); it != std::sregex_iterator(); ++it) {
        if (g_ascii_strcasecmp((*it)[1].str().c_str(), name.c_str()) != 0) continue;
        auto value = (*it)[2].str();
        const auto first = value.find_first_not_of(" \t\r\n"), last = value.find_last_not_of(" \t\r\n");
        value = first == std::string::npos ? "" : value.substr(first, last - first + 1);
        if (value.size() >= 2 && (value[0] == '\'' || value[0] == '"') && value.back() == value[0]) {
            const char quote = value[0];
            std::string unquoted;
            for (size_t i = 1; i + 1 < value.size(); ++i) {
                unquoted += value[i];
                if (value[i] == quote && i + 2 < value.size() && value[i + 1] == quote) ++i;
            }
            value = unquoted;
        }
        return value;
    }
    return std::nullopt;
}

// The searched match marked with brackets, as snippet() returns it, made readable.
inline std::string marked(const std::string& snippet) {
    std::string text;
    bool space = false;
    for (const char ch : snippet) {
        if (ch == '\n' || ch == '\r' || ch == '\t') { space = !text.empty(); continue; }
        if (space) { if (text.back() != ' ') text += ' '; space = false; }
        text += ch;
    }
    return text;
}

inline InsightReport report(const Reading& reading, const SearchHits::Search* search, const std::string& note) {
    const auto fts5 = std::ranges::count(reading.tables, std::string("fts5"), &Table::module);
    const auto older = static_cast<long>(reading.tables.size()) - fts5;
    auto facts = ServerFacts::kept({
        {"FTS5 tables", std::to_string(fts5)},
        {"FTS3 and FTS4 tables", older > 0 ? std::to_string(older) : ""},
        {"FTS5 in this build", reading.fts5 ? "Yes" : "No"},
        {"Ranking", fts5 > 0 ? "bm25, best match first" : ""}});
    auto tables = Figures::table({"Table", "Module", "Columns", "Tokenizer", "Content", "Rows"});
    for (const auto& t : reading.tables) {
        std::string columns;
        for (const auto& c : t.columns) columns += (columns.empty() ? "" : ", ") + c;
        Figures::addRow(tables, {t.name, t.module, columns, t.tokenizer,
            !t.content ? "Stored in the table" : t.content->empty() ? "None (contentless)" : "External: " + *t.content,
            t.rows < 0 ? "" : std::to_string(t.rows)});
    }
    const std::string empty = reading.tables.empty()
        ? "This file has no full-text tables. FTS5 tables are made with CREATE VIRTUAL TABLE … USING fts5(…)."
        : !reading.fts5 ? "This SQLite build has no FTS5, so the FTS5 tables can't be searched here." : "";
    std::vector<InsightSection> sections;
    sections.push_back({"Full-text tables", reading.tables.empty() ? "This file has no full-text tables." : "Full-text tables, their tokenizer and where their text is stored.", std::move(tables)});
    return SearchHits::report(std::move(facts), search,
        !search ? (!empty.empty() ? empty : "Choose a full-text table and enter a search, such as shipment OR parcel, \"exact phrase\" or ship*.") : note,
        std::move(sections));
}
}  // namespace SqliteSearch
