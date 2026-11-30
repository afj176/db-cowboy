#pragma once

#include "database.hpp"
#include "extension_guide_data.hpp"

struct ExtensionGuide {
    struct Entry {
        std::string name, title, category, summary, docs, insight;
        bool preload;
    };
    enum class Status { all, installed, ready, absent, visual };
    struct Row {
        ExtensionInfo server;
        const Entry* guide = nullptr;
        std::string title() const { return guide ? guide->title : server.name; }
        std::string category() const { return guide ? guide->category : "Other"; }
        std::string summary() const { return guide ? guide->summary : server.description; }
        bool installed() const { return !server.installed.empty(); }
        bool available() const { return !server.available.empty(); }
        bool visual() const { return (guide && !guide->insight.empty()) || server.name == "vectorscale"; }
        bool outdated() const { return installed() && available() && server.installed != server.available; }
        std::string label(bool online) const {
            if (!online) return "Guide";
            if (outdated()) return "Update available";
            if (installed()) return "Installed " + server.installed;
            return available() ? "Ready to install" : "Not on this server";
        }
    };

    static const std::vector<Entry>& entries() {
        static const auto result = [] {
            std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
            if (!json_parser_load_from_data(parser.get(), extensionGuideJson, -1, nullptr))
                throw std::runtime_error("The PostgreSQL extension guide could not be read.");
            auto values = json_node_get_array(json_parser_get_root(parser.get()));
            std::vector<Entry> result;
            for (guint index = 0; index < json_array_get_length(values); ++index) {
                auto row = json_array_get_object_element(values, index);
                auto text = [&](const char* key) { return json_object_get_string_member(row, key); };
                result.push_back({text("name"), text("title"), text("category"), text("summary"), text("docs"),
                    text("insight"), json_object_get_boolean_member(row, "preload") != 0});
            }
            return result;
        }();
        return result;
    }

    static std::vector<Row> catalogue(const std::vector<ExtensionInfo>& server) {
        std::map<std::string, ExtensionInfo> available;
        for (const auto& item : server) available.emplace(item.name, item);
        std::vector<Row> result;
        for (const auto& entry : entries()) {
            const auto found = available.find(entry.name);
            if (found == available.end()) result.push_back({{entry.name, {}, {}, {}, {}, {}}, &entry});
            else {
                result.push_back({std::move(found->second), &entry});
                available.erase(found);
            }
        }
        for (auto& [name, item] : available) result.push_back({std::move(item)});
        std::stable_sort(result.begin(), result.end(), [](const Row& a, const Row& b) {
            return std::pair{a.installed(), a.available()} > std::pair{b.installed(), b.available()};
        });
        return result;
    }

    static bool matches(const Row& row, const std::string& foldedText, const std::string& category, Status status, bool online) {
        if (!category.empty() && row.category() != category) return false;
        if (!foldedText.empty()) {
            const auto fields = {row.server.name, row.title(), row.category(), row.summary()};
            if (!std::ranges::any_of(fields, [&](const auto& field) {
                std::unique_ptr<char, decltype(&g_free)> folded(g_utf8_casefold(field.c_str(), -1), g_free);
                return std::string_view(folded.get()).find(foldedText) != std::string_view::npos;
            })) return false;
        }
        switch (status) {
            case Status::all: return true;
            case Status::visual: return row.visual();
            case Status::installed: return online && row.installed();
            case Status::ready: return online && row.available() && !row.installed();
            case Status::absent: return online && !row.available() && !row.installed();
        }
        return false;
    }
};
