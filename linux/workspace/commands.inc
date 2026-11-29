// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    GtkWidget* queryWindow(const char* heading, int width, int height) const {
        auto modal = gtk_window_new();
        gtk_window_set_title(GTK_WINDOW(modal), heading);
        gtk_window_set_default_size(GTK_WINDOW(modal), width, height);
        gtk_window_set_transient_for(GTK_WINDOW(modal), GTK_WINDOW(window));
        gtk_window_set_destroy_with_parent(GTK_WINDOW(modal), true);
        gtk_window_set_modal(GTK_WINDOW(modal), true);
        return modal;
    }

    // Engine workspaces are pages of the main window, under the same header and status bar. A page is built once
    // and kept for the rest of the session, as the old hide-on-close windows were; leaving it asks the view first.
    template<class View>
    GtkWidget* openEngineWorkspace(View*& view, const char* key, const char* engine, const char* title) {
        if (busy || !mainPages) return nullptr;
        if (!view) {
            auto created = new View(GTK_WINDOW(window), G_APPLICATION(app), &engineConnections);
            created->show();
            auto frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
            gtk_widget_add_css_class(frame, "engine-page");
            auto crumbs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_widget_add_css_class(crumbs, "engine-crumbs");
            auto back = gtk_button_new();
            auto backContent = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_box_append(GTK_BOX(backContent), gtk_image_new_from_icon_name("go-previous-symbolic"));
            gtk_box_append(GTK_BOX(backContent), gtk_label_new("Survey Office"));
            gtk_button_set_child(GTK_BUTTON(back), backContent);
            gtk_widget_add_css_class(back, "flat");
            gtk_widget_set_tooltip_text(back, "Back to Survey Office (Ctrl+1)");
            g_signal_connect_swapped(back, "clicked", G_CALLBACK(+[](Workspace* self) { self->switchHome(true); }), this);
            gtk_box_append(GTK_BOX(crumbs), back);
            auto separator = label("/");
            gtk_widget_add_css_class(separator, "dim-label");
            gtk_box_append(GTK_BOX(crumbs), separator);
            gtk_box_append(GTK_BOX(crumbs), label(title));
            gtk_box_append(GTK_BOX(frame), crumbs);
            // Scroll rather than grow the main window when a page needs more height than the window has.
            auto body = gtk_scrolled_window_new();
            gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(body), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
            gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(body), created->pageRoot);
            gtk_widget_set_vexpand(body, true);
            gtk_box_append(GTK_BOX(frame), body);
            struct Owner { Workspace* workspace; View* view; View** slot; std::string key; };
            // The view lives as long as its root widget, which a running engine task keeps alive.
            g_object_set_data(G_OBJECT(created->pageRoot), key, created);
            g_object_set_data_full(G_OBJECT(created->pageRoot), "engine-owner", new Owner{this, created, &view, key}, +[](gpointer data) {
                std::unique_ptr<Owner> owner(static_cast<Owner*>(data));
                std::erase_if(owner->workspace->enginePages, [&](const auto& slot) { return slot.key == owner->key; });
                if (*owner->slot == owner->view) *owner->slot = nullptr;
                delete owner->view;
            });
            created->identityChanged = [this] { showEngineStatus(); };
            gtk_stack_add_named(GTK_STACK(mainPages), frame, key);
            enginePages.push_back({key, engine, frame, created, [created] { return created->requestClose(); }});
            view = created;
        }
        if (!showEnginePage(key)) return nullptr;
        return view->pageRoot;
    }

    const EngineSlot* visibleEngine() const {
        if (!mainPages) return nullptr;
        auto child = gtk_stack_get_visible_child(GTK_STACK(mainPages));
        auto match = std::ranges::find(enginePages, child, &EngineSlot::frame);
        return match == enginePages.end() ? nullptr : &*match;
    }

    // Asks the visible engine page to let go (it may be finishing a read). True when nothing blocks leaving.
    bool leaveEnginePage() {
        auto current = visibleEngine();
        if (!current) return true;
        if (!current->close()) return false;
        current->view->pageShown = false;
        gtk_widget_set_visible(pgToolbar, true);
        gtk_widget_set_visible(pgHeaderScope, true);
        gtk_widget_set_visible(engineHeaderScope, false);
        gtk_widget_set_visible(status, true);
        gtk_widget_set_visible(engineStatus, false);
        return true;
    }

    bool showEnginePage(const std::string& key) {
        auto slot = std::ranges::find(enginePages, key, &EngineSlot::key);
        if (slot == enginePages.end()) return false;
        if (visibleEngine() != &*slot && !leaveEnginePage()) return false;
        gtk_stack_set_visible_child(GTK_STACK(mainPages), slot->frame);
        slot->view->pageShown = true;
        gtk_widget_set_visible(pgToolbar, false);
        gtk_widget_set_visible(pgHeaderScope, false);
        gtk_widget_set_visible(engineHeaderScope, true);
        gtk_widget_set_visible(status, false);
        gtk_widget_set_visible(engineStatus, true);
        gtk_button_set_label(GTK_BUTTON(homeToggle), "Home");
        showEngineStatus();
        return true;
    }

    // Status bar and title bar scope for the visible engine page: "MongoDB / outfitters · Read-only".
    void showEngineStatus() {
        auto current = visibleEngine();
        if (!current) return;
        const auto& identity = current->view->connectedIdentity;
        std::string scope;
        if (identity.empty()) scope = std::string(engineDisplayName(current->engine)) + " / Not connected";
        else if (current->engine == "mysql" || current->engine == "cql") {
            // These identities already lead with the engine ("MariaDB · host:3306/db").
            scope = identity;
            if (auto separator = scope.find(" · "); separator != std::string::npos) scope.replace(separator, 3, " / ");
        } else scope = std::string(engineDisplayName(current->engine)) + " / " + identity;
        const auto& saved = current->view->saved;
        const auto active = saved && !saved->activeConnection().empty() ? engineConnections.find(saved->activeConnection()) : std::nullopt;
        gtk_label_set_text(GTK_LABEL(engineHeaderScope), (scope + "  ·  Read-only").c_str());
        gtk_label_set_text(GTK_LABEL(engineStatus), (scope + (active && active->production ? " · Production" : "") + " · Read-only").c_str());
    }

    EnginePage* openEngine(const std::string& engine) {
        if (engine == "mongodb" && openMongoWorkspace()) return mongoView;
        if (engine == "redis" && openRedisWorkspace()) return redisView;
        if (engine == "sqlite" && openSqliteWorkspace()) return sqliteView;
        if (engine == "mysql" && openMySqlWorkspace()) return mySqlView;
        if (engine == "arango" && openArangoWorkspace()) return arangoView;
        if (engine == "cql" && openCqlWorkspace()) return cqlView;
        return nullptr;
    }

    // Survey Office and the command palette: open that engine's page and connect with the saved connection.
    void openEngineConnection(const std::string& id) {
        const auto item = engineConnections.find(id);
        if (!item) return;
        auto view = openEngine(item->engine);
        if (view && view->saved) view->saved->choose(id);
    }

    GtkWidget* openMongoWorkspace() {
        return openEngineWorkspace(mongoView, "mongo-workspace", "mongodb", "MongoDB");
    }

    GtkWidget* openRedisWorkspace() {
        return openEngineWorkspace(redisView, "redis-workspace", "redis", "Redis");
    }

    GtkWidget* openSqliteWorkspace() {
        return openEngineWorkspace(sqliteView, "sqlite-workspace", "sqlite", "SQLite");
    }

    GtkWidget* openMySqlWorkspace() {
        return openEngineWorkspace(mySqlView, "mysql-workspace", "mysql", "MySQL and MariaDB");
    }

    GtkWidget* openCqlWorkspace() {
        return openEngineWorkspace(cqlView, "cql-workspace", "cql", "Cassandra and ScyllaDB");
    }

    GtkWidget* openArangoWorkspace() {
        return openEngineWorkspace(arangoView, "arango-workspace", "arango", "ArangoDB");
    }

    GtkWidget* openCommands() {
        if (busy) return nullptr;
        std::vector<WorkspaceCommand> commands;
        auto add = [&](std::string name, std::string detail, std::function<void()> action, bool enabled = true) {
            if (enabled) commands.push_back({std::move(name), std::move(detail), std::move(action)});
        };
        const auto addressed = *gtk_editable_get_text(GTK_EDITABLE(entry)) != '\0';
        const auto connected = !uri.empty();
        const auto switchable = pending.empty();
        const auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        const auto hasQuery = page >= 0 && !SQLLanguage::trim(editorContents(queryTabs[page].editor)).empty();
        add("Home", "Survey Office", [this] { switchHome(true); });
        add("MongoDB collections", "Read-only workspace", [this] { openMongoWorkspace(); });
        add("Redis keys", "Read-only workspace", [this] { openRedisWorkspace(); });
        add("SQLite file", "Read-only workspace", [this] { openSqliteWorkspace(); });
        add("MySQL and MariaDB", "Read-only SQL workspace", [this] { openMySqlWorkspace(); });
        add("ArangoDB collections", "Documents, edges and named graphs", [this] { openArangoWorkspace(); });
        add("Cassandra and ScyllaDB", "CQL tables, keys and TTL", [this] { openCqlWorkspace(); });
        for (const auto& item : engineConnections.all())
            add("Connect to " + item.name, std::string(engineDisplayName(item.engine, item.address)) + " · Saved connection",
                [this, id = item.id] { openEngineConnection(id); });
        add("Open workbench", "Tables and queries", [this] { switchHome(false); });
        add("New SQL tab", "Query", [this] { switchHome(false); addTab(); gtk_widget_grab_focus(queryTabs.back().editor); });
        add("New connection", "Connections", [this] { showConnectionEditor(); }, profileStoreReady);
        add("Connection library", "Connections", [this] { showConnections(); }, profileStoreReady);
        add("Connect to PostgreSQL", "Connections", [this] { open(); }, addressed && switchable);
        add("Test connection", "Connections", [this] { testConnection(); }, addressed);
        add(connectedProfile() ? "Edit current profile" : "Save current profile", "Connections",
            [this] { gtk_menu_button_popup(GTK_MENU_BUTTON(profileSave)); }, connected && profileStoreReady);
        add("Disconnect", "Connections", [this] { disconnect(); }, connected && switchable);
        add("Configure SSH", "Connections", [this] { configureSsh(); });
        add("Refresh schema", "Object explorer", [this] { refreshSchema(); }, connected);
        add("Refresh table view", "Tables", [this] { refreshTableView(); }, canRefreshTableView());
        add("Run current statement", "Query", [this] { switchHome(false); query(false); }, connected && hasQuery);
        add("Run all statements", "Query", [this] { switchHome(false); query(false, true); }, connected && hasQuery);
        add("Show SQL results", "Query", [this, page] { switchHome(false); showTab(page); }, page >= 0);
        add("Explain query plan", "Query", [this] { switchHome(false); query(true); }, connected && hasQuery);
        add("Format SQL", "Query", [this] { switchHome(false); formatSQL(); }, hasQuery);
        add("Complete SQL", "Query and completions", [this] { switchHome(false); completeSQL(); }, page >= 0);
        add("Save snippet", "Query", [this] { queryDetails(true); }, hasQuery);
        add("Reopen closed query", "Query", [this] { reopenTab(); }, !library.closed.empty());
        add("Move tab left", "Query", [this] { moveActiveTab(-1); }, page > 0);
        add("Move tab right", "Query", [this] { moveActiveTab(1); },
            page >= 0 && static_cast<size_t>(page + 1) < queryTabs.size());
        add("Query library", "Query and saved snippets", [this] { showQueryLibrary(); });
        add("Query history", "Activity", [this] { showActivity(true); });
        add("Chart results", "Results", [this] { openNewChart(); }, !visibleResultRows.empty());
        add("Saved charts", "Query", [this] { showSavedCharts(); },
            page >= 0 && !queryTabs[page].charts.empty());
        add("Open SQL file", "Query", [this] { openSQLFile(); });
        add("Save SQL file", "Query", [this] { saveSQLFile(); }, page >= 0);
        add("Export CSV", "Results", [this] { exportRows(false); }, !displayed.columns.empty());
        add("Export JSON", "Results", [this] { exportRows(true); }, !displayed.columns.empty());
        add("Copy selected row as JSON", "Results", [this] { copySelectedRow(); }, selectedRow < displayed.rows.size());
        add("Copy selection", "Results and table rows", [this] { copyResultSelection(); },
            !checkedRows.empty() || selectedRow < displayed.rows.size());
        add("Extensions", "PostgreSQL extension inventory", [this] { openExtensions(); });
        for (const auto& item : installedDestinations)
            add(item.title, "In this database", [this, name = item.name] { openInstalledExtension(name); });
        add("Current sessions", "Activity", [this] { showActivity(false); });
        add("Largest tables", "Activity", [this] { showCatalogue("Largest tables", Database::largestTables); }, connected);
        add("Indexes with zero scans", "Activity", [this] {
            showCatalogue("Indexes with zero scans", Database::idleIndexes);
        }, connected);
        add("Query this table in SQL", "Tables", [this] { openTableDraft(); }, selection >= 0);
        add("Resume last table", "Tables", [this] { switchHome(false); resumeLastRelation(); },
            connected && !activeProfile.empty() && lastRelation.has_value());
        add("Relationship diagram", "Tables and foreign keys", [this] { openRelationships(); }, selection >= 0);
        add("Table overview", "Tables", [this] { switchHome(false); inspect(RelationSection::overview); },
            connected && selection >= 0);
        add("Follow foreign key", "Tables and foreign keys", [this] { switchHome(false); openReferences(); },
            connected && resultRelation && selectedRow < displayed.rows.size());
        if (switchable) {
            for (auto index : ConnectionLibrary::ordered(profiles)) {
                const auto& profile = profiles[index];
                auto name = profile.displayName();
                if (std::ranges::count_if(profiles, [&](const auto& candidate) { return candidate.name == profile.name; }) > 1)
                    name += " · " + profile.id.substr(0, 8);
                auto detail = "Saved connection · " + Database::profileEndpoint(profile.address);
                if (!profile.tag.empty()) detail += " · " + profile.tag;
                add("Connect / " + name, detail, [this, id = profile.id] { prepareSavedConnection(id); });
            }
        }
        for (const auto& table : relations)
            add("Browse / " + table.schema + "." + table.name, "Table · " + table.schema,
                [this, table] { switchHome(false); openRelationshipTable(table); });
        for (size_t index = 0; index < queryTabs.size(); ++index) {
            const auto& tab = queryTabs[index];
            if (tab.favorite) add("Favorite / " + tab.title, "Query tab " + std::to_string(index + 1), [this, index] {
                switchHome(false);
                gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook), index);
                gtk_widget_grab_focus(queryTabs[index].editor);
            });
        }
        auto modal = queryWindow("Commands", 590, 430);
        CommandPalette::show(GTK_WINDOW(modal), std::move(commands));
        return modal;
    }

    void openRelationshipTable(const Relation& table, RelationSection page = RelationSection::rows,
                               std::optional<size_t> requestedPage = {}) {
        auto found = std::find_if(relations.begin(), relations.end(), [&](const Relation& item) {
            return item.schema == table.schema && item.name == table.name;
        });
        int index = static_cast<int>(found - relations.begin());
        if (found == relations.end()) {
            const auto group = std::find_if(relations.rbegin(), relations.rend(), [&](const Relation& item) {
                return item.schema == table.schema;
            });
            if (group != relations.rend()) index = static_cast<int>(group.base() - relations.begin());
            relations.insert(relations.begin() + index, table);
            insertExplorerRow(table, index);
        }
        const auto filter = ResultGridOptions::fold(gtk_editable_get_text(GTK_EDITABLE(explorerSearch)));
        if (ResultGridOptions::fold(table.schema + "." + table.name).find(filter) == std::string::npos) {
            gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "");
            gtk_list_box_invalidate_filter(GTK_LIST_BOX(objects));
        }
        restoringRelationSelection = true;
        gtk_list_box_select_row(GTK_LIST_BOX(objects), gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), index));
        restoringRelationSelection = false;
        inspect(page, requestedPage);
    }

    void resumeWorkspaceOutput() {
        if (busy || uri.empty() || activeProfile.empty()) return;
        if (resumeWorkspaceTool()) return;
        if (lastOutput == WorkspaceOutput::table && lastRelation) {
            resumeLastRelation();
            return;
        }
        const std::string notice = lastOutput == WorkspaceOutput::vectorLab ?
            "Vector Lab is unavailable on this connection. Showing SQL results." : gtk_label_get_text(GTK_LABEL(status));
        const auto tab = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (tab >= 0) showTab(tab, false);
        gtk_label_set_text(GTK_LABEL(status), notice.c_str());
    }

    bool resumeWorkspaceTool() {
        if (lastOutput == WorkspaceOutput::activity) {
            showActivity(false);
            return true;
        }
        if (lastOutput == WorkspaceOutput::vectorLab && vectorLabInstalled()) {
            openVectorLab();
            return true;
        }
        return false;
    }

    void resumeLastRelation() {
        if (busy || uri.empty() || activeProfile.empty() || !lastRelation) return;
        const auto bookmark = *lastRelation;
        auto loaded = std::ranges::find_if(relations, [&](const Relation& relation) {
            return relation.schema == bookmark.schema && relation.name == bookmark.name;
        });
        if (loaded != relations.end()) {
            openRelationshipTable(*loaded, bookmark.section, 0);
            return;
        }
        execute(uri, [bookmark](Database& db) {
            try {
                return db.visibleRelation(bookmark);
            } catch (const std::exception& error) {
                throw std::runtime_error(std::string("Could not restore the previous table. ") + error.what());
            }
        }, [this, bookmark](Result result) {
            if (result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(status), "Previous table unavailable. Choose a relation or run SQL.");
                return;
            }
            const auto& row = result.rows.front();
            openRelationshipTable(Database::catalogueRelation(row), bookmark.section, 0);
        });
    }
