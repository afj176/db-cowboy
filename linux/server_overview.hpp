#pragma once

#include "database.hpp"

#include <glib.h>

#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// What a server says about itself and what is running on it, the same shape for every engine (README, Server view):
// a short list of facts, and a table of current activity with a note on what it covers or why it is unavailable.
struct ServerFact { std::string name, value; };

struct ServerOverview {
    std::vector<ServerFact> facts;
    Result activity;
    std::string note;
};

namespace ServerFacts {
// Keeps facts that have a value, in order.
inline std::vector<ServerFact> kept(std::initializer_list<std::pair<const char*, std::string>> facts) {
    std::vector<ServerFact> result;
    for (const auto& [name, value] : facts)
        if (value.find_first_not_of(' ') != std::string::npos) result.push_back({name, value});
    return result;
}

inline std::optional<double> number(const std::string& text) {
    if (text.empty()) return std::nullopt;
    char* end = nullptr;
    const auto value = g_ascii_strtod(text.c_str(), &end);
    return end && *end == '\0' && std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
}

// "3 days 4 h", "5 h 12 min" or "42 s" from a count of seconds.
inline std::string uptime(std::optional<double> seconds) {
    if (!seconds || *seconds < 0) return "";
    const auto total = static_cast<long long>(*seconds);
    const auto days = total / 86400, hours = total % 86400 / 3600, minutes = total % 3600 / 60;
    if (days > 0) return std::to_string(days) + " days " + std::to_string(hours) + " h";
    if (hours > 0) return std::to_string(hours) + " h " + std::to_string(minutes) + " min";
    if (minutes > 0) return std::to_string(minutes) + " min " + std::to_string(total % 60) + " s";
    return std::to_string(total % 60) + " s";
}

// "97.4%" from hits and misses, or empty when nothing was counted.
inline std::string hitRate(std::optional<double> hits, std::optional<double> misses) {
    if (!hits || !misses || *hits + *misses <= 0) return "";
    std::unique_ptr<char, decltype(&g_free)> text(g_strdup_printf("%.1f%%", *hits / (*hits + *misses) * 100), g_free);
    return text.get();
}

// Reads Redis INFO into its name and value pairs.
inline std::map<std::string, std::string> parseInfo(const std::string& text) {
    std::map<std::string, std::string> values;
    size_t start = 0;
    while (start < text.size()) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        auto line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto colon = line.find(':');
        if (!line.empty() && line[0] != '#' && colon != std::string::npos && colon > 0) values[line.substr(0, colon)] = line.substr(colon + 1);
        start = end + 1;
    }
    return values;
}

// Reads Redis CLIENT LIST into one row per client.
inline Result parseClients(const std::string& text) {
    Result result;
    result.columns = {"Client", "Address", "Name", "Database", "Seconds idle", "Last command", "User"};
    size_t start = 0;
    while (start < text.size() && result.rows.size() < 200) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        auto line = text.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::map<std::string, std::string> fields;
        size_t at = 0;
        while (at < line.size()) {
            auto space = line.find(' ', at);
            if (space == std::string::npos) space = line.size();
            const auto part = line.substr(at, space - at);
            const auto equals = part.find('=');
            if (equals != std::string::npos) fields.emplace(part.substr(0, equals), part.substr(equals + 1));
            at = space + 1;
        }
        std::vector<std::string> row;
        for (const auto* key : {"id", "addr", "name", "db", "idle", "cmd", "user"}) row.push_back(fields.contains(key) ? fields[key] : "");
        result.rows.push_back(std::move(row));
        result.nullColumns.push_back(std::vector<bool>(result.columns.size(), false));
    }
    return result;
}
}  // namespace ServerFacts
