#pragma once

#include "figures.hpp"

#include <glib.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Search and nearest-neighbour results (README, search and vectors) in the same shape for every engine: a bar per hit
// sized by how close it is, like Vector Lab's neighbour list, the hits as a table, and the engine's own search and
// vector indexes in the sections after them. The engine runs the search; this only lays out what came back.
namespace SearchHits {
// One hit: a label, its score, a snippet with the match marked, and the fields worth showing.
struct Hit {
    std::string label;
    double score = 0;
    std::string snippet;
    std::vector<std::pair<std::string, std::string>> fields;
    std::string key;
};

// A search that ran. lowerIsCloser is true for distances (L2, cosine distance, bm25 in SQLite), false for
// similarities and relevance scores.
struct Search {
    std::string kind, target, query, measure;
    bool lowerIsCloser = false;
    std::vector<Hit> hits;
    double milliseconds = 0;
};

constexpr int defaultLimit = 20;
constexpr size_t maxDimensions = 4096;

// A vector pasted as JSON ([0.1, 0.2]), or numbers separated by commas or spaces. Throws with a plain message when it
// isn't one.
inline std::vector<double> parseVector(const std::string& text) {
    std::string trimmed = text;
    const auto first = trimmed.find_first_not_of(" \t\r\n");
    const auto last = trimmed.find_last_not_of(" \t\r\n");
    trimmed = first == std::string::npos ? "" : trimmed.substr(first, last - first + 1);
    if (trimmed.size() >= 2 && trimmed.front() == '[' && trimmed.back() == ']') trimmed = trimmed.substr(1, trimmed.size() - 2);
    std::vector<std::string> parts;
    std::string part;
    for (const char ch : trimmed) {
        if (ch == ',' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') { if (!part.empty()) parts.push_back(std::move(part)); part.clear(); }
        else part += ch;
    }
    if (!part.empty()) parts.push_back(std::move(part));
    if (parts.empty()) throw std::runtime_error("Paste a vector, such as [0.1, 0.2, 0.3].");
    if (parts.size() > maxDimensions)
        throw std::runtime_error("The vector has " + std::to_string(parts.size()) + " numbers; DB Cowboy searches with at most " + std::to_string(maxDimensions) + ".");
    std::vector<double> values;
    values.reserve(parts.size());
    for (const auto& item : parts) {
        char* end = nullptr;
        const double value = g_ascii_strtod(item.c_str(), &end);
        if (!end || *end != '\0' || !std::isfinite(value)) throw std::runtime_error("“" + item + "” in the vector isn't a number.");
        values.push_back(value);
    }
    return values;
}

// A number as the shortest text that reads back the same, with invariant digits.
inline std::string roundTrip(double value) {
    char buffer[G_ASCII_DTOSTR_BUF_SIZE];
    for (int digits = 1; digits <= 17; ++digits) {
        g_ascii_formatd(buffer, sizeof buffer, ("%." + std::to_string(digits) + "g").c_str(), value);
        if (g_ascii_strtod(buffer, nullptr) == value) return buffer;
    }
    return g_ascii_dtostr(buffer, sizeof buffer, value);
}

// A vector written back as JSON with invariant numbers, for the engines that take it as text.
inline std::string vectorText(const std::vector<double>& values) {
    std::string text = "[";
    for (size_t i = 0; i < values.size(); ++i) text += (i ? "," : "") + roundTrip(values[i]);
    return text + "]";
}

// A vector as little-endian float32 bytes, as Redis Search and vector sets take it.
inline std::string float32(const std::vector<double>& values) {
    std::string bytes(values.size() * 4, '\0');
    for (size_t i = 0; i < values.size(); ++i) {
        const float value = static_cast<float>(values[i]);
        uint32_t bits;
        std::memcpy(&bits, &value, 4);
        for (int b = 0; b < 4; ++b) bytes[i * 4 + b] = static_cast<char>((bits >> (8 * b)) & 0xff);
    }
    return bytes;
}

// A score as shown: whole numbers and large ones grouped with up to three decimals, the rest with up to four.
inline std::string number(double value) {
    const bool whole = value == std::floor(value) && std::abs(value) < 1e15;
    const int decimals = std::abs(value) >= 1000 || whole ? 3 : 4;
    std::string text = Figures::format(("%." + std::to_string(decimals) + "f").c_str(), value);
    if (text.find('.') != std::string::npos) {
        while (text.back() == '0') text.pop_back();
        if (text.back() == '.') text.pop_back();
    }
    if (text == "-0") text = "0";
    if (std::abs(value) >= 1000 || whole) {
        const auto dot = text.find('.');
        auto integer = text.substr(0, dot);
        const auto rest = dot == std::string::npos ? "" : text.substr(dot);
        const bool negative = !integer.empty() && integer[0] == '-';
        if (negative) integer.erase(0, 1);
        for (int i = static_cast<int>(integer.size()) - 3; i > 0; i -= 3) integer.insert(static_cast<size_t>(i), ",");
        text = (negative ? "-" : "") + integer + rest;
    }
    return text;
}

// Each hit's closeness as a share of the bar: the best hit fills it, the rest scale by score (or, for distances, by
// how far they are from the farthest), with a sliver left so every hit shows.
inline double share(const Search& search, double score) {
    if (search.hits.empty()) return 0;
    double best = search.hits[0].score, worst = search.hits[0].score;
    for (const auto& hit : search.hits) {
        best = search.lowerIsCloser ? std::min(best, hit.score) : std::max(best, hit.score);
        worst = search.lowerIsCloser ? std::max(worst, hit.score) : std::min(worst, hit.score);
    }
    if (!search.lowerIsCloser && best > 0 && worst >= 0) return std::max(.04, score / best);
    if (best == worst) return 1;
    return std::max(.04, (score - worst) / (best - worst));
}

// A query or vector shortened for a note.
inline std::string shorten(const std::string& text) {
    std::string flat;
    bool space = false;
    for (const char ch : text) {
        if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') { space = !flat.empty(); continue; }
        if (space) { flat += ' '; space = false; }
        flat += ch;
    }
    if (g_utf8_strlen(flat.c_str(), -1) > 120) flat = flat.substr(0, g_utf8_offset_to_pointer(flat.c_str(), 120) - flat.c_str()) + "…";
    return flat;
}

// Text cut to a number of characters with an ellipsis.
inline std::string clip(const std::string& text, long length) {
    if (!g_utf8_validate(text.c_str(), static_cast<gssize>(text.size()), nullptr)) return text.size() > static_cast<size_t>(length) ? text.substr(0, length) + "…" : text;
    if (g_utf8_strlen(text.c_str(), -1) <= length) return text;
    return text.substr(0, g_utf8_offset_to_pointer(text.c_str(), length) - text.c_str()) + "…";
}

// The report: facts about the engine's indexes, the hits drawn and listed when a search ran, then the engine's index
// sections. note explains an empty or unavailable search.
inline InsightReport report(std::vector<ServerFact> facts, const Search* search, const std::string& note, std::vector<InsightSection> indexSections) {
    InsightReport result;
    result.facts = std::move(facts);
    result.caption = note;
    if (search) {
        std::vector<std::string> columns;
        bool snippets = false;
        for (const auto& hit : search->hits) {
            if (!hit.snippet.empty()) snippets = true;
            for (const auto& [name, value] : hit.fields)
                if (columns.size() < 6 && std::ranges::find(columns, name) == columns.end()) columns.push_back(name);
        }
        std::vector<std::string> headers{"#", "Hit", search->measure};
        if (snippets) headers.push_back("Match");
        headers.insert(headers.end(), columns.begin(), columns.end());
        auto table = Figures::table(headers);
        std::vector<Figures::BarRow> rows;
        for (size_t i = 0; i < search->hits.size(); ++i) {
            const auto& hit = search->hits[i];
            std::vector<std::string> row{std::to_string(i + 1), hit.label, number(hit.score)};
            if (snippets) row.push_back(hit.snippet);
            for (const auto& column : columns) {
                std::string value;
                for (const auto& [name, field] : hit.fields) if (name == column) { value = field; break; }
                row.push_back(value);
            }
            Figures::addRow(table, std::move(row));
            rows.push_back({hit.label, {{share(*search, hit.score), i == 0 ? "accent" : "teal", hit.label + " · " + search->measure + " " + number(hit.score)}},
                number(hit.score), hit.key.empty() ? hit.label : hit.key, ""});
        }
        if (!rows.empty()) result.figure = Figures::bars(rows, 860, 260, 120);
        const std::string closer = search->lowerIsCloser ? "lower is closer" : "higher is closer";
        result.caption = search->hits.empty()
            ? (!note.empty() ? note : "Nothing in " + search->target + " matched.")
            : "The " + std::to_string(search->hits.size()) + " best " + (search->kind == "Vector" ? "neighbours" : "matches") + " in " + search->target +
                " by " + search->measure + " (" + closer + "), in " + Figures::format("%.0f", search->milliseconds) + " ms. The longest bar is the closest." +
                (note.empty() ? "" : " " + note);
        result.sections.push_back({search->kind == "Vector" ? "Neighbours" : "Matches",
            search->hits.empty() ? "Nothing matched." : search->kind + " search for " + shorten(search->query) + ".", std::move(table)});
    }
    for (auto& section : indexSections) result.sections.push_back(std::move(section));
    return result;
}

// Elapsed milliseconds since a g_get_monotonic_time() reading.
inline double since(gint64 start) { return static_cast<double>(g_get_monotonic_time() - start) / 1000.0; }
}  // namespace SearchHits
