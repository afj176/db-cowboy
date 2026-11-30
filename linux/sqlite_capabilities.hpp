#pragma once

#include "sqlite_space.hpp"

#include <regex>

// What a SQLite build and file can do (README, SQLite capabilities): the version and features compiled in (FTS5, JSON,
// R*Tree, math functions, dbstat and others), the file's settings, its virtual tables and whether this build can read
// them, and the quick and foreign-key checks. Loading extensions stays blocked, so this is what's available.
namespace SqliteCapabilities {
struct Feature { std::string name, option, purpose; };
struct VirtualTable { std::string name, module; };
struct Problem { std::string table, row, parent, key; };
struct Reading {
    std::string version;
    std::vector<std::string> options;
    std::map<std::string, std::string> settings;
    std::vector<VirtualTable> virtualTables;
    std::vector<std::string> quickCheck;
    std::vector<Problem> foreignKeyProblems;
};

inline const std::vector<Feature>& features() {
    static const std::vector<Feature> list{
        {"FTS5", "ENABLE_FTS5", "Full-text search with ranking"}, {"FTS3 and FTS4", "ENABLE_FTS4", "Older full-text search"},
        {"JSON", "", "json_extract, ->> and json_tree"}, {"R*Tree", "ENABLE_RTREE", "Spatial and range indexes"},
        {"Geopoly", "ENABLE_GEOPOLY", "Polygons on R*Tree"}, {"Math functions", "ENABLE_MATH_FUNCTIONS", "sqrt, pow, log and the like"},
        {"dbstat", "ENABLE_DBSTAT_VTAB", "Pages per table and index"}, {"Column metadata", "ENABLE_COLUMN_METADATA", "Where each result column comes from"},
        {"Sessions", "ENABLE_SESSION", "Changesets and patchsets"},
        {"Loading extensions", "", "Native extension libraries (DB Cowboy keeps them blocked)"}};
    return list;
}

inline const std::vector<std::string> settingNames{"journal_mode", "page_size", "page_count", "freelist_count", "encoding", "auto_vacuum",
    "application_id", "user_version", "schema_version", "wal_autocheckpoint", "cache_size", "synchronous"};

inline bool hasOption(const Reading& reading, const char* option) { return std::ranges::find(reading.options, option) != reading.options.end(); }

// Whether a feature is in this build: its compile option, JSON since 3.38 unless left out.
inline bool has(const Reading& reading, const Feature& feature) {
    if (feature.name == "JSON") {
        int major = 0, minor = 0;
        std::sscanf(reading.version.c_str(), "%d.%d", &major, &minor);
        return !hasOption(reading, "OMIT_JSON") && ((major > 3 || (major == 3 && minor >= 38)) || hasOption(reading, "ENABLE_JSON1"));
    }
    if (feature.name == "FTS3 and FTS4") return hasOption(reading, "ENABLE_FTS4") || hasOption(reading, "ENABLE_FTS3");
    if (feature.name == "Loading extensions") return !hasOption(reading, "OMIT_LOAD_EXTENSION");
    return hasOption(reading, feature.option.c_str());
}

// The module a virtual table uses, from its CREATE VIRTUAL TABLE statement.
inline std::string moduleOf(const std::string& sql) {
    static const std::regex pattern(R"(\bUSING\s+([A-Za-z_][A-Za-z0-9_]*))", std::regex::icase);
    std::smatch match;
    if (!std::regex_search(sql, match, pattern)) return "";
    auto module = match[1].str();
    for (auto& ch : module) ch = static_cast<char>(g_ascii_tolower(ch));
    return module;
}

// Whether this build can read a virtual table of a module.
inline std::string readable(const Reading& reading, const std::string& module) {
    const auto& list = features();
    if (module == "fts5") return has(reading, list[0]) ? "Yes" : "No: FTS5 isn't compiled in";
    if (module == "fts3" || module == "fts4") return has(reading, list[1]) ? "Yes" : "No: FTS3 and FTS4 aren't compiled in";
    if (module == "rtree" || module == "rtree_i32") return has(reading, list[3]) ? "Yes" : "No: R*Tree isn't compiled in";
    if (module == "geopoly") return has(reading, list[4]) ? "Yes" : "No: Geopoly isn't compiled in";
    return "Needs an extension this build doesn't load";
}

inline InsightReport report(const Reading& reading, const std::string& file) {
    auto setting = [&](const char* name) { const auto found = reading.settings.find(name); return found == reading.settings.end() ? std::string{} : found->second; };
    const auto unreadable = std::ranges::count_if(reading.virtualTables, [&](const auto& t) { return !readable(reading, t.module).starts_with("Yes"); });
    auto journal = setting("journal_mode");
    for (auto& ch : journal) ch = static_cast<char>(g_ascii_toupper(ch));
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"File", file}, {"SQLite", reading.version}, {"Journal mode", journal}, {"Encoding", setting("encoding")},
        {"Page size", setting("page_size").empty() ? "" : Figures::bytes(std::atof(setting("page_size").c_str()))},
        {"Auto-vacuum", SqliteSpace::autoVacuumName(std::atoll(setting("auto_vacuum").c_str()))},
        {"Application ID", setting("application_id") == "0" ? "" : setting("application_id")}, {"User version", setting("user_version")},
        {"Virtual tables", reading.virtualTables.empty() ? "" : std::to_string(reading.virtualTables.size()) +
            (unreadable > 0 ? " (" + std::to_string(unreadable) + " this build can't read)" : "")},
        {"Quick check", reading.quickCheck == std::vector<std::string>{"ok"} ? "No problems" : std::to_string(reading.quickCheck.size()) + " problems"},
        {"Foreign keys", reading.foreignKeyProblems.empty() ? "Every reference has its parent row" : std::to_string(reading.foreignKeyProblems.size()) + " rows without a parent"}});
    // One chip per feature: green when compiled in, grey when not.
    Figure figure{0, 0, {}};
    constexpr double chipWidth = 205, chipHeight = 46;
    const auto& list = features();
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& feature = list[i];
        const bool blocked = feature.name == "Loading extensions", on = has(reading, feature) && !blocked;
        const double x = i % 4 * (chipWidth + 10), y = i / 4 * (chipHeight + 10);
        const std::string state = blocked ? "blocked in DB Cowboy" : on ? "compiled in" : "not in this build";
        const auto tip = feature.name + ": " + state + ". " + feature.purpose + ".";
        figure.marks.push_back({"Rect", x, y, chipWidth, chipHeight, on ? Figures::series(0) : "track", "", "", tip});
        figure.marks.push_back({"Text", x + 10, y + 7, chipWidth - 20, 0, on ? "on" : "ink", feature.name, "", tip, 12.5, true});
        figure.marks.push_back({"Text", x + 10, y + 25, chipWidth - 20, 0, on ? "on" : "muted", state, "", tip, 11});
    }
    figure.width = 4 * (chipWidth + 10);
    figure.height = (list.size() + 3) / 4 * (chipHeight + 10);
    result.figure = std::move(figure);
    result.caption = "What this SQLite build can do. Loading extensions stays blocked in DB Cowboy, because an extension runs native code from a file; the features compiled in are what's available.";
    auto settings = Figures::table({"Setting", "Value"});
    for (const auto& [name, value] : reading.settings) Figures::addRow(settings, {name, value});
    auto tables = Figures::table({"Table", "Module", "Readable here"});
    for (const auto& t : reading.virtualTables) Figures::addRow(tables, {t.name, t.module, readable(reading, t.module)});
    auto problems = Figures::table({"Table", "Row", "Parent table", "Constraint"});
    for (const auto& p : reading.foreignKeyProblems) Figures::addRow(problems, {p.table, p.row, p.parent, p.key});
    auto quick = Figures::table({"Quick check"});
    for (const auto& line : reading.quickCheck) Figures::addRow(quick, {line});
    auto options = Figures::table({"Compile option"});
    for (const auto& option : reading.options) Figures::addRow(options, {option});
    result.sections.push_back({"Settings", "The file's settings, read with PRAGMA.", std::move(settings)});
    result.sections.push_back({"Virtual tables", reading.virtualTables.empty() ? "This file has no virtual tables." : "Virtual tables and whether this build has the module to read them.", std::move(tables)});
    result.sections.push_back({"Foreign keys", reading.foreignKeyProblems.empty() ? "PRAGMA foreign_key_check found every referenced parent row."
        : "Rows whose parent row is missing, from PRAGMA foreign_key_check.", std::move(problems)});
    result.sections.push_back({"Quick check", "PRAGMA quick_check: the structure of every page, without the slower index cross-checks of the full integrity check.", std::move(quick)});
    result.sections.push_back({"Compile options", "Every option this SQLite build was compiled with.", std::move(options)});
    return result;
}
}  // namespace SqliteCapabilities
