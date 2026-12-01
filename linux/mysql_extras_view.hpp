#pragma once

#include "insight_window.hpp"
#include "mysql_workspace.hpp"

#include <gtk/gtk.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The windows of the MySQL and MariaDB extras (README, MySQL and MariaDB extras): column histograms, time travel,
// replication, schema objects and activity. Each is an insight window; the inputs above it (a column, a table and a
// moment, a checkbox) are copied under a lock on the main thread and read on the worker thread.
namespace MySqlExtrasView {
using Session = std::shared_ptr<const MySqlWorkspace>;

struct Inputs {
    std::mutex lock;
    std::string chosen, moment;
    double fraction = 1;
    bool hideSleeping = true;
    // What the last read listed (columns or tables), and the time travel changes, for the picker and the ticks.
    std::vector<std::string> targets;
    std::vector<std::string> changes;
    std::string shown;
    double shownFraction = 1;
    bool filling = false;
    GtkWidget *picker{}, *scale{};
    guint settle = 0;
    std::weak_ptr<InsightWindow::State> window;
};

inline std::string pickerText(GtkWidget* picker) {
    auto model = gtk_drop_down_get_model(GTK_DROP_DOWN(picker));
    const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
    return model && index != GTK_INVALID_LIST_POSITION && index < g_list_model_get_n_items(model)
        ? gtk_string_list_get_string(GTK_STRING_LIST(model), index) : "";
}

// Lists the targets again in the picker, selecting the one the read showed, without starting another read.
inline void refill(Inputs& inputs) {
    std::vector<std::string> targets;
    std::string shown;
    {
        std::lock_guard guard(inputs.lock);
        targets = inputs.targets;
        shown = inputs.shown;
    }
    inputs.filling = true;
    auto list = gtk_string_list_new(nullptr);
    guint keep = 0;
    for (guint i = 0; i < targets.size(); ++i) {
        gtk_string_list_append(list, targets[i].c_str());
        if (targets[i] == shown) keep = i;
    }
    gtk_drop_down_set_model(GTK_DROP_DOWN(inputs.picker), G_LIST_MODEL(list));
    g_object_unref(list);
    if (!targets.empty()) gtk_drop_down_set_selected(GTK_DROP_DOWN(inputs.picker), keep);
    gtk_widget_set_sensitive(inputs.picker, !targets.empty());
    inputs.filling = false;
}

inline GtkWidget* picker(const char* name, int width) {
    auto widget = gtk_drop_down_new(G_LIST_MODEL(gtk_string_list_new(nullptr)), nullptr);
    gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    gtk_widget_set_tooltip_text(widget, name);
    gtk_widget_set_size_request(widget, width, -1);
    return widget;
}

// Keeps the inputs alive with the widget and reads again when it changes.
inline void hold(GtkWidget* widget, const std::shared_ptr<Inputs>& inputs) {
    g_object_set_data_full(G_OBJECT(widget), "mysql-extras-inputs", new std::shared_ptr<Inputs>(inputs),
        +[](gpointer data) { delete static_cast<std::shared_ptr<Inputs>*>(data); });
}
inline Inputs* held(gpointer widget) {
    auto inputs = static_cast<std::shared_ptr<Inputs>*>(g_object_get_data(G_OBJECT(widget), "mysql-extras-inputs"));
    return inputs ? inputs->get() : nullptr;
}
inline void reread(Inputs& inputs) {
    if (auto state = inputs.window.lock()) InsightWindow::read(state);
}

// Histograms: a column with a histogram, its buckets drawn as columns.
inline std::shared_ptr<InsightWindow::State> openHistograms(GtkWindow* parent, const Session& session) {
    auto inputs = std::make_shared<Inputs>();
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    inputs->picker = picker("Column whose histogram to draw", 280);
    gtk_box_append(GTK_BOX(tools), inputs->picker);
    hold(inputs->picker, inputs);
    g_signal_connect(inputs->picker, "notify::selected", G_CALLBACK(+[](GObject* widget, GParamSpec*, gpointer) {
        auto inputs = held(widget);
        if (!inputs || inputs->filling) return;
        {
            std::lock_guard guard(inputs->lock);
            inputs->chosen = pickerText(GTK_WIDGET(widget));
        }
        reread(*inputs);
    }), nullptr);
    auto state = InsightWindow::open(parent, "MySQL and MariaDB histograms", "Column histograms",
        [session, inputs](GCancellable* cancel) {
            std::string chosen;
            {
                std::lock_guard guard(inputs->lock);
                chosen = inputs->chosen;
            }
            const auto reading = session->histograms(chosen, cancel);
            const auto report = MySqlExtras::histogramReport(reading);
            std::lock_guard guard(inputs->lock);
            inputs->targets.clear();
            for (const auto& h : reading.histograms) inputs->targets.push_back(h.name());
            inputs->shown = std::ranges::find(inputs->targets, chosen) != inputs->targets.end() ? chosen : inputs->targets.empty() ? "" : inputs->targets.front();
            return report;
        }, {}, tools, 280);
    inputs->window = state;
    state->after = [inputs](const std::shared_ptr<InsightWindow::State>&) { refill(*inputs); };
    return state;
}

// Time travel: a system-versioned table as of a moment on a slider, or at a change picked on the line.
inline std::shared_ptr<InsightWindow::State> openTimeTravel(GtkWindow* parent, const Session& session) {
    auto inputs = std::make_shared<Inputs>();
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    inputs->picker = picker("System-versioned table", 220);
    gtk_box_append(GTK_BOX(tools), inputs->picker);
    inputs->scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1000, 1);
    gtk_scale_set_draw_value(GTK_SCALE(inputs->scale), false);
    gtk_range_set_value(GTK_RANGE(inputs->scale), 1000);
    gtk_widget_set_hexpand(inputs->scale, true);
    gtk_widget_set_tooltip_text(inputs->scale, "Moment, from the earliest change to now");
    gtk_accessible_update_property(GTK_ACCESSIBLE(inputs->scale), GTK_ACCESSIBLE_PROPERTY_LABEL, "Moment to show the table at", -1);
    gtk_box_append(GTK_BOX(tools), inputs->scale);
    hold(inputs->picker, inputs);
    hold(inputs->scale, inputs);
    g_signal_connect(inputs->picker, "notify::selected", G_CALLBACK(+[](GObject* widget, GParamSpec*, gpointer) {
        auto inputs = held(widget);
        if (!inputs || inputs->filling) return;
        {
            std::lock_guard guard(inputs->lock);
            inputs->chosen = pickerText(GTK_WIDGET(widget));
            inputs->fraction = 1;
            inputs->moment.clear();
        }
        reread(*inputs);
    }), nullptr);
    // The slider reads once it settles, not on every step of a drag, and waits for a read in progress.
    g_signal_connect(inputs->scale, "value-changed", G_CALLBACK(+[](GtkRange* range, gpointer) {
        auto inputs = held(range);
        if (!inputs || inputs->filling) return;
        {
            std::lock_guard guard(inputs->lock);
            inputs->fraction = gtk_range_get_value(range) / 1000;
            inputs->moment.clear();
        }
        if (inputs->settle) g_source_remove(inputs->settle);
        inputs->settle = g_timeout_add(350, +[](gpointer data) -> gboolean {
            auto inputs = static_cast<Inputs*>(data);
            auto state = inputs->window.lock();
            if (state && state->pending) return G_SOURCE_CONTINUE;
            inputs->settle = 0;
            if (state) InsightWindow::read(state);
            return G_SOURCE_REMOVE;
        }, inputs);
    }), nullptr);
    g_signal_connect(inputs->scale, "destroy", G_CALLBACK(+[](GtkWidget* widget, gpointer) {
        if (auto inputs = held(widget); inputs && inputs->settle) { g_source_remove(inputs->settle); inputs->settle = 0; }
    }), nullptr);
    auto state = InsightWindow::open(parent, "MySQL and MariaDB time travel", "Time travel",
        [session, inputs](GCancellable* cancel) {
            std::string chosen, moment;
            double fraction;
            {
                std::lock_guard guard(inputs->lock);
                chosen = inputs->chosen;
                moment = inputs->moment;
                fraction = inputs->fraction;
                inputs->moment.clear();
            }
            const auto reading = session->timeTravel(chosen, fraction, moment, cancel);
            std::lock_guard guard(inputs->lock);
            inputs->targets = reading.tables;
            inputs->shown = reading.table;
            inputs->chosen = reading.table;
            inputs->changes.clear();
            for (const auto& change : reading.changes) inputs->changes.push_back(change.moment);
            inputs->shownFraction = reading.rows ? reading.fraction : 1;
            return MySqlExtras::timeTravelReport(reading);
        },
        [inputs](const std::shared_ptr<InsightWindow::State>& state, const std::string& key) {
            // A tick on the line is a recorded change: show the table at exactly that moment.
            if (!key.starts_with("change:")) return;
            const auto index = static_cast<size_t>(std::atoi(key.c_str() + 7));
            {
                std::lock_guard guard(inputs->lock);
                if (index >= inputs->changes.size()) return;
                inputs->moment = inputs->changes[index];
            }
            InsightWindow::read(state);
        }, tools, 120);
    inputs->window = state;
    state->after = [inputs](const std::shared_ptr<InsightWindow::State>&) {
        refill(*inputs);
        double fraction;
        {
            std::lock_guard guard(inputs->lock);
            fraction = inputs->shownFraction;
            inputs->fraction = fraction;
        }
        inputs->filling = true;
        gtk_range_set_value(GTK_RANGE(inputs->scale), std::round(fraction * 1000));
        inputs->filling = false;
    };
    return state;
}

