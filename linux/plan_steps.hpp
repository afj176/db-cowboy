#pragma once

#include "result_grid.hpp"
#include "ui_helpers.hpp"

#include <gtk/gtk.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

// One step of a query plan in the order the engine runs it, the same shape for every engine so one view can draw
// them (README, Query plans). Rows and cost are the engine's own estimates and may be missing.
struct PlanStep {
    int depth = 0;
    std::string label, detail;
    std::optional<double> rows, cost;
    bool fullScan = false;
    std::string note;
};

namespace PlanSteps {
inline std::string text(JsonObject* object, const char* key) {
    auto node = json_object_get_member(object, key);
    if (!node || !JSON_NODE_HOLDS_VALUE(node)) return "";
    const auto type = json_node_get_value_type(node);
    if (type == G_TYPE_STRING) return json_node_get_string(node);
    if (type == G_TYPE_BOOLEAN) return json_node_get_boolean(node) ? "true" : "false";
    if (type == G_TYPE_INT64) return std::to_string(json_node_get_int(node));
    if (type == G_TYPE_DOUBLE) {
        std::unique_ptr<char, decltype(&g_free)> value(g_strdup_printf("%g", json_node_get_double(node)), g_free);
        return value.get();
    }
    return "";
}

inline std::optional<double> number(JsonObject* object, const char* key) {
    const auto value = text(object, key);
    if (value.empty()) return std::nullopt;
    char* end = nullptr;
    const auto parsed = g_ascii_strtod(value.c_str(), &end);
    return end && *end == '\0' && std::isfinite(parsed) ? std::optional<double>(parsed) : std::nullopt;
}

inline PlanStep table(JsonObject* table, int depth) {
    const auto access = text(table, "access_type");
    std::string label = access == "ALL" ? "Full table scan" : access == "index" ? "Full index scan" : access == "range" ? "Index range scan"
        : (access == "ref" || access == "eq_ref" || access == "ref_or_null" || access == "const" || access == "system" ||
           access == "unique_subquery" || access == "index_subquery") ? "Index lookup"
        : access == "fulltext" ? "Full-text search" : access == "index_merge" ? "Index merge" : access.empty() ? "Table" : access;
    const auto name = text(table, "table_name"), key = text(table, "key");
    std::string detail = name;
    if (!key.empty()) detail += (detail.empty() ? "" : " · ") + std::string("key ") + key;
    std::optional<double> cost;
    if (auto info = json_object_get_member(table, "cost_info"); info && JSON_NODE_HOLDS_OBJECT(info))
        cost = number(json_node_get_object(info), "prefix_cost");
    auto rows = number(table, "rows_examined_per_scan");
    if (!rows) rows = number(table, "rows");
    auto condition = text(table, "attached_condition");
    if (g_utf8_strlen(condition.c_str(), -1) > 160)
        condition = condition.substr(0, static_cast<size_t>(g_utf8_offset_to_pointer(condition.c_str(), 160) - condition.c_str())) + "…";
    return {depth, label, detail, rows, cost, access == "ALL", condition.empty() ? "" : "Filter: " + condition};
}

inline void walk(JsonNode* node, int depth, std::vector<PlanStep>& steps) {
    if (!node) return;
    if (JSON_NODE_HOLDS_ARRAY(node)) {
        auto list = json_node_get_array(node);
        for (guint i = 0; i < json_array_get_length(list); ++i) walk(json_array_get_element(list, i), depth, steps);
        return;
    }
    if (!JSON_NODE_HOLDS_OBJECT(node)) return;
    auto object = json_node_get_object(node);
    std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(object), g_list_free);
    for (auto item = members.get(); item; item = item->next) {
        const std::string key = static_cast<const char*>(item->data);
        auto value = json_object_get_member(object, key.c_str());
        auto inner = JSON_NODE_HOLDS_OBJECT(value) ? json_node_get_object(value) : nullptr;
        auto add = [&](std::string label, std::string detail) { steps.push_back({depth, std::move(label), std::move(detail), {}, {}, false, ""}); };
        if (key == "query_block" && inner) {
            std::optional<double> cost = number(inner, "cost");
            if (auto info = json_object_get_member(inner, "cost_info"); info && JSON_NODE_HOLDS_OBJECT(info))
                cost = number(json_node_get_object(info), "query_cost");
            auto title = "Query block " + text(inner, "select_id");
            while (!title.empty() && title.back() == ' ') title.pop_back();
            steps.push_back({depth, title, "", {}, cost, false, ""});
            walk(value, depth + 1, steps);
        } else if (key == "table" && inner) {
            steps.push_back(table(inner, depth));
            walk(value, depth + 1, steps);
        } else if (key == "nested_loop") {
            add("Nested loop join", "");
            walk(value, depth + 1, steps);
        } else if ((key == "ordering_operation" || key == "filesort") && inner) {
            const bool filesort = text(inner, "using_filesort") == "true" || key == "filesort";
            add("Sort", filesort ? "Sorted in memory or on disk (filesort)" : "Read in index order");
            walk(value, depth + 1, steps);
        } else if (key == "grouping_operation" && inner) {
            add("Group", text(inner, "using_temporary_table") == "true" ? "Uses a temporary table" : "");
            walk(value, depth + 1, steps);
        } else if (key == "duplicates_removal") {
            add("Remove duplicates", "");
            walk(value, depth + 1, steps);
        } else if (key == "temporary_table") {
            add("Temporary table", "");
            walk(value, depth + 1, steps);
        } else if (key == "union_result") {
            add("Union", inner ? text(inner, "table_name") : "");
            walk(value, depth + 1, steps);
        } else if (key == "materialized_from_subquery") {
            add("Materialized subquery", "");
            walk(value, depth + 1, steps);
        } else if (key == "attached_subqueries" || key == "optimized_away_subqueries" || key == "subqueries" ||
                   key == "query_specifications" || key == "read_sorted_file" || key == "windowing") {
            walk(value, depth, steps);
        }
    }
}

