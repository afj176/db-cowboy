#pragma once

#include "figures.hpp"

#include <regex>
#include <set>
#include <string>
#include <vector>

// Triggers and views in a SQLite file (README, SQLite triggers and views): each trigger with its timing, event, table
// and body, read from its CREATE TRIGGER statement; each view with its definition and the tables it reads, which SQLite
// reports through the authorizer while it prepares a SELECT from the view (nothing is run).
namespace SqliteTriggers {
struct Trigger {
    std::string name, table, timing, event, columns;
    bool forEachRow = false;
    std::string when, body;
    std::vector<std::string> writes;
    std::string sql;
};

// A view, the tables it reads and the views it reads them through; problem when SQLite couldn't prepare it.
struct View {
    std::string name, sql, select;
    std::vector<std::string> reads, through;
    std::string problem;
};

struct Reading {
    std::vector<Trigger> triggers;
    std::vector<View> views;
    std::vector<std::string> tables;
};

inline const std::string namePattern = R"((?:"(?:[^"]|"")*"|\[[^\]]*\]|`[^`]*`|'(?:[^']|'')*'|[^\s.(;]+))";
inline const std::string qualified = namePattern + R"((?:\s*\.\s*)" + namePattern + ")?";

inline std::string collapse(const std::string& text) {
    static const std::regex spaces(R"(\s+)");
    return std::regex_replace(text, spaces, " ");
}

inline std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
    return first == std::string::npos ? "" : text.substr(first, last - first + 1);
}

inline std::string upper(std::string text) {
    for (auto& ch : text) ch = static_cast<char>(g_ascii_toupper(ch));
    return text;
}

// A name without its quotes; a schema-qualified name keeps only the last part.
inline std::string unquote(const std::string& name) {
    static const std::regex part(namePattern);
    const auto text = trim(name);
    std::string last = text;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), part); it != std::sregex_iterator(); ++it) last = it->str();
    if (last.size() >= 2 && (last[0] == '"' || last[0] == '`' || last[0] == '\'') && last.back() == last[0]) {
        const char q = last[0];
        std::string out;
        for (size_t i = 1; i + 1 < last.size(); ++i) { out += last[i]; if (last[i] == q && i + 2 < last.size() && last[i + 1] == q) ++i; }
        return out;
    }
    if (last.size() >= 2 && last[0] == '[') return last.substr(1, last.size() - 2);
    return last;
}

// Reads a CREATE TRIGGER statement. When it can't be read, the body is the whole statement.
inline Trigger parseTrigger(const std::string& name, const std::string& table, const std::string& sql) {
    static const std::regex pattern(
        R"(^\s*CREATE\s+(?:TEMP(?:ORARY)?\s+)?TRIGGER\s+(?:IF\s+NOT\s+EXISTS\s+)?)" + qualified + R"(\s+)" +
        R"((?:(BEFORE|AFTER|INSTEAD\s+OF)\s+)?(DELETE|INSERT|UPDATE)(?:\s+OF\s+([\s\S]*?))?\s+ON\s+()" + qualified + R"()\s*)" +
        R"((FOR\s+EACH\s+ROW\s*)?(?:WHEN\s+([\s\S]*?)\s*)?\bBEGIN\b([\s\S]*)\bEND\s*;?\s*$)", std::regex::icase);
    static const std::regex write(R"(\b(?:INSERT\s+(?:OR\s+\w+\s+)?INTO|REPLACE\s+INTO|UPDATE(?:\s+OR\s+\w+)?|DELETE\s+FROM)\s+()" + qualified + ")", std::regex::icase);
    std::smatch match;
    // std::regex recurses per character, so very long statements are listed whole rather than parsed.
    if (sql.size() > 16000 || !std::regex_search(sql, match, pattern)) return {name, table, "", "", "", false, "", trim(sql), {}, sql};
    Trigger trigger{name, table, match[1].matched ? collapse(upper(match[1].str())) : "BEFORE", upper(match[2].str()),
        match[3].matched ? collapse(trim(match[3].str())) : "", match[5].matched, match[6].matched ? trim(match[6].str()) : "",
        trim(match[7].str()), {}, sql};
    std::set<std::string> seen;
    for (auto it = std::sregex_iterator(trigger.body.begin(), trigger.body.end(), write); it != std::sregex_iterator(); ++it) {
        const auto target = unquote((*it)[1].str());
        if (seen.insert(upper(target)).second) trigger.writes.push_back(target);
    }
    return trigger;
}

