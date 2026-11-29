// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void showOperationTime(bool running) {
        const auto seconds = (g_get_monotonic_time() - operationStarted) / G_TIME_SPAN_SECOND;
        const std::unique_ptr<char, decltype(&g_free)> display(g_strdup_printf("%s · %02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT,
            running ? "Running" : "Last operation", seconds / 60, seconds % 60), g_free);
        gtk_label_set_text(GTK_LABEL(elapsedOperation), display.get());
    }

    void recordSessionEvent() {
        const auto message = gtk_label_get_text(GTK_LABEL(status));
        if (std::ranges::all_of(std::string_view(message), [](char character) { return g_ascii_isspace(character); })) return;
        const auto length = std::min<glong>(1200, g_utf8_strlen(message, -1));
        const std::unique_ptr<char, decltype(&g_free)> entry(g_utf8_substring(message, 0, length), g_free);
        if (!sessionEvents.empty() && sessionEvents.back().message == entry.get()) return;
        const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> now(g_date_time_new_now_local(), g_date_time_unref);
        const std::unique_ptr<char, decltype(&g_free)> time(g_date_time_format(now.get(), "%X"), g_free);
        const std::unique_ptr<char, decltype(&g_free)> timestamp(g_date_time_format(now.get(), "%c"), g_free);
        sessionEvents.push_back({time.get(), timestamp.get(), entry.get()});
        if (sessionEvents.size() > 200) sessionEvents.erase(sessionEvents.begin());
        if (gtk_widget_get_visible(sessionLogPopover)) renderSessionLog();
    }

    void renderSessionLog() {
        const auto list = GTK_LIST_BOX(sessionLogList);
        gtk_list_box_remove_all(list);
        std::unique_ptr<char, decltype(&g_free)> search(g_strdup(gtk_editable_get_text(GTK_EDITABLE(sessionLogSearch))), g_free);
        const std::unique_ptr<char, decltype(&g_free)> filter(g_utf8_casefold(g_strstrip(search.get()), -1), g_free);
        for (const auto& event : sessionEvents | std::views::reverse) {
            if (*filter) {
                const std::unique_ptr<char, decltype(&g_free)> folded(g_utf8_casefold(event.message.c_str(), -1), g_free);
                if (!g_strstr_len(folded.get(), -1, filter.get())) continue;
            }
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            pad(row, 6);
            auto time = label(event.time.c_str());
            gtk_widget_add_css_class(time, "dim-label");
            gtk_widget_set_valign(time, GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(row), time);
            auto message = label(event.message.c_str());
            gtk_widget_set_hexpand(message, true);
            gtk_label_set_wrap(GTK_LABEL(message), true);
            gtk_label_set_wrap_mode(GTK_LABEL(message), PANGO_WRAP_WORD_CHAR);
            gtk_label_set_selectable(GTK_LABEL(message), true);
            gtk_box_append(GTK_BOX(row), message);
            auto copy = gtk_button_new_with_label("Copy");
            gtk_widget_set_valign(copy, GTK_ALIGN_START);
            gtk_widget_set_tooltip_text(copy, "Copy log entry");
            g_object_set_data_full(G_OBJECT(copy), "session-entry", g_strdup((event.timestamp + "  " + event.message).c_str()), g_free);
            g_signal_connect(copy, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
                const auto entry = static_cast<const char*>(g_object_get_data(G_OBJECT(button), "session-entry"));
                gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)), entry);
            }), nullptr);
            gtk_box_append(GTK_BOX(row), copy);
            gtk_list_box_append(list, row);
        }
        const bool empty = !gtk_widget_get_first_child(sessionLogList);
        gtk_label_set_text(GTK_LABEL(sessionLogEmpty), sessionEvents.empty() ? "No messages in this session yet." : "No messages match this search.");
        gtk_widget_set_visible(sessionLogEmpty, empty);
    }

    GtkWidget* buildSessionLog() {
        sessionLogPopover = gtk_popover_new();
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 10);
        gtk_widget_set_size_request(body, 550, 290);
        auto description = label("Workspace messages from this run are kept in memory.");
        gtk_widget_add_css_class(description, "dim-label");
        gtk_box_append(GTK_BOX(body), description);
        sessionLogSearch = gtk_search_entry_new();
        g_object_set(sessionLogSearch, "placeholder-text", "Search the session log", nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(sessionLogSearch), GTK_ACCESSIBLE_PROPERTY_LABEL, "Search the session log", -1);
        gtk_box_append(GTK_BOX(body), sessionLogSearch);
        sessionLogEmpty = label("No messages in this session yet.");
        gtk_box_append(GTK_BOX(body), sessionLogEmpty);
        sessionLogList = gtk_list_box_new();
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(sessionLogList), GTK_SELECTION_NONE);
        auto scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), sessionLogList);
        gtk_widget_set_vexpand(scroll, true);
        gtk_box_append(GTK_BOX(body), scroll);
        gtk_popover_set_child(GTK_POPOVER(sessionLogPopover), body);
        g_signal_connect_swapped(sessionLogPopover, "show", G_CALLBACK(+[](Workspace* self) { self->renderSessionLog(); }), this);
        g_signal_connect_swapped(sessionLogSearch, "search-changed", G_CALLBACK(+[](Workspace* self) { self->renderSessionLog(); }), this);
        auto toggle = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(toggle), "Session log");
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(toggle), sessionLogPopover);
        gtk_widget_set_valign(toggle, GTK_ALIGN_CENTER);
        return toggle;
    }

    void refreshPalette(AdwStyleManager* styles) const {
        // Structure from designs/*.html; colours follow below per palette (high contrast keeps the system colours).
        std::string css = R"css(
            .workspace-title, .survey-page-title { font-size: 32px; font-weight: 700; letter-spacing: -1px; }
            .engine-page label.title-2 { font-size: 32px; font-weight: 700; letter-spacing: -1px; }
            .column-heading { font-weight: 700; }
            .result label { padding: 8px 12px; }
            .survey-brand { font-size: 18px; font-weight: 700; }
            .survey-search { min-height: 30px; padding: 0 12px; border-radius: 5px; font-size: 13px; font-weight: 400; }
            .survey-search-keys { font-size: 11px; opacity: 0.75; }
            .survey-scope { font-weight: 600; }
            .survey-caps { font-size: 11px; font-weight: 700; letter-spacing: 1px; text-transform: uppercase; }
            .survey-tabs button { background: none; box-shadow: none; border-radius: 0; padding: 8px 6px; min-height: 0; }
            .survey-tabs button.active-tab { font-weight: 700; box-shadow: inset 0 -3px currentColor; }
            notebook > header > tabs > tab:checked { font-weight: 700; box-shadow: inset 0 -3px currentColor; }
            columnview > header > button { font-weight: 650; }
            .survey-status { min-height: 34px; }
            .engine-crumbs { padding: 6px 12px 0 8px; font-size: 13px; }
            .production-badge { font-size: 12px; font-weight: 700; padding: 2px 8px; border-radius: 4px; border: 1px solid currentColor; }
            .mode-tabs { border-bottom: 1px solid alpha(currentColor, 0.25); margin-bottom: 4px; }
            .write-actions-title { font-weight: 700; }
            .write-actions-note { font-size: 12px; }
            .write-actions button { font-size: 13px; font-weight: 400; padding: 3px 8px; min-height: 0; border-radius: 4px; }
            .home-cards flowboxchild { padding: 0; }
            .home-card { padding: 14px 16px; border-radius: 6px; }
            .home-card-name { font-size: 15px; font-weight: 700; }
            .home-card-detail { font-size: 12px; font-weight: 400; }
        )css";
        if (!adw_style_manager_get_high_contrast(styles)) {
            const auto palette = appearance == WorkspaceAppearance::system
                ? (adw_style_manager_get_dark(styles) ? WorkspaceAppearance::pineNight : WorkspaceAppearance::surveyPaper)
                : appearance;
            const auto& colors = surveyPalettes.at(static_cast<size_t>(palette) - 1);
            const std::pair<const char*, const char*> tokens[] = {
                {"survey_paper", colors.paper}, {"survey_ink", colors.ink}, {"survey_header", colors.header},
                {"survey_heading", colors.heading}, {"survey_line", colors.line},
                {"window_bg_color", "@survey_paper"}, {"window_fg_color", "@survey_ink"},
                {"view_bg_color", colors.field}, {"view_fg_color", "@survey_ink"},
                {"card_bg_color", colors.field}, {"card_fg_color", "@survey_ink"},
                {"accent_bg_color", colors.accent}, {"accent_fg_color", colors.accentText}, {"accent_color", "@accent_bg_color"},
                {"survey_status", colors.statusBar}, {"survey_selected", colors.selected}, {"survey_selected_bar", colors.selectedBar},
                {"survey_caps", colors.caps}, {"survey_tab", colors.tab}, {"survey_tab_line", colors.tabLine},
            };
            for (const auto& [name, color] : tokens)
                css += std::string("@define-color ") + name + " " + color + ";\n";
            css += R"css(
                .survey { background: @survey_paper; color: @survey_ink; }
                .survey-header { background: @survey_header; color: white; }
                .survey-header .survey-search { background: #e9efe4; color: #264b40; }
                .survey-header .survey-search:hover { background: #f4f7f0; }
                .survey-header .survey-action,
                .survey-header dropdown > button { background: transparent; color: white; }
                .survey-header .survey-action:hover,
                .survey-header dropdown > button:hover { background: rgba(255,255,255,0.14); }
                .column-heading { background: @survey_heading; }
                .result label { border-bottom: 1px solid @survey_line; }
                columnview > header > button { background: @survey_heading; }
                .survey-caps { color: @survey_caps; }
                .survey-tabs button { color: @survey_ink; }
                .survey-tabs button.active-tab { color: @survey_tab; box-shadow: inset 0 -3px @survey_tab_line; }
                notebook > header > tabs > tab:checked { color: @survey_tab; box-shadow: inset 0 -3px @survey_tab_line; }
                .survey list > row:selected, .survey listview > row:selected, .survey columnview > listview > row:selected {
                    background: @survey_selected; color: @survey_ink; box-shadow: inset 3px 0 @survey_selected_bar;
                }
                .survey-status { background: @survey_status; border-top: 1px solid @survey_line; }
                .engine-crumbs { color: @survey_caps; }
                .production-badge { color: @accent_bg_color; }
                .mode-tabs { border-bottom-color: @survey_line; }
                .home-card { background: @view_bg_color; color: @survey_ink; border: 1px solid @survey_line; box-shadow: none; }
                .home-card:hover { background: @survey_selected; }
                .home-card-detail { color: @survey_caps; }
            )css";
            css += colors.dark ? ".write-actions-note { color: @survey_caps; }\n" : R"css(
                .write-actions-note { color: #53695a; }
                .write-actions button:disabled { background: #eceee7; color: #758078; border: 1px solid #d5dad2; box-shadow: none; }
            )css";
        }
        gtk_css_provider_load_from_string(appearanceCSS.get(), css.c_str());
        if (closing) return;
        const auto dark = adw_style_manager_get_dark(styles);
        const auto highContrast = adw_style_manager_get_high_contrast(styles);
        for (const auto& tab : queryTabs) {
            auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab.editor));
            if (auto highlighter = SQLHighlighter::forBuffer(buffer)) highlighter->setAppearance(dark, highContrast);
        }
    }

    void applyAppearance(WorkspaceAppearance choice) {
        appearance = choice;
        auto setting = ADW_COLOR_SCHEME_DEFAULT;
        if (choice != WorkspaceAppearance::system)
            setting = surveyPalettes.at(static_cast<size_t>(choice) - 1).dark
                ? ADW_COLOR_SCHEME_FORCE_DARK : ADW_COLOR_SCHEME_FORCE_LIGHT;
        auto styles = adw_style_manager_get_default();
        adw_style_manager_set_color_scheme(styles, setting);
        refreshPalette(styles);
    }

    void installAppearance() {
        if (appearanceCSS) return;
        appearanceCSS.reset(gtk_css_provider_new());
        gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(appearanceCSS.get()),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        auto styles = adw_style_manager_get_default();
        auto changed = +[](GObject* source, GParamSpec*, gpointer data) {
            static_cast<Workspace*>(data)->refreshPalette(ADW_STYLE_MANAGER(source));
        };
        g_signal_connect(styles, "notify::dark", G_CALLBACK(changed), this);
        g_signal_connect(styles, "notify::high-contrast", G_CALLBACK(changed), this);
        applyAppearance(WorkspaceAppearance::system);
    }

    const SavedConnection* selectedConnection() const {
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePicker));
        return index > 0 && index <= profiles.size() ? &profiles[index - 1] : nullptr;
    }

    GtkStringList* profileNames() const {
        return GTK_STRING_LIST(gtk_drop_down_get_model(GTK_DROP_DOWN(profilePicker)));
    }

    void updateControls() {
        if (findObjectArt && offlineArt) {
            gtk_widget_set_visible(findObjectArt, !uri.empty());
            gtk_widget_set_visible(offlineArt, uri.empty());
        }
        if (busy && !operationStarted) {
            operationStarted = g_get_monotonic_time();
            showOperationTime(true);
            operationClock = g_timeout_add_seconds(1, +[](gpointer data) -> gboolean {
                auto self = static_cast<Workspace*>(data);
                if (self->closing) {
                    self->operationClock = 0;
                    return G_SOURCE_REMOVE;
                }
                self->showOperationTime(true);
                return G_SOURCE_CONTINUE;
            }, this);
        } else if (!busy && operationStarted) {
            showOperationTime(false);
            operationStarted = 0;
            if (operationClock) g_clear_handle_id(&operationClock, g_source_remove);
        }
        gtk_widget_set_visible(cancelSQLButton, sqlCancellation != nullptr);
        gtk_widget_set_sensitive(cancelSQLButton, !cancellingSQL);
        if (sqlCancellation) {
            const char* label = "Cancel SQL";
            switch (sqlCancellation->kind) {
                case SQLCancellation::Kind::read: label = "Cancel read"; break;
                case SQLCancellation::Kind::stagedChanges: label = "Cancel changes"; break;
                case SQLCancellation::Kind::extensionChange: label = "Cancel extension change"; break;
                case SQLCancellation::Kind::sql: break;
            }
            gtk_button_set_label(GTK_BUTTON(cancelSQLButton), label);
        }
        gtk_widget_set_sensitive(entry, !busy);
        gtk_widget_set_sensitive(passwordEntry, !busy);
        gtk_widget_set_sensitive(profilePicker, !busy);
        gtk_widget_set_sensitive(profileSave, !busy);
        gtk_widget_set_sensitive(connectionLibraryButton, !busy && profileStoreReady);
        gtk_widget_set_sensitive(sshButton, !busy);
        gtk_button_set_label(GTK_BUTTON(sshButton), configuredSsh ? "SSH on…" : "SSH…");
        gtk_widget_set_visible(productionBadge, activeProduction);
        gtk_widget_set_sensitive(connect, !busy && pending.empty());
        gtk_widget_set_sensitive(disconnectButton, !busy && pending.empty() && !uri.empty());
        gtk_widget_set_sensitive(objects, !busy);
        gtk_widget_set_sensitive(refreshSchemaButton, !busy && !uri.empty());
        gtk_widget_set_sensitive(refreshTableButton, canRefreshTableView());
        gtk_widget_set_sensitive(explorerExtensionMenu, !busy);
        gtk_widget_set_sensitive(run, !busy && !uri.empty());
        gtk_widget_set_sensitive(runAll, !busy && !uri.empty());
        gtk_widget_set_sensitive(readOnlySQL, !busy && !uri.empty());
        gtk_widget_set_sensitive(resultPicker, !busy);
        gtk_widget_set_sensitive(closePlan, !busy);
        gtk_widget_set_sensitive(explain, !busy && !uri.empty());
        gtk_widget_set_sensitive(exportButton, !busy && !displayed.columns.empty());
        gtk_widget_set_sensitive(chartButton, !busy && !visibleResultRows.empty());
        gtk_widget_set_visible(resultTools, !displayed.columns.empty());
        gtk_widget_set_sensitive(resultTools, !busy);
        gtk_widget_set_sensitive(resetGridButton, !gridOptions.search.empty() || !gridOptions.filters.empty() || gridOptions.sort.has_value());
        gtk_widget_set_sensitive(copyGridSelection, !checkedRows.empty() || selectedRow < displayed.rows.size());
        gtk_widget_set_sensitive(relationshipButton, !busy && selection >= 0 && !uri.empty());
        gtk_widget_set_sensitive(commandsButton, !busy);
        auto browsing = resultRelation && selection >= 0 && *resultRelation == relations.at(static_cast<size_t>(selection));
        gtk_widget_set_visible(previousPage, browsing);
        gtk_widget_set_visible(nextPage, browsing);
        gtk_widget_set_visible(pageSummary, browsing);
        gtk_widget_set_sensitive(previousPage, browsing && !busy && pending.empty() && tablePage > 0);
        gtk_widget_set_sensitive(nextPage, browsing && !busy && pending.empty() && displayed.truncated);
        gtk_widget_set_sensitive(formatButton, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(completionButton, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(extensions, !busy);
        gtk_widget_set_sensitive(activity, !busy);
        gtk_widget_set_sensitive(largestTablesButton, !busy && !uri.empty());
        gtk_widget_set_sensitive(idleIndexesButton, !busy && !uri.empty());
        gtk_widget_set_sensitive(vectors, !busy && !uri.empty());
        gtk_widget_set_sensitive(historyButton, !busy);
        gtk_widget_set_sensitive(notebook, !busy);
        gtk_widget_set_sensitive(removeTab, !busy && queryTabs.size() > 1);
        gtk_widget_set_sensitive(queryTools, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(copyQueryRow, !busy && selectedRow < displayed.rows.size());
        const auto query = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        gtk_widget_set_sensitive(savedChartsButton, !busy && query >= 0 &&
                                 static_cast<size_t>(query) < queryTabs.size() && !queryTabs[query].charts.empty());
        gtk_widget_set_sensitive(moveTabLeft, !busy && query > 0);
        gtk_widget_set_sensitive(moveTabRight, !busy && query >= 0 && static_cast<size_t>(query + 1) < queryTabs.size());
        gtk_widget_set_sensitive(reopenButton, !busy && !library.closed.empty());
        for (auto tab : relationTabs)
            gtk_widget_set_sensitive(tab, !busy && selection >= 0);
        gtk_widget_set_sensitive(writeToggle, !busy && !uri.empty());
        auto enabled = writeEnabled() && !busy && resultRelation && resultRelation->editable();
        gtk_widget_set_sensitive(stageInsert, enabled && changeGranted(ChangeKind::insert));
        auto keyed = enabled && resultRelation->keyed;
        const auto hasSnapshot = selectedRow < displayed.snapshots.size();
        gtk_widget_set_sensitive(stageUpdate, keyed && hasSnapshot && changeGranted(ChangeKind::update));
        gtk_widget_set_sensitive(stageDelete, keyed && changeGranted(ChangeKind::remove) && (hasSnapshot || !checkedRows.empty()));
        const auto deleteTitle = checkedRows.empty() ? std::string("Stage delete") :
            "Stage delete (" + std::to_string(checkedRows.size()) + ")";
        gtk_button_set_label(GTK_BUTTON(stageDelete), deleteTitle.c_str());
        gtk_widget_set_sensitive(reviewButton, !busy && !pending.empty());
        gtk_button_set_label(GTK_BUTTON(reviewButton), writeEnabled() && !stagedTargetUnavailable() ? "Review & apply" : "Review changes");
        gtk_widget_set_sensitive(discardChangesButton, !busy && !pending.empty());
        gtk_widget_set_visible(stagedChangesBar, !pending.empty() || resultRelation.has_value());
        auto note = pending.empty() && resultRelation ? (displayed.partialProjection ?
            "Showing columns readable by this role. Staging row changes requires table-wide SELECT." :
            resultRelation->rowEditNote(writeEnabled(), displayed.rowEditAccess)) : "";
        if (note.empty()) note = RowChange::batchSummary(pending);
        gtk_label_set_text(GTK_LABEL(stagedChangesLabel), note.c_str());
        std::string access;
        if (writeEnabled()) access = "Row edits enabled";
        if (!gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) {
            if (!access.empty()) access += " · ";
            access += "SQL writes require review";
        }
        gtk_label_set_text(GTK_LABEL(writeLabel), access.empty() ? "Read-only" : access.c_str());
        updateHome();
    }

    void switchHome(bool show) {
        if (!leaveEnginePage()) return;
        gtk_stack_set_visible_child_name(GTK_STACK(mainPages), show ? "home" : "workbench");
        gtk_button_set_label(GTK_BUTTON(homeToggle), show ? "Workbench" : "Home");
        if (show) updateHome();
    }

    void toggleObjectExplorer() {
        const bool show = !gtk_widget_get_visible(objectExplorer);
        gtk_widget_set_visible(objectExplorer, show);
        const auto description = show ? "Hide object explorer" : "Show object explorer";
        gtk_widget_set_tooltip_text(explorerToggle, description);
        gtk_accessible_update_property(GTK_ACCESSIBLE(explorerToggle), GTK_ACCESSIBLE_PROPERTY_LABEL, description, -1);
        if (show && !busy) gtk_widget_grab_focus(explorerSearch);
    }

    bool handleTableShortcut(guint key, GdkModifierType modifiers) {
        if (!(modifiers & GDK_ALT_MASK) || (modifiers & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_SUPER_MASK | GDK_META_MASK)) ||
            gtk_stack_get_visible_child(GTK_STACK(mainPages)) == homePage || visibleEngine()) return false;
        if (key == GDK_KEY_0) {
            toggleObjectExplorer();
            return true;
        }
        if (busy || uri.empty() || selection < 0 || key < GDK_KEY_1 ||
            key - GDK_KEY_1 >= relationTitles.size()) return false;
        const auto view = static_cast<RelationSection>(key - GDK_KEY_1);
        if (view == RelationSection::relationships) openRelationships();
        else inspect(view);
        return true;
    }

    GtkWidget* actionButton(GtkWidget* group, const std::string& title, std::function<void()> action) {
        auto button = gtk_button_new_with_label(title.c_str());
        g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto callback = *static_cast<std::function<void()>*>(data);
            callback();
        }), new std::function<void()>(std::move(action)), +[](gpointer data, GClosure*) {
            delete static_cast<std::function<void()>*>(data);
        }, GConnectFlags{});
        gtk_box_append(GTK_BOX(group), button);
        return button;
    }

    GtkWidget* extensionMenu(GtkWidget* parent) {
        auto button = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(button), "In this database");
        gtk_widget_set_visible(button, false);
        gtk_box_append(GTK_BOX(parent), button);
        return button;
    }

    void openInstalledExtension(const std::string& name) {
        if (busy || uri.empty() || std::ranges::find(installedDestinations, name, &ExtensionInsight::Destination::name) == installedDestinations.end()) return;
        if (name == "vector") openVectorLab();
        else if (auto page = ExtensionInsight::page(name)) showExtensionInsight(window, name, std::move(*page));
    }

    void setInstalledExtensions(const std::vector<std::string>& names) {
        auto destinations = ExtensionInsight::destinations(names);
        if (destinations == installedDestinations) return;
        installedDestinations = std::move(destinations);
        for (auto menu : {homeExtensionMenu, explorerExtensionMenu}) {
            auto button = GTK_MENU_BUTTON(menu);
            const bool visible = !installedDestinations.empty();
            gtk_widget_set_visible(menu, visible);
            if (!visible) {
                gtk_menu_button_set_popover(button, nullptr);
                continue;
            }
            auto popover = gtk_popover_new();
            auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
            pad(list, 6);
            for (const auto& item : installedDestinations) {
                auto entry = actionButton(list, item.title, [this, popover, name = item.name] {
                    gtk_popover_popdown(GTK_POPOVER(popover));
                    openInstalledExtension(name);
                });
                gtk_widget_add_css_class(entry, "flat");
            }
            gtk_popover_set_child(GTK_POPOVER(popover), list);
            gtk_menu_button_set_popover(button, popover);
        }
    }
