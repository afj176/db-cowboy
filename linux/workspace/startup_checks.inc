// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    bool verifyStartupConnectionLibrary() {
        SavedConnection east{"3c5c1544-d3af-4fe2-96b7-55f3b16448f1", "East Yard",
            "postgresql://crew:fixture-only@staging.example/outfitters"};
        east.tag = "cold storage";
        SavedConnection west{"84d3ba08-383a-421d-b053-5a20dc4e2e65", "West Yard",
            "postgresql://crew@testing.example/cowboy"};
        bool saved = false;
        auto modal = queryWindow("Connections fixture", 745, 420);
        ConnectionLibrary::Actions actions;
        actions.save = [&](SavedConnection edited) {
            saved = edited.id == east.id && edited.name == "Renamed Yard" && edited.address == east.address;
            return std::vector{std::move(edited), west};
        };
        auto view = new ConnectionLibrary::View(GTK_WINDOW(modal), {east, west}, east.id, east,
            {{west.id, "Could not reach PostgreSQL."}}, false, std::move(actions));
        g_object_set_data_full(G_OBJECT(modal), "connection-library", view, +[](gpointer data) {
            delete static_cast<ConnectionLibrary::View*>(data);
        });
        view->show();
        auto pane = GTK_PANED(gtk_widget_get_last_child(gtk_window_get_child(GTK_WINDOW(modal))));
        auto search = gtk_widget_get_first_child(gtk_paned_get_start_child(pane));
        auto detail = gtk_paned_get_end_child(pane);
        auto endpoint = gtk_widget_get_first_child(detail);
        auto failureNotice = gtk_widget_get_next_sibling(gtk_widget_get_next_sibling(endpoint));
        gtk_editable_set_text(GTK_EDITABLE(search), "West Yard");
        const bool failed = gtk_widget_get_visible(failureNotice) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(failureNotice)), "Could not reach PostgreSQL.") == 0;
        gtk_editable_set_text(GTK_EDITABLE(search), "cold OUTFITTERS");
        auto name = gtk_widget_get_next_sibling(failureNotice);
        const bool matched = g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(name)), "East Yard") == 0 &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(endpoint)), "crew @ staging.example / outfitters") == 0 &&
            !gtk_widget_get_visible(failureNotice);
        gtk_editable_set_text(GTK_EDITABLE(name), "Renamed Yard");
        auto buttons = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(detail));
        auto open = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(buttons));
        const bool canOpen = gtk_widget_get_sensitive(open) &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(open)), "Open workspace") == 0 &&
            !gtk_widget_get_sensitive(gtk_widget_get_last_child(buttons));
        g_signal_emit_by_name(gtk_widget_get_first_child(buttons), "clicked");
        gtk_window_destroy(GTK_WINDOW(modal));
        return failed && matched && canOpen && saved;
    }

    bool verifyStartupConnectionEditor() {
        const std::string previousAddress = gtk_editable_get_text(GTK_EDITABLE(entry));
        gtk_editable_set_text(GTK_EDITABLE(passwordEntry), "quick-connection-fixture");
        gtk_editable_set_text(GTK_EDITABLE(entry), "postgresql://fixture@other.example.invalid/postgres");
        const bool quickRouteEdit = !*gtk_editable_get_text(GTK_EDITABLE(passwordEntry));
        gtk_editable_set_text(GTK_EDITABLE(entry), previousAddress.c_str());
        auto modal = queryWindow("Connection editor fixture", 560, 505);
        auto view = new ConnectionEditor::View(GTK_WINDOW(modal), G_APPLICATION(app), {}, {});
        g_object_set_data_full(G_OBJECT(modal), "connection-editor", view, +[](gpointer data) {
            delete static_cast<ConnectionEditor::View*>(data);
        });
        view->show();
        auto body = gtk_window_get_child(GTK_WINDOW(modal));
        auto scroll = gtk_widget_get_first_child(body);
        auto fields = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
        if (GTK_IS_VIEWPORT(fields)) fields = gtk_viewport_get_child(GTK_VIEWPORT(fields));
        auto port = gtk_grid_get_child_at(GTK_GRID(fields), 1, 2);
        gtk_editable_set_text(GTK_EDITABLE(port), "66000");
        auto buttons = gtk_widget_get_last_child(body);
        g_signal_emit_by_name(gtk_widget_get_first_child(buttons), "clicked");
        const auto notice = gtk_widget_get_first_child(gtk_widget_get_prev_sibling(buttons));
        const auto invalidPgPort = g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Enter a PostgreSQL port");
        gtk_editable_set_text(GTK_EDITABLE(port), "5432");
        auto expander = gtk_grid_get_child_at(GTK_GRID(fields), 0, 11);
        auto ssh = gtk_expander_get_child(GTK_EXPANDER(expander));
        gtk_check_button_set_active(GTK_CHECK_BUTTON(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 0)), TRUE);
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 1)), "127.0.0.1");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 2)), "67890");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 3)), "cowboy");
        g_signal_emit_by_name(gtk_widget_get_first_child(buttons), "clicked");
        const auto invalidSshPort = g_str_has_prefix(gtk_label_get_text(GTK_LABEL(notice)), "Enter an SSH host");
        auto transfer = gtk_grid_get_child_at(GTK_GRID(fields), 0, 13);
        auto row = gtk_expander_get_child(GTK_EXPANDER(transfer));
        auto source = gtk_widget_get_first_child(row);
        gtk_editable_set_text(GTK_EDITABLE(source),
            "Host=db.example;User ID=crew;SSL Mode=VerifyFull;Password=fixture;Root Certificate=/tmp/root.pem");
        g_signal_emit_by_name(gtk_widget_get_next_sibling(source), "clicked");
        auto certPanel = gtk_expander_get_child(GTK_EXPANDER(gtk_grid_get_child_at(GTK_GRID(fields), 0, 12)));
        auto cert = gtk_widget_get_first_child(gtk_grid_get_child_at(GTK_GRID(certPanel), 1, 0));
        auto postgresPassword = GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 5));
        auto sshPassword = GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 5));
        const auto passwordIs = [](GtkEditable* input, const char* expected) {
            return g_strcmp0(gtk_editable_get_text(input), expected) == 0;
        };
        const auto imported = g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(source)), "") == 0 &&
            g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(cert)), "/tmp/root.pem") == 0 &&
            passwordIs(postgresPassword, "fixture");
        gtk_editable_set_text(sshPassword, "ssh-fixture");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 0)), "Renamed fixture");
        const bool nonRouteEdit = passwordIs(postgresPassword, "fixture") && passwordIs(sshPassword, "ssh-fixture");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 1)), "other.example.invalid");
        const bool hostEdit = passwordIs(postgresPassword, "") && passwordIs(sshPassword, "ssh-fixture");
        gtk_editable_set_text(GTK_EDITABLE(source), "postgresql://crew:new-fixture@imported.example.invalid/postgres?sslmode=require");
        g_signal_emit_by_name(gtk_widget_get_next_sibling(source), "clicked");
        const bool newImport = passwordIs(postgresPassword, "new-fixture") && passwordIs(sshPassword, "ssh-fixture");
        gtk_editable_set_text(GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(ssh), 1, 1)), "other-bastion.example.invalid");
        const bool sshEdit = passwordIs(postgresPassword, "") && passwordIs(sshPassword, "");
        gtk_editable_set_text(postgresPassword, "another-fixture");
        gtk_editable_set_text(sshPassword, "same-bastion-fixture");
        gtk_editable_set_text(GTK_EDITABLE(cert), "/tmp/another-root.pem");
        const bool certificateEdit = passwordIs(postgresPassword, "") && passwordIs(sshPassword, "same-bastion-fixture");
        gtk_window_destroy(GTK_WINDOW(modal));
        return quickRouteEdit && invalidPgPort && invalidSshPort && imported && nonRouteEdit && hostEdit && newImport && sshEdit && certificateEdit;
    }

    bool verifyStartupActivity() {
        constexpr auto archivedId = "692361aa-317e-4f00-81b7-125dec63ce15";
        store.saveWorkspace(archivedId, {{{"Archived draft", "SELECT 12"}}, 0, 2,
            {{"SELECT 'archived query'", false, 2800000, 1, 42}}});
        auto modal = showActivity(true);
        if (!modal) return false;
        auto panel = static_cast<ActivityPanel*>(g_object_get_data(G_OBJECT(modal), "activity-panel"));
        const bool guarded = !gtk_widget_get_sensitive(panel->clear);
        const auto previousWritable = workspaceWritable;
        auto originalHistory = history;
        workspaceWritable = true;
        renderActivityHistory(*panel);
        const auto first = gtk_widget_get_first_child(panel->entries);
        const bool populated = GTK_IS_BOX(first) && gtk_widget_get_sensitive(panel->clear);
        const auto metadata = populated ? gtk_widget_get_last_child(gtk_widget_get_first_child(first)) : nullptr;
        const bool showsTiming = GTK_IS_LABEL(metadata) && g_str_has_suffix(gtk_label_get_text(GTK_LABEL(metadata)), " · 38 ms");
        gtk_editable_set_text(GTK_EDITABLE(panel->search), "missing-query");
        const auto empty = gtk_widget_get_first_child(panel->entries);
        const bool filtered = GTK_IS_LABEL(empty) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(empty)), "No queries match this search.") == 0;
        gtk_editable_set_text(GTK_EDITABLE(panel->search), "");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->scope), 1);
        auto archivedRow = gtk_widget_get_first_child(panel->entries);
        const bool spansWorkspaces = GTK_IS_BOX(archivedRow) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(panel->historySummary)), "All connections · 2 of 2 entries") == 0 &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(gtk_widget_get_last_child(gtk_widget_get_first_child(archivedRow)))),
                "Removed connection · 1 rows");
        g_signal_emit_by_name(panel->clear, "clicked");
        const bool confirmsScope = gtk_revealer_get_reveal_child(GTK_REVEALER(panel->confirm)) &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(panel->confirmText)), "Clear query history from all connections");
        const auto clearButton = gtk_widget_get_last_child(gtk_revealer_get_child(GTK_REVEALER(panel->confirm)));
        g_signal_emit_by_name(clearButton, "clicked");
        auto retained = store.workspace(archivedId);
        const bool cleared = history.empty() && retained && retained->history.empty() &&
            retained->drafts.front().sql == "SELECT 12" && !gtk_widget_get_sensitive(panel->clear);
        auto fixture = Result{};
        fixture.columns = {"state", "wait_event_type"};
        fixture.rows = {{"idle in transaction", ""}, {"active", "Lock"}, {"", ""}};
        renderActivitySessions(*panel, fixture);
        const bool counted = g_str_has_prefix(gtk_label_get_text(GTK_LABEL(panel->sessionSummary)),
            "3 sessions · 1 active · 1 idle · 1 waiting on locks");
        gtk_window_destroy(GTK_WINDOW(modal));
        store.saveWorkspace(activeProfile, workspaceSnapshot(originalHistory));
        history = std::move(originalHistory);
        updateHome();
        workspaceWritable = previousWritable;
        const auto passed = guarded && populated && showsTiming && filtered && spansWorkspaces && confirmsScope && cleared && counted;
        if (!passed) g_printerr("Activity history regression (guard=%d, current=%d, timing=%d, search=%d, all=%d, confirm=%d, clear=%d, sessions=%d).\n",
            guarded, populated, showsTiming, filtered, spansWorkspaces, confirmsScope, cleared, counted);
        return passed;
    }

    bool verifyStartupRowEditor() {
        auto dialog = GTK_WINDOW(showRowEditor({{"public", "fixture"}, ChangeKind::update, "{}", "{}"},
            {{"payload", "jsonb", true, false}}, {{"payload", "null"}}));
        auto layout = gtk_window_get_child(dialog);
        auto footer = gtk_widget_get_last_child(layout);
        auto stage = gtk_widget_get_last_child(footer);
        auto error = gtk_widget_get_prev_sibling(footer);
        g_signal_emit_by_name(stage, "clicked");
        const bool noOp = pending.empty() &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(error)), "There are no changed");
        auto scroll = gtk_widget_get_prev_sibling(error);
        auto form = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
        if (GTK_IS_VIEWPORT(form)) form = gtk_viewport_get_child(GTK_VIEWPORT(form));
        auto row = gtk_widget_get_last_child(form);
        auto mode = GTK_DROP_DOWN(gtk_widget_get_first_child(row));
        gtk_drop_down_set_selected(mode, 1);
        g_signal_emit_by_name(stage, "clicked");
        const bool staged = pending.size() == 1 && pending.front().textValues && pending.front().textValues->size() == 1 &&
            pending.front().textValues->front().name == "payload" && !pending.front().textValues->front().text;
        pending.clear();
        updateControls();
        return noOp && staged;
    }

    bool verifyStartupStagedInsert() {
        const auto fixture = std::ranges::find_if(relations, [](const Relation& relation) {
            return relation.schema == "public" && relation.name == "row_editor_fixture";
        });
        if (fixture == relations.end() || !pending.empty()) return false;
        const auto table = *fixture;
        const std::unique_ptr<char, decltype(&g_free)> nonce(g_uuid_string_random(), g_free);
        const std::string label = "startup-" + std::string(nonce.get());
        auto tableName = "startup_batch_" + std::string(nonce.get());
        std::erase(tableName, '-');
        const std::string temporaryTable = "public." + tableName;
        const std::string createTable = "CREATE TABLE " + temporaryTable + " (label text PRIMARY KEY)";
        const bool wasWriteEnabled = writeEnabled();
        const bool wasReadOnly = gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL));
        const auto row = [&] {
            return Database(uri, password).query(
                "SELECT label, display_label, payload FROM public.row_editor_fixture WHERE label = $1", 2, {label});
        };
        const auto waitForRead = [&] {
            const auto deadline = g_get_monotonic_time() + 4 * G_TIME_SPAN_SECOND;
            while (busy && g_get_monotonic_time() < deadline) {
                if (!g_main_context_iteration(nullptr, false)) g_usleep(1000);
            }
            return !busy;
        };
        const auto primaryButton = [](GtkWindow* dialog) {
            return gtk_widget_get_last_child(gtk_widget_get_last_child(gtk_window_get_child(dialog)));
        };
        const auto findDialog = [&](const std::string& title) -> GtkWindow* {
            std::unique_ptr<GList, decltype(&g_list_free)> windows(gtk_window_list_toplevels(), g_list_free);
            for (auto entry = windows.get(); entry; entry = entry->next) {
                auto dialog = GTK_WINDOW(entry->data);
                if (gtk_window_get_transient_for(dialog) == GTK_WINDOW(window) && gtk_widget_get_visible(GTK_WIDGET(dialog)) &&
                    g_strcmp0(gtk_window_get_title(dialog), title.c_str()) == 0) return dialog;
            }
            return nullptr;
        };
        const auto scrollContent = [](GtkWidget* scroller) {
            auto child = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroller));
            return GTK_IS_VIEWPORT(child) ? gtk_viewport_get_child(GTK_VIEWPORT(child)) : child;
        };
        const auto stage = [&](const std::string& qualified) {
            g_signal_emit_by_name(stageInsert, "clicked");
            if (!waitForRead()) return false;
            auto editor = findDialog("Insert · " + qualified);
            if (!editor) return false;
            auto footer = gtk_widget_get_last_child(gtk_window_get_child(editor));
            auto fields = scrollContent(gtk_widget_get_prev_sibling(gtk_widget_get_prev_sibling(footer)));
            GtkWidget* labelRow = nullptr;
            for (auto child = gtk_widget_get_first_child(fields); child; child = gtk_widget_get_next_sibling(child)) {
                if (GTK_IS_LABEL(child) && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(child)), "label · ")) {
                    labelRow = gtk_widget_get_next_sibling(child);
                    break;
                }
            }
            if (!labelRow) return false;
            auto mode = GTK_DROP_DOWN(gtk_widget_get_first_child(labelRow));
            auto input = scrollContent(gtk_widget_get_last_child(labelRow));
            gtk_drop_down_set_selected(mode, 1);
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), label.c_str(), -1);
            g_signal_emit_by_name(primaryButton(editor), "clicked");
            return !pending.empty() && pending.back().textValues == std::vector<RowFieldValue>{{"label", label}};
        };
        const auto lookupTemporary = [&] {
            return std::ranges::find_if(relations, [&](const Relation& relation) {
                return relation.schema == "public" && relation.name == tableName;
            });
        };
        bool temporaryCreated = false;
        bool submitted = false;
        bool passed = false;
        try {
            const auto exercise = [&] {
                const auto endpoint = Database::connectionFields(uri);
                if (endpoint.host != "127.0.0.1" || endpoint.database != "postgres" || endpoint.port.empty() ||
                    endpoint.sslMode != "disable" || (endpoint.user != "postgres" && endpoint.user != "cowboy")) return false;
                const auto marker = Database(uri, password).query("SELECT marker FROM public.dbcowboy_ci_fixture", 2);
                if (marker.rows != std::vector<std::vector<std::string>>{{"71d11840-fd52-460a-871b-e4134b17c232"}})
                    return false;

                gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), true);
                gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
                openRelationshipTable(table);
                if (!waitForRead() || resultRelation != table || gtk_widget_get_sensitive(stageInsert)) return false;
                gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
                if (!gtk_widget_get_sensitive(stageInsert) || !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) return false;

                if (!stage("public.row_editor_fixture") || pending.size() != 1 || !row().rows.empty()) return false;

                gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
                auto locked = review();
                if (!locked) return false;
                const bool writeDisabled = !gtk_widget_get_sensitive(primaryButton(locked));
                gtk_window_destroy(locked);
                if (!writeDisabled || pending.size() != 1 || !row().rows.empty()) return false;

                gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
                Database::writeBatch(uri, password, {createTable});
                temporaryCreated = true;
                refreshSchema();
                if (!waitForRead() || lookupTemporary() == relations.end()) return false;
                const Relation second = *lookupTemporary();
                openRelationshipTable(second);
                if (!waitForRead() || resultRelation != second || pending.size() != 1 || pending.front().relation != table ||
                    !stage(temporaryTable) || pending.size() != 2 || pending.back().relation != second) return false;
                if (gtk_widget_get_sensitive(refreshTableButton) || canRefreshTableView()) return false;
                g_signal_emit_by_name(relationTabs[static_cast<size_t>(RelationSection::indexes)], "clicked");
                if (!waitForRead() || selectedTableSection() != RelationSection::indexes || inspectedRelation != second ||
                    !gtk_widget_get_sensitive(refreshTableButton)) return false;
                const auto index = tableName + "_idx";
                Database::writeBatch(uri, password, {"CREATE INDEX " + index + " ON " + temporaryTable + " (label)"});
                g_signal_emit_by_name(refreshTableButton, "clicked");
                if (!waitForRead() || !std::ranges::any_of(displayed.rows, [&](const auto& row) {
                        return !row.empty() && (row.front() == index || row.front() == "public." + index);
                    }) || pending.size() != 2 || pending.front().relation != table || pending.back().relation != second ||
                    stagedTargetUnavailable() || !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL))) return false;
                g_print("PostgreSQL index refresh preserved its staged batch.\n");
                openRelationshipTable(table);
                if (!waitForRead() || resultRelation != table || pending.size() != 2 || stagedTargetUnavailable()) return false;

                Database::writeBatch(uri, password, {"DROP TABLE " + temporaryTable, createTable});
                refreshSchema();
                if (!waitForRead() || lookupTemporary() == relations.end() || lookupTemporary()->objectId == second.objectId ||
                    resultRelation != table || pending.size() != 2 || !stagedTargetUnavailable()) return false;
                auto staleReview = review();
                if (!staleReview) return false;
                if (gtk_widget_get_sensitive(primaryButton(staleReview))) {
                    gtk_window_destroy(staleReview);
                    return false;
                }
                auto footer = gtk_widget_get_last_child(gtk_window_get_child(staleReview));
                auto changes = scrollContent(gtk_widget_get_prev_sibling(gtk_widget_get_prev_sibling(footer)));
                auto staleRow = gtk_widget_get_next_sibling(gtk_widget_get_first_child(changes));
                g_signal_emit_by_name(gtk_widget_get_last_child(staleRow), "clicked");
                auto confirmation = findDialog("Review changes");
                if (!confirmation) return false;
                auto apply = primaryButton(confirmation);
                if (pending.size() != 1 || pending.front().relation != table || !gtk_widget_get_sensitive(apply) ||
                    g_strcmp0(gtk_button_get_label(GTK_BUTTON(apply)), "Apply 1 change") != 0) {
                    gtk_window_destroy(confirmation);
                    return false;
                }
                submitted = true;
                g_signal_emit_by_name(apply, "clicked");
                if (!waitForRead() || !pending.empty() || !gtk_check_button_get_active(GTK_CHECK_BUTTON(readOnlySQL)) ||
                    !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(status)), "Committed 1 staged changes.")) return false;
                const auto persisted = row();
                const std::unique_ptr<char, decltype(&g_free)> upper(g_ascii_strup(label.c_str(), -1), g_free);
                const auto labelColumn = std::ranges::find(displayed.columns, "label");
                return persisted.rows.size() == 1 && persisted.rows.front()[1] == upper.get() && persisted.isNull(0, 2) &&
                    labelColumn != displayed.columns.end() && std::ranges::any_of(displayed.rows, [&](const auto& values) {
                        return values[labelColumn - displayed.columns.begin()] == label;
                    });
            };
            passed = exercise();
        } catch (const std::exception& error) { g_printerr("Staged insert fixture: %s\n", error.what()); }
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), wasWriteEnabled);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), wasReadOnly);
        if (temporaryCreated) {
            try { Database::writeBatch(uri, password, {"DROP TABLE IF EXISTS " + temporaryTable}); }
            catch (const std::exception& error) {
                g_printerr("Staged table fixture cleanup: %s\n", error.what());
                passed = false;
            }
        }
        if (submitted) {
            try {
                Database::writeBatch(uri, password, {"DELETE FROM public.row_editor_fixture WHERE label = '" + label + "'"});
                passed = row().rows.empty() && passed;
            } catch (const std::exception& error) {
                g_printerr("Staged insert fixture cleanup: %s\n", error.what());
                passed = false;
            }
        }
        return passed;
    }

    bool verifyStartupMultiDelete() {
        const Relation fixture{"public", "fixture"};
        Result rows;
        rows.columns = {"id", "label"};
        rows.rows = {{"1", "One"}, {"2", "Two"}, {"3", "Three"}};
        rows.primaryKey = {"id"};
        rows.snapshots = {R"({"id":1,"label":"One"})", R"({"id":2,"label":"Two"})", R"({"id":3,"label":"Three"})"};
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        show(std::move(rows), fixture);
        selectedRow = 2;
        auto select = [&](int row) {
            auto scroll = gtk_widget_get_first_child(output);
            auto grid = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
            if (GTK_IS_VIEWPORT(grid)) grid = gtk_viewport_get_child(GTK_VIEWPORT(grid));
            auto check = gtk_grid_get_child_at(GTK_GRID(grid), 0, row);
            if (!GTK_IS_CHECK_BUTTON(check)) return false;
            gtk_check_button_set_active(GTK_CHECK_BUTTON(check), true);
            return true;
        };
        gridOptions.sort = ResultGridOptions::Sort{0, true};
        renderResult();
        if (!select(1) || !select(3) || gtk_widget_get_sensitive(stageDelete) || !gtk_widget_get_sensitive(copyGridSelection)) return false;
        g_signal_emit_by_name(copyGridSelection, "clicked");
        auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(window));
        GValue contents = G_VALUE_INIT;
        g_value_init(&contents, G_TYPE_STRING);
        const bool copied = provider && gdk_content_provider_get_value(provider, &contents, nullptr) &&
            g_strcmp0(g_value_get_string(&contents), "id\tlabel\r\n3\tThree\r\n1\tOne") == 0;
        g_value_unset(&contents);
        if (!copied || !pending.empty()) return false;
        gridOptions.sort.reset();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
        if (!checkedRows.empty()) return false;
        if (!select(1) || !select(2)) return false;
        auto changes = deletionsToStage();
        const bool picked = changes.size() == 2 && changes[0].targetKey.front().text == "1" && changes[1].targetKey.front().text == "2";
        if (!picked) return false;
        auto priorUpdate = changes.front();
        priorUpdate.kind = ChangeKind::update;
        priorUpdate.original = "previous snapshot";
        priorUpdate.rowSnapshot = std::vector<RowFieldValue>{{"label", std::nullopt}};
        priorUpdate.textValues = std::vector<RowFieldValue>{{"label", std::string("NULL")}};
        const bool beforeAndAfter = priorUpdate.reviewValues() == "label = SQL NULL → \"NULL\"";
        pending.push_back(priorUpdate);
        gridOptions.search = "Two";
        renderResult();
        changes = deletionsToStage();
        const bool visibleOnly = checkedRows == std::set<size_t>{1} && changes.size() == 1 &&
            changes.front().targetKey.front().text == "2";
        gridOptions.search.clear();
        renderResult();
        if (!select(1) || !select(2)) return false;
        changes = deletionsToStage();
        const bool deduplicated = changes.size() == 1 && changes.front().targetKey.front().text == "2";
        if (!deduplicated) return false;
        auto draft = GTK_WINDOW(showDeletionDraft(std::move(changes)));
        auto footer = gtk_widget_get_last_child(gtk_window_get_child(draft));
        g_signal_emit_by_name(gtk_widget_get_last_child(footer), "clicked");
        const bool staged = pending.size() == 2 && pending.back().targetKey.front().text == "2" && checkedRows.empty() &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(reviewButton)), "Review & apply") == 0;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        const bool batchTools = gtk_widget_get_visible(stagedChangesBar) && gtk_widget_get_sensitive(discardChangesButton) &&
            gtk_widget_get_sensitive(reviewButton) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(reviewButton)), "Review changes") == 0 &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "2 staged changes · 1 update · 1 delete") == 0;
        auto lockedReview = review();
        if (!lockedReview) return false;
        const auto reviewFooter = gtk_widget_get_last_child(gtk_window_get_child(lockedReview));
        const bool batchLocked = !gtk_widget_get_sensitive(gtk_widget_get_last_child(reviewFooter)) && pending.size() == 2;
        gtk_window_destroy(lockedReview);
        auto confirmation = confirmDiscardBatch();
        if (!confirmation) return false;
        auto actions = gtk_widget_get_last_child(gtk_window_get_child(GTK_WINDOW(confirmation)));
        g_signal_emit_by_name(gtk_widget_get_first_child(actions), "clicked");
        const bool cancelled = pending.size() == 2;
        confirmation = confirmDiscardBatch();
        if (!confirmation) return false;
        actions = gtk_widget_get_last_child(gtk_window_get_child(GTK_WINDOW(confirmation)));
        g_signal_emit_by_name(gtk_widget_get_last_child(actions), "clicked");
        const bool discarded = pending.empty() && gtk_widget_get_visible(stagedChangesBar) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "Enable row edits to stage changes.") == 0;
        auto original = fixture;
        original.objectId = "10001";
        pending.push_back({original, ChangeKind::insert, {}, "{}"});
        Result replacement;
        replacement.rows = {{fixture.schema, fixture.name, fixture.kind, "true", "10002"}};
        fillRelations(replacement);
        show({});
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
        updateControls();
        const bool retained = stagedTargetUnavailable() && gtk_widget_get_visible(stagedChangesBar) &&
            gtk_widget_get_sensitive(reviewButton) && gtk_widget_get_sensitive(discardChangesButton) &&
            g_strcmp0(gtk_button_get_label(GTK_BUTTON(reviewButton)), "Review changes") == 0;
        pending.clear();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        fillRelations({});
        return visibleOnly && staged && beforeAndAfter && batchTools && batchLocked && cancelled && discarded && retained;
    }

    bool verifyStartupWriteGrants() {
        Result data;
        data.columns = {"id"};
        data.rows = {{"1"}};
        data.snapshots = {R"({"id":1})"};
        data.primaryKey = {"id"};
        data.rowEditAccess = RowEditAccess{true, false, true};
        show(data, Relation{"public", "writable"});
        selectedRow = 0;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), true);
        const bool mixed = gtk_widget_get_sensitive(stageInsert) && !gtk_widget_get_sensitive(stageUpdate) &&
            gtk_widget_get_sensitive(stageDelete);
        data.rowEditAccess = RowEditAccess{false, false, false};
        show(data, Relation{"public", "locked"});
        const bool denied = !gtk_widget_get_sensitive(stageInsert) && !gtk_widget_get_sensitive(stageUpdate) &&
            !gtk_widget_get_sensitive(stageDelete) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "This connection has no staged write access to this table.") == 0;
        data.rowEditAccess = RowEditAccess{true, true, true};
        show(data, Relation{"public", "keyless", "r", false});
        const bool keyless = gtk_widget_get_sensitive(stageInsert) && !gtk_widget_get_sensitive(stageUpdate) &&
            !gtk_widget_get_sensitive(stageDelete) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "Updates and deletes require a primary key.") == 0;
        show(data, Relation{"public", "view", "v", false});
        const bool view = !gtk_widget_get_sensitive(stageInsert) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(stagedChangesLabel)), "This relation is read-only in the table browser.") == 0;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        show({});
        return mixed && denied && keyless && view;
    }

    bool verifyStartupSessionLog() {
        const std::string priorStatus = gtk_label_get_text(GTK_LABEL(status));
        auto priorEvents = std::move(sessionEvents);
        for (int index = 0; index < 202; ++index)
            gtk_label_set_text(GTK_LABEL(status), ("Session example " + std::to_string(index)).c_str());
        gtk_label_set_text(GTK_LABEL(status), "  ");
        gtk_label_set_text(GTK_LABEL(status), "Session example 201");
        const bool bounded = sessionEvents.size() == 200 && sessionEvents.front().message == "Session example 2";
        gtk_label_set_text(GTK_LABEL(status), "Résumé prêt");
        gtk_editable_set_text(GTK_EDITABLE(sessionLogSearch), " RÉSUMÉ ");
        renderSessionLog();
        const auto first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(sessionLogList), 0);
        bool filtered = first && !gtk_list_box_get_row_at_index(GTK_LIST_BOX(sessionLogList), 1) &&
            !gtk_widget_get_visible(sessionLogEmpty);
        if (first) {
            const auto copy = gtk_widget_get_last_child(gtk_list_box_row_get_child(first));
            const auto entry = static_cast<const char*>(g_object_get_data(G_OBJECT(copy), "session-entry"));
            filtered = filtered && entry && g_str_has_suffix(entry, "  Résumé prêt");
        }
        gtk_editable_set_text(GTK_EDITABLE(sessionLogSearch), "unmatched message");
        renderSessionLog();
        const bool empty = gtk_widget_get_visible(sessionLogEmpty) &&
            !gtk_list_box_get_row_at_index(GTK_LIST_BOX(sessionLogList), 0);
        gtk_editable_set_text(GTK_EDITABLE(sessionLogSearch), "");
        gtk_label_set_text(GTK_LABEL(status), priorStatus.c_str());
        sessionEvents = std::move(priorEvents);
        busy = true;
        updateControls();
        const bool clockRunning = operationClock && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(elapsedOperation)), "Running · ");
        operationStarted -= 65 * G_TIME_SPAN_SECOND;
        busy = false;
        updateControls();
        const bool clockStopped = !operationClock && !operationStarted &&
            g_str_has_prefix(gtk_label_get_text(GTK_LABEL(elapsedOperation)), "Last operation · 01:");
        gtk_label_set_text(GTK_LABEL(elapsedOperation), "");
        const bool passed = bounded && filtered && empty && clockRunning && clockStopped;
        if (!passed) g_printerr("Session status strip regression.\n");
        return passed;
    }

    bool verifyStartupWindowPlacement() {
        WindowPlacement restored;
        gtk_window_get_default_size(GTK_WINDOW(window), &restored.width, &restored.height);
        restored.maximized = gtk_window_is_maximized(GTK_WINDOW(window));
        if (restored != startupPlacement) return false;

        constexpr WindowPlacement resized{1040, 690, true};
        auto fixture = GTK_WINDOW(gtk_window_new());
        gtk_window_set_default_size(fixture, resized.width, resized.height);
        gtk_window_maximize(fixture);
        saveWindowPlacement(fixture);
        gtk_window_destroy(fixture);
        return store.windowPlacement() == resized;
    }

    bool verifyStartupAppearance() {
        auto picker = GTK_DROP_DOWN(appearancePicker);
        auto styles = adw_style_manager_get_default();
        auto context = gtk_widget_get_style_context(appearancePicker);
        for (size_t index = 0; index < surveyPalettes.size(); ++index) {
            const auto& palette = surveyPalettes[index];
            const auto choice = static_cast<WorkspaceAppearance>(index + 1);
            gtk_drop_down_set_selected(picker, static_cast<guint>(choice));
            if (appearance != choice || static_cast<bool>(adw_style_manager_get_dark(styles)) != palette.dark)
                return false;
            if (adw_style_manager_get_high_contrast(styles)) {
                GdkRGBA ignored{};
                if (gtk_style_context_lookup_color(context, "survey_paper", &ignored)) return false;
            } else {
                const std::pair<const char*, const char*> expectedTokens[] = {
                    {"survey_paper", palette.paper}, {"survey_header", palette.header}, {"accent_bg_color", palette.accent},
                    {"survey_status", palette.statusBar}, {"survey_selected", palette.selected}, {"survey_tab", palette.tab},
                    {"survey_caps", palette.caps}
                };
                for (const auto& [token, color] : expectedTokens) {
                    GdkRGBA expected{}, actual{};
                    if (!gdk_rgba_parse(&expected, color) || !gtk_style_context_lookup_color(context, token, &actual) ||
                        !gdk_rgba_equal(&expected, &actual))
                        return false;
                }
            }
        }
        gtk_drop_down_set_selected(picker, static_cast<guint>(WorkspaceAppearance::system));
        return appearance == WorkspaceAppearance::system &&
            adw_style_manager_get_color_scheme(styles) == ADW_COLOR_SCHEME_DEFAULT;
    }

    static bool verifyStartupSQLHighlight() {
        auto buffer = gtk_text_buffer_new(nullptr);
        auto cleanup = std::unique_ptr<GtkTextBuffer, decltype(&g_object_unref)>(buffer, g_object_unref);
        constexpr auto text = "select \"雪🙂\", .5 -- note";
        gtk_text_buffer_set_text(buffer, text, -1);
        SQLHighlighter::attach(buffer, false, false);
        auto tagTable = gtk_text_buffer_get_tag_table(buffer);
        auto hasTag = [&](int offset, const char* name) {
            GtkTextIter iter;
            gtk_text_buffer_get_iter_at_offset(buffer, &iter, offset);
            return gtk_text_iter_has_tag(&iter, gtk_text_tag_table_lookup(tagTable, name));
        };
        const bool painted = hasTag(0, "sql-keyword") && hasTag(9, "sql-identifier") &&
            hasTag(13, "sql-number") && hasTag(16, "sql-comment");
        auto keyword = gtk_text_tag_table_lookup(tagTable, "sql-keyword");
        SQLHighlighter::forBuffer(buffer)->setAppearance(true, true);
        gboolean foreground = TRUE;
        g_object_get(keyword, "foreground-set", &foreground, nullptr);
        GtkTextIter caret;
        gtk_text_buffer_get_iter_at_offset(buffer, &caret, 6);
        gtk_text_buffer_place_cursor(buffer, &caret);
        gtk_text_buffer_set_enable_undo(buffer, true);
        gtk_text_buffer_insert_at_cursor(buffer, " 1", -1);
        SQLHighlighter::forBuffer(buffer)->highlight();
        gtk_text_buffer_get_iter_at_mark(buffer, &caret, gtk_text_buffer_get_insert(buffer));
        const bool edited = gtk_text_iter_get_offset(&caret) == 8 &&
            editorContents(buffer) == "select 1 \"雪🙂\", .5 -- note" && gtk_text_buffer_get_can_undo(buffer);
        if (gtk_text_buffer_get_can_undo(buffer)) gtk_text_buffer_undo(buffer);
        return painted && !foreground && edited && editorContents(buffer) == text;
    }

    bool verifyStartupObjectExplorer() {
        Result fixture;
        fixture.rows = {{"public", "routes", "r", "true", "10001"}, {"public", "shipments", "r", "true", "10002"},
            {"routes.archive", "shipments", "r", "true", "10003"}};
        fillRelations(fixture);
        const auto first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 0);
        const auto second = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 1);
        const auto third = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 2);
        gtk_list_box_invalidate_headers(GTK_LIST_BOX(objects));
        const auto firstHeader = gtk_list_box_row_get_header(first);
        const auto thirdHeader = gtk_list_box_row_get_header(third);
        const bool grouped = GTK_IS_LABEL(firstHeader) && GTK_IS_LABEL(thirdHeader) &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(firstHeader)), "public") == 0 &&
            g_strcmp0(gtk_label_get_text(GTK_LABEL(thirdHeader)), "routes.archive") == 0 &&
            !gtk_list_box_row_get_header(second);
        gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "routes.archive.shipments");
        gtk_list_box_invalidate_filter(GTK_LIST_BOX(objects));
        const bool filtered = !gtk_widget_get_child_visible(GTK_WIDGET(first)) && !gtk_widget_get_child_visible(GTK_WIDGET(second)) &&
            gtk_widget_get_child_visible(GTK_WIDGET(third));
        restoringRelationSelection = true;
        gtk_list_box_select_row(GTK_LIST_BOX(objects), third);
        restoringRelationSelection = false;
        const bool hidden = handleTableShortcut(GDK_KEY_0, GDK_ALT_MASK) && !gtk_widget_get_visible(objectExplorer);
        g_signal_emit_by_name(explorerToggle, "clicked");
        const bool restored = gtk_widget_get_visible(objectExplorer) && selection == 2 &&
            gtk_list_box_get_selected_row(GTK_LIST_BOX(objects)) == third &&
            g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(explorerSearch)), "routes.archive.shipments") == 0;
        gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "");
        fillRelations({});
        return grouped && filtered && hidden && restored;
    }

    static bool verifyStartupRelationalGrid() {
        Result result;
        result.columns = {"id", "note"};
        result.rows = {{"10", "NULL"}, {"2", "NULL"}, {"3", "Depot"}};
        result.nullColumns = {{false, false}, {false, true}, {false, false}};
        ResultGridOptions options;
        std::unique_ptr<GtkWidget, decltype(&g_object_unref)> root(
            GTK_WIDGET(g_object_ref_sink(relationalGrid(result, &options))), g_object_unref);
        auto searchBar = gtk_widget_get_first_child(root.get());
        auto columnBar = gtk_widget_get_next_sibling(searchBar);
        auto picker = gtk_widget_get_first_child(columnBar);
        auto filter = gtk_widget_get_next_sibling(picker);
        auto scroll = gtk_widget_get_last_child(root.get());
        auto table = GTK_COLUMN_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll)));
        auto selection = gtk_column_view_get_model(table);
        auto rows = G_LIST_MODEL(selection);
        auto copy = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(searchBar));
        if (gtk_widget_get_sensitive(copy)) return false;
        if (!gtk_widget_activate_action(GTK_WIDGET(table), "result-cell.filter", "(tt)", guint64{1}, guint64{1}) ||
            gtk_drop_down_get_selected(GTK_DROP_DOWN(picker)) != 1 || g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(filter)), "@NULL") != 0)
            return false;
        auto visible = options.projected(result);
        if (g_list_model_get_n_items(rows) != 1 || visible.rows != std::vector<std::vector<std::string>>{{"2", "NULL"}} ||
            !visible.isNull(0, 1) || visible.json().find("null") == std::string::npos) return false;
        if (!gtk_widget_activate_action(GTK_WIDGET(table), "result-cell.filter", "(tt)", guint64{0}, guint64{1}) ||
            g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(filter)), "=NULL") != 0) return false;
        visible = options.projected(result);
        if (g_list_model_get_n_items(rows) != 1 || visible.rows.front().front() != "10" || visible.isNull(0, 1)) return false;
        g_signal_emit_by_name(gtk_widget_get_last_child(searchBar), "clicked");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), 0);
        g_signal_emit_by_name(gtk_widget_get_last_child(columnBar), "clicked");
        visible = options.projected(result);
        if (g_list_model_get_n_items(rows) != 3 || visible.rows.front().front() != "10" ||
            visible.rows.back().front() != "2") return false;
        gtk_selection_model_select_item(selection, 0, false);
        gtk_selection_model_select_item(selection, 2, false);
        if (!gtk_widget_get_sensitive(copy)) return false;
        const auto clipboardEquals = [&](const char* expected) {
            g_signal_emit_by_name(copy, "clicked");
            auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(copy));
            GValue value = G_VALUE_INIT;
            g_value_init(&value, G_TYPE_STRING);
            const bool matched = provider && gdk_content_provider_get_value(provider, &value, nullptr) &&
                g_strcmp0(g_value_get_string(&value), expected) == 0;
            g_value_unset(&value);
            return matched;
        };
        if (!clipboardEquals("id\tnote\r\n10\tNULL\r\n2\tNULL")) return false;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), 1);
        gtk_editable_set_text(GTK_EDITABLE(filter), "@NULL");
        return gtk_widget_get_sensitive(copy) && gtk_selection_model_is_selected(selection, 0) &&
            clipboardEquals("id\tnote\r\n2\tNULL");
    }

    void activateStartupCommand(const char* name) {
        auto palette = GTK_WINDOW(openCommands());
        auto search = gtk_widget_get_first_child(gtk_window_get_child(palette));
        gtk_editable_set_text(GTK_EDITABLE(search), name);
        g_signal_emit_by_name(search, "activate");
    }

    bool verifyStartupDocumentCommands() {
        constexpr auto text = "SELECT '雪🙂';\r\n";
        const auto priorHistory = history.size();
        openSQLDraft("Fixture.sql", decodeSQLFile(std::string("\xEF\xBB\xBF") + text));
        if (queryTabs.back().title != "Fixture" || editorContents(queryTabs.back().editor) != text || history.size() != priorHistory) return false;
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(queryTabs.back().editor));
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_place_cursor(buffer, &end);
        if (!g_str_has_prefix(gtk_label_get_text(GTK_LABEL(queryCaret)), "Ln 2, Col 1")) return false;
        constexpr auto toFormat = "select '雪🙂';\r\nselect 2;";
        gtk_text_buffer_set_text(buffer, toFormat, -1);
        GtkTextIter start;
        gtk_text_buffer_get_start_iter(buffer, &start);
        gtk_text_buffer_get_iter_at_offset(buffer, &end, 12);
        gtk_text_buffer_select_range(buffer, &end, &start);
        switchHome(true);
        activateStartupCommand("format sql");
        if (gtk_stack_get_visible_child(GTK_STACK(mainPages)) == homePage ||
            editorContents(buffer) != "SELECT '雪🙂';\r\nselect 2;" ||
            !gtk_text_buffer_get_selection_bounds(buffer, &start, &end)) return false;
        indentSQL(buffer);
        if (editorContents(buffer) != "    \r\nselect 2;" || !gtk_text_buffer_get_can_undo(buffer)) return false;
        gtk_text_buffer_undo(buffer);
        if (editorContents(buffer) != "SELECT '雪🙂';\r\nselect 2;") return false;
        auto document = editorContents(buffer);
        auto diagnose = sqlDiagnostic(queryTabs.back().editor, document, SQLLanguage::statementRanges(document), 4);
        PostgresStatementError failure("fixture", 14);
        failure.statement = 1;
        diagnose(failure);
        if (!gtk_text_buffer_get_selection_bounds(buffer, &start, &end) || gtk_text_iter_get_char(&start) != '2') return false;

        Result rows;
        rows.columns = {"label", "label", "label_2"};
        rows.rows = {{"雪", "NULL", "NULL"}};
        rows.nullColumns = {{false, true, false}};
        show(std::move(rows));
        selectedRow = 0;
        updateControls();
        g_signal_emit_by_name(copyQueryRow, "clicked");
        auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(window));
        GValue value = G_VALUE_INIT;
        g_value_init(&value, G_TYPE_STRING);
        const bool copied = provider && gdk_content_provider_get_value(provider, &value, nullptr) &&
            g_strcmp0(g_value_get_string(&value), displayed.json(0).c_str()) == 0;
        g_value_unset(&value);
        return copied;
    }

    void verifyStartupRelationRestore() {
        const char* fixture = g_getenv("DBCOWBOY_TEST_URL");
        if (!startupPassed || !fixture || !*fixture) {
            g_application_quit(G_APPLICATION(app));
            return;
        }
        activeProfile = "a2b56b06-2188-4c1c-943f-a461ceb86855";
        uri = fixture;
        clearResults();
        lastRelation = RelationBookmark{"routes.archive", "route.zone", RelationSection::columns};
        gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "old-filter");
        const auto bookmark = lastRelation;
        setInstalledExtensions({});
        lastOutput = WorkspaceOutput::vectorLab;
        resumeWorkspaceOutput();
        const auto tab = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook));
        if (busy || tab < 0 || displayedQueryEditor != queryTabs[tab].editor || lastRelation != bookmark || inspectedRelation ||
            lastOutput != WorkspaceOutput::vectorLab ||
            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(status)), "Vector Lab is unavailable")) {
            startupPassed = false;
            g_printerr("The unavailable Vector Lab destination did not fall back to SQL.\n");
            g_application_quit(G_APPLICATION(app));
            return;
        }
        lastOutput = WorkspaceOutput::activity;
        resumeWorkspaceOutput();
        struct RestoreCheck {
            enum class Phase { activity, vectorLab, table, overview, missing, history, cancellation };
            Workspace* workspace;
            gint64 deadline;
            Phase phase = Phase::activity;
            size_t historyCount{};
        };
        auto check = new RestoreCheck{this, g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND};
        g_timeout_add_full(G_PRIORITY_DEFAULT, 25, +[](gpointer data) -> gboolean {
            auto& check = *static_cast<RestoreCheck*>(data);
            auto self = check.workspace;
            if (self->busy && g_get_monotonic_time() < check.deadline) return G_SOURCE_CONTINUE;
            if (self->busy) {
                self->startupPassed = false;
            } else if (check.phase == RestoreCheck::Phase::activity || check.phase == RestoreCheck::Phase::vectorLab) {
                const bool activity = check.phase == RestoreCheck::Phase::activity;
                const char* title = activity ? "Activity" : "Vector Lab";
                std::unique_ptr<GList, decltype(&g_list_free)> windows(gtk_window_list_toplevels(), g_list_free);
                self->startupPassed = false;
                for (auto node = windows.get(); node; node = node->next) {
                    auto modal = GTK_WINDOW(node->data);
                    if (gtk_window_get_transient_for(modal) != GTK_WINDOW(self->window) || !gtk_widget_get_visible(GTK_WIDGET(modal)) ||
                        g_strcmp0(gtk_window_get_title(modal), title) != 0) continue;
                    self->startupPassed = true;
                    gtk_window_destroy(modal);
                    break;
                }
                if (self->startupPassed) {
                    if (activity && g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0) {
                        self->setInstalledExtensions({"vector"});
                        self->lastOutput = WorkspaceOutput::vectorLab;
                        check.phase = RestoreCheck::Phase::vectorLab;
                    } else {
                        self->lastOutput = WorkspaceOutput::table;
                        check.phase = RestoreCheck::Phase::table;
                    }
                    self->resumeWorkspaceOutput();
                    return G_SOURCE_CONTINUE;
                }
            } else if (check.phase == RestoreCheck::Phase::table) {
                self->startupPassed = self->selection >= 0 && self->relations[self->selection].schema == "routes.archive" &&
                    self->relations[self->selection].name == "route.zone" && !self->resultRelation &&
                    self->displayed.rows.size() == 2 && self->displayed.rows.front().front() == "a" &&
                    g_str_has_suffix(gtk_label_get_text(GTK_LABEL(self->title)), " · Columns") &&
                    gtk_check_button_get_active(GTK_CHECK_BUTTON(self->readOnlySQL));
                if (self->startupPassed) {
                    check.phase = RestoreCheck::Phase::overview;
                    self->switchHome(true);
                    self->activateStartupCommand("table overview");
                    return G_SOURCE_CONTINUE;
                }
            } else if (check.phase == RestoreCheck::Phase::overview) {
                self->startupPassed = gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage &&
                    self->selectedTableSection() == RelationSection::overview &&
                    g_str_has_suffix(gtk_label_get_text(GTK_LABEL(self->title)), " · Overview") &&
                    !self->displayed.rows.empty();
                if (self->startupPassed) {
                    check.phase = RestoreCheck::Phase::missing;
                    self->clearResults();
                    self->lastRelation = RelationBookmark{"routes.archive", "missing.route.zone", RelationSection::indexes};
                    self->resumeLastRelation();
                    return G_SOURCE_CONTINUE;
                }
            } else if (check.phase == RestoreCheck::Phase::missing) {
                self->startupPassed = self->selection == -1 && self->displayed.rows.empty() &&
                    g_str_has_prefix(gtk_label_get_text(GTK_LABEL(self->status)), "Previous table unavailable.");
                if (self->startupPassed) {
                    check.phase = RestoreCheck::Phase::history;
                    auto editor = self->queryTabs.back().editor;
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "SELECT 73 AS timing_fixture", -1);
                    self->query(false, true);
                    return G_SOURCE_CONTINUE;
                }
            } else if (check.phase == RestoreCheck::Phase::history) {
                self->startupPassed = !self->history.empty() && self->history.front().sql == "SELECT 73 AS timing_fixture" &&
                    self->history.front().rows == 1 && self->history.front().elapsedMilliseconds.has_value();
                if (self->startupPassed) {
                    check.phase = RestoreCheck::Phase::cancellation;
                    check.historyCount = self->history.size();
                    auto editor = self->queryTabs.back().editor;
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "SELECT pg_catalog.pg_sleep(8)", -1);
                    self->query(false, true);
                    self->startupPassed = self->busy && gtk_widget_get_visible(self->cancelSQLButton);
                    if (self->startupPassed) {
                        g_signal_emit_by_name(self->cancelSQLButton, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                }
            } else {
                self->startupPassed = self->history.size() == check.historyCount &&
                    !self->sqlCancellation && !gtk_widget_get_visible(self->cancelSQLButton) &&
                    g_str_has_prefix(gtk_label_get_text(GTK_LABEL(self->status)), "SQL run cancelled.");
                if (self->startupPassed) {
                    self->verifyStartupSaveAndConnect(g_getenv("DBCOWBOY_TEST_URL"));
                    return G_SOURCE_REMOVE;
                }
            }
            if (!self->startupPassed)
                g_printerr("Relation restore fixture stopped at phase %d: %s\n", static_cast<int>(check.phase),
                    gtk_label_get_text(GTK_LABEL(self->status)));
            g_application_quit(G_APPLICATION(self->app));
            return G_SOURCE_REMOVE;
        }, check, +[](gpointer data) { delete static_cast<RestoreCheck*>(data); });
    }

    void verifyStartupSaveAndConnect(const char* fixture) {
        const auto path = std::unique_ptr<char, decltype(&g_free)>(g_dir_make_tmp("dbcowboy-connect-check-XXXXXX", nullptr), g_free);
        if (!path || !fixture) {
            startupPassed = false;
            g_application_quit(G_APPLICATION(app));
            return;
        }
        store = WorkspaceStore(path.get());
        profileStoreReady = true;
        profiles.clear();
        while (g_list_model_get_n_items(G_LIST_MODEL(profileNames())) > 1) gtk_string_list_remove(profileNames(), 1);
        auto modal = GTK_WINDOW(showConnectionEditor());
        if (!modal) {
            startupPassed = false;
            g_application_quit(G_APPLICATION(app));
            return;
        }
        auto body = gtk_window_get_child(modal);
        auto fields = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(gtk_widget_get_first_child(body)));
        if (GTK_IS_VIEWPORT(fields)) fields = gtk_viewport_get_child(GTK_VIEWPORT(fields));
        auto transfer = gtk_expander_get_child(GTK_EXPANDER(gtk_grid_get_child_at(GTK_GRID(fields), 0, 13)));
        auto source = gtk_widget_get_first_child(transfer);
        gtk_editable_set_text(GTK_EDITABLE(source), fixture);
        g_signal_emit_by_name(gtk_widget_get_next_sibling(source), "clicked");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(gtk_grid_get_child_at(GTK_GRID(fields), 1, 6)),
            static_cast<guint>(ProfilePasswordPolicy::session));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(gtk_grid_get_child_at(GTK_GRID(fields), 1, 14)), 1);
        auto footer = gtk_widget_get_last_child(body);
        auto test = gtk_widget_get_first_child(footer);
        auto close = gtk_widget_get_next_sibling(test);
        struct Check {
            enum class Phase { cancel, failure, openFailure, test, connect, reconnect, rejectedPassword, retriedPassword,
                               insights, table, committedRefreshCancelled, reopenAfterCommit,
                               refreshAdded, inspectAdded, refreshView, refreshDropped,
                               routes, extensionView, extensionDropped, vectorHealth, vectorLabels, vectorRelabeled, vectorColored,
                               vectorPasted, vectorRanked, vectorRankedRestored, vectorSearchView, vectorRankedInView,
                               pipelineSample, pipelineMissing, pipelineExplore };
            Workspace* workspace;
            std::string path, address;
            GtkWindow* modal;
            gint64 deadline;
            GtkEditable *database, *password;
            std::string databaseName, credential;
            Phase phase = Phase::cancel;
            std::string table;
            GtkWindow* vectorLab{};
            gulong cancelRefreshSignal{};
            guint searchView = 1;
        };
        auto database = GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 3));
        auto password = GTK_EDITABLE(gtk_grid_get_child_at(GTK_GRID(fields), 1, 5));
        auto check = new Check{this, path.get(), Database::savedAddress(fixture), GTK_WINDOW(g_object_ref(modal)),
            g_get_monotonic_time() + 9 * G_TIME_SPAN_SECOND, database, password,
            gtk_editable_get_text(database), gtk_editable_get_text(password)};
        g_signal_emit_by_name(test, "clicked");
        g_signal_emit_by_name(close, "clicked");
        g_timeout_add_full(G_PRIORITY_DEFAULT, 25, +[](gpointer data) -> gboolean {
            auto& check = *static_cast<Check*>(data);
            const auto self = check.workspace;
            constexpr auto fixtureTable = "dbcowboy_external_refresh_fixture";
            const auto freshTable = [&] {
                return std::ranges::find_if(self->relations, [&](const auto& relation) {
                    return relation.schema == "public" && relation.name == fixtureTable;
                });
            };
            self->startupPassed = false;
            if (g_get_monotonic_time() < check.deadline) {
                switch (check.phase) {
                    case Check::Phase::cancel:
                    case Check::Phase::failure:
                    case Check::Phase::openFailure:
                    case Check::Phase::test: {
                        auto body = gtk_window_get_child(check.modal);
                        auto footer = gtk_widget_get_last_child(body);
                        auto test = gtk_widget_get_first_child(footer);
                        if (!gtk_widget_get_sensitive(test)) return G_SOURCE_CONTINUE;
                        auto feedback = gtk_widget_get_prev_sibling(footer);
                        auto details = gtk_widget_get_last_child(feedback);
                        const char* report = gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(feedback)));
                        if (check.phase == Check::Phase::cancel && g_strcmp0(report, "Connection test cancelled.") == 0) {
                            check.phase = Check::Phase::failure;
                            gtk_editable_set_text(check.database, "dbcowboy_missing_probe_fixture");
                            if (*gtk_editable_get_text(check.password)) break;
                            gtk_editable_set_text(check.password, check.credential.c_str());
                            g_signal_emit_by_name(test, "clicked");
                            return G_SOURCE_CONTINUE;
                        }
                        if ((check.phase == Check::Phase::failure || check.phase == Check::Phase::openFailure) &&
                            g_str_has_prefix(report, "Could not open the database") &&
                            gtk_widget_get_visible(details) && !gtk_expander_get_expanded(GTK_EXPANDER(details))) {
                            auto technical = gtk_expander_get_child(GTK_EXPANDER(details));
                            auto scroll = gtk_widget_get_first_child(technical);
                            auto copyTechnical = gtk_widget_get_last_child(technical);
                            auto text = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
                            if (GTK_IS_VIEWPORT(text)) text = gtk_viewport_get_child(GTK_VIEWPORT(text));
                            if (!GTK_IS_LABEL(text) || !g_strstr_len(gtk_label_get_text(GTK_LABEL(text)), -1, "dbcowboy_missing_probe_fixture")) break;
                            auto diagnosisActions = gtk_widget_get_prev_sibling(details);
                            auto edit = gtk_widget_get_first_child(diagnosisActions);
                            auto copy = gtk_widget_get_next_sibling(edit);
                            if (!gtk_widget_get_visible(copy)) break;
                            const auto copied = [&](GtkWidget* button, const std::string& expected) {
                                g_signal_emit_by_name(button, "clicked");
                                auto provider = gdk_clipboard_get_content(gtk_widget_get_clipboard(GTK_WIDGET(check.modal)));
                                GValue contents = G_VALUE_INIT;
                                g_value_init(&contents, G_TYPE_STRING);
                                const bool matches = provider && gdk_content_provider_get_value(provider, &contents, nullptr) &&
                                    g_strcmp0(g_value_get_string(&contents), expected.c_str()) == 0;
                                g_value_unset(&contents);
                                return matches;
                            };
                            if (g_strstr_len(report, -1, "dbcowboy_missing_probe_fixture") || !copied(copy, report)) break;
                            gtk_expander_set_expanded(GTK_EXPANDER(details), true);
                            if (!copied(copyTechnical, std::string(report) + "\n\n" + gtk_label_get_text(GTK_LABEL(text)))) break;
                            g_signal_emit_by_name(edit, "clicked");
                            auto focus = gtk_window_get_focus(check.modal);
                            auto database = GTK_WIDGET(check.database);
                            if (!focus || (focus != database && !gtk_widget_is_ancestor(focus, database))) break;
                            if (check.phase == Check::Phase::failure) {
                                check.phase = Check::Phase::openFailure;
                                g_signal_emit_by_name(gtk_widget_get_last_child(footer), "clicked");
                                return G_SOURCE_CONTINUE;
                            }
                            if (!self->profiles.empty()) break;
                            check.phase = Check::Phase::test;
                            gtk_editable_set_text(check.database, check.databaseName.c_str());
                            if (gtk_widget_get_visible(copy) || gtk_widget_get_visible(details) ||
                                *gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(feedback))) ||
                                *gtk_editable_get_text(check.password)) break;
                            gtk_editable_set_text(check.password, check.credential.c_str());
                            g_signal_emit_by_name(test, "clicked");
                            return G_SOURCE_CONTINUE;
                        }
                        if (check.phase == Check::Phase::test && g_str_has_prefix(report, "Connected as ") &&
                            !gtk_widget_get_visible(details)) {
                            check.phase = Check::Phase::connect;
                            g_signal_emit_by_name(gtk_widget_get_last_child(footer), "clicked");
                            return G_SOURCE_CONTINUE;
                        }
                        g_printerr("Connection editor test reported: %s\n", report);
                        break;
                    }
                    case Check::Phase::connect: {
                        if (gtk_widget_get_visible(GTK_WIDGET(check.modal))) return G_SOURCE_CONTINUE;
                        try {
                            const auto profiles = self->store.profiles();
                            if (profiles.size() == 1 && profiles.front().id == self->activeProfile &&
                                profiles.front().address == check.address && profiles.front().passwordPolicy() == ProfilePasswordPolicy::session &&
                                profiles.front().lastConnected > 0 && self->sourceUri == check.address && !self->relations.empty() &&
                                self->writeEnabled() && !gtk_check_button_get_active(GTK_CHECK_BUTTON(self->readOnlySQL))) {
                                self->disconnect();
                                check.phase = Check::Phase::reconnect;
                                self->prepareSavedConnection(profiles.front().id);
                                return G_SOURCE_CONTINUE;
                            }
                        } catch (const std::exception&) {}
                        break;
                    }
                    case Check::Phase::reconnect: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (self->uri.empty() || self->sourceUri != check.address || self->password.empty() ||
                            *gtk_editable_get_text(GTK_EDITABLE(self->passwordEntry)) != '\0') break;
                        check.phase = Check::Phase::rejectedPassword;
                        gtk_editable_set_text(GTK_EDITABLE(self->passwordEntry), "intentionally-invalid-fixture-password");
                        self->open();
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::rejectedPassword: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto id = self->activeProfile;
                        const auto failure = self->connectionFailures.find(id);
                        if (self->sourceUri != check.address || failure == self->connectionFailures.end() ||
                            !failure->second.starts_with("Could not sign in to PostgreSQL") ||
                            !g_str_has_suffix(gtk_label_get_text(GTK_LABEL(self->status)), "The active PostgreSQL session is still open.")) break;
                        self->prepareSavedConnection(id, true);
                        if (self->busy || *gtk_editable_get_text(GTK_EDITABLE(self->passwordEntry))) break;
                        self->open();
                        if (self->busy || g_strcmp0(gtk_label_get_text(GTK_LABEL(self->status)), "Enter a password to retry this connection.") != 0) break;
                        gtk_editable_set_text(GTK_EDITABLE(self->passwordEntry), self->password.c_str());
                        check.phase = Check::Phase::retriedPassword;
                        self->open();
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::retriedPassword: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (self->sourceUri != check.address || self->connectionFailures.contains(self->activeProfile) ||
                            self->retryPassword.contains(self->activeProfile)) break;
                        if (!self->verifyStartupStagedInsert()) {
                            g_printerr("PostgreSQL two-table staged batch regression.\n");
                            break;
                        }
                        g_print("PostgreSQL two-table staged batch and independent read-only controls passed.\n");
                        self->switchHome(true);
                        check.phase = Check::Phase::insights;
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::insights: {
                        if (!gtk_widget_get_visible(self->homeInsights)) return G_SOURCE_CONTINUE;
                        auto largest = gtk_widget_get_first_child(self->homeInsights);
                        auto idle = gtk_widget_get_next_sibling(largest);
                        auto extensions = gtk_widget_get_next_sibling(idle);
                        auto open = gtk_widget_get_next_sibling(gtk_widget_get_first_child(largest));
                        if (GTK_IS_BUTTON(open) && gtk_widget_get_sensitive(open) &&
                            g_strcmp0(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(extensions))), "Installed extensions") == 0) {
                            check.table = gtk_button_get_label(GTK_BUTTON(open));
                            check.phase = Check::Phase::table;
                            g_signal_emit_by_name(open, "clicked");
                            if (self->busy && gtk_widget_get_visible(self->cancelSQLButton) &&
                                g_strcmp0(gtk_button_get_label(GTK_BUTTON(self->cancelSQLButton)), "Cancel read") == 0)
                                return G_SOURCE_CONTINUE;
                        }
                        break;
                    }
                    case Check::Phase::table: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const bool opened = self->resultRelation && self->tablePage == 0 &&
                            self->resultRelation->schema + "." + self->resultRelation->name == check.table &&
                            gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage;
                        if (!opened) break;
                        const auto current = *self->resultRelation;
                        const auto rows = self->displayed.rows;
                        self->pending.push_back({current, ChangeKind::insert, "", "{}"});
                        self->switchHome(true);
                        auto library = GTK_WINDOW(self->showConnections());
                        auto pane = GTK_PANED(gtk_widget_get_last_child(gtk_window_get_child(library)));
                        auto details = gtk_paned_get_end_child(pane);
                        auto actions = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(details));
                        auto open = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(actions));
                        const bool canOpen = gtk_widget_get_sensitive(open) &&
                            g_strcmp0(gtk_button_get_label(GTK_BUTTON(open)), "Open workspace") == 0;
                        if (canOpen) g_signal_emit_by_name(open, "clicked");
                        else gtk_window_destroy(library);
                        const bool keptSession = canOpen && !self->busy && self->pending.size() == 1 &&
                            self->resultRelation == current && self->displayed.rows == rows &&
                            gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) != self->homePage;
                        bool restoredActivity = false;
                        if (keptSession) {
                            self->lastOutput = WorkspaceOutput::activity;
                            self->prepareSavedConnection(self->activeProfile);
                            std::unique_ptr<GList, decltype(&g_list_free)> windows(gtk_window_list_toplevels(), g_list_free);
                            for (auto node = windows.get(); node; node = node->next) {
                                auto modal = GTK_WINDOW(node->data);
                                if (gtk_window_get_transient_for(modal) != GTK_WINDOW(self->window) ||
                                    !gtk_widget_get_visible(GTK_WIDGET(modal)) || g_strcmp0(gtk_window_get_title(modal), "Activity") != 0) continue;
                                restoredActivity = !self->busy && self->pending.size() == 1 && self->resultRelation == current &&
                                    self->displayed.rows == rows && self->lastOutput == WorkspaceOutput::activity;
                                gtk_window_destroy(modal);
                                break;
                            }
                            self->lastOutput = WorkspaceOutput::table;
                        }
                        self->pending.clear();
                        if (!keptSession || !restoredActivity) break;
                        check.phase = Check::Phase::committedRefreshCancelled;
                        check.cancelRefreshSignal = g_signal_connect(self->cancelSQLButton, "notify::label",
                            G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                                const auto& workspace = *static_cast<Workspace*>(data);
                                if (workspace.sqlCancellation && workspace.sqlCancellation->kind == SQLCancellation::Kind::read)
                                    workspace.sqlCancellation->request();
                            }), self);
                        gtk_check_button_set_active(GTK_CHECK_BUTTON(self->readOnlySQL), false);
                        const auto ddl = std::string("CREATE TABLE public.") + fixtureTable + " (id integer primary key)";
                        const auto query = std::string("SELECT 37 AS committed_marker");
                        self->runReviewedSQL(gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook)), ddl + "; " + query, {ddl, query}, {});
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::committedRefreshCancelled: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        g_signal_handler_disconnect(self->cancelSQLButton, check.cancelRefreshSignal);
                        check.cancelRefreshSignal = 0;
                        gtk_check_button_set_active(GTK_CHECK_BUTTON(self->readOnlySQL), true);
                        const auto status = gtk_label_get_text(GTK_LABEL(self->status));
                        if (!g_str_has_prefix(status, "Committed 2 statements.") ||
                            !g_str_has_suffix(status, "PostgreSQL read cancelled.") || freshTable() != self->relations.end() ||
                            self->displayed.rows.size() != 1 || self->displayed.rows.front().front() != "37") break;
                        check.phase = Check::Phase::reopenAfterCommit;
                        self->refreshTableView();
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::reopenAfterCommit:
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (!self->resultRelation) break;
                        check.phase = Check::Phase::refreshAdded;
                        g_signal_emit_by_name(self->refreshSchemaButton, "clicked");
                        if (self->busy && self->sqlCancellation && self->sqlCancellation->kind == SQLCancellation::Kind::read)
                            return G_SOURCE_CONTINUE;
                        break;
                    case Check::Phase::refreshAdded: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        auto added = freshTable();
                        if (added == self->relations.end() || !self->resultRelation || self->selection < 0 ||
                            self->relations[self->selection] != *self->resultRelation) break;
                        check.phase = Check::Phase::inspectAdded;
                        self->restoringRelationSelection = true;
                        gtk_list_box_select_row(GTK_LIST_BOX(self->objects),
                            gtk_list_box_get_row_at_index(GTK_LIST_BOX(self->objects), added - self->relations.begin()));
                        self->restoringRelationSelection = false;
                        if (!self->handleTableShortcut(GDK_KEY_2, GDK_ALT_MASK)) break;
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::inspectAdded:
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (self->resultRelation || !self->inspectedRelation || self->inspectedRelation->name != fixtureTable ||
                            self->displayed.rows.size() != 1 || !gtk_widget_get_sensitive(self->refreshTableButton)) break;
                        try {
                            Database::writeBatch(self->uri, self->password,
                                {std::string("ALTER TABLE public.") + fixtureTable + " ADD COLUMN refresh_probe text"});
                        } catch (const std::exception& error) { g_printerr("Table refresh fixture: %s\n", error.what()); break; }
                        check.phase = Check::Phase::refreshView;
                        self->switchHome(true);
                        g_signal_emit_by_name(self->refreshTableButton, "clicked");
                        return G_SOURCE_CONTINUE;
                    case Check::Phase::refreshView:
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (gtk_stack_get_visible_child(GTK_STACK(self->mainPages)) == self->homePage ||
                            self->selectedTableSection() != RelationSection::columns || self->displayed.rows.size() != 2 ||
                            self->displayed.rows[1][0] != "refresh_probe") break;
                        try {
                            Database::writeBatch(self->uri, self->password, {std::string("DROP TABLE public.") + fixtureTable});
                        } catch (const std::exception& error) { g_printerr("Schema refresh fixture: %s\n", error.what()); break; }
                        check.phase = Check::Phase::refreshDropped;
                        g_signal_emit_by_name(self->refreshSchemaButton, "clicked");
                        return G_SOURCE_CONTINUE;
                    case Check::Phase::refreshDropped:
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (freshTable() != self->relations.end() || self->selection >= 0 || self->inspectedRelation ||
                            !self->displayed.columns.empty()) break;
                        try {
                            Database::writeBatch(self->uri, self->password, {"CREATE EXTENSION file_fdw"});
                        } catch (const std::exception& error) { g_printerr("Extension route fixture: %s\n", error.what()); break; }
                        check.phase = Check::Phase::routes;
                        g_signal_emit_by_name(self->refreshSchemaButton, "clicked");
                        return G_SOURCE_CONTINUE;
                    case Check::Phase::routes: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        if (!gtk_widget_get_visible(self->explorerExtensionMenu) || !gtk_widget_get_visible(self->homeExtensionMenu)) break;
                        auto popover = gtk_menu_button_get_popover(GTK_MENU_BUTTON(self->explorerExtensionMenu));
                        auto list = gtk_popover_get_child(popover);
                        for (auto button = gtk_widget_get_first_child(list); button; button = gtk_widget_get_next_sibling(button)) {
                            if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(button)), "Foreign data · file_fdw") == 0) {
                                check.phase = Check::Phase::extensionView;
                                g_signal_emit_by_name(button, "clicked");
                                return G_SOURCE_CONTINUE;
                            }
                        }
                        break;
                    }
                    case Check::Phase::extensionView: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        GtkWindow* opened = nullptr;
                        auto windows = gtk_window_list_toplevels();
                        for (auto node = windows; node; node = node->next) {
                            auto candidate = GTK_WINDOW(node->data);
                            if (gtk_window_get_transient_for(candidate) != GTK_WINDOW(self->window)) continue;
                            auto panel = static_cast<std::shared_ptr<InsightPanel>*>(g_object_get_data(G_OBJECT(candidate), "extension-insight"));
                            if (panel && (*panel)->name == "file_fdw") { opened = candidate; break; }
                        }
                        g_list_free(windows);
                        if (!opened) break;
                        try {
                            Database::writeBatch(self->uri, self->password, {"DROP EXTENSION file_fdw"});
                        } catch (const std::exception& error) { g_printerr("Extension route fixture: %s\n", error.what()); break; }
                        check.phase = Check::Phase::extensionDropped;
                        const auto panel = *static_cast<std::shared_ptr<InsightPanel>*>(g_object_get_data(G_OBJECT(opened), "extension-insight"));
                        g_signal_emit_by_name(panel->load, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::extensionDropped: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        GtkWindow* inventory = nullptr;
                        bool staleView = false;
                        auto windows = gtk_window_list_toplevels();
                        for (auto node = windows; node; node = node->next) {
                            auto candidate = GTK_WINDOW(node->data);
                            if (gtk_window_get_transient_for(candidate) != GTK_WINDOW(self->window)) continue;
                            staleView |= g_object_get_data(G_OBJECT(candidate), "extension-insight") != nullptr;
                            auto panel = static_cast<ExtensionPanel*>(g_object_get_data(G_OBJECT(candidate), "extension-panel"));
                            if (panel && panel->online && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(panel->notice)),
                                    "file_fdw is no longer installed")) inventory = candidate;
                        }
                        g_list_free(windows);
                        self->startupPassed = std::ranges::find(self->installedDestinations, "file_fdw", &ExtensionInsight::Destination::name) ==
                            self->installedDestinations.end() && inventory && !staleView;
                        if (inventory) gtk_window_destroy(inventory);
                        if (self->startupPassed && g_strcmp0(g_getenv("DBCOWBOY_TEST_VECTOR"), "1") == 0) {
                            self->startupPassed = false;
                            try {
                                auto columns = Database(self->uri, self->password).vectorInventory();
                                auto column = std::ranges::find_if(columns, [](const auto& item) {
                                    return item.table == "dbcowboy_vector_lab" && item.column == "embedding";
                                });
                                if (column == columns.end()) break;
                                check.vectorLab = GTK_WINDOW(self->showVectorLab({*column}));
                                auto panel = static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                                check.phase = Check::Phase::vectorHealth;
                                g_signal_emit_by_name((*panel)->health, "clicked");
                                return G_SOURCE_CONTINUE;
                            } catch (const std::exception& error) { g_printerr("Vector health fixture: %s\n", error.what()); }
                        }
                        break;
                    }
                    case Check::Phase::vectorHealth: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        auto windows = gtk_window_list_toplevels();
                        for (auto node = windows; node; node = node->next) {
                            auto candidate = GTK_WINDOW(node->data);
                            if (gtk_window_get_transient_for(candidate) != check.vectorLab ||
                                g_strcmp0(gtk_window_get_title(candidate), "Column health") != 0) continue;
                            auto root = gtk_window_get_child(candidate);
                            for (auto child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child))
                                if (GTK_IS_LABEL(child) && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(child)), "All spaces · 5 vectors sampled"))
                                    self->startupPassed = true;
                            gtk_window_destroy(candidate);
                            break;
                        }
                        g_list_free(windows);
                        if (self->startupPassed) {
                            auto panel = static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                            check.phase = Check::Phase::vectorLabels;
                            g_signal_emit_by_name((*panel)->load, "clicked");
                            return G_SOURCE_CONTINUE;
                        }
                        break;
                    }
                    case Check::Phase::vectorLabels: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        auto option = std::ranges::find_if(panel->inspection.labels, [](const auto& item) { return item.first == "row:id"; });
                        if (!gtk_widget_get_sensitive(panel->labels) || option == panel->inspection.labels.end()) break;
                        check.phase = Check::Phase::vectorRelabeled;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->labels), option - panel->inspection.labels.begin() + 1);
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorRelabeled: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        if (panel->inspection.appliedLabel != "row:id" || panel->inspection.rows.rows.empty() ||
                            panel->inspection.rows.rows.front().front() != "1") break;
                        if (!gtk_widget_get_visible(panel->dimensionPicker) || panel->dimensions.size() != 2 ||
                            panel->dimensions[0].size != 3 || panel->dimensions[1].size != 2) break;
                        const auto minority = panel->dimensions[1].rows.front();
                        auto minorityRow = gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), minority);
                        if (gtk_widget_get_child_visible(GTK_WIDGET(minorityRow))) break;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->dimensionPicker), 1);
                        if (!gtk_widget_get_child_visible(GTK_WIDGET(minorityRow)) || !panel->anchor() ||
                            (*panel->anchor())[0] != "6" || !panel->focusHistory.empty()) break;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->dimensionPicker), 0);
                        if (gtk_widget_get_child_visible(GTK_WIDGET(minorityRow)) || !panel->anchor() ||
                            (*panel->anchor())[0] != "1") break;
                        const auto color = std::ranges::find(panel->colorKeys, "row:model");
                        if (color == panel->colorKeys.end()) break;
                        check.phase = Check::Phase::vectorColored;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->colorPicker), color - panel->colorKeys.begin() + 1);
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), 2);
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorColored: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        auto caption = gtk_widget_get_first_child(panel->visualization);
                        auto legend = caption ? gtk_widget_get_next_sibling(caption) : nullptr;
                        auto atlasControls = legend ? gtk_widget_get_next_sibling(legend) : nullptr;
                        auto regionToggle = atlasControls ? gtk_widget_get_first_child(atlasControls) : nullptr;
                        auto clearRegion = regionToggle ? gtk_widget_get_next_sibling(regionToggle) : nullptr;
                        auto atlasZoom = clearRegion ? gtk_widget_get_next_sibling(clearRegion) : nullptr;
                        auto resetZoom = atlasZoom ? gtk_widget_get_next_sibling(atlasZoom) : nullptr;
                        auto atlasScroll = atlasControls ? gtk_widget_get_next_sibling(atlasControls) : nullptr;
                        auto summaryScroll = atlasScroll ? gtk_widget_get_next_sibling(atlasScroll) : nullptr;
                        if (!GTK_IS_TOGGLE_BUTTON(regionToggle) || !GTK_IS_BUTTON(clearRegion) || !GTK_IS_RANGE(atlasZoom) ||
                            !GTK_IS_BUTTON(resetZoom) || !GTK_IS_SCROLLED_WINDOW(atlasScroll) || !GTK_IS_SCROLLED_WINDOW(summaryScroll)) break;
                        auto atlasViewport = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(atlasScroll));
                        auto summaryViewport = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(summaryScroll));
                        if (!GTK_IS_VIEWPORT(atlasViewport) || !GTK_IS_VIEWPORT(summaryViewport)) break;
                        auto atlas = gtk_viewport_get_child(GTK_VIEWPORT(atlasViewport));
                        auto regionSummary = gtk_viewport_get_child(GTK_VIEWPORT(summaryViewport));
                        if (!GTK_IS_DRAWING_AREA(atlas) || !GTK_IS_LABEL(regionSummary)) break;
                        gtk_range_set_value(GTK_RANGE(atlasZoom), 2);
                        const bool zoomed = gtk_drawing_area_get_content_width(GTK_DRAWING_AREA(atlas)) >= 480;
                        g_signal_emit_by_name(resetZoom, "clicked");
                        std::unique_ptr<GListModel, decltype(&g_object_unref)> controllers(gtk_widget_observe_controllers(atlas), g_object_unref);
                        bool regionSelected = false;
                        for (guint index = 0; index < g_list_model_get_n_items(controllers.get()); ++index) {
                            std::unique_ptr<GObject, decltype(&g_object_unref)> controller(
                                G_OBJECT(g_list_model_get_item(controllers.get(), index)), g_object_unref);
                            if (!GTK_IS_GESTURE_DRAG(controller.get())) continue;
                            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(regionToggle), true);
                            g_signal_emit_by_name(controller.get(), "drag-begin", gtk_widget_get_width(atlas) + 1.0, gtk_widget_get_height(atlas) + 1.0);
                            g_signal_emit_by_name(controller.get(), "drag-update", -gtk_widget_get_width(atlas) - 2.0, -gtk_widget_get_height(atlas) - 2.0);
                            g_signal_emit_by_name(controller.get(), "drag-end", -gtk_widget_get_width(atlas) - 2.0, -gtk_widget_get_height(atlas) - 2.0);
                            const auto summary = std::string_view(gtk_label_get_text(GTK_LABEL(regionSummary)));
                            regionSelected = summary.find("embeddings selected") != std::string_view::npos &&
                                !summary.starts_with("0 ") && gtk_widget_get_sensitive(clearRegion);
                            g_signal_emit_by_name(clearRegion, "clicked");
                            regionSelected = regionSelected && !gtk_widget_get_sensitive(clearRegion);
                            break;
                        }
                        auto button = GTK_MENU_BUTTON(panel->metadataButton);
                        if (!gtk_widget_get_sensitive(panel->metadataButton)) break;
                        gtk_menu_button_popup(button);
                        auto popover = gtk_menu_button_get_popover(button);
                        auto metadata = popover ? gtk_popover_get_child(popover) : nullptr;
                        auto heading = metadata ? gtk_widget_get_first_child(metadata) : nullptr;
                        self->startupPassed = zoomed && gtk_range_get_value(GTK_RANGE(atlasZoom)) == 1 && regionSelected &&
                            panel->colorBy == "row:model" && gtk_widget_get_visible(panel->colorPicker) &&
                            GTK_IS_FLOW_BOX(legend) && GTK_IS_LABEL(heading) &&
                            g_strcmp0(gtk_label_get_text(GTK_LABEL(heading)), "1") == 0;
                        gtk_menu_button_popdown(button);
                        g_signal_emit_by_name(panel->pin, "clicked");
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), 0);
                        gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 1));
                        const auto focus = static_cast<VectorPanel::FingerprintStrip*>(g_object_get_data(G_OBJECT(panel->focusFingerprint), "fingerprint"));
                        const auto pinned = static_cast<VectorPanel::FingerprintStrip*>(g_object_get_data(G_OBJECT(panel->referenceFingerprint), "fingerprint"));
                        self->startupPassed = self->startupPassed && gtk_widget_get_visible(panel->fingerprints) &&
                            gtk_widget_get_visible(panel->referenceFingerprintRow) && focus && pinned &&
                            focus->bands.size() == 3 && pinned->bands.size() == 3 && focus->magnitude == 1 && pinned->magnitude == 1 &&
                            focus->bands.front().mean < pinned->bands.front().mean;
                        self->startupPassed = self->startupPassed && gtk_widget_get_sensitive(panel->previousFocus);
                        g_signal_emit_by_name(panel->previousFocus, "clicked");
                        self->startupPassed = self->startupPassed &&
                            gtk_list_box_get_selected_row(GTK_LIST_BOX(panel->sample)) ==
                                gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 0) &&
                            !gtk_widget_get_sensitive(panel->previousFocus) && panel->pinnedRow == 0;
                        if (!self->startupPassed) break;
                        self->startupPassed = false;
                        gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), nullptr);
                        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(panel->pastedVector)), " [ 1, 0, 0 ] ", -1);
                        if (panel->anchor() || !gtk_widget_get_sensitive(panel->find)) break;
                        check.phase = Check::Phase::vectorPasted;
                        g_signal_emit_by_name(panel->find, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorPasted: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto saved = self->captureVectorInvestigation(*panel, "Pasted vector fixture");
                        if (!panel->neighborsLoaded || !gtk_widget_get_first_child(panel->neighbors) ||
                            !g_str_has_suffix(gtk_label_get_text(GTK_LABEL(panel->notice)), "anchor pasted vector") ||
                            !saved || saved->restoreNeighbors || !gtk_widget_get_sensitive(panel->exploreNeighbors)) break;
                        check.phase = Check::Phase::vectorRanked;
                        g_signal_emit_by_name(panel->exploreNeighbors, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorRanked: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto anchor = panel->anchor();
                        auto atlas = gtk_widget_get_first_child(panel->visualization);
                        if (!anchor || anchor->size() != 7 || (*anchor)[6] != "0" || panel->colors.metadata.empty() ||
                            gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->display)) != 2 || !GTK_IS_LABEL(atlas) ||
                            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(atlas)), "PC1") ||
                            g_strcmp0(gtk_label_get_text(GTK_LABEL(panel->sampleHeading)), "Exact neighbors") != 0) break;
                        auto view = self->captureVectorInvestigation(*panel, "Reopen ranked fixture");
                        if (!view || !view->focus || view->rankedSearch) break;
                        view->rankedSearch = VectorRankedSearch{*view->focus, (*anchor)[2], "", 0};
                        check.phase = Check::Phase::vectorRankedRestored;
                        self->openVectorInvestigation(panel, *view);
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorRankedRestored: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto saved = self->captureVectorInvestigation(*panel, "Restored ranked fixture");
                        if (!panel->inspection.ranked || !panel->anchor() || !saved || !saved->rankedSearch ||
                            g_strcmp0(gtk_label_get_text(GTK_LABEL(panel->sampleHeading)), "Exact neighbors") != 0) break;
                        check.phase = Check::Phase::vectorSearchView;
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), check.searchView);
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorSearchView: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        if (!gtk_widget_get_visible(panel->findInView) || !gtk_widget_get_sensitive(panel->findInView)) break;
                        check.phase = Check::Phase::vectorRankedInView;
                        g_signal_emit_by_name(panel->findInView, "clicked");
                        if (!self->busy) break;
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::vectorRankedInView: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        auto visualization = gtk_widget_get_first_child(panel->visualization);
                        auto first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 0);
                        auto ranked = first ? gtk_list_box_row_get_child(first) : nullptr;
                        constexpr const char* headings[] = {"Cosine similarity", "PC1", "Pairwise cosine"};
                        if (!panel->inspection.ranked || !panel->rankedSearch || panel->inspection.rows.rows.empty() ||
                            panel->anchor() != &panel->inspection.rows.rows.front() ||
                            gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->display)) != check.searchView || !GTK_IS_LABEL(visualization) ||
                            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(visualization)), headings[check.searchView - 1]) || !GTK_IS_LABEL(ranked) ||
                            !g_str_has_prefix(gtk_label_get_text(GTK_LABEL(ranked)), "1. ") ||
                            !g_strstr_len(gtk_label_get_text(GTK_LABEL(ranked)), -1, " · Distance 0")) break;
                        if (check.searchView < 3) {
                            check.phase = Check::Phase::vectorSearchView;
                            gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), ++check.searchView);
                            return G_SOURCE_CONTINUE;
                        }
                        g_print("Vector Lab exact rankings retained Constellation, PCA atlas, and Similarity matrix.\n");
                        gtk_window_destroy(check.vectorLab);
                        check.vectorLab = nullptr;
                        try {
                            const auto columns = Database(self->uri, self->password).vectorInventory();
                            const auto source = std::ranges::find(columns, "dbcowboy_vector_pipeline", &VectorColumnInfo::table);
                            if (source == columns.end()) break;
                            check.vectorLab = GTK_WINDOW(self->showVectorLab({*source}));
                            const auto pipeline = *static_cast<std::shared_ptr<VectorPanel>*>(
                                g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                            check.phase = Check::Phase::pipelineSample;
                            g_signal_emit_by_name(pipeline->load, "clicked");
                            return G_SOURCE_CONTINUE;
                        } catch (const std::exception& error) { g_printerr("Pipeline recovery fixture: %s\n", error.what()); }
                        break;
                    }
                    case Check::Phase::pipelineSample: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto& rows = panel->inspection.rows.rows;
                        const auto leftOnly = std::ranges::find_if(rows, [](const auto& row) { return row[0] == "Left document"; });
                        if (leftOnly == rows.end()) break;
                        gtk_list_box_select_row(GTK_LIST_BOX(panel->sample),
                            gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), leftOnly - rows.begin()));
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), 4);
                        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->targetSpace), 1);
                        if (!gtk_widget_get_sensitive(panel->loadMatches)) break;
                        check.phase = Check::Phase::pipelineMissing;
                        g_signal_emit_by_name(panel->loadMatches, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::pipelineMissing: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        const auto explore = gtk_widget_get_last_child(panel->pipelineOutput);
                        if (!GTK_IS_BUTTON(explore) || g_strcmp0(gtk_button_get_label(GTK_BUTTON(explore)), "Explore other space") != 0 ||
                            !panel->candidates.rows.empty() || panel->otherSpaces.size() != 1) break;
                        check.table = panel->otherSpaces.front();
                        check.phase = Check::Phase::pipelineExplore;
                        g_signal_emit_by_name(explore, "clicked");
                        return G_SOURCE_CONTINUE;
                    }
                    case Check::Phase::pipelineExplore: {
                        if (self->busy) return G_SOURCE_CONTINUE;
                        const auto panel = *static_cast<std::shared_ptr<VectorPanel>*>(g_object_get_data(G_OBJECT(check.vectorLab), "vector-panel"));
                        self->startupPassed = panel->inspection.appliedScope == check.table && !panel->inspection.rows.rows.empty() &&
                            std::ranges::all_of(panel->inspection.rows.rows, [&](const auto& row) { return row[2] == check.table; });
                        gtk_window_destroy(check.vectorLab);
                        break;
                    }
                }
            }
            if (!self->startupPassed) g_printerr("Workbench flow stopped at phase %d: %s\n", static_cast<int>(check.phase),
                gtk_label_get_text(GTK_LABEL(self->status)));
            if (check.cancelRefreshSignal) g_signal_handler_disconnect(self->cancelSQLButton, check.cancelRefreshSignal);
            self->workspaceWritable = false;
            g_application_quit(G_APPLICATION(self->app));
            return G_SOURCE_REMOVE;
        }, check, +[](gpointer data) {
            std::unique_ptr<Check> check(static_cast<Check*>(data));
            g_object_unref(check->modal);
            std::error_code ignored;
            std::filesystem::remove_all(check->path, ignored);
        });
    }
