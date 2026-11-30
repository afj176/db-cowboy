#pragma once

#include "relational_grid.hpp"
#include "server_overview.hpp"
#include "ui_helpers.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <string>

// The Server window every engine workspace shares (README, Server view): what the server says about itself and what is
// running on it, read in the background and refreshed on request.
namespace ServerWindow {
struct State {
    std::function<ServerOverview(GCancellable*)> load;
    GtkWidget *window{}, *facts{}, *note{}, *grid{}, *updated{}, *refresh{};
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> pending{nullptr, g_object_unref};
    ServerOverview overview;
    ResultGridOptions options;
};

struct Work { std::shared_ptr<State> state; ServerOverview overview; std::string error; };

inline void show(State& state) {
    while (auto child = gtk_widget_get_first_child(state.facts)) gtk_grid_remove(GTK_GRID(state.facts), child);
    int row = 0;
    for (const auto& fact : state.overview.facts) {
        auto name = gtk_label_new(fact.name.c_str());
        gtk_label_set_xalign(GTK_LABEL(name), 0);
        gtk_widget_add_css_class(name, "dim-label");
        auto value = gtk_label_new(fact.value.c_str());
        gtk_label_set_xalign(GTK_LABEL(value), 0);
        gtk_label_set_wrap(GTK_LABEL(value), true);
        gtk_label_set_selectable(GTK_LABEL(value), true);
        gtk_grid_attach(GTK_GRID(state.facts), name, 0, row, 1, 1);
        gtk_grid_attach(GTK_GRID(state.facts), value, 1, row, 1, 1);
        ++row;
    }
    gtk_label_set_text(GTK_LABEL(state.note), state.overview.note.c_str());
    if (auto previous = gtk_widget_get_first_child(state.grid)) gtk_box_remove(GTK_BOX(state.grid), previous);
    gtk_box_append(GTK_BOX(state.grid), relationalGrid(state.overview.activity, &state.options));
    std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> now(g_date_time_new_now_local(), g_date_time_unref);
    std::unique_ptr<char, decltype(&g_free)> time(g_date_time_format(now.get(), "Read at %X"), g_free);
    gtk_label_set_text(GTK_LABEL(state.updated), time.get());
}

inline void read(const std::shared_ptr<State>& state) {
    if (state->pending) return;
    state->pending.reset(g_cancellable_new());
    gtk_widget_set_sensitive(state->refresh, false);
    gtk_label_set_text(GTK_LABEL(state->updated), "Reading…");
    auto task = g_task_new(nullptr, state->pending.get(), +[](GObject*, GAsyncResult* result, gpointer) {
        auto work = static_cast<Work*>(g_task_get_task_data(G_TASK(result)));
        auto& current = *work->state;
        const bool cancelled = g_cancellable_is_cancelled(current.pending.get());
        current.pending.reset();
        if (cancelled || !current.window) return;
        gtk_widget_set_sensitive(current.refresh, true);
        if (!work->error.empty()) {
            gtk_label_set_text(GTK_LABEL(current.updated), work->error.c_str());
            return;
        }
        current.overview = std::move(work->overview);
        show(current);
    }, nullptr);
    g_task_set_task_data(task, new Work{state, {}, {}}, +[](gpointer data) { delete static_cast<Work*>(data); });
    g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
        auto work = static_cast<Work*>(data);
        try { work->overview = work->state->load(cancel); }
        catch (const std::exception& error) { work->error = error.what(); }
        g_task_return_boolean(task, true);
    });
    g_object_unref(task);
}

inline void open(GtkWindow* parent, const std::string& title, std::function<ServerOverview(GCancellable*)> load) {
    auto state = std::make_shared<State>();
    state->load = std::move(load);
    auto window = gtk_window_new();
    state->window = window;
    gtk_window_set_title(GTK_WINDOW(window), (title + " server").c_str());
    gtk_window_set_transient_for(GTK_WINDOW(window), parent);
    gtk_window_set_modal(GTK_WINDOW(window), true);
    gtk_window_set_default_size(GTK_WINDOW(window), 860, 620);
    auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    for (auto margin : {&gtk_widget_set_margin_start, &gtk_widget_set_margin_end, &gtk_widget_set_margin_top, &gtk_widget_set_margin_bottom})
        margin(body, 18);
    auto header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto heading = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(heading, true);
    auto name = gtk_label_new(title.c_str());
    gtk_label_set_xalign(GTK_LABEL(name), 0);
    gtk_widget_add_css_class(name, "title-3");
    gtk_box_append(GTK_BOX(heading), name);
    state->updated = gtk_label_new("Reading…");
    gtk_label_set_xalign(GTK_LABEL(state->updated), 0);
    gtk_label_set_wrap(GTK_LABEL(state->updated), true);
    gtk_widget_add_css_class(state->updated, "dim-label");
    gtk_box_append(GTK_BOX(heading), state->updated);
    gtk_box_append(GTK_BOX(header), heading);
    state->refresh = gtk_button_new_with_label("Refresh");
    gtk_widget_set_valign(state->refresh, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(header), state->refresh);
    gtk_box_append(GTK_BOX(body), header);
    state->facts = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(state->facts), 24);
    gtk_grid_set_row_spacing(GTK_GRID(state->facts), 8);
    gtk_widget_add_css_class(state->facts, "card-table");
    gtk_accessible_update_property(GTK_ACCESSIBLE(state->facts), GTK_ACCESSIBLE_PROPERTY_LABEL, (title + " server facts").c_str(), -1);
    gtk_box_append(GTK_BOX(body), state->facts);
    gtk_box_append(GTK_BOX(body), capsLabel("Activity"));
    state->note = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(state->note), 0);
    gtk_label_set_wrap(GTK_LABEL(state->note), true);
    gtk_widget_add_css_class(state->note, "dim-label");
    gtk_box_append(GTK_BOX(body), state->note);
    state->grid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(state->grid, true);
    gtk_box_append(GTK_BOX(body), state->grid);
    gtk_window_set_child(GTK_WINDOW(window), body);
    g_object_set_data_full(G_OBJECT(window), "server-state", new std::shared_ptr<State>(state), +[](gpointer data) {
        auto held = static_cast<std::shared_ptr<State>*>(data);
        if ((*held)->pending) g_cancellable_cancel((*held)->pending.get());
        (*held)->window = nullptr;
        delete held;
    });
    g_signal_connect(state->refresh, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
        auto root = GTK_WIDGET(gtk_widget_get_root(GTK_WIDGET(button)));
        if (auto held = static_cast<std::shared_ptr<State>*>(g_object_get_data(G_OBJECT(root), "server-state"))) read(*held);
    }), nullptr);
    gtk_window_present(GTK_WINDOW(window));
    read(state);
}
}  // namespace ServerWindow
