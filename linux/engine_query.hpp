#pragma once

#include "engine_connections.hpp"
#include "sql_highlighter.hpp"
#include "ui_helpers.hpp"

#include <adwaita.h>
#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

// What every engine workspace's query editor shares (README, Query editors): coloring in the engine's own language,
// Ctrl+Enter to run, recent queries for the connection and queries saved by name for the engine. The workspace keeps
// its own text view; this adds the rest around it.
class EngineQueryLibrary {
    EngineConnectionLibrary* connections;
    std::string engine, identity;
    GtkWidget *editor, *parameters, *row{}, *recentPicker{}, *savedPicker{}, *saveButton{}, *deleteButton{}, *popover{}, *name{}, *problem{};
    std::vector<EngineQuery> recentItems;
    std::vector<EngineSavedQuery> savedItems;
    bool loading = false, enabled = true;

    static std::string bufferText(GtkWidget* view) {
        GtkTextIter start, end;
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> value(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        return value.get();
    }

    static std::string line(const std::string& text) {
        std::string result;
        for (char c : text) result += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
        if (g_utf8_strlen(result.c_str(), -1) > 80)
            result = result.substr(0, static_cast<size_t>(g_utf8_offset_to_pointer(result.c_str(), 80) - result.c_str())) + "…";
        return result;
    }

    static void fill(GtkWidget* picker, const char* placeholder, const std::vector<std::string>& titles) {
        std::vector<const char*> pointers{placeholder};
        for (const auto& title : titles) pointers.push_back(title.c_str());
        pointers.push_back(nullptr);
        auto model = gtk_string_list_new(pointers.data());
        gtk_drop_down_set_model(GTK_DROP_DOWN(picker), G_LIST_MODEL(model));
        g_object_unref(model);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), 0);
    }

    void open(const std::string& text, const std::string& values) {
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), text.c_str(), -1);
        if (parameters) gtk_editable_set_text(GTK_EDITABLE(parameters), values.c_str());
    }

    void refresh() {
        const bool written = bufferText(editor).find_first_not_of(" \t\r\n") != std::string::npos;
        gtk_widget_set_sensitive(recentPicker, enabled && !recentItems.empty());
        gtk_widget_set_sensitive(savedPicker, enabled && !savedItems.empty());
        gtk_widget_set_sensitive(saveButton, enabled && written);
        gtk_widget_set_sensitive(deleteButton, enabled && gtk_drop_down_get_selected(GTK_DROP_DOWN(savedPicker)) > 0);
    }

    void loadRecent() {
        loading = true;
        recentItems = connections && !identity.empty() ? connections->history(engine, identity) : std::vector<EngineQuery>{};
        std::vector<std::string> titles;
        for (const auto& item : recentItems) titles.push_back(line(item.text));
        fill(recentPicker, "Recent queries", titles);
        loading = false;
        refresh();
    }

    void loadSaved(const std::string& select) {
        loading = true;
        savedItems = connections ? connections->saved(engine) : std::vector<EngineSavedQuery>{};
        std::vector<std::string> titles;
        guint chosen = 0;
        for (size_t i = 0; i < savedItems.size(); ++i) {
            titles.push_back(savedItems[i].name);
            if (savedItems[i].name == select) chosen = static_cast<guint>(i + 1);
        }
        fill(savedPicker, "Saved queries", titles);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(savedPicker), chosen);
        loading = false;
        refresh();
    }

    void save() {
        std::string title = gtk_editable_get_text(GTK_EDITABLE(name));
        title.erase(0, title.find_first_not_of(" \t"));
        title.erase(title.find_last_not_of(" \t") + 1);
        if (title.empty()) {
            gtk_label_set_text(GTK_LABEL(problem), "Enter a name for the query.");
            return;
        }
        try {
            if (!connections) throw std::runtime_error("Saved queries are unavailable.");
            connections->save({engine, title, bufferText(editor), parameters ? gtk_editable_get_text(GTK_EDITABLE(parameters)) : "",
                               g_get_real_time()});
            gtk_popover_popdown(GTK_POPOVER(popover));
            loadSaved(title);
            if (report) report("Saved “" + title + "”.");
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(problem), (std::string("The query could not be saved. ") + error.what()).c_str());
        }
    }

