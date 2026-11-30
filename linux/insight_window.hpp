#pragma once

#include "figures.hpp"
#include "relational_grid.hpp"
#include "ui_helpers.hpp"

#include <adwaita.h>
#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <string>

// The window each engine's signature view shares (README, Engine views): facts, a drawn figure, and tables in
// sections, read in the background and read again on Refresh or when the view asks (a click on the figure).
namespace InsightWindow {
struct State {
    std::function<InsightReport(GCancellable*)> load;
    std::function<void(const std::shared_ptr<State>&, const std::string&)> picked;
    // Called on the main thread after each read, shown or failed (a search refills its list of targets).
    std::function<void(const std::shared_ptr<State>&)> after;
    GtkWidget *window{}, *facts{}, *figureArea{}, *figureCard{}, *caption{}, *sections{}, *note{}, *grid{}, *updated{}, *refresh{};
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> pending{nullptr, g_object_unref};
    InsightReport report;
    size_t section = 0;
    ResultGridOptions options;
};

struct Work { std::shared_ptr<State> state; InsightReport report; std::string error; };

inline void showSection(State& state, size_t index) {
    state.section = index;
    if (auto previous = gtk_widget_get_first_child(state.grid)) gtk_box_remove(GTK_BOX(state.grid), previous);
    if (index >= state.report.sections.size()) { gtk_label_set_text(GTK_LABEL(state.note), ""); return; }
    const auto& section = state.report.sections[index];
    gtk_label_set_text(GTK_LABEL(state.note), section.note.c_str());
    gtk_widget_set_visible(state.note, !section.note.empty());
    gtk_box_append(GTK_BOX(state.grid), relationalGrid(section.table, &state.options));
}

inline void show(const std::shared_ptr<State>& held) {
    auto& state = *held;
    while (auto child = gtk_widget_get_first_child(state.facts)) gtk_grid_remove(GTK_GRID(state.facts), child);
    for (size_t i = 0; i < state.report.facts.size(); ++i) {
        const auto& fact = state.report.facts[i];
        const int row = static_cast<int>(i / 2), column = static_cast<int>(i % 2 * 2);
        auto name = gtk_label_new(fact.name.c_str());
        gtk_label_set_xalign(GTK_LABEL(name), 0);
        gtk_widget_add_css_class(name, "dim-label");
        auto value = gtk_label_new(fact.value.c_str());
        gtk_label_set_xalign(GTK_LABEL(value), 0);
        gtk_label_set_wrap(GTK_LABEL(value), true);
        gtk_label_set_selectable(GTK_LABEL(value), true);
        gtk_widget_set_hexpand(value, true);
        gtk_grid_attach(GTK_GRID(state.facts), name, column, row, 1, 1);
        gtk_grid_attach(GTK_GRID(state.facts), value, column + 1, row, 1, 1);
    }
    gtk_widget_set_visible(state.facts, !state.report.facts.empty());
    const bool drawn = state.report.figure.has_value();
    if (drawn) gtk_widget_set_size_request(state.figureArea, static_cast<int>(state.report.figure->width), static_cast<int>(state.report.figure->height));
    gtk_widget_set_visible(state.figureArea, drawn);
    gtk_widget_queue_draw(state.figureArea);
    gtk_label_set_text(GTK_LABEL(state.caption), state.report.caption.c_str());
    gtk_widget_set_visible(state.caption, !state.report.caption.empty());
    gtk_widget_set_visible(state.figureCard, drawn || !state.report.caption.empty());
    // Section switch: one toggle per section, grouped.
    std::string keep = state.section < state.report.sections.size() ? state.report.sections[state.section].title : "";
    while (auto child = gtk_widget_get_first_child(state.sections)) gtk_box_remove(GTK_BOX(state.sections), child);
    size_t selected = 0;
    GtkWidget* first = nullptr;
    for (size_t i = 0; i < state.report.sections.size(); ++i) {
        if (state.report.sections[i].title == keep) selected = i;
    }
    if (state.report.sections.size() > 1) {
        for (size_t i = 0; i < state.report.sections.size(); ++i) {
            auto toggle = gtk_toggle_button_new_with_label(state.report.sections[i].title.c_str());
            if (first) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(toggle), GTK_TOGGLE_BUTTON(first));
            else first = toggle;
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(toggle), i == selected);
            g_object_set_data(G_OBJECT(toggle), "section-index", GSIZE_TO_POINTER(i));
            g_signal_connect(toggle, "toggled", G_CALLBACK(+[](GtkToggleButton* button, gpointer) {
                if (!gtk_toggle_button_get_active(button)) return;
                auto root = GTK_WIDGET(gtk_widget_get_root(GTK_WIDGET(button)));
                if (auto held = static_cast<std::shared_ptr<State>*>(g_object_get_data(G_OBJECT(root), "insight-state")))
                    showSection(**held, GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "section-index")));
            }), nullptr);
            gtk_box_append(GTK_BOX(state.sections), toggle);
        }
    } else if (state.report.sections.size() == 1) {
        gtk_box_append(GTK_BOX(state.sections), capsLabel(state.report.sections[0].title.c_str()));
    }
    showSection(state, selected);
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
        if (!work->error.empty()) gtk_label_set_text(GTK_LABEL(current.updated), work->error.c_str());
        else {
            current.report = std::move(work->report);
            show(work->state);
        }
        if (current.after) current.after(work->state);
    }, nullptr);
    g_task_set_task_data(task, new Work{state, {}, {}}, +[](gpointer data) { delete static_cast<Work*>(data); });
    g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
        auto work = static_cast<Work*>(data);
        try { work->report = work->state->load(cancel); }
        catch (const std::exception& error) { work->error = error.what(); }
        g_task_return_boolean(task, true);
    });
    g_object_unref(task);
}

