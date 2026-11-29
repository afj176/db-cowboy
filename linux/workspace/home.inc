// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
// Home (the Trail Map design · Screens · Home / Welcome, Main.dc.html): Rowdy, "Where to today?", recent connections and
// the engines to connect to. The PostgreSQL database facts that used to live here are in the inspector.
    static constexpr std::array homeEngines{
        std::pair{"postgresql", "PostgreSQL"}, std::pair{"mongodb", "MongoDB"}, std::pair{"redis", "Redis"},
        std::pair{"sqlite", "SQLite"}, std::pair{"mysql", "MySQL · MariaDB"}, std::pair{"arango", "ArangoDB"},
        std::pair{"cql", "Cassandra · ScyllaDB"}};

    static std::string engineTitle(const std::string& engine) {
        for (const auto& [key, name] : homeEngines) if (engine == key) return name;
        return "Database";
    }

    static std::string engineCode(const std::string& engine) {
        if (engine == "postgresql") return "PG";
        if (engine == "mongodb") return "MG";
        if (engine == "redis") return "RD";
        if (engine == "sqlite") return "SQ";
        if (engine == "mysql") return "MY";
        if (engine == "arango") return "AR";
        if (engine == "cql") return "CQ";
        return "DB";
    }

    // The engine a pasted connection string belongs to; empty when it is not one.
    static std::string engineForAddress(const std::string& text) {
        const auto starts = [&](const char* prefix) { return g_str_has_prefix(text.c_str(), prefix); };
        if (starts("postgresql://") || starts("postgres://")) return "postgresql";
        if (starts("mongodb://") || starts("mongodb+srv://")) return "mongodb";
        if (starts("redis://") || starts("rediss://")) return "redis";
        if (starts("mysql://") || starts("mariadb://")) return "mysql";
        if (starts("cassandra://") || starts("scylla://")) return "cql";
        if (starts("http://") || starts("https://")) return "arango";
        if (text.find('\n') == std::string::npos && (g_str_has_suffix(text.c_str(), ".db") || g_str_has_suffix(text.c_str(), ".sqlite") ||
            g_str_has_suffix(text.c_str(), ".sqlite3"))) return "sqlite";
        return {};
    }

    // "localhost:5432 / outfitters", "cache.internal:6380 · db 0", "~/Documents/field-notes.db".
    static std::string compactEndpoint(const std::string& engine, const std::string& address) {
        if (engine == "postgresql") {
            try {
                const auto fields = Database::connectionFields(address);
                return (fields.host.empty() ? std::string("local socket") : fields.host) + (fields.port.empty() ? "" : ":" + fields.port) +
                    (fields.database.empty() ? "" : " / " + fields.database);
            } catch (const std::exception&) { return address; }
        }
        if (engine == "sqlite") {
            const std::string home = g_get_home_dir();
            return address.starts_with(home + "/") ? "~" + address.substr(home.size()) : address;
        }
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(address.c_str(),
            static_cast<GUriFlags>(G_URI_FLAGS_NON_DNS | G_URI_FLAGS_ENCODED), nullptr), g_uri_unref);
        if (!uri || !g_uri_get_host(uri.get())) {
            const auto scheme = address.find("://");
            return scheme == std::string::npos ? address : address.substr(scheme + 3);
        }
        std::string text = g_uri_get_host(uri.get());
        if (g_uri_get_port(uri.get()) > 0) text += ":" + std::to_string(g_uri_get_port(uri.get()));
        std::string path = g_uri_get_path(uri.get());
        if (path.starts_with("/")) path.erase(0, 1);
        if (!path.empty()) text += engine == "redis" ? " · db " + path : " / " + path;
        return text;
    }

    // "2 min ago", "Yesterday", "Mon", "Nov 21".
    static std::string relativeTime(gint64 when) {
        if (when <= 0) return {};
        const auto now = g_get_real_time();
        const auto minutes = (now - when) / (60 * G_TIME_SPAN_SECOND);
        if (minutes < 1) return "Just now";
        if (minutes < 60) return std::to_string(minutes) + " min ago";
        if (minutes < 24 * 60) return std::to_string(minutes / 60) + " h ago";
        const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> date(g_date_time_new_from_unix_local(when / G_TIME_SPAN_SECOND), g_date_time_unref);
        if (!date) return {};
        if (minutes < 48 * 60) return "Yesterday";
        const std::unique_ptr<char, decltype(&g_free)> text(g_date_time_format(date.get(), minutes < 7 * 24 * 60 ? "%a" : "%b %e"), g_free);
        std::string result = text ? text.get() : "";
        if (auto doubled = result.find("  "); doubled != std::string::npos) result.erase(doubled, 1);
        return result;
    }

    void buildHome() {
        auto body = vbox(36, "home");
        auto clamp = adw_clamp_new();
        adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 1120);
        adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), 1120);
        adw_clamp_set_child(ADW_CLAMP(clamp), body);

        auto hero = hbox(40);
        gtk_box_append(GTK_BOX(hero), rowdyArt("01-welcome", 200));
        auto words = vbox(14);
        gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
        homeEyebrow = uppercase(label("Welcome back"));
        gtk_widget_add_css_class(homeEyebrow, "home-eyebrow");
        gtk_box_append(GTK_BOX(words), homeEyebrow);
        auto heading = label("Where to today?");
        gtk_widget_add_css_class(heading, "home-heading");
        gtk_box_append(GTK_BOX(words), heading);
        auto intro = label("Pick up a saved connection, or open a new one. Every database gets the same workspace: "
            "tabs, an object list and an inspector.");
        gtk_widget_add_css_class(intro, "home-body");
        gtk_label_set_wrap(GTK_LABEL(intro), true);
        gtk_label_set_max_width_chars(GTK_LABEL(intro), 62);
        gtk_box_append(GTK_BOX(words), intro);
        auto actions = hbox(10);
        gtk_widget_set_margin_top(actions, 6);
        auto create = actionButton(actions, "", [this] { showNewConnection(); });
        auto createContent = hbox(8);
        gtk_box_append(GTK_BOX(createContent), gtk_image_new_from_icon_name("list-add-symbolic"));
        gtk_box_append(GTK_BOX(createContent), label("New connection"));
        gtk_button_set_child(GTK_BUTTON(create), createContent);
        gtk_widget_add_css_class(create, "suggested-action");
        gtk_widget_add_css_class(create, "big");
        auto sqlite = actionButton(actions, "Open a SQLite file", [this] { openSqliteFile(); });
        gtk_widget_add_css_class(sqlite, "big");
        gtk_box_append(GTK_BOX(words), actions);
        gtk_box_append(GTK_BOX(hero), words);
        gtk_box_append(GTK_BOX(body), hero);

        auto cards = gtk_grid_new();
        gtk_grid_set_column_homogeneous(GTK_GRID(cards), true);
        gtk_grid_set_column_spacing(GTK_GRID(cards), 24);
        auto recent = vbox(6, "card");
        gtk_widget_add_css_class(recent, "home-card");
        gtk_widget_set_valign(recent, GTK_ALIGN_START);
        auto recentHeading = hbox(8);
        gtk_widget_set_margin_bottom(recentHeading, 8);
        auto recentTitle = label("Recent connections");
        gtk_widget_add_css_class(recentTitle, "home-card-title");
        gtk_widget_set_hexpand(recentTitle, true);
        gtk_box_append(GTK_BOX(recentHeading), recentTitle);
        auto manage = actionButton(recentHeading, "Manage", [this] { showConnections(); });
        gtk_widget_add_css_class(manage, "home-link");
        gtk_widget_set_tooltip_text(manage, "Connection library");
        gtk_box_append(GTK_BOX(recent), recentHeading);
        homeRecentConnections = vbox(2);
        gtk_box_append(GTK_BOX(recent), homeRecentConnections);
        gtk_grid_attach(GTK_GRID(cards), recent, 0, 0, 3, 1);

        auto engines = vbox(14, "card");
        gtk_widget_add_css_class(engines, "home-card");
        gtk_widget_set_valign(engines, GTK_ALIGN_START);
        auto enginesTitle = label("Connect to");
        gtk_widget_add_css_class(enginesTitle, "home-card-title");
        gtk_box_append(GTK_BOX(engines), enginesTitle);
        auto tiles = gtk_grid_new();
        gtk_grid_set_column_homogeneous(GTK_GRID(tiles), true);
        gtk_grid_set_column_spacing(GTK_GRID(tiles), 10);
        gtk_grid_set_row_spacing(GTK_GRID(tiles), 10);
        for (size_t index = 0; index < homeEngines.size(); ++index) {
            const auto [engine, name] = homeEngines[index];
            auto tile = gtk_button_new();
            auto content = hbox(12);
            auto glyph = engineGlyph(engine, engineCode(engine), 28);
            gtk_widget_add_css_class(glyph, "small");
            gtk_box_append(GTK_BOX(content), glyph);
            auto title = label(name);
            gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
            gtk_box_append(GTK_BOX(content), title);
            gtk_button_set_child(GTK_BUTTON(tile), content);
            gtk_widget_add_css_class(tile, "engine-tile");
            const auto tip = std::string("New ") + name + " connection";
            gtk_widget_set_tooltip_text(tile, tip.c_str());
            g_object_set_data(G_OBJECT(tile), "engine", const_cast<char*>(engine));
            g_signal_connect(tile, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                static_cast<Workspace*>(data)->showNewConnection(static_cast<const char*>(g_object_get_data(G_OBJECT(button), "engine")));
            }), this);
            const bool last = index + 1 == homeEngines.size() && homeEngines.size() % 2 == 1;
            gtk_grid_attach(GTK_GRID(tiles), tile, static_cast<int>(index % 2), static_cast<int>(index / 2), last ? 2 : 1, 1);
        }
        gtk_box_append(GTK_BOX(engines), tiles);
        auto hint = label("Paste any connection string into the search bar and DB Cowboy picks the engine for you.");
        gtk_widget_add_css_class(hint, "home-hint");
        gtk_label_set_wrap(GTK_LABEL(hint), true);
        gtk_label_set_max_width_chars(GTK_LABEL(hint), 40);
        gtk_box_append(GTK_BOX(engines), hint);
        gtk_grid_attach(GTK_GRID(cards), engines, 3, 0, 2, 1);
        gtk_box_append(GTK_BOX(body), cards);

        auto note = hbox(12, "home-note");
        auto lock = gtk_image_new_from_icon_name("changes-prevent-symbolic");
        gtk_widget_add_css_class(lock, "read-only-note");
        gtk_box_append(GTK_BOX(note), lock);
        auto noteText = gtk_label_new(nullptr);
        gtk_label_set_markup(GTK_LABEL(noteText), "New connections open <b>read-only</b>. Turn on editing per session when you "
            "mean it; every change is reviewed before it runs.");
        gtk_label_set_wrap(GTK_LABEL(noteText), true);
        gtk_label_set_xalign(GTK_LABEL(noteText), 0);
        gtk_box_append(GTK_BOX(note), noteText);
        gtk_box_append(GTK_BOX(body), note);

        homePage = scroller(clamp);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(homePage), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
        gtk_widget_add_css_class(homePage, "home-page");
        gtk_stack_add_named(GTK_STACK(mainPages), homePage, "home");
    }

    void refreshRecentConnections() {
        auto items = savedConnections();
        std::erase_if(items, [](const RailItem& item) { return item.when <= 0; });
        std::ranges::stable_sort(items, std::greater{}, &RailItem::when);
        if (items.size() > 5) items.resize(5);
        std::string signature = std::to_string(profiles.size() + engineConnections.all().size());
        for (const auto& item : items) signature += "|" + item.id + "/" + item.name + "/" + relativeTime(item.when);
        if (signature == homeConnectionSignature) return;
        homeConnectionSignature = signature;
        gtk_label_set_text(GTK_LABEL(homeEyebrow), profiles.empty() && engineConnections.all().empty() ? "Welcome" : "Welcome back");
        while (auto child = gtk_widget_get_first_child(homeRecentConnections)) gtk_box_remove(GTK_BOX(homeRecentConnections), child);
        for (const auto& item : items) {
            std::string detail = item.engineName;
            bool production = false;
            if (item.id.starts_with("pg:")) {
                const auto profile = std::ranges::find(profiles, item.id.substr(3), &SavedConnection::id);
                if (profile != profiles.end()) {
                    detail += " · " + compactEndpoint("postgresql", profile->address);
                    production = profile->production;
                }
            } else if (const auto saved = engineConnections.find(item.id.substr(7))) {
                detail += " · " + compactEndpoint(saved->engine, saved->address);
                production = saved->production;
            }
            auto row = actionButton(homeRecentConnections, "", [this, id = item.id] { activateRailItem(id); });
            gtk_widget_add_css_class(row, "recent-row");
            auto content = hbox(14);
            gtk_box_append(GTK_BOX(content), engineGlyph(item.engine, badgeGlyph(item.name), 34));
            auto text = vbox(1);
            gtk_widget_set_hexpand(text, true);
            auto nameLine = hbox(8);
            auto name = label(item.name);
            gtk_widget_add_css_class(name, "recent-name");
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            gtk_box_append(GTK_BOX(nameLine), name);
            if (production) {
                auto badge = uppercase(gtk_label_new("Production"));
                gtk_widget_add_css_class(badge, "production-badge");
                gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
                gtk_box_append(GTK_BOX(nameLine), badge);
            }
            gtk_box_append(GTK_BOX(text), nameLine);
            auto line = label(detail);
            gtk_widget_add_css_class(line, "recent-detail");
            gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_END);
            gtk_box_append(GTK_BOX(text), line);
            gtk_box_append(GTK_BOX(content), text);
            auto when = label(relativeTime(item.when));
            gtk_widget_add_css_class(when, "recent-time");
            gtk_box_append(GTK_BOX(content), when);
            gtk_button_set_child(GTK_BUTTON(row), content);
            gtk_widget_set_tooltip_text(row, (item.name + " · " + detail).c_str());
        }
        if (items.empty()) {
            auto empty = hbox(16, "empty-state");
            gtk_box_append(GTK_BOX(empty), rowdyArt("07-empty-search", 96));
            auto text = vbox(4);
            gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
            auto none = label("No saved connections yet.");
            gtk_widget_add_css_class(none, "recent-name");
            gtk_box_append(GTK_BOX(text), none);
            auto hint = label("Connections you open appear here and on the rail.");
            gtk_widget_add_css_class(hint, "recent-detail");
            gtk_box_append(GTK_BOX(text), hint);
            gtk_box_append(GTK_BOX(empty), text);
            gtk_box_append(GTK_BOX(homeRecentConnections), empty);
        }
    }

    void updateHome() {
        if (!mainPages || closing) return;
        refreshRecentConnections();
        refreshHistoryList();
        refreshRail();
        const bool connected = !uri.empty();
        gtk_widget_set_sensitive(homeRecentConnections, !busy && pending.empty());
        gtk_widget_set_sensitive(homeInsights, !busy);
        auto database = gtk_stack_get_child_by_name(GTK_STACK(pgInspectorStack), "database");
        if (auto heading = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(database), "title"))) {
            const auto profile = connectedProfile();
            const auto name = !connected ? std::string("Not connected") :
                profile ? profile->name : Database::connectionFields(sourceUri).database;
            gtk_label_set_text(GTK_LABEL(heading), name.c_str());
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

    // Database facts for the inspector while no row is selected: largest tables, idle indexes, extensions.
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
            auto column = vbox(4);
            auto heading = uppercase(label(title));
            gtk_widget_add_css_class(heading, "caps");
            gtk_box_append(GTK_BOX(column), heading);
            gtk_box_append(GTK_BOX(homeInsights), column);
            return column;
        };
        auto detail = [](GtkWidget* card, const std::string& text, bool muted = false) {
            auto line = label(text);
            gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_END);
            gtk_widget_set_tooltip_text(line, text.c_str());
            gtk_widget_add_css_class(line, muted ? "fact-caption" : "fact-value");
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
            gtk_widget_add_css_class(button, "sidebar-link");
            auto title = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button)));
            gtk_label_set_xalign(title, 0);
            gtk_label_set_ellipsize(title, PANGO_ELLIPSIZE_END);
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
            auto manage = actionButton(extensions, "Manage extensions", [this] { openExtensions(); });
            gtk_widget_add_css_class(manage, "tool");
            gtk_widget_set_halign(manage, GTK_ALIGN_START);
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

    // Home's "Open a SQLite file": the SQLite workspace and its file picker.
    void openSqliteFile() {
        if (openSqliteWorkspace() && sqliteView) sqliteView->chooseFile();
    }
