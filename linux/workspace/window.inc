// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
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
        // An AdwApplicationWindow so libadwaita dialogs (saved connections, SSH host keys) open inside it.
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
            return false;
        }), this);
        gtk_window_set_title(GTK_WINDOW(window), "DB Cowboy");
        restoreWindowPlacement();

        auto header = gtk_header_bar_new();
        gtk_widget_add_css_class(header, "survey-header");
        auto frame = adw_toolbar_view_new();
        adw_toolbar_view_set_top_bar_style(ADW_TOOLBAR_VIEW(frame), ADW_TOOLBAR_FLAT);
        adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(frame), header);
        adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), frame);
        // Survey Office title bar: Rowdy and the name on the left, command search in the middle, scope on the right.
        auto identity = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_box_append(GTK_BOX(identity), rowdyArt("rowdy-review", 32));
        auto brandName = label("DB Cowboy");
        gtk_widget_add_css_class(brandName, "survey-brand");
        gtk_box_append(GTK_BOX(identity), brandName);
        gtk_header_bar_pack_start(GTK_HEADER_BAR(header), identity);
        commandsButton = gtk_button_new();
        auto searchContent = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
        auto searchHint = label("Search commands and objects");
        gtk_widget_set_hexpand(searchHint, true);
        gtk_label_set_xalign(GTK_LABEL(searchHint), 0);
        auto searchKeys = label("Ctrl K");
        gtk_widget_add_css_class(searchKeys, "survey-search-keys");
        gtk_box_append(GTK_BOX(searchContent), searchHint);
        gtk_box_append(GTK_BOX(searchContent), searchKeys);
        gtk_button_set_child(GTK_BUTTON(commandsButton), searchContent);
        gtk_widget_add_css_class(commandsButton, "survey-search");
        gtk_widget_set_size_request(commandsButton, 345, -1);
        gtk_widget_set_tooltip_text(commandsButton, "Search commands (Ctrl+K)");
        gtk_accessible_update_property(GTK_ACCESSIBLE(commandsButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Commands", -1);
        gtk_header_bar_set_title_widget(GTK_HEADER_BAR(header), commandsButton);
        homeToggle = gtk_button_new_with_label("Workbench");
        gtk_widget_add_css_class(homeToggle, "survey-action");
        gtk_header_bar_pack_start(GTK_HEADER_BAR(header), homeToggle);
        g_signal_connect_swapped(homeToggle, "clicked", G_CALLBACK(+[](Workspace* self) {
            self->switchHome(gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage);
        }), this);
        const char* appearanceOptions[] = {"System", "Survey Paper", "Blueprint", "Canyon Clay", "Pine Night", "Midnight Transit", nullptr};
        appearancePicker = gtk_drop_down_new_from_strings(appearanceOptions);
        gtk_accessible_update_property(GTK_ACCESSIBLE(appearancePicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Appearance", -1);
        gtk_widget_set_tooltip_text(appearancePicker, "Appearance");
        gtk_header_bar_pack_start(GTK_HEADER_BAR(header), appearancePicker);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(appearancePicker), static_cast<guint>(appearance));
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
        g_signal_connect_swapped(commandsButton, "clicked", G_CALLBACK(+[](Workspace* self) {
            self->openCommands();
        }), this);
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
        // PostgreSQL scope on the right of the title bar; engine pages swap in their own.
        pgHeaderScope = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        endpoint = label("");
        gtk_label_set_max_width_chars(GTK_LABEL(endpoint), 50);
        gtk_label_set_ellipsize(GTK_LABEL(endpoint), PANGO_ELLIPSIZE_MIDDLE);
        gtk_box_append(GTK_BOX(pgHeaderScope), endpoint);
        productionBadge = label("Production");
        gtk_widget_add_css_class(productionBadge, "warning");
        gtk_box_append(GTK_BOX(pgHeaderScope), productionBadge);
        writeLabel = label("Read-only");
        gtk_widget_add_css_class(writeLabel, "survey-scope");
        gtk_box_append(GTK_BOX(pgHeaderScope), writeLabel);
        gtk_header_bar_pack_end(GTK_HEADER_BAR(header), pgHeaderScope);
        engineHeaderScope = label("");
        gtk_widget_add_css_class(engineHeaderScope, "survey-scope");
        gtk_label_set_ellipsize(GTK_LABEL(engineHeaderScope), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_max_width_chars(GTK_LABEL(engineHeaderScope), 70);
        gtk_widget_set_visible(engineHeaderScope, false);
        gtk_header_bar_pack_end(GTK_HEADER_BAR(header), engineHeaderScope);

        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_add_css_class(root, "survey");
        adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(frame), root);
        auto connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        pad(connection, 12);
        gtk_box_append(GTK_BOX(root), connection);
        pgToolbar = connection;
        const char* filters[] = {"New connection", nullptr};
        profilePicker = gtk_drop_down_new_from_strings(filters);
        gtk_box_append(GTK_BOX(connection), profilePicker);
        entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "PostgreSQL connection URL");
        gtk_entry_set_visibility(GTK_ENTRY(entry), false);
        gtk_widget_set_hexpand(entry, true);
        gtk_box_append(GTK_BOX(connection), entry);
        passwordEntry = gtk_entry_new();
        gtk_entry_set_visibility(GTK_ENTRY(passwordEntry), false);
        gtk_entry_set_placeholder_text(GTK_ENTRY(passwordEntry), "Password (optional)");
        gtk_editable_set_width_chars(GTK_EDITABLE(passwordEntry), 14);
        gtk_box_append(GTK_BOX(connection), passwordEntry);
        g_signal_connect_swapped(entry, "changed", G_CALLBACK(+[](GtkEditable* password) {
            gtk_editable_set_text(password, "");
        }), passwordEntry);
        connect = gtk_button_new_with_label("Connect");
        gtk_widget_add_css_class(connect, "suggested-action");
        gtk_box_append(GTK_BOX(connection), connect);
        disconnectButton = gtk_button_new_with_label("Disconnect");
        gtk_box_append(GTK_BOX(connection), disconnectButton);
        sshButton = gtk_button_new_with_label("SSH…");
        gtk_box_append(GTK_BOX(connection), sshButton);
        g_signal_connect_swapped(sshButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->configureSsh(); }), this);
        profileSave = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(profileSave), "Profile actions");
        auto savePopover = gtk_popover_new();
        auto saveForm = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(saveForm, 12);
        auto testProfile = gtk_button_new_with_label("Test connection");
        connectionLibraryButton = gtk_button_new_with_label("Connection library…");
        auto newProfile = gtk_button_new_with_label("New connection…");
        profileRemove = gtk_button_new_with_label("Remove saved profile…");
        gtk_box_append(GTK_BOX(saveForm), connectionLibraryButton);
        gtk_box_append(GTK_BOX(saveForm), newProfile);
        gtk_box_append(GTK_BOX(saveForm), testProfile);
        gtk_box_append(GTK_BOX(saveForm), profileRemove);
        profileEditor = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_box_append(GTK_BOX(profileEditor), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        gtk_box_append(GTK_BOX(profileEditor), label("Current connection"));
        gtk_box_append(GTK_BOX(saveForm), profileEditor);
        profileName = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(profileName), "Connection name");
        auto confirmSave = gtk_button_new_with_label("Save");
        gtk_box_append(GTK_BOX(profileEditor), profileName);
        profileProduction = gtk_check_button_new_with_label("Production connection");
        gtk_box_append(GTK_BOX(profileEditor), profileProduction);
        profilePasswordPolicy = gtk_drop_down_new_from_strings(profilePasswordPolicies);
        gtk_accessible_update_property(GTK_ACCESSIBLE(profilePasswordPolicy), GTK_ACCESSIBLE_PROPERTY_LABEL, "Password storage", -1);
        gtk_box_append(GTK_BOX(profileEditor), label("Password storage"));
        gtk_box_append(GTK_BOX(profileEditor), profilePasswordPolicy);
        profileNotice = label("");
        gtk_label_set_wrap(GTK_LABEL(profileNotice), true);
        gtk_box_append(GTK_BOX(profileEditor), confirmSave);
        gtk_box_append(GTK_BOX(saveForm), profileNotice);
        gtk_popover_set_child(GTK_POPOVER(savePopover), saveForm);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(profileSave), savePopover);
        g_signal_connect(savePopover, "notify::visible", G_CALLBACK(+[](GObject* popover, GParamSpec*, gpointer data) {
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
        g_signal_connect_swapped(testProfile, "clicked", G_CALLBACK(+[](Workspace* w) { w->testConnection(); }), this);
        g_signal_connect_swapped(connectionLibraryButton, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->profileSave));
            w->showConnections();
        }), this);
        g_signal_connect_swapped(newProfile, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->profileSave));
            w->showConnectionEditor();
        }), this);
        g_signal_connect_swapped(profileRemove, "clicked", G_CALLBACK(+[](Workspace* w) { w->confirmRemoveProfile(); }), this);
        gtk_box_append(GTK_BOX(connection), profileSave);
        extensions = gtk_button_new_with_label("Extensions");
        activity = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(activity), "Activity");
        auto activityPopover = gtk_popover_new();
        auto activityChoices = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        pad(activityChoices, 6);
        actionButton(activityChoices, "Server sessions and query history", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(activity));
            showActivity(false);
        });
        largestTablesButton = actionButton(activityChoices, "Largest tables", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(activity));
            showCatalogue("Largest tables", Database::largestTables);
        });
        idleIndexesButton = actionButton(activityChoices, "Indexes with zero scans", [this] {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(activity));
            showCatalogue("Indexes with zero scans", Database::idleIndexes);
        });
        gtk_popover_set_child(GTK_POPOVER(activityPopover), activityChoices);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(activity), activityPopover);
        vectors = gtk_button_new_with_label("Vector Lab");
        gtk_box_append(GTK_BOX(connection), extensions);
        gtk_box_append(GTK_BOX(connection), activity);
        gtk_box_append(GTK_BOX(connection), vectors);

        auto split = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        mainPages = gtk_stack_new();
        gtk_widget_set_vexpand(mainPages, true);
        gtk_box_append(GTK_BOX(root), mainPages);
        buildHome();
        gtk_stack_add_named(GTK_STACK(mainPages), split, "workbench");
        switchHome(!startupCheck);
        auto sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        objectExplorer = sidebar;
        pad(sidebar, 12);
        gtk_widget_set_size_request(sidebar, 230, -1);
        auto explorerHeader = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        findObjectArt = rowdyArt("04-find-object", 40);
        offlineArt = rowdyArt("10-offline", 40);
        gtk_widget_set_visible(findObjectArt, !uri.empty());
        gtk_widget_set_visible(offlineArt, uri.empty());
        gtk_box_append(GTK_BOX(explorerHeader), findObjectArt);
        gtk_box_append(GTK_BOX(explorerHeader), offlineArt);
        auto explorerTitle = label("Object explorer");
        gtk_widget_add_css_class(explorerTitle, "survey-caps");
        gtk_widget_set_hexpand(explorerTitle, true);
        gtk_box_append(GTK_BOX(explorerHeader), explorerTitle);
        refreshSchemaButton = gtk_button_new_from_icon_name("view-refresh-symbolic");
        gtk_widget_add_css_class(refreshSchemaButton, "flat");
        gtk_widget_set_tooltip_text(refreshSchemaButton, "Refresh schema");
        gtk_accessible_update_property(GTK_ACCESSIBLE(refreshSchemaButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Refresh schema", -1);
        g_signal_connect_swapped(refreshSchemaButton, "clicked", G_CALLBACK(+[](Workspace* self) { self->refreshSchema(); }), this);
        gtk_box_append(GTK_BOX(explorerHeader), refreshSchemaButton);
        gtk_box_append(GTK_BOX(sidebar), explorerHeader);
        explorerSearch = gtk_search_entry_new();
        gtk_box_append(GTK_BOX(sidebar), explorerSearch);
        explorerExtensionMenu = extensionMenu(sidebar);
        objects = gtk_list_box_new();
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
        gtk_list_box_set_header_func(GTK_LIST_BOX(objects), +[](GtkListBoxRow* row, GtkListBoxRow* previous, gpointer) {
            const auto schema = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "schema"));
            const auto before = previous ? static_cast<const char*>(g_object_get_data(G_OBJECT(previous), "schema")) : nullptr;
            if (!schema || g_strcmp0(schema, before) == 0) {
                gtk_list_box_row_set_header(row, nullptr);
                return;
            }
            auto heading = label(schema);
            gtk_widget_add_css_class(heading, "heading");
            pad(heading, 7);
            gtk_list_box_row_set_header(row, heading);
        }, nullptr, nullptr);
        g_signal_connect_swapped(explorerSearch, "search-changed", G_CALLBACK(gtk_list_box_invalidate_filter), objects);
        gtk_box_append(GTK_BOX(sidebar), scroller(objects));
        gtk_paned_set_start_child(GTK_PANED(split), sidebar);
        gtk_paned_set_resize_start_child(GTK_PANED(split), false);

        auto detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(detail, 14);
        gtk_paned_set_end_child(GTK_PANED(split), detail);
        title = label("Connect to PostgreSQL");
        gtk_widget_add_css_class(title, "workspace-title");
        gtk_widget_set_hexpand(title, true);
        auto detailHeader = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(detailHeader), title);
        explorerToggle = gtk_button_new_from_icon_name("sidebar-show-symbolic");
        gtk_widget_set_tooltip_text(explorerToggle, "Hide object explorer");
        gtk_accessible_update_property(GTK_ACCESSIBLE(explorerToggle), GTK_ACCESSIBLE_PROPERTY_LABEL, "Hide object explorer", -1);
        g_signal_connect_swapped(explorerToggle, "clicked", G_CALLBACK(+[](Workspace* self) { self->toggleObjectExplorer(); }), this);
        gtk_box_append(GTK_BOX(detailHeader), explorerToggle);
        gtk_box_append(GTK_BOX(detail), detailHeader);
        auto tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_add_css_class(tabs, "survey-tabs");
        for (size_t i = 0; i < relationTabs.size(); ++i) {
            auto tab = gtk_button_new_with_label(relationTitles[i]);
            auto tip = std::string(relationTitles[i]) + " · Alt+" + std::to_string(i + 1);
            if (i == static_cast<size_t>(RelationSection::relationships)) tip = "Inspect relationships. Alt+5 opens the diagram.";
            gtk_widget_set_tooltip_text(tab, tip.c_str());
            relationTabs[i] = tab;
            g_object_set_data(G_OBJECT(tab), "section", GUINT_TO_POINTER(i));
            g_signal_connect(tab, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                self->inspect(static_cast<RelationSection>(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "section"))));
            }), this);
            gtk_box_append(GTK_BOX(tabs), tab);
        }
        refreshTableButton = gtk_button_new_from_icon_name("view-refresh-symbolic");
        gtk_widget_set_tooltip_text(refreshTableButton, "Refresh table view");
        gtk_accessible_update_property(GTK_ACCESSIBLE(refreshTableButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Refresh table view", -1);
        g_signal_connect_swapped(refreshTableButton, "clicked", G_CALLBACK(+[](Workspace* self) { self->refreshTableView(); }), this);
        gtk_box_append(GTK_BOX(tabs), refreshTableButton);
        exportButton = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(exportButton), "Export");
        auto exportPopover = gtk_popover_new();
        auto exportOptions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        pad(exportOptions, 6);
        actionButton(exportOptions, "CSV…", [this] { gtk_menu_button_popdown(GTK_MENU_BUTTON(exportButton)); exportRows(false); });
        actionButton(exportOptions, "JSON…", [this] { gtk_menu_button_popdown(GTK_MENU_BUTTON(exportButton)); exportRows(true); });
        gtk_popover_set_child(GTK_POPOVER(exportPopover), exportOptions);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(exportButton), exportPopover);
        gtk_box_append(GTK_BOX(tabs), exportButton);
        chartButton = gtk_button_new_with_label("Chart");
        gtk_box_append(GTK_BOX(tabs), chartButton);
        relationshipButton = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(relationshipButton), "Table");
        auto tablePopover = gtk_popover_new();
        auto tableOptions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        pad(tableOptions, 8);
        gtk_popover_set_child(GTK_POPOVER(tablePopover), tableOptions);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(relationshipButton), tablePopover);
        auto tableDraft = gtk_button_new_with_label("Query this table in SQL");
        auto diagram = gtk_button_new_with_label("Relationship diagram");
        g_signal_connect(tableDraft, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            gtk_menu_button_popdown(GTK_MENU_BUTTON(self->relationshipButton));
            self->openTableDraft();
        }), this);
        g_signal_connect(diagram, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            gtk_menu_button_popdown(GTK_MENU_BUTTON(self->relationshipButton));
            self->openRelationships();
        }), this);
        gtk_box_append(GTK_BOX(tableOptions), tableDraft);
        gtk_box_append(GTK_BOX(tableOptions), diagram);
        gtk_box_append(GTK_BOX(tabs), relationshipButton);
        resultPicker = gtk_drop_down_new(nullptr, nullptr);
        gtk_widget_set_visible(resultPicker, false);
        gtk_accessible_update_property(GTK_ACCESSIBLE(resultPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Query output", -1);
        gtk_box_append(GTK_BOX(tabs), resultPicker);
        closePlan = gtk_button_new_from_icon_name("window-close-symbolic");
        gtk_widget_set_tooltip_text(closePlan, "Close query plan");
        gtk_accessible_update_property(GTK_ACCESSIBLE(closePlan), GTK_ACCESSIBLE_PROPERTY_LABEL, "Close query plan", -1);
        gtk_widget_set_visible(closePlan, false);
        gtk_box_append(GTK_BOX(tabs), closePlan);
        gtk_box_append(GTK_BOX(detail), tabs);
        auto rowActions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        previousPage = gtk_button_new_from_icon_name("go-previous-symbolic");
        nextPage = gtk_button_new_from_icon_name("go-next-symbolic");
        pageSummary = label("");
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
        writeToggle = gtk_check_button_new_with_label("Enable row edits");
        stageInsert = gtk_button_new_with_label("Stage insert");
        stageUpdate = gtk_button_new_with_label("Stage update");
        stageDelete = gtk_button_new_with_label("Stage delete");
        for (auto action : {writeToggle, stageInsert, stageUpdate, stageDelete})
            gtk_box_append(GTK_BOX(rowActions), action);
        gtk_box_append(GTK_BOX(detail), rowActions);
        stagedChangesBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        stagedChangesLabel = label("");
        gtk_widget_set_hexpand(stagedChangesLabel, true);
        gtk_box_append(GTK_BOX(stagedChangesBar), stagedChangesLabel);
        discardChangesButton = actionButton(stagedChangesBar, "Discard batch…", [this] { confirmDiscardBatch(); });
        reviewButton = gtk_button_new_with_label("Review & apply");
        gtk_box_append(GTK_BOX(stagedChangesBar), reviewButton);
        gtk_box_append(GTK_BOX(detail), stagedChangesBar);
        resultTools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gridSearch = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(gridSearch), "Search loaded rows");
        gtk_accessible_update_property(GTK_ACCESSIBLE(gridSearch), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search loaded rows", -1);
        gtk_widget_set_hexpand(gridSearch, true);
        g_signal_connect(gridSearch, "changed", G_CALLBACK(+[](GtkEditable* entry, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            const char* text = gtk_editable_get_text(entry);
            if (self->gridOptions.search == text) return;
            self->gridOptions.search = text;
            self->renderResult();
        }), this);
        resetGridButton = gtk_button_new_with_label("Reset view");
        g_signal_connect(resetGridButton, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->gridOptions = {};
            gtk_editable_set_text(GTK_EDITABLE(self->gridSearch), "");
            self->renderResult();
        }), this);
        gridSummary = label("");
        gtk_widget_add_css_class(gridSummary, "dim-label");
        for (auto control : {gridSearch, resetGridButton, gridSummary}) gtk_box_append(GTK_BOX(resultTools), control);
        copyGridSelection = actionButton(resultTools, "Copy selection", [this] { copyResultSelection(); });
        gtk_box_append(GTK_BOX(detail), resultTools);
        output = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        rowPreview = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_vexpand(rowPreview, true);
        gtk_paned_set_start_child(GTK_PANED(rowPreview), output);
        inspector = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(inspector, 12);
        auto inspectorScroll = scroller(inspector);
        gtk_widget_set_size_request(inspectorScroll, 205, -1);
        gtk_paned_set_end_child(GTK_PANED(rowPreview), inspectorScroll);
        gtk_paned_set_resize_end_child(GTK_PANED(rowPreview), false);
        gtk_box_append(GTK_BOX(detail), rowPreview);
        planHost = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_vexpand(planHost, true);
        gtk_widget_set_visible(planHost, false);
        gtk_box_append(GTK_BOX(detail), planHost);
        showInspector(selectedRow);
        auto queryArea = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        readOnlySQL = gtk_check_button_new_with_label("Read-only SQL");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), true);
        gtk_widget_set_tooltip_text(readOnlySQL, "Turn off to review and confirm each run that can write to PostgreSQL.");
        gtk_box_append(GTK_BOX(actions), readOnlySQL);
        run = gtk_button_new_with_label("Run statement");
        runAll = gtk_button_new_with_label("Run all");
        explain = gtk_button_new_with_label("Explain plan");
        formatButton = gtk_button_new_with_label("Format SQL");
        completionButton = gtk_button_new_with_label("Completions");
        auto newTab = gtk_button_new_with_label("New tab");
        removeTab = gtk_button_new_with_label("Close tab");
        historyButton = gtk_button_new_with_label("Query history");
        g_signal_connect_swapped(historyButton, "clicked", G_CALLBACK(+[](Workspace* self) {
            self->showActivity(true);
        }), this);
        queryTools = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(queryTools), "Query tools");
        auto queryPopover = gtk_popover_new();
        auto queryChoices = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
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
        for (auto choice : {details, openFile, saveFile, copyQueryRow, saveSnippet, queryLibrary, savedChartsButton, reopenButton, moveTabLeft, moveTabRight})
            gtk_box_append(GTK_BOX(queryChoices), choice);
        gtk_popover_set_child(GTK_POPOVER(queryPopover), queryChoices);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(queryTools), queryPopover);
        for (auto action : {run, runAll, explain, formatButton, completionButton, newTab, removeTab, historyButton, queryTools})
            gtk_box_append(GTK_BOX(actions), action);
        notebook = gtk_notebook_new();
        gtk_notebook_set_scrollable(GTK_NOTEBOOK(notebook), true);
        gtk_box_append(GTK_BOX(queryArea), notebook);
        queryCaret = label("Ln 1, Col 1 · PostgreSQL · UTF-8");
        gtk_widget_add_css_class(queryCaret, "dim-label");
        gtk_box_append(GTK_BOX(queryArea), queryCaret);
        gtk_box_append(GTK_BOX(queryArea), actions);
        gtk_box_append(GTK_BOX(detail), queryArea);
        status = label("Disconnected");
        gtk_label_set_wrap(GTK_LABEL(status), true);
        gtk_label_set_selectable(GTK_LABEL(status), true);
        pad(status, 10);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_add_css_class(footer, "survey-status");
        auto sessionLogToggle = buildSessionLog();
        gtk_widget_set_margin_start(sessionLogToggle, 10);
        gtk_box_append(GTK_BOX(footer), sessionLogToggle);
        g_signal_connect_swapped(status, "notify::label", G_CALLBACK(+[](Workspace* self) { self->recordSessionEvent(); }), this);
        gtk_widget_set_hexpand(status, true);
        gtk_box_append(GTK_BOX(footer), status);
        engineStatus = label("");
        gtk_widget_set_hexpand(engineStatus, true);
        gtk_label_set_xalign(GTK_LABEL(engineStatus), 1);
        pad(engineStatus, 10);
        gtk_widget_set_visible(engineStatus, false);
        gtk_box_append(GTK_BOX(footer), engineStatus);
        elapsedOperation = label("");
        gtk_widget_add_css_class(elapsedOperation, "dim-label");
        gtk_widget_set_margin_end(elapsedOperation, 10);
        gtk_box_append(GTK_BOX(footer), elapsedOperation);
        cancelSQLButton = gtk_button_new_with_label("Cancel SQL");
        gtk_widget_set_valign(cancelSQLButton, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_end(cancelSQLButton, 10);
        gtk_box_append(GTK_BOX(footer), cancelSQLButton);
        gtk_box_append(GTK_BOX(root), footer);
        g_signal_connect_swapped(cancelSQLButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->cancelSQL(); }), this);

        g_signal_connect_swapped(connect, "clicked", G_CALLBACK(+[](Workspace* w) { w->open(); }), this);
        g_signal_connect_swapped(disconnectButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->disconnect(); }), this);
        g_signal_connect_swapped(entry, "activate", G_CALLBACK(+[](Workspace* w) { w->open(); }), this);
        g_signal_connect_swapped(passwordEntry, "activate", G_CALLBACK(+[](Workspace* w) { w->open(); }), this);
        g_signal_connect(profilePicker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            static_cast<Workspace*>(data)->pickProfile();
        }), this);
        g_signal_connect_swapped(confirmSave, "clicked", G_CALLBACK(+[](Workspace* w) { w->saveProfile(); }), this);
        g_signal_connect_swapped(profileName, "activate", G_CALLBACK(+[](Workspace* w) { w->saveProfile(); }), this);
        g_signal_connect_swapped(run, "clicked", G_CALLBACK(+[](Workspace* w) { w->query(false); }), this);
        g_signal_connect_swapped(runAll, "clicked", G_CALLBACK(+[](Workspace* w) { w->query(false, true); }), this);
        g_signal_connect_swapped(explain, "clicked", G_CALLBACK(+[](Workspace* w) { w->query(true); }), this);
        g_signal_connect_swapped(formatButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->formatSQL(); }), this);
        g_signal_connect_swapped(completionButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->completeSQL(); }), this);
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
        g_signal_connect_swapped(newTab, "clicked", G_CALLBACK(+[](Workspace* w) { w->addTab(); }), this);
        g_signal_connect_swapped(removeTab, "clicked", G_CALLBACK(+[](Workspace* w) { w->closeTab(); }), this);
        g_signal_connect_swapped(details, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->queryDetails(false);
        }), this);
        g_signal_connect_swapped(saveSnippet, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->queryDetails(true);
        }), this);
        g_signal_connect_swapped(queryLibrary, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->showQueryLibrary();
        }), this);
        g_signal_connect_swapped(reopenButton, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->reopenTab();
        }), this);
        g_signal_connect_swapped(openFile, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->openSQLFile();
        }), this);
        g_signal_connect_swapped(saveFile, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->saveSQLFile();
        }), this);
        g_signal_connect_swapped(copyQueryRow, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->copySelectedRow();
        }), this);
        g_signal_connect_swapped(chartButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->openNewChart(); }), this);
        g_signal_connect_swapped(savedChartsButton, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->showSavedCharts();
        }), this);
        g_signal_connect_swapped(moveTabLeft, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->moveActiveTab(-1);
        }), this);
        g_signal_connect_swapped(moveTabRight, "clicked", G_CALLBACK(+[](Workspace* w) {
            gtk_menu_button_popdown(GTK_MENU_BUTTON(w->queryTools));
            w->moveActiveTab(1);
        }), this);
        g_signal_connect_swapped(writeToggle, "toggled", G_CALLBACK(+[](Workspace* w) {
            w->checkedRows.clear();
            w->renderResult();
        }), this);
        g_signal_connect_swapped(readOnlySQL, "toggled", G_CALLBACK(+[](Workspace* w) { w->updateControls(); }), this);
        g_signal_connect_swapped(stageInsert, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::insert); }), this);
        g_signal_connect_swapped(stageUpdate, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::update); }), this);
        g_signal_connect_swapped(stageDelete, "clicked", G_CALLBACK(+[](Workspace* w) { w->stage(ChangeKind::remove); }), this);
        g_signal_connect_swapped(reviewButton, "clicked", G_CALLBACK(+[](Workspace* w) { w->review(); }), this);
        g_signal_connect_swapped(extensions, "clicked", G_CALLBACK(+[](Workspace* w) {
            w->openExtensions();
        }), this);
        g_signal_connect_swapped(vectors, "clicked", G_CALLBACK(+[](Workspace* w) {
            w->openVectorLab();
        }), this);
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
        g_signal_connect(objects, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            self->selection = row ? gtk_list_box_row_get_index(row) : -1;
            self->updateControls();
            if (row && !self->restoringRelationSelection) self->inspect(RelationSection::rows);
        }), this);

        loadProfiles();
        if (!engineHomeListener) engineHomeListener = engineConnections.subscribe([this] { if (!closing) updateHome(); });
        engineConnections.attach(store);
        loadLibrary();
        restoreDrafts(std::string{});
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
        gtk_label_set_text(GTK_LABEL(title), "Connect to PostgreSQL");
        updateControls();
        gtk_window_present(GTK_WINDOW(window));
        if (startupCheck) {
            g_idle_add(+[](gpointer data) -> gboolean {
                auto self = static_cast<Workspace*>(data);
                self->workspaceWritable = false;
                self->libraryWritable = false;
                self->restoreDrafts(SQLWorkspace{{{"Query 1", "SELECT 1"}, {"Query 2", "SELECT '雪'", true}}, 1, 3,
                    {{"SELECT 1", false, 1800000, 1, 38}}});
                self->workspaceWritable = true;
                self->closeTab();
                const bool retainedOnCloseFailure = self->queryTabs.size() == 2 && self->library.closed.empty();
                self->workspaceWritable = false;
                self->closeTab();
                bool closed = self->queryTabs.size() == 1 && !self->library.closed.empty() &&
                    self->library.closed.front().sql == "SELECT '雪'";
                self->reopenTab();
                closed = closed && retainedOnCloseFailure && !self->library.closed.empty() &&
                    self->library.closed.front().sql == "SELECT '雪'";
                auto inventory = self->showExtensionInventory({{"pg_trgm", "1.6", "1.6", "cowboy insights", "Text similarity", {}},
                    {"pg_cron", "", "1.6", "", "Scheduled jobs", {}}}, "");
                auto extensions = static_cast<ExtensionPanel*>(g_object_get_data(G_OBJECT(inventory), "extension-panel"));
                auto picker = GTK_DROP_DOWN(extensions->picker);
                gtk_drop_down_set_selected(picker, 1);
                bool gated = !gtk_widget_get_visible(extensions->insight) && !gtk_widget_get_visible(extensions->footprint);
                gtk_drop_down_set_selected(picker, 0);
                bool opens = gtk_widget_get_visible(extensions->insight) && gtk_widget_get_visible(extensions->footprint);
                g_signal_emit_by_name(extensions->insight, "clicked");
                auto windows = gtk_window_list_toplevels();
                bool workbench = false;
                for (auto node = windows; node; node = node->next) {
                    auto modal = GTK_WINDOW(node->data);
                    if (gtk_window_get_transient_for(modal) != GTK_WINDOW(inventory)) continue;
                    auto panel = static_cast<std::shared_ptr<InsightPanel>*>(g_object_get_data(G_OBJECT(modal), "extension-insight"));
                    workbench = panel && (*panel)->first && (*panel)->second &&
                        g_strcmp0(gtk_window_get_title(modal), "Text similarity") == 0;
                    gtk_window_destroy(modal);
                }
                g_list_free(windows);
                gtk_window_destroy(GTK_WINDOW(inventory));
                auto guide = self->showExtensionInventory({}, "", false);
                const auto guidePanel = static_cast<ExtensionPanel*>(g_object_get_data(G_OBJECT(guide), "extension-panel"));
                const bool offline = guidePanel->matches.size() == ExtensionGuide::entries().size() &&
                    guidePanel->matches.size() >= 80 && !gtk_widget_get_sensitive(guidePanel->reload) &&
                    !gtk_widget_get_visible(guidePanel->editable);
                gtk_drop_down_set_selected(GTK_DROP_DOWN(guidePanel->filter), 1);
                gtk_editable_set_text(GTK_EDITABLE(guidePanel->search), "TRIGRAM");
                const bool matchedGuide = guidePanel->matches.size() == 1 && guidePanel->selected() &&
                    guidePanel->selected()->name == "pg_trgm" && gtk_widget_get_visible(guidePanel->docs) &&
                    !gtk_widget_get_visible(guidePanel->insight) && !gtk_widget_get_visible(guidePanel->footprint) &&
                    !gtk_widget_get_visible(guidePanel->actions[0]);
                gtk_window_destroy(GTK_WINDOW(guide));
                auto laboratory = self->showVectorLab({{"public", "fixture", "embedding", "vector", "3", "", "fixture"}});
                auto laboratoryData = static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(laboratory), "vector-panel"));
                auto experiment = *laboratoryData;
                gtk_drop_down_set_selected(GTK_DROP_DOWN(experiment->display), 4);
                bool gatedExperiment = !gtk_widget_get_sensitive(experiment->quality);
                experiment->inspection.rows.rows = {{"Anchor", "[1,0,0]", "[null,null,\"a\"]", "[1]", "[1]"}};
                experiment->inspection.scopes.rows = {{"[null,null,\"a\"]", "Pipeline a"}, {"[null,null,\"b\"]", "Pipeline b"}};
                gtk_list_box_append(GTK_LIST_BOX(experiment->sample), label("Anchor"));
                gtk_list_box_select_row(GTK_LIST_BOX(experiment->sample), gtk_list_box_get_row_at_index(GTK_LIST_BOX(experiment->sample), 0));
                gtk_drop_down_set_selected(GTK_DROP_DOWN(experiment->targetSpace), 1);
                bool opensExperiment = gtk_widget_get_sensitive(experiment->quality) && gtk_widget_get_sensitive(experiment->loadMatches) &&
                    !gtk_widget_get_sensitive(experiment->compare) &&
                    g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(experiment->details)), "experiments") == 0;
                gtk_window_destroy(GTK_WINDOW(laboratory));
                const Relation focus{"public", "route_assignments"};
                const Relation audit{"public", "route_audit", "r", false};
                const Relation zone{"routes.archive", "route.zone"};
                auto relationships = self->showRelationships(focus, false, {{
                    {"previous_assignment_fk", focus, focus, "previous_assignment", "id"},
                    {"route_audit_assignment_fkey", audit, focus, "assignment", "id"},
                    {"route_zone_fk", focus, zone, "\"Zone A\", zone_b", "a, b"}
                }, false});
                auto diagram = static_cast<RelationshipDiagram*>(
                    g_object_get_data(G_OBJECT(relationships), "relationship-diagram"));
                gtk_range_set_value(GTK_RANGE(diagram->scale), 1.25);
                bool relationshipControls = diagram->cards.size() == 3 && diagram->edges.size() == 3 &&
                    diagram->zoom == 1.25 && gtk_drawing_area_get_content_width(GTK_DRAWING_AREA(diagram->canvas)) == 945 &&
                    g_strcmp0(gtk_widget_get_tooltip_text(diagram->cards.back()),
                              "Browse rows in routes.archive.route.zone") == 0;
                gtk_window_destroy(GTK_WINDOW(relationships));
                Result filterFixture;
                filterFixture.columns = {"id", "note"};
                const std::string jsonFixture = R"JSON({"count":9007199254740993,"count":1.00e+999,"text":"\u96ea\/🙂"})JSON";
                filterFixture.rows = {{"10", "NULL"}, {"2", "NULL"}, {"3", jsonFixture}};
                filterFixture.nullColumns = {{false, false}, {false, true}, {false, false}};
                self->show(std::move(filterFixture));
                self->selectedRow = 1;
                gtk_editable_set_text(GTK_EDITABLE(self->gridSearch), "null");
                bool filtered = self->visibleResultRows == std::vector<size_t>{0} && self->selectedRow == noRow;
                g_signal_emit_by_name(self->resetGridButton, "clicked");
                bool gridControls = filtered && self->visibleResultRows == std::vector<size_t>{0, 1, 2};
                auto resultScroll = gtk_widget_get_first_child(self->output);
                auto viewport = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(resultScroll));
                auto resultGrid = GTK_GRID(gtk_viewport_get_child(GTK_VIEWPORT(viewport)));
                auto columnToResize = gtk_grid_get_child_at(resultGrid, resultGridFirstDataColumn + 1, 0);
                std::unique_ptr<GListModel, decltype(&g_object_unref)> resizeControllers(
                    gtk_widget_observe_controllers(columnToResize), g_object_unref);
                bool resized = false;
                for (guint index = 0; index < g_list_model_get_n_items(resizeControllers.get()); ++index) {
                    std::unique_ptr<GObject, decltype(&g_object_unref)> controller(
                        G_OBJECT(g_list_model_get_item(resizeControllers.get(), index)), g_object_unref);
                    if (!GTK_IS_GESTURE_DRAG(controller.get())) continue;
                    g_signal_emit_by_name(controller.get(), "drag-begin", 800.0, 2.0);
                    g_signal_emit_by_name(controller.get(), "drag-update", 1000.0, 0.0);
                    int requested = 0;
                    gtk_widget_get_size_request(columnToResize, &requested, nullptr);
                    resized = requested == 800 && self->resultColumnWidth(1) == 800;
                    g_signal_emit_by_name(controller.get(), "drag-update", -1000.0, 0.0);
                    gtk_widget_get_size_request(columnToResize, &requested, nullptr);
                    resized = resized && requested == 80 && self->resultColumnWidth(1) == 80;
                    break;
                }
                gridControls = gridControls && resized;
                self->switchHome(false);
                const auto applyCellFilter = [&](size_t row) {
                    self->showCellMenu(row, 1, 40, 20);
                    auto actions = gtk_popover_get_child(GTK_POPOVER(self->cellMenu));
                    auto filter = gtk_widget_get_last_child(actions);
                    g_signal_emit_by_name(filter, "clicked");
                    const bool correct = self->cellMenu == nullptr && self->visibleResultRows == std::vector<size_t>{row};
                    g_signal_emit_by_name(self->resetGridButton, "clicked");
                    return correct;
                };
                gridControls = gridControls && applyCellFilter(0) && applyCellFilter(1);
                gridControls = gridControls && self->resultColumnWidth(1) == 80;
                auto cellWindow = self->inspectResultCell(2, 1);
                auto cellBody = gtk_window_get_child(GTK_WINDOW(cellWindow));
                auto modes = gtk_widget_get_next_sibling(gtk_widget_get_first_child(cellBody));
                if (GTK_IS_NOTEBOOK(modes)) {
                    auto rawPage = gtk_notebook_get_nth_page(GTK_NOTEBOOK(modes), 0);
                    auto rawEditor = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(rawPage));
                    auto formattedPage = gtk_notebook_get_nth_page(GTK_NOTEBOOK(modes), 1);
                    auto formattedEditor = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(formattedPage));
                    gridControls = gridControls && gtk_notebook_get_n_pages(GTK_NOTEBOOK(modes)) == 2 &&
                        self->editorContents(rawEditor) == jsonFixture &&
                        self->editorContents(formattedEditor) == "{\n  \"count\": 9007199254740993,\n  \"count\": 1.00e+999,\n"
                            R"JSON(  "text": "\u96ea\/🙂")JSON" "\n}" &&
                        !CellJsonPreview::format(R"JSON({"count":01})JSON") && !CellJsonPreview::format("[1,]");
                } else gridControls = false;
                gtk_window_destroy(GTK_WINDOW(cellWindow));
                Result reference;
                reference.rows = {{"shipment_depot", "public.depots", "SELECT * FROM public.depots WHERE code = 'DEN' LIMIT 100;"}};
                auto pickerWindow = self->showReferencePicker(reference);
                auto pickerBody = gtk_window_get_child(GTK_WINDOW(pickerWindow));
                auto pickerScroll = gtk_widget_get_first_child(pickerBody);
                auto pickerRows = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(pickerScroll));
                if (GTK_IS_VIEWPORT(pickerRows)) pickerRows = gtk_viewport_get_child(GTK_VIEWPORT(pickerRows));
                auto pickerRow = gtk_widget_get_first_child(pickerRows);
                auto openDraft = gtk_widget_get_last_child(pickerRow);
                g_signal_emit_by_name(openDraft, "clicked");
                bool referenceControls = self->queryTabs.size() == 3 &&
                    self->queryTabs.back().title == "Reference / public.depots" &&
                    self->editorContents(self->queryTabs.back().editor) == reference.rows[0][2] &&
                    self->queryTabs.back().result.rows.empty();
                self->closeTab();
                gtk_notebook_set_current_page(GTK_NOTEBOOK(self->notebook), 0);
                auto commandWindow = self->openCommands();
                auto commandSearch = gtk_widget_get_first_child(gtk_window_get_child(GTK_WINDOW(commandWindow)));
                gtk_editable_set_text(GTK_EDITABLE(commandSearch), "unmatched-command");
                gtk_editable_set_text(GTK_EDITABLE(commandSearch), "favorite query 2");
                g_signal_emit_by_name(commandSearch, "activate");
                const auto commandControls = gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)) == 1;
                const auto selectedEditor = self->queryTabs[1].editor;
                self->moveActiveTab(-1);
                bool tabOrder = self->queryTabs.front().editor == selectedEditor &&
                    self->queryTabs.front().favorite && gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)) == 0;
                self->moveActiveTab(1);
                tabOrder = tabOrder && self->queryTabs.back().editor == selectedEditor &&
                    gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)) == 1;
                Result chartFixture;
                chartFixture.columns = {"day", "total", "volume"};
                chartFixture.rows = {{"2026-01-01", "2", "3"}, {"2026-01-04", "8", "9"}};
                auto& chartTab = self->queryTabs[1];
                chartTab.batch = {Result{}, chartFixture};
                chartTab.selectedResult = 1;
                self->showTab(1);
                auto chartWindow = ResultChart::open(GTK_WINDOW(self->window), chartFixture, {}, 1, self->chartSave(chartTab.editor));
                auto chart = static_cast<ResultChart::View*>(g_object_get_data(G_OBJECT(chartWindow), "result-chart"));
                gtk_check_button_set_active(GTK_CHECK_BUTTON(chart->measures.at(2)), true);
                gtk_drop_down_set_selected(GTK_DROP_DOWN(chart->kind), static_cast<guint>(ResultChart::Kind::line));
                gtk_editable_set_text(GTK_EDITABLE(chart->title), "Saved shipment chart");
                gtk_drop_down_set_selected(GTK_DROP_DOWN(chart->colors), static_cast<guint>(ResultChart::Palette::ocean));
                const bool chartControls = chart->data.axis == ResultChart::Axis::time && chart->data.points.size() == 4 &&
                    chart->data.points[1].x - chart->data.points[0].x == 259'200 && gtk_widget_get_sensitive(chart->svg);
                auto chartFooter = gtk_widget_get_last_child(gtk_window_get_child(GTK_WINDOW(chartWindow)));
                g_signal_emit_by_name(gtk_widget_get_last_child(chartFooter), "clicked");
                const bool chartSaved = chartTab.charts.size() == 1 && chartTab.charts.front().resultSet == 1 &&
                    chartTab.charts.front().title == "Saved shipment chart" &&
                    chartTab.charts.front().palette == ResultChart::Palette::ocean &&
                    chartTab.charts.front().measures.size() == 2 && self->chartResult(chartTab, 1).has_value() &&
                    !self->chartResult(chartTab, 0).has_value() && gtk_widget_get_sensitive(self->savedChartsButton);
                bool chartRebound = false;
                if (chartSaved) {
                    std::swap(chartFixture.columns[1], chartFixture.columns[2]);
                    for (auto& row : chartFixture.rows) std::swap(row[1], row[2]);
                    auto reopened = ResultChart::open(GTK_WINDOW(self->window), chartFixture, chartTab.charts.front());
                    auto view = static_cast<ResultChart::View*>(g_object_get_data(G_OBJECT(reopened), "result-chart"));
                    chartRebound = view->data.points.size() == 4 && view->data.points.front().series == "total" &&
                        view->data.points.front().value == 2;
                    gtk_window_destroy(GTK_WINDOW(reopened));
                    chartFixture.columns[1] = "new_value";
                    auto unavailable = ResultChart::open(GTK_WINDOW(self->window), chartFixture, chartTab.charts.front());
                    view = static_cast<ResultChart::View*>(g_object_get_data(G_OBJECT(unavailable), "result-chart"));
                    chartRebound = chartRebound && view->data.message.starts_with("Missing columns: volume") &&
                        !gtk_widget_get_sensitive(view->svg);
                    gtk_window_destroy(GTK_WINDOW(unavailable));
                }
                self->startupPassed = self->queryTabs.size() == 2 &&
                    closed && self->queryTabs.back().favorite &&
                    self->editorContents(self->queryTabs.back().editor) == "SELECT '雪'" &&
                    gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)) == 1 &&
                    self->history.size() == 1 && gated && opens && workbench && offline && matchedGuide && gatedExperiment && opensExperiment &&
                    relationshipControls && gridControls && referenceControls && commandControls && chartControls &&
                    chartSaved && chartRebound && tabOrder && self->verifyStartupConnectionLibrary() &&
                    self->verifyStartupConnectionEditor() && self->verifyStartupActivity() && self->verifyStartupRowEditor();
                auto& planTab = self->queryTabs.back();
                planTab.plans = {
                    std::make_shared<PostgresPlan>(R"JSON([{"Plan":{"Node Type":"Result","Plan Rows":1,"Total Cost":0.01}}])JSON"),
                    std::make_shared<PostgresPlan>(R"JSON([{"Plan":{"Node Type":"Nested Loop","Plan Rows":4,"Total Cost":3.5,"Plans":[{"Node Type":"Seq Scan","Relation Name":"fixture","Plan Rows":2,"Total Cost":1.4}]}}])JSON")};
                planTab.selectedPlan = 1;
                self->showTab(1);
                bool planControls = gtk_widget_get_visible(self->planHost) && !gtk_widget_get_visible(self->rowPreview);
                auto pane = gtk_widget_get_first_child(self->planHost);
                auto split = pane ? gtk_widget_get_last_child(pane) : nullptr;
                if (GTK_IS_PANED(split)) {
                    auto tree = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(gtk_paned_get_start_child(GTK_PANED(split))));
                    auto selection = GTK_SINGLE_SELECTION(gtk_list_view_get_model(GTK_LIST_VIEW(tree)));
                    auto inspector = gtk_paned_get_end_child(GTK_PANED(split));
                    auto actions = gtk_widget_get_first_child(inspector);
                    auto copyPlan = gtk_widget_get_last_child(actions);
                    auto detailScroll = gtk_widget_get_last_child(inspector);
                    auto details = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(detailScroll));
                    gtk_single_selection_set_selected(selection, 1);
                    const auto detail = self->editorContents(details);
                    gtk_single_selection_set_selected(selection, GTK_INVALID_LIST_POSITION);
                    planControls = planControls && GTK_IS_BUTTON(copyPlan) &&
                        g_strcmp0(gtk_button_get_label(GTK_BUTTON(copyPlan)), "Copy JSON") == 0 &&
                        gtk_widget_get_sensitive(copyPlan) && detail.find("\"Seq Scan\"") != std::string::npos &&
                        detail.find("\"Plans\"") == std::string::npos &&
                        self->editorContents(details).find("\"Plans\"") != std::string::npos;
                } else planControls = false;
                auto outputPicker = GTK_DROP_DOWN(self->resultPicker);
                planControls = planControls && gtk_drop_down_get_selected(outputPicker) == 3 &&
                    gtk_widget_get_visible(self->closePlan);
                gtk_drop_down_set_selected(outputPicker, 1);
                planControls = planControls && self->displayed.rows == planTab.batch[1].rows &&
                    !gtk_widget_get_visible(self->planHost) && gtk_widget_get_visible(self->rowPreview);
                gtk_drop_down_set_selected(outputPicker, 2);
                planControls = planControls && planTab.selectedPlan == 0 && gtk_widget_get_visible(self->planHost);
                g_signal_emit_by_name(self->closePlan, "clicked");
                self->startupPassed = self->startupPassed && planControls && !planTab.selectedPlan && planTab.plans.size() == 1 &&
                    planTab.plans.front()->roots.front().label == "Nested Loop" && self->displayed.rows == planTab.batch[1].rows;
                if (!self->startupPassed) g_printerr("PostgreSQL workspace control regression.\n");
                auto draftLab = self->showVectorLab({{"public", "draft_fixture", "embedding", "sparsevec", "5000", "", "vector_schema"}});
                auto draftPanel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(draftLab), "vector-panel"));
                const bool draftControls = gtk_widget_get_visible(draftPanel->draftIndex) &&
                    !gtk_widget_is_sensitive(draftPanel->load) && !gtk_widget_is_sensitive(draftPanel->health);
                const auto beforeDraft = self->queryTabs.size();
                g_signal_emit_by_name(draftPanel->draftIndex, "clicked");
                self->startupPassed = self->startupPassed && draftControls && self->queryTabs.size() == beforeDraft + 1 &&
                    self->queryTabs.back().title == "Index draft_fixture.embedding" &&
                    self->editorContents(self->queryTabs.back().editor).find("\"vector_schema\".\"sparsevec_cosine_ops\"") != std::string::npos &&
                    self->queryTabs.back().batch.empty() && !self->busy;
                if (self->queryTabs.size() > beforeDraft) self->closeTab();
                self->switchHome(true);
                auto recent = gtk_widget_get_first_child(self->homeRecentQueries);
                self->startupPassed = self->startupPassed && GTK_IS_BUTTON(recent) &&
                    g_strcmp0(gtk_button_get_label(GTK_BUTTON(recent)), "SELECT 1") == 0 &&
                    gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) == self->homePage;
                // Engine workspaces are main-window pages: leaving one for Survey Office keeps the view for reopening.
                const auto engineShown = [&](GtkWidget* workspace) {
                    auto current = self->visibleEngine();
                    return current && current->view->pageRoot == workspace && current->view->pageShown &&
                        !gtk_widget_get_visible(self->pgToolbar) && gtk_widget_get_visible(self->engineStatus);
                };
                const auto checkReopen = [&](GtkWidget* workspace, const char* key, auto reopen) {
                    if (!workspace || !engineShown(workspace)) {
                        g_printerr("Engine page did not open in the main window: %s\n", key);
                        self->startupPassed = false;
                        return;
                    }
                    auto view = g_object_get_data(G_OBJECT(workspace), key);
                    self->switchHome(true);
                    const bool left = !self->visibleEngine() && gtk_widget_get_visible(self->pgToolbar) &&
                        gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) == self->homePage;
                    const bool retained = view && left && (self->*reopen)() == workspace && engineShown(workspace) &&
                        g_object_get_data(G_OBJECT(workspace), key) == view;
                    if (!retained) g_printerr("Engine workspace did not survive reopening: %s\n", key);
                    self->startupPassed = self->startupPassed && retained;
                    self->switchHome(true);
                };
                const auto awaitEngineOperation = [](auto pending) {
                    const auto deadline = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
                    while (pending() && g_get_monotonic_time() < deadline) {
                        if (!g_main_context_iteration(nullptr, false)) g_usleep(1000);
                    }
                    return !pending();
                };
                auto mongo = self->openMongoWorkspace();
                self->startupPassed = self->startupPassed && mongo && gtk_widget_get_visible(mongo);
                if (mongo) {
                    auto view = static_cast<MongoView*>(g_object_get_data(G_OBJECT(mongo), "mongo-workspace"));
                    const bool controls = view && view->verifyWorkspaceControls();
                    self->startupPassed = self->startupPassed && controls;
                    if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_MONGO_URI")) {
                        const bool read = controls && view->verifyLiveAggregation(awaitEngineOperation, fixture);
                        if (!read) g_printerr("MongoDB live aggregation regression.\n");
                        self->startupPassed = self->startupPassed && read;
                    }
                }
                checkReopen(mongo, "mongo-workspace", &Workspace::openMongoWorkspace);
                auto redis = self->openRedisWorkspace();
                self->startupPassed = self->startupPassed && redis && gtk_widget_get_visible(redis);
                if (redis) {
                    auto view = static_cast<RedisView*>(g_object_get_data(G_OBJECT(redis), "redis-workspace"));
                    const bool controls = view && view->verifyHashCommandPreview();
                    self->startupPassed = self->startupPassed && controls;
                    if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_REDIS_URI")) {
                        const bool read = controls && view->verifyLivePatterns(awaitEngineOperation, fixture);
                        if (!read) g_printerr("Redis live pattern regression.\n");
                        self->startupPassed = self->startupPassed && read;
                    }
                }
                checkReopen(redis, "redis-workspace", &Workspace::openRedisWorkspace);
                auto sqlite = self->openSqliteWorkspace();
                if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_SQLITE_FILE")) {
                    auto view = sqlite ? static_cast<SqliteView*>(g_object_get_data(G_OBJECT(sqlite), "sqlite-workspace")) : nullptr;
                    const bool passed = view && view->verifyLiveWorkspace(awaitEngineOperation, fixture,
                        g_getenv("DBCOWBOY_STARTUP_SQLITE_FAULTY_FILE"));
                    if (!passed) g_printerr("SQLite live file workspace regression.\n");
                    self->startupPassed = self->startupPassed && passed;
                }
                checkReopen(sqlite, "sqlite-workspace", &Workspace::openSqliteWorkspace);
                auto mysql = self->openMySqlWorkspace();
                if (mysql) {
                    auto view = static_cast<MySqlView*>(g_object_get_data(G_OBJECT(mysql), "mysql-workspace"));
                    const auto verified = view && view->verifyRejectedSwitch(awaitEngineOperation);
                    if (!verified) g_printerr("MySQL connection switch regression.\n");
                    self->startupPassed = self->startupPassed && verified;
                    const std::pair<const char*, bool> scopes[] = {
                        {"DBCOWBOY_STARTUP_MYSQL_URI", false}, {"DBCOWBOY_STARTUP_MARIADB_URI", true}
                    };
                    for (const auto& [variable, mariaDB] : scopes) {
                        if (const auto fixture = g_getenv(variable)) {
                            const bool passed = verified && view->verifyLiveWorkspace(awaitEngineOperation, fixture, mariaDB);
                            if (!passed) g_printerr("%s live workspace regression.\n", mariaDB ? "MariaDB" : "MySQL");
                            self->startupPassed = self->startupPassed && passed;
                        }
                    }
                }
                checkReopen(mysql, "mysql-workspace", &Workspace::openMySqlWorkspace);
                auto arango = self->openArangoWorkspace();
                self->startupPassed = self->startupPassed && arango && gtk_widget_get_visible(arango);
                if (arango) {
                    auto view = static_cast<ArangoView*>(g_object_get_data(G_OBJECT(arango), "arango-workspace"));
                    const auto graph = view && view->verifyGraphNavigation();
                    const auto switchRetained = graph && view->verifyRejectedSwitch(awaitEngineOperation);
                    if (!graph) g_printerr("ArangoDB graph navigation regression.\n");
                    else if (!switchRetained) g_printerr("ArangoDB connection switch regression.\n");
                    self->startupPassed = self->startupPassed && graph && switchRetained;
                    if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_ARANGO_URI")) {
                        const auto followed = switchRetained && view->verifyLiveEdge(awaitEngineOperation, fixture);
                        if (!followed) g_printerr("ArangoDB live edge navigation regression.\n");
                        self->startupPassed = self->startupPassed && followed;
                    }
                }
                checkReopen(arango, "arango-workspace", &Workspace::openArangoWorkspace);
                auto cql = self->openCqlWorkspace();
                self->startupPassed = self->startupPassed && cql && gtk_widget_get_visible(cql);
                if (cql) {
                    auto view = static_cast<CqlView*>(g_object_get_data(G_OBJECT(cql), "cql-workspace"));
                    const auto verified = view && view->verifyWorkspaceControls(awaitEngineOperation);
                    if (!verified) g_printerr("CQL workspace control regression.\n");
                    self->startupPassed = self->startupPassed && verified;
                    if (const auto fixture = g_getenv("DBCOWBOY_STARTUP_CQL_URI")) {
                        const auto paged = verified && view->verifyPaging(awaitEngineOperation, fixture);
                        if (!paged) g_printerr("CQL workspace paging regression.\n");
                        self->startupPassed = self->startupPassed && paged;
                    }
                }
                checkReopen(cql, "cql-workspace", &Workspace::openCqlWorkspace);
                self->switchHome(false);
                const auto relationalGrid = self->verifyStartupRelationalGrid();
                if (!relationalGrid) g_printerr("Relational grid projection regression.\n");
                self->startupPassed = self->startupPassed && self->verifyStartupMultiDelete() && self->verifyStartupWriteGrants() && self->verifyStartupSessionLog() &&
                    self->verifyStartupWindowPlacement() && self->verifyStartupAppearance() && self->verifyStartupSQLHighlight() &&
                    self->verifyStartupDocumentCommands() && relationalGrid && self->verifyStartupObjectExplorer();
                self->verifyStartupRelationRestore();
                return G_SOURCE_REMOVE;
            }, this);
        }
    }