// MySQL and MariaDB EXPLAIN FORMAT=JSON. Tables are scans or lookups by their access type; sorts, grouping, unions
// and subqueries wrap the steps they contain.
inline std::vector<PlanStep> mySql(const std::string& json) {
    std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
    if (!json_parser_load_from_data(parser.get(), json.data(), static_cast<gssize>(json.size()), nullptr)) return {};
    std::vector<PlanStep> steps;
    walk(json_parser_get_root(parser.get()), 0, steps);
    return steps;
}

inline PlanStep sqliteStep(int depth, const std::string& detail) {
    const bool scan = detail.starts_with("SCAN ");
    const bool index = detail.find(" USING ") != std::string::npos && detail.find("INDEX") != std::string::npos;
    const std::string label = scan && !index ? "Full table scan" : scan ? "Full index scan"
        : detail.starts_with("SEARCH ") ? "Index lookup"
        : detail.starts_with("USE TEMP B-TREE") ? "Sort with a temporary b-tree"
        : detail.starts_with("CO-ROUTINE") ? "Co-routine"
        : detail.starts_with("MATERIALIZE") ? "Materialize"
        : detail.starts_with("COMPOUND") || detail.find("UNION") != std::string::npos ? "Compound query"
        : detail.find("SUBQUERY") != std::string::npos ? "Subquery" : "Step";
    return {depth, label, detail, {}, {}, scan && !index && detail.find("VIRTUAL TABLE") == std::string::npos, ""};
}

// SQLite EXPLAIN QUERY PLAN rows (id, parent, notused, detail). Parents give the depth; a SCAN without an index is a
// full table scan.
inline std::vector<PlanStep> sqlite(const Result& result) {
    const auto column = [&](const char* name) {
        const auto found = std::ranges::find(result.columns, name);
        return found == result.columns.end() ? -1 : static_cast<int>(found - result.columns.begin());
    };
    const int id = column("id"), parent = column("parent"), detail = column("detail");
    std::vector<PlanStep> steps;
    if (id < 0 || parent < 0 || detail < 0) return steps;
    std::vector<std::pair<long long, int>> depths;
    for (const auto& row : result.rows) {
        if (static_cast<int>(row.size()) <= std::max({id, parent, detail})) continue;
        const auto node = g_ascii_strtoll(row[id].c_str(), nullptr, 10), above = g_ascii_strtoll(row[parent].c_str(), nullptr, 10);
        const auto found = std::ranges::find(depths, above, &std::pair<long long, int>::first);
        const int level = found == depths.end() ? 0 : found->second + 1;
        depths.emplace_back(node, level);
        steps.push_back(sqliteStep(level, row[detail]));
    }
    return steps;
}

