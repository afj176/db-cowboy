#pragma once

#include "engine_page.hpp"
#include "workspace_shortcut.hpp"

#include "redis_workspace.hpp"
#include "server_window.hpp"
#include "insight_window.hpp"
#include "search_window.hpp"
#include "redis_windows.hpp"
#include "redis_edits_view.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <optional>

class RedisView : public EnginePage {
    struct Task {
        std::function<void(GCancellable*)> work;
        std::function<void()> show;
        std::string error;
    };

    GtkWindow* window;
    GApplication* app;
    GtkWidget *address{}, *connect{}, *disconnect{}, *identity{}, *notice{}, *keyPattern{}, *keys{}, *scan{}, *backKeys{}, *nextKeys{};
    GtkWidget *fieldPattern{}, *entries{}, *details{}, *refresh{}, *backEntries{}, *nextEntries{}, *copyKey{}, *cancel{};
    GtkWidget *previousKeys{}, *previousFields{};
    GtkWidget* copyValue{};
    GtkWidget* keyShape{};
    GtkWidget *commandPanel{}, *commandText{};
    GtkWidget *valuePreview{}, *valueText{};
    GtkWidget *inspectorTabs{}, *inspectorStack{}, *keyMetadata{}, *keyExpiration{};
    GtkWidget *emptyState{}, *keyTitle{}, *keyFacts{};
    GtkStackPage* entriesPage{};
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> operation{nullptr, g_object_unref};
    std::shared_ptr<const RedisWorkspace> session;
    RedisWorkspace::KeyPage page;
    RedisWorkspace::Inspection inspection;
    enum class PageMove { first, previous, next };
    std::vector<std::string> keyStarts{"0"}, entryStarts{"0"};
    std::string activeKeyPattern, activeFieldPattern;
    bool replacingKeys = false;
    GtkListBox* selectedKeyGroup{};
    // Reviewed edits (README, Redis); followUp is said after the next scan or read, as "Committed 3 changes".
    std::unique_ptr<RedisEditBar> edits;
    std::string followUp;

    static GtkWidget* label(std::string_view text = {}) {
        auto result = gtk_label_new(std::string(text).c_str());
        gtk_label_set_xalign(GTK_LABEL(result), 0);
        gtk_label_set_ellipsize(GTK_LABEL(result), PANGO_ELLIPSIZE_END);
        return result;
    }

    static void set(GtkWidget* widget, const std::string& text) { gtk_label_set_text(GTK_LABEL(widget), text.c_str()); }
    static std::string text(GtkWidget* widget) { return gtk_editable_get_text(GTK_EDITABLE(widget)); }

    static void replace(GtkWidget* list) {
        while (auto child = gtk_widget_get_first_child(list)) gtk_list_box_remove(GTK_LIST_BOX(list), child);
    }

