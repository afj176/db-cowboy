#pragma once

#include "result_grid.hpp"
#include "workspace_store.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <sstream>

namespace ConnectionLibrary {
inline std::vector<size_t> ordered(const std::vector<SavedConnection>& profiles, const std::string& query = {}) {
    std::istringstream words(ResultGridOptions::fold(query));
    std::vector<std::string> terms;
    for (std::string word; words >> word;) terms.push_back(std::move(word));
    std::vector<size_t> matches;
    for (size_t i = 0; i < profiles.size(); ++i) {
        const auto& profile = profiles[i];
        if (!terms.empty()) {
            const auto content = ResultGridOptions::fold(profile.name + " " + Database::profileEndpoint(profile.address) +
                " " + profile.tag + (profile.production ? " Production" : ""));
            if (!std::ranges::all_of(terms, [&](const auto& word) { return content.find(word) != std::string::npos; })) continue;
        }
        matches.push_back(i);
    }
    std::stable_sort(matches.begin(), matches.end(), [&](auto first, auto second) {
        const auto& left = profiles[first];
        const auto& right = profiles[second];
        if (left.favorite != right.favorite) return left.favorite;
        if (left.lastConnected != right.lastConnected) return left.lastConnected > right.lastConnected;
        return ResultGridOptions::fold(left.name) < ResultGridOptions::fold(right.name);
    });
    return matches;
}

inline SavedConnection duplicate(const SavedConnection& source) {
    auto copy = source;
    std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
    copy.id = id.get();
    copy.name += " copy";
    copy.address = Database::savedAddress(source.address);
    copy.setPasswordPolicy(ProfilePasswordPolicy::ask);
    copy.passwordId.clear();
    copy.sshSecretId.clear();
    if (copy.ssh) copy.ssh->rememberSecret = false;
    copy.favorite = false;
    copy.lastConnected = 0;
    return copy;
}

struct Actions {
    std::function<void(std::string, bool)> connect;
    std::function<void(std::string)> edit, remove;
    std::function<void()> create, disconnect;
    std::function<std::vector<SavedConnection>(SavedConnection)> save;
    std::function<std::pair<std::vector<SavedConnection>, std::string>(std::string)> duplicate;
};

class View {
    GtkWindow* window;
    std::vector<SavedConnection> profiles;
    std::string active;
    std::optional<SavedConnection> activeSettings;
    std::map<std::string, std::string> connectionFailures;
    bool maySwitch, refreshing = false;
    Actions actions;
    std::string selected;
    GtkWidget *search{}, *list{}, *details{}, *name{}, *tag{}, *favorite{}, *production{}, *endpoint{}, *recent{}, *notice{};
    GtkWidget *connect{}, *sessionActions{}, *failureNotice{};
    std::vector<size_t> matches;

    static GtkWidget* label(const std::string& value) {
        auto widget = gtk_label_new(value.c_str());
        gtk_label_set_xalign(GTK_LABEL(widget), 0);
        return widget;
    }

    const SavedConnection* current() const {
        auto profile = std::ranges::find(profiles, selected, &SavedConnection::id);
        return profile == profiles.end() ? nullptr : &*profile;
    }

    void showDetails() const {
        const auto profile = current();
        gtk_widget_set_visible(details, profile != nullptr);
        if (!profile) return;
        gtk_label_set_text(GTK_LABEL(endpoint), Database::profileEndpoint(profile->address).c_str());
        const bool isActive = profile->id == active;
        const bool currentSettings = activeSettings && activeSettings->matchesSessionSettings(*profile);
        gtk_button_set_label(GTK_BUTTON(connect), currentSettings ? "Open workspace" : isActive ? "Reconnect to apply" : "Connect");
        gtk_widget_set_sensitive(connect, currentSettings || maySwitch);
        gtk_widget_set_visible(sessionActions, isActive);
        gtk_widget_set_sensitive(sessionActions, maySwitch);
        std::string detail = isActive ? "Active connection" : "";
        if (profile->lastConnected > 0) {
            std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> date(
                g_date_time_new_from_unix_local(profile->lastConnected / G_TIME_SPAN_SECOND), g_date_time_unref);
            if (date) {
                std::unique_ptr<char, decltype(&g_free)> formatted(g_date_time_format(date.get(), "%x %X"), g_free);
                if (formatted) detail += (detail.empty() ? "" : " · ") + std::string("Last connected ") + formatted.get();
            }
        }
        gtk_label_set_text(GTK_LABEL(recent), detail.c_str());
        gtk_widget_set_visible(recent, !detail.empty());
        const auto failure = connectionFailures.find(profile->id);
        gtk_label_set_text(GTK_LABEL(failureNotice), failure == connectionFailures.end() ? "" : failure->second.c_str());
        gtk_widget_set_visible(failureNotice, failure != connectionFailures.end());
        gtk_editable_set_text(GTK_EDITABLE(name), profile->name.c_str());
        gtk_editable_set_text(GTK_EDITABLE(tag), profile->tag.c_str());
        gtk_check_button_set_active(GTK_CHECK_BUTTON(favorite), profile->favorite);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(production), profile->production);
        gtk_label_set_text(GTK_LABEL(notice), isActive && !currentSettings ? "Saved settings changed. Reconnect to apply them." : "");
    }