public:
    std::function<void(const std::string&)> report;

    EngineQueryLibrary(EngineConnectionLibrary* connections, std::string engine, GtkWidget* editor, QueryLanguage language,
                       std::function<void()> run, GtkWidget* parameters = nullptr)
        : connections(connections), engine(std::move(engine)), editor(editor), parameters(parameters) {
        auto styles = adw_style_manager_get_default();
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
        if (!SQLHighlighter::forBuffer(buffer))
            SQLHighlighter::attach(buffer, adw_style_manager_get_dark(styles), adw_style_manager_get_high_contrast(styles), language);
        static constexpr const char* names[] = {"SQL", "AQL", "MySQL", "SQLite", "CQL"};
        const std::string languageName = names[static_cast<int>(language)];

        row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        const char* none[] = {"Recent queries", nullptr};
        recentPicker = gtk_drop_down_new_from_strings(none);
        const auto recentName = "Recent " + languageName + " queries";
        gtk_accessible_update_property(GTK_ACCESSIBLE(recentPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, recentName.c_str(), -1);
        gtk_box_append(GTK_BOX(row), recentPicker);
        const char* noneSaved[] = {"Saved queries", nullptr};
        savedPicker = gtk_drop_down_new_from_strings(noneSaved);
        const auto savedName = "Saved " + languageName + " queries";
        gtk_accessible_update_property(GTK_ACCESSIBLE(savedPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, savedName.c_str(), -1);
        gtk_box_append(GTK_BOX(row), savedPicker);
        saveButton = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(saveButton), "Save query…");
        gtk_widget_add_css_class(saveButton, "tool");
        gtk_box_append(GTK_BOX(row), saveButton);
        deleteButton = gtk_button_new_with_label("Delete saved");
        gtk_widget_add_css_class(deleteButton, "tool");
        gtk_box_append(GTK_BOX(row), deleteButton);

        auto form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_set_margin_start(form, 6);
        gtk_widget_set_margin_end(form, 6);
        gtk_widget_set_margin_top(form, 6);
        gtk_widget_set_margin_bottom(form, 6);
        name = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Name, like Late shipments");
        gtk_accessible_update_property(GTK_ACCESSIBLE(name), GTK_ACCESSIBLE_PROPERTY_LABEL, "Saved query name", -1);
        gtk_widget_set_size_request(name, 240, -1);
        gtk_box_append(GTK_BOX(form), name);
        problem = gtk_label_new("");
        gtk_label_set_wrap(GTK_LABEL(problem), true);
        gtk_label_set_xalign(GTK_LABEL(problem), 0);
        gtk_widget_add_css_class(problem, "dim-label");
        gtk_box_append(GTK_BOX(form), problem);
        auto confirm = gtk_button_new_with_label("Save");
        gtk_widget_add_css_class(confirm, "suggested-action");
        gtk_widget_set_halign(confirm, GTK_ALIGN_END);
        gtk_box_append(GTK_BOX(form), confirm);
        popover = gtk_popover_new();
        gtk_popover_set_child(GTK_POPOVER(popover), form);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(saveButton), popover);

        g_signal_connect_swapped(popover, "show", G_CALLBACK(+[](EngineQueryLibrary* self) {
            const auto chosen = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->savedPicker));
            gtk_editable_set_text(GTK_EDITABLE(self->name), chosen > 0 && chosen <= self->savedItems.size() ?
                self->savedItems[chosen - 1].name.c_str() : "");
            gtk_label_set_text(GTK_LABEL(self->problem), "");
        }), this);
        g_signal_connect_swapped(confirm, "clicked", G_CALLBACK(+[](EngineQueryLibrary* self) { self->save(); }), this);
        g_signal_connect_swapped(name, "activate", G_CALLBACK(+[](EngineQueryLibrary* self) { self->save(); }), this);
        g_signal_connect_swapped(deleteButton, "clicked", G_CALLBACK(+[](EngineQueryLibrary* self) {
            const auto chosen = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->savedPicker));
            if (chosen == 0 || chosen > self->savedItems.size() || !self->connections) return;
            const auto title = self->savedItems[chosen - 1].name;
            try {
                self->connections->deleteSaved(self->engine, title);
                self->loadSaved("");
                if (self->report) self->report("Deleted the saved query “" + title + "”.");
            } catch (const std::exception& error) {
                if (self->report) self->report(std::string("The saved query could not be deleted. ") + error.what());
            }
        }), this);
        g_signal_connect_swapped(recentPicker, "notify::selected", G_CALLBACK(+[](EngineQueryLibrary* self) {
            const auto chosen = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->recentPicker));
            if (self->loading || chosen == 0 || chosen == GTK_INVALID_LIST_POSITION || chosen > self->recentItems.size()) return;
            const auto entry = self->recentItems[chosen - 1];
            self->open(entry.text, entry.parameters);
            self->loading = true;
            gtk_drop_down_set_selected(GTK_DROP_DOWN(self->recentPicker), 0);
            self->loading = false;
        }), this);
        g_signal_connect_swapped(savedPicker, "notify::selected", G_CALLBACK(+[](EngineQueryLibrary* self) {
            const auto chosen = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->savedPicker));
            if (!self->loading && chosen > 0 && chosen != GTK_INVALID_LIST_POSITION && chosen <= self->savedItems.size())
                self->open(self->savedItems[chosen - 1].text, self->savedItems[chosen - 1].parameters);
            self->refresh();
        }), this);
        g_signal_connect_swapped(buffer, "changed", G_CALLBACK(+[](EngineQueryLibrary* self) { self->refresh(); }), this);

        auto shortcut = gtk_shortcut_controller_new();
        auto action = gtk_callback_action_new(+[](GtkWidget*, GVariant*, gpointer data) -> gboolean {
            (*static_cast<std::function<void()>*>(data))();
            return true;
        }, new std::function<void()>(std::move(run)), +[](gpointer data) { delete static_cast<std::function<void()>*>(data); });
        gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(shortcut),
            gtk_shortcut_new(gtk_shortcut_trigger_parse_string("<Control>Return"), action));
        gtk_widget_add_controller(editor, shortcut);
        loadSaved("");
        loadRecent();
    }

    EngineQueryLibrary(const EngineQueryLibrary&) = delete;
    EngineQueryLibrary& operator=(const EngineQueryLibrary&) = delete;

    // The recent and saved queries row, for the workspace to place beside its Run buttons.
    GtkWidget* widget() const { return row; }

    // Shows the recent queries of this connection; an empty identity means disconnected.
    void connect(const std::string& connection) {
        identity = connection;
        loadRecent();
    }

    // Records a query that ran on the current connection.
    void record(const std::string& text, const std::string& values, size_t rows, int64_t milliseconds) {
        if (!connections || identity.empty()) return;
        std::string trimmed = values;
        trimmed.erase(0, trimmed.find_first_not_of(" \t\r\n"));
        trimmed.erase(trimmed.find_last_not_of(" \t\r\n") + 1);
        connections->record({engine, identity, text, trimmed, g_get_real_time(), static_cast<int64_t>(rows), milliseconds});
        loadRecent();
    }

    void setSensitive(bool value) {
        enabled = value;
        refresh();
    }

    const std::vector<EngineQuery>& recent() const { return recentItems; }
};
