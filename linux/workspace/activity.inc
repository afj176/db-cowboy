// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void recordQuery(const std::string& sql, bool plan, const std::vector<Result>& results, gint64 elapsedMilliseconds) {
        const auto rows = std::accumulate(results.begin(), results.end(), 0, [](int total, const Result& result) {
            return total + static_cast<int>(result.rows.size());
        });
        history.insert(history.begin(), {sql, plan, g_get_real_time(), rows, elapsedMilliseconds});
        if (history.size() > 100) history.pop_back();
        queueSave();
    }

    struct ActivityPanel {
        Workspace* owner{};
        GtkWindow* modal{};
        GtkWidget *scope{}, *search{}, *entries{}, *historySummary{}, *clear{}, *confirm{}, *confirmText{}, *error{};
        GtkWidget *sessionViewport{}, *sessionSummary{}, *sessionError{}, *refresh{};
        std::string historyScope;
        std::vector<StoredQueryHistory> archived;
        bool allHistoryReadable = true;

        bool allConnections() const { return gtk_drop_down_get_selected(GTK_DROP_DOWN(scope)) == 1; }
    };

    static std::string activityTime(gint64 timestamp, const char* format) {
        std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> time(
            g_date_time_new_from_unix_local(timestamp / G_USEC_PER_SEC), g_date_time_unref);
        if (!time) return {};
        std::unique_ptr<char, decltype(&g_free)> formatted(g_date_time_format(time.get(), format), g_free);
        return formatted ? formatted.get() : "";
    }

    void renderActivityHistory(ActivityPanel& panel) {
        while (auto row = gtk_widget_get_first_child(panel.entries)) gtk_box_remove(GTK_BOX(panel.entries), row);
        const auto filter = ResultGridOptions::fold(SQLLanguage::trim(gtk_editable_get_text(GTK_EDITABLE(panel.search))));
        const auto all = panel.allConnections();
        std::vector<std::pair<const SQLHistoryEntry*, std::string>> entries;
        for (const auto& entry : history) entries.emplace_back(&entry, panel.historyScope);
        if (all) {
            for (const auto& group : panel.archived) {
                const auto profile = std::ranges::find(profiles, group.profileId, &SavedConnection::id);
                const auto name = profile != profiles.end() ? profile->name :
                    (group.profileId.empty() ? "Scratch workspace" : "Removed connection");
                for (const auto& entry : group.entries) entries.emplace_back(&entry, name);
            }
            std::ranges::stable_sort(entries, std::greater{}, [](const auto& item) { return item.first->timestamp; });
        }
        size_t shown = 0;
        for (const auto& [item, source] : entries) {
            const auto& entry = *item;
            if (!filter.empty() && ResultGridOptions::fold(entry.sql).find(filter) == std::string::npos &&
                (!all || ResultGridOptions::fold(source).find(filter) == std::string::npos)) continue;
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            auto text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
            gtk_widget_set_hexpand(text, true);
            auto preview = label(entry.sql);
            gtk_label_set_single_line_mode(GTK_LABEL(preview), true);
            gtk_label_set_ellipsize(GTK_LABEL(preview), PANGO_ELLIPSIZE_END);
            gtk_widget_set_tooltip_text(preview, entry.sql.c_str());
            gtk_widget_add_css_class(preview, "monospace");
            gtk_box_append(GTK_BOX(text), preview);
            auto detail = entry.explained ? std::string("Estimated plan") : entry.rows >= 0 ?
                std::to_string(entry.rows) + " rows" : "Query";
            if (all) detail = source + " · " + detail;
            if (entry.timestamp) detail += " · " + activityTime(entry.timestamp, "%x %X");
            if (entry.elapsedMilliseconds) detail += " · " + std::to_string(*entry.elapsedMilliseconds) + " ms";
            auto metadata = label(detail);
            gtk_widget_add_css_class(metadata, "dim-label");
            gtk_box_append(GTK_BOX(text), metadata);
            gtk_box_append(GTK_BOX(row), text);
            actionButton(row, "Open in new tab", [this, sql = entry.sql, modal = panel.modal] {
                gtk_window_destroy(modal);
                switchHome(false);
                addTab(SQLDraft{"From history", sql});
                gtk_widget_grab_focus(queryTabs.back().editor);
            });
            gtk_box_append(GTK_BOX(panel.entries), row);
            ++shown;
        }
        if (shown == 0) gtk_box_append(GTK_BOX(panel.entries), label(entries.empty() ?
            "Run a query to start your history." : "No queries match this search."));
        const auto summary = (all ? "All connections" : panel.historyScope) + " · " +
            std::to_string(shown) + " of " + std::to_string(entries.size()) + " entries";
        gtk_label_set_text(GTK_LABEL(panel.historySummary), summary.c_str());
        gtk_widget_set_sensitive(panel.clear, !entries.empty() && workspaceWritable && (!all || panel.allHistoryReadable));
    }

    void reloadActivityHistory(ActivityPanel& panel) {
        try {
            panel.archived = store.otherQueryHistories(activeProfile);
            panel.allHistoryReadable = true;
        } catch (const std::exception& error) {
            panel.archived.clear();
            panel.allHistoryReadable = false;
            if (!*gtk_label_get_text(GTK_LABEL(panel.error)))
                gtk_label_set_text(GTK_LABEL(panel.error), error.what());
        }
    }

    static void renderActivitySessions(ActivityPanel& panel, const Result& result) {
        const auto counts = result.sessionCounts();
        std::string summary = std::to_string(counts.total) + " sessions · " + std::to_string(counts.active) +
            " active · " + std::to_string(counts.idle) + " idle · " + std::to_string(counts.waiting) + " waiting on locks";
        summary += "\nSnapshot at " + activityTime(g_get_real_time(), "%X") + " · Visibility follows your database role.";
        if (result.truncated) summary += " Only the first 200 rows are shown.";
        gtk_label_set_text(GTK_LABEL(panel.sessionSummary), summary.c_str());
        if (result.rows.empty()) {
            gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(panel.sessionViewport), label("No other sessions are visible to this role."));
            return;
        }
        auto grid = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(grid), 7);
        gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
        for (size_t column = 0; column < result.columns.size(); ++column) {
            auto heading = label(result.columns[column]);
            gtk_widget_add_css_class(heading, "heading");
            gtk_grid_attach(GTK_GRID(grid), heading, column, 0, 1, 1);
        }
        for (size_t row = 0; row < result.rows.size(); ++row) {
            for (size_t column = 0; column < result.rows[row].size(); ++column) {
                const auto value = result.isNull(row, column) ? "—" : result.rows[row][column];
                auto cell = label(value);
                gtk_label_set_single_line_mode(GTK_LABEL(cell), true);
                gtk_label_set_ellipsize(GTK_LABEL(cell), PANGO_ELLIPSIZE_END);
                gtk_label_set_max_width_chars(GTK_LABEL(cell), 48);
                gtk_label_set_selectable(GTK_LABEL(cell), true);
                gtk_widget_set_tooltip_text(cell, value.c_str());
                gtk_grid_attach(GTK_GRID(grid), cell, column, row + 1, 1, 1);
            }
        }
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(panel.sessionViewport), grid);
    }

    void refreshActivity(ActivityPanel& panel) {
        if (uri.empty() || !gtk_widget_is_sensitive(panel.refresh)) return;
        struct Read {
            GApplication* app;
            std::string address, password, error;
            std::shared_ptr<SshTunnel> tunnel;
            Result result;
        };
        auto request = new Read{G_APPLICATION(app), uri, password, {}, tunnel, {}};
        gtk_widget_set_sensitive(panel.refresh, false);
        gtk_button_set_label(GTK_BUTTON(panel.refresh), "Reading sessions…");
        gtk_label_set_text(GTK_LABEL(panel.sessionError), "");
        g_application_hold(request->app);
        auto task = g_task_new(panel.modal, nullptr, +[](GObject* source, GAsyncResult* async, gpointer data) {
            auto task = G_TASK(async);
            auto request = static_cast<Read*>(g_task_get_task_data(task));
            auto& panel = *static_cast<ActivityPanel*>(data);
            if (gtk_widget_get_visible(GTK_WIDGET(source)) && !gtk_widget_in_destruction(GTK_WIDGET(source))) {
                gtk_widget_set_sensitive(panel.refresh, true);
                gtk_button_set_label(GTK_BUTTON(panel.refresh), "Refresh sessions");
                if (request->error.empty()) renderActivitySessions(panel, request->result);
                else gtk_label_set_text(GTK_LABEL(panel.sessionError), request->error.c_str());
            }
            g_application_release(request->app);
        }, &panel);
        g_task_set_task_data(task, request, +[](gpointer data) { delete static_cast<Read*>(data); });
        g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable*) {
            auto& request = *static_cast<Read*>(data);
            try { request.result = Database(request.address, request.password).query(Database::sessions); }
            catch (const std::exception& error) { request.error = error.what(); }
            g_task_return_boolean(task, request.error.empty());
        });
        g_object_unref(task);
    }

    GtkWidget* showActivity(bool historyOnly) {
        if (busy) return nullptr;
        rememberWorkspaceOutput(WorkspaceOutput::activity);
        auto modal = queryWindow("Activity", 820, 535);
        auto panel = new ActivityPanel{this, GTK_WINDOW(modal)};
        g_object_set_data_full(G_OBJECT(modal), "activity-panel", panel, +[](gpointer data) {
            delete static_cast<ActivityPanel*>(data);
        });
        const auto profile = std::ranges::find(profiles, activeProfile, &SavedConnection::id);
        panel->historyScope = profile != profiles.end() ? profile->name :
            (activeProfile.empty() ? "Scratch workspace" : "Previous workspace");
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(panel->modal, body);
        auto heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        auto title = label("Activity");
        gtk_widget_add_css_class(title, "title-2");
        gtk_widget_set_hexpand(title, true);
        gtk_box_append(GTK_BOX(heading), title);
        actionButton(heading, "Done", [window = panel->modal] { gtk_window_destroy(window); });
        gtk_box_append(GTK_BOX(body), heading);
        auto tabs = gtk_notebook_new();
        gtk_widget_set_vexpand(tabs, true);
        gtk_box_append(GTK_BOX(body), tabs);

        auto sessions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(sessions, 10);
        auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto endpointTitle = label(uri.empty() ? "Connect to PostgreSQL to inspect its sessions." : gtk_label_get_text(GTK_LABEL(endpoint)));
        gtk_widget_set_hexpand(endpointTitle, true);
        gtk_box_append(GTK_BOX(tools), endpointTitle);
        panel->refresh = actionButton(tools, "Refresh sessions", [this, panel] { refreshActivity(*panel); });
        gtk_widget_set_sensitive(panel->refresh, !uri.empty());
        gtk_box_append(GTK_BOX(sessions), tools);
        panel->sessionSummary = label(uri.empty() ? "" : "Refresh to take a snapshot of visible PostgreSQL sessions.");
        gtk_label_set_wrap(GTK_LABEL(panel->sessionSummary), true);
        gtk_box_append(GTK_BOX(sessions), panel->sessionSummary);
        panel->sessionError = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->sessionError), true);
        gtk_label_set_selectable(GTK_LABEL(panel->sessionError), true);
        gtk_box_append(GTK_BOX(sessions), panel->sessionError);
        panel->sessionViewport = gtk_scrolled_window_new();
        gtk_widget_set_vexpand(panel->sessionViewport, true);
        gtk_box_append(GTK_BOX(sessions), panel->sessionViewport);
        gtk_notebook_append_page(GTK_NOTEBOOK(tabs), sessions, label("Server sessions"));

        auto queries = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(queries, 10);
        auto filters = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        const char* scopes[] = {"Current connection", "All connections", nullptr};
        panel->scope = gtk_drop_down_new_from_strings(scopes);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->scope), GTK_ACCESSIBLE_PROPERTY_LABEL, "History scope", -1);
        gtk_box_append(GTK_BOX(filters), panel->scope);
        panel->search = gtk_search_entry_new();
        gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(panel->search), "Search query history");
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->search), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search query history", -1);
        gtk_widget_set_hexpand(panel->search, true);
        gtk_box_append(GTK_BOX(filters), panel->search);
        panel->clear = actionButton(filters, "Clear history…", [panel] {
            const auto prompt = panel->allConnections() ? "Clear query history from all connections and the scratch workspace?" :
                "Clear all query history for " + panel->historyScope + "?";
            gtk_label_set_text(GTK_LABEL(panel->confirmText), prompt.c_str());
            gtk_revealer_set_reveal_child(GTK_REVEALER(panel->confirm), true);
        });
        gtk_box_append(GTK_BOX(queries), filters);
        panel->confirm = gtk_revealer_new();
        auto confirm = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        panel->confirmText = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->confirmText), true);
        gtk_widget_set_hexpand(panel->confirmText, true);
        gtk_box_append(GTK_BOX(confirm), panel->confirmText);
        actionButton(confirm, "Cancel", [panel] { gtk_revealer_set_reveal_child(GTK_REVEALER(panel->confirm), false); });
        auto clear = actionButton(confirm, "Clear history", [this, panel] {
            gtk_revealer_set_reveal_child(GTK_REVEALER(panel->confirm), false);
            gtk_label_set_text(GTK_LABEL(panel->error), "");
            try {
                if (!workspaceWritable) throw std::runtime_error("The query history file could not be read.");
                const auto others = panel->allConnections() ? store.otherQueryHistories(activeProfile) :
                    std::vector<StoredQueryHistory>{};
                store.saveWorkspace(activeProfile, workspaceSnapshot({}));
                history.clear();
                updateHome();
                size_t failed = 0;
                for (const auto& group : others) {
                    try { store.clearStoredQueryHistory(group.profileId); }
                    catch (const std::exception&) { ++failed; }
                }
                if (failed) throw std::runtime_error("Could not clear history for " + std::to_string(failed) + " workspaces.");
            } catch (const std::exception& error) {
                gtk_label_set_text(GTK_LABEL(panel->error), error.what());
            }
            if (panel->allConnections()) reloadActivityHistory(*panel);
            renderActivityHistory(*panel);
        });
        gtk_widget_add_css_class(clear, "destructive-action");
        gtk_revealer_set_child(GTK_REVEALER(panel->confirm), confirm);
        gtk_box_append(GTK_BOX(queries), panel->confirm);
        panel->historySummary = label("");
        gtk_box_append(GTK_BOX(queries), panel->historySummary);
        panel->error = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->error), true);
        gtk_label_set_selectable(GTK_LABEL(panel->error), true);
        gtk_box_append(GTK_BOX(queries), panel->error);
        panel->entries = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
        gtk_box_append(GTK_BOX(queries), scroller(panel->entries));
        gtk_notebook_append_page(GTK_NOTEBOOK(tabs), queries, label("Query history"));
        gtk_notebook_set_current_page(GTK_NOTEBOOK(tabs), historyOnly ? 1 : 0);
        g_signal_connect_swapped(panel->search, "changed", G_CALLBACK(+[](ActivityPanel* panel) {
            panel->owner->renderActivityHistory(*panel);
        }), panel);
        g_signal_connect(panel->scope, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto& panel = *static_cast<ActivityPanel*>(data);
            gtk_revealer_set_reveal_child(GTK_REVEALER(panel.confirm), false);
            gtk_label_set_text(GTK_LABEL(panel.error), "");
            if (panel.allConnections()) panel.owner->reloadActivityHistory(panel);
            panel.owner->renderActivityHistory(panel);
        }), panel);
        renderActivityHistory(*panel);
        gtk_window_present(panel->modal);
        if (!historyOnly) refreshActivity(*panel);
        return modal;
    }

    void showCatalogue(std::string heading, const char* statement) {
        if (uri.empty()) return;
        execute(uri, [statement](Database& db) {
            return db.query(statement);
        }, [this, heading = std::move(heading)](Result result) {
            switchHome(false);
            gtk_label_set_text(GTK_LABEL(title), heading.c_str());
            show(std::move(result));
            const auto count = displayed.rows.size();
            rememberTableTab(Database::connectionFields(sourceUri).database + " / Activity", heading, "Report",
                std::to_string(count) + (count == 1 ? " row" : " rows"));
        });
    }

    void openExtensions(std::string notice = {}) {
        if (busy) return;
        auto modal = showExtensionInventory({}, notice, false);
        if (!uri.empty()) refreshExtensionInventory(GTK_WINDOW(modal), std::move(notice));
    }
