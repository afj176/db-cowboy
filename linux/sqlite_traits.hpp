#pragma once

#include "figures.hpp"

#include <cmath>
#include <optional>
#include <regex>
#include <string>
#include <vector>

// What kind of table each table is (README, SQLite table traits): STRICT, WITHOUT ROWID, generated columns (virtual or
// stored) and AUTOINCREMENT, from PRAGMA table_list, table_xinfo and sqlite_sequence; and how selective each index is,
// from the sqlite_stat1 statistics ANALYZE leaves behind.
namespace SqliteTraits {
struct TableTraits {
    std::string name, type;
    bool strict = false, withoutRowid = false;
    std::vector<std::string> virtualColumns, storedColumns;
    bool autoincrement = false;
    std::optional<long long> sequence;
    long long columns = 0;
};

// An index's sqlite_stat1 row: the rows it covers and, for each leading run of its columns, the average rows per distinct value.
struct IndexStat {
    std::string table, index, columns;
    long long rows = 0;
    std::vector<double> perValue;
};

struct Unanalyzed { std::string table, index, columns; };

struct Reading {
    std::vector<TableTraits> tables;
    std::vector<IndexStat> indexes;
    // Indexes with no sqlite_stat1 row.
    std::vector<Unanalyzed> unanalyzed;
    // Whether sqlite_stat1 exists, so ANALYZE has run at least once.
    bool analyzed = false;
    // Whether PRAGMA table_list answered (SQLite 3.37 and later); otherwise the traits come from the CREATE statements.
    bool tableList = false;
};

struct Badge { std::string text, role; };

// The badges for a table, in the order they're drawn.
inline std::vector<Badge> badges(const TableTraits& t) {
    std::vector<Badge> list;
    if (t.type == "virtual") list.push_back({"VIRTUAL TABLE", "muted"});
    if (t.type == "shadow") list.push_back({"SHADOW", "muted"});
    if (t.strict) list.push_back({"STRICT", Figures::series(0)});
    if (t.withoutRowid) list.push_back({"WITHOUT ROWID", Figures::series(1)});
    if (t.autoincrement) list.push_back({"AUTOINCREMENT", Figures::series(2)});
    if (!t.virtualColumns.empty()) list.push_back({std::to_string(t.virtualColumns.size()) + " VIRTUAL GENERATED", Figures::series(3)});
    if (!t.storedColumns.empty()) list.push_back({std::to_string(t.storedColumns.size()) + " STORED GENERATED", Figures::series(5)});
    return list;
}

// STRICT and WITHOUT ROWID from the options after a CREATE TABLE's closing parenthesis, for builds before table_list.
inline std::pair<bool, bool> options(const std::string& sql) {
    static const std::regex strict(R"(\bSTRICT\b)", std::regex::icase), withoutRowid(R"(\bWITHOUT\s+ROWID\b)", std::regex::icase);
    const auto close = sql.rfind(')');
    const auto tail = close == std::string::npos ? std::string() : sql.substr(close + 1);
    return {std::regex_search(tail, strict), std::regex_search(tail, withoutRowid)};
}

// Whether a CREATE TABLE statement declares AUTOINCREMENT (outside quoted names and strings).
inline bool declaresAutoincrement(const std::string& sql) {
    static const std::regex quoted(R"("(?:[^"]|"")*"|'(?:[^']|'')*'|`[^`]*`|\[[^\]]*\])"), keyword(R"(\bAUTOINCREMENT\b)", std::regex::icase);
    return std::regex_search(std::regex_replace(sql, quoted, " "), keyword);
}

// Reads a sqlite_stat1 stat value: the row count, then the average rows per value of each leading run of columns.
inline std::pair<long long, std::vector<double>> parseStat(const std::string& stat) {
    std::vector<std::string> parts;
    for (size_t at = 0; at < stat.size();) {
        const auto start = stat.find_first_not_of(' ', at);
        if (start == std::string::npos) break;
        const auto end = stat.find(' ', start);
        parts.push_back(stat.substr(start, end == std::string::npos ? std::string::npos : end - start));
        at = end == std::string::npos ? stat.size() : end;
    }
    long long rows = parts.empty() ? 0 : std::atoll(parts[0].c_str());
    std::vector<double> per;
    for (size_t i = 1; i < parts.size(); ++i) {
        char* end = nullptr;
        const double value = g_ascii_strtod(parts[i].c_str(), &end);
        if (end == parts[i].c_str() || *end) break;
        per.push_back(value);
    }
    return {rows, per};
}

// How selective an index is: the share of the table one value of its first column finds, and a word for it.
inline std::pair<double, std::string> selectivity(const IndexStat& stat) {
    if (stat.rows <= 0 || stat.perValue.empty()) return {NAN, "Unknown: the table was empty when ANALYZE ran"};
    const double share = stat.perValue[0] / static_cast<double>(stat.rows);
    if (stat.perValue[0] <= 1) return {share, "Unique: each value finds one row"};
    std::string verdict = share <= .01 ? "High" : share <= .1 ? "Medium" : "Low: a value finds a large share of the table";
    if (stat.perValue.size() > 1 && stat.perValue.back() <= 1) verdict += "; the full key finds one row";
    return {share, verdict};
}

// One row per table: its name and its badges, or "rowid table" when it has none. A table's row can be clicked.
inline Figure chart(const std::vector<TableTraits>& tables, double width) {
    constexpr double rowHeight = 28, nameWidth = 220;
    if (tables.empty()) return {width, 30, {{"Text", 12, 8, 0, 0, "muted", "This file has no tables."}}};
    Figure figure{width, static_cast<double>(tables.size()) * rowHeight + 4, {}};
    for (size_t i = 0; i < tables.size(); ++i) {
        const auto& t = tables[i];
        double y = static_cast<double>(i) * rowHeight, x = nameWidth + 12;
        const auto list = badges(t);
        std::string tip = t.name + ": ";
        if (list.empty()) tip += "an ordinary rowid table";
        for (size_t b = 0; b < list.size(); ++b) {
            std::unique_ptr<char, decltype(&g_free)> lower(g_ascii_strdown(list[b].text.c_str(), -1), g_free);
            tip += (b ? ", " : "") + std::string(lower.get());
        }
        figure.marks.push_back({"Text", 0, y + 6, nameWidth, 0, "ink", t.name, t.name, tip, 12.5, true});
        if (list.empty()) figure.marks.push_back({"Text", x, y + 6, 200, 0, "muted", "rowid table", t.name, tip, 12});
        for (const auto& badge : list) {
            const double w = 18 + static_cast<double>(badge.text.size()) * 6.8;
            figure.marks.push_back({"Rect", x, y + 3, w, 20, badge.role, "", t.name, tip});
            figure.marks.push_back({"Label", x, y + 6, w, 0, "on", badge.text, t.name, tip, 10.5, true});
            x += w + 8;
        }
    }
    return figure;
}

inline std::string share(double value) {
    if (std::isnan(value)) return "";
    return Figures::format(value < .01 ? "%.2f" : "%.1f", value * 100) + "%";
}

inline std::string joined(const std::vector<std::string>& items) {
    std::string text;
    for (const auto& item : items) text += (text.empty() ? "" : ", ") + item;
    return text;
}

inline InsightReport report(const Reading& reading) {
    long long tables = 0, strict = 0, withoutRowid = 0, autoincrement = 0, virtualColumns = 0, storedColumns = 0;
    for (const auto& t : reading.tables) {
        if (t.type != "table") continue;
        ++tables;
        strict += t.strict; withoutRowid += t.withoutRowid; autoincrement += t.autoincrement;
        virtualColumns += static_cast<long long>(t.virtualColumns.size());
        storedColumns += static_cast<long long>(t.storedColumns.size());
    }
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Tables", std::to_string(tables)}, {"STRICT", std::to_string(strict)}, {"WITHOUT ROWID", std::to_string(withoutRowid)},
        {"AUTOINCREMENT", std::to_string(autoincrement)},
        {"Generated columns", std::to_string(virtualColumns) + " virtual, " + std::to_string(storedColumns) + " stored"},
        {"Index statistics", reading.analyzed ? std::to_string(reading.indexes.size()) + " indexes analysed" +
            (reading.unanalyzed.empty() ? "" : ", " + std::to_string(reading.unanalyzed.size()) + " not") : "ANALYZE hasn't run on this file"},
        {"Read from", reading.tableList ? "PRAGMA table_list and table_xinfo" : "The CREATE statements (this SQLite is older than 3.37)"}});
    auto traits = Figures::table({"Table", "Type", "Columns", "STRICT", "WITHOUT ROWID", "AUTOINCREMENT", "Sequence", "Virtual generated", "Stored generated"});
    for (const auto& t : reading.tables)
        Figures::addRow(traits, {t.name, t.type, std::to_string(t.columns), t.strict ? "Yes" : "No", t.withoutRowid ? "Yes" : "No",
            t.autoincrement ? "Yes" : "No", t.sequence ? std::to_string(*t.sequence) : "", joined(t.virtualColumns), joined(t.storedColumns)});
    auto indexes = Figures::table({"Table", "Index", "Columns", "Rows", "Rows per value", "Share one value finds", "Selectivity"});
    auto sorted = reading.indexes;
    std::ranges::stable_sort(sorted, [](const IndexStat& a, const IndexStat& b) {
        if (const auto c = g_ascii_strcasecmp(a.table.c_str(), b.table.c_str()); c != 0) return c < 0;
        return g_ascii_strcasecmp(a.index.c_str(), b.index.c_str()) < 0;
    });
    for (const auto& s : sorted) {
        const auto [value, verdict] = selectivity(s);
        std::string per;
        for (const auto v : s.perValue) per += (per.empty() ? "" : " · ") + Figures::format(v == std::floor(v) ? "%.0f" : "%.2f", v);
        Figures::addRow(indexes, {s.table, s.index, s.columns, std::to_string(s.rows), per, share(value), verdict});
    }
    for (const auto& u : reading.unanalyzed)
        Figures::addRow(indexes, {u.table, u.index, u.columns, "", "", "", reading.analyzed ? "Not analysed: made after the last ANALYZE" : "Unknown: ANALYZE hasn't run"});
    const std::string note = reading.analyzed
        ? "From sqlite_stat1, written by the last ANALYZE. Rows per value is the average number of rows one value of the first column finds, then of the first two columns, and so on; the fewer, the more selective the index. The figures are as of that ANALYZE."
        : "This file has no sqlite_stat1 table, so ANALYZE hasn't run and SQLite has no statistics on how selective each index is. Running ANALYZE writes to the file, so do it from a tool that writes; DB Cowboy opens files read-only.";
    result.figure = chart(reading.tables, 860);
    result.caption = "Each table with what sets it apart: STRICT type checking, WITHOUT ROWID storage, AUTOINCREMENT keys and generated columns. Click a table to open it.";
    result.sections.push_back({"Indexes", note, std::move(indexes)});
    result.sections.push_back({"Tables", "Each table's traits. Sequence is the largest key AUTOINCREMENT has handed out, from sqlite_sequence.", std::move(traits)});
    return result;
}
}  // namespace SqliteTraits
