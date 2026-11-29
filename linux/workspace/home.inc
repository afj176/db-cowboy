// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void buildHome() {
        homeConnectionItems.clear();
        homeQueryItems.clear();
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
        gtk_widget_set_halign(body, GTK_ALIGN_CENTER);
        pad(body, 24);
        auto heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
        gtk_box_append(GTK_BOX(heading), rowdyArt("01-welcome", 168));
        auto identity = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_widget_set_valign(identity, GTK_ALIGN_CENTER);
        auto title = label("Survey Office");
        gtk_widget_add_css_class(title, "survey-page-title");
        homeIdentity = label("");
        gtk_label_set_wrap(GTK_LABEL(homeIdentity), true);
        gtk_box_append(GTK_BOX(identity), title);
        gtk_box_append(GTK_BOX(identity), homeIdentity);
        gtk_box_append(GTK_BOX(heading), identity);
        gtk_widget_set_hexpand(identity, true);
        homeRefresh = actionButton(heading, "Refresh insights", [this] {
            resetHomeSnapshot();
            updateHome();
        });
        gtk_widget_set_valign(homeRefresh, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(body), heading);
        homeFactsLabel = label("");
        gtk_label_set_wrap(GTK_LABEL(homeFactsLabel), true);
        gtk_widget_add_css_class(homeFactsLabel, "dim-label");
        gtk_widget_set_visible(homeFactsLabel, false);
        gtk_box_append(GTK_BOX(body), homeFactsLabel);

        // PostgreSQL tools and connection management; the workspaces themselves are the cards below.
        homeRoutes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
        actionButton(homeRoutes, "Extensions", [this] { openExtensions(); });
        homeExtensionMenu = extensionMenu(homeRoutes);
        actionButton(homeRoutes, "Activity", [this] { showActivity(false); });
        homeConnections = actionButton(homeRoutes, "Connections", [this] { showConnections(); });
        homeNew = actionButton(homeRoutes, "New connection", [this] { showConnectionEditor(); });
        gtk_widget_add_css_class(homeNew, "suggested-action");
        gtk_box_append(GTK_BOX(body), homeRoutes);
        auto enginesHeading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_margin_top(enginesHeading, 6);
        gtk_box_append(GTK_BOX(enginesHeading), rowdyArt("02-choose-engine", 40));
        auto enginesTitle = label("Workspaces");
        gtk_widget_add_css_class(enginesTitle, "survey-caps");
        gtk_box_append(GTK_BOX(enginesHeading), enginesTitle);
        gtk_box_append(GTK_BOX(body), enginesHeading);
        // One card per workspace, PostgreSQL first, as the Windows edition's Survey Office: a name and one line.
        auto engines = gtk_flow_box_new();
        gtk_widget_add_css_class(engines, "home-cards");
        gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(engines), GTK_SELECTION_NONE);
        gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(engines), true);
        gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(engines), 2);
        gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(engines), 4);
        gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(engines), 10);
        gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(engines), 10);
        auto card = [&](const char* name, const char* detail, std::function<void()> open) {
            auto button = gtk_button_new();
            gtk_widget_add_css_class(button, "home-card");
            auto content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            auto title = label(name);
            gtk_widget_add_css_class(title, "home-card-name");
            auto line = label(detail);
            gtk_widget_add_css_class(line, "home-card-detail");
            gtk_label_set_wrap(GTK_LABEL(line), true);
            gtk_label_set_max_width_chars(GTK_LABEL(line), 30);
            gtk_label_set_lines(GTK_LABEL(line), 2);
            gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_END);
            gtk_widget_set_valign(line, GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(content), title);
            gtk_box_append(GTK_BOX(content), line);
            gtk_button_set_child(GTK_BUTTON(button), content);
            gtk_widget_set_size_request(button, 230, -1);
            gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, name,
                GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, detail, -1);
            g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                auto callback = *static_cast<std::function<void()>*>(data);
                callback();
            }), new std::function<void()>(std::move(open)), +[](gpointer data, GClosure*) {
                delete static_cast<std::function<void()>*>(data);
            }, GConnectFlags{});
            gtk_flow_box_append(GTK_FLOW_BOX(engines), button);
            gtk_widget_set_focusable(gtk_widget_get_parent(button), false);
            return button;
        };
        card("PostgreSQL", "Write SQL, read plans, chart results and keep your query tabs.", [this] {
            switchHome(false);
            if (auto editor = activeEditor()) gtk_widget_grab_focus(editor);
        });
        homeTables = card("PostgreSQL tables", "Browse rows, structure and relationships. Stage edits for review.", [this] {
            switchHome(false);
            gtk_widget_grab_focus(explorerSearch);
        });
        card("MongoDB", "Browse collections, run read-only queries and inspect typed BSON.", [this] { openMongoWorkspace(); });
        card("Redis", "Scan keys and inspect hash fields, values and expiration.", [this] { openRedisWorkspace(); });
        card("SQLite", "Open a local file, browse tables and read query plans.", [this] { openSqliteWorkspace(); });
        card("MySQL and MariaDB", "Browse schemas and run read-only SQL on either engine.", [this] { openMySqlWorkspace(); });
        card("ArangoDB", "Browse documents and edges and inspect named graphs.", [this] { openArangoWorkspace(); });
        card("Cassandra and ScyllaDB", "Browse CQL tables, partition and clustering keys and TTL.", [this] { openCqlWorkspace(); });
        gtk_box_append(GTK_BOX(body), engines);
        homeInsights = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
        gtk_box_set_homogeneous(GTK_BOX(homeInsights), true);
        gtk_widget_set_visible(homeInsights, false);
        gtk_box_append(GTK_BOX(body), homeInsights);

        auto recent = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 20);
        gtk_box_set_homogeneous(GTK_BOX(recent), true);
        auto recentGroup = [&](const char* title, const char* empty) {
            auto group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
            auto heading = label(title);
            gtk_widget_add_css_class(heading, "survey-caps");
            auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_box_append(GTK_BOX(group), heading);
            gtk_box_append(GTK_BOX(list), label(empty));
            gtk_box_append(GTK_BOX(group), list);
            gtk_box_append(GTK_BOX(recent), group);
            return list;
        };
        homeRecentConnections = recentGroup("Recent connections", "Opened connections will appear here.");
        homeRecentQueries = recentGroup("Recent queries", "Run a query to start your history.");
        gtk_box_append(GTK_BOX(body), recent);
        homePage = scroller(body);
        gtk_stack_add_named(GTK_STACK(mainPages), homePage, "home");
    }

    void updateHome() {
        if (!mainPages || gtk_stack_get_visible_child(GTK_STACK(mainPages)) != homePage) return;
        const bool connected = !uri.empty();
        gtk_widget_set_sensitive(homeRoutes, !busy);
        gtk_widget_set_sensitive(homeInsights, !busy);
        gtk_widget_set_visible(homeRefresh, connected);
        gtk_widget_set_sensitive(homeRefresh, !busy);
        gtk_widget_set_sensitive(homeTables, connected);
        for (auto button : {homeConnections, homeNew}) gtk_widget_set_sensitive(button, profileStoreReady);
        gtk_widget_set_sensitive(homeRecentConnections, !busy && pending.empty());
        gtk_widget_set_sensitive(homeRecentQueries, !busy);
        std::string identity = connected ? gtk_label_get_text(GTK_LABEL(endpoint)) : "Open a PostgreSQL connection to browse your database.";
        if (auto profile = connectedProfile()) identity += " · " + profile->displayName();
        gtk_label_set_text(GTK_LABEL(homeIdentity), identity.c_str());

        // PostgreSQL profiles and saved engine connections, most recent first, each labelled with its engine.
        struct RecentConnection { gint64 when; std::string id, title; };
        std::vector<RecentConnection> recent;
        for (const auto& profile : profiles) {
            if (profile.lastConnected) recent.push_back({profile.lastConnected, profile.id,
                "PostgreSQL · " + profile.displayName() + " · " + Database::profileEndpoint(profile.address)});
        }
        for (const auto& item : engineConnections.recent())
            recent.push_back({item.lastConnected, "engine:" + item.id, std::string(engineDisplayName(item.engine, item.address)) +
                " · " + (item.favorite ? "★ " : "") + item.name + (item.production ? " · Production" : "")});
        std::ranges::stable_sort(recent, std::greater{}, &RecentConnection::when);
        std::vector<std::pair<std::string, std::string>> connections;
        for (const auto& item : recent | std::views::take(6)) connections.emplace_back(item.id, item.title);
        if (connections != homeConnectionItems) {
            while (auto child = gtk_widget_get_first_child(homeRecentConnections))
                gtk_box_remove(GTK_BOX(homeRecentConnections), child);
            for (const auto& [id, title] : connections) {
                auto button = actionButton(homeRecentConnections, title, [this, id] {
                    if (id.starts_with("engine:")) openEngineConnection(id.substr(7));
                    else prepareSavedConnection(id);
                });
                auto text = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button)));
                gtk_label_set_ellipsize(text, PANGO_ELLIPSIZE_END);
            }
            if (connections.empty()) gtk_box_append(GTK_BOX(homeRecentConnections), label("Opened connections will appear here."));
            homeConnectionItems = std::move(connections);
        }

        std::vector<std::string> queries;
        for (const auto& entry : history | std::views::take(5)) queries.push_back(entry.sql);
        if (queries != homeQueryItems) {
            while (auto child = gtk_widget_get_first_child(homeRecentQueries))
                gtk_box_remove(GTK_BOX(homeRecentQueries), child);
            for (const auto& sql : queries) {
                auto button = actionButton(homeRecentQueries, sql, [this, sql] {
                    switchHome(false);
                    addTab(SQLDraft{"From history", sql});
                    gtk_widget_grab_focus(queryTabs.back().editor);
                });
                auto text = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button)));
                gtk_label_set_single_line_mode(text, true);
                gtk_label_set_ellipsize(text, PANGO_ELLIPSIZE_END);
            }
            if (queries.empty()) gtk_box_append(GTK_BOX(homeRecentQueries), label("Run a query to start your history."));
            homeQueryItems = std::move(queries);
        }

        if (!connected || homeFactsGeneration == homeRequest) return;
        const auto generation = homeRequest;
        homeFactsGeneration = generation;
        auto app = G_APPLICATION(this->app);
        g_application_hold(app);
        std::thread([this, app, generation, address = uri, secret = password, session = tunnel] {
            std::optional<DatabaseHomeSnapshot> snapshot;
            try { snapshot = Database(address, secret).homeSnapshot(); }
            catch (const std::exception&) {}
            struct HomeResponse { Workspace* workspace; GApplication* app; std::uint64_t generation; std::optional<DatabaseHomeSnapshot> snapshot; };
            g_idle_add(+[](gpointer data) -> gboolean {
                std::unique_ptr<HomeResponse> response(static_cast<HomeResponse*>(data));
                auto& home = *response->workspace;
                if (!home.closing && response->generation == home.homeRequest) {
                    if (response->snapshot) home.renderHomeSnapshot(*response->snapshot);
                    else {
                        gtk_label_set_text(GTK_LABEL(home.homeFactsLabel), "Database insights are unavailable.");
                        gtk_widget_set_visible(home.homeFactsLabel, true);
                    }
                }
                g_application_release(response->app);
                return G_SOURCE_REMOVE;
            }, new HomeResponse{this, app, generation, std::move(snapshot)});
        }).detach();
    }

    void resetHomeSnapshot() {
        ++homeRequest;
        gtk_widget_set_visible(homeFactsLabel, false);
        gtk_widget_set_visible(homeInsights, false);
    }

    void renderHomeSnapshot(const DatabaseHomeSnapshot& snapshot) {
        if (snapshot.overview && !snapshot.overview->rows.empty()) {
            const auto& row = snapshot.overview->rows.front();
            if (row.size() == 6) {
                const auto summary = row[3] + " tables · " + row[5] + " extensions · " + row[1] +
                    (row[4] == "0" ? "" : " · " + row[4] + " vector columns") + " · PostgreSQL " + row[2];
                gtk_label_set_text(GTK_LABEL(homeFactsLabel), summary.c_str());
                gtk_widget_set_visible(homeFactsLabel, true);
            }
        }
        while (auto child = gtk_widget_get_first_child(homeInsights)) gtk_box_remove(GTK_BOX(homeInsights), child);
        auto card = [&](const char* title) {
            auto column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
            auto heading = label(title);
            gtk_widget_add_css_class(heading, "heading");
            gtk_box_append(GTK_BOX(column), heading);
            gtk_widget_set_valign(column, GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(homeInsights), column);
            return column;
        };
        auto detail = [](GtkWidget* card, const std::string& text, bool muted = false) {
            auto line = label(text);
            gtk_label_set_max_width_chars(GTK_LABEL(line), 38);
            gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_END);
            gtk_widget_set_tooltip_text(line, text.c_str());
            if (muted) gtk_widget_add_css_class(line, "dim-label");
            gtk_box_append(GTK_BOX(card), line);
        };
        auto tables = card("Largest tables");
        if (!snapshot.largest) detail(tables, "Table sizes are unavailable.", true);
        else if (snapshot.largest->rows.empty()) detail(tables, "No readable tables.", true);
        else for (const auto& row : snapshot.largest->rows) {
            const auto qualified = row[0] + "." + row[1];
            auto button = actionButton(tables, qualified, [this, schema = row[0], name = row[1]] {
                openHomeTable(schema, name);
            });
            auto title = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button)));
            gtk_label_set_xalign(title, 0);
            gtk_label_set_ellipsize(title, PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(title, 38);
            gtk_widget_set_tooltip_text(button, qualified.c_str());
            detail(tables, row[2] + " total · About " + row[3] + " rows", true);
        }
        auto indexes = card("Indexes with zero scans");
        if (!snapshot.idle) detail(indexes, "Index statistics are unavailable.", true);
        else if (snapshot.idle->rows.empty()) detail(indexes, "No matching indexes.", true);
        else {
            if (!snapshot.idle->isNull(0, 4)) detail(indexes, "Statistics reset " + snapshot.idle->rows.front()[4], true);
            for (const auto& row : snapshot.idle->rows) {
                detail(indexes, row[2]);
                detail(indexes, row[0] + "." + row[1] + " · " + row[3], true);
            }
        }
        auto extensions = card("Installed extensions");
        if (!snapshot.extensions) detail(extensions, "Extension details are unavailable.", true);
        else {
            if (snapshot.extensions->rows.empty()) detail(extensions, "No extensions installed.", true);
            for (const auto& row : snapshot.extensions->rows) detail(extensions, row[0] + " · " + row[1]);
            actionButton(extensions, "Manage extensions", [this] { openExtensions(); });
        }
        gtk_widget_set_visible(homeInsights, true);
    }

    void openHomeTable(const std::string& schema, const std::string& name) {
        if (uri.empty() || busy) return;
        auto table = std::ranges::find_if(relations, [&](const Relation& relation) {
            return relation.schema == schema && relation.name == name;
        });
        if (table != relations.end()) {
            switchHome(false);
            openRelationshipTable(*table);
            return;
        }
        const RelationBookmark bookmark{schema, name, RelationSection::rows};
        execute(uri, [bookmark](Database& db) { return db.visibleRelation(bookmark); }, [this](Result result) {
            if (result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(status), "This table is no longer available to the current role.");
                return;
            }
            const auto& row = result.rows.front();
            switchHome(false);
            openRelationshipTable(Database::catalogueRelation(row));
        });
    }