// Replication: the server's role, its channels and replicas, its binary log and Galera status.
inline std::shared_ptr<InsightWindow::State> openReplication(GtkWindow* parent, const Session& session) {
    return InsightWindow::open(parent, "MySQL and MariaDB replication", "Replication",
        [session](GCancellable* cancel) { return MySqlExtras::replicationReport(session->replication(cancel)); });
}

// Schema objects: a bar per kind; clicking one switches to its list.
inline std::shared_ptr<InsightWindow::State> openObjects(GtkWindow* parent, const Session& session) {
    return InsightWindow::open(parent, "MySQL and MariaDB schema objects", "Routines, triggers, events and other objects",
        [session](GCancellable* cancel) { return MySqlExtras::objectReport(session->objects(cancel)); },
        [](const std::shared_ptr<InsightWindow::State>& state, const std::string& key) {
            size_t index = 0;
            for (auto child = gtk_widget_get_first_child(state->sections); child; child = gtk_widget_get_next_sibling(child), ++index)
                if (index < state->report.sections.size() && state->report.sections[index].title == key && GTK_IS_TOGGLE_BUTTON(child))
                    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(child), true);
        });
}

// Activity: every connection, what it runs, for how long and in what state; sleeping ones hidden unless asked for.
inline std::shared_ptr<InsightWindow::State> openActivity(GtkWindow* parent, const Session& session) {
    auto inputs = std::make_shared<Inputs>();
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto check = gtk_check_button_new_with_label("Hide sleeping connections");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), true);
    gtk_box_append(GTK_BOX(tools), check);
    hold(check, inputs);
    g_signal_connect(check, "toggled", G_CALLBACK(+[](GtkCheckButton* button, gpointer) {
        auto inputs = held(button);
        if (!inputs) return;
        {
            std::lock_guard guard(inputs->lock);
            inputs->hideSleeping = gtk_check_button_get_active(button);
        }
        reread(*inputs);
    }), nullptr);
    auto state = InsightWindow::open(parent, "MySQL and MariaDB activity", "Connections and what they run",
        [session, inputs](GCancellable* cancel) {
            bool hide;
            {
                std::lock_guard guard(inputs->lock);
                hide = inputs->hideSleeping;
            }
            return MySqlExtras::activityReport(session->activity(hide, cancel));
        }, {}, tools);
    inputs->window = state;
    return state;
}