    static GtkWidget* scroll(GtkWidget* child) {
        auto result = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(result), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(result), child);
        gtk_widget_set_vexpand(result, true);
        return result;
    }

    GtkWidget* button(GtkWidget* row, const char* title, GCallback action) {
        auto result = gtk_button_new_with_label(title);
        gtk_box_append(GTK_BOX(row), result);
        g_signal_connect_swapped(result, "clicked", action, this);
        return result;
    }

    int selectedKey() const {
        const auto row = selectedKeyGroup ? gtk_list_box_get_selected_row(selectedKeyGroup) : nullptr;
        return row ? GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "key-index")) - 1 : -1;
    }

    const RedisWorkspace::Entry* entryFor(GtkListBoxRow* row) const {
        const auto index = row ? gtk_list_box_row_get_index(row) : -1;
        return index >= 0 && static_cast<size_t>(index) < inspection.entries.size() ? &inspection.entries[index] : nullptr;
    }

    bool matchesKeyPattern() const {
        return RedisWorkspace::scanPattern(text(keyPattern)) == RedisWorkspace::scanPattern(activeKeyPattern);
    }

    bool matchesFieldPattern() const {
        return RedisWorkspace::scanPattern(text(fieldPattern)) == RedisWorkspace::scanPattern(activeFieldPattern);
    }

    void controls() const {
        const auto selectedIndex = selectedKey();
        const bool idle = !operation, connected = session != nullptr;
        const bool selected = selectedIndex >= 0 && static_cast<size_t>(selectedIndex) < page.keys.size();
        gtk_widget_set_sensitive(address, idle);
        gtk_button_set_label(GTK_BUTTON(connect), connected ? "Switch connection" : "Connect");
        gtk_widget_set_sensitive(connect, idle && !text(address).empty());
        for (auto widget : {disconnect, keyPattern, scan, keys}) gtk_widget_set_sensitive(widget, idle && connected);
        gtk_widget_set_sensitive(nextKeys, idle && connected && !page.cursor.empty() && page.cursor != "0"
            && matchesKeyPattern());
        gtk_widget_set_sensitive(backKeys, idle && connected && keyStarts.size() > 1 && matchesKeyPattern());
        gtk_widget_set_visible(previousKeys, connected && !matchesKeyPattern());
        gtk_widget_set_sensitive(refresh, idle && selected);
        gtk_widget_set_sensitive(copyKey, idle && selected);
        gtk_widget_set_sensitive(keyShape, idle && selected && connected);
        gtk_widget_set_sensitive(copyValue, idle && entryFor(gtk_list_box_get_selected_row(GTK_LIST_BOX(entries))));
        gtk_widget_set_sensitive(fieldPattern, idle && selected && inspection.type == "hash");
        gtk_widget_set_sensitive(nextEntries, idle && selected && !inspection.cursor.empty() && inspection.cursor != "0"
            && (inspection.type != "hash" || matchesFieldPattern()));
        gtk_widget_set_sensitive(backEntries, idle && selected && entryStarts.size() > 1
            && (inspection.type != "hash" || matchesFieldPattern()));
        gtk_widget_set_visible(cancel, !idle);
        gtk_widget_set_sensitive(cancel, operation && !g_cancellable_is_cancelled(operation.get()));
        const bool showCommand = selected && inspection.type == "hash";
        gtk_widget_set_visible(previousFields, showCommand && !matchesFieldPattern());
        gtk_widget_set_visible(commandPanel, showCommand);
        gtk_widget_set_visible(inspectorTabs, selected && !inspection.type.empty());
        gtk_widget_set_visible(emptyState, !(selected && !inspection.type.empty()));
        if (showCommand) {
            const auto& key = page.keys[selectedIndex];
            const auto pattern = text(fieldPattern);
            auto preview = "Refresh key\n" + RedisWorkspace::hashCommandPreview(key, pattern, "0");
            if (entryStarts.size() > 1 && matchesFieldPattern())
                preview += "\nPrevious entries\n" + RedisWorkspace::hashCommandPreview(key, pattern, entryStarts[entryStarts.size() - 2]);
            if (!inspection.cursor.empty() && inspection.cursor != "0" && matchesFieldPattern())
                preview += "\nNext entries\n" + RedisWorkspace::hashCommandPreview(key, pattern, inspection.cursor);
            set(commandText, preview);
        } else set(commandText, "");
        if (edits) edits->refresh();
    }

    const RedisWorkspace::Entry* selectedEntry() const { return entries ? entryFor(gtk_list_box_get_selected_row(GTK_LIST_BOX(entries))) : nullptr; }

    void sayFollowUp() {
        if (followUp.empty()) return;
        set(notice, followUp);
        followUp.clear();
    }

    bool productionConnection() const {
        if (!saved || !connectionLibrary() || saved->activeConnection().empty()) return false;
        const auto item = connectionLibrary()->find(saved->activeConnection());
        return item && item->production;
    }

    // After a commit, once the apply's operation has finished: read the keys or the key again, then say the message.
    void reloadAfterEdits(bool rescan, const std::string& message) {
        struct Reload { RedisView* view; bool rescan; std::string message; };
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, +[](gpointer data) -> gboolean {
            auto reload = static_cast<Reload*>(data);
            auto view = reload->view;
            if (view->operation) return G_SOURCE_CONTINUE;
            view->followUp = reload->message;
            if (reload->rescan) view->scanKeys(PageMove::first);
            else if (view->selectedKey() >= 0) view->inspectKey(PageMove::first);
            else view->sayFollowUp();
            return G_SOURCE_REMOVE;
        }, new Reload{this, rescan, message}, +[](gpointer data) { delete static_cast<Reload*>(data); });
    }

    void run(const char* progress, std::function<void(GCancellable*)> work, std::function<void()> show) {
        if (operation) return;
        operation.reset(g_cancellable_new());
        controls();
        set(notice, progress);
        g_application_hold(app);
        auto task = g_task_new(pageRoot, operation.get(), +[](GObject*, GAsyncResult* result, gpointer data) {
            const auto view = static_cast<RedisView*>(data);
            const auto task = static_cast<Task*>(g_task_get_task_data(G_TASK(result)));
            if (view->pageShown) {
                if (g_cancellable_is_cancelled(view->operation.get())) set(view->notice, "Redis operation stopped.");
                else if (!task->error.empty()) set(view->notice, task->error);
                else task->show();
                view->operation.reset();
                view->controls();
            } else view->operation.reset();
            g_application_release(view->app);
        }, this);
        g_task_set_task_data(task, new Task{std::move(work), std::move(show), {}}, +[](gpointer data) {
            delete static_cast<Task*>(data);
        });
        g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
            const auto state = static_cast<Task*>(data);
            try { if (!g_cancellable_is_cancelled(cancel)) state->work(cancel); }
            catch (const std::exception& error) { state->error = error.what(); }
            g_task_return_boolean(task, true);
        });
        g_object_unref(task);
    }

    void showKeys(RedisWorkspace::KeyPage result, std::vector<std::string> starts = {"0"}) {
        replacingKeys = true;
        selectedKeyGroup = nullptr;
        while (auto child = gtk_widget_get_first_child(keys)) gtk_box_remove(GTK_BOX(keys), child);
        page = std::move(result);
        keyStarts = std::move(starts);
        for (const auto& group : RedisWorkspace::groupKeys(page.keys)) {
            auto caption = uppercaseLabel(label(group.label + " · " + std::to_string(group.indexes.size())));
            gtk_label_set_ellipsize(GTK_LABEL(caption), PANGO_ELLIPSIZE_NONE);
            gtk_widget_add_css_class(caption, "group-caption");
            auto branch = gtk_expander_new(nullptr);
            gtk_widget_add_css_class(branch, "key-group");
            gtk_expander_set_label_widget(GTK_EXPANDER(branch), caption);
            auto members = gtk_list_box_new();
            gtk_widget_add_css_class(members, "object-list");
            for (const auto index : group.indexes) {
                auto item = label(RedisWorkspace::display(page.keys[index]));
                gtk_widget_add_css_class(item, "mono");
                auto row = gtk_list_box_row_new();
                g_object_set_data(G_OBJECT(row), "key-index", GINT_TO_POINTER(static_cast<int>(index) + 1));
                gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), item);
                gtk_list_box_append(GTK_LIST_BOX(members), row);
            }
            g_signal_connect(members, "row-selected", G_CALLBACK(+[](GtkListBox* list, GtkListBoxRow* row, gpointer data) {
                static_cast<RedisView*>(data)->selectKey(list, row);
            }), this);
            gtk_expander_set_child(GTK_EXPANDER(branch), members);
            gtk_expander_set_expanded(GTK_EXPANDER(branch), true);
            gtk_box_append(GTK_BOX(keys), branch);
        }
        replacingKeys = false;
        clearInspection();
        set(notice, std::to_string(page.keys.size()) + " keys on this page" +
            (page.cursor == "0" ? " · Scan complete" : " · More keys available") +
            (page.limited ? " · Preview limited. Narrow the key pattern." : ""));
    }

    void selectKey(GtkListBox* list, GtkListBoxRow* row) {
        if (replacingKeys || gtk_widget_get_root(GTK_WIDGET(list)) != GTK_ROOT(window)) return;
        if (row && list != selectedKeyGroup) {
            replacingKeys = true;
            if (selectedKeyGroup) gtk_list_box_unselect_all(selectedKeyGroup);
            selectedKeyGroup = list;
            replacingKeys = false;
        }
        if (list != selectedKeyGroup) return;
        if (!row) selectedKeyGroup = nullptr;
        clearInspection();
        if (edits) edits->keyChanged();
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "*");
        controls();
        if (row) inspectKey(PageMove::first);
    }

    void clearInspection() {
        inspection = {};
        entryStarts = {"0"};
        replace(entries);
        showValuePreview(nullptr);
        set(details, "Select a key to inspect its type, TTL and value.");
        set(keyMetadata, "");
        set(keyExpiration, "");
        gtk_stack_page_set_title(entriesPage, "Entries");
        gtk_stack_set_visible_child_name(GTK_STACK(inspectorStack), "entries");
        set(keyTitle, "No key selected");
        while (auto child = gtk_widget_get_first_child(keyFacts)) gtk_box_remove(GTK_BOX(keyFacts), child);
        announceObject({});
    }

    void showValuePreview(GtkListBoxRow* row) const {
        const auto entry = entryFor(row);
        const auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(valueText));
        gtk_text_buffer_set_text(buffer, entry ? entry->value.c_str() : "", -1);
        gtk_widget_set_visible(valuePreview, entry != nullptr);
        gtk_widget_set_sensitive(copyValue, !operation && entry);
    }

    void showEntries() {
        replace(entries);
        for (const auto& entry : inspection.entries) {
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
            gtk_widget_add_css_class(row, "table-row");
            auto field = label(entry.name), value = label(entry.value);
            gtk_widget_set_size_request(field, 220, -1);
            gtk_widget_add_css_class(field, "mono");
            gtk_widget_add_css_class(field, "key-cell");
            gtk_widget_set_hexpand(value, true);
            gtk_box_append(GTK_BOX(row), field);
            gtk_box_append(GTK_BOX(row), value);
            gtk_list_box_append(GTK_LIST_BOX(entries), row);
        }
        auto list = GTK_LIST_BOX(entries);
        gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, 0));
    }

    void showMetadata(const std::string& key, const std::string& database) {
        const auto ttl = RedisWorkspace::describeExpiration(inspection.ttl);
        const auto expiration = inspection.ttl >= 0 ? "Expires in " + ttl : ttl;
        const bool missing = inspection.type == "none", hash = inspection.type == "hash";
        gtk_stack_page_set_title(entriesPage, hash ? "Fields" : "Entries");
        set(details, missing ? "The key has expired or been removed." :
            RedisWorkspace::display(key) + " · " + RedisModules::typeName(inspection.type) + " · " + expiration);
        auto metadata = "Logical database  " + database + (missing ? "\nKey unavailable" : "\nType  " + RedisModules::typeName(inspection.type));
        if (inspection.count >= 0)
            metadata += std::string("\n") + (hash ? "Fields" : inspection.type == "string" ? "Bytes" : inspection.type == "TSDB-TYPE" ? "Samples"
                : inspection.type == "ReJSON-RL" ? "Values" : "Entries") +
                "  " + std::to_string(inspection.count);
        set(keyMetadata, metadata);
        set(keyExpiration, inspection.ttl < 0 ? expiration : expiration +
            "\nPTTL at last read  " + std::to_string(inspection.ttl) + " ms\nRefresh key to read the current TTL.");
        // Inspector facts and the object header (the Trail Map design · Redis).
        const auto shown = RedisWorkspace::display(key);
        set(keyTitle, shown);
        while (auto child = gtk_widget_get_first_child(keyFacts)) gtk_box_remove(GTK_BOX(keyFacts), child);
        std::string type = missing ? "Unavailable" : inspection.type;
        if (!type.empty()) type[0] = g_ascii_toupper(type[0]);
        const auto noun = hash ? "fields" : inspection.type == "string" ? "bytes" : "entries";
        const auto count = inspection.count >= 0 ? std::to_string(inspection.count) + " " + noun : std::string{};
        gtk_box_append(GTK_BOX(keyFacts), fact("Type", count.empty() ? type : type + " · " + count));
        gtk_box_append(GTK_BOX(keyFacts), fact("Expires in", inspection.ttl >= 0 ? ttl : expiration));
        gtk_box_append(GTK_BOX(keyFacts), fact("Logical database", database));
        const auto colon = shown.find(':');
        const auto lifetime = inspection.ttl >= 0 ? "expires in " + ttl : std::string("no expiry");
        announceObject({database + (colon == std::string::npos ? "" : " / " + shown.substr(0, colon + 1) + "*"), shown, type,
            count.empty() ? lifetime : count + " · " + lifetime, true});
    }

    void open() {
        struct Connection { std::shared_ptr<const RedisWorkspace> session; RedisWorkspace::KeyPage page; };
        if (edits && edits->pending()) { set(notice, RedisEditBar::switchBlocked); return; }
        auto result = std::make_shared<Connection>();
        auto endpoint = text(address), pattern = text(keyPattern);
        run("Opening Redis…", [result, endpoint, pattern](GCancellable* cancel) {
            result->session = std::make_shared<const RedisWorkspace>(endpoint);
            result->page = result->session->scan(pattern, "0", cancel, true);
        }, [this, result, pattern, endpoint] {
            session = std::move(result->session);
            gtk_editable_set_text(GTK_EDITABLE(address), "");
            set(identity, session->identity());
            activeKeyPattern = pattern;
            if (edits) edits->connectionChanged();
            showKeys(std::move(result->page));
            announceConnected(endpoint, session->identity());
        });
    }

    static std::optional<std::vector<std::string>> pageStarts(std::vector<std::string> starts,
        const std::string& next, bool matches, PageMove move) {
        if (move == PageMove::first) return std::vector<std::string>{"0"};
        if (!matches) return std::nullopt;
        if (move == PageMove::previous) {
            if (starts.size() < 2) return std::nullopt;
            starts.pop_back();
        } else {
            if (next.empty() || next == "0") return std::nullopt;
            if (starts.size() > 100) starts.erase(starts.begin());
            starts.push_back(next);
        }
        return starts;
    }

    void scanKeys(PageMove move) {
        if (!session) return;
        const auto starts = pageStarts(keyStarts, page.cursor, matchesKeyPattern(), move);
        if (!starts) return;
        auto result = std::make_shared<RedisWorkspace::KeyPage>();
        auto pattern = text(keyPattern);
        run("Scanning Redis keys…", [result, current = session, pattern, cursor = starts->back()](GCancellable* cancel) {
            *result = current->scan(pattern, cursor, cancel);
        }, [this, result, pattern, starts = *starts] {
            activeKeyPattern = pattern;
            showKeys(std::move(*result), starts);
            sayFollowUp();
        });
    }

    void inspectKey(PageMove move) {
        if (!session || selectedKey() < 0) return;
        const auto starts = pageStarts(entryStarts, inspection.cursor, inspection.type != "hash" || matchesFieldPattern(), move);
        if (!starts) return;
        const auto key = page.keys.at(selectedKey());
        const auto pattern = text(fieldPattern);
        auto result = std::make_shared<RedisWorkspace::Inspection>();
        run("Reading Redis key…", [result, current = session, key, pattern, cursor = starts->back(),
            expectedType = inspection.type, move](GCancellable* cancel) {
            *result = current->inspect(key, pattern, cursor, cancel);
            if (move != PageMove::first && result->type != expectedType)
                throw std::invalid_argument("The Redis key changed type or expired. Refresh key to start again.");
        }, [this, result, key, pattern, starts = *starts] {
            activeFieldPattern = pattern;
            entryStarts = starts;
            inspection = std::move(*result);
            showEntries();
            showMetadata(key, session->databaseName());
            set(notice, std::to_string(inspection.entries.size()) + " entries displayed" +
                (inspection.cursor != "0" ? " · More entries available" : "") +
                (inspection.limited ? " · Preview limited" : ""));
            sayFollowUp();
        });
    }

