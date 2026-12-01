// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
// The shell (the Trail Map design · Layout): connection rail, sidebar, tab strip, object header, content, inspector and
// status bar. PostgreSQL and the six engine workspaces all render inside it.
    void restoreWindowPlacement() {
        WindowPlacement placement;
        try { placement = store.windowPlacement(); }
        catch (const std::exception& error) { g_message("Could not read the saved window placement: %s", error.what()); }
        gtk_window_set_default_size(GTK_WINDOW(window), placement.width, placement.height);
        if (placement.maximized) gtk_window_maximize(GTK_WINDOW(window));
    }

    void saveWindowPlacement(GtkWindow* mainWindow) {
        WindowPlacement placement;
        gtk_window_get_default_size(mainWindow, &placement.width, &placement.height);
        placement.maximized = gtk_window_is_maximized(mainWindow);
        try { store.saveWindowPlacement(placement); }
        catch (const std::exception& error) { g_message("Could not save the window placement: %s", error.what()); }
    }

    static GtkWidget* hbox(int spacing, const char* style = nullptr) {
        auto box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, spacing);
        if (style) gtk_widget_add_css_class(box, style);
        return box;
    }

    static GtkWidget* vbox(int spacing, const char* style = nullptr) {
        auto box = gtk_box_new(GTK_ORIENTATION_VERTICAL, spacing);
        if (style) gtk_widget_add_css_class(box, style);
        return box;
    }

    static GtkWidget* spacer() {
        auto widget = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(widget, true);
        return widget;
    }

    static GtkWidget* toolButton(const char* title) {
        auto button = gtk_button_new_with_label(title);
        gtk_widget_add_css_class(button, "tool");
        gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
        return button;
    }

    static GtkWidget* toolMenu(const char* title) {
        auto button = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(button), title);
        gtk_widget_add_css_class(button, "tool-menu");
        gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
        return button;
    }

    static GtkWidget* uppercase(GtkWidget* widget) { return uppercaseLabel(widget); }

    static GtkWidget* caps(const char* text) { return capsLabel(text); }

    // A search button: magnifier, hint, and the Ctrl K key hint on the right.
    GtkWidget* searchButton(const char* hint, const char* style, int width) {
        auto button = gtk_button_new();
        auto content = hbox(8);
        gtk_box_append(GTK_BOX(content), gtk_image_new_from_icon_name("system-search-symbolic"));
        auto text = label(hint);
        gtk_widget_set_hexpand(text, true);
        gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_END);
        gtk_box_append(GTK_BOX(content), text);
        auto keys = label("Ctrl K");
        gtk_widget_add_css_class(keys, "keys-hint");
        gtk_box_append(GTK_BOX(content), keys);
        gtk_button_set_child(GTK_BUTTON(button), content);
        gtk_widget_add_css_class(button, style);
        gtk_widget_set_size_request(button, width, -1);
        gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
        gtk_widget_set_halign(button, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(button, false);
        gtk_widget_set_tooltip_text(button, "Search or run a command (Ctrl+K)");
        gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, "Commands", -1);
        g_signal_connect_swapped(button, "clicked", G_CALLBACK(+[](Workspace* self) { self->openCommands(); }), this);
        return button;
    }

    void showWindow() {
        if (window && !closing) {
            gtk_window_present(GTK_WINDOW(window));
            return;
        }
        if (busy) return;
        closing = false;
        uri.clear();
        ++homeRequest;
        installedDestinations.clear();
        password.clear();
        activeProfile.clear();
        history.clear();
        relations.clear();
        selection = -1;
        queryTabs.clear();
        displayed = {};
        nextTab = 1;
        // An AdwApplicationWindow so libadwaita dialogs (New connection, SSH host keys) open inside it.
        window = adw_application_window_new(app);
        g_signal_connect(window, "close-request", G_CALLBACK(+[](GtkWindow* mainWindow, gpointer data) -> gboolean {
            auto self = static_cast<Workspace*>(data);
            if (!self->pending.empty()) {
                if (!self->busy) self->review();
                return true;
            }
            self->flushDrafts();
            self->saveWindowPlacement(mainWindow);
            self->closing = true;
            // Engine reads still finishing must not touch the closing window's widgets, as when their own windows closed.
            for (auto& slot : self->enginePages) slot.view->pageShown = false;
            for (auto binding : self->engineBindings) g_binding_unbind(binding);
            self->engineBindings.clear();
            return false;
        }), this);
        gtk_window_set_title(GTK_WINDOW(window), "DB Cowboy");
        restoreWindowPlacement();
        // A file dropped on the window opens in the SQLite page, read-only (README, SQLite recent files).
        auto fileDrop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
        g_signal_connect(fileDrop, "drop", G_CALLBACK(+[](GtkDropTarget*, const GValue* value, double, double, gpointer data) -> gboolean {
            auto self = static_cast<Workspace*>(data);
            if (!G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) return false;
            std::vector<std::string> paths;
            auto files = gdk_file_list_get_files(static_cast<GdkFileList*>(g_value_get_boxed(value)));
            for (auto item = files; item; item = item->next) {
                if (auto path = g_file_get_path(G_FILE(item->data))) { paths.emplace_back(path); g_free(path); }
            }
            g_slist_free(files);
            const auto file = SqliteRecent::dropped(paths);
            if (file.empty() || !self->openSqliteWorkspace() || !self->sqliteView) return false;
            self->sqliteView->connectAddress(file);
            return true;
        }), this);
        gtk_widget_add_controller(window, GTK_EVENT_CONTROLLER(fileDrop));

        // Rail on the left for the full height; the header bar (app name, window controls) over the rest.
        auto shell = hbox(0, "shell");
        adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), shell);
        auto railHandle = gtk_window_handle_new();
        gtk_window_handle_set_child(GTK_WINDOW_HANDLE(railHandle), buildRail());
        gtk_box_append(GTK_BOX(shell), railHandle);
        auto frame = adw_toolbar_view_new();
        gtk_widget_set_hexpand(frame, true);
        adw_toolbar_view_set_top_bar_style(ADW_TOOLBAR_VIEW(frame), ADW_TOOLBAR_FLAT);
        gtk_box_append(GTK_BOX(shell), frame);
        auto header = adw_header_bar_new();
        gtk_widget_add_css_class(header, "shell-header");
        auto appName = label("DB Cowboy");
        gtk_widget_add_css_class(appName, "app-title");
        adw_header_bar_pack_start(ADW_HEADER_BAR(header), appName);
        headerSearch = searchButton("Search connections, tables and commands", "header-search", 420);
        adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), headerSearch);
        adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(frame), header);

        auto body = hbox(0);
        adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(frame), body);
        gtk_box_append(GTK_BOX(body), buildSidebar());
        auto mainColumn = vbox(0);
        gtk_widget_set_hexpand(mainColumn, true);
        gtk_box_append(GTK_BOX(body), mainColumn);
        gtk_box_append(GTK_BOX(mainColumn), buildTabStrip());
        auto contentRow = hbox(0);
        gtk_widget_set_vexpand(contentRow, true);
        gtk_box_append(GTK_BOX(mainColumn), contentRow);
        auto centerColumn = vbox(0);
        gtk_widget_set_hexpand(centerColumn, true);
        gtk_box_append(GTK_BOX(contentRow), centerColumn);
        gtk_box_append(GTK_BOX(centerColumn), buildObjectHeader());
        mainPages = gtk_stack_new();
        gtk_widget_set_vexpand(mainPages, true);
        gtk_box_append(GTK_BOX(centerColumn), mainPages);
        gtk_box_append(GTK_BOX(contentRow), buildInspector());
        gtk_box_append(GTK_BOX(mainColumn), buildStatusBar());
        gtk_stack_set_hhomogeneous(GTK_STACK(mainPages), false);
        buildHome();
        // Pages scroll sideways in a narrow window instead of widening it.
        auto workbench = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(workbench), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(workbench), buildWorkbench());
        gtk_stack_add_named(GTK_STACK(mainPages), workbench, "workbench");
        g_signal_connect_swapped(mainPages, "notify::visible-child", G_CALLBACK(+[](Workspace* self) { self->refreshShell(); }), this);

        auto commandShortcut = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(commandShortcut, GTK_PHASE_CAPTURE);
        g_signal_connect(commandShortcut, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint,
                         GdkModifierType modifiers, gpointer data) -> gboolean {
            auto self = static_cast<Workspace*>(data);
            if (key == GDK_KEY_Escape && self->sqlCancellation) {
                self->cancelSQL();
                return true;
            }
            if (self->handleTableShortcut(key, modifiers)) return true;
            if (key == GDK_KEY_1 && (modifiers & GDK_CONTROL_MASK) &&
                !(modifiers & (GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK))) {
                self->switchHome(gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage);
                return true;
            }
            if (!(modifiers & GDK_CONTROL_MASK) || (modifiers & (GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK)) ||
                gdk_keyval_to_lower(key) != GDK_KEY_k) return false;
            if (self->busy) return false;
            self->openCommands();
            return true;
        }), this);
        gtk_widget_add_controller(window, commandShortcut);

        loadProfiles();
        if (!engineHomeListener) engineHomeListener = engineConnections.subscribe([this] { if (!closing) updateHome(); });
        engineConnections.attach(store);
        loadLibrary();
        restoreDrafts(std::string{});
        setInstalledExtensions({});
        if (!startupCheck) {
            try {
                const auto choice = store.appearance();
                applyAppearance(choice);
                gtk_drop_down_set_selected(GTK_DROP_DOWN(appearancePicker), static_cast<guint>(choice));
            } catch (const std::exception& error) {
                auto message = std::string("Using system appearance. Could not read the saved setting. ") + error.what();
                gtk_label_set_text(GTK_LABEL(status), message.c_str());
            }
        }
        switchHome(!startupCheck);
        updateControls();
        gtk_window_present(GTK_WINDOW(window));
        if (startupCheck) g_idle_add(+[](gpointer data) -> gboolean {
            static_cast<Workspace*>(data)->runStartupWindowChecks();
            return G_SOURCE_REMOVE;
        }, this);
    }

    // Rail (the Trail Map design · Layout): Home, a badge per saved connection, New connection, Appearance.
    GtkWidget* buildRail() {
        rail = vbox(12, "rail");
        gtk_widget_set_size_request(rail, 64, -1);
        railHome = gtk_button_new();
        gtk_button_set_child(GTK_BUTTON(railHome), rowdyArt("rowdy-review", 38));
        gtk_widget_add_css_class(railHome, "rail-home");
        gtk_widget_set_halign(railHome, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(railHome, "Home (Ctrl+1)");
        gtk_accessible_update_property(GTK_ACCESSIBLE(railHome), GTK_ACCESSIBLE_PROPERTY_LABEL, "Home", -1);
        g_signal_connect_swapped(railHome, "clicked", G_CALLBACK(+[](Workspace* self) { self->switchHome(true); }), this);
        gtk_box_append(GTK_BOX(rail), railHome);
        railBadges = vbox(12);
        gtk_widget_set_halign(railBadges, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(rail), railBadges);
        auto add = gtk_button_new_from_icon_name("list-add-symbolic");
        gtk_widget_add_css_class(add, "rail-new");
        gtk_widget_set_halign(add, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(add, "New connection");
        gtk_accessible_update_property(GTK_ACCESSIBLE(add), GTK_ACCESSIBLE_PROPERTY_LABEL, "New connection", -1);
        g_signal_connect_swapped(add, "clicked", G_CALLBACK(+[](Workspace* self) { self->showNewConnection(); }), this);
        gtk_box_append(GTK_BOX(rail), add);
        auto fill = vbox(0);
        gtk_widget_set_vexpand(fill, true);
        gtk_box_append(GTK_BOX(rail), fill);
        appearanceButton = gtk_menu_button_new();
        auto appearanceGlyph = gtk_label_new("◐");
        gtk_widget_add_css_class(appearanceGlyph, "appearance-glyph");
        gtk_menu_button_set_child(GTK_MENU_BUTTON(appearanceButton), appearanceGlyph);
        gtk_widget_add_css_class(appearanceButton, "rail-appearance");
        gtk_widget_set_halign(appearanceButton, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(appearanceButton, "Appearance");
        gtk_accessible_update_property(GTK_ACCESSIBLE(appearanceButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Appearance", -1);
        auto popover = gtk_popover_new();
        gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_RIGHT);
        auto choices = vbox(8, "access-popover");
        gtk_box_append(GTK_BOX(choices), caps("Appearance"));
        const char* appearanceOptions[] = {"System", "Light", "Dark", nullptr};
        appearancePicker = gtk_drop_down_new_from_strings(appearanceOptions);
        gtk_accessible_update_property(GTK_ACCESSIBLE(appearancePicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Appearance", -1);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(appearancePicker), static_cast<guint>(appearance));
        gtk_box_append(GTK_BOX(choices), appearancePicker);
        auto note = label("High contrast keeps the system colours.");
        gtk_widget_add_css_class(note, "note");
        gtk_box_append(GTK_BOX(choices), note);
        gtk_popover_set_child(GTK_POPOVER(popover), choices);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(appearanceButton), popover);
        g_signal_connect(appearancePicker, "notify::selected", G_CALLBACK(+[](GObject* source, GParamSpec*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            auto position = gtk_drop_down_get_selected(GTK_DROP_DOWN(source));
            if (position >= appearanceKeys.size()) return;
            auto choice = static_cast<WorkspaceAppearance>(position);
            if (choice == self->appearance) return;
            self->applyAppearance(choice);
            if (self->startupCheck) return;
            try {
                self->store.saveAppearance(choice);
            } catch (const std::exception& error) {
                auto message = std::string("Appearance changed for this session. Could not save it. ") + error.what();
                gtk_label_set_text(GTK_LABEL(self->status), message.c_str());
            }
        }), this);
        gtk_box_append(GTK_BOX(rail), appearanceButton);
        return rail;
    }

    struct RailItem {
        std::string id, engine, name, engineName;
        bool favorite;
        gint64 when;
    };

    // Saved connections for the rail and Home: favorites first, then the most recently connected, then by name.
    std::vector<RailItem> savedConnections() const {
        std::vector<RailItem> items;
        for (const auto& profile : profiles)
            items.push_back({"pg:" + profile.id, "postgresql", profile.name, "PostgreSQL", profile.favorite, profile.lastConnected});
        for (const auto& item : engineConnections.all())
            items.push_back({"engine:" + item.id, item.engine, item.name, engineDisplayName(item.engine, item.address),
                item.favorite, item.lastConnected});
        std::ranges::stable_sort(items, [](const RailItem& a, const RailItem& b) {
            if (a.favorite != b.favorite) return a.favorite;
            if (a.when != b.when) return a.when > b.when;
            return a.name < b.name;
        });
        return items;
    }

    // The rail item the visible page is connected with ("pg:…" or "engine:…"), if any.
    std::string activeRailItem() const {
        if (auto engine = visibleEngine()) {
            const auto& saved = engine->view->saved;
            return saved && !saved->activeConnection().empty() && !engine->view->connectedIdentity.empty()
                ? "engine:" + saved->activeConnection() : "";
        }
        if (mainPages && gtk_stack_get_visible_child(GTK_STACK(mainPages)) != homePage && !uri.empty() && connectedProfile())
            return "pg:" + activeProfile;
        return {};
    }

    void refreshRail() {
        if (!railBadges) return;
        auto items = savedConnections();
        if (items.size() > 10) items.resize(10);
        const auto active = activeRailItem();
        std::string signature = active;
        for (const auto& item : items) signature += "|" + item.id + "/" + item.name + "/" + (item.favorite ? "*" : "");
        if (signature == railSignature) return;
        railSignature = signature;
        while (auto child = gtk_widget_get_first_child(railBadges)) gtk_box_remove(GTK_BOX(railBadges), child);
        for (const auto& item : items) {
            auto badge = actionButton(railBadges, badgeGlyph(item.name), [this, id = item.id] { activateRailItem(id); });
            gtk_widget_add_css_class(badge, "rail-badge");
            gtk_widget_add_css_class(badge, ("engine-" + item.engine).c_str());
            if (item.id == active) gtk_widget_add_css_class(badge, "active");
            const auto tip = item.name + " · " + item.engineName;
            gtk_widget_set_tooltip_text(badge, tip.c_str());
            gtk_accessible_update_property(GTK_ACCESSIBLE(badge), GTK_ACCESSIBLE_PROPERTY_LABEL, tip.c_str(), -1);
        }
    }

    // A rail badge (or a Home recent connection): show that connection, connecting only when it is not open.
    void activateRailItem(const std::string& id) {
        if (busy) return;
        if (id.starts_with("pg:")) {
            const auto profile = id.substr(3);
            if (!leaveEnginePage()) return;
            gtk_stack_set_visible_child_name(GTK_STACK(mainPages), "workbench");
            if (uri.empty() || activeProfile != profile) prepareSavedConnection(profile);
            refreshShell();
            return;
        }
        const auto engineId = id.substr(7);
        const auto item = engineConnections.find(engineId);
        if (!item) return;
        auto slot = std::ranges::find(enginePages, item->engine, &EngineSlot::engine);
        if (slot != enginePages.end() && slot->view->saved && slot->view->saved->activeConnection() == engineId &&
            !slot->view->connectedIdentity.empty()) {
            showEnginePage(slot->key);
            return;
        }
        openEngineConnection(engineId);
    }

    // Sidebar: connection header (name, status dot, engine and endpoint, production), then the page's object list.
    GtkWidget* buildSidebar() {
        sidebarColumn = vbox(0, "sidebar-column");
        gtk_widget_set_hexpand(sidebarColumn, false);
        gtk_widget_set_size_request(sidebarColumn, 256, -1);
        auto header = vbox(2, "sidebar-header");
        auto nameRow = hbox(8);
        sidebarName = label("PostgreSQL");
        gtk_widget_add_css_class(sidebarName, "sidebar-name");
        gtk_label_set_ellipsize(GTK_LABEL(sidebarName), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(sidebarName), 14);
        gtk_box_append(GTK_BOX(nameRow), sidebarName);
        sidebarDot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(sidebarDot, "status-dot");
        gtk_widget_set_valign(sidebarDot, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(nameRow), sidebarDot);
        gtk_box_append(GTK_BOX(nameRow), spacer());
        connectionMenu = gtk_menu_button_new();
        gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(connectionMenu), "view-more-symbolic");
        gtk_widget_add_css_class(connectionMenu, "flat");
        gtk_widget_set_valign(connectionMenu, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(connectionMenu, "Connection");
        gtk_accessible_update_property(GTK_ACCESSIBLE(connectionMenu), GTK_ACCESSIBLE_PROPERTY_LABEL, "Connection", -1);
        auto popover = gtk_popover_new();
        connectionStack = gtk_stack_new();
        gtk_stack_set_vhomogeneous(GTK_STACK(connectionStack), false);
        gtk_stack_set_hhomogeneous(GTK_STACK(connectionStack), false);
        gtk_stack_add_named(GTK_STACK(connectionStack), buildPostgresConnectionPanel(), "postgresql");
        gtk_popover_set_child(GTK_POPOVER(popover), connectionStack);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(connectionMenu), popover);
        g_signal_connect(popover, "notify::visible", G_CALLBACK(+[](GObject* popover, GParamSpec*, gpointer data) {
            if (!gtk_widget_get_visible(GTK_WIDGET(popover))) return;
            auto self = static_cast<Workspace*>(data);
            auto profile = self->connectedProfile();
            gtk_widget_set_visible(self->profileEditor, !self->uri.empty() && self->profileStoreReady);
            gtk_widget_set_sensitive(self->profileRemove, self->profileStoreReady && self->selectedConnection());
            gtk_label_set_text(GTK_LABEL(self->profileNotice), "");
            gtk_editable_set_text(GTK_EDITABLE(self->profileName), profile ? profile->name.c_str() : "");
            gtk_check_button_set_active(GTK_CHECK_BUTTON(self->profileProduction), profile && profile->production);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(self->profilePasswordPolicy),
                static_cast<guint>(profile ? profile->passwordPolicy() : ProfilePasswordPolicy::ask));
        }), this);
        gtk_box_append(GTK_BOX(nameRow), connectionMenu);
        gtk_box_append(GTK_BOX(header), nameRow);
        sidebarDetail = label("Not connected");
        gtk_widget_add_css_class(sidebarDetail, "sidebar-detail");
        gtk_label_set_ellipsize(GTK_LABEL(sidebarDetail), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(sidebarDetail), 22);
        gtk_box_append(GTK_BOX(header), sidebarDetail);
        sidebarProduction = uppercase(gtk_label_new("Production"));
        gtk_widget_add_css_class(sidebarProduction, "production-badge");
        gtk_widget_set_halign(sidebarProduction, GTK_ALIGN_START);
        gtk_widget_set_margin_top(sidebarProduction, 8);
        gtk_box_append(GTK_BOX(header), sidebarProduction);
        gtk_box_append(GTK_BOX(sidebarColumn), header);
        sidebarStack = gtk_stack_new();
        gtk_stack_add_named(GTK_STACK(sidebarStack), buildPostgresSidebar(), "postgresql");
        // The column keeps its 256px: a scrolled window does not pass its pages' natural width on.
        auto sidebarScroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sidebarScroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(sidebarScroll), 256);
        gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(sidebarScroll), false);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sidebarScroll), sidebarStack);
        gtk_widget_set_vexpand(sidebarScroll, true);
        gtk_box_append(GTK_BOX(sidebarColumn), sidebarScroll);
        return sidebarColumn;
    }

    GtkWidget* buildPostgresSidebar() {
        pgSidebar = vbox(6, "sidebar-body");
        auto findRow = hbox(4);
        auto findCaption = caps("Find");
        gtk_widget_set_hexpand(findCaption, true);
        gtk_box_append(GTK_BOX(findRow), findCaption);
        refreshSchemaButton = gtk_button_new_from_icon_name("view-refresh-symbolic");
        gtk_widget_add_css_class(refreshSchemaButton, "flat");
        gtk_widget_set_tooltip_text(refreshSchemaButton, "Refresh schema");
        gtk_accessible_update_property(GTK_ACCESSIBLE(refreshSchemaButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Refresh schema", -1);
        g_signal_connect_swapped(refreshSchemaButton, "clicked", G_CALLBACK(+[](Workspace* self) { self->refreshSchema(); }), this);
        gtk_box_append(GTK_BOX(findRow), refreshSchemaButton);
        gtk_box_append(GTK_BOX(pgSidebar), findRow);
        explorerSearch = gtk_search_entry_new();
        g_object_set(explorerSearch, "placeholder-text", "Tables, views, functions…", nullptr);
        gtk_editable_set_width_chars(GTK_EDITABLE(explorerSearch), 8);
        gtk_widget_add_css_class(explorerSearch, "find-field");
        gtk_box_append(GTK_BOX(pgSidebar), explorerSearch);
        auto list = vbox(2);
        objects = gtk_list_box_new();
        gtk_widget_add_css_class(objects, "object-list");
        auto empty = vbox(6, "empty-state");
        findObjectArt = rowdyArt("07-empty-search", 96);
        gtk_box_append(GTK_BOX(empty), findObjectArt);
        objectsEmpty = label("Not connected.");
        gtk_label_set_xalign(GTK_LABEL(objectsEmpty), 0.5);
        gtk_label_set_wrap(GTK_LABEL(objectsEmpty), true);
        gtk_widget_add_css_class(objectsEmpty, "note");
        gtk_box_append(GTK_BOX(empty), objectsEmpty);
        gtk_list_box_set_placeholder(GTK_LIST_BOX(objects), empty);
        gtk_list_box_set_filter_func(GTK_LIST_BOX(objects), +[](GtkListBoxRow* row, gpointer data) -> gboolean {
            const auto* value = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "qualified-name"));
            if (!value) return false;
            auto text = g_utf8_casefold(value, -1);
            auto filter = g_utf8_casefold(gtk_editable_get_text(GTK_EDITABLE(data)), -1);
            bool match = std::string(text).find(filter) != std::string::npos;
            g_free(text);
            g_free(filter);
            return match;
        }, explorerSearch, nullptr);
        // Caps group headers: "public · Tables", "public · Views".
        gtk_list_box_set_header_func(GTK_LIST_BOX(objects), +[](GtkListBoxRow* row, GtkListBoxRow* previous, gpointer) {
            const auto group = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "group"));
            const auto before = previous ? static_cast<const char*>(g_object_get_data(G_OBJECT(previous), "group")) : nullptr;
            if (!group || g_strcmp0(group, before) == 0) {
                gtk_list_box_row_set_header(row, nullptr);
                return;
            }
            auto heading = uppercase(label(group));
            gtk_widget_add_css_class(heading, "group-caption");
            gtk_list_box_row_set_header(row, heading);
        }, nullptr, nullptr);
        g_signal_connect_swapped(explorerSearch, "search-changed", G_CALLBACK(gtk_list_box_invalidate_filter), objects);
        g_signal_connect(objects, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->selection = row ? gtk_list_box_row_get_index(row) : -1;
            self->updateControls();
            if (row && !self->restoringRelationSelection) self->inspect(RelationSection::rows);
        }), this);
        gtk_box_append(GTK_BOX(list), objects);
        auto extensionsCaption = caps("Extensions");
        gtk_widget_add_css_class(extensionsCaption, "group-caption");
        gtk_box_append(GTK_BOX(list), extensionsCaption);
        extensionList = vbox(1);
        gtk_box_append(GTK_BOX(list), extensionList);
        auto historyCaption = caps("History");
        gtk_widget_add_css_class(historyCaption, "group-caption");
        gtk_box_append(GTK_BOX(list), historyCaption);
        historyList = vbox(1);
        gtk_box_append(GTK_BOX(list), historyList);
        auto toolsCaption = caps("Tools");
        gtk_widget_add_css_class(toolsCaption, "group-caption");
        gtk_box_append(GTK_BOX(list), toolsCaption);
        toolList = vbox(1);
        sidebarLink(toolList, "Activity", "", [this] { showActivity(false); });
        sidebarLink(toolList, "Largest tables", "", [this] { showCatalogue("Largest tables", Database::largestTables); });
        sidebarLink(toolList, "Indexes with zero scans", "", [this] { showCatalogue("Indexes with zero scans", Database::idleIndexes); });
        sidebarLink(toolList, "Query library", "", [this] { showQueryLibrary(); });
        sidebarLink(toolList, "Connection library", "", [this] { showConnections(); });
        gtk_box_append(GTK_BOX(list), toolList);
        auto scroll = scroller(list);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_box_append(GTK_BOX(pgSidebar), scroll);
        return pgSidebar;
    }

    // Recent SQL in the sidebar's History group; a click opens it in a new SQL tab.
    void refreshHistoryList() {
        std::vector<std::string> queries;
        for (const auto& entry : history | std::views::take(5)) queries.push_back(entry.sql);
        std::string signature;
        for (const auto& sql : queries) signature += sql + '\x1f';
        if (g_strcmp0(static_cast<const char*>(g_object_get_data(G_OBJECT(historyList), "signature")), signature.c_str()) == 0 &&
            gtk_widget_get_first_child(historyList)) return;
        g_object_set_data_full(G_OBJECT(historyList), "signature", g_strdup(signature.c_str()), g_free);
        while (auto child = gtk_widget_get_first_child(historyList)) gtk_box_remove(GTK_BOX(historyList), child);
        for (const auto& sql : queries) {
            auto line = sql;
            std::ranges::replace(line, '\n', ' ');
            auto entry = sidebarLink(historyList, line, "", [this, sql] {
                switchHome(false);
                addTab(SQLDraft{"From history", sql});
                gtk_widget_grab_focus(queryTabs.back().editor);
            });
            gtk_widget_add_css_class(entry, "mono");
            g_object_set_data_full(G_OBJECT(entry), "history-sql", g_strdup(sql.c_str()), g_free);
        }
        if (queries.empty()) {
            auto none = label("Run a query to start your history.");
            gtk_widget_add_css_class(none, "note");
            gtk_widget_set_margin_start(none, 10);
            gtk_box_append(GTK_BOX(historyList), none);
        }
    }

    // The PostgreSQL connection menu: connection actions and the current connection's saved settings.
    GtkWidget* buildPostgresConnectionPanel() {
        auto form = vbox(8, "connection-area");
        gtk_widget_set_size_request(form, 300, -1);
        actionButton(form, "Edit connection…", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(connectionMenu));
            if (connectedProfile()) showConnectionEditor(activeProfile);
            else showNewConnection("postgresql");
        });
        actionButton(form, "New connection…", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(connectionMenu));
            showNewConnection("postgresql");
        });
        actionButton(form, "Connection library…", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(connectionMenu));
            showConnections();
        });
        actionButton(form, "SSH settings…", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(connectionMenu));
            configureSsh();
        });
        actionButton(form, "Test connection", [this] { testConnection(); });
        actionButton(form, "Disconnect", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(connectionMenu));
            disconnect();
        });
        profileRemove = actionButton(form, "Remove saved connection…", [this] { confirmRemoveProfile(); });
        profileEditor = vbox(8);
        gtk_box_append(GTK_BOX(profileEditor), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        gtk_box_append(GTK_BOX(profileEditor), caps("Current connection"));
        profileName = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(profileName), "Connection name");
        gtk_box_append(GTK_BOX(profileEditor), profileName);
        profileProduction = gtk_check_button_new_with_label("Production connection");
        gtk_box_append(GTK_BOX(profileEditor), profileProduction);
        profilePasswordPolicy = gtk_drop_down_new_from_strings(profilePasswordPolicies);
        gtk_accessible_update_property(GTK_ACCESSIBLE(profilePasswordPolicy), GTK_ACCESSIBLE_PROPERTY_LABEL, "Password storage", -1);
        gtk_box_append(GTK_BOX(profileEditor), label("Password storage"));
        gtk_box_append(GTK_BOX(profileEditor), profilePasswordPolicy);
        auto confirmSave = actionButton(profileEditor, "Save", [this] { saveProfile(); });
        gtk_widget_add_css_class(confirmSave, "suggested-action");
        g_signal_connect_swapped(profileName, "activate", G_CALLBACK(+[](Workspace* w) { w->saveProfile(); }), this);
        gtk_box_append(GTK_BOX(form), profileEditor);
        profileNotice = label("");
        gtk_label_set_wrap(GTK_LABEL(profileNotice), true);
        gtk_box_append(GTK_BOX(form), profileNotice);
        return form;
    }

    // Tab strip: every open object or query is a tab; "+" opens a SQL tab; the command search sits on the right.
    GtkWidget* buildTabStrip() {
        tabStrip = hbox(2, "tab-strip");
        tabsBox = hbox(2);
        gtk_widget_set_valign(tabsBox, GTK_ALIGN_END);
        gtk_box_append(GTK_BOX(tabStrip), tabsBox);
        newTabButton = gtk_button_new_from_icon_name("list-add-symbolic");
        gtk_widget_add_css_class(newTabButton, "tab-add");
        gtk_widget_set_valign(newTabButton, GTK_ALIGN_END);
        gtk_widget_set_tooltip_text(newTabButton, "New SQL tab (Ctrl+T)");
        gtk_accessible_update_property(GTK_ACCESSIBLE(newTabButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "New query tab", -1);
        g_signal_connect_swapped(newTabButton, "clicked", G_CALLBACK(+[](Workspace* self) {
            self->switchHome(false);
            self->addTab();
            gtk_widget_grab_focus(self->queryTabs.back().editor);
        }), this);
        gtk_box_append(GTK_BOX(tabStrip), newTabButton);
        gtk_box_append(GTK_BOX(tabStrip), spacer());
        commandsButton = searchButton("Search or run a command", "command-search", 300);
        gtk_box_append(GTK_BOX(tabStrip), commandsButton);
        inspectorToggle = gtk_button_new_from_icon_name("sidebar-show-right-symbolic");
        gtk_widget_add_css_class(inspectorToggle, "flat");
        gtk_widget_set_valign(inspectorToggle, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(inspectorToggle, "Show or hide the inspector");
        gtk_accessible_update_property(GTK_ACCESSIBLE(inspectorToggle), GTK_ACCESSIBLE_PROPERTY_LABEL, "Inspector", -1);
        g_signal_connect_swapped(inspectorToggle, "clicked", G_CALLBACK(+[](Workspace* self) { self->toggleInspector(); }), this);
        gtk_box_append(GTK_BOX(tabStrip), inspectorToggle);
        return tabStrip;
    }

    GtkWidget* documentTab(const std::string& caption, bool active, bool closable, std::function<void()> open,
                           std::function<void()> close) {
        auto tab = hbox(8, "doc-tab");
        if (active) gtk_widget_add_css_class(tab, "active");
        if (!closable) gtk_widget_add_css_class(tab, "solo");
        auto text = label(caption);
        gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(text), 28);
        gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(tab), text);
        gtk_widget_set_tooltip_text(tab, caption.c_str());
        gtk_accessible_update_property(GTK_ACCESSIBLE(tab), GTK_ACCESSIBLE_PROPERTY_LABEL, caption.c_str(), -1);
        auto click = gtk_gesture_click_new();
        g_signal_connect_data(click, "released", G_CALLBACK(+[](GtkGestureClick*, int, double, double, gpointer data) {
            (*static_cast<std::function<void()>*>(data))();
        }), new std::function<void()>(std::move(open)), +[](gpointer data, GClosure*) {
            delete static_cast<std::function<void()>*>(data);
        }, GConnectFlags{});
        gtk_widget_add_controller(text, GTK_EVENT_CONTROLLER(click));
        if (closable) {
            auto closeButton = actionButton(tab, "×", std::move(close));
            gtk_widget_set_valign(closeButton, GTK_ALIGN_CENTER);
            gtk_widget_set_tooltip_text(closeButton, "Close tab");
            const auto description = "Close " + caption;
            gtk_accessible_update_property(GTK_ACCESSIBLE(closeButton), GTK_ACCESSIBLE_PROPERTY_LABEL, description.c_str(), -1);
        }
        gtk_box_append(GTK_BOX(tabsBox), tab);
        return tab;
    }

    void rebuildTabs() {
        if (!tabsBox) return;
        const auto engine = visibleEngine();
        const auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        std::string signature;
        if (engine) signature = "engine:" + engine->key + ":" + engine->view->object.title;
        else {
            signature = std::string(pgMode == PgMode::table ? "T" : "Q") + std::to_string(page);
            if (tableTab) signature += "|table:" + tableTab->heading;
            for (const auto& tab : queryTabs) signature += "|" + tabCaption(tab);
        }
        gtk_widget_set_visible(newTabButton, !engine);
        if (signature == tabSignature) return;
        tabSignature = signature;
        while (auto child = gtk_widget_get_first_child(tabsBox)) gtk_box_remove(GTK_BOX(tabsBox), child);
        if (engine) {
            const auto& object = engine->view->object;
            documentTab(object.title.empty() ? engineDisplayName(engine->engine) : object.title, true, false, [] {}, [] {});
            return;
        }
        if (tableTab) documentTab(tableTab->heading, pgMode == PgMode::table, true, [this] { showTableTab(); }, [this] {
            tableTab.reset();
            const auto current = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
            if (current >= 0) showTab(current);
            refreshShell();
        });
        for (size_t index = 0; index < queryTabs.size(); ++index) {
            const bool active = pgMode == PgMode::query && page == static_cast<int>(index);
            documentTab(tabCaption(queryTabs[index]), active, queryTabs.size() > 1, [this, index] { showQueryTab(index); }, [this, index] {
                if (busy || index >= queryTabs.size()) return;
                gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook), static_cast<int>(index));
                closeTab();
            });
        }
    }

    void showQueryTab(size_t index) {
        if (busy || index >= queryTabs.size()) return;
        switchHome(false);
        if (gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook)) != static_cast<int>(index))
            gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook), static_cast<int>(index));
        else showTab(index);
        gtk_widget_grab_focus(queryTabs[index].editor);
    }

    // The table tab keeps the last table (or catalogue) output, so switching back shows it without a new read.
    void showTableTab() {
        if (busy || !tableTab) return;
        switchHome(false);
        auto tab = *tableTab;
        show(tab.result, tab.browsed, tab.inspected);
        gtk_label_set_text(GTK_LABEL(title), tab.heading.c_str());
        setPgMode(PgMode::table);
    }

    void rememberTableTab(std::string crumb, std::string heading, std::string kind, std::string meta) {
        tableTab = TableTab{std::move(crumb), std::move(heading), std::move(kind), std::move(meta), displayed, resultRelation, inspectedRelation};
        setPgMode(PgMode::table);
    }

    void setPgMode(PgMode mode) {
        pgMode = mode;
        // The grid's filter row sits on the view row for tables and on the result bar for SQL.
        auto host = mode == PgMode::table ? viewRow : resultBar;
        if (gtk_widget_get_parent(resultTools) != host) {
            g_object_ref(resultTools);
            gtk_box_remove(GTK_BOX(gtk_widget_get_parent(resultTools)), resultTools);
            auto anchor = mode == PgMode::table ? refreshTableButton : chartKind;
            gtk_box_insert_child_after(GTK_BOX(host), resultTools, gtk_widget_get_prev_sibling(anchor));
            g_object_unref(resultTools);
        }
        if (mode == PgMode::query) showResultView(showingChart);
        else gtk_stack_set_visible_child_name(GTK_STACK(resultStack), "table");
        refreshShell();
    }

    // Object header: breadcrumb, title, type pill, meta, and the Read-only pill on the right.
    GtkWidget* buildObjectHeader() {
        objectHeader = hbox(12, "object-header");
        auto text = vbox(2);
        objectCrumb = label("");
        gtk_widget_add_css_class(objectCrumb, "object-crumb");
        gtk_box_append(GTK_BOX(text), objectCrumb);
        auto line = hbox(10);
        title = label("Not connected");
        gtk_widget_add_css_class(title, "object-title");
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
        gtk_box_append(GTK_BOX(line), title);
        objectKind = pill("Table");
        gtk_box_append(GTK_BOX(line), objectKind);
        objectMeta = label("");
        gtk_widget_add_css_class(objectMeta, "object-meta");
        gtk_label_set_ellipsize(GTK_LABEL(objectMeta), PANGO_ELLIPSIZE_END);
        gtk_box_append(GTK_BOX(line), objectMeta);
        gtk_box_append(GTK_BOX(text), line);
        gtk_widget_set_hexpand(text, true);
        gtk_box_append(GTK_BOX(objectHeader), text);
        accessPill = gtk_menu_button_new();
        gtk_widget_add_css_class(accessPill, "access-pill");
        gtk_widget_set_valign(accessPill, GTK_ALIGN_CENTER);
        auto pillContent = hbox(8);
        gtk_box_append(GTK_BOX(pillContent), gtk_image_new_from_icon_name("changes-prevent-symbolic"));
        accessTitle = label("Read-only");
        gtk_box_append(GTK_BOX(pillContent), accessTitle);
        accessHint = label("· Turn on editing");
        gtk_widget_add_css_class(accessHint, "access-hint");
        gtk_box_append(GTK_BOX(pillContent), accessHint);
        gtk_menu_button_set_child(GTK_MENU_BUTTON(accessPill), pillContent);
        gtk_widget_set_tooltip_text(accessPill, "Editing for this session");
        auto popover = gtk_popover_new();
        accessStack = gtk_stack_new();
        gtk_stack_set_vhomogeneous(GTK_STACK(accessStack), false);
        auto postgres = vbox(8, "access-popover");
        gtk_widget_set_size_request(postgres, 320, -1);
        auto heading = label("Editing for this session");
        gtk_widget_add_css_class(heading, "access-heading");
        gtk_box_append(GTK_BOX(postgres), heading);
        auto explanation = label("New connections open read-only. Turn on what you need for this session; "
            "every change is reviewed before it runs.");
        gtk_label_set_wrap(GTK_LABEL(explanation), true);
        gtk_label_set_max_width_chars(GTK_LABEL(explanation), 40);
        gtk_widget_add_css_class(explanation, "note");
        gtk_box_append(GTK_BOX(postgres), explanation);
        readOnlySQL = gtk_check_button_new_with_label("Read-only SQL");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), true);
        gtk_widget_set_tooltip_text(readOnlySQL, "Turn off to review and confirm each run that can write to PostgreSQL.");
        gtk_box_append(GTK_BOX(postgres), readOnlySQL);
        auto sqlNote = label("Statements run in a read-only transaction. Turn off to review and confirm runs that write.");
        gtk_label_set_wrap(GTK_LABEL(sqlNote), true);
        gtk_label_set_max_width_chars(GTK_LABEL(sqlNote), 40);
        gtk_widget_add_css_class(sqlNote, "note");
        gtk_box_append(GTK_BOX(postgres), sqlNote);
        writeToggle = gtk_check_button_new_with_label("Row edits");
        gtk_box_append(GTK_BOX(postgres), writeToggle);
        auto rowNote = label("Stage inserts, updates and deletes in the table grid, then review them before they apply.");
        gtk_label_set_wrap(GTK_LABEL(rowNote), true);
        gtk_label_set_max_width_chars(GTK_LABEL(rowNote), 40);
        gtk_widget_add_css_class(rowNote, "note");
        gtk_box_append(GTK_BOX(postgres), rowNote);
        gtk_stack_add_named(GTK_STACK(accessStack), postgres, "postgresql");
        auto engine = vbox(8, "access-popover");
        gtk_widget_set_size_request(engine, 300, -1);
        auto engineHeading = label("Read-only workspace");
        gtk_widget_add_css_class(engineHeading, "access-heading");
        gtk_box_append(GTK_BOX(engine), engineHeading);
        auto engineNote = label("This workspace runs browsing and inspection commands only. Nothing here changes data.");
        gtk_label_set_wrap(GTK_LABEL(engineNote), true);
        gtk_label_set_max_width_chars(GTK_LABEL(engineNote), 38);
        gtk_widget_add_css_class(engineNote, "note");
        gtk_box_append(GTK_BOX(engine), engineNote);
        gtk_stack_add_named(GTK_STACK(accessStack), engine, "engine");
        gtk_popover_set_child(GTK_POPOVER(popover), accessStack);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(accessPill), popover);
        gtk_box_append(GTK_BOX(objectHeader), accessPill);
        g_signal_connect_swapped(writeToggle, "toggled", G_CALLBACK(+[](Workspace* w) {
            w->checkedRows.clear();
            w->renderResult();
        }), this);
        g_signal_connect_swapped(readOnlySQL, "toggled", G_CALLBACK(+[](Workspace* w) { w->updateControls(); }), this);
        return objectHeader;
    }

    // PostgreSQL content: the table view (view switch, grid) and the SQL view (toolbar, editor, result section).
    GtkWidget* buildWorkbench() {
        auto detail = vbox(0, "workbench-page");
        // Table view row: Rows / Columns / Indexes / Foreign keys / Relationships / Overview, then grid tools.
        viewRow = hbox(8, "view-row");
        gtk_widget_set_margin_start(viewRow, 24);
        gtk_widget_set_margin_end(viewRow, 24);
        relationSwitch = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        for (size_t i = 0; i < relationTabs.size(); ++i) {
            auto tab = gtk_button_new_with_label(relationTitles[i]);
            constexpr std::array descriptions{"Rows", "Columns", "Indexes", "Foreign keys", "Relationships", "Overview"};
            auto tip = std::string(descriptions[i]) + " · Alt+" + std::to_string(i + 1);
            if (i == static_cast<size_t>(RelationSection::relationships)) tip = "Inspect relationships. Alt+5 opens the diagram.";
            gtk_widget_set_tooltip_text(tab, tip.c_str());
            relationTabs[i] = tab;
            g_object_set_data(G_OBJECT(tab), "section", GUINT_TO_POINTER(i));
            g_signal_connect(tab, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                self->inspect(static_cast<RelationSection>(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "section"))));
            }), this);
            gtk_box_append(GTK_BOX(relationSwitch), tab);
        }
        gtk_box_append(GTK_BOX(viewRow), segmented(relationSwitch));
        gtk_box_append(GTK_BOX(viewRow), spacer());
        resultTools = hbox(8);
        gridSearch = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(gridSearch), "Filter loaded rows");
        gtk_accessible_update_property(GTK_ACCESSIBLE(gridSearch), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search loaded rows", -1);
        gtk_widget_add_css_class(gridSearch, "mono");
        gtk_editable_set_width_chars(GTK_EDITABLE(gridSearch), 6);
        gtk_widget_set_hexpand(gridSearch, true);
        gtk_widget_set_valign(gridSearch, GTK_ALIGN_CENTER);
        g_signal_connect(gridSearch, "changed", G_CALLBACK(+[](GtkEditable* entry, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            const char* text = gtk_editable_get_text(entry);
            if (self->gridOptions.search == text) return;
            self->gridOptions.search = text;
            self->renderResult();
        }), this);
        gridSummary = label("");
        gtk_widget_add_css_class(gridSummary, "object-meta");
        gtk_widget_set_valign(gridSummary, GTK_ALIGN_CENTER);
        resetGridButton = toolButton("Reset view");
        g_signal_connect(resetGridButton, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->gridOptions = {};
            gtk_editable_set_text(GTK_EDITABLE(self->gridSearch), "");
            self->renderResult();
        }), this);
        for (auto control : {gridSummary, gridSearch, resetGridButton}) gtk_box_append(GTK_BOX(resultTools), control);
        copyGridSelection = actionButton(resultTools, "Copy selection", [this] { copyResultSelection(); });
        gtk_widget_add_css_class(copyGridSelection, "tool");
        gtk_widget_set_valign(copyGridSelection, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(viewRow), resultTools);
        refreshTableButton = gtk_button_new_from_icon_name("view-refresh-symbolic");
        gtk_widget_add_css_class(refreshTableButton, "tool");
        gtk_widget_set_valign(refreshTableButton, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(refreshTableButton, "Refresh table view");
        gtk_accessible_update_property(GTK_ACCESSIBLE(refreshTableButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Refresh table view", -1);
        g_signal_connect_swapped(refreshTableButton, "clicked", G_CALLBACK(+[](Workspace* self) { self->refreshTableView(); }), this);
        gtk_box_append(GTK_BOX(viewRow), refreshTableButton);
        exportButton = toolMenu("Export");
        auto exportPopover = gtk_popover_new();
        auto exportOptions = vbox(4);
        pad(exportOptions, 6);
        actionButton(exportOptions, "CSV…", [this] { gtk_menu_button_popdown(GTK_MENU_BUTTON(exportButton)); exportRows(false); });
        actionButton(exportOptions, "JSON…", [this] { gtk_menu_button_popdown(GTK_MENU_BUTTON(exportButton)); exportRows(true); });
        gtk_popover_set_child(GTK_POPOVER(exportPopover), exportOptions);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(exportButton), exportPopover);
        gtk_box_append(GTK_BOX(viewRow), exportButton);
        relationshipButton = gtk_menu_button_new();
        gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(relationshipButton), "view-more-symbolic");
        gtk_widget_add_css_class(relationshipButton, "tool-menu");
        gtk_widget_set_valign(relationshipButton, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(relationshipButton, "Table actions");
        auto tablePopover = gtk_popover_new();
        auto tableOptions = vbox(6);
        pad(tableOptions, 8);
        gtk_popover_set_child(GTK_POPOVER(tablePopover), tableOptions);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(relationshipButton), tablePopover);
        actionButton(tableOptions, "Query this table in SQL", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(relationshipButton));
            openTableDraft();
        });
        actionButton(tableOptions, "Relationship diagram", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(relationshipButton));
            openRelationships();
        });
        actionButton(tableOptions, "Chart these rows…", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(relationshipButton));
            openNewChart();
        });
        gtk_box_append(GTK_BOX(viewRow), relationshipButton);
        gtk_box_append(GTK_BOX(detail), viewRow);

        rowActions = hbox(6);
        gtk_widget_set_margin_start(rowActions, 24);
        gtk_widget_set_margin_end(rowActions, 24);
        gtk_widget_set_margin_top(rowActions, 8);
        previousPage = gtk_button_new_from_icon_name("go-previous-symbolic");
        nextPage = gtk_button_new_from_icon_name("go-next-symbolic");
        for (auto button : {previousPage, nextPage}) gtk_widget_add_css_class(button, "tool");
        pageSummary = label("");
        gtk_widget_add_css_class(pageSummary, "object-meta");
        gtk_widget_set_tooltip_text(previousPage, "Previous page");
        gtk_widget_set_tooltip_text(nextPage, "Next page");
        gtk_accessible_update_property(GTK_ACCESSIBLE(previousPage), GTK_ACCESSIBLE_PROPERTY_LABEL, "Previous page", -1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(nextPage), GTK_ACCESSIBLE_PROPERTY_LABEL, "Next page", -1);
        g_signal_connect(previousPage, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->pending.empty() && self->tablePage > 0)
                self->inspect(RelationSection::rows, self->tablePage - 1);
        }), this);
        g_signal_connect(nextPage, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->pending.empty() && self->displayed.truncated)
                self->inspect(RelationSection::rows, self->tablePage + 1);
        }), this);
        for (auto item : {previousPage, nextPage, pageSummary}) gtk_box_append(GTK_BOX(rowActions), item);
        gtk_box_append(GTK_BOX(rowActions), spacer());
        stageInsert = toolButton("Stage insert");
        stageUpdate = toolButton("Stage update");
        stageDelete = toolButton("Stage delete");
        for (auto action : {stageInsert, stageUpdate, stageDelete}) gtk_box_append(GTK_BOX(rowActions), action);
        gtk_box_append(GTK_BOX(detail), rowActions);
        stagedChangesBar = hbox(8);
        gtk_widget_set_margin_start(stagedChangesBar, 24);
        gtk_widget_set_margin_end(stagedChangesBar, 24);
        gtk_widget_set_margin_top(stagedChangesBar, 8);
        stagedChangesLabel = label("");
        gtk_widget_add_css_class(stagedChangesLabel, "note");
        gtk_label_set_wrap(GTK_LABEL(stagedChangesLabel), true);
        gtk_widget_set_hexpand(stagedChangesLabel, true);
        gtk_box_append(GTK_BOX(stagedChangesBar), stagedChangesLabel);
        discardChangesButton = actionButton(stagedChangesBar, "Discard batch…", [this] { confirmDiscardBatch(); });
        gtk_widget_add_css_class(discardChangesButton, "tool");
        reviewButton = gtk_button_new_with_label("Review & apply");
        gtk_widget_add_css_class(reviewButton, "suggested-action");
        gtk_box_append(GTK_BOX(stagedChangesBar), reviewButton);
        gtk_box_append(GTK_BOX(detail), stagedChangesBar);

        // SQL view: toolbar (Run primary, Explain, Format …, the read-only indicator), then the editor.
        sqlArea = vbox(0, "sql-area");
        auto sqlToolbar = hbox(8, "sql-toolbar");
        gtk_widget_set_margin_start(sqlToolbar, 16);
        gtk_widget_set_margin_end(sqlToolbar, 16);
        run = gtk_button_new();
        auto runContent = hbox(8);
        gtk_box_append(GTK_BOX(runContent), gtk_image_new_from_icon_name("media-playback-start-symbolic"));
        gtk_box_append(GTK_BOX(runContent), label("Run"));
        auto runKeys = label("Ctrl ⏎");
        gtk_widget_add_css_class(runKeys, "keys-hint");
        gtk_widget_set_opacity(runKeys, 0.85);
        gtk_box_append(GTK_BOX(runContent), runKeys);
        gtk_button_set_child(GTK_BUTTON(run), runContent);
        gtk_widget_add_css_class(run, "suggested-action");
        gtk_widget_set_tooltip_text(run, "Run the statement at the caret (Ctrl+Enter)");
        gtk_accessible_update_property(GTK_ACCESSIBLE(run), GTK_ACCESSIBLE_PROPERTY_LABEL, "Run statement", -1);
        explain = toolButton("Explain");
        formatButton = toolButton("Format");
        runAll = gtk_button_new_with_label("Run all statements");
        completionButton = gtk_button_new_with_label("Complete SQL (Ctrl+Space)");
        historyButton = gtk_button_new_with_label("Query history…");
        g_signal_connect_swapped(historyButton, "clicked", G_CALLBACK(+[](Workspace* self) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(self->queryTools));
            self->showActivity(true);
        }), this);
        queryTools = toolMenu("More");
        auto queryPopover = gtk_popover_new();
        auto queryChoices = vbox(4);
        pad(queryChoices, 6);
        auto details = gtk_button_new_with_label("Query details…");
        auto openFile = gtk_button_new_with_label("Open SQL file…");
        auto saveFile = gtk_button_new_with_label("Save SQL file…");
        copyQueryRow = gtk_button_new_with_label("Copy selected row as JSON");
        auto saveSnippet = gtk_button_new_with_label("Save as snippet…");
        auto queryLibrary = gtk_button_new_with_label("Query library…");
        savedChartsButton = gtk_button_new_with_label("Saved charts…");
        reopenButton = gtk_button_new_with_label("Reopen closed query");
        moveTabLeft = gtk_button_new_with_label("Move tab left");
        moveTabRight = gtk_button_new_with_label("Move tab right");
        for (auto choice : {runAll, completionButton, historyButton, details, openFile, saveFile, copyQueryRow, saveSnippet, queryLibrary,
                            savedChartsButton, reopenButton, moveTabLeft, moveTabRight}) {
            gtk_widget_add_css_class(choice, "flat");
            gtk_box_append(GTK_BOX(queryChoices), choice);
        }
        gtk_popover_set_child(GTK_POPOVER(queryPopover), queryChoices);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(queryTools), queryPopover);
        for (auto action : {run, explain, formatButton, queryTools})
            gtk_box_append(GTK_BOX(sqlToolbar), action);
        gtk_box_append(GTK_BOX(sqlToolbar), spacer());
        auto readOnlyNote = hbox(6, "read-only-note");
        gtk_box_append(GTK_BOX(readOnlyNote), gtk_image_new_from_icon_name("changes-prevent-symbolic"));
        auto readOnlyText = label("Read-only transaction");
        gtk_box_append(GTK_BOX(readOnlyNote), readOnlyText);
        gtk_widget_set_valign(readOnlyNote, GTK_ALIGN_CENTER);
        g_object_bind_property(readOnlySQL, "active", readOnlyNote, "visible", G_BINDING_SYNC_CREATE);
        gtk_box_append(GTK_BOX(sqlToolbar), readOnlyNote);
        gtk_box_append(GTK_BOX(sqlArea), sqlToolbar);
        notebook = gtk_notebook_new();
        gtk_notebook_set_show_tabs(GTK_NOTEBOOK(notebook), false);
        gtk_notebook_set_show_border(GTK_NOTEBOOK(notebook), false);
        gtk_box_append(GTK_BOX(sqlArea), notebook);
        gtk_box_append(GTK_BOX(detail), sqlArea);

        // Result section: Table / Chart, the row count, the result picker, chart type and export.
        resultBar = hbox(10);
        gtk_widget_set_margin_start(resultBar, 20);
        gtk_widget_set_margin_end(resultBar, 20);
        gtk_widget_set_margin_top(resultBar, 14);
        gtk_widget_set_margin_bottom(resultBar, 12);
        resultViewSwitch = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        chartChartButton = gtk_button_new_with_label("Chart");
        chartTableButton = gtk_button_new_with_label("Table");
        g_signal_connect_swapped(chartChartButton, "clicked", G_CALLBACK(+[](Workspace* self) { self->showResultView(true); }), this);
        g_signal_connect_swapped(chartTableButton, "clicked", G_CALLBACK(+[](Workspace* self) { self->showResultView(false); }), this);
        gtk_box_append(GTK_BOX(resultViewSwitch), chartChartButton);
        gtk_box_append(GTK_BOX(resultViewSwitch), chartTableButton);
        gtk_box_append(GTK_BOX(resultBar), segmented(resultViewSwitch, 1));
        resultSummary = label("");
        gtk_widget_add_css_class(resultSummary, "object-meta");
        gtk_box_append(GTK_BOX(resultBar), resultSummary);
        resultPicker = gtk_drop_down_new(nullptr, nullptr);
        gtk_widget_set_visible(resultPicker, false);
        gtk_widget_set_valign(resultPicker, GTK_ALIGN_CENTER);
        gtk_accessible_update_property(GTK_ACCESSIBLE(resultPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Query output", -1);
        gtk_box_append(GTK_BOX(resultBar), resultPicker);
        closePlan = gtk_button_new_from_icon_name("window-close-symbolic");
        gtk_widget_add_css_class(closePlan, "tool");
        gtk_widget_set_valign(closePlan, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(closePlan, "Close query plan");
        gtk_accessible_update_property(GTK_ACCESSIBLE(closePlan), GTK_ACCESSIBLE_PROPERTY_LABEL, "Close query plan", -1);
        gtk_widget_set_visible(closePlan, false);
        gtk_box_append(GTK_BOX(resultBar), closePlan);
        gtk_box_append(GTK_BOX(resultBar), spacer());
        const char* kinds[] = {"Bar", "Stacked bar", "Line", "Area", "Scatter", "Donut", "Big number", nullptr};
        chartKind = gtk_drop_down_new_from_strings(kinds);
        gtk_widget_set_valign(chartKind, GTK_ALIGN_CENTER);
        gtk_accessible_update_property(GTK_ACCESSIBLE(chartKind), GTK_ACCESSIBLE_PROPERTY_LABEL, "Chart type", -1);
        g_object_set_data(G_OBJECT(chartKind), "automatic", GINT_TO_POINTER(1));
        g_signal_connect_swapped(chartKind, "notify::selected", G_CALLBACK(+[](Workspace* self) {
            if (!self->updatingResults) g_object_set_data(G_OBJECT(self->chartKind), "automatic", nullptr);
            gtk_widget_queue_draw(self->chartArea);
        }), this);
        gtk_box_append(GTK_BOX(resultBar), chartKind);
        chartExport = toolButton("Export PNG");
        g_signal_connect_swapped(chartExport, "clicked", G_CALLBACK(+[](Workspace* self) { self->exportInlineChart(); }), this);
        gtk_box_append(GTK_BOX(resultBar), chartExport);
        chartButton = toolButton("Customize…");
        gtk_widget_set_tooltip_text(chartButton, "Open the chart editor to map columns, title and save the chart");
        gtk_box_append(GTK_BOX(resultBar), chartButton);
        gtk_box_append(GTK_BOX(detail), resultBar);

        resultStack = gtk_stack_new();
        gtk_widget_set_vexpand(resultStack, true);
        output = vbox(0, "grid-frame");
        rowPreview = vbox(0);
        gtk_widget_set_vexpand(rowPreview, true);
        gtk_widget_set_margin_start(rowPreview, 24);
        gtk_widget_set_margin_end(rowPreview, 24);
        gtk_widget_set_vexpand(output, true);
        gtk_box_append(GTK_BOX(rowPreview), output);
        gtk_stack_add_named(GTK_STACK(resultStack), rowPreview, "table");
        auto chartCard = vbox(0, "chart-card");
        gtk_widget_set_margin_start(chartCard, 20);
        gtk_widget_set_margin_end(chartCard, 20);
        gtk_widget_set_margin_bottom(chartCard, 16);
        chartArea = gtk_drawing_area_new();
        gtk_widget_set_vexpand(chartArea, true);
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(chartArea), +[](GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer data) {
            static_cast<Workspace*>(data)->drawInlineChart(cr, width, height);
        }, this, nullptr);
        gtk_box_append(GTK_BOX(chartCard), chartArea);
        gtk_stack_add_named(GTK_STACK(resultStack), chartCard, "chart");
        gtk_box_append(GTK_BOX(detail), resultStack);
        planHost = vbox(0);
        gtk_widget_set_vexpand(planHost, true);
        gtk_widget_set_margin_start(planHost, 20);
        gtk_widget_set_margin_end(planHost, 20);
        gtk_widget_set_visible(planHost, false);
        gtk_box_append(GTK_BOX(detail), planHost);

        g_signal_connect_swapped(run, "clicked", G_CALLBACK(+[](Workspace* w) { w->query(false); }), this);
        g_signal_connect_swapped(runAll, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->query(false, true);
        }), this);
        g_signal_connect_swapped(explain, "clicked", G_CALLBACK(+[](Workspace* w) { w->query(true); }), this);
        g_signal_connect_swapped(formatButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->formatSQL(); }), this);
        g_signal_connect_swapped(completionButton, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->completeSQL();
        }), this);
        g_signal_connect(resultPicker, "notify::selected", G_CALLBACK(+[](GObject* picker, GParamSpec*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->updatingResults) return;
            auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook));
            auto selection = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
            if (page < 0 || static_cast<size_t>(page) >= self->queryTabs.size()) return;
            auto& tab = self->queryTabs[page];
            const auto resultCount = std::max<size_t>(1, tab.batch.size());
            if (selection < resultCount) {
                if (!tab.selectedPlan && tab.selectedResult == selection) return;
                tab.selectedPlan.reset();
                tab.selectedResult = selection;
            } else if (selection - resultCount < tab.plans.size()) {
                if (tab.selectedPlan == selection - resultCount) return;
                tab.selectedPlan = selection - resultCount;
            } else return;
            self->showTab(page);
        }), this);
        g_signal_connect(closePlan, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            const auto page = gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook));
            if (page < 0 || static_cast<size_t>(page) >= self->queryTabs.size()) return;
            auto& tab = self->queryTabs[page];
            if (!tab.selectedPlan) return;
            tab.plans.erase(tab.plans.begin() + *tab.selectedPlan);
            tab.selectedPlan.reset();
            self->showTab(page);
        }), this);
        const std::pair<GtkWidget*, void (*)(Workspace*)> menuActions[] = {
            {details, [](Workspace* w) { w->queryDetails(false); }},
            {saveSnippet, [](Workspace* w) { w->queryDetails(true); }},
            {queryLibrary, [](Workspace* w) { w->showQueryLibrary(); }},
            {reopenButton, [](Workspace* w) { w->reopenTab(); }},
            {openFile, [](Workspace* w) { w->openSQLFile(); }},
            {saveFile, [](Workspace* w) { w->saveSQLFile(); }},
            {copyQueryRow, [](Workspace* w) { w->copySelectedRow(); }},
            {savedChartsButton, [](Workspace* w) { w->showSavedCharts(); }},
            {moveTabLeft, [](Workspace* w) { w->moveActiveTab(-1); }},
            {moveTabRight, [](Workspace* w) { w->moveActiveTab(1); }},
        };
        for (const auto& [button, action] : menuActions) {
            g_object_set_data(G_OBJECT(button), "query-action", reinterpret_cast<gpointer>(action));
            g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* source, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                gtk_menu_button_popdown(GTK_MENU_BUTTON(self->queryTools));
                reinterpret_cast<void (*)(Workspace*)>(g_object_get_data(G_OBJECT(source), "query-action"))(self);
            }), this);
        }
        g_signal_connect_swapped(chartButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->openNewChart(); }), this);
        g_signal_connect_swapped(stageInsert, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::insert); }), this);
        g_signal_connect_swapped(stageUpdate, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::update); }), this);
        g_signal_connect_swapped(stageDelete, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::remove); }), this);
        g_signal_connect_swapped(reviewButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->review(); }), this);
        g_signal_connect(notebook, "switch-page", G_CALLBACK(+[](GtkNotebook*, GtkWidget*, guint page, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->showTab(page);
            self->queueSave();
        }), this);
        g_signal_connect(notebook, "page-reordered", G_CALLBACK(+[](GtkNotebook*, GtkWidget* child, guint page, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            auto& tabs = self->queryTabs;
            const auto editor = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(child));
            auto previous = std::ranges::find(tabs, editor, &QueryTab::editor);
            if (previous == tabs.end() || page >= tabs.size()) return;
            auto next = tabs.begin() + page;
            if (previous < next) std::rotate(previous, previous + 1, next + 1);
            else if (next < previous) std::rotate(next, previous, previous + 1);
            self->updateControls();
            self->queueSave();
        }), this);
        showInspector(selectedRow);
        showResultView(false);
        return detail;
    }

    // Inspector column: the page's facts about the selected object. Collapsible from the tab strip.
    GtkWidget* buildInspector() {
        inspectorColumn = vbox(0, "inspector-column");
        gtk_widget_set_hexpand(inspectorColumn, false);
        inspectorStack = gtk_stack_new();
        gtk_stack_set_vhomogeneous(GTK_STACK(inspectorStack), false);
        gtk_widget_set_vexpand(inspectorStack, true);
        pgInspectorStack = gtk_stack_new();
        gtk_stack_set_vhomogeneous(GTK_STACK(pgInspectorStack), false);
        inspector = vbox(0);
        gtk_stack_add_named(GTK_STACK(pgInspectorStack), inspector, "row");
        auto database = vbox(0);
        gtk_box_append(GTK_BOX(database), caps("Database"));
        auto databaseTitle = label("Not connected");
        gtk_widget_add_css_class(databaseTitle, "inspector-title");
        gtk_label_set_wrap(GTK_LABEL(databaseTitle), true);
        g_object_set_data(G_OBJECT(database), "title", databaseTitle);
        gtk_box_append(GTK_BOX(database), databaseTitle);
        homeFactsLabel = label("");
        gtk_label_set_wrap(GTK_LABEL(homeFactsLabel), true);
        gtk_widget_add_css_class(homeFactsLabel, "inspector-subtitle");
        gtk_widget_set_visible(homeFactsLabel, false);
        gtk_box_append(GTK_BOX(database), homeFactsLabel);
        homeInsights = vbox(18);
        gtk_widget_set_visible(homeInsights, false);
        gtk_box_append(GTK_BOX(database), homeInsights);
        gtk_stack_add_named(GTK_STACK(pgInspectorStack), database, "database");
        auto pgScroll = scroller(pgInspectorStack);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(pgScroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(pgScroll), 240);
        gtk_stack_add_named(GTK_STACK(inspectorStack), pgScroll, "postgresql");
        gtk_box_append(GTK_BOX(inspectorColumn), inspectorStack);
        productionCard = label("This is a production connection. Editing stays off unless you turn it on for this session.");
        gtk_label_set_wrap(GTK_LABEL(productionCard), true);
        gtk_label_set_max_width_chars(GTK_LABEL(productionCard), 30);
        gtk_widget_add_css_class(productionCard, "production-card");
        gtk_box_append(GTK_BOX(inspectorColumn), productionCard);
        return inspectorColumn;
    }

    // Status bar: connection state, the latest message, then engine and version, and the session's access.
    GtkWidget* buildStatusBar() {
        statusBar = hbox(16, "status-bar");
        auto state = hbox(6);
        statusDot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(statusDot, "status-dot");
        gtk_widget_set_valign(statusDot, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(state), statusDot);
        statusConnection = label("Not connected");
        gtk_box_append(GTK_BOX(state), statusConnection);
        gtk_box_append(GTK_BOX(statusBar), state);
        status = label("Disconnected");
        gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_END);
        gtk_label_set_single_line_mode(GTK_LABEL(status), true);
        gtk_widget_set_hexpand(status, true);
        g_signal_connect_swapped(status, "notify::label", G_CALLBACK(+[](Workspace* self) { self->recordSessionEvent(); }), this);
        gtk_box_append(GTK_BOX(statusBar), status);
        engineNotice = label("");
        gtk_label_set_ellipsize(GTK_LABEL(engineNotice), PANGO_ELLIPSIZE_END);
        gtk_label_set_single_line_mode(GTK_LABEL(engineNotice), true);
        gtk_widget_set_hexpand(engineNotice, true);
        gtk_widget_set_visible(engineNotice, false);
        gtk_box_append(GTK_BOX(statusBar), engineNotice);
        queryCaret = label("Ln 1, Col 1 · PostgreSQL · UTF-8");
        gtk_box_append(GTK_BOX(statusBar), queryCaret);
        endpoint = label("");
        gtk_label_set_max_width_chars(GTK_LABEL(endpoint), 50);
        gtk_label_set_ellipsize(GTK_LABEL(endpoint), PANGO_ELLIPSIZE_MIDDLE);
        gtk_box_append(GTK_BOX(statusBar), endpoint);
        engineStatus = label("");
        gtk_label_set_ellipsize(GTK_LABEL(engineStatus), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_max_width_chars(GTK_LABEL(engineStatus), 60);
        gtk_widget_set_visible(engineStatus, false);
        gtk_box_append(GTK_BOX(statusBar), engineStatus);
        statusAccessLabel = label("Read-only");
        gtk_box_append(GTK_BOX(statusBar), statusAccessLabel);
        elapsedOperation = label("");
        gtk_widget_add_css_class(elapsedOperation, "dim-label");
        gtk_box_append(GTK_BOX(statusBar), elapsedOperation);
        cancelSQLButton = gtk_button_new_with_label("Cancel SQL");
        gtk_widget_set_valign(cancelSQLButton, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(cancelSQLButton, "tool");
        g_signal_connect_swapped(cancelSQLButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->cancelSQL(); }), this);
        gtk_box_append(GTK_BOX(statusBar), cancelSQLButton);
        engineCancel = gtk_button_new_with_label("Cancel");
        gtk_widget_set_valign(engineCancel, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(engineCancel, "tool");
        gtk_widget_set_visible(engineCancel, false);
        g_signal_connect_swapped(engineCancel, "clicked", G_CALLBACK(+[](Workspace* self) {
            if (auto engine = self->visibleEngine(); engine && engine->view->cancelButton)
                g_signal_emit_by_name(engine->view->cancelButton, "clicked");
        }), this);
        gtk_box_append(GTK_BOX(statusBar), engineCancel);
        gtk_box_append(GTK_BOX(statusBar), buildSessionLog());
        return statusBar;
    }

    // Everything the shell shows for the visible page: which sidebar, inspector and connection menu, the object
    // header, the tabs, the rail's active badge and the status bar.
    void refreshShell() {
        if (!mainPages || !statusBar || closing) return;
        const bool home = gtk_stack_get_visible_child(GTK_STACK(mainPages)) == homePage;
        const auto engine = visibleEngine();
        gtk_widget_set_visible(sidebarColumn, !home && !explorerHidden);
        gtk_widget_set_visible(tabStrip, !home);
        gtk_widget_set_visible(statusBar, !home);
        gtk_widget_set_visible(headerSearch, home);
        const auto page = engine ? engine->key.c_str() : "postgresql";
        if (gtk_stack_get_child_by_name(GTK_STACK(sidebarStack), page)) gtk_stack_set_visible_child_name(GTK_STACK(sidebarStack), page);
        if (gtk_stack_get_child_by_name(GTK_STACK(connectionStack), page)) gtk_stack_set_visible_child_name(GTK_STACK(connectionStack), page);
        const bool engineInspector = engine && gtk_stack_get_child_by_name(GTK_STACK(inspectorStack), page);
        if (engineInspector || !engine) gtk_stack_set_visible_child_name(GTK_STACK(inspectorStack), page);
        gtk_widget_set_visible(inspectorColumn, !home && !inspectorHidden && (engineInspector || !engine));
        const bool table = !engine && pgMode == PgMode::table && tableTab.has_value();
        gtk_widget_set_visible(objectHeader, !home && (engine || table || uri.empty()));
        gtk_widget_set_visible(viewRow, table);
        gtk_widget_set_visible(relationSwitch, table && tableTab->inspected.has_value());
        gtk_widget_set_visible(rowActions, table && (resultRelation.has_value() || writeEnabled()));
        gtk_widget_set_visible(sqlArea, !engine && !table);
        gtk_widget_set_visible(resultBar, !engine && !table);
        gtk_widget_set_visible(queryCaret, !engine && !table && !home);
        gtk_widget_set_visible(status, !engine);
        gtk_widget_set_visible(engineNotice, engine != nullptr);
        gtk_widget_set_visible(endpoint, !engine);
        gtk_widget_set_visible(engineStatus, engine != nullptr);
        gtk_widget_set_visible(cancelSQLButton, !engine && sqlCancellation != nullptr);
        refreshObjectHeader();
        refreshSidebarHeader();
        rebuildTabs();
        refreshRail();
    }

    void refreshObjectHeader() {
        const auto engine = visibleEngine();
        EnginePage::ObjectHeader shown;
        if (engine) {
            shown = engine->view->object;
            const auto& identity = engine->view->connectedIdentity;
            if (shown.title.empty()) {
                const auto active = engine->view->saved && !engine->view->saved->activeConnection().empty() ?
                    engineConnections.find(engine->view->saved->activeConnection()) : std::nullopt;
                shown.title = active && !identity.empty() ? active->name : engineDisplayName(engine->engine);
                shown.crumb = identity.empty() ? "Not connected" : identity;
                shown.meta = identity.empty() ? "Open a saved connection from the rail, or use the connection menu." :
                    "Choose an object in the sidebar.";
            }
        } else if (tableTab) {
            shown = {tableTab->crumb, tableTab->heading, tableTab->kind, tableTab->meta};
        } else if (uri.empty()) {
            shown = {"PostgreSQL", "Not connected", "", "Pick a connection from the rail or Home, or open a new one."};
        }
        gtk_label_set_text(GTK_LABEL(objectCrumb), shown.crumb.c_str());
        gtk_widget_set_visible(objectCrumb, !shown.crumb.empty());
        if (engine || tableTab || uri.empty()) gtk_label_set_text(GTK_LABEL(title), shown.title.c_str());
        if (shown.monospace) gtk_widget_add_css_class(title, "mono");
        else gtk_widget_remove_css_class(title, "mono");
        gtk_label_set_text(GTK_LABEL(objectKind), shown.kind.c_str());
        gtk_widget_set_visible(objectKind, !shown.kind.empty());
        for (auto tone : {"kind-collection", "kind-view", "kind-key", "kind-graph"}) gtk_widget_remove_css_class(objectKind, tone);
        if (shown.kind == "Collection" || shown.kind == "Edge collection") gtk_widget_add_css_class(objectKind, "kind-collection");
        else if (shown.kind == "View" || shown.kind == "Materialized view") gtk_widget_add_css_class(objectKind, "kind-view");
        else if (shown.kind == "Graph") gtk_widget_add_css_class(objectKind, "kind-graph");
        else if (engine && engine->engine == "redis" && !shown.kind.empty()) gtk_widget_add_css_class(objectKind, "kind-key");
        gtk_label_set_text(GTK_LABEL(objectMeta), shown.meta.c_str());
    }

    void refreshSidebarHeader() {
        const auto engine = visibleEngine();
        std::string name, detail;
        bool connected = false, production = false;
        if (engine) {
            const auto& identity = engine->view->connectedIdentity;
            connected = !identity.empty();
            const auto active = engine->view->saved && !engine->view->saved->activeConnection().empty() ?
                engineConnections.find(engine->view->saved->activeConnection()) : std::nullopt;
            name = connected && active ? active->name : engineDisplayName(engine->engine);
            detail = connected ? std::string(engineDisplayName(engine->engine, active ? active->address : "")) + " · " +
                (active ? compactEndpoint(engine->engine, active->address) : identity)
                : engineDisplayName(engine->engine) + std::string(" · Not connected");
            production = connected && active && active->production;
            gtk_label_set_text(GTK_LABEL(engineStatus), (connected ? identity : std::string("Not connected")).c_str());
        } else {
            connected = !uri.empty();
            const auto profile = connectedProfile();
            name = profile ? profile->name : connected ? "PostgreSQL session" : "PostgreSQL";
            if (connected) {
                const auto fields = sessionFields();
                detail = "PostgreSQL" + (serverVersion.empty() ? std::string() : " " + serverVersion.substr(0, serverVersion.find_first_of(" .("))) +
                    " · " + (fields.host.empty() ? std::string("local socket") : fields.host) + " / " + fields.database +
                    (tunnel ? " · SSH" : "");
            } else detail = "Not connected";
            production = connected && activeProduction;
        }
        gtk_label_set_text(GTK_LABEL(sidebarName), name.c_str());
        gtk_label_set_text(GTK_LABEL(sidebarDetail), detail.c_str());
        gtk_widget_set_tooltip_text(sidebarDetail, detail.c_str());
        for (auto dot : {sidebarDot, statusDot}) {
            if (connected) gtk_widget_remove_css_class(dot, "off");
            else gtk_widget_add_css_class(dot, "off");
        }
        gtk_label_set_text(GTK_LABEL(statusConnection), connected ? "Connected" : "Not connected");
        gtk_widget_set_visible(sidebarProduction, production);
        gtk_widget_set_visible(productionCard, production);
        gtk_label_set_text(GTK_LABEL(objectsEmpty), uri.empty() ? "Not connected." : "No matching tables or views.");
    }

    // The inline chart of the SQL result section (Query.dc.html): the first column across, numeric columns as values,
    // and a text column between them as the series, stacked.
    std::pair<ResultChart::Kind, ResultChart::Dataset> inlineChart() {
        ResultChart::Mapping mapping;
        mapping.measures.clear();
        const auto& data = displayed;
        const auto numeric = [&](size_t column) {
            size_t seen = 0;
            for (const auto row : visibleResultRows) {
                if (data.isNull(row, column)) continue;
                if (!ResultChart::number(data.rows[row][column])) return false;
                ++seen;
            }
            return seen > 0;
        };
        std::vector<size_t> numbers, texts;
        for (size_t column = 1; column < data.columns.size(); ++column) (numeric(column) ? numbers : texts).push_back(column);
        if (numbers.empty()) return {ResultChart::Kind::bar, {{}, ResultChart::Axis::category, "Charts need a numeric column after the first."}};
        mapping.category = 0;
        if (!texts.empty() && numbers.size() >= 1) {
            mapping.split = texts.front();
            mapping.measures = {numbers.back()};
        } else mapping.measures = numbers;
        mapping.order = ResultChart::Order::ascending;
        mapping.kind = g_object_get_data(G_OBJECT(chartKind), "automatic") ?
            (mapping.split != std::string::npos ? ResultChart::Kind::stacked : ResultChart::Kind::bar) :
            static_cast<ResultChart::Kind>(gtk_drop_down_get_selected(GTK_DROP_DOWN(chartKind)));
        Result visible;
        visible.columns = data.columns;
        for (const auto row : visibleResultRows) {
            visible.rows.push_back(data.rows[row]);
            visible.nullColumns.push_back(row < data.nullColumns.size() ? data.nullColumns[row] : std::vector<bool>{});
        }
        return {mapping.kind, ResultChart::plot(visible, mapping)};
    }

    void drawInlineChart(cairo_t* cr, int width, int height) {
        const auto [kind, data] = inlineChart();
        ResultChart::draw(cr, width, height, kind, data, nullptr, adw_style_manager_get_dark(adw_style_manager_get_default()));
    }

    void showResultView(bool chart) {
        showingChart = chart;
        selectSegment(resultViewSwitch, chart ? 0 : 1);
        gtk_stack_set_visible_child_name(GTK_STACK(resultStack), chart && pgMode == PgMode::query ? "chart" : "table");
        gtk_widget_set_visible(chartKind, chart);
        gtk_widget_set_visible(chartExport, chart);
        if (chart) gtk_widget_queue_draw(chartArea);
    }

    void exportInlineChart() {
        const auto [kind, data] = inlineChart();
        if (data.points.empty()) return;
        std::string bytes;
        try { bytes = ResultChart::render(kind, data, false); }
        catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return;
        }
        auto dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, "Export chart");
        gtk_file_dialog_set_initial_name(dialog, "chart.png");
        gtk_file_dialog_save(dialog, GTK_WINDOW(window), nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<std::string> bytes(static_cast<std::string*>(data));
            auto file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, nullptr);
            if (!file) return;
            g_file_replace_contents(file, bytes->data(), bytes->size(), nullptr, false, G_FILE_CREATE_NONE, nullptr, nullptr, nullptr);
            g_object_unref(file);
        }, new std::string(std::move(bytes)));
        g_object_unref(dialog);
    }
