#pragma once

#include "figures.hpp"

#include <cmath>
#include <string>
#include <tuple>
#include <vector>

// R*Tree tables in a SQLite file (README, SQLite R*Tree): virtual tables made with USING rtree or rtree_i32, their
// dimensions read from the CREATE statement, and their entries drawn as boxes on two of the dimensions so coverage and
// overlap show. Reading the entries needs R*Tree compiled into this SQLite build; the definitions don't.
namespace SqliteRtree {
// A table: its id column, one min and max column per dimension, and auxiliary (+) columns.
struct Table {
    std::string name, module, id;
    std::vector<std::pair<std::string, std::string>> dimensions;
    std::vector<std::string> auxiliary;
    long long rows = -1;
    std::string problem;
};

struct Entry { long long id = 0; std::vector<double> min, max; };

struct Reading {
    bool compiled = false;
    std::vector<Table> tables;
    std::optional<Table> chosen;
    int x = 0, y = 1;
    std::vector<Entry> entries;
    bool truncated = false;
};

constexpr int entryLimit = 500;

inline std::string trimmed(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
    return first == std::string::npos ? "" : text.substr(first, last - first + 1);
}

// The arguments inside USING rtree(…), split at the top-level commas.
inline std::vector<std::string> arguments(const std::string& sql) {
    std::vector<std::string> result;
    std::string upper = sql;
    for (auto& ch : upper) ch = static_cast<char>(g_ascii_toupper(ch));
    const auto using_ = upper.find("USING");
    const auto start = sql.find('(', using_ == std::string::npos ? 0 : using_);
    if (start == std::string::npos) return result;
    int depth = 0;
    size_t from = start + 1;
    char quote = 0;
    for (size_t i = start + 1; i < sql.size(); ++i) {
        const char c = sql[i];
        if (quote) { if (c == quote) quote = 0; continue; }
        if (c == '"' || c == '\'' || c == '`') quote = c;
        else if (c == '[') quote = ']';
        else if (c == '(') ++depth;
        else if (c == ')' && depth-- == 0) { result.push_back(trimmed(sql.substr(from, i - from))); return result; }
        else if (c == ',' && depth == 0) { result.push_back(trimmed(sql.substr(from, i - from))); from = i + 1; }
    }
    return result;
}

// A column name without its quotes.
inline std::string unquote(std::string name) {
    name = trimmed(name);
    if (name.size() >= 2 && (name[0] == '"' || name[0] == '`' || name[0] == '\'') && name.back() == name[0]) {
        const char q = name[0];
        std::string out;
        for (size_t i = 1; i + 1 < name.size(); ++i) { out += name[i]; if (name[i] == q && i + 2 < name.size() && name[i + 1] == q) ++i; }
        return out;
    }
    if (name.size() >= 2 && name[0] == '[' && name.back() == ']') return name.substr(1, name.size() - 2);
    const auto end = name.find_first_of(" \t\r\n");
    return end == std::string::npos ? name : name.substr(0, end);
}

// Reads a table's columns from its CREATE VIRTUAL TABLE statement.
inline Table parse(const std::string& name, const std::string& module, const std::string& sql) {
    std::vector<std::string> plain, auxiliary;
    for (const auto& argument : arguments(sql)) {
        if (argument.starts_with('+')) auxiliary.push_back(unquote(argument.substr(1)));
        else plain.push_back(unquote(argument));
    }
    Table table{name, module, plain.empty() ? "id" : plain.front(), {}, auxiliary, -1, ""};
    for (size_t i = 1; i + 1 < plain.size(); i += 2) table.dimensions.emplace_back(plain[i], plain[i + 1]);
    if (plain.size() < 3 || plain.size() % 2 == 0) table.problem = "The definition doesn't have an id and min and max pairs.";
    return table;
}

inline std::string number(double value) {
    const bool whole = std::fabs(value) >= 1000 || value == std::floor(value);
    auto text = Figures::format(whole ? "%.2f" : "%.4f", value);
    while (text.find('.') != std::string::npos && (text.back() == '0' || text.back() == '.')) {
        const bool dot = text.back() == '.';
        text.pop_back();
        if (dot) break;
    }
    return text == "-0" ? "0" : text;
}

// The span of each axis over all entries, widened a little when every entry has the same value.
inline std::pair<double, double> span(const std::vector<Entry>& entries, int axis) {
    double a = entries.front().min[axis], b = entries.front().max[axis];
    for (const auto& e : entries) { a = std::min(a, e.min[axis]); b = std::max(b, e.max[axis]); }
    if (b - a <= 0) { const double pad = std::fabs(a) > 0 ? std::fabs(a) * .05 : 1; a -= pad; b += pad; }
    return {a, b};
}

// On the two drawn dimensions: pairs of entries whose boxes overlap, the share of the bounding box the boxes cover,
// and the share of that covered area where two or more boxes overlap (counted on a 200 × 200 grid).
inline std::tuple<long long, double, double> overlap(const std::vector<Entry>& entries, int x, int y) {
    if (entries.empty()) return {0, 0, 0};
    long long pairs = 0;
    for (size_t i = 0; i < entries.size(); ++i)
        for (size_t j = i + 1; j < entries.size(); ++j) {
            const auto& a = entries[i];
            const auto& b = entries[j];
            if (a.min[x] < b.max[x] && b.min[x] < a.max[x] && a.min[y] < b.max[y] && b.min[y] < a.max[y]) ++pairs;
        }
    constexpr int cells = 200;
    const auto [x0, x1] = span(entries, x);
    const auto [y0, y1] = span(entries, y);
    std::vector<unsigned char> count(cells * cells, 0);
    auto cell = [](double value, double low, double high) {
        return std::clamp(static_cast<int>(std::floor((value - low) / (high - low) * cells)), 0, cells - 1);
    };
    for (const auto& e : entries) {
        // A cell counts when its centre lies inside the box.
        const int ax = cell(e.min[x], x0, x1), bx = cell(e.max[x], x0, x1), ay = cell(e.min[y], y0, y1), by = cell(e.max[y], y0, y1);
        for (int i = ax; i <= bx; ++i) {
            const double cx = x0 + (i + .5) / cells * (x1 - x0);
            if (cx < e.min[x] || cx > e.max[x]) continue;
            for (int j = ay; j <= by; ++j) {
                const double cy = y0 + (j + .5) / cells * (y1 - y0);
                auto& c = count[static_cast<size_t>(i) * cells + j];
                if (cy >= e.min[y] && cy <= e.max[y] && c < 2) ++c;
            }
        }
    }
    long long covered = 0, overlapped = 0;
    for (auto c : count) { if (c > 0) ++covered; if (c > 1) ++overlapped; }
    return {pairs, static_cast<double>(covered) / (cells * cells), covered > 0 ? static_cast<double>(overlapped) / covered : 0};
}

// The entries as boxes on dimensions x and y (an entry of a one-dimensional table gets its own row): each box filled
// lightly, the parts where boxes overlap filled copper, and every box outlined, so coverage and overlap show.
inline Figure boxes(const std::vector<Entry>& entries, const Table& table, int x, int y, double width, double height) {
    if (entries.empty()) return {width, 40, {{"Text", 12, 12, 0, 0, "muted", "This R*Tree table has no entries."}}};
    Figure figure{width, height, {}};
    const bool single = table.dimensions.size() == 1;
    const int yAxis = single ? 1 : y;
    auto low = [&](const Entry& e, int axis, size_t index) { return single && axis == 1 ? static_cast<double>(index) : e.min[axis]; };
    auto high = [&](const Entry& e, int axis, size_t index) { return single && axis == 1 ? static_cast<double>(index) + .7 : e.max[axis]; };
    double x0 = low(entries[0], x, 0), x1 = high(entries[0], x, 0), y0 = low(entries[0], yAxis, 0), y1 = high(entries[0], yAxis, 0);
    for (size_t i = 0; i < entries.size(); ++i) {
        x0 = std::min(x0, low(entries[i], x, i)); x1 = std::max(x1, high(entries[i], x, i));
        y0 = std::min(y0, low(entries[i], yAxis, i)); y1 = std::max(y1, high(entries[i], yAxis, i));
    }
    if (x1 - x0 <= 0) { x0 -= 1; x1 += 1; }
    if (y1 - y0 <= 0) { y0 -= 1; y1 += 1; }
    constexpr double left = 70, top = 8, bottom = 26, right = 12;
    const double plotWidth = width - left - right, plotHeight = height - top - bottom;
    auto px = [&](double v) { return left + (v - x0) / (x1 - x0) * plotWidth; };
    auto py = [&](double v) { return top + plotHeight - (v - y0) / (y1 - y0) * plotHeight; };
    struct Box { double x, y, w, h; };
    auto box = [&](const Entry& e, size_t i) {
        const double ax = px(low(e, x, i)), bx = px(high(e, x, i)), ay = py(high(e, yAxis, i)), by = py(low(e, yAxis, i));
        const double w = std::max(3.0, bx - ax), h = std::max(3.0, by - ay);
        return Box{std::min(ax, left + plotWidth - w), std::min(ay, top + plotHeight - h), w, h};
    };
    figure.marks.push_back({"Rect", left, top, plotWidth, plotHeight, "track"});
    auto tip = [&](const Entry& e) {
        std::string text = "id " + std::to_string(e.id);
        for (size_t k = 0; k < table.dimensions.size(); ++k)
            text += " · " + table.dimensions[k].first + "–" + table.dimensions[k].second + " " + number(e.min[k]) + " to " + number(e.max[k]);
        return text;
    };
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto b = box(entries[i], i);
        figure.marks.push_back({"Rect", b.x, b.y, b.w, b.h, "soft", "", std::to_string(entries[i].id), tip(entries[i])});
    }
    // Overlaps, at most 400 of them, drawn over the fills.
    int drawn = 0;
    for (size_t i = 0; i < entries.size() && drawn < 400; ++i)
        for (size_t j = i + 1; j < entries.size() && drawn < 400; ++j) {
            const auto a = box(entries[i], i), c = box(entries[j], j);
            const auto text = "ids " + std::to_string(entries[i].id) + " and " + std::to_string(entries[j].id) + " overlap";
            const double ox = std::max(a.x, c.x), ow = std::min(a.x + a.w, c.x + c.w) - ox;
            if (single) {
                // Ranges on their own rows: mark the shared stretch on both rows.
                if (entries[i].min[x] >= entries[j].max[x] || entries[j].min[x] >= entries[i].max[x] || ow <= 0) continue;
                figure.marks.push_back({"Rect", ox, a.y, ow, a.h, "accent", "", "", text});
                figure.marks.push_back({"Rect", ox, c.y, ow, c.h, "accent", "", "", text});
                ++drawn;
                continue;
            }
            const double oy = std::max(a.y, c.y), oh = std::min(a.y + a.h, c.y + c.h) - oy;
            if (ow <= 0 || oh <= 0) continue;
            figure.marks.push_back({"Rect", ox, oy, ow, oh, "accent", "", "", text});
            ++drawn;
        }
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto b = box(entries[i], i);
        const auto r = Figures::series(static_cast<int>(std::llabs(entries[i].id) % 6));
        figure.marks.push_back({"Line", b.x, b.y, b.w, 0, r});
        figure.marks.push_back({"Line", b.x, b.y + b.h, b.w, 0, r});
        figure.marks.push_back({"Line", b.x, b.y, 0, b.h, r});
        figure.marks.push_back({"Line", b.x + b.w, b.y, 0, b.h, r});
    }
    const auto& across = table.dimensions[x];
    figure.marks.push_back({"Text", left, top + plotHeight + 6, 120, 0, "muted", number(x0), "", "", 11});
    figure.marks.push_back({"Text", left + plotWidth - 120, top + plotHeight + 6, 120, 0, "muted", number(x1), "", "", 11});
    figure.marks.push_back({"Label", left + plotWidth / 2 - 150, top + plotHeight + 6, 300, 0, "ink", across.first + " – " + across.second, "", "", 11});
    figure.marks.push_back({"Text", 0, top, left - 6, 0, "muted", single ? "" : number(y1), "", "", 11});
    figure.marks.push_back({"Text", 0, top + plotHeight - 14, left - 6, 0, "muted", single ? "" : number(y0), "", "", 11});
    figure.marks.push_back({"Text", 0, top + plotHeight / 2 - 7, left - 6, 0, "ink",
        single ? "entries" : table.dimensions[y].first + "–" + table.dimensions[y].second, "", "", 11});
    return figure;
}

