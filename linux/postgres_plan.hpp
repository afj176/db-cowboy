#pragma once

#include <json-glib/json-glib.h>
#include <gtk/gtk.h>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

struct PostgresPlan {
    struct Node {
        std::string label, relation, rows, detail;
        double cost = 0;
        double rootCost = 0;
        std::vector<Node> children;
    };

    std::string raw;
    std::vector<Node> roots;

    explicit PostgresPlan(std::string json) : raw(std::move(json)) {
        if (raw.empty() || raw.size() > 8 * 1024 * 1024) return;
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), raw.data(), raw.size(), nullptr)) return;
        const auto root = json_parser_get_root(parser.get());
        if (!root || !JSON_NODE_HOLDS_ARRAY(root)) return;
        auto documents = json_node_get_array(root);
        unsigned remaining = 5000;
        for (guint index = 0; index < json_array_get_length(documents); ++index) {
            auto document = json_array_get_element(documents, index);
            if (!JSON_NODE_HOLDS_OBJECT(document)) { roots.clear(); return; }
            Node node;
            if (!read(json_object_get_member(json_node_get_object(document), "Plan"), node, remaining, 0)) {
                roots.clear();
                return;
            }
            annotate(node, node.cost);
            roots.push_back(std::move(node));
        }
    }

private:
    static void annotate(Node& node, double rootCost) {
        node.rootCost = rootCost;
        for (auto& child : node.children) annotate(child, rootCost);
    }

    static bool read(JsonNode* value, Node& node, unsigned& remaining, unsigned depth) {
        if (!value || !JSON_NODE_HOLDS_OBJECT(value) || !remaining || depth >= 128) return false;
        --remaining;
        auto object = json_node_get_object(value);
        const auto text = [object](const char* name) -> std::string {
            auto member = json_object_get_member(object, name);
            if (!member || json_node_get_value_type(member) != G_TYPE_STRING) return {};
            return json_node_get_string(member);
        };
        node.label = text("Node Type");
        if (node.label.empty()) return false;
        node.relation = text("Relation Name");
        auto rows = json_object_get_member(object, "Plan Rows");
        if (rows && json_node_get_value_type(rows) == G_TYPE_INT64)
            node.rows = std::to_string(json_node_get_int(rows));
        auto cost = json_object_get_member(object, "Total Cost");
        if (cost && (json_node_get_value_type(cost) == G_TYPE_DOUBLE || json_node_get_value_type(cost) == G_TYPE_INT64))
            node.cost = json_node_get_double(cost);

        std::unique_ptr<JsonNode, decltype(&json_node_unref)> details(json_node_new(JSON_NODE_OBJECT), json_node_unref);
        auto members = json_object_new();
        json_node_take_object(details.get(), members);
        auto names = json_object_get_members(object);
        for (auto item = names; item; item = item->next) {
            const auto name = static_cast<const char*>(item->data);
            if (g_strcmp0(name, "Plans") != 0)
                json_object_set_member(members, name, json_node_copy(json_object_get_member(object, name)));
        }
        g_list_free(names);
        std::unique_ptr<JsonGenerator, decltype(&g_object_unref)> generator(json_generator_new(), g_object_unref);
        json_generator_set_root(generator.get(), details.get());
        json_generator_set_pretty(generator.get(), true);
        std::unique_ptr<char, decltype(&g_free)> json(json_generator_to_data(generator.get(), nullptr), g_free);
        node.detail = json.get();

        if (auto children = json_object_get_member(object, "Plans")) {
            if (!JSON_NODE_HOLDS_ARRAY(children)) return false;
            auto list = json_node_get_array(children);
            for (guint index = 0; index < json_array_get_length(list); ++index) {
                Node child;
                if (!read(json_array_get_element(list, index), child, remaining, depth + 1)) return false;
                node.children.push_back(std::move(child));
            }
        }
        return true;
    }
};

inline GListModel* postgresPlanItems(const std::vector<PostgresPlan::Node>& nodes) {
    auto list = g_list_store_new(G_TYPE_OBJECT);
    for (const auto& node : nodes) {
        auto item = G_OBJECT(g_object_new(G_TYPE_OBJECT, nullptr));
        g_object_set_data(item, "postgres-plan-node", const_cast<PostgresPlan::Node*>(&node));
        g_list_store_append(list, item);
        g_object_unref(item);
    }
    return G_LIST_MODEL(list);
}

