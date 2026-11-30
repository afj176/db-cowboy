#pragma once

#include "result_grid.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

struct WorkspaceCommand {
    std::string title, detail;
    std::function<void()> run;
};

class CommandPalette {
public:
    // A command made from what was typed (a pasted connection string), offered first when it applies.
    using Suggestion = std::function<std::optional<WorkspaceCommand>(const std::string&)>;

private:
    static constexpr size_t limit = 40;
    GtkWindow* window;
    GtkWidget *entry{}, *list{}, *scroll{}, *summary{}, *openButton{};
    std::vector<WorkspaceCommand> commands;
    std::vector<size_t> matches;
    Suggestion suggest;
    bool suggested = false;

    CommandPalette(GtkWindow* modal, std::vector<WorkspaceCommand> entries, Suggestion suggestion)
        : window(modal), commands(std::move(entries)), suggest(std::move(suggestion)) {}

    static GtkWidget* leftLabel(const std::string& text) {
        auto label = gtk_label_new(text.c_str());
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        return label;
    }

    void refresh() {
        while (auto row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0))
            gtk_list_box_remove(GTK_LIST_BOX(list), GTK_WIDGET(row));
        if (suggested) commands.erase(commands.begin());
        suggested = false;
        const std::string typed = gtk_editable_get_text(GTK_EDITABLE(entry));
        if (suggest) if (auto extra = suggest(typed)) {
            commands.insert(commands.begin(), std::move(*extra));
            suggested = true;
        }
        matches = suggested ? std::vector<size_t>{0} : search(typed, commands);
        for (auto index : matches) {
            const auto& command = commands[index];
            auto text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_widget_set_margin_top(text, 5);
            gtk_widget_set_margin_bottom(text, 5);
            gtk_widget_set_margin_start(text, 8);
            gtk_widget_set_margin_end(text, 8);
            gtk_box_append(GTK_BOX(text), leftLabel(command.title));
            auto detail = leftLabel(command.detail);
            gtk_widget_add_css_class(detail, "dim-label");
            gtk_box_append(GTK_BOX(text), detail);
            gtk_list_box_append(GTK_LIST_BOX(list), text);
        }
        auto count = std::to_string(matches.size()) + " results";
        gtk_label_set_text(GTK_LABEL(summary), count.c_str());
        gtk_widget_set_sensitive(openButton, !matches.empty());
        select(0);
    }

    void select(int position) {
        auto row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), position);
        if (!row) return;
        gtk_list_box_select_row(GTK_LIST_BOX(list), row);
        graphene_rect_t positionInList;
        if (gtk_widget_compute_bounds(GTK_WIDGET(row), list, &positionInList)) {
            auto adjustment = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
            gtk_adjustment_clamp_page(adjustment, positionInList.origin.y,
                                      positionInList.origin.y + positionInList.size.height);
        }
    }

    void activate(GtkListBoxRow* row) {
        if (!row) return;
        auto position = gtk_list_box_row_get_index(row);
        if (position < 0 || static_cast<size_t>(position) >= matches.size()) return;
        auto run = commands[matches[position]].run;
        gtk_window_destroy(window);
        run();
    }

public:
    static std::vector<size_t> search(const std::string& query, const std::vector<WorkspaceCommand>& commands) {
        std::istringstream words(ResultGridOptions::fold(query));
        std::vector<std::string> terms;
        for (std::string word; words >> word;) terms.push_back(std::move(word));
        std::vector<size_t> result;
        for (size_t i = 0; i < commands.size() && result.size() < limit; ++i) {
            if (!terms.empty()) {
                const auto text = ResultGridOptions::fold(commands[i].title + " " + commands[i].detail);
                if (!std::ranges::all_of(terms, [&](const auto& term) { return text.find(term) != std::string::npos; }))
                    continue;
            }
            result.push_back(i);
        }
        return result;
    }

    static void show(GtkWindow* modal, std::vector<WorkspaceCommand> commands, Suggestion suggest = {}) {
        auto self = new CommandPalette(modal, std::move(commands), std::move(suggest));
        g_object_set_data_full(G_OBJECT(modal), "command-palette", self, +[](gpointer data) {
            delete static_cast<CommandPalette*>(data);
        });
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_set_margin_start(body, 14);
        gtk_widget_set_margin_end(body, 14);
        gtk_widget_set_margin_top(body, 14);
        gtk_widget_set_margin_bottom(body, 14);
        self->entry = gtk_search_entry_new();
        gtk_accessible_update_property(GTK_ACCESSIBLE(self->entry), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "Search commands, tables, connections, and favorite queries", -1);
        gtk_box_append(GTK_BOX(body), self->entry);
        self->list = gtk_list_box_new();
        gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(self->list), false);
        gtk_list_box_set_placeholder(GTK_LIST_BOX(self->list), gtk_label_new("No matching commands."));
        self->scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(self->scroll), self->list);
        gtk_widget_set_vexpand(self->scroll, true);
        gtk_box_append(GTK_BOX(body), self->scroll);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        self->summary = leftLabel("");
        gtk_widget_add_css_class(self->summary, "dim-label");
        gtk_widget_set_hexpand(self->summary, true);
        gtk_box_append(GTK_BOX(footer), self->summary);
        auto close = gtk_button_new_with_label("Close");
        gtk_box_append(GTK_BOX(footer), close);
        self->openButton = gtk_button_new_with_label("Open");
        gtk_widget_add_css_class(self->openButton, "suggested-action");
        gtk_box_append(GTK_BOX(footer), self->openButton);
        gtk_box_append(GTK_BOX(body), footer);
        gtk_window_set_child(modal, body);
        g_signal_connect_swapped(self->entry, "changed", G_CALLBACK(+[](CommandPalette* palette) {
            palette->refresh();
        }), self);
        auto openSelected = +[](CommandPalette* palette) {
            palette->activate(gtk_list_box_get_selected_row(GTK_LIST_BOX(palette->list)));
        };
        g_signal_connect_swapped(self->entry, "activate", G_CALLBACK(openSelected), self);
        g_signal_connect_swapped(self->openButton, "clicked", G_CALLBACK(openSelected), self);
        g_signal_connect(self->list, "row-activated", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            static_cast<CommandPalette*>(data)->activate(row);
        }), self);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        auto navigation = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(navigation, GTK_PHASE_CAPTURE);
        g_signal_connect(navigation, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint,
                       GdkModifierType, gpointer data) -> gboolean {
            auto palette = static_cast<CommandPalette*>(data);
            if (key == GDK_KEY_Escape) {
                gtk_window_destroy(palette->window);
                return true;
            }
            if (key != GDK_KEY_Up && key != GDK_KEY_Down) return false;
            auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(palette->list));
            const int index = row ? gtk_list_box_row_get_index(row) : -1;
            palette->select(std::max(0, index + (key == GDK_KEY_Up ? -1 : 1)));
            return true;
        }), self);
        gtk_widget_add_controller(GTK_WIDGET(modal), navigation);
        self->refresh();
        gtk_window_set_focus(modal, self->entry);
        gtk_window_present(modal);
        gtk_widget_grab_focus(self->entry);
    }
};
