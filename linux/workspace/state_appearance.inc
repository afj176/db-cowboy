// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void showOperationTime(bool running) {
        const auto seconds = (g_get_monotonic_time() - operationStarted) / G_TIME_SPAN_SECOND;
        const std::unique_ptr<char, decltype(&g_free)> display(g_strdup_printf("%s · %02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT,
            running ? "Running" : "Last operation", seconds / 60, seconds % 60), g_free);
        gtk_label_set_text(GTK_LABEL(elapsedOperation), display.get());
    }

    void recordSessionEvent() {
        const auto message = gtk_label_get_text(GTK_LABEL(status));
        gtk_widget_set_tooltip_text(status, *message ? message : nullptr);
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
        gtk_widget_add_css_class(toggle, "flat");
        return toggle;
    }

    // the Trail Map design · Tokens and Layout. Structure first; colours follow per palette. High contrast keeps the system
    // colours (only sizes, spacing and type apply).
    void refreshPalette(AdwStyleManager* styles) const {
        std::string css = R"css(
            window, popover, .shell { font-family: Manrope, Cantarell, "Noto Sans", sans-serif; }
            .mono, .mono text, textview.sql-editor, textview.query-field, .document-id, .field-tree, .type-tag, .key-cell,
            .keys-hint { font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace; }
            .caps { font-size: 11px; font-weight: 700; letter-spacing: 1px; }
            .app-title { font-weight: 700; font-size: 15px; letter-spacing: -0.2px; margin-left: 10px; }
            headerbar.shell-header { min-height: 44px; }
            .rail { padding: 14px 0; }
            .rail button { padding: 0; border-radius: 11px; }
            .rail-home { min-width: 38px; min-height: 38px; margin-bottom: 10px; border-radius: 10px; }
            .rail-badge { min-width: 40px; min-height: 40px; font-weight: 700; font-size: 13px; }
            .rail-new { min-width: 37px; min-height: 37px; }
            .rail-appearance { min-width: 40px; min-height: 40px; border-radius: 10px; }
            .rail-appearance > button { padding: 0; min-width: 40px; min-height: 40px; border-radius: 10px; }
            .appearance-glyph { font-size: 20px; }
            .glyph { font-weight: 700; border-radius: 9px; font-size: 12px; }
            .glyph.small { border-radius: 7px; font-size: 10.5px; }
            .sidebar-header { padding: 16px 12px 12px 16px; }
            .sidebar-name { font-weight: 800; font-size: 16px; }
            .sidebar-detail { font-size: 12.5px; }
            .status-dot { min-width: 8px; min-height: 8px; border-radius: 999px; }
            .status-bar .status-dot { min-width: 7px; min-height: 7px; }
            .production-badge { font-size: 10.5px; font-weight: 700; letter-spacing: 0.4px; border-radius: 5px; padding: 2px 7px; }
            .sidebar-body { padding: 12px 8px 8px; }
            .sidebar-body > .caps, .sidebar-objects > .caps { padding: 0 6px 2px; }
            .find-field { min-height: 34px; border-radius: 8px; }
            .object-list, .object-list > row { background: none; }
            .object-list > row { min-height: 30px; padding: 0 10px; border-radius: 7px; margin-bottom: 1px; font-size: 13.5px; font-weight: 500; }
            .object-list > row:selected { font-weight: 700; }
            .group-caption { font-size: 11px; font-weight: 700; letter-spacing: 1px; padding: 12px 10px 6px; }
            .key-group > title { padding: 0; }
            .count { font-size: 11.5px; }
            .sidebar-link { min-height: 30px; padding: 0 10px; border-radius: 7px; font-weight: 500; font-size: 13.5px; }
            .sidebar-tools button { font-size: 12.5px; padding: 2px 8px; min-height: 26px; }
            .tab-strip { min-height: 52px; padding: 0 16px; }
            .doc-tab { min-height: 36px; padding: 0 6px 0 14px; border-radius: 9px 9px 0 0; font-weight: 600; font-size: 13px; }
            .doc-tab.solo { padding-right: 14px; }
            .doc-tab button { min-height: 20px; min-width: 20px; padding: 0; border-radius: 6px; }
            .tab-add { min-height: 36px; min-width: 36px; border-radius: 9px 9px 0 0; padding: 0; }
            .command-search { min-height: 32px; border-radius: 8px; padding: 0 10px; font-weight: 500; font-size: 12.5px; }
            .header-search { min-height: 34px; border-radius: 9px; padding: 0 12px; font-weight: 500; font-size: 13px; }
            .keys-hint { font-size: 11px; font-weight: 500; }
            .header-search .keys-hint { border-radius: 5px; padding: 2px 6px; }
            .object-header { padding: 20px 24px 0; }
            .object-crumb { font-size: 12.5px; }
            .object-title { font-size: 26px; font-weight: 800; letter-spacing: -0.7px; }
            .object-title.mono { font-size: 24px; font-weight: 500; letter-spacing: -0.5px; }
            .object-meta { font-size: 13px; }
            .pill { font-size: 12px; font-weight: 600; border-radius: 999px; padding: 3px 9px; }
            .access-pill { min-height: 34px; padding: 0 12px; border-radius: 999px; font-weight: 600; font-size: 13px; }
            .access-hint { font-weight: 500; }
            .workbench { padding: 0 24px; }
            .view-row { padding: 16px 0 12px; }
            .engine-content { padding: 16px 24px 16px; }
            .engine-content > .view-row { padding-top: 0; }
            .segmented { border-radius: 10px; padding: 3px; }
            .segmented > button { min-height: 30px; padding: 0 12px; border-radius: 8px; font-weight: 600; font-size: 13px; }
            button.tool, .tool-menu > button { min-height: 30px; padding: 0 12px; border-radius: 8px; font-weight: 600; font-size: 13px; }
            .output-empty { padding: 40px 0; font-size: 13.5px; }
            button.suggested-action, button.primary { min-height: 32px; padding: 0 16px; border-radius: 9px; font-weight: 700; font-size: 13.5px; }
            button.big { min-height: 40px; padding: 0 18px; border-radius: 10px; font-size: 14px; font-weight: 600; }
            .result { margin: 0; }
            .column-heading { padding: 4px 14px; min-height: 44px; border-radius: 0; font-weight: 400; }
            .column-heading .column-name { font-weight: 700; font-size: 13px; }
            .column-heading > menubutton > button { padding: 0; min-height: 0; background: none; box-shadow: none; }
            .column-heading > separator { min-width: 9px; background: none;
                background-image: linear-gradient(to right, transparent 4px, alpha(currentColor, 0.12) 4px, alpha(currentColor, 0.12) 5px, transparent 5px); }
            .column-heading .column-type { font-size: 11px; font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace; }
            .result-cell { padding: 0 14px; min-height: 40px; font-size: 13.5px; }
            .result-gutter { padding: 0 6px; min-height: 40px; }
            .result-gutter button { padding: 0 6px; min-height: 24px; font-size: 12px; }
            .grid-frame { border-radius: 0; }
            .card-table { border-radius: 12px; }
            .table-header { padding: 0 16px; min-height: 40px; font-weight: 700; font-size: 13px; }
            .table-row { padding: 0 16px; min-height: 40px; font-size: 13.5px; }
            .table-rows > row { padding: 0; }
            .inspector-column { padding: 20px; }
            .inspector-title { font-size: 20px; font-weight: 800; letter-spacing: -0.4px; margin: 6px 0 4px; }
            .inspector-title.mono { font-size: 17px; font-weight: 500; letter-spacing: 0; }
            .inspector-subtitle { font-size: 12.5px; margin-bottom: 8px; }
            .fact { padding: 10px 0; }
            .fact-caption { font-size: 12px; }
            .fact-value { font-weight: 600; }
            .inspector-actions { margin-top: 12px; }
            .inspector-section { margin-top: 18px; }
            .production-card { margin-top: 14px; padding: 12px; border-radius: 10px; font-size: 12.5px; }
            .status-bar { min-height: 30px; padding: 0 16px; font-size: 12px; }
            .status-bar button { min-height: 22px; padding: 0 8px; font-size: 12px; }
            .note { font-size: 12.5px; }
            .empty-state { padding: 24px; }
            .document-card { padding: 12px 14px; }
            .document-id { font-size: 11.5px; }
            .document-title { font-weight: 700; font-size: 14px; }
            .document-summary { font-size: 12.5px; font-weight: 500; }
            .document-list > row { padding: 0; }
            .field-row { min-height: 32px; padding: 0 14px; font-size: 13px; }
            .field-key { font-weight: 500; }
            .type-tag { font-size: 11px; font-weight: 500; border-radius: 5px; padding: 2px 6px; }
            .field-branch > title { padding: 0; }
            .query-frame, .editor-frame { border-radius: 9px; }
            textview.query-field text, textview.sql-editor text { font-size: 13px; }
            textview.query-field { padding: 8px 12px; }
            .sql-area { border-radius: 0; }
            .sql-toolbar { padding: 10px 0; }
            textview.sql-editor { font-size: 13.5px; }
            .line-numbers { font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace; font-size: 13.5px;
                padding: 12px 14px 0 12px; min-width: 18px; }
            .chart-card { border-radius: 12px; padding: 16px 20px; }
            .home { padding: 48px 56px 40px; }
            .home-eyebrow { font-weight: 600; font-size: 13px; letter-spacing: 0.4px; }
            .home-heading { font-size: 44px; font-weight: 800; letter-spacing: -1.4px; }
            .home-body { font-size: 17px; }
            .card { border-radius: 14px; }
            .home-card { padding: 22px 22px 14px; }
            .home-card-title { font-size: 17px; font-weight: 700; }
            .home-link { font-size: 13px; font-weight: 600; padding: 0 2px; min-height: 0; }
            .recent-row { padding: 12px 14px; border-radius: 10px; }
            .recent-name { font-weight: 700; font-size: 14.5px; }
            .recent-detail { font-size: 13px; }
            .recent-time { font-size: 12px; }
            .engine-tile { padding: 12px 14px; border-radius: 12px; font-weight: 600; font-size: 13.5px; }
            .home-hint { font-size: 12.5px; }
            .home-note { padding: 14px 18px; border-radius: 12px; font-size: 13.5px; }
            .new-connection { border-radius: 18px; }
            .engine-picker { padding: 20px 12px; }
            .engine-choice { padding: 9px 10px; border-radius: 9px; font-weight: 600; font-size: 13.5px; }
            .dialog-title { font-size: 22px; font-weight: 800; letter-spacing: -0.5px; }
            .dialog-subtitle { font-size: 13.5px; }
            .dialog-form { padding: 18px 28px; }
            .field-label { font-size: 12.5px; font-weight: 600; margin-bottom: 6px; }
            .dialog-form entry, .dialog-form dropdown > button { min-height: 38px; border-radius: 9px; font-size: 14px; }
            .disclosure { font-weight: 600; font-size: 13.5px; }
            .check-strip { margin: 0 28px; padding: 14px 16px; border-radius: 12px; }
            .check-step { font-weight: 600; font-size: 12.5px; }
            .dialog-footer { padding: 18px 28px 22px; }
            .connection-area { padding: 12px; }
            .access-popover { padding: 14px; }
            .access-popover .access-heading { font-weight: 700; font-size: 14px; }
        )css";
        if (!adw_style_manager_get_high_contrast(styles)) {
            const auto dark = appearance == WorkspaceAppearance::system ? adw_style_manager_get_dark(styles)
                : appearance == WorkspaceAppearance::dark;
            const auto& colors = trailPalettes.at(dark ? 1 : 0);
            const std::pair<const char*, const char*> tokens[] = {
                {"trail_paper", colors.paper}, {"trail_surface", colors.surface}, {"trail_sunk", colors.sunk},
                {"trail_inspector", colors.inspector}, {"trail_track", colors.track}, {"trail_line", colors.line},
                {"trail_row_line", colors.rowLine}, {"trail_strong", colors.strong}, {"trail_ink", colors.ink},
                {"trail_ink2", colors.ink2}, {"trail_ink3", colors.ink3}, {"trail_rail", colors.rail},
                {"trail_accent", colors.accent}, {"trail_accent_hover", colors.accentHover}, {"trail_accent_text", colors.accentText},
                {"trail_ok", colors.ok}, {"trail_ok_soft", colors.okSoft}, {"trail_ok_line", colors.okLine}, {"trail_ok_text", colors.okText},
                {"trail_selected", colors.selected}, {"trail_grid_header", colors.gridHeader},
                {"trail_production_text", colors.productionText}, {"trail_production_back", colors.productionBack},
                {"trail_hover", colors.hover}, {"trail_field", colors.field},
                {"window_bg_color", "@trail_paper"}, {"window_fg_color", "@trail_ink"},
                {"view_bg_color", "@trail_surface"}, {"view_fg_color", "@trail_ink"},
                {"headerbar_bg_color", "@trail_paper"}, {"headerbar_fg_color", "@trail_ink"},
                {"headerbar_backdrop_color", "@trail_paper"}, {"headerbar_shade_color", "@trail_line"},
                {"card_bg_color", "@trail_surface"}, {"card_fg_color", "@trail_ink"},
                {"dialog_bg_color", "@trail_inspector"}, {"dialog_fg_color", "@trail_ink"},
                {"popover_bg_color", "@trail_surface"}, {"popover_fg_color", "@trail_ink"},
                {"sidebar_bg_color", "@trail_sunk"}, {"sidebar_fg_color", "@trail_ink"},
                {"accent_bg_color", "@trail_accent"}, {"accent_fg_color", "@trail_accent_text"}, {"accent_color", "@trail_accent"},
            };
            for (const auto& [name, color] : tokens)
                css += std::string("@define-color ") + name + " " + color + ";\n";
            css += R"css(
                .shell, .home { background: @trail_paper; color: @trail_ink; }
                headerbar.shell-header { background: @trail_paper; box-shadow: inset 0 -1px @trail_line; }
                .rail { background: @trail_rail; }
                .rail-home { background: none; }
                .rail-badge { color: white; }
                .rail-badge:hover { outline: 2px solid alpha(white, 0.35); outline-offset: 2px; }
                .rail-badge.active { box-shadow: 0 0 0 2px @trail_rail, 0 0 0 4px #F2B48F; }
                .rail-new { background: none; border: 1.5px dashed alpha(white, 0.45); color: white; }
                .rail-new:hover { background: alpha(white, 0.08); }
                .rail-appearance > button { background: alpha(white, 0.08); color: #D8E6DF; }
                .rail-appearance > button:hover { background: alpha(white, 0.16); }
                .glyph { color: white; }
                .engine-postgresql { background-color: #3B5B7A; } .engine-mongodb { background-color: #3E7B4F; }
                .engine-redis { background-color: #B23A2E; } .engine-sqlite { background-color: #2D6E8E; }
                .engine-mysql { background-color: #A06A1F; } .engine-arango { background-color: #5E7D1F; }
                .engine-cql { background-color: #5A4E8C; }
                .caps, .group-caption { color: @trail_ink3; }
                .sidebar-column { background: @trail_sunk; border-right: 1px solid @trail_line; }
                .sidebar-header { border-bottom: 1px solid @trail_line; }
                .sidebar-detail, .count, .object-crumb, .object-meta, .fact-caption, .recent-detail, .recent-time,
                .home-hint, .document-id, .note, .inspector-subtitle, .dialog-subtitle { color: @trail_ink3; }
                .status-dot { background: @trail_ok; }
                .status-dot.off { background: @trail_strong; }
                .production-badge { color: @trail_production_text; background: @trail_production_back; }
                .find-field { background: @trail_field; border: 1px solid @trail_strong; box-shadow: none; }
                .object-list > row:hover, .sidebar-link:hover { background: @trail_hover; }
                .object-list > row:selected { background: @trail_surface; color: @trail_ink; box-shadow: 0 1px 2px rgba(0,0,0,0.06); }
                .sidebar-link { background: none; color: @trail_ink; box-shadow: none; }
                .tab-strip { border-bottom: 1px solid @trail_line; }
                .doc-tab { color: @trail_ink2; }
                .doc-tab:hover { background: @trail_track; color: @trail_ink; }
                .doc-tab.active { background: @trail_surface; color: @trail_ink; box-shadow: inset 0 2px @trail_accent, 1px 0 @trail_line, -1px 0 @trail_line; }
                .doc-tab button { color: @trail_ink3; background: none; }
                .tab-add { background: none; color: @trail_ink2; }
                .tab-add:hover { background: @trail_track; }
                .command-search, .header-search { background: @trail_surface; border: 1px solid @trail_line; color: @trail_ink3; box-shadow: none; }
                .header-search .keys-hint { border: 1px solid @trail_line; }
                .keys-hint { color: @trail_ink3; }
                .pill { background: #E6ECF2; color: #2F4A63; }
                .pill.kind-collection, .pill.kind-view { background: #E3F0EA; color: #17604F; }
                .pill.kind-key { background: #FBE5E1; color: #8A2E22; }
                .pill.kind-graph { background: #ECEFDF; color: #4A6418; }
                .pill.ready { background: #FBEBDD; color: #8A3A12; }
                .access-pill { border: 1px solid @trail_ok_line; background: @trail_ok_soft; color: @trail_ok_text; box-shadow: none; }
                .access-pill .access-hint { color: alpha(@trail_ok_text, 0.8); }
                .access-pill.editing { border-color: @trail_accent; background: @trail_production_back; color: @trail_production_text; }
                .view-row { border-bottom: 1px solid @trail_line; }
                .engine-content > .view-row { border-bottom: none; }
                .segmented { background: @trail_track; }
                .segmented > button { background: none; box-shadow: none; color: @trail_ink2; }
                .segmented > button:hover { color: @trail_ink; }
                .segmented > button.selected { background: @trail_surface; color: @trail_ink; box-shadow: 0 1px 2px rgba(0,0,0,0.08); }
                button.tool, .tool-menu > button { border: 1px solid @trail_strong; background: @trail_surface; color: @trail_ink; box-shadow: none; }
                button.tool:hover, .tool-menu > button:hover { background: @trail_hover; }
                .suggested-action .keys-hint { color: inherit; }
                button.suggested-action label, button.suggested-action image, button.primary label { color: @trail_accent_text; }
                .output-empty { color: @trail_ink3; }
                button.suggested-action, button.primary { background: @trail_accent; color: @trail_accent_text; }
                button.suggested-action:hover, button.primary:hover { background: @trail_accent_hover; }
                button.big:not(.suggested-action) { background: @trail_surface; border: 1px solid @trail_strong; color: @trail_ink; box-shadow: none; }
                .workbench entry, .engine-content entry, .engine-content spinbutton, .dialog-form entry, .connection-area entry {
                    background: @trail_surface; border: 1px solid @trail_strong; box-shadow: none; }
                .engine-content dropdown > button, .workbench dropdown > button, .dialog-form dropdown > button {
                    background: @trail_surface; border: 1px solid @trail_strong; box-shadow: none; }
                .grid-frame { background: @trail_surface; border: 1px solid @trail_line; border-bottom: none; }
                .result { background: @trail_surface; }
                .column-heading, .result-gutter.heading { background: @trail_grid_header; border-bottom: 1px solid @trail_line; box-shadow: none; color: @trail_ink; }
                .column-heading .column-type { color: @trail_ink3; }
                .result-cell, .result-gutter { border-bottom: 1px solid @trail_row_line; }
                .result-cell.selected-row, .result-gutter.selected-row { background: @trail_selected; }
                .result-gutter.selected-row { box-shadow: inset 3px 0 @trail_ok; }
                .result-gutter button { background: none; color: @trail_ink3; box-shadow: none; }
                columnview { background: @trail_surface; }
                columnview > header > button { background: @trail_grid_header; color: @trail_ink; font-weight: 700; border-bottom: 1px solid @trail_line; }
                columnview > listview > row { border-bottom: 1px solid @trail_row_line; }
                columnview > listview > row:selected { background: @trail_selected; color: @trail_ink; box-shadow: inset 3px 0 @trail_ok; }
                .card-table { background: @trail_surface; border: 1px solid @trail_line; }
                .table-header { background: @trail_grid_header; border-bottom: 1px solid @trail_line; }
                .table-rows { background: none; }
                .table-rows > row { border-bottom: 1px solid @trail_row_line; }
                .table-rows > row:selected { background: @trail_selected; color: @trail_ink; box-shadow: inset 3px 0 @trail_ok; }
                .key-cell { color: @trail_ok_text; }
                .inspector-column { background: @trail_inspector; border-left: 1px solid @trail_line; }
                .fact { border-bottom: 1px solid @trail_row_line; }
                .production-card { background: #FDF1EA; border: 1px solid #F1C9B3; color: #7A2E10; }
                .status-bar { background: @trail_sunk; border-top: 1px solid @trail_line; color: @trail_ink2; }
                .document-list { background: none; }
                .document-list > row { border-bottom: 1px solid @trail_row_line; }
                .document-list > row:hover { background: @trail_grid_header; }
                .document-list > row:selected { background: @trail_selected; color: @trail_ink; box-shadow: inset 3px 0 @trail_ok; }
                .document-column { border-right: 1px solid @trail_line; }
                .document-summary { color: @trail_ink2; }
                .field-row { border-bottom: 1px solid @trail_row_line; }
                .field-key { color: @trail_ink; }
                .value-string { color: #17604F; } .value-number { color: #7A4B9C; } .value-object { color: #8A3A12; }
                .value-plain { color: @trail_ink3; }
                .type-tag { color: @trail_ink3; background: @trail_sunk; }
                .query-frame, .editor-frame { background: @trail_surface; border: 1px solid @trail_strong; }
                textview.query-field, textview.query-field text, textview.sql-editor, textview.sql-editor text { background: @trail_surface; }
                .sql-area { background: @trail_surface; border-bottom: 1px solid @trail_line; }
                .sql-toolbar { border-bottom: 1px solid @trail_track; }
                .read-only-note { color: @trail_ok_text; font-size: 12.5px; }
                .line-numbers { color: #A3ACA6; background: @trail_surface; }
                .chart-card { background: @trail_surface; border: 1px solid @trail_line; }
                .home-eyebrow { color: @trail_accent; }
                .home-body, .home-note { color: @trail_ink2; }
                .home-note { background: @trail_track; }
                .card { background: @trail_surface; border: 1px solid @trail_line; }
                .home-link { color: @trail_accent; background: none; box-shadow: none; }
                .recent-row { background: none; color: @trail_ink; box-shadow: none; }
                .recent-row:hover { background: #F3F0E8; }
                .engine-tile { border: 1px solid @trail_line; background: @trail_surface; color: @trail_ink; box-shadow: none; }
                .engine-tile:hover { border-color: @trail_accent; background: #FFFBF8; }
                .new-connection { background: @trail_inspector; }
                .engine-picker { background: #F3F0E8; border-right: 1px solid @trail_line; }
                .engine-choice { background: none; color: @trail_ink; box-shadow: none; }
                .engine-choice:hover { background: @trail_track; }
                .engine-choice.selected { background: @trail_surface; box-shadow: 0 1px 2px rgba(0,0,0,0.08), inset 3px 0 @trail_accent; }
                .field-label { color: @trail_ink2; }
                .disclosure { color: @trail_ink; }
                .check-strip { background: @trail_ok_soft; }
                .check-step { color: @trail_ink2; }
                .check-step.done { color: @trail_ok; }
                .check-step.failed { color: @trail_accent; }
                .access-popover .access-heading { color: @trail_ink; }
            )css";
            if (dark) css += R"css(
                .pill { background: #1E2E3D; color: #A9C4DE; }
                .pill.kind-collection, .pill.kind-view { background: #142E25; color: #8FDCC0; }
                .pill.kind-key { background: #3A1D19; color: #F3B2A6; }
                .pill.kind-graph { background: #26301A; color: #C8DC9A; }
                .segmented > button.selected { background: #24382F; }
                .rail { border-right: 1px solid @trail_line; }
                .rail-new { border-color: alpha(white, 0.35); }
                .production-card { background: #2A1A12; border-color: #5A3220; color: #F3CDB8; }
                .recent-row:hover { background: #1D2E28; }
                .engine-tile:hover { background: #1D2E28; }
                .engine-picker { background: #13211C; }
                .key-cell { color: #A9C7BA; }
                .value-string { color: #8FDCC0; } .value-number { color: #C9A6E8; } .value-object { color: #F0A27A; }
                .access-pill.editing { color: @trail_production_text; }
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
        if (chartArea) gtk_widget_queue_draw(chartArea);
    }

    void applyAppearance(WorkspaceAppearance choice) {
        appearance = choice;
        auto setting = ADW_COLOR_SCHEME_DEFAULT;
        if (choice == WorkspaceAppearance::light) setting = ADW_COLOR_SCHEME_FORCE_LIGHT;
        if (choice == WorkspaceAppearance::dark) setting = ADW_COLOR_SCHEME_FORCE_DARK;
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
        auto found = std::ranges::find(profiles, selectedProfileId, &SavedConnection::id);
        return selectedProfileId.empty() || found == profiles.end() ? nullptr : &*found;
    }

    // A new address for the next Connect forgets the password typed for the previous one.
    void setAddressDraft(std::string value) {
        if (value != addressDraft) passwordDraft.clear();
        addressDraft = std::move(value);
    }

    void updateControls() {
        if (findObjectArt) gtk_widget_set_visible(findObjectArt, !uri.empty());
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
        gtk_widget_set_sensitive(connectionMenu, !busy);
        gtk_widget_set_sensitive(objects, !busy);
        gtk_widget_set_sensitive(refreshSchemaButton, !busy && !uri.empty());
        gtk_widget_set_sensitive(refreshTableButton, canRefreshTableView());
        gtk_widget_set_sensitive(extensionList, !busy);
        gtk_widget_set_sensitive(toolList, !busy);
        gtk_widget_set_sensitive(historyList, !busy);
        gtk_widget_set_sensitive(run, !busy && !uri.empty());
        gtk_widget_set_sensitive(runAll, !busy && !uri.empty());
        gtk_widget_set_sensitive(readOnlySQL, !busy && !uri.empty());
        gtk_widget_set_sensitive(resultPicker, !busy);
        gtk_widget_set_sensitive(closePlan, !busy);
        gtk_widget_set_sensitive(explain, !busy && !uri.empty());
        gtk_widget_set_sensitive(exportButton, !busy && !displayed.columns.empty());
        gtk_widget_set_sensitive(chartButton, !busy && !visibleResultRows.empty());
        gtk_widget_set_sensitive(chartExport, !busy && !visibleResultRows.empty());
        gtk_widget_set_visible(resultTools, !displayed.columns.empty());
        gtk_widget_set_sensitive(resultTools, !busy);
        const bool adjusted = !gridOptions.search.empty() || !gridOptions.filters.empty() || gridOptions.sort.has_value();
        gtk_widget_set_sensitive(resetGridButton, adjusted);
        gtk_widget_set_sensitive(copyGridSelection, !checkedRows.empty() || selectedRow < displayed.rows.size());
        // Only what applies right now, so the view row stays one quiet line.
        gtk_widget_set_visible(resetGridButton, adjusted);
        gtk_widget_set_visible(gridSummary, adjusted);
        gtk_widget_set_visible(copyGridSelection, !checkedRows.empty());
        gtk_widget_set_sensitive(relationshipButton, !busy && selection >= 0 && !uri.empty());
        gtk_widget_set_sensitive(commandsButton, !busy);
        gtk_widget_set_sensitive(headerSearch, !busy);
        auto browsing = resultRelation && selection >= 0 && *resultRelation == relations.at(static_cast<size_t>(selection));
        gtk_widget_set_visible(previousPage, browsing);
        gtk_widget_set_visible(nextPage, browsing);
        gtk_widget_set_visible(pageSummary, browsing);
        gtk_widget_set_sensitive(previousPage, browsing && !busy && pending.empty() && tablePage > 0);
        gtk_widget_set_sensitive(nextPage, browsing && !busy && pending.empty() && displayed.truncated);
        gtk_widget_set_sensitive(formatButton, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(completionButton, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(historyButton, !busy);
        gtk_widget_set_sensitive(notebook, !busy);
        gtk_widget_set_sensitive(tabsBox, !busy);
        gtk_widget_set_sensitive(newTabButton, !busy);
        gtk_widget_set_sensitive(queryTools, !busy && !queryTabs.empty());
        gtk_widget_set_sensitive(copyQueryRow, !busy && selectedRow < displayed.rows.size());
        const auto query = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        gtk_widget_set_sensitive(savedChartsButton, !busy && query >= 0 &&
                                 static_cast<size_t>(query) < queryTabs.size() && !queryTabs[query].charts.empty());
        gtk_widget_set_sensitive(moveTabLeft, !busy && query > 0);
        gtk_widget_set_sensitive(moveTabRight, !busy && query >= 0 && static_cast<size_t>(query + 1) < queryTabs.size());
        gtk_widget_set_sensitive(reopenButton, !busy && !library.closed.empty());
        gtk_widget_set_sensitive(relationSwitch, !busy && selection >= 0);
        for (auto tab : relationTabs)
            gtk_widget_set_sensitive(tab, !busy && selection >= 0);
        gtk_widget_set_sensitive(writeToggle, !busy && !uri.empty());
        auto enabled = writeEnabled() && !busy && resultRelation && resultRelation->editable();
        gtk_widget_set_sensitive(stageInsert, enabled && changeGranted(ChangeKind::insert));
        auto keyed = enabled && resultRelation->keyed;
        const auto hasSnapshot = selectedRow < displayed.snapshots.size();
        gtk_widget_set_sensitive(stageUpdate, keyed && hasSnapshot && changeGranted(ChangeKind::update));
        gtk_widget_set_sensitive(stageDelete, keyed && changeGranted(ChangeKind::remove) && (hasSnapshot || !checkedRows.empty()));
        // Row edits off: no wall of disabled buttons, the Read-only pill says how to turn them on.
        for (auto action : {stageInsert, stageUpdate, stageDelete})
            gtk_widget_set_visible(action, writeEnabled() && resultRelation && resultRelation->editable());
        const auto deleteTitle = checkedRows.empty() ? std::string("Stage delete") :
            "Stage delete (" + std::to_string(checkedRows.size()) + ")";
        gtk_button_set_label(GTK_BUTTON(stageDelete), deleteTitle.c_str());
        gtk_widget_set_sensitive(reviewButton, !busy && !pending.empty());
        gtk_button_set_label(GTK_BUTTON(reviewButton), writeEnabled() && !stagedTargetUnavailable() ? "Review & apply" : "Review changes");
        gtk_widget_set_sensitive(discardChangesButton, !busy && !pending.empty());
        auto note = pending.empty() && resultRelation ? (displayed.partialProjection ?
            "Showing columns readable by this role. Staging row changes requires table-wide SELECT." :
            resultRelation->rowEditNote(writeEnabled(), displayed.rowEditAccess)) : "";
        if (note.empty()) note = RowChange::batchSummary(pending);
        gtk_widget_set_visible(stagedChangesBar, !pending.empty() || resultRelation.has_value());
        gtk_label_set_text(GTK_LABEL(stagedChangesLabel), note.c_str());
        gtk_widget_set_visible(reviewButton, !pending.empty());
        gtk_widget_set_visible(discardChangesButton, !pending.empty());
        showAccess();
        updateHome();
        refreshShell();
    }

    // The Read-only pill (the Trail Map design · Principles 3): one control for the session's write state.
    void showAccess() {
        const auto engine = visibleEngine();
        const bool sqlWrites = !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL));
        const bool editing = !engine && (writeEnabled() || sqlWrites);
        std::string hint;
        if (engine) hint = "";
        else if (editing) hint = writeEnabled() && sqlWrites ? "· Row edits and SQL writes" : writeEnabled() ? "· Row edits" : "· SQL writes";
        else hint = "· Turn on editing";
        gtk_label_set_text(GTK_LABEL(accessTitle), editing ? "Editing on" : "Read-only");
        gtk_label_set_text(GTK_LABEL(accessHint), hint.c_str());
        gtk_widget_set_visible(accessHint, !hint.empty());
        if (editing) gtk_widget_add_css_class(accessPill, "editing");
        else gtk_widget_remove_css_class(accessPill, "editing");
        gtk_stack_set_visible_child_name(GTK_STACK(accessStack), engine ? "engine" : "postgresql");
        std::string access = editing ? "Editing on" : "Read-only";
        if (!engine && editing) access += sqlWrites ? " · Writes reviewed" : "";
        gtk_label_set_text(GTK_LABEL(statusAccessLabel), access.c_str());
    }

    void switchHome(bool show) {
        if (!leaveEnginePage()) return;
        gtk_stack_set_visible_child_name(GTK_STACK(mainPages), show ? "home" : "workbench");
        if (show) updateHome();
        refreshShell();
    }

    void toggleObjectExplorer() {
        explorerHidden = !explorerHidden;
        refreshShell();
        if (!explorerHidden && !busy && !visibleEngine()) gtk_widget_grab_focus(explorerSearch);
    }

    void toggleInspector() {
        inspectorHidden = !inspectorHidden;
        refreshShell();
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

    // A sidebar entry: a flat button with a title and an optional muted count on the right.
    GtkWidget* sidebarLink(GtkWidget* group, const std::string& title, const std::string& count, std::function<void()> action) {
        auto button = actionButton(group, "", std::move(action));
        auto content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto name = label(title);
        gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(name), 24);
        gtk_widget_set_hexpand(name, true);
        gtk_box_append(GTK_BOX(content), name);
        if (!count.empty()) {
            auto detail = label(count);
            gtk_widget_add_css_class(detail, "count");
            gtk_box_append(GTK_BOX(content), detail);
        }
        gtk_button_set_child(GTK_BUTTON(button), content);
        gtk_widget_add_css_class(button, "sidebar-link");
        gtk_widget_set_tooltip_text(button, title.c_str());
        return button;
    }

    void openInstalledExtension(const std::string& name) {
        if (busy || uri.empty() || std::ranges::find(installedDestinations, name, &ExtensionInsight::Destination::name) == installedDestinations.end()) return;
        if (name == "vector") openVectorLab();
        else if (auto page = ExtensionInsight::page(name)) showExtensionInsight(window, name, std::move(*page));
    }

    // The sidebar's Extensions group: each installed extension with a page, then the inventory.
    void setInstalledExtensions(const std::vector<std::string>& names) {
        auto destinations = ExtensionInsight::destinations(names);
        if (destinations == installedDestinations && gtk_widget_get_first_child(extensionList)) return;
        installedDestinations = std::move(destinations);
        while (auto child = gtk_widget_get_first_child(extensionList)) gtk_box_remove(GTK_BOX(extensionList), child);
        for (const auto& item : installedDestinations) {
            auto entry = sidebarLink(extensionList, item.title, "", [this, name = item.name] { openInstalledExtension(name); });
            g_object_set_data_full(G_OBJECT(entry), "extension-name", g_strdup(item.name.c_str()), g_free);
        }
        sidebarLink(extensionList, "All extensions…", "", [this] { openExtensions(); });
    }