inline GtkWidget* postgresPlanView(const std::shared_ptr<const PostgresPlan>& plan) {
    auto view = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    auto message = gtk_label_new(plan->roots.empty() ? "Plan outline unavailable · PostgreSQL JSON shown below"
        : "Planner estimates · cost includes child nodes · statement execution was skipped");
    gtk_label_set_xalign(GTK_LABEL(message), 0);
    gtk_label_set_wrap(GTK_LABEL(message), true);
    gtk_box_append(GTK_BOX(view), message);

    auto details = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(details), false);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(details), true);
    gtk_accessible_update_property(GTK_ACCESSIBLE(details), GTK_ACCESSIBLE_PROPERTY_LABEL, "Query plan details", -1);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(details)), plan->raw.c_str(), -1);
    auto detailScroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(detailScroll), details);
    gtk_widget_set_vexpand(detailScroll, true);
    auto right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    auto copy = gtk_button_new_with_label("Copy JSON");
    gtk_widget_set_sensitive(copy, !plan->raw.empty());
    g_signal_connect_object(copy, "clicked", G_CALLBACK((+[](GtkButton* button, GtkTextView* text) {
        auto buffer = gtk_text_view_get_buffer(text);
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> json(gtk_text_buffer_get_text(buffer, &start, &end, true), g_free);
        gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)), json.get());
    })), details, G_CONNECT_DEFAULT);
    gtk_box_append(GTK_BOX(actions), copy);
    gtk_box_append(GTK_BOX(right), actions);
    gtk_box_append(GTK_BOX(right), detailScroll);
    if (plan->roots.empty()) {
        gtk_box_append(GTK_BOX(view), right);
        return view;
    }

    auto tree = gtk_tree_list_model_new(postgresPlanItems(plan->roots), false, true,
        +[](gpointer item, gpointer) -> GListModel* {
            auto node = static_cast<const PostgresPlan::Node*>(g_object_get_data(G_OBJECT(item), "postgres-plan-node"));
            return node->children.empty() ? nullptr : postgresPlanItems(node->children);
        }, nullptr, nullptr);
    g_object_set_data_full(G_OBJECT(tree), "postgres-plan", new std::shared_ptr<const PostgresPlan>(plan),
        +[](gpointer value) { delete static_cast<std::shared_ptr<const PostgresPlan>*>(value); });
    auto selection = gtk_single_selection_new(G_LIST_MODEL(tree));
    gtk_single_selection_set_autoselect(selection, false);
    gtk_single_selection_set_can_unselect(selection, true);
    gtk_single_selection_set_selected(selection, GTK_INVALID_LIST_POSITION);
    auto factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* item, gpointer) {
        auto expander = gtk_tree_expander_new();
        auto text = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(text), 0);
        gtk_label_set_wrap(GTK_LABEL(text), true);
        gtk_tree_expander_set_child(GTK_TREE_EXPANDER(expander), text);
        gtk_list_item_set_child(item, expander);
    }), nullptr);
    g_signal_connect(factory, "bind", G_CALLBACK((+[](GtkSignalListItemFactory*, GtkListItem* item, gpointer) {
        auto expander = GTK_TREE_EXPANDER(gtk_list_item_get_child(item));
        auto row = GTK_TREE_LIST_ROW(gtk_list_item_get_item(item));
        gtk_tree_expander_set_list_row(expander, row);
        if (auto object = gtk_tree_list_row_get_item(row)) {
            auto node = static_cast<const PostgresPlan::Node*>(g_object_get_data(G_OBJECT(object), "postgres-plan-node"));
            std::unique_ptr<char, decltype(&g_free)> cost(g_strdup_printf("%.2f", node->cost), g_free);
            std::unique_ptr<char, decltype(&g_free)> share(node->rootCost > 0 && std::isfinite(node->cost / node->rootCost)
                ? g_strdup_printf(" · %.0f%% of root cost", 100 * node->cost / node->rootCost) : g_strdup(""), g_free);
            const auto title = node->label + (node->relation.empty() ? "" : " · " + node->relation) +
                "\n" + (node->rows.empty() ? "" : node->rows + " estimated rows · ") + cost.get() + " cost" + share.get();
            gtk_label_set_text(GTK_LABEL(gtk_tree_expander_get_child(expander)), title.c_str());
            g_object_unref(object);
        }
    })), nullptr);
    g_signal_connect(factory, "unbind", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* item, gpointer) {
        gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(gtk_list_item_get_child(item)), nullptr);
    }), nullptr);
    auto list = gtk_list_view_new(GTK_SELECTION_MODEL(selection), GTK_LIST_ITEM_FACTORY(factory));
    gtk_accessible_update_property(GTK_ACCESSIBLE(list), GTK_ACCESSIBLE_PROPERTY_LABEL, "Plan nodes", -1);
    auto treeScroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(treeScroll), list);
    gtk_widget_set_size_request(treeScroll, 245, -1);

    g_signal_connect_object(selection, "notify::selected-item", G_CALLBACK(+[](GtkSingleSelection* selected, GParamSpec*, GtkTextView* text) {
        auto model = gtk_single_selection_get_model(selected);
        if (!model) return;
        auto raw = static_cast<std::shared_ptr<const PostgresPlan>*>(g_object_get_data(G_OBJECT(model), "postgres-plan"));
        auto buffer = gtk_text_view_get_buffer(text);
        auto row = gtk_single_selection_get_selected_item(selected);
        if (row) {
            if (auto object = gtk_tree_list_row_get_item(GTK_TREE_LIST_ROW(row))) {
                auto node = static_cast<const PostgresPlan::Node*>(g_object_get_data(G_OBJECT(object), "postgres-plan-node"));
                gtk_text_buffer_set_text(buffer, node->detail.c_str(), -1);
                g_object_unref(object);
                return;
            }
        }
        if (raw) gtk_text_buffer_set_text(buffer, (*raw)->raw.c_str(), -1);
    }), details, G_CONNECT_DEFAULT);

    auto whole = gtk_button_new_with_label("Show whole plan");
    g_signal_connect_object(whole, "clicked", G_CALLBACK(+[](GtkButton*, GtkSingleSelection* selected) {
        gtk_single_selection_set_selected(selected, GTK_INVALID_LIST_POSITION);
    }), selection, G_CONNECT_DEFAULT);
    gtk_box_prepend(GTK_BOX(actions), whole);
    auto split = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_vexpand(split, true);
    gtk_paned_set_start_child(GTK_PANED(split), treeScroll);
    gtk_paned_set_end_child(GTK_PANED(split), right);
    gtk_box_append(GTK_BOX(view), split);
    return view;
}