// The extras behind one menu button in the sidebar, so its tools stay on one line.
inline GtkWidget* menu(GtkWindow* window, std::function<Session()> session) {
    auto button = gtk_menu_button_new();
    gtk_menu_button_set_label(GTK_MENU_BUTTON(button), "More");
    gtk_widget_add_css_class(button, "flat");
    gtk_widget_set_tooltip_text(button, "Histograms, time travel, replication, schema objects and activity");
    auto popover = gtk_popover_new();
    auto items = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    using Open = std::shared_ptr<InsightWindow::State> (*)(GtkWindow*, const Session&);
    struct Item { const char* label; const char* tip; Open open; };
    static constexpr Item list[] = {
        {"Histograms", "Buckets, frequencies, histogram type, sampling rate and when each column was last analyzed", openHistograms},
        {"Time travel", "A system-versioned table as it was at a moment you choose (MariaDB)", openTimeTravel},
        {"Replication", "The server's role, each channel's source, threads, lag, GTID position and errors; replicas; Galera", openReplication},
        {"Objects", "Routines, triggers, events, sequences, invisible indexes, generated and JSON columns, with definitions", openObjects},
        {"Activity", "What each connection is running, for how long and in what state", openActivity}};
    struct Target { GtkWindow* window; std::function<Session()> session; GtkWidget* popover; Open open; };
    for (const auto& item : list) {
        auto entry = gtk_button_new_with_label(item.label);
        gtk_widget_add_css_class(entry, "flat");
        gtk_widget_set_tooltip_text(entry, item.tip);
        g_object_set_data_full(G_OBJECT(entry), "mysql-extras-target", new Target{window, session, popover, item.open},
            +[](gpointer data) { delete static_cast<Target*>(data); });
        g_signal_connect(entry, "clicked", G_CALLBACK(+[](GtkButton* entry, gpointer) {
            auto target = static_cast<Target*>(g_object_get_data(G_OBJECT(entry), "mysql-extras-target"));
            if (!target) return;
            gtk_popover_popdown(GTK_POPOVER(target->popover));
            if (auto current = target->session()) target->open(target->window, current);
        }), nullptr);
        gtk_box_append(GTK_BOX(items), entry);
    }
    gtk_popover_set_child(GTK_POPOVER(popover), items);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(button), popover);
    return button;
}
}  // namespace MySqlExtrasView