    void refresh() {
        refreshing = true;
        while (auto row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0))
            gtk_list_box_remove(GTK_LIST_BOX(list), GTK_WIDGET(row));
        matches = ordered(profiles, gtk_editable_get_text(GTK_EDITABLE(search)));
        int restore = -1;
        for (size_t i = 0; i < matches.size(); ++i) {
            const auto& profile = profiles[matches[i]];
            if (profile.id == selected) restore = static_cast<int>(i);
            auto row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_widget_set_margin_start(row, 7);
            gtk_widget_set_margin_end(row, 7);
            gtk_widget_set_margin_top(row, 5);
            gtk_widget_set_margin_bottom(row, 5);
            auto title = label(profile.displayName());
            gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
            gtk_box_append(GTK_BOX(row), title);
            auto target = label(Database::profileEndpoint(profile.address));
            gtk_widget_add_css_class(target, "dim-label");
            gtk_label_set_ellipsize(GTK_LABEL(target), PANGO_ELLIPSIZE_END);
            gtk_box_append(GTK_BOX(row), target);
            gtk_list_box_append(GTK_LIST_BOX(list), row);
        }
        refreshing = false;
        if (matches.empty()) {
            selected.clear();
            showDetails();
        } else {
            gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), std::max(0, restore)));
        }
    }

    void save() {
        const auto profile = current();
        if (!profile) return;
        auto updated = *profile;
        updated.name = SQLLanguage::trim(gtk_editable_get_text(GTK_EDITABLE(name)));
        updated.tag = SQLLanguage::trim(gtk_editable_get_text(GTK_EDITABLE(tag)));
        updated.favorite = gtk_check_button_get_active(GTK_CHECK_BUTTON(favorite));
        updated.production = gtk_check_button_get_active(GTK_CHECK_BUTTON(production));
        try {
            if (updated.name.empty()) throw std::runtime_error("Enter a connection name.");
            profiles = actions.save(std::move(updated));
            refresh();
            gtk_label_set_text(GTK_LABEL(notice), "Connection details saved.");
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(notice), error.what());
        }
    }