public:
    bool verifyHashCommandPreview() {
        showKeys({{"shipment:2048", "warehouse:101", std::string("shipment:bin\0key", 16), "standalone"}, "0", false});
        if (gtk_widget_get_sensitive(copyKey)) return false;
        const auto shipments = gtk_widget_get_first_child(keys);
        const auto warehouses = gtk_widget_get_next_sibling(shipments);
        const auto other = gtk_widget_get_next_sibling(warehouses);
        const auto branchTitle = [](GtkWidget* branch) {
            return std::string_view(gtk_label_get_text(GTK_LABEL(gtk_expander_get_label_widget(GTK_EXPANDER(branch)))));
        };
        if (!other || branchTitle(shipments) != "shipment:* · 2" || branchTitle(warehouses) != "warehouse:* · 1" || branchTitle(other) != "Other keys · 1")
            return false;
        const auto shipmentKeys = GTK_LIST_BOX(gtk_expander_get_child(GTK_EXPANDER(shipments)));
        const auto warehouseKeys = GTK_LIST_BOX(gtk_expander_get_child(GTK_EXPANDER(warehouses)));
        gtk_list_box_select_row(shipmentKeys, gtk_list_box_get_row_at_index(shipmentKeys, 1));
        if (selectedKey() != 2) return false;
        gtk_list_box_select_row(warehouseKeys, gtk_list_box_get_row_at_index(warehouseKeys, 0));
        if (selectedKey() != 1 || gtk_list_box_get_selected_row(shipmentKeys)) return false;
        gtk_expander_set_expanded(GTK_EXPANDER(shipments), false);
        gtk_expander_set_expanded(GTK_EXPANDER(shipments), true);
        gtk_list_box_select_row(shipmentKeys, gtk_list_box_get_row_at_index(shipmentKeys, 0));
        if (gtk_widget_get_visible(commandPanel) || !gtk_widget_get_sensitive(copyKey)) return false;
        inspection.type = "hash";
        inspection.cursor = "42";
        inspection.count = 4;
        inspection.ttl = 8040123;
        showMetadata(page.keys[0], "db3");
        activeFieldPattern = "*";
        controls();
        gtk_stack_set_visible_child_name(GTK_STACK(inspectorStack), "ttl");
        if (!gtk_widget_get_visible(inspectorTabs) ||
            std::string_view(gtk_stack_page_get_title(entriesPage)) != "Fields" ||
            std::string_view(gtk_label_get_text(GTK_LABEL(keyMetadata))) != "Logical database  db3\nType  hash\nFields  4" ||
            !std::string_view(gtk_label_get_text(GTK_LABEL(keyExpiration))).starts_with("Expires in 2 h 14 m\nPTTL at last read  8040123 ms")) return false;
        gtk_stack_set_visible_child_name(GTK_STACK(inspectorStack), "entries");
        const auto command = [&] { return std::string_view(gtk_label_get_text(GTK_LABEL(commandText))); };
        const bool matches = gtk_widget_get_visible(commandPanel) && gtk_widget_get_sensitive(nextEntries) &&
            command().find("HSCAN \"shipment:2048\" 0 MATCH \"*\" COUNT 100") != std::string_view::npos &&
            command().find("HSCAN \"shipment:2048\" 42 MATCH \"*\" COUNT 100") != std::string_view::npos;
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "state:*");
        if (!matches || gtk_widget_get_sensitive(nextEntries) || !gtk_widget_get_visible(previousFields) ||
            command() != "Refresh key\nHSCAN \"shipment:2048\" 0 MATCH \"state:*\" COUNT 100") return false;
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "");
        if (gtk_widget_get_visible(previousFields) || !gtk_widget_get_sensitive(nextEntries)) return false;
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "state:*");

        auto current = std::make_shared<const RedisWorkspace>("redis://127.0.0.1:1/0");
        session = current;
        page.cursor = "7";
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "warehouse:*");
        if (!gtk_widget_get_visible(previousKeys) || gtk_widget_get_sensitive(nextKeys)) return false;
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "");
        if (gtk_widget_get_visible(previousKeys) || !gtk_widget_get_sensitive(nextKeys)) return false;
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "warehouse:*");
        gtk_editable_set_text(GTK_EDITABLE(address), "http://127.0.0.1/");
        if (!gtk_widget_get_sensitive(connect) || g_strcmp0(gtk_button_get_label(GTK_BUTTON(connect)), "Switch connection") != 0)
            return false;
        gtk_window_set_focus(window, nullptr);
        open();
        const auto deadline = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
        while (operation && g_get_monotonic_time() < deadline) {
            if (!g_main_context_iteration(nullptr, false)) g_usleep(1000);
        }
        const bool retained = !operation && session == current && selectedKey() == 0 && inspection.type == "hash" &&
            inspection.cursor == "42" && gtk_widget_get_visible(previousKeys) && gtk_widget_get_visible(previousFields) &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Enter a redis://");
        session.reset();
        if (!retained) return false;
        const auto longValue = std::string(185, 'x') + " complete preview";
        inspection.entries = {{"destination", longValue}, {"binary", "0xFF0009"}};
        showEntries();
        const auto readValue = [&] {
            auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(valueText));
            GtkTextIter begin, end;
            gtk_text_buffer_get_bounds(buffer, &begin, &end);
            const std::unique_ptr<char, decltype(&g_free)> value(gtk_text_buffer_get_text(buffer, &begin, &end, false), g_free);
            return std::string(value.get());
        };
        if (!gtk_widget_get_visible(valuePreview) || gtk_text_view_get_editable(GTK_TEXT_VIEW(valueText)) ||
            readValue() != longValue) return false;
        gtk_list_box_select_row(GTK_LIST_BOX(entries), gtk_list_box_get_row_at_index(GTK_LIST_BOX(entries), 1));
        if (readValue() != "0xFF0009" || !gtk_widget_get_sensitive(copyValue)) return false;
        g_signal_emit_by_name(copyValue, "clicked");
        auto clipboard = gtk_widget_get_clipboard(GTK_WIDGET(window));
        auto content = gdk_clipboard_get_content(clipboard);
        GValue copied = G_VALUE_INIT;
        g_value_init(&copied, G_TYPE_STRING);
        const bool correct = content && gdk_content_provider_get_value(content, &copied, nullptr) &&
            g_strcmp0(g_value_get_string(&copied), "0xFF0009") == 0;
        g_value_unset(&copied);
        if (!correct) return false;
        gtk_list_box_select_row(warehouseKeys, gtk_list_box_get_row_at_index(warehouseKeys, 0));
        return !gtk_widget_get_visible(valuePreview) && !gtk_widget_get_sensitive(copyValue) && readValue().empty();
    }

    RedisView(GtkWindow* window, GApplication* app, EngineConnectionLibrary* library = nullptr)
        : EnginePage(library), window(window), app(app) {}

    // Leaving the page keeps the session, as closing the old window did; a running read is stopped first.
    bool requestClose() {
        if (!operation) {
            gtk_editable_set_text(GTK_EDITABLE(address), "");
            return true;
        }
        g_cancellable_cancel(operation.get());
        set(notice, "Stopping the Redis read. Leave again after it finishes.");
        controls();
        return false;
    }

    void connectAddress(const std::string& value) {
        if (operation) return;
        gtk_editable_set_text(GTK_EDITABLE(address), value.c_str());
        open();
    }

    bool verifyLivePatterns(const auto& awaitOperation, const char* fixture) {
        if (!g_regex_match_simple(R"(\Aredis://cowboy_reader:cowboy-redis-fixture@127\.0\.0\.1:[0-9]+/3\z)",
                                  fixture, G_REGEX_DEFAULT, G_REGEX_MATCH_DEFAULT)) return false;
        const auto wait = [&] { return awaitOperation([this] { return operation != nullptr; }); };
        const auto click = [&](GtkWidget* control) {
            if (!gtk_widget_get_sensitive(control)) return false;
            g_signal_emit_by_name(control, "clicked");
            return wait();
        };
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "shipment:2048");
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "");
        gtk_editable_set_text(GTK_EDITABLE(address), fixture);
        if (!click(connect) || !session || session->databaseName() != "db3") return false;
        for (unsigned scanPage = 0; page.keys.empty() && scanPage < 20; ++scanPage)
            if (!click(nextKeys)) return false;
        if (page.keys != std::vector<std::string>{"shipment:2048"}) return false;
        const auto group = gtk_widget_get_first_child(keys);
        if (!GTK_IS_EXPANDER(group)) return false;
        const auto list = GTK_LIST_BOX(gtk_expander_get_child(GTK_EXPANDER(group)));
        gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, 0));
        if (!wait() || inspection.type != "hash" || inspection.entries.size() != 4) return false;
        // Reviewed edits only flip on and off here: nothing is staged or applied.
        if (!edits || !edits->verifyToggle(wait, "shipment:2048", [this] { return std::string(gtk_label_get_text(GTK_LABEL(notice))); })) {
            g_printerr("Redis edits toggle regression.\n");
            return false;
        }
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "dest*");
        if (!gtk_widget_get_visible(previousFields)) return false;
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "");
        if (gtk_widget_get_visible(previousFields)) return false;
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "dest*");
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "missing:*");
        if (!gtk_widget_get_visible(previousKeys) || !gtk_widget_get_visible(previousFields) ||
            gtk_widget_get_sensitive(nextKeys) || inspection.entries.size() != 4) return false;
        if (!click(refresh) || gtk_widget_get_visible(previousFields) || inspection.entries.size() != 1 ||
            inspection.entries.front().value != "Salt Lake City") return false;
        if (!click(scan) || gtk_widget_get_visible(previousKeys) || !page.keys.empty() || selectedKey() >= 0) return false;
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "scan:*");
        if (!click(scan) || !gtk_widget_get_sensitive(nextKeys) || gtk_widget_get_sensitive(backKeys)) return false;
        const auto initial = page.keys;
        if (!click(nextKeys) || !gtk_widget_get_sensitive(backKeys)) return false;
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "different:*");
        if (gtk_widget_get_sensitive(backKeys) || gtk_widget_get_sensitive(nextKeys)) return false;
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "scan:*");
        if (!click(backKeys) || page.keys != initial || gtk_widget_get_sensitive(backKeys)) return false;

        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "page:list");
        if (!click(scan)) return false;
        for (unsigned pass = 0; page.keys.empty() && pass < 20; ++pass)
            if (!click(nextKeys)) return false;
        if (page.keys != std::vector<std::string>{"page:list"}) return false;
        auto listGroup = gtk_widget_get_first_child(keys);
        if (!GTK_IS_EXPANDER(listGroup)) return false;
        auto listKeys = GTK_LIST_BOX(gtk_expander_get_child(GTK_EXPANDER(listGroup)));
        gtk_list_box_select_row(listKeys, gtk_list_box_get_row_at_index(listKeys, 0));
        const auto startsAt = [this](std::string_view entry) {
            return inspection.type == "list" && !inspection.entries.empty() && inspection.entries.front().value == entry;
        };
        if (!wait() || !startsAt("cargo-1") || gtk_widget_get_sensitive(backEntries) ||
            !click(nextEntries) || !startsAt("cargo-101")) return false;

        const auto original = session;
        constexpr std::string_view password = "cowboy-redis-fixture";
        std::string rejected(fixture);
        rejected.replace(rejected.find(password), password.size(), "incorrect-fixture-password");
        gtk_editable_set_text(GTK_EDITABLE(address), rejected.c_str());
        if (!click(connect) || session != original || selectedKey() != 0 || !startsAt("cargo-101") ||
            !gtk_widget_get_sensitive(backEntries) || text(address) != rejected ||
            !click(backEntries) || !startsAt("cargo-1") || gtk_widget_get_sensitive(backEntries)) return false;

        std::string accepted(fixture);
        accepted.back() = '0';
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "unrelated");
        gtk_editable_set_text(GTK_EDITABLE(address), accepted.c_str());
        return click(connect) && session && session != original && session->databaseName() == "db0" &&
            page.keys == std::vector<std::string>{"unrelated"} && selectedKey() < 0 && inspection.entries.empty() &&
            text(address).empty() && keyStarts == std::vector<std::string>{"0"} && entryStarts == std::vector<std::string>{"0"} &&
            !gtk_widget_get_sensitive(nextKeys) && !gtk_widget_get_sensitive(backEntries);
    }

    void show() {
        // Connection controls; the shell shows them from the sidebar's connection menu.
        identity = label("Disconnected");
        auto connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        address = gtk_password_entry_new();
        g_object_set(address, "placeholder-text", "redis://localhost:6379/0", nullptr);
        gtk_widget_set_hexpand(address, true);
        gtk_box_append(GTK_BOX(connection), address);
        connect = button(connection, "Connect", G_CALLBACK(+[](RedisView* view) { view->open(); }));
        gtk_widget_add_css_class(connect, "suggested-action");
        disconnect = button(connection, "Disconnect", G_CALLBACK(+[](RedisView* view) {
            if (view->edits && view->edits->pending()) { set(view->notice, RedisEditBar::switchBlocked); return; }
            view->session.reset();
            if (view->edits) view->edits->connectionChanged();
            gtk_editable_set_text(GTK_EDITABLE(view->address), "");
            view->showKeys({{}, "0", false});
            set(view->identity, "Disconnected");
            set(view->notice, "Enter a Redis connection URI.");
            view->announceDisconnected();
            view->controls();
        }));
        cancel = button(connection, "Cancel", G_CALLBACK(+[](RedisView* view) {
            if (view->operation) g_cancellable_cancel(view->operation.get());
            view->controls();
        }));
        cancelButton = cancel;
        auto area = connectionArea(identity, connection);
        attachSavedConnections("redis", {RedisWorkspace::splitPassword, RedisWorkspace::withPassword, RedisWorkspace::signsIn},
            [this](const std::string& value) { connectAddress(value); },
            [this] { return text(address); }, connection);
        notice = label("Enter a Redis connection URI.");
        gtk_label_set_ellipsize(GTK_LABEL(notice), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(area), notice);
        adoptNotice(notice);

        // Sidebar: the key pattern, then keys grouped by prefix.
        auto sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(sidebar, "sidebar-objects");
        gtk_box_append(GTK_BOX(sidebar), capsLabel("Match keys"));
        auto patternRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        keyPattern = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(keyPattern), "Key glob pattern");
        gtk_editable_set_text(GTK_EDITABLE(keyPattern), "*");
        gtk_widget_add_css_class(keyPattern, "mono");
        gtk_widget_add_css_class(keyPattern, "find-field");
        gtk_widget_set_hexpand(keyPattern, true);
        gtk_editable_set_width_chars(GTK_EDITABLE(keyPattern), 6);
        gtk_box_append(GTK_BOX(patternRow), keyPattern);
        scan = button(patternRow, "Scan", G_CALLBACK(+[](RedisView* view) { view->scanKeys(PageMove::first); }));
        gtk_widget_add_css_class(scan, "tool");
        gtk_box_append(GTK_BOX(sidebar), patternRow);
        auto keyTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_add_css_class(keyTools, "sidebar-tools");
        backKeys = button(keyTools, "Previous keys", G_CALLBACK(+[](RedisView* view) { view->scanKeys(PageMove::previous); }));
        nextKeys = button(keyTools, "Next keys", G_CALLBACK(+[](RedisView* view) { view->scanKeys(PageMove::next); }));
        for (auto tool : {backKeys, nextKeys}) gtk_widget_add_css_class(tool, "flat");
        gtk_box_append(GTK_BOX(sidebar), keyTools);
        previousKeys = label("Showing the previous scan. Scan to apply the key pattern.");
        gtk_label_set_wrap(GTK_LABEL(previousKeys), true);
        gtk_widget_add_css_class(previousKeys, "note");
        gtk_box_append(GTK_BOX(sidebar), previousKeys);
        keys = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_add_css_class(keys, "key-groups");
        gtk_box_append(GTK_BOX(sidebar), scroll(keys));
        auto serverButton = gtk_button_new_with_label("Server status");
        gtk_widget_add_css_class(serverButton, "flat");
        gtk_widget_set_tooltip_text(serverButton, "Version, uptime, connections and what is running on the server now");
        gtk_box_append(GTK_BOX(sidebar), serverButton);
        g_signal_connect_swapped(serverButton, "clicked", G_CALLBACK(+[](RedisView* view) {
            if (!view->session) return;
            ServerWindow::open(GTK_WINDOW(view->window), "Redis", [current = view->session](GCancellable* cancel) { return current->serverStatus(cancel); });
        }), this);
        // Modules: Redis's equivalent of extensions (README, Redis modules).
        auto modulesButton = gtk_button_new_with_label("Modules");
        gtk_widget_add_css_class(modulesButton, "flat");
        gtk_widget_set_tooltip_text(modulesButton, "The loaded modules (JSON, Search, time series, probabilistic types), Search indexes and the module keys in a sample");
        gtk_box_append(GTK_BOX(sidebar), modulesButton);
        g_signal_connect_swapped(modulesButton, "clicked", G_CALLBACK(+[](RedisView* view) {
            if (!view->session) return;
            InsightWindow::open(GTK_WINDOW(view->window), "Redis modules", "Modules, Search indexes and module keys",
                [current = view->session](GCancellable* cancel) { return RedisModules::report(current->modules(cancel)); });
        }), this);
        // Search: Search indexes with FT.SEARCH and KNN, and vector sets with VSIM (README, Redis search).
        auto searchButton = gtk_button_new_with_label("Search");
        gtk_widget_add_css_class(searchButton, "flat");
        gtk_widget_set_tooltip_text(searchButton, "Search indexes and vector sets: full-text queries with FT.SEARCH, nearest neighbours with KNN and VSIM");
        gtk_box_append(GTK_BOX(sidebar), searchButton);
        g_signal_connect_swapped(searchButton, "clicked", G_CALLBACK(+[](RedisView* view) {
            if (!view->session) return;
            SearchWindow::open(GTK_WINDOW(view->window), "Redis search", "Search indexes and vector sets", "Index or vector set",
                "cold @kind:{fresh}   or   [0.1, 0.2, 0.3]",
                [current = view->session](GCancellable* cancel, const std::string& target, const std::string& text, bool run, std::vector<std::string>& targets) {
                    const auto reading = current->searchTargets(cancel);
                    for (const auto& index : reading.indexes) targets.push_back(RedisSearch::targetName(index));
                    for (const auto& set : reading.sets) targets.push_back(RedisSearch::targetName(set));
                    const auto chosen = std::ranges::find(targets, target) != targets.end() ? target : targets.empty() ? "" : targets.front();
                    if (run && !chosen.empty()) {
                        for (const auto& index : reading.indexes)
                            if (RedisSearch::targetName(index) == chosen) {
                                const auto found = current->searchIndex(index, text, SearchHits::defaultLimit, cancel);
                                return RedisSearch::report(reading, &found, "");
                            }
                        for (const auto& set : reading.sets)
                            if (RedisSearch::targetName(set) == chosen) {
                                const auto found = current->searchVectorSet(set, text, SearchHits::defaultLimit, cancel);
                                return RedisSearch::report(reading, &found, "");
                            }
                    }
                    return RedisSearch::report(reading, nullptr, "");
                });
        }), this);
        // Memory: a sample of keys measured with MEMORY USAGE, grouped by prefix (README, Redis memory).
        auto memoryButton = gtk_button_new_with_label("Memory");
        gtk_widget_add_css_class(memoryButton, "flat");
        gtk_widget_set_tooltip_text(memoryButton, "A treemap of key prefixes by memory, the biggest keys, and their encodings, from a sample of keys");
        gtk_box_append(GTK_BOX(sidebar), memoryButton);
        g_signal_connect_swapped(memoryButton, "clicked", G_CALLBACK(+[](RedisView* view) {
            if (!view->session) return;
            InsightWindow::open(GTK_WINDOW(view->window), "Redis memory", "Where this database's memory goes",
                [current = view->session](GCancellable* cancel) { return RedisMemory::report(current->memory(cancel)); },
                [view](const std::shared_ptr<InsightWindow::State>& state, const std::string& prefix) {
                    // A prefix lists its keys.
                    if (view->operation) return;
                    gtk_window_destroy(GTK_WINDOW(state->window));
                    gtk_editable_set_text(GTK_EDITABLE(view->keyPattern), RedisMemory::pattern(prefix).c_str());
                    view->scanKeys(PageMove::first);
                });
        }), this);
        // Live server, slow log and latency, streams, Pub/Sub, the console and the cluster (README, Redis views).
        const auto viewButton = [&](const char* title, const char* tip, void (*open)(GtkWindow*, RedisWindows::Session)) {
            auto button = gtk_button_new_with_label(title);
            gtk_widget_add_css_class(button, "flat");
            gtk_widget_set_tooltip_text(button, tip);
            gtk_box_append(GTK_BOX(sidebar), button);
            struct Opener { RedisView* view; void (*open)(GtkWindow*, RedisWindows::Session); };
            g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                const auto opener = static_cast<Opener*>(data);
                if (opener->view->session) opener->open(GTK_WINDOW(opener->view->window), opener->view->session);
            }), new Opener{this, open}, +[](gpointer data, GClosure*) { delete static_cast<Opener*>(data); }, G_CONNECT_DEFAULT);
        };
        viewButton("Live server", "Memory, fragmentation, operations per second, hit rate and clients from INFO every 2 seconds, drawn as sparklines", RedisWindows::liveServer);
        viewButton("Slow log", "The slow log (SLOWLOG GET) and latency events (LATENCY LATEST and HISTORY) drawn as a chart", RedisWindows::slowLog);
        viewButton("Streams", "A stream's consumer groups with their lag and pending entries, and stuck or idle consumers", RedisWindows::streams);
        viewButton("Pub/Sub", "Channels and subscriber counts, and a live view of messages on a channel or pattern", RedisWindows::pubSub);
        viewButton("Console", "Run read-only Redis commands, with completion and syntax help from COMMAND DOCS", RedisWindows::console);
        viewButton("Cluster", "Cluster shards, slot ranges and node health, and which slot and node a key belongs to", RedisWindows::cluster);
        sidebarRoot = sidebar;

        // Content: Fields / Key details / TTL as a segmented control, then the selected view.
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_add_css_class(root, "engine-content");
        // Reviewed edits: the toggle, the edit buttons for the selected key and the pending line (README, Redis).
        RedisEditBar::Host editHost;
        editHost.window = window;
        editHost.work = [this](const char* caption, std::function<void(GCancellable*)> background, std::function<void()> done) {
            run(caption, std::move(background), std::move(done));
        };
        editHost.idle = [this] { return !operation && session != nullptr; };
        editHost.say = [this](const std::string& message) { set(notice, message); };
        editHost.session = [this] { return session; };
        editHost.connection = [this] { return session ? "Redis · " + session->identity() : std::string(); };
        editHost.production = [this] { return productionConnection(); };
        editHost.key = [this]() -> std::optional<std::string> {
            const auto index = selectedKey();
            if (index < 0 || static_cast<size_t>(index) >= page.keys.size()) return std::nullopt;
            return page.keys[static_cast<size_t>(index)];
        };
        editHost.type = [this] { return selectedKey() >= 0 ? inspection.type : std::string(); };
        editHost.entry = [this] { return selectedEntry(); };
        editHost.reload = [this](bool rescan, const std::string& message) { reloadAfterEdits(rescan, message); };
        edits = std::make_unique<RedisEditBar>(std::move(editHost));
        gtk_box_append(GTK_BOX(root), edits->widget());
        emptyState = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_add_css_class(emptyState, "empty-state");
        gtk_widget_set_valign(emptyState, GTK_ALIGN_CENTER);
        gtk_widget_set_vexpand(emptyState, true);
        gtk_box_append(GTK_BOX(emptyState), rowdyArt("07-empty-search", 140));
        details = label("Select a key to inspect its type, TTL and value.");
        gtk_label_set_xalign(GTK_LABEL(details), 0.5);
        gtk_label_set_wrap(GTK_LABEL(details), true);
        gtk_box_append(GTK_BOX(emptyState), details);
        gtk_box_append(GTK_BOX(root), emptyState);
        inspectorTabs = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
        inspectorStack = gtk_stack_new();
        auto switcher = stackTabs(inspectorStack);
        refresh = gtk_button_new_with_label("Refresh key");
        g_signal_connect_swapped(refresh, "clicked", G_CALLBACK(+[](RedisView* view) { view->inspectKey(PageMove::first); }), this);
        copyKey = gtk_button_new_with_label("Copy key");
        g_signal_connect_swapped(copyKey, "clicked", G_CALLBACK(+[](RedisView* view) {
            const int index = view->selectedKey();
            if (view->operation || index < 0 || static_cast<size_t>(index) >= view->page.keys.size()) return;
            const auto copy = RedisWorkspace::clipboardKey(view->page.keys[index]);
            gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(view->window)), copy.text.c_str());
            set(view->notice, copy.escaped ? "Key copied as a Redis CLI argument." : "Key copied.");
        }), this);
        // Key shape (README, Redis key shape): a sorted set's histogram, a geo set's scatter, a HyperLogLog or a bitmap.
        keyShape = gtk_button_new_with_label("Key shape");
        gtk_widget_set_tooltip_text(keyShape, "Sorted set scores as a histogram, geo positions as a scatter, a HyperLogLog's count or a bitmap's set bits");
        g_signal_connect_swapped(keyShape, "clicked", G_CALLBACK(+[](RedisView* view) {
            const int index = view->selectedKey();
            if (view->operation || !view->session || index < 0 || static_cast<size_t>(index) >= view->page.keys.size()) return;
            RedisWindows::shape(GTK_WINDOW(view->window), view->session, view->page.keys[index]);
        }), this);
        for (auto tool : {refresh, copyKey, keyShape}) gtk_widget_add_css_class(tool, "tool");
        gtk_box_append(GTK_BOX(inspectorTabs), toolbarRow(switcher, {refresh, copyKey, keyShape}));
        gtk_widget_set_vexpand(inspectorStack, true);
        gtk_box_append(GTK_BOX(inspectorTabs), inspectorStack);
        gtk_widget_set_vexpand(inspectorTabs, true);
        gtk_box_append(GTK_BOX(root), inspectorTabs);
        auto preview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        auto entryTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        fieldPattern = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(fieldPattern), "Hash field glob pattern");
        gtk_editable_set_text(GTK_EDITABLE(fieldPattern), "*");
        gtk_widget_add_css_class(fieldPattern, "mono");
        gtk_widget_set_hexpand(fieldPattern, true);
        gtk_box_append(GTK_BOX(entryTools), fieldPattern);
        backEntries = button(entryTools, "Previous entries", G_CALLBACK(+[](RedisView* view) { view->inspectKey(PageMove::previous); }));
        nextEntries = button(entryTools, "Next entries", G_CALLBACK(+[](RedisView* view) { view->inspectKey(PageMove::next); }));
        for (auto tool : {backEntries, nextEntries}) gtk_widget_add_css_class(tool, "tool");
        gtk_box_append(GTK_BOX(preview), entryTools);
        commandPanel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_add_css_class(commandPanel, "command-preview");
        auto commandCaption = label("Read-only command preview");
        gtk_widget_add_css_class(commandCaption, "fact-caption");
        gtk_box_append(GTK_BOX(commandPanel), commandCaption);
        commandText = label();
        gtk_label_set_selectable(GTK_LABEL(commandText), true);
        gtk_label_set_wrap(GTK_LABEL(commandText), true);
        gtk_label_set_wrap_mode(GTK_LABEL(commandText), PANGO_WRAP_WORD_CHAR);
        gtk_widget_add_css_class(commandText, "mono");
        gtk_box_append(GTK_BOX(commandPanel), commandText);
        gtk_box_append(GTK_BOX(preview), commandPanel);
        previousFields = label("Showing the previous read. Refresh key to apply the field pattern.");
        gtk_label_set_wrap(GTK_LABEL(previousFields), true);
        gtk_widget_add_css_class(previousFields, "note");
        gtk_box_append(GTK_BOX(preview), previousFields);
        auto table = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_add_css_class(table, "card-table");
        auto tableHeader = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        gtk_widget_add_css_class(tableHeader, "table-header");
        auto fieldHeading = label("Field");
        gtk_widget_set_size_request(fieldHeading, 220, -1);
        gtk_box_append(GTK_BOX(tableHeader), fieldHeading);
        gtk_box_append(GTK_BOX(tableHeader), label("Value"));
        gtk_box_append(GTK_BOX(table), tableHeader);
        entries = gtk_list_box_new();
        gtk_widget_add_css_class(entries, "table-rows");
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(entries), GTK_SELECTION_SINGLE);
        gtk_box_append(GTK_BOX(table), scroll(entries));
        gtk_widget_set_vexpand(table, true);
        gtk_box_append(GTK_BOX(preview), table);
        valuePreview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        auto valueTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto valueHeading = label("Selected value preview");
        gtk_widget_add_css_class(valueHeading, "fact-caption");
        gtk_widget_set_hexpand(valueHeading, true);
        gtk_box_append(GTK_BOX(valueTools), valueHeading);
        copyValue = button(valueTools, "Copy value preview", G_CALLBACK(+[](RedisView* view) {
            auto entry = view->entryFor(gtk_list_box_get_selected_row(GTK_LIST_BOX(view->entries)));
            if (view->operation || !entry) return;
            gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(view->window)), entry->value.c_str());
            set(view->notice, "Value preview copied.");
        }));
        gtk_widget_add_css_class(copyValue, "tool");
        gtk_box_append(GTK_BOX(valuePreview), valueTools);
        valueText = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(valueText), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(valueText), true);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(valueText), GTK_WRAP_WORD_CHAR);
        gtk_accessible_update_property(GTK_ACCESSIBLE(valueText), GTK_ACCESSIBLE_PROPERTY_LABEL, "Selected value preview", -1);
        auto valueScroll = scroll(valueText);
        gtk_widget_add_css_class(valueScroll, "value-preview");
        gtk_widget_set_vexpand(valueScroll, false);
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(valueScroll), 74);
        gtk_box_append(GTK_BOX(valuePreview), valueScroll);
        gtk_widget_set_visible(valuePreview, false);
        gtk_box_append(GTK_BOX(preview), valuePreview);
        g_signal_connect(entries, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            const auto view = static_cast<RedisView*>(data);
            view->showValuePreview(row);
            if (view->edits) view->edits->refresh();
        }), this);
        entriesPage = gtk_stack_add_titled(GTK_STACK(inspectorStack), preview, "entries", "Entries");
        auto metadata = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        keyMetadata = label();
        gtk_label_set_selectable(GTK_LABEL(keyMetadata), true);
        gtk_widget_add_css_class(keyMetadata, "mono");
        gtk_box_append(GTK_BOX(metadata), keyMetadata);
        gtk_stack_add_titled(GTK_STACK(inspectorStack), metadata, "details", "Key details");
        keyExpiration = label();
        gtk_label_set_selectable(GTK_LABEL(keyExpiration), true);
        gtk_widget_add_css_class(keyExpiration, "mono");
        gtk_widget_set_valign(keyExpiration, GTK_ALIGN_START);
        gtk_stack_add_titled(GTK_STACK(inspectorStack), keyExpiration, "ttl", "TTL");

        // Inspector: the selected key's facts.
        auto inspector = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_append(GTK_BOX(inspector), capsLabel("Key"));
        keyTitle = label("No key selected");
        gtk_widget_add_css_class(keyTitle, "inspector-title");
        gtk_widget_add_css_class(keyTitle, "mono");
        gtk_label_set_wrap(GTK_LABEL(keyTitle), true);
        gtk_label_set_wrap_mode(GTK_LABEL(keyTitle), PANGO_WRAP_WORD_CHAR);
        gtk_box_append(GTK_BOX(inspector), keyTitle);
        keyFacts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_append(GTK_BOX(inspector), keyFacts);
        inspectorRoot = inspector;

        for (auto widget : {address, keyPattern, fieldPattern}) {
            g_signal_connect(widget, "changed", G_CALLBACK(+[](GtkEditable*, gpointer data) {
                static_cast<RedisView*>(data)->controls();
            }), this);
        }
        pageRoot = root;
        bindWorkspaceShortcuts(root, scan, cancel);
        this->controls();
    }
};
