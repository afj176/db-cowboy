#pragma once

#include <json-glib/json-glib.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

struct VectorSearchRun {
    std::vector<std::vector<std::string>> rows;
    std::string plan;
    std::set<std::pair<std::string, std::string>> indexes;
    double milliseconds = 0;
    bool approximate = false;

    void parsePlan() {
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), plan.c_str(), plan.size(), nullptr))
            throw std::runtime_error("PostgreSQL returned an unreadable search plan.");
        auto root = json_parser_get_root(parser.get());
        if (!root || !JSON_NODE_HOLDS_ARRAY(root) || json_array_get_length(json_node_get_array(root)) != 1)
            throw std::runtime_error("PostgreSQL returned an unexpected search plan.");
        auto document = json_array_get_object_element(json_node_get_array(root), 0);
        if (!document || !json_object_has_member(document, "Plan") || !json_object_has_member(document, "Execution Time"))
            throw std::runtime_error("The PostgreSQL search plan is missing execution measurements.");
        milliseconds = json_object_get_double_member(document, "Execution Time");
        auto visit = [&](auto&& recurse, JsonObject* node, const std::string& inheritedSchema) -> void {
            if (!node) return;
            auto schema = json_object_has_member(node, "Schema") ? json_object_get_string_member(node, "Schema") : inheritedSchema;
            if (json_object_has_member(node, "Index Name")) indexes.emplace(schema, json_object_get_string_member(node, "Index Name"));
            if (!json_object_has_member(node, "Plans")) return;
            auto plans = json_object_get_array_member(node, "Plans");
            for (guint i = 0; plans && i < json_array_get_length(plans); ++i)
                recurse(recurse, json_array_get_object_element(plans, i), schema);
        };
        visit(visit, json_object_get_object_member(document, "Plan"), "");
    }
};

struct VectorSearchQuality {
    VectorSearchRun planned, exact;
    size_t shared = 0;
};

struct VectorRankChange {
    std::string label;
    size_t left = 0, right = 0;
};

inline std::vector<VectorRankChange> compareVectorRanks(const std::vector<std::vector<std::string>>& left,
                                                        const std::vector<std::vector<std::string>>& right,
                                                        const std::string& anchor) {
    std::vector<VectorRankChange> ranks;
    std::map<std::string, size_t> records;
    size_t rank = 0;
    for (const auto& row : left) {
        if (row[4] == "NULL") throw std::runtime_error("A neighbor has no underlying record key.");
        if (row[4] == anchor || !records.emplace(row[4], ranks.size()).second) continue;
        ranks.push_back({row[0], ++rank, 0});
    }
    rank = 0;
    std::set<std::string> seen;
    for (const auto& row : right) {
        if (row[4] == "NULL") throw std::runtime_error("A neighbor has no underlying record key.");
        if (row[4] == anchor || !seen.insert(row[4]).second) continue;
        if (auto record = records.find(row[4]); record != records.end()) ranks[record->second].right = ++rank;
        else ranks.push_back({row[0], 0, ++rank});
    }
    return ranks;
}
