#pragma once

#include "insight_window.hpp"
#include "search_hits.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The Search window every engine shares (README, search and vectors): a target (an index, view, table or column), a
// query or a vector, and a Search button; Enter runs it too. Each read lists the targets again and, when asked, runs
// the search, so the window opens listing what can be searched and refreshes the same way.
namespace SearchWindow {
struct Request {
    std::mutex lock;
    std::string target, text;
    bool run = false;
    std::vector<std::string> targets;
    GtkWidget *picker{}, *entry{};
};

// load gets the chosen target, the text and whether to search, and fills targets with what the picker lists.
using Load = std::function<InsightReport(GCancellable*, const std::string& target, const std::string& text, bool run, std::vector<std::string>& targets)>;

inline void start(GtkWidget* widget) {
    auto request = static_cast<Request*>(g_object_get_data(G_OBJECT(widget), "search-request"));
    auto window = static_cast<std::weak_ptr<InsightWindow::State>*>(g_object_get_data(G_OBJECT(widget), "search-window"));
    if (!request || !window) return;
    auto state = window->lock();
    if (!state || state->pending) return;
    {
        std::lock_guard guard(request->lock);
        auto model = gtk_drop_down_get_model(GTK_DROP_DOWN(request->picker));
        const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(request->picker));
        request->target = model && index != GTK_INVALID_LIST_POSITION && index < g_list_model_get_n_items(model)
            ? gtk_string_list_get_string(GTK_STRING_LIST(model), index) : "";
        request->text = gtk_editable_get_text(GTK_EDITABLE(request->entry));
        request->run = request->text.find_first_not_of(" \t\r\n") != std::string::npos;
    }
    InsightWindow::read(state);
}

inline std::shared_ptr<InsightWindow::State> open(GtkWindow* parent, const std::string& title, const std::string& subtitle,
    const char* targetName, const char* placeholder, Load load) {
    auto request = std::make_shared<Request>();
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    request->picker = gtk_drop_down_new(G_LIST_MODEL(gtk_string_list_new(nullptr)), nullptr);
    gtk_accessible_update_property(GTK_ACCESSIBLE(request->picker), GTK_ACCESSIBLE_PROPERTY_LABEL, targetName, -1);
    gtk_widget_set_tooltip_text(request->picker, targetName);
    gtk_widget_set_size_request(request->picker, 260, -1);
    gtk_box_append(GTK_BOX(tools), request->picker);
    request->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(request->entry), placeholder);
    gtk_accessible_update_property(GTK_ACCESSIBLE(request->entry), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search", -1);
    gtk_widget_set_hexpand(request->entry, true);
    gtk_box_append(GTK_BOX(tools), request->entry);
    auto search = gtk_button_new_with_label("Search");
    gtk_widget_add_css_class(search, "suggested-action");
    gtk_accessible_update_property(GTK_ACCESSIBLE(search), GTK_ACCESSIBLE_PROPERTY_LABEL, "Run the search", -1);
    gtk_box_append(GTK_BOX(tools), search);
    auto state = InsightWindow::open(parent, title, subtitle,
        [request, load = std::move(load)](GCancellable* cancel) {
            // Runs on the worker thread; the main thread set the request before the read started.
            std::string target, text;
            bool run;
            {
                std::lock_guard guard(request->lock);
                target = request->target;
                text = request->text;
                run = request->run;
            }
            std::vector<std::string> targets;
            std::exception_ptr failure;
            InsightReport report;
            try { report = load(cancel, target, text, run, targets); }
            catch (...) { failure = std::current_exception(); }
            {
                std::lock_guard guard(request->lock);
                if (!targets.empty() || !failure) request->targets = std::move(targets);
            }
            if (failure) std::rethrow_exception(failure);
            return report;
        }, {}, tools);
    state->after = [request](const std::shared_ptr<InsightWindow::State>&) {
        // Lists the targets again, keeping the one chosen when it's still there.
        std::vector<std::string> targets;
        std::string chosen;
        {
            std::lock_guard guard(request->lock);
            targets = request->targets;
            chosen = request->target;
        }
        auto model = gtk_drop_down_get_model(GTK_DROP_DOWN(request->picker));
        const auto current = model ? g_list_model_get_n_items(model) : 0;
        bool same = current == targets.size();
        for (guint i = 0; same && i < current; ++i) same = targets[i] == gtk_string_list_get_string(GTK_STRING_LIST(model), i);
        if (same) return;
        auto list = gtk_string_list_new(nullptr);
        guint keep = 0;
        for (guint i = 0; i < targets.size(); ++i) {
            gtk_string_list_append(list, targets[i].c_str());
            if (targets[i] == chosen) keep = i;
        }
        gtk_drop_down_set_model(GTK_DROP_DOWN(request->picker), G_LIST_MODEL(list));
        g_object_unref(list);
        if (!targets.empty()) gtk_drop_down_set_selected(GTK_DROP_DOWN(request->picker), keep);
    };
    for (auto widget : {search, request->entry}) {
        g_object_set_data_full(G_OBJECT(widget), "search-window", new std::weak_ptr<InsightWindow::State>(state),
            +[](gpointer data) { delete static_cast<std::weak_ptr<InsightWindow::State>*>(data); });
        g_object_set_data_full(G_OBJECT(widget), "search-request-holder", new std::shared_ptr<Request>(request),
            +[](gpointer data) { delete static_cast<std::shared_ptr<Request>*>(data); });
        g_object_set_data(G_OBJECT(widget), "search-request", request.get());
    }
    g_signal_connect(search, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) { start(GTK_WIDGET(button)); }), nullptr);
    g_signal_connect(request->entry, "activate", G_CALLBACK(+[](GtkEntry* entry, gpointer) { start(GTK_WIDGET(entry)); }), nullptr);
    return state;
}
}  // namespace SearchWindow