// Opens the window and starts the first read. tools, when given, sits under the header (inputs such as a graph and
// a start document); picked receives the key of a clicked mark.
inline std::shared_ptr<State> open(GtkWindow* parent, const std::string& title, const std::string& subtitle,
    std::function<InsightReport(GCancellable*)> load,
    std::function<void(const std::shared_ptr<State>&, const std::string&)> picked = {}, GtkWidget* tools = nullptr,
    int figureHeight = 300) {
    auto state = std::make_shared<State>();
    state->load = std::move(load);
    state->picked = std::move(picked);
    auto window = gtk_window_new();
    state->window = window;
    gtk_window_set_title(GTK_WINDOW(window), title.c_str());
    gtk_window_set_transient_for(GTK_WINDOW(window), parent);
    gtk_window_set_modal(GTK_WINDOW(window), true);
    gtk_window_set_default_size(GTK_WINDOW(window), 960, 760);
    auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    for (auto margin : {&gtk_widget_set_margin_start, &gtk_widget_set_margin_end, &gtk_widget_set_margin_top, &gtk_widget_set_margin_bottom})
        margin(body, 18);
    auto header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto heading = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(heading, true);
    auto name = gtk_label_new(subtitle.c_str());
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
    if (tools) gtk_box_append(GTK_BOX(body), tools);
    state->facts = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(state->facts), 24);
    gtk_grid_set_row_spacing(GTK_GRID(state->facts), 6);
    gtk_widget_add_css_class(state->facts, "card-table");
    gtk_accessible_update_property(GTK_ACCESSIBLE(state->facts), GTK_ACCESSIBLE_PROPERTY_LABEL, (subtitle + " facts").c_str(), -1);
    gtk_box_append(GTK_BOX(body), state->facts);
    state->figureCard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    state->figureArea = gtk_drawing_area_new();
    gtk_accessible_update_property(GTK_ACCESSIBLE(state->figureArea), GTK_ACCESSIBLE_PROPERTY_LABEL, subtitle.c_str(), -1);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->figureArea), +[](GtkDrawingArea* area, cairo_t* cr, int, int, gpointer) {
        auto root = gtk_widget_get_root(GTK_WIDGET(area));
        if (!root) return;
        auto held = static_cast<std::shared_ptr<State>*>(g_object_get_data(G_OBJECT(root), "insight-state"));
        if (!held || !(*held)->report.figure) return;
        Figures::draw(cr, *(*held)->report.figure, adw_style_manager_get_dark(adw_style_manager_get_default()));
    }, nullptr, nullptr);
    gtk_widget_set_has_tooltip(state->figureArea, true);
    g_signal_connect(state->figureArea, "query-tooltip", G_CALLBACK(+[](GtkWidget* area, int x, int y, gboolean, GtkTooltip* tooltip, gpointer) -> gboolean {
        auto held = static_cast<std::shared_ptr<State>*>(g_object_get_data(G_OBJECT(gtk_widget_get_root(area)), "insight-state"));
        if (!held || !(*held)->report.figure) return false;
        auto mark = Figures::hit(*(*held)->report.figure, x, y);
        if (!mark || mark->tip.empty()) return false;
        gtk_tooltip_set_text(tooltip, mark->tip.c_str());
        return true;
    }), nullptr);
    auto click = gtk_gesture_click_new();
    g_signal_connect(click, "released", G_CALLBACK(+[](GtkGestureClick* gesture, int, double x, double y, gpointer) {
        auto area = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
        auto held = static_cast<std::shared_ptr<State>*>(g_object_get_data(G_OBJECT(gtk_widget_get_root(area)), "insight-state"));
        if (!held || !(*held)->report.figure || !(*held)->picked) return;
        if (auto mark = Figures::hit(*(*held)->report.figure, x, y); mark && !mark->key.empty()) {
            auto state = *held;
            const auto key = mark->key;
            state->picked(state, key);
        }
    }), nullptr);
    gtk_widget_add_controller(state->figureArea, GTK_EVENT_CONTROLLER(click));
    auto figureScroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(figureScroll), state->figureArea);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(figureScroll), figureHeight);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(figureScroll), true);
    gtk_box_append(GTK_BOX(state->figureCard), figureScroll);
    state->caption = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(state->caption), 0);
    gtk_label_set_wrap(GTK_LABEL(state->caption), true);
    gtk_widget_add_css_class(state->caption, "dim-label");
    gtk_box_append(GTK_BOX(state->figureCard), state->caption);
    gtk_box_append(GTK_BOX(body), state->figureCard);
    state->sections = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(state->sections, "linked");
    gtk_box_append(GTK_BOX(body), state->sections);
    state->note = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(state->note), 0);
    gtk_label_set_wrap(GTK_LABEL(state->note), true);
    gtk_widget_add_css_class(state->note, "dim-label");
    gtk_box_append(GTK_BOX(body), state->note);
    state->grid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(state->grid, true);
    gtk_widget_set_size_request(state->grid, -1, 180);
    gtk_box_append(GTK_BOX(body), state->grid);
    gtk_window_set_child(GTK_WINDOW(window), body);
    g_object_set_data_full(G_OBJECT(window), "insight-state", new std::shared_ptr<State>(state), +[](gpointer data) {
        auto held = static_cast<std::shared_ptr<State>*>(data);
        if ((*held)->pending) g_cancellable_cancel((*held)->pending.get());
        (*held)->window = nullptr;
        delete held;
    });
    g_signal_connect(state->refresh, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
        auto root = GTK_WIDGET(gtk_widget_get_root(GTK_WIDGET(button)));
        if (auto held = static_cast<std::shared_ptr<State>*>(g_object_get_data(G_OBJECT(root), "insight-state"))) read(*held);
    }), nullptr);
    auto styles = adw_style_manager_get_default();
    g_signal_connect_object(styles, "notify::dark", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer area) {
        gtk_widget_queue_draw(GTK_WIDGET(area));
    }), state->figureArea, G_CONNECT_DEFAULT);
    gtk_window_present(GTK_WINDOW(window));
    read(state);
    return state;
}
}  // namespace InsightWindow