// Plain facts about a plan: which tables are read in full, and how many steps use an index.
inline std::vector<std::string> summary(const std::vector<PlanStep>& steps) {
    std::vector<std::string> scans;
    for (const auto& step : steps) {
        if (!step.fullScan) continue;
        const auto name = step.detail.substr(0, step.detail.find(" · "));
        if (std::ranges::find(scans, name) == scans.end()) scans.push_back(name);
    }
    std::string first = "No full scans.";
    if (!scans.empty()) {
        first = "Full scans: ";
        for (size_t i = 0; i < scans.size(); ++i) first += (i ? ", " : "") + scans[i];
        first += ".";
    }
    std::vector<std::string> lines{first};
    const auto lookups = std::ranges::count_if(steps, [](const auto& step) { return step.label == "Index lookup" || step.label == "Index range scan"; });
    if (lookups > 0) lines.push_back(std::to_string(lookups) + (lookups == 1 ? " step uses" : " steps use") + " an index to find rows.");
    return lines;
}

// Draws the steps indented under the step that contains them, with full scans marked.
inline GtkWidget* widget(const std::vector<PlanStep>& steps, const std::vector<std::string>& facts, const std::string& rowsLabel = "rows") {
    auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(list, "engine-content");
    gtk_accessible_update_property(GTK_ACCESSIBLE(list), GTK_ACCESSIBLE_PROPERTY_LABEL, "Query plan", -1);
    auto caption = [](const std::string& value, const char* style) {
        auto label = gtk_label_new(value.c_str());
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_wrap(GTK_LABEL(label), true);
        if (style) gtk_widget_add_css_class(label, style);
        return label;
    };
    gtk_box_append(GTK_BOX(list), capsLabel("Plan · steps in the order the engine runs them"));
    for (const auto& step : steps) {
        auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        gtk_widget_set_margin_start(row, 12 + step.depth * 20);
        gtk_widget_set_margin_top(row, 6);
        gtk_widget_set_margin_bottom(row, 6);
        auto labels = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_set_hexpand(labels, true);
        auto name = caption(step.label, "heading");
        if (step.fullScan) gtk_widget_add_css_class(name, "accent");
        gtk_box_append(GTK_BOX(labels), name);
        for (const auto& line : {step.detail, step.note,
                                 step.fullScan ? std::string("Reads every row. An index on the filtered columns would avoid this.") : std::string()})
            if (!line.empty()) gtk_box_append(GTK_BOX(labels), caption(line, "dim-label"));
        gtk_box_append(GTK_BOX(row), labels);
        std::unique_ptr<char, decltype(&g_free)> cost(step.cost ? g_strdup_printf("cost %.1f", *step.cost) : g_strdup(""), g_free);
        for (const auto& value : {step.rows ? std::to_string(std::llround(*step.rows)) + " " + rowsLabel : std::string(), std::string(cost.get())}) {
            auto label = caption(value, "dim-label");
            gtk_label_set_xalign(GTK_LABEL(label), 1);
            gtk_widget_set_size_request(label, 100, -1);
            gtk_box_append(GTK_BOX(row), label);
        }
        const auto accessName = step.label + (step.detail.empty() ? "" : ", " + step.detail);
        gtk_accessible_update_property(GTK_ACCESSIBLE(row), GTK_ACCESSIBLE_PROPERTY_LABEL, accessName.c_str(), -1);
        gtk_box_append(GTK_BOX(list), row);
        gtk_box_append(GTK_BOX(list), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    }
    if (!facts.empty()) {
        gtk_box_append(GTK_BOX(list), capsLabel("Summary"));
        for (const auto& fact : facts) gtk_box_append(GTK_BOX(list), caption(fact, "dim-label"));
    }
    auto scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 160);
    gtk_widget_set_vexpand(scroll, true);
    gtk_widget_add_css_class(scroll, "card-table");
    return scroll;
}
}  // namespace PlanSteps