inline InsightReport report(const Reading& reading) {
    const auto& chosen = reading.chosen;
    std::optional<std::tuple<long long, double, double>> measured;
    if (chosen && !reading.entries.empty() && chosen->dimensions.size() >= 2) measured = overlap(reading.entries, reading.x, reading.y);
    InsightReport result;
    std::string drawnOn;
    if (chosen && chosen->dimensions.size() >= 2)
        drawnOn = chosen->dimensions[reading.x].first + "–" + chosen->dimensions[reading.x].second + " across, " +
            chosen->dimensions[reading.y].first + "–" + chosen->dimensions[reading.y].second + " up";
    std::string coverage;
    if (measured) {
        const auto [pairs, covered, overlapped] = *measured;
        coverage = Figures::percent(covered) + " of the bounding box" + (covered > 0 ? ", " + Figures::percent(overlapped) + " of that overlapped" : "");
    }
    result.facts = ServerFacts::kept({
        {"R*Tree tables", std::to_string(reading.tables.size())},
        {"R*Tree in this build", reading.compiled ? "Yes" : "No"},
        {"Shown", chosen ? chosen->name : ""},
        {"Dimensions", chosen ? std::to_string(chosen->dimensions.size()) + (chosen->module == "rtree_i32" ? " (32-bit integers)" : " (32-bit floats)") : ""},
        {"Drawn on", drawnOn},
        {"Entries", !chosen || chosen->rows < 0 ? "" : std::to_string(chosen->rows) + (reading.truncated ? " (the first " + std::to_string(entryLimit) + " drawn)" : "")},
        {"Overlapping pairs", measured ? std::to_string(std::get<0>(*measured)) : ""},
        {"Coverage", coverage}});
    auto tables = Figures::table({"Table", "Module", "Dimensions", "Columns", "Auxiliary columns", "Entries", "Note"});
    for (const auto& t : reading.tables) {
        std::string columns = t.id, auxiliary;
        for (const auto& [lo, hi] : t.dimensions) columns += ", " + lo + ", " + hi;
        for (const auto& a : t.auxiliary) auxiliary += (auxiliary.empty() ? "" : ", ") + a;
        Figures::addRow(tables, {t.name, t.module, std::to_string(t.dimensions.size()), columns, auxiliary, t.rows < 0 ? "" : std::to_string(t.rows), t.problem});
    }
    std::vector<std::string> heads{"Id"};
    if (chosen) for (const auto& [lo, hi] : chosen->dimensions) { heads.push_back(lo); heads.push_back(hi); }
    auto entries = Figures::table(heads);
    for (const auto& e : reading.entries) {
        std::vector<std::string> row{std::to_string(e.id)};
        for (size_t k = 0; k < e.min.size(); ++k) { row.push_back(number(e.min[k])); row.push_back(number(e.max[k])); }
        Figures::addRow(entries, std::move(row));
    }
    result.caption = reading.tables.empty() ? "This file has no R*Tree tables. They are made with CREATE VIRTUAL TABLE … USING rtree(id, minX, maxX, minY, maxY)."
        : !reading.compiled ? "This SQLite build has no R*Tree module, so the entries can't be read here. The definitions are listed."
        : !chosen ? "Choose an R*Tree table."
        : !chosen->problem.empty() ? chosen->problem
        : chosen->dimensions.size() == 1 ? "Each entry is a range on its own row. Where ranges overlap the boxes are copper."
        : std::string("Each entry is a box on the two dimensions drawn. Light fill shows what the boxes cover; copper shows where two or more overlap.") +
            (chosen->dimensions.size() > 2 ? " Choose other dimensions to see the rest." : "");
    if (chosen && reading.compiled && chosen->problem.empty()) result.figure = boxes(reading.entries, *chosen, reading.x, reading.y, 860, 320);
    result.sections.push_back({"Entries", !chosen ? "Choose an R*Tree table." : "Entries in id order, the first " + std::to_string(entryLimit) +
        " at most. R*Tree keeps 32-bit values, so stored bounds can be slightly wider than what was inserted.", std::move(entries)});
    result.sections.push_back({"R*Tree tables", "R*Tree tables and their columns, from their CREATE VIRTUAL TABLE statements.", std::move(tables)});
    return result;
}
}  // namespace SqliteRtree