public:
    View(GtkWindow* window, std::vector<SavedConnection> profiles, std::string active, std::optional<SavedConnection> activeSettings,
         std::map<std::string, std::string> connectionFailures, bool maySwitch, Actions actions)
        : window(window), profiles(std::move(profiles)), active(std::move(active)), activeSettings(std::move(activeSettings)),
          connectionFailures(std::move(connectionFailures)), maySwitch(maySwitch), actions(std::move(actions)), selected(this->active) {}

    void show() {
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 11);
        gtk_widget_set_margin_start(body, 14);
        gtk_widget_set_margin_end(body, 14);
        gtk_widget_set_margin_top(body, 14);
        gtk_widget_set_margin_bottom(body, 14);
        auto top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto title = label("Connections");
        gtk_widget_add_css_class(title, "title-2");
        gtk_widget_set_hexpand(title, true);
        gtk_box_append(GTK_BOX(top), title);
        auto create = gtk_button_new_with_label("New connection");
        auto done = gtk_button_new_with_label("Done");
        gtk_box_append(GTK_BOX(top), create);
        gtk_box_append(GTK_BOX(top), done);
        gtk_box_append(GTK_BOX(body), top);
        auto panes = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_vexpand(panes, true);
        gtk_paned_set_position(GTK_PANED(panes), 290);
        auto library = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        search = gtk_search_entry_new();
        gtk_accessible_update_property(GTK_ACCESSIBLE(search), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search connections", -1);
        gtk_box_append(GTK_BOX(library), search);
        list = gtk_list_box_new();
        gtk_list_box_set_placeholder(GTK_LIST_BOX(list), label(profiles.empty() ? "No saved connections." : "No matching connections."));
        auto scroll = gtk_scrolled_window_new();
        gtk_widget_set_vexpand(scroll, true);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
        gtk_box_append(GTK_BOX(library), scroll);
        gtk_paned_set_start_child(GTK_PANED(panes), library);
        details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_set_margin_start(details, 12);
        endpoint = label("");
        gtk_label_set_wrap(GTK_LABEL(endpoint), true);
        gtk_label_set_selectable(GTK_LABEL(endpoint), true);
        gtk_widget_add_css_class(endpoint, "title-3");
        gtk_box_append(GTK_BOX(details), endpoint);
        recent = label("");
        gtk_widget_add_css_class(recent, "dim-label");
        gtk_box_append(GTK_BOX(details), recent);
        failureNotice = label("");
        gtk_label_set_wrap(GTK_LABEL(failureNotice), true);
        gtk_label_set_selectable(GTK_LABEL(failureNotice), true);
        gtk_box_append(GTK_BOX(details), failureNotice);
        auto addEntry = [&](const char* title) {
            auto field = gtk_entry_new();
            gtk_entry_set_placeholder_text(GTK_ENTRY(field), title);
            gtk_accessible_update_property(GTK_ACCESSIBLE(field), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
            gtk_box_append(GTK_BOX(details), field);
            return field;
        };
        name = addEntry("Connection name");
        tag = addEntry("Tag");
        favorite = gtk_check_button_new_with_label("Favorite");
        production = gtk_check_button_new_with_label("Production connection");
        gtk_box_append(GTK_BOX(details), favorite);
        gtk_box_append(GTK_BOX(details), production);
        auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        auto save = gtk_button_new_with_label("Save details");
        auto duplicate = gtk_button_new_with_label("Duplicate");
        auto remove = gtk_button_new_with_label("Remove…");
        auto edit = gtk_button_new_with_label("Edit endpoint…");
        connect = gtk_button_new_with_label("Connect");
        gtk_widget_add_css_class(connect, "suggested-action");
        sessionActions = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(sessionActions), "Session actions");
        auto popover = gtk_popover_new();
        auto sessionButtons = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        auto reconnect = gtk_button_new_with_label("Reconnect with saved settings");
        auto disconnect = gtk_button_new_with_label("Disconnect active session");
        gtk_box_append(GTK_BOX(sessionButtons), reconnect);
        gtk_box_append(GTK_BOX(sessionButtons), disconnect);
        gtk_popover_set_child(GTK_POPOVER(popover), sessionButtons);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(sessionActions), popover);
        for (auto button : {save, duplicate, edit, remove, connect, sessionActions}) gtk_box_append(GTK_BOX(row), button);
        gtk_box_append(GTK_BOX(details), row);
        notice = label("");
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_label_set_selectable(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(details), notice);
        gtk_paned_set_end_child(GTK_PANED(panes), details);
        gtk_box_append(GTK_BOX(body), panes);
        gtk_window_set_child(window, body);
        g_signal_connect_swapped(done, "clicked", G_CALLBACK(gtk_window_destroy), window);
        g_signal_connect_swapped(create, "clicked", G_CALLBACK(+[](View* view) {
            auto action = view->actions.create;
            gtk_window_destroy(view->window);
            action();
        }), this);
        g_signal_connect_swapped(search, "changed", G_CALLBACK(+[](View* view) { view->refresh(); }), this);
        g_signal_connect(list, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto view = static_cast<View*>(data);
            if (view->refreshing || gtk_widget_in_destruction(GTK_WIDGET(view->window))) return;
            const int index = row ? gtk_list_box_row_get_index(row) : -1;
            view->selected = index < 0 || static_cast<size_t>(index) >= view->matches.size() ?
                "" : view->profiles[view->matches[index]].id;
            view->showDetails();
        }), this);
        g_signal_connect_swapped(save, "clicked", G_CALLBACK(+[](View* view) { view->save(); }), this);
        g_signal_connect_swapped(duplicate, "clicked", G_CALLBACK(+[](View* view) {
            try {
                auto changed = view->actions.duplicate(view->selected);
                view->profiles = std::move(changed.first);
                view->selected = std::move(changed.second);
                gtk_editable_set_text(GTK_EDITABLE(view->search), "");
                view->refresh();
            } catch (const std::exception& error) {
                gtk_label_set_text(GTK_LABEL(view->notice), error.what());
            }
        }), this);
        for (auto button : {connect, reconnect}) {
            g_object_set_data(G_OBJECT(button), "reconnect-profile", GINT_TO_POINTER(button == reconnect));
            g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto view = static_cast<View*>(data);
                auto action = view->actions.connect;
                auto id = view->selected;
                const bool force = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "reconnect-profile"));
                gtk_window_destroy(view->window);
                action(std::move(id), force);
            }), this);
        }
        g_signal_connect_swapped(disconnect, "clicked", G_CALLBACK(+[](View* view) {
            auto action = view->actions.disconnect;
            gtk_window_destroy(view->window);
            action();
        }), this);
        g_signal_connect_swapped(remove, "clicked", G_CALLBACK(+[](View* view) {
            auto action = view->actions.remove;
            auto id = view->selected;
            gtk_window_destroy(view->window);
            action(std::move(id));
        }), this);
        g_signal_connect_swapped(edit, "clicked", G_CALLBACK(+[](View* view) {
            auto action = view->actions.edit;
            auto id = view->selected;
            gtk_window_destroy(view->window);
            action(std::move(id));
        }), this);
        refresh();
        gtk_window_present(window);
        gtk_widget_grab_focus(search);
    }
};
}