// The SELECT a view stands for: everything after the first AS in its CREATE VIEW statement.
inline std::string viewSelect(const std::string& sql) {
    static const std::regex as(R"(\bAS\b)", std::regex::icase);
    std::smatch match;
    return std::regex_search(sql, match, as) ? trim(match.suffix().str()) : sql;
}

// Tables, views and triggers as a graph: a view points at what it reads, a trigger at its table and the tables its body writes.
inline Figure graph(const Reading& reading, double width, double height) {
    std::vector<Figures::GraphNode> nodes;
    std::vector<Figures::GraphEdge> edges;
    std::set<std::string> names;
    auto node = [&](const std::string& id, const std::string& label, int group) { if (names.insert(id).second) nodes.push_back({id, label, group}); };
    for (const auto& v : reading.views) {
        node(v.name, v.name, 1);
        for (const auto& t : v.through) { node(t, t, 1); edges.push_back({v.name, t, v.name + " reads " + t}); }
        for (const auto& t : v.reads) { node(t, t, 0); edges.push_back({v.name, t, v.name + " reads " + t}); }
    }
    for (const auto& t : reading.triggers) {
        node("trigger:" + t.name, t.name, 2);
        node(t.table, t.table, std::ranges::any_of(reading.views, [&](const View& v) { return v.name == t.table; }) ? 1 : 0);
        edges.push_back({"trigger:" + t.name, t.table, trim(t.name + ": " + t.timing + " " + t.event + " on " + t.table)});
        for (const auto& w : t.writes) { node(w, w, 0); edges.push_back({"trigger:" + t.name, w, t.name + " writes " + w}); }
    }
    if (nodes.empty()) return {width, 40, {{"Text", 12, 12, 0, 0, "muted", "This file has no triggers or views."}}};
    return Figures::graph(nodes, edges, width, height);
}

inline std::string joined(const std::vector<std::string>& items) {
    std::string text;
    for (const auto& item : items) text += (text.empty() ? "" : ", ") + item;
    return text;
}

inline InsightReport report(const Reading& reading) {
    auto count = [&](const char* timing) { return std::ranges::count(reading.triggers, std::string(timing), &Trigger::timing); };
    const auto broken = std::ranges::count_if(reading.views, [](const View& v) { return !v.problem.empty(); });
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Triggers", std::to_string(reading.triggers.size())},
        {"Views", std::to_string(reading.views.size())},
        {"BEFORE / AFTER / INSTEAD OF", reading.triggers.empty() ? "" :
            std::to_string(count("BEFORE")) + " / " + std::to_string(count("AFTER")) + " / " + std::to_string(count("INSTEAD OF"))},
        {"Views SQLite couldn't prepare", broken > 0 ? std::to_string(broken) : ""}});
    auto triggers = Figures::table({"Trigger", "Timing", "Event", "Table", "For each row", "When", "Writes", "Body"});
    for (const auto& t : reading.triggers)
        Figures::addRow(triggers, {t.name, t.timing, t.event + (t.columns.empty() ? "" : " OF " + t.columns), t.table, t.forEachRow ? "Yes" : "Implied",
            t.when, joined(t.writes), collapse(t.body)});
    auto views = Figures::table({"View", "Reads tables", "Through views", "Definition", "Problem"});
    for (const auto& v : reading.views) Figures::addRow(views, {v.name, joined(v.reads), joined(v.through), collapse(v.select), v.problem});
    result.figure = graph(reading, 860, 300);
    result.caption = reading.triggers.empty() && reading.views.empty() ? "" :
        "Tables are green, views blue and triggers orange. A view points at the tables it reads; a trigger at the table it fires on and any tables its body writes.";
    result.sections.push_back({"Triggers", reading.triggers.empty() ? "This file has no triggers." :
        "Each trigger's timing (BEFORE unless it says otherwise), the event and table that fire it, its WHEN condition and its body. SQLite triggers always run for each row.", std::move(triggers)});
    result.sections.push_back({"Views", reading.views.empty() ? "This file has no views." :
        "Each view's SELECT and the tables it reads, as SQLite reported them while preparing a read of the view.", std::move(views)});
    return result;
}
}  // namespace SqliteTriggers
