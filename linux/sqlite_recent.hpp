#pragma once

#include "figures.hpp"

#include <glib.h>
#include <json-glib/json-glib.h>

#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// Recent SQLite files (README, SQLite recent files), kept in sqlite-recent.json in DB Cowboy's local settings and
// nowhere else: the newest first, one entry per file, at most twelve, each with its size when opened and when.
// Saved connections stay separate; a recent file that is also saved shows its saved name.
namespace SqliteRecent {
constexpr const char* file = "sqlite-recent.json";
constexpr size_t kept = 12;

struct RecentFile {
    std::string path;
    long long bytes = 0;
    // Microseconds since the epoch, as g_get_real_time gives them.
    gint64 opened = 0;
    bool operator==(const RecentFile&) const = default;
};

// The list with this file first; an earlier entry for the same path is replaced.
inline std::vector<RecentFile> add(const std::vector<RecentFile>& list, const std::string& path, long long bytes, gint64 opened) {
    std::vector<RecentFile> result{{path, bytes, opened}};
    for (const auto& item : list) if (item.path != path) result.push_back(item);
    std::ranges::stable_sort(result, std::greater{}, &RecentFile::opened);
    if (result.size() > kept) result.resize(kept);
    return result;
}

// "orders.db · 1.2 MB · today 14:05", with the saved name in front of the file name when it has one.
inline std::string label(const RecentFile& file, gint64 now, const std::string& savedName = {}) {
    using Time = std::unique_ptr<GDateTime, decltype(&g_date_time_unref)>;
    Time at(g_date_time_new_from_unix_local(file.opened / G_USEC_PER_SEC), g_date_time_unref), today(g_date_time_new_from_unix_local(now / G_USEC_PER_SEC), g_date_time_unref);
    auto format = [](GDateTime* time, const char* pattern) {
        std::unique_ptr<char, decltype(&g_free)> text(g_date_time_format(time, pattern), g_free);
        return std::string(text ? text.get() : "");
    };
    const auto day = format(at.get(), "%Y-%m-%d");
    Time yesterday(g_date_time_add_days(today.get(), -1), g_date_time_unref);
    const auto when = day == format(today.get(), "%Y-%m-%d") ? "today " + format(at.get(), "%H:%M")
        : day == format(yesterday.get(), "%Y-%m-%d") ? "yesterday " + format(at.get(), "%H:%M")
        : g_date_time_get_year(at.get()) == g_date_time_get_year(today.get()) ? format(at.get(), "%b %-d") : format(at.get(), "%b %-d, %Y");
    const auto name = std::filesystem::path(file.path).filename().string();
    return (savedName.empty() || savedName == name ? name : savedName + " (" + name + ")") + " · " + Figures::bytes(static_cast<double>(file.bytes)) + " · " + when;
}

// The file to open from a drop: the first dropped path that is a file, or empty when none is.
inline std::string dropped(const std::vector<std::string>& paths) {
    for (const auto& path : paths) {
        std::error_code error;
        if (!path.empty() && std::filesystem::is_regular_file(path, error)) return path;
    }
    return {};
}

inline std::string toJson(const std::vector<RecentFile>& list) {
    std::unique_ptr<JsonBuilder, decltype(&g_object_unref)> builder(json_builder_new(), g_object_unref);
    auto b = builder.get();
    json_builder_begin_array(b);
    for (const auto& item : list) {
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "path");
        json_builder_add_string_value(b, item.path.c_str());
        json_builder_set_member_name(b, "bytes");
        json_builder_add_int_value(b, item.bytes);
        json_builder_set_member_name(b, "opened");
        json_builder_add_int_value(b, item.opened);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    std::unique_ptr<JsonGenerator, decltype(&g_object_unref)> generator(json_generator_new(), g_object_unref);
    std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(json_builder_get_root(b), json_node_unref);
    json_generator_set_root(generator.get(), root.get());
    json_generator_set_pretty(generator.get(), true);
    std::unique_ptr<char, decltype(&g_free)> text(json_generator_to_data(generator.get(), nullptr), g_free);
    return std::string(text.get()) + "\n";
}

// Throws when the text isn't a recent-files list, so a damaged file is never replaced by an empty one.
inline std::vector<RecentFile> fromJson(const std::string& text) {
    std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
    GError* error = nullptr;
    if (!json_parser_load_from_data(parser.get(), text.data(), static_cast<gssize>(text.size()), &error)) {
        const std::string message = error->message;
        g_error_free(error);
        throw std::runtime_error(message);
    }
    auto root = json_parser_get_root(parser.get());
    if (!root || !JSON_NODE_HOLDS_ARRAY(root)) throw std::runtime_error("Invalid recent SQLite files.");
    std::vector<RecentFile> list;
    auto array = json_node_get_array(root);
    for (guint i = 0; i < json_array_get_length(array); ++i) {
        auto node = json_array_get_element(array, i);
        if (!JSON_NODE_HOLDS_OBJECT(node)) throw std::runtime_error("Invalid recent SQLite file.");
        auto item = json_node_get_object(node);
        auto path = json_object_get_member(item, "path");
        if (!path || json_node_get_value_type(path) != G_TYPE_STRING) throw std::runtime_error("Invalid recent SQLite file.");
        auto number = [item](const char* name) -> gint64 {
            auto member = json_object_get_member(item, name);
            return member && json_node_get_value_type(member) == G_TYPE_INT64 ? json_node_get_int(member) : 0;
        };
        list.push_back({json_node_get_string(path), number("bytes"), number("opened")});
    }
    return list;
}
}  // namespace SqliteRecent
